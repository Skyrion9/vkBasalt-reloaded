#include "game_detect.hpp"
#include "game_launchers.hpp"
#include "logger.hpp"
#include "md5.hpp"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <ios>
#include <iterator>
#include <sstream>
#include <string>
#include <sys/types.h>
#include <system_error>
#include <unistd.h>
#include <vector>

namespace vkBasalt
{

    static std::string getExePath()
    {
        char buf[4096] = {0};
        ssize_t len    = readlink("/proc/self/exe", buf, sizeof(buf) - 1);
        return (len > 0) ? std::string(buf, static_cast<size_t>(len)) : "";
    }

    // Extract clean filename from a path. Handles both Unix (/) and Windows (\), strips .exe extension for Wine processes.
    static std::string getExeName(const std::string& fullPath)
    {
        std::string name = fullPath;
        size_t slash     = fullPath.find_last_of("/\\");
        if (slash != std::string::npos) name = fullPath.substr(slash + 1);
        if (name.size() > 4) {
            std::string ext = name.substr(name.size() - 4);
            std::ranges::transform(ext, ext.begin(), ::tolower);
            if (ext == ".exe") name = name.substr(0, name.size() - 4);
        }
        return name.empty() ? "unknown" : name;
    }

    static bool isWineProcess(const std::string& exeName)
    {
        return exeName.find("wine") != std::string::npos;
    }

    struct GameIdentity
    {
        std::string steamAppId;
        std::string steamName;
        std::string lutrisName;
        std::string lutrisSlug;
        std::string lutrisUuid;
        std::string heroicName;
        std::string exePath;     // /proc/self/exe (the running binary, e.g. the wine preloader)
        std::string gameExePath; // the actual game .exe (wine cmdline arg) empty for non-wine
        std::string exeName;
        bool isSteam  = false;
        bool isLutris = false;
        bool isHeroic = false;
        bool isWine   = false;
    };

    static GameIdentity resolveGameIdentity()
    {
        GameIdentity id;

        id.steamAppId = getSteamAppId();
        id.isSteam    = !id.steamAppId.empty();
        if (id.isSteam) {
            id.steamName = findSteamGameName(id.steamAppId);
        }

        id.lutrisName = findLutrisGameName();
        id.isLutris   = !id.lutrisName.empty();

        const char* lutrisUuidEnv = std::getenv("LUTRIS_GAME_UUID");
        if (lutrisUuidEnv && std::strlen(lutrisUuidEnv) > 0) {
            id.lutrisUuid = lutrisUuidEnv;
        }

        // Stable identity seed: the Lutris slug from the game YAML. The UUID changes whenever Lutris registers a game again (re-install/update)
        // It's only used to locate the YAML.
        if (id.isLutris || !id.lutrisUuid.empty()) {
            id.lutrisSlug = findLutrisSlug();
            if (!id.lutrisSlug.empty() && id.lutrisName.empty()) id.lutrisName = id.lutrisSlug;
        }

        id.exePath = getExePath();
        id.exeName = getExeName(id.exePath);
        id.isWine  = isWineProcess(id.exeName);
        if (id.isWine) {
            std::string wineGameExe = findWineGameExe();
            if (!wineGameExe.empty()) {
                id.gameExePath = wineGameExe;
                id.exeName     = getExeName(wineGameExe);
            }
            // If the exe name is still a generic Wine process (explorer, wine-preloader, etc.), try to extract the game name from the Wine prefix directory.
            if (id.exeName.empty() || id.exeName == "explorer" || id.exeName.find("wine") != std::string::npos
                || id.exeName.find("preloader") != std::string::npos) {
                std::string prefixName = getWinePrefixGameName();
                if (!prefixName.empty()) {
                    id.exeName = prefixName;
                }
            }
        }
        // Heroic detection: check prefix path before the generic Wine fallback. Heroic doesn't set dedicated env vars, so we use path based detection.
        if (!id.isSteam && !id.isLutris && id.isWine) {
            std::string heroicName = findHeroicGameName();
            if (!heroicName.empty()) {
                id.heroicName = heroicName;
                id.isHeroic   = true;
            }
        }

        // If Lutris env vars were not inherited but we detected a Wine prefix name, promote it to a Lutris identity so computeGameId uses the "lutris_" prefix.
        // Skip if already identified as Heroic.
        if (!id.isLutris && !id.isSteam && !id.isHeroic && id.isWine) {
            std::string prefixName = getWinePrefixGameName();
            if (!prefixName.empty()) {
                id.lutrisName = prefixName;
                id.isLutris   = true;
            }
        }
        return id;
    }

