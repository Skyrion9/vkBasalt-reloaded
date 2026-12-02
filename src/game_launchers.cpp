#include "game_launchers.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <system_error>
#include <vector>

#include "logger.hpp"

namespace vkBasalt
{
    static std::string trimStr(const std::string& s)
    {
        size_t start = s.find_first_not_of(" \t\r\n");
        if (start == std::string::npos) return "";
        size_t end = s.find_last_not_of(" \t\r\n");
        return s.substr(start, end - start + 1);
    }

    std::string sanitizeGameName(const std::string& s)
    {
        std::string result;
        for (char c : s) {
            if (std::isalnum(static_cast<unsigned char>(c)))
                result += c;
            else if (c == ' ' || c == '-' || c == '_')
                result += '_';
        }
        std::string collapsed;
        for (size_t i = 0; i < result.size(); i++) {
            if (result[i] == '_' && i + 1 < result.size() && result[i + 1] == '_') continue;
            collapsed += result[i];
        }
        return collapsed;
    }

    // Validate and return Steam AppID from environment. Filters out empty, "0", and "default" (Lutris placeholder).
    std::string getSteamAppId()
    {
        const char* steamGameId = std::getenv("SteamGameId");
        const char* steamAppId  = std::getenv("SteamAppId");
        std::string appId       = steamGameId ? steamGameId : (steamAppId ? steamAppId : "");
        if (appId.empty() || appId == "0" || appId == "default") return "";
        // Steam AppIDs are purely numeric (e.g., "730", "2357570") with longer non-steam added games. Reject non-numeric values (e.g., Heroic/Epic hex UUIDs like "825cd0b5...").
        for (char c : appId) {
            if (!std::isdigit(static_cast<unsigned char>(c))) return "";
        }
        return appId;
    }

    std::string findSteamGameName(const std::string& appId)
    {
        const char* home = std::getenv("HOME");
        if (!home) return "";
        std::string homeStr(home);

        std::vector<std::string> steamRoots = {
            homeStr + "/.steam/steam",
            homeStr + "/.local/share/Steam",
            homeStr + "/.steam/root",
        };

        const char* libPaths = std::getenv("STEAM_LIBRARY_PATHS");
        if (libPaths) {
            std::stringstream ss(libPaths);
            std::string path;
            while (std::getline(ss, path, ':')) {
                if (!path.empty()) steamRoots.push_back(path);
            }
        }

        // Parse libraryfolders.vdf for additional library paths
        for (const auto& root : {homeStr + "/.steam/steam", homeStr + "/.local/share/Steam"}) {
            std::string vdfPath = root + "/steamapps/libraryfolders.vdf";
            std::ifstream vdf(vdfPath);
            if (!vdf.good()) continue;
            std::string line;
            while (std::getline(vdf, line)) {
                size_t pos = line.find("\"path\"");
                if (pos == std::string::npos) continue;
                size_t q1 = line.find('"', pos + 6);
                if (q1 == std::string::npos) continue;
                size_t q2 = line.find('"', q1 + 1);
                if (q2 == std::string::npos) continue;
                steamRoots.push_back(line.substr(q1 + 1, q2 - q1 - 1));
            }
        }

        // Search for appmanifest_<appid>.acf
        std::string manifestName = "appmanifest_" + appId + ".acf";
        for (const auto& root : steamRoots) {
            std::string manifestPath = root + "/steamapps/" + manifestName;
            std::ifstream f(manifestPath);
            if (!f.good()) continue;
            std::string line;
            while (std::getline(f, line)) {
                size_t pos = line.find("\"name\"");
                if (pos == std::string::npos) continue;
                size_t q1 = line.find('"', pos + 6);
                if (q1 == std::string::npos) continue;
                size_t q2 = line.find('"', q1 + 1);
                if (q2 == std::string::npos) continue;
                std::string sanitized = sanitizeGameName(line.substr(q1 + 1, q2 - q1 - 1));
                if (!sanitized.empty()) return sanitized;
            }
        }
        return "";
    }

    // Unquote a YAML scalar. Lutris single quotes names and escapes embedded quotes
    static std::string unquoteYamlScalar(const std::string& raw)
    {
        std::string s = trimStr(raw);
        if (s.size() >= 2 && (s.front() == '\'' || s.front() == '"') && s.front() == s.back()) {
            char q = s.front();
            s      = s.substr(1, s.size() - 2);
            // Unescape doubled quotes of the enclosing quote style.
            std::string doubled(2, q);
            std::string single(1, q);
            for (size_t pos = s.find(doubled); pos != std::string::npos; pos = s.find(doubled, pos + 1))
                s.replace(pos, 2, single);
        }
        return s;
    }

