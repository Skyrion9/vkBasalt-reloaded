#include "config.hpp"
#include "logger.hpp"
#include "parse_float.hpp"
#include "game_detect.hpp"
#include "hdr_detect.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <map>
#include <mutex>
#include <sstream>
#include <filesystem>
#include <cstring>
#include <cstdio>
#include <string>
#include <system_error>
#include <algorithm>
#include <unordered_map>
#include <vector>
#include <atomic>

#include "user_presets.hpp"

namespace vkBasalt
{

    // Helpers
    static std::string trim(const std::string& s)
    {
        size_t start = s.find_first_not_of(" \t\r\n");
        if (start == std::string::npos) return "";
        size_t end = s.find_last_not_of(" \t\r\n");
        return s.substr(start, end - start + 1);
    }

    static std::string baseDir()
    {
        const char* home = std::getenv("HOME");
        std::string root = home ? home : ".";
        return root + "/.config/vkBasalt-reloaded";
    }

    // In the config of a game: the preset that was used last, and what "back to the own settings" brings back
    static constexpr const char* kPresetInUseKey = "presetInUse";
    static constexpr const char* kPresetBackKey  = "presetBack";
    static constexpr const char* kBackEffects    = "effects";
    static constexpr const char* kBackAll        = "all";

    static bool isPresetMarker(const std::string& key)
    {
        return key == kPresetInUseKey || key == kPresetBackKey;
    }

    // What every game gets until the user picks something else
    static constexpr const char* kDefaultEffects = "crystalclear";

    // readConfigLine drops blanks, tabs and "=" outside of quotes: a value with a blank would come back broken. It also drops
    // a value that starts with "#" and a key without a value, but "" is one: the user emptied it on purpose.
    static std::string configLine(const std::string& key, const std::string& value)
    {
        const bool quoted = (value.empty() || value.find_first_of(" \t=#") != std::string::npos)
                            && value.find('"') == std::string::npos;
        return quoted ? key + "=\"" + value + "\"\n" : key + "=" + value + "\n";
    }

    static bool writeConfigFile(
        const std::string& path, const std::string& header, const std::unordered_map<std::string, std::string>& data)
    {
        std::ofstream out(path);
        if (!out.good()) return false;
        out << header;
        for (auto& kv : data)
            out << configLine(kv.first, kv.second);
        out.close(); // a full disk only shows up here
        return out.good();
    }

    // Construction / paths
    Config::Config()
    {
        ensureDirectories();

        m_globalPath = baseDir() + "/vkBasalt-reloaded.conf";

        std::string gameId = vkBasalt::computeGameId();
        m_gamePath         = baseDir() + "/games/" + gameId + ".conf";

        loadGlobal();
        loadPerGame();

        // Migration: hdrCalibration -> hdrCalibrationMode
        auto migrateMap = [](std::unordered_map<std::string, std::string>& m) {
            auto it = m.find("hdrCalibration");
            if (it != m.end()) {
                // Only set the new key if the user hasn't already explicitly configured it
                if (m.find("hdrCalibrationMode") == m.end()) {
                    // Match the exact boolean aliases accepted by Config::parseOption()
                    const std::string& val = it->second;
                    bool wasOn =
                        (val == "True" || val == "true" || val == "1" || val == "on" || val == "yes" || val == "Yes");
                    m["hdrCalibrationMode"] = wasOn ? "manual" : "off";
                }
                // Unconditionally erase the deprecated key from memory so it doesn't get written back to disk on the next UI save.
                m.erase(it);
            }
        };
        migrateMap(m_global);
        migrateMap(m_game);

        // Older versions wrote a guessed peak (1000 nits) into the configs, where it hid the real one. The peak is detected at
        // runtime now, and a manual value has its own key.
        if (m_global.erase("hdrPeakNits") + m_game.erase("hdrPeakNits") > 0) {
            Logger::info("Ignoring hdrPeakNits from an older version, set hdrPeakOverride to use a fixed peak");
        }

        const auto has = [&](const char* key) { return m_global.contains(key) || m_game.contains(key); };
        if (has(kOldWhitePointKey) && !has(kWhitePointKey)) {
            Logger::info(
                "Ignoring sdrWhitePointNits from an older version in SDR games, set sdrWhitePointOverride to use a "
                "fixed "
                "white point");
        }

        replaceFxaaNextToCrystalClear();

        Logger::debug("Config global:  " + m_globalPath);
        Logger::debug("Config pergame: " + m_gamePath);
    }