    static const GameIdentity& getGameIdentity()
    {
        static GameIdentity identity = resolveGameIdentity();
        return identity;
    }

    // Binary content hashing: samples beginning, middle, and end of the file.
    static std::string hashBinaryContent(const std::string& path)
    {
        std::ifstream f(path, std::ios::binary);
        if (!f.good()) return "";

        f.seekg(0, std::ios::end);
        size_t fileSize = static_cast<size_t>(f.tellg());
        if (fileSize == 0) return "";

        const size_t SAMPLE_SIZE = 1024 * 1024; // 1MB per region
        std::string content;
        content.reserve(std::min(fileSize, SAMPLE_SIZE * 3) + 64);

        // Region 1: Beginning (PE/ELF headers, import tables, initial code)
        {
            size_t readSize = std::min(SAMPLE_SIZE, fileSize);
            std::vector<char> buf(readSize);
            f.seekg(0);
            f.read(buf.data(), static_cast<std::streamsize>(readSize));
            content.append(buf.data(), static_cast<size_t>(f.gcount()));
        }

        // Region 2: Middle (game logic, patched functions)
        if (fileSize > SAMPLE_SIZE) {
            size_t midOffset = fileSize / 2;
            size_t readSize  = std::min(SAMPLE_SIZE, fileSize - midOffset);
            std::vector<char> buf(readSize);
            f.seekg(static_cast<std::streamoff>(midOffset));
            f.read(buf.data(), static_cast<std::streamsize>(readSize));
            content.append(buf.data(), static_cast<size_t>(f.gcount()));
        }

        // Region 3: End (appended resources, version strings, embedded data)
        if (fileSize > SAMPLE_SIZE * 2) {
            size_t endOffset = fileSize - SAMPLE_SIZE;
            std::vector<char> buf(SAMPLE_SIZE);
            f.seekg(static_cast<std::streamoff>(endOffset));
            f.read(buf.data(), static_cast<std::streamsize>(SAMPLE_SIZE));
            content.append(buf.data(), static_cast<size_t>(f.gcount()));
        }

        // File size as final discriminator
        content += "|" + std::to_string(fileSize);

        return md5Hash(content);
    }

    // Persistent game registry (so we can judge if a game was moved, updated or is entirely different game.)
    struct GameEntry
    {
        std::string id;
        std::string exeName;
        std::string launcherName; // stable Heroic/Lutris name; empty for generic (path/binary) entries
        std::string path;
        std::string binaryMd5;
    };

    static std::string registryPath()
    {
        const char* home = std::getenv("HOME");
        std::string root = home ? home : ".";
        return root + "/.config/vkBasalt-reloaded/games/registry.conf";
    }

    static std::vector<GameEntry> loadRegistry()
    {
        std::vector<GameEntry> entries;
        std::ifstream f(registryPath());
        if (!f.good()) return entries;

        std::string line;
        while (std::getline(f, line)) {
            if (line.empty() || line[0] == '#') continue;
            std::stringstream ss(line);
            GameEntry e;

            if (std::getline(ss, e.id, '|') && std::getline(ss, e.exeName, '|') && std::getline(ss, e.launcherName, '|')
                && std::getline(ss, e.path, '|') && std::getline(ss, e.binaryMd5)) {
                entries.push_back(e);
            } else {
                // Fallback: parse without launcherName
                std::stringstream ss2(line);
                GameEntry legacy;
                if (std::getline(ss2, legacy.id, '|') && std::getline(ss2, legacy.exeName, '|')
                    && std::getline(ss2, legacy.path, '|') && std::getline(ss2, legacy.binaryMd5)) {
                    entries.push_back(legacy);
                }
            }
        }
        return entries;
    }