    // Locate the Lutris game YAML for this process. Lutris does not always name the file after LUTRIS_GAME_UUID
    // Reinstalls register with timestamped filenames such as game-name-<numbers>.yml, so fall back to matching the Wine prefix path inside the YAML content.
    static std::string findLutrisYamlPath()
    {
        const char* home = std::getenv("HOME");
        if (!home) return "";

        std::vector<std::string> searchDirs = {
            std::string(home) + "/.config/lutris/games", std::string(home) + "/.local/share/lutris/games"};

        // 1. Match by LUTRIS_GAME_UUID filename (fast path, newer Lutris)
        const char* uuid = std::getenv("LUTRIS_GAME_UUID");
        if (uuid && std::strlen(uuid) > 0) {
            for (const auto& dir : searchDirs) {
                std::string ymlPath = dir + "/" + std::string(uuid) + ".yml";
                std::ifstream f(ymlPath);
                if (f.good()) return ymlPath;
            }
        }

        // 2. Content match: find the YAML whose prefix/exe points at our Wine prefix.
        const char* winePrefix = std::getenv("WINEPREFIX");
        if (!winePrefix) return "";
        std::string prefix(winePrefix);
        size_t pEnd = prefix.find_last_not_of(" \t\r\n/\\");
        if (pEnd == std::string::npos) return "";
        prefix = prefix.substr(0, pEnd + 1);
        if (prefix.empty()) return "";

        std::error_code ec;
        for (const auto& dir : searchDirs) {
            for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
                if (!entry.is_regular_file(ec)) continue;

                std::string filename = entry.path().filename().string();
                if (filename.size() < 4 || filename.substr(filename.size() - 4) != ".yml") continue;

                std::ifstream f(entry.path());
                if (!f.good()) continue;

                std::string content;
                std::string line;
                while (std::getline(f, line)) {
                    content += line;
                    content += "\n";
                    if (content.find(prefix) != std::string::npos) {
                        Logger::debug("Lutris: Matched YAML by Wine prefix at " + entry.path().string());
                        return entry.path().string();
                    }
                }
            }
        }
        return "";
    }

    std::string findLutrisGameName()
    {
        // 1. Direct env var (set by newer Lutris versions)
        const char* gameName = std::getenv("LUTRIS_GAME_NAME");
        if (gameName && std::strlen(gameName) > 0) {
            std::string name(gameName);
            size_t start = name.find_first_not_of(" \t\r\n");
            if (start == std::string::npos) return "";
            size_t end          = name.find_last_not_of(" \t\r\n");
            std::string trimmed = name.substr(start, end - start + 1);
            Logger::debug("Lutris: Found game name from LUTRIS_GAME_NAME: '" + trimmed + "'");
            return trimmed;
        }

        // 2. Read the game YAML (by UUID filename if present, else by Wine prefix content match)
        std::string ymlPath = findLutrisYamlPath();
        if (!ymlPath.empty()) {
            std::ifstream f(ymlPath);
            if (f.good()) {
                Logger::debug("Lutris: Found YAML at " + ymlPath);
                std::string line;
                while (std::getline(f, line)) {
                    if (line.starts_with("name:")) {
                        std::string trimmed = unquoteYamlScalar(line.substr(5));
                        if (!trimmed.empty()) {
                            Logger::debug("Lutris: Extracted game name from YAML: '" + trimmed + "'");
                            return trimmed;
                        }
                    }
                }
            }
        } else {
            const char* uuid = std::getenv("LUTRIS_GAME_UUID");
            if (uuid && std::strlen(uuid) > 0)
                Logger::debug("Lutris: UUID " + std::string(uuid) + " but no YAML found in standard paths");
            else
                Logger::debug("Lutris: LUTRIS_GAME_UUID not set");
        }
        return "";
    }

    // The Lutris slug (game_slug:/slug: in the game YAML) is stable across reinstalls, updates and prefix moves.
    // Nnlike the UUID which changes whenever Lutris re-registers a game.
    std::string findLutrisSlug()
    {
        const char* slugEnv = std::getenv("LUTRIS_GAME_SLUG");
        if (slugEnv && std::strlen(slugEnv) > 0) return std::string(slugEnv);

        std::string ymlPath = findLutrisYamlPath();
        if (ymlPath.empty()) return "";

        std::ifstream f(ymlPath);
        if (!f.good()) return "";

        std::string topSlug;     // game_slug: (stable, install level)
        std::string variantSlug; // slug:   (install + script variant)
        std::string line;
        while (std::getline(f, line)) {
            if (line.starts_with("game_slug:")) {
                std::string value = unquoteYamlScalar(line.substr(10));
                if (!value.empty() && topSlug.empty()) topSlug = value;
            } else if (line.starts_with("slug:")) {
                std::string value = unquoteYamlScalar(line.substr(5));
                if (!value.empty() && variantSlug.empty()) variantSlug = value;
            }
        }
        std::string slug = topSlug.empty() ? variantSlug : (topSlug + "_" + variantSlug);
        if (!slug.empty()) Logger::debug("Lutris: Found stable slug '" + slug + "'");
        return slug;
    }

    // Parse /proc/self/cmdline to find the actual game .exe path. Wine processes (wine64-preloader, wine-preloader) receive the game executable as a cmdline argument.
    std::string findWineGameExe()
    {
        std::ifstream cmdline("/proc/self/cmdline", std::ios::binary);
        if (!cmdline.good()) return "";

        std::string content((std::istreambuf_iterator<char>(cmdline)), std::istreambuf_iterator<char>());

        // cmdline is null separated
        std::vector<std::string> args;
        size_t start = 0;
        for (size_t i = 0; i < content.size(); i++) {
            if (content[i] == '\0') {
                if (i > start) args.push_back(content.substr(start, i - start));
                start = i + 1;
            }
        }

        // Find the first argument ending in .exe (case insensitive)
        for (const auto& arg : args) {
            if (arg.size() > 4) {
                std::string ext = arg.substr(arg.size() - 4);
                std::ranges::transform(ext, ext.begin(), ::tolower);
                if (ext == ".exe") return arg;
            }
        }
        return "";
    }

    // Extract game name from Wine prefix path. Lutris etc. typically create Wine prefixes in directories named after the game.
    std::string getWinePrefixGameName()
    {
        const char* winePrefix = std::getenv("WINEPREFIX");
        if (!winePrefix) return "";
        std::string prefix(winePrefix);

        // Trim trailing whitespace
        size_t end = prefix.find_last_not_of(" \t\r\n");
        if (end != std::string::npos) {
            prefix = prefix.substr(0, end + 1);
        }

        // Reject obviously dynamic/temporary prefixes to prevent config resets
        std::string lowerPrefix = prefix;
        std::ranges::transform(lowerPrefix, lowerPrefix.begin(), ::tolower);
        if (lowerPrefix.find("/tmp/") != std::string::npos || lowerPrefix.find("/var/tmp/") != std::string::npos) {
            Logger::debug("WinePrefix: Rejected temporary prefix: '" + prefix + "'");
            return "";
        }

        // Remove trailing slashes
        while (!prefix.empty() && (prefix.back() == '/' || prefix.back() == '\\'))
            prefix.pop_back();

        // Walk up to find a meaningful directory name (skip generic names like "pfx", "drive_c")
        for (int depth = 0; depth < 3; depth++) {
            size_t slash = prefix.find_last_of('/');
            if (slash == std::string::npos) break;
            std::string dirName = prefix.substr(slash + 1);

            // Trim dirName
            size_t d_end = dirName.find_last_not_of(" \t\r\n");
            if (d_end != std::string::npos) {
                dirName = dirName.substr(0, d_end + 1);
            }

            if (!dirName.empty() && dirName != "pfx" && dirName != "prefix" && dirName != "drive_c" && dirName != "wine"
                && dirName != "default" && dirName != "dosdevices") {
                Logger::debug("WinePrefix: Extracted game name from prefix: '" + dirName + "'");
                return dirName;
            }
            prefix = prefix.substr(0, slash);
        }
        Logger::debug("WinePrefix: No meaningful directory name found in: '" + std::string(winePrefix) + "'");
        return "";
    }

    // Detect Heroic Games Launcher by prefix path. Heroic typically uses: ~/Games/Heroic/Prefixes/<game_name>/
    // Unlike Lutris, Heroic doesn't set a dedicated env var, so we use path detection.
    std::string findHeroicGameName()
    {
        const char* winePrefix = std::getenv("WINEPREFIX");
        if (!winePrefix) return "";

        std::string prefix(winePrefix);
        // Case-insensitive check for "heroic" in the prefix path
        std::string lowerPrefix = prefix;
        std::ranges::transform(lowerPrefix, lowerPrefix.begin(), ::tolower);

        if (lowerPrefix.find("heroic") == std::string::npos) return "";

        // Reuse the existing prefix game name extraction (walks up, skips generic dirs like "default")
        return getWinePrefixGameName();
    }
} // namespace vkBasalt