    Config::Config(const Config& other)
    {
        std::scoped_lock lock(other.m_mutex);
        m_global     = other.m_global;
        m_game       = other.m_game;
        m_globalPath = other.m_globalPath;
        m_gamePath   = other.m_gamePath;
    }

    Config::~Config() = default;

    void Config::ensureDirectories()
    {
        std::error_code ec;
        std::filesystem::create_directories(baseDir() + "/games", ec);
        std::filesystem::create_directories(lutDir(), ec);
    }

    std::string Config::lutDir()
    {
        return baseDir() + "/luts";
    }

    // Loading
    void Config::loadGlobal()
    {
        std::error_code ec; // without it a home folder that can't be read would end the game
        if (!std::filesystem::exists(m_globalPath, ec)) {
            createDefaultGlobal();
        }
        std::ifstream f(m_globalPath);
        if (f.good()) {
            Logger::info("config file (global): " + m_globalPath);
            readConfigFile(f, m_global);
        }
        // Also for configs that never mention the key. An empty one stays empty, that is how all effects are turned off.
        m_global.try_emplace("effects", kDefaultEffects);
    }

    void Config::loadPerGame()
    {
        std::error_code ec;
        if (!std::filesystem::exists(m_gamePath, ec)) {
            std::ofstream out(m_gamePath);
            if (out.good()) {
                out << "# vkBasalt-reloaded per-game config\n";
                out << "# Only overridden keys are stored here. Missing keys fall back to the global config.\n";
                out.close();
            }
            return;
        }
        std::ifstream f(m_gamePath);
        if (f.good()) {
            Logger::info("config file (pergame): " + m_gamePath);
            readConfigFile(f, m_game);
        }
    }

    void Config::createDefaultGlobal()
    {
        std::ofstream out(m_globalPath);
        if (!out.good()) return;

        out << "# vkBasalt-reloaded global config (baseline)\n";
        out << "# Per-game configs override these values.\n\n";
        out << "# Effects (colon-separated): cas, fxaa, smaa, deband, lut, dls,\n";
        out << "#   clarity, clarityrcas, crystalclear, or a ReShade .fx shader name.\n";
        out << "# Empty = no effects until you enable some in the overlay.\n";
        out << "effects = " << kDefaultEffects << "\n\n";
        out << "# Enable effects on launch (on/off)\n";
        out << "enableOnLaunch=true\n\n";
        out << "# Keybinds\n";
        out << "toggleKey = Insert\n";
        out << "reloadConfigKey = End\n";
        out << "overlayToggleKey = Home\n";
        out << "screenshotKey = Delete\n";
        out << "autoHdrToggleKey = Pause\n";
        out << "# HDR Calibration\n";
        out << "# White of SDR games matches the desktop. Override it with a percentage of that (120%) or with\n";
        out << "# nits (250), 0 = automatic.\n";
        out << "# sdrWhitePointOverride = 0\n";
        out << "# Peak brightness is detected from the display. Set a value in nits to override it, 0 = automatic.\n";
        out << "# hdrPeakOverride = 0\n";
        out << "# HDR on KDE: lets Wine games use the whole brightness range of the display, also when the desktop is "
               "dimmed.\n";
        out << "# hdrDisplayFormat = true\n";
        out << "# Adaptive HDR analysis. The values shown are the defaults for SDR games.\n";
        out << "# hdrAdaptiveSpeed = 4.0\n";
        out << "# hdrAdaptivePeakScale = 0.3\n";
        out << "# hdrAdaptiveMidtoneRange = 0.5\n";
        out << "# Imitates how eyes get used to dark and bright scenes, 0 = off, 1 = full.\n";
        out << "# hdrEyeAdaptation = 1\n";
        out << "# The same for games with their own HDR, 1 by default in Scene Analysis mode.\n";
        out << "# hdrEyeAdaptationNative = 1\n";
        out << "# Screenshot format: png, jpg, bmp, tga, hdr\n";
        out << "screenshotFormat = png\n";
        out << "screenshotQuality = 95\n";
        out << "# Choose a preset: devfav, esports, artifactless, maxsharp, vibrantsharp, devfxaa, cinematic\n";
        out << "crystalclearPreset = devfav\n\n";
        out << "# Depth capture (on/off) - experimental\n";
        out << "depthCapture = off\n\n";
        out << "# Cursor area scale (0 = auto). Only change if mouse pointer is misbehaving.\n";
        out << "cursorScale = 0\n";
        out << "# UI element scale (0 = auto). Scales padding/spacing/widgets, NOT mouse.\n";
        out << "uiScale = 0\n";
        out << "# Theme (hex colors, no # prefix)\n";
        out << "themeBg = 1a0d33\n";
        out << "themeAccent = 47bf59\n";
        out << "themeText = d9f2de\n";
        out << "themeBgAlpha = 0.88\n";
        out << "themeRounding = 3.0\n";
        out << "# Overlay position: left or right\n";
        out << "overlaySide = left\n";
        out.close();
        Logger::info("created default global config at " + m_globalPath);
    }