    static void saveRegistry(const std::vector<GameEntry>& entries)
    {
        std::error_code ec;
        std::filesystem::create_directories(std::filesystem::path(registryPath()).parent_path(), ec);

        std::ofstream f(registryPath());
        if (!f.good()) return;

        f << "# vkBasalt-reloaded game registry\n";
        f << "# Format: id|exe_name|launcher_name|last_known_path|binary_md5\n";
        for (auto& e : entries) {
            f << e.id << "|" << e.exeName << "|" << e.launcherName << "|" << e.path << "|" << e.binaryMd5 << "\n";
        }
    }

    // Resolve a stable config id for a launcher game (Heroic, or Lutris without a UUID) via the registry.
    // Uses the stable launcher name so updates/moves keep the same config file.
    static std::string
    resolveLauncherGameId(const std::string& prefix, const std::string& sanitizedName, const GameIdentity& id)
    {
        auto entries = loadRegistry();
        bool dirty   = false;

        // Match by stable launcher name (ignores legacy entries where launcherName is empty)
        for (auto& e : entries) {
            if (!e.launcherName.empty() && e.launcherName == sanitizedName && e.id.starts_with(prefix)) {
                std::string gamePath = id.gameExePath.empty() ? id.exePath : id.gameExePath;
                if (e.path != gamePath) {
                    e.path = gamePath;
                    dirty  = true;
                }
                std::string md5 = hashBinaryContent(gamePath);
                if (!md5.empty() && e.binaryMd5 != md5) {
                    e.binaryMd5 = md5;
                    dirty       = true;
                }
                if (dirty) saveRegistry(entries);
                Logger::debug("Launcher game matched by name (registry): " + e.id);
                return e.id;
            }
        }

        // Mint a new stable ID seeded from the launcher name (reproducible, not path based)
        std::string newId = prefix + sanitizedName + "_" + md5Hash(sanitizedName).substr(0, 8);
        for (auto& e : entries) {
            if (e.id == newId) {
                newId += "_" + md5Hash(sanitizedName + "salt").substr(0, 4);
                break;
            }
        }

        GameEntry ne;
        ne.id           = newId;
        ne.exeName      = id.exeName;
        ne.launcherName = sanitizedName;
        ne.path         = id.gameExePath.empty() ? id.exePath : id.gameExePath;
        ne.binaryMd5    = hashBinaryContent(ne.path);
        entries.push_back(ne);
        saveRegistry(entries);
        Logger::debug("New launcher game registered: " + newId);
        return newId;
    }

