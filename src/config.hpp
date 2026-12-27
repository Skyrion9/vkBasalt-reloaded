#ifndef CONFIG_HPP_INCLUDED
#define CONFIG_HPP_INCLUDED
#include <vector>
#include <fstream>
#include <map>
#include <string>
#include <unordered_map>
#include <cstdlib>
#include <mutex>
#include <optional>
#include <atomic>
#include <memory>

namespace vkBasalt
{
    extern std::atomic<bool> g_configDirty;

    // Always in a shared_ptr: a reload replaces the config while parts of the old effect chain still read it
    class Config : public std::enable_shared_from_this<Config>
    {
    public:
        Config();
        Config(const Config& other);
        ~Config();

        template<typename T>
        T getOption(const std::string& option, const T& defaultValue = {})
        {
            T result = defaultValue;
            parseOption(option, result);
            return result;
        }

        void setOption(const std::string& option, const std::string& value);
        void setGlobalOption(const std::string& option, const std::string& value);
        bool saveGlobal();

        bool savePerGame();
        bool hasPerGameOption(const std::string& option) const;
        void removePerGameOption(const std::string& option);
        bool hasPerGameOverrides() const;
        // As they apply right now, unsaved changes included
        std::map<std::string, std::string> options(bool perGame) const;
        std::string getGlobalPath() const { return m_globalPath; }
        std::string getPerGamePath() const { return m_gamePath; }
        std::string getGamePath() const { return m_gamePath; }

        // Reset per-game vars to global config's.
        void resetToGlobal();

        bool savePreset(const std::string& name);
        bool loadPreset(const std::string& name);
        bool deletePreset(const std::string& name);

        // An fxaa next to crystalclear is replaced by CrystalClear's built in FXAA (user decision), unless the option
        // fxaaWithCrystalClear allows both. Happens in memory for every config that is loaded, the file only changes when
        // something is saved. The overlay tells the user and offers the way back.
        struct FxaaReplacement
        {
            bool pending    = false;               // the user has not answered yet
            size_t position = 0;                   // of fxaa in the chain
            bool announced  = false;               // the message without the overlay was shown
            std::optional<std::string> previousAa; // crystalclearEnableAA of the game's config
        };
        static FxaaReplacement s_fxaaReplacement; // one for the process, a reload creates a new Config
        bool replaceFxaaNextToCrystalClear();
        void keepFxaaNextToCrystalClear(); // the way back
        void acceptFxaaReplacement();
        // CrystalClear's preset must not turn the AA off again that took the place of fxaa
        bool crystalClearAaReplacesFxaa() const { return m_aaReplacesFxaa; }
        std::vector<std::string> listPresets();
        // Folder for the user's LUT files, the overlay offers everything in it
        static std::string lutDir();
        static std::string presetDir();

    private:
        std::unordered_map<std::string, std::string> m_global;
        std::unordered_map<std::string, std::string> m_game;

        bool m_aaReplacesFxaa = false; // until the user answers
        std::string m_globalPath;
        std::string m_gamePath;

        mutable std::mutex m_mutex;

        void ensureDirectories();
        void loadGlobal();
        void loadPerGame();
        void createDefaultGlobal();
        void readConfigFile(std::ifstream& stream, std::unordered_map<std::string, std::string>& outMap);
        void readConfigLine(const std::string& line, std::unordered_map<std::string, std::string>& outMap);

        // Per-game -> global lookup, returns false if not found.
        bool findOption(const std::string& option, std::string& outValue) const;

        void parseOption(const std::string& option, int32_t& result);
        void parseOption(const std::string& option, float& result);
        void parseOption(const std::string& option, bool& result);
        void parseOption(const std::string& option, std::string& result);
        void parseOption(const std::string& option, std::vector<std::string>& result);
    };
} // namespace vkBasalt

#endif // CONFIG_HPP_INCLUDED