    void Config::readConfigFile(std::ifstream& stream, std::unordered_map<std::string, std::string>& outMap, bool log)
    {
        std::string line;
        while (std::getline(stream, line)) {
            readConfigLine(line, outMap, log);
        }
    }

    void Config::readConfigLine(const std::string& line, std::unordered_map<std::string, std::string>& outMap, bool log)
    {
        std::string key;
        std::string value;

        bool inQuotes    = false;
        bool foundEquals = false;
        bool quotedValue = false;

        auto appendChar = [&key, &value, &foundEquals](const char& newChar) {
            if (foundEquals)
                value += newChar;
            else
                key += newChar;
        };

        for (const char& nextChar : line) {
            if (inQuotes) {
                if (nextChar == '"')
                    inQuotes = false;
                else
                    appendChar(nextChar);
                continue;
            }
            switch (nextChar) {
                case '#':
                    if (!foundEquals || key.empty() || value.empty()) goto BREAK;
                    appendChar(nextChar);
                    break;
                case '"':
                    inQuotes    = true;
                    quotedValue = foundEquals;
                    break;
                case '\t':
                case ' ': break;
                case '=': foundEquals = true; break;
                default: appendChar(nextChar); break;
            }
        }

    BREAK:

        key   = trim(key);
        value = trim(value);

        // An empty "effects" is a real choice (no effects). Dropping it would bring the global chain back in a game
        // whose user unchecked everything. Other keys without a value count as not set, unless it says "" there.
        const bool emptyOnPurpose = quotedValue || (foundEquals && key == "effects");
        if (!key.empty() && (!value.empty() || emptyOnPurpose)) {
            if (log) Logger::info(key + " = " + value);
            outMap[key] = value;
        }
    }

    // Lookup / mutation
    bool Config::findOption(const std::string& option, std::string& outValue) const
    {
        std::scoped_lock lock(m_mutex);
        auto it = m_game.find(option);
        if (it != m_game.end()) {
            outValue = it->second;
            return true;
        }
        it = m_global.find(option);
        if (it != m_global.end()) {
            outValue = it->second;
            return true;
        }
        return false;
    }

    std::map<std::string, std::string> Config::options(bool perGame) const
    {
        std::scoped_lock lock(m_mutex);
        const auto& options = perGame ? m_game : m_global;
        return {options.begin(), options.end()};
    }

    void Config::setOption(const std::string& option, const std::string& value)
    {
        std::scoped_lock lock(m_mutex);
        if (m_game[option] != value) {
            m_game[option] = value;
            g_configDirty  = true;
        }
    }

    void Config::setGlobalOption(const std::string& option, const std::string& value)
    {
        std::scoped_lock lock(m_mutex);
        if (m_global[option] != value) {
            m_global[option] = value;
            g_configDirty    = true;
        }
    }

    bool Config::saveGlobal()
    {
        std::scoped_lock lock(m_mutex);
        return writeConfigFile(m_globalPath, "# vkBasalt-reloaded global config (baseline)\n", m_global);
    }