    // Public API
    std::string computeGameId()
    {
        static std::string cachedId;
        static bool computed = false;
        if (computed) return cachedId;
        computed = true;

        const GameIdentity& id = getGameIdentity();

        if (id.isSteam) {
            if (!id.steamName.empty()) {
                Logger::debug("Steam game detected: " + id.steamAppId + " (" + id.steamName + ")");
                cachedId = "steam_" + id.steamAppId + "_" + id.steamName;
            } else {
                // When non-steam game added to Steam, or Steam game with no manifest. Include the exe name so the config file is human dinstinguishable.
                std::string readableName = sanitizeGameName(id.exeName);
                if (!readableName.empty()) {
                    Logger::debug("Steam game detected: " + id.steamAppId + " (using exe name: " + readableName + ")");
                    cachedId = "steam_" + id.steamAppId + "_" + readableName;
                } else {
                    Logger::debug("Steam game detected: " + id.steamAppId + " (name not found)");
                    cachedId = "steam_" + id.steamAppId;
                }
            }
            return cachedId;
        }

        if (id.isLutris) {
            std::string sanitizedName = sanitizeGameName(id.lutrisName);

            if (!id.lutrisSlug.empty()) {
                // Lutris slug from the game YAML: stable across re-installs, updates and prefix moves.
                // No path or UUID, so a relaunch always maps to one config file.
                std::string sanitizedSlug = sanitizeGameName(id.lutrisSlug);
                Logger::debug("Lutris game detected: " + id.lutrisName + " (slug: " + id.lutrisSlug + ")");
                cachedId = "lutris_" + sanitizedSlug;
            } else {
                // No slug available (unusual Lutris layout): identify via the registry using the stable launcher name so updates/moves keep the same config file.
                // A fresh id is minted only for a brand-new game.
                cachedId = resolveLauncherGameId("lutris_", sanitizedName, id);
            }
            return cachedId;
        }

        if (id.isHeroic) {
            std::string sanitizedName = sanitizeGameName(id.heroicName);
            // Heroic has no UUID like Lutris. Identify via the registry using the stable launcher name.
            // On update/move, game keeps the same config file instead of resetting to a fresh path-hash id.
            cachedId = resolveLauncherGameId("heroic_", sanitizedName, id);
            return cachedId;
        }

        // Non-Steam/Lutris/Heroic: registry based identification
        // For Wine games, prefer the actual game executable path over the wine preloader path
        // to ensure the hash and registry tracking are game specific, not preloader specific.
        std::string fullPath =
            (!id.gameExePath.empty()) ? id.gameExePath : (id.exePath.empty() ? "unknown" : id.exePath);
        std::string cleanName = id.exeName;

        // Hash binary for update/move detection
        std::string binaryMd5 = hashBinaryContent(fullPath);

        auto entries       = loadRegistry();
        bool registryDirty = false;

        // handles game updated in-place
        for (auto& e : entries) {
            if (e.path == fullPath) {
                if (!binaryMd5.empty() && e.binaryMd5 != binaryMd5) {
                    e.binaryMd5   = binaryMd5;
                    registryDirty = true;
                    Logger::debug("Game matched by path (binary updated): " + e.id);
                } else {
                    Logger::debug("Game matched by path: " + e.id);
                }
                if (registryDirty) saveRegistry(entries);
                cachedId = e.id;
                return cachedId;
            }
        }

        // handles game moved to new directory
        if (!binaryMd5.empty()) {
            for (auto& e : entries) {
                if (e.binaryMd5 == binaryMd5) {
                    std::string oldPath = e.path;
                    e.path              = fullPath;
                    saveRegistry(entries);
                    Logger::debug("Game matched by binary (moved from " + oldPath + "): " + e.id);
                    cachedId = e.id;
                    return cachedId;
                }
            }
        }

        // generate ID for new game
        std::string newId = cleanName + "_" + md5Hash(fullPath).substr(0, 8);

        // Ensure uniqueness
        for (auto& e : entries) {
            if (e.id == newId) {
                newId += "_" + md5Hash(fullPath + "salt").substr(0, 4);
                break;
            }
        }

        GameEntry newEntry;
        newEntry.id        = newId;
        newEntry.exeName   = cleanName;
        newEntry.path      = fullPath;
        newEntry.binaryMd5 = binaryMd5;
        entries.push_back(newEntry);
        saveRegistry(entries);

        Logger::debug("New game registered: " + newId + " (" + fullPath + ")");
        cachedId = newId;
        return cachedId;
    }

    std::string getGameDisplayName()
    {
        static std::string cachedName;
        static bool computed = false;
        if (computed) return cachedName;
        computed               = true;
        const GameIdentity& id = getGameIdentity();

        if (id.isSteam && !id.steamName.empty()) {
            std::string readable = id.steamName;
            std::ranges::replace(readable, '_', ' ');
            cachedName = readable;
            return cachedName;
        }

        if (id.isLutris) {
            cachedName = id.lutrisName;
            return cachedName;
        }

        if (id.isHeroic) {
            cachedName = id.heroicName;
            return cachedName;
        }
        // Steam game with no manifest: show exe name instead of raw AppID
        if (id.isSteam) {
            cachedName = id.exeName;
            return cachedName;
        }
        cachedName = id.exeName;
        return cachedName;
    }

} // namespace vkBasalt