    bool Config::savePerGame()
    {
        std::scoped_lock lock(m_mutex);
        return writeConfigFile(
            m_gamePath,
            "# vkBasalt-reloaded per-game config\n"
            "# Only overridden keys are stored here. Missing keys fall back to the global config.\n",
            m_game);
    }

    bool Config::hasPerGameOption(const std::string& option) const
    {
        std::scoped_lock lock(m_mutex);
        return m_game.find(option) != m_game.end();
    }

    void Config::removePerGameOption(const std::string& option)
    {
        std::scoped_lock lock(m_mutex);
        auto it = m_game.find(option);
        if (it != m_game.end()) {
            m_game.erase(it);
            g_configDirty = true;
        }
    }

    bool Config::hasPerGameOverrides() const
    {
        std::scoped_lock lock(m_mutex);
        return !m_game.empty();
    }

    void Config::resetToGlobal()
    {
        std::scoped_lock lock(m_mutex);
        if (!m_game.empty()) {
            m_game.clear();
            g_configDirty = true;
        }
    }

    // Parsing (preserves old locale-safe behavior)
    void Config::parseOption(const std::string& option, int32_t& result)
    {
        std::string value;
        if (findOption(option, value)) {
            // Switches of effects are read as numbers and saved as 0 or 1, but people write words like for the other options.
            // "off" would otherwise fall back to the default, which can be on.
            if (value == "True" || value == "true" || value == "on" || value == "yes") {
                result = 1;
                return;
            }
            if (value == "False" || value == "false" || value == "off" || value == "no") {
                result = 0;
                return;
            }
            try {
                result = std::stoi(value);
            } catch (...) {
                Logger::warn("invalid int32_t value for: " + option);
            }
        }
    }

    void Config::parseOption(const std::string& option, float& result)
    {
        std::string value;
        if (findOption(option, value)) {
            std::ranges::replace(value, ',', '.');
            std::string_view text = value;
            float fvalue          = 0.0f;
            if (!takeFloat(text, fvalue)) {
                Logger::warn("invalid float value for: " + option);
            } else {
                result = fvalue;
            }
        }
    }

    void Config::parseOption(const std::string& option, bool& result)
    {
        std::string value;
        if (findOption(option, value)) {
            if (value == "True" || value == "true" || value == "1" || value == "on" || value == "yes") {
                result = true;
            } else if (value == "False" || value == "false" || value == "0" || value == "off" || value == "no") {
                result = false;
            } else {
                Logger::warn("invalid bool value for: " + option);
            }
        }
    }

    void Config::parseOption(const std::string& option, std::string& result)
    {
        std::string value;
        if (findOption(option, value)) {
            result = value;
        }
    }

    void Config::parseOption(const std::string& option, std::vector<std::string>& result)
    {
        std::string value;
        if (findOption(option, value)) {
            result = {};
            std::stringstream stringStream(value);
            std::string newString;
            while (getline(stringStream, newString, ':')) {
                if (!newString.empty()) result.push_back(newString);
            }
        }
    }

    // Preset management
    std::string Config::presetDir()
    {
        return baseDir() + "/presets";
    }

    bool Config::savePreset(const std::string& name)
    {
        if (name.empty() || name.find('/') != std::string::npos) return false;
        std::error_code ec;
        std::filesystem::create_directories(presetDir(), ec);
        std::string path = presetDir() + "/" + name + ".conf";
        std::ofstream out(path);
        if (!out.good()) return false;
        out << "# vkBasalt-reloaded preset: " << name << "\n";
        std::scoped_lock lock(m_mutex);

        // Ensure the effect chain is always included, even if it was never modified from the global default (and thus missing from m_game).
        if (m_game.find("effects") == m_game.end()) {
            auto globalIt = m_global.find("effects");
            if (globalIt != m_global.end()) {
                out << configLine("effects", globalIt->second);
            }
        }

        for (auto& kv : m_game) {
            if (isPresetMarker(kv.first)) continue;
            out << configLine(kv.first, kv.second);
        }
        out.close();
        if (!out.good()) return false;
        m_game[kPresetInUseKey] = kOwnPreset + name;
        Logger::info("Saved preset: " + path);
        return true;
    }

    bool Config::loadPreset(const std::string& name)
    {
        if (name.empty()) return false;
        std::string path = presetDir() + "/" + name + ".conf";
        std::ifstream f(path);
        if (!f.good()) return false;
        {
            std::scoped_lock lock(m_mutex);
            if (!keepOwnSettings(true)) return false;
            m_game.clear();
            readConfigFile(f, m_game);
            m_game[kPresetInUseKey] = kOwnPreset + name;
            m_game[kPresetBackKey]  = kBackAll;
            g_configDirty = true;
        }
        replaceFxaaNextToCrystalClear();
        Logger::info("Loaded preset: " + path);
        return true;
    }

    namespace
    {
        constexpr const char* kAllowFxaaKey      = "fxaaWithCrystalClear";
        constexpr const char* kCrystalClearAaKey = "crystalclearEnableAA";

        std::string joinChain(const std::vector<std::string>& chain)
        {
            std::string result;
            for (const std::string& name : chain)
                result += (result.empty() ? "" : ":") + name;
            return result;
        }
    } // namespace

    Config::FxaaReplacement Config::s_fxaaReplacement;

    bool Config::replaceFxaaNextToCrystalClear()
    {
        if (getOption<bool>(kAllowFxaaKey, false)) return false;
        auto chain       = getOption<std::vector<std::string>>("effects", {});
        const auto fxaa  = std::ranges::find(chain, "fxaa");
        const auto other = std::ranges::find(chain, "crystalclear");
        // The order doesn't matter, and a lut between them doesn't either: it runs in the shader before it
        const bool nextToEachOther =
            fxaa != chain.end() && other != chain.end()
            && std::all_of(
                std::min(fxaa, other) + 1, std::max(fxaa, other), [](const auto& name) { return name == "lut"; });
        if (!nextToEachOther) {
            // Another chain was loaded before the user answered, so there is nothing to ask any more
            if (std::ranges::find(chain, "crystalclear") == chain.end() || !getOption<bool>(kCrystalClearAaKey, false))
                s_fxaaReplacement.pending = false;
            return false;
        }
        s_fxaaReplacement.pending  = true;
        s_fxaaReplacement.position = static_cast<size_t>(fxaa - chain.begin());
        chain.erase(fxaa);

        s_fxaaReplacement.previousAa.reset();
        if (hasPerGameOption(kCrystalClearAaKey))
            s_fxaaReplacement.previousAa = getOption<std::string>(kCrystalClearAaKey, "0");
        setOption("effects", joinChain(chain));
        setOption(kCrystalClearAaKey, "1");
        m_aaReplacesFxaa = true;
        Logger::info("Replaced fxaa next to crystalclear by its built in FXAA, fxaaWithCrystalClear=true keeps both");
        return true;
    }

    void Config::keepFxaaNextToCrystalClear()
    {
        setOption(kAllowFxaaKey, "true");
        auto chain = getOption<std::vector<std::string>>("effects", {});
        chain.insert(
            chain.begin() + static_cast<std::ptrdiff_t>(std::min(s_fxaaReplacement.position, chain.size())), "fxaa");
        setOption("effects", joinChain(chain));
        if (s_fxaaReplacement.previousAa)
            setOption(kCrystalClearAaKey, *s_fxaaReplacement.previousAa);
        else
            removePerGameOption(kCrystalClearAaKey);
        acceptFxaaReplacement();
    }

    void Config::acceptFxaaReplacement()
    {
        s_fxaaReplacement.pending = false;
        m_aaReplacesFxaa          = false;
    }

    bool Config::deletePreset(const std::string& name)
    {
        if (name.empty()) return false;
        std::string path = presetDir() + "/" + name + ".conf";
        std::error_code ec;
        bool removed = std::filesystem::remove(path, ec);
        if (removed) Logger::info("Deleted preset: " + path);
        return removed;
    }

    static bool belongsToEffects(const std::string& key)
    {
        return key == "effects" || isEffectSetting(key);
    }

    bool Config::keepOwnSettings(bool everything)
    {
        const auto back = m_game.find(kPresetBackKey);
        const bool kept = back != m_game.end();
        if (kept && (!everything || back->second == kBackAll)) return true;

        std::unordered_map<std::string, std::string> own;
        if (kept) {
            // Only the effects were replaced until now. The player may have changed the other settings since.
            std::ifstream f(ownSettingsPath());
            if (!f.good()) return false;
            readConfigFile(f, own, false);
            std::erase_if(own, [](const auto& kv) { return !belongsToEffects(kv.first) && !isPresetMarker(kv.first); });
            for (const auto& kv : m_game)
                if (!belongsToEffects(kv.first) && !isPresetMarker(kv.first)) own.insert(kv);
        } else {
            own = m_game;
        }
        // The file that is there stays whole when the disk is full
        const std::string next = ownSettingsPath() + ".new";
        std::error_code ec;
        const bool written = writeConfigFile(next, "# This game's settings before a preset was used\n", own);
        if (written) std::filesystem::rename(next, ownSettingsPath(), ec);
        if (written && !ec) return true;
        Logger::err("Could not keep the own settings, preset not used: " + ownSettingsPath());
        return false;
    }

    bool Config::useUserPreset(const UserPreset& preset)
    {
        {
            std::scoped_lock lock(m_mutex);
            if (!keepOwnSettings(false)) return false;
            std::erase_if(m_game, [](const auto& kv) { return belongsToEffects(kv.first); });
            m_game["effects"] = preset.effects;
            for (const auto& [key, value] : preset.settings)
                m_game[key] = value;
            m_game[kPresetInUseKey] = kSharedPreset + preset.id;
            m_game.try_emplace(kPresetBackKey, kBackEffects);
            g_configDirty = true;
        }
        replaceFxaaNextToCrystalClear();
        Logger::info("Using user preset: " + preset.id);
        return true;
    }

    bool Config::restoreOwnSettings()
    {
        {
            std::scoped_lock lock(m_mutex);
            std::ifstream f(ownSettingsPath());
            if (!f.good()) {
                Logger::err("Could not read the own settings: " + ownSettingsPath());
                return false;
            }
            std::unordered_map<std::string, std::string> own;
            readConfigFile(f, own, false);
            const auto back       = m_game.find(kPresetBackKey);
            const bool everything = back != m_game.end() && back->second == kBackAll;
            std::erase_if(m_game, [&](const auto& kv) {
                return everything || belongsToEffects(kv.first) || isPresetMarker(kv.first);
            });
            for (const auto& kv : own)
                if (everything || belongsToEffects(kv.first) || kv.first == kPresetInUseKey) m_game.insert(kv);
            g_configDirty = true;
        }
        replaceFxaaNextToCrystalClear();
        Logger::info("Back to the own settings");
        return true;
    }

    std::string Config::presetInUse() const
    {
        std::string preset;
        findOption(kPresetInUseKey, preset);
        return preset;
    }

    bool Config::canRestoreOwnSettings() const
    {
        return hasPerGameOption(kPresetBackKey);
    }

    bool Config::differsFromPreset(const UserPreset& preset)
    {
        if (getOption<std::string>("effects", "") != preset.effects) return true;
        return std::ranges::any_of(preset.settings, [&](const auto& setting) {
            const auto now = getOption<std::string>(setting.first, "");
            char* nowEnd   = nullptr;
            char* thenEnd  = nullptr;
            const float a  = std::strtof(now.c_str(), &nowEnd);
            const float b  = std::strtof(setting.second.c_str(), &thenEnd);
            if (nowEnd == now.c_str() || thenEnd == setting.second.c_str()) return now != setting.second;
            return a - b > 1e-4f || b - a > 1e-4f;
        });
    }

    std::vector<UserPreset> Config::ownPresets()
    {
        std::vector<UserPreset> result;
        std::error_code ec;
        for (const auto& entry : std::filesystem::directory_iterator(presetDir(), ec)) {
            if (entry.path().extension() != ".conf" || !entry.is_regular_file(ec)) continue;
            UserPreset preset{.id = entry.path().stem().string()};
            preset.name = preset.id;
            std::unordered_map<std::string, std::string> options;
            std::ifstream f(entry.path());
            readConfigFile(f, options, false);
            for (auto& [key, value] : options) {
                if (key == "effects")
                    preset.effects = value;
                else if (!isPresetMarker(key))
                    preset.settings.emplace_back(key, value);
            }
            result.push_back(std::move(preset));
        }
        std::ranges::sort(result, {}, &UserPreset::name);
        return result;
    }

} // namespace vkBasalt
