#include "bug_report.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <sys/utsname.h>
#include <system_error>
#include <unistd.h>
#include <vector>

#include "config.hpp"
#include "effect.hpp"
#include "effect_timing.hpp"
#include "format.hpp"
#include "game_detect.hpp"
#include "game_launchers.hpp"
#include "hdr_detect.hpp"
#include "imgui_overlay.hpp"
#include "layer_globals.hpp"
#include "logger.hpp"
#include "logical_device.hpp"
#include "logical_swapchain.hpp"
#include "report_privacy.hpp"
#include "version.hpp"

extern char** environ;

namespace vkBasalt
{
    static std::mutex s_applicationMutex;
    static std::string s_applicationInfo;

    static std::string versionText(uint32_t version)
    {
        return std::to_string(VK_API_VERSION_MAJOR(version)) + "." + std::to_string(VK_API_VERSION_MINOR(version)) + "."
               + std::to_string(VK_API_VERSION_PATCH(version));
    }

    void rememberApplication(const VkApplicationInfo* pInfo)
    {
        std::string text = "says nothing about itself";
        if (pInfo) {
            text = std::string(pInfo->pApplicationName ? pInfo->pApplicationName : "unnamed") + ", engine "
                   + (pInfo->pEngineName ? pInfo->pEngineName : "unnamed") + " " + versionText(pInfo->engineVersion)
                   + ", asks for Vulkan " + versionText(pInfo->apiVersion);
        }
        std::scoped_lock lock(s_applicationMutex);
        s_applicationInfo = text;
    }

    static std::string environmentValue(const char* name)
    {
        const char* value = std::getenv(name);
        return value ? value : "";
    }

    static std::string firstLine(const std::string& path)
    {
        std::ifstream file(path);
        std::string line;
        std::getline(file, line);
        return line;
    }

    static std::string distribution()
    {
        // Inside Steam's container the first is the real system, the second the container
        for (const char* path : {"/run/host/etc/os-release", "/etc/os-release"}) {
            std::ifstream file(path);
            for (std::string line; std::getline(file, line);) {
                if (!line.starts_with("PRETTY_NAME=")) continue;
                std::erase(line, '"');
                return line.substr(line.find('=') + 1);
            }
        }
        return "unknown";
    }

    static std::string container()
    {
        std::error_code ec;
        if (std::filesystem::exists("/.flatpak-info", ec)) return "Flatpak";
        if (std::filesystem::exists("/run/pressure-vessel", ec)) return "Steam Linux Runtime";
        return "none";
    }

    static std::string protonVersion()
    {
        // Steam lists Proton first and its runtime after that, umu only knows PROTONPATH
        std::string path = environmentValue("STEAM_COMPAT_TOOL_PATHS");
        path             = path.substr(0, path.find(':'));
        if (path.empty()) path = environmentValue("PROTONPATH");
        if (path.empty()) return "";
        while (path.size() > 1 && path.back() == '/')
            path.pop_back();
        const std::string version = firstLine(path + "/version"); // "1757000000 proton-10.0-2"
        return std::filesystem::path(path).filename().string() + (version.empty() ? "" : " (" + version + ")");
    }

    // Other programs that sit between the game and the driver, found by the files that are loaded
    static std::string loadedLayers()
    {
        static constexpr std::array<std::string_view, 9> kParts = {"vklayer",   "mangohud",      "mangoapp",
                                                                   "lsfg",      "mako",          "vkbasalt",
                                                                   "gamescope", "obs-vkcapture", "obs_vkcapture"};
        std::set<std::string> names;
        std::ifstream maps("/proc/self/maps");
        for (std::string line; std::getline(maps, line);) {
            const size_t slash = line.rfind('/');
            if (slash == std::string::npos || line.find(".so", slash) == std::string::npos) continue;
            const std::string name = line.substr(slash + 1);
            std::string lower      = name;
            std::ranges::transform(lower, lower.begin(), [](unsigned char c) { return std::tolower(c); });
            if (std::ranges::any_of(kParts, [&](auto part) { return lower.find(part) != std::string::npos; }))
                names.insert(name);
        }
        std::string result;
        for (const std::string& name : names)
            result += (result.empty() ? "" : ", ") + name;
        return result;
    }

    // Only names that are known to be about graphics. Everything else in the environment is nobody's business: it can hold
    // tokens, account names and addresses.
    static bool isReportedVariable(std::string_view name)
    {
        static constexpr std::array<std::string_view, 12> kPrefixes = {
            "VKBASALT_", "DXVK_", "VKD3D_", "PROTON_", "RADV_",           "ANV_",
            "NVK_",      "MESA_", "LSFG_",  "MAKO_",   "ENABLE_VKBASALT", "DISABLE_VKBASALT"};
        static constexpr std::array<std::string_view, 24> kNames = {
            "AMD_VULKAN_ICD",
            "DISABLE_LAYER_AMD_SWITCHABLE_GRAPHICS_1",
            "DRI_PRIME",
            "ENABLE_GAMESCOPE_WSI",
            "ENABLE_HDR_WSI",
            "ENABLE_LSFG",
            "ENABLE_MAKO",
            "GDK_BACKEND",
            "MANGOHUD",
            "OBS_VKCAPTURE",
            "SDL_VIDEODRIVER",
            "SDL_VIDEO_DRIVER",
            "SteamDeck",
            "VK_DRIVER_FILES",
            "VK_ICD_FILENAMES",
            "VK_INSTANCE_LAYERS",
            "VK_LOADER_LAYERS_DISABLE",
            "VK_LOADER_LAYERS_ENABLE",
            "WINEDLLOVERRIDES",
            "WINEESYNC",
            "WINEFSYNC",
            "XDG_CURRENT_DESKTOP",
            "XDG_SESSION_TYPE",
            "__NV_PRIME_RENDER_OFFLOAD"};
        return std::ranges::any_of(kPrefixes, [&](auto prefix) { return name.starts_with(prefix); })
               || std::ranges::find(kNames, name) != kNames.end();
    }

    // Collects "name: value" lines under headings
    class ReportText
    {
    public:
        void section(const std::string& title) { m_out << "\n== " << title << " ==\n"; }
        void row(const std::string& name, const std::string& value)
        {
            m_out << name << ": " << std::string(name.size() < 18 ? 18 - name.size() : 0, ' ')
                  << (value.empty() ? "unknown" : value) << "\n";
        }
        void line(const std::string& text) { m_out << text << "\n"; }
        void lines(const std::vector<std::string>& list)
        {
            for (const std::string& text : list)
                line(text);
        }
        [[nodiscard]] std::string str() const { return m_out.str(); }

    private:
        std::ostringstream m_out;
    };

    template<typename... Args>
    static std::string printed(const char* format, Args... args)
    {
        std::array<char, 256> buffer{};
        std::snprintf(buffer.data(), buffer.size(), format, args...);
        return buffer.data();
    }

    static void addSystem(ReportText& report)
    {
        report.section("Layer and system");
        report.row(
            "vkBasalt-reloaded", std::string(kSourceVersion) + ", " + std::to_string(sizeof(void*) * 8) + "-bit");
#ifdef __clang__
        report.row("Built with", __VERSION__);
#else
        report.row("Built with", "GCC " __VERSION__);
#endif
        report.row("System", distribution());
        utsname kernel{};
        // Not nodename, that is the name of the computer
        if (uname(&kernel) == 0) report.row("Kernel", std::string(kernel.release) + " " + kernel.machine);
        report.row("Container", container());
        report.row("Desktop", environmentValue("XDG_CURRENT_DESKTOP"));
        report.row("Display server", displayServerName());
        report.row("Loaded layers", loadedLayers());
    }

    static void addGpu(ReportText& report, const LogicalDevice& device)
    {
        const VkPhysicalDeviceProperties& gpu = device.physicalDeviceProperties;
        report.section("GPU");
        report.row("Name", gpu.deviceName);
        report.row("ID", printed("%04x:%04x", gpu.vendorID, gpu.deviceID));

        // The driver's own words. The number in driverVersion is packed differently by every vendor.
        VkPhysicalDeviceDriverProperties driver{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES};
        if (device.vki.GetPhysicalDeviceProperties2 && gpu.apiVersion >= VK_API_VERSION_1_1) {
            VkPhysicalDeviceProperties2 query{
                .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &driver};
            device.vki.GetPhysicalDeviceProperties2(device.physicalDevice, &query);
        }
        report.row("Driver", driver.driverName[0] ? std::string(driver.driverName) + ", " + driver.driverInfo : "");
        report.row("Driver version", printed("0x%08x", gpu.driverVersion));
        report.row("Vulkan", versionText(gpu.apiVersion));

        uint64_t memory = 0;
        for (uint32_t i = 0; i < device.memoryProperties.memoryHeapCount; i++) {
            if (device.memoryProperties.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT)
                memory += device.memoryProperties.memoryHeaps[i].size;
        }
        report.row("Memory", printed("%.1f GB", static_cast<double>(memory) / (1024.0 * 1024.0 * 1024.0)));

        const auto yesNo = [](bool on) { return on ? "yes" : "no"; };
        report.row(
            "Can do",
            printed(
                "16-bit shaders %s, mutable swapchain format %s, HDR color spaces %s, HDR metadata %s, timing %s",
                yesNo(device.supportsFloat16), yesNo(device.supportsMutableFormat),
                yesNo(device.supportsSwapchainColorspace), yesNo(device.supportsHdrMetadata),
                yesNo(device.timestampValidBits != 0)));
    }

    static void addGame(ReportText& report)
    {
        report.section("Game");
        report.row("Name", getGameDisplayName());
        const std::string steamAppId = getSteamAppId();
        if (!steamAppId.empty()) report.row("Steam app", steamAppId);
        {
            std::scoped_lock lock(s_applicationMutex);
            report.row("Tells Vulkan", s_applicationInfo);
        }
        std::error_code ec;
        report.row("Program", std::filesystem::read_symlink("/proc/self/exe", ec).filename().string());
        // Without folders, Wine passes them with the user's name in it
        const std::string windowsProgram = findWineGameExe();
        if (!windowsProgram.empty())
            report.row("Windows program", windowsProgram.substr(windowsProgram.find_last_of("/\\") + 1));
        const std::string proton = protonVersion();
        if (!proton.empty()) report.row("Proton", proton);
    }

    static void addPicture(ReportText& report, const LogicalSwapchain& swapchain, Config& config)
    {
        report.section("Picture");
        report.row("Size", printed("%u x %u", swapchain.imageExtent.width, swapchain.imageExtent.height));
        report.row(
            "Game draws",
            std::string(formatName(swapchain.sourceFormat)) + ", " + colorSpaceName(swapchain.sourceColorSpace));
        report.row(
            "Screen gets",
            std::string(formatName(swapchain.destFormat)) + ", "
                + (swapchain.displayEncoded ? "encoded for the display" : colorSpaceName(swapchain.destColorSpace)));
        report.row(
            "Presentation",
            printed("%s, %u images", presentModeName(swapchain.swapchainCreateInfo.presentMode), swapchain.imageCount));
        report.row("Frames shown", std::to_string(swapchain.presentCount));
        report.row(
            "Auto HDR", printed(
                            "%s, wanted %s, possible %s", swapchain.autoHdrActive ? "on" : "off",
                            swapchain.autoHdrWanted ? "yes" : "no", swapchain.autoHdrSupported ? "yes" : "no"));
        // Both are guesses without a meaning as long as the screen gets SDR
        if (swapchain.destColorSpace != VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) {
            report.row(
                "Peak brightness",
                printed("%.0f nits, from: %s", swapchain.hdrPeak.nits, hdrPeakSourceName(swapchain.hdrPeak.source)));
            report.row("SDR white", printed("%.0f nits", resolveWhiteNits(&config, !swapchain.autoHdrActive)));
        }
        if (!swapchain.monitorName.empty()) report.row("Connector", swapchain.monitorName);
    }

    static void addEffects(ReportText& report, const LogicalSwapchain& swapchain, Config& config)
    {
        const bool enabled = g_effectsEnabled.load();
        report.section("Effects");
        report.row("Switched", enabled ? "on" : "off");
        const auto configured = config.getOption<std::string>("effects", "");
        report.row("In the config", configured.empty() ? "none" : configured);
        report.row("Running", runningEffects(swapchain));

        const ChainTiming& timing = enabled ? swapchain.timingMain : swapchain.timingBypass;
        if (!timing.active() || timing.slots.empty()) {
            report.row("Timing", "not measured");
            return;
        }
        for (const TimingSlot& slot : timing.slots)
            report.line(printed("  %-24s GPU %.3f ms, peak %.3f ms", slot.name.c_str(), slot.gpuMs, slot.gpuPeakMs));
        report.line(printed("  %-24s GPU %.3f ms, CPU %.3f ms", "all", timing.totalGpuMs, timing.totalCpuMs));
    }

    static void addSettings(ReportText& report, const Config& config)
    {
        for (const bool perGame : {true, false}) {
            report.section(perGame ? "Settings of this game" : "Settings for all games");
            const auto options = config.options(perGame);
            if (options.empty()) report.line("none");
            for (const auto& [name, value] : options)
                report.line(name + " = " + value);
        }

        report.section("Environment");
        std::set<std::string> variables;
        for (char** entry = environ; entry && *entry; entry++) {
            const std::string_view text(*entry);
            if (isReportedVariable(text.substr(0, text.find('=')))) variables.emplace(text);
        }
        if (variables.empty()) report.line("nothing about graphics");
        for (const std::string& variable : variables)
            report.line(variable);
    }

    static void addLog(ReportText& report)
    {
        const Logger::Remembered log = Logger::remembered();
        report.section("Newest warnings and errors");
        if (log.problems.empty()) report.line("none");
        report.lines(log.problems);
        report.section("Log, seconds since the start");
        report.lines(log.start);
        if (log.dropped > 0) report.line("    ... " + std::to_string(log.dropped) + " lines left out ...");
        report.lines(log.recent);
    }

    // UTC, so that it does not tell where somebody lives
    static std::string utcTime(const char* format)
    {
        const std::time_t now = std::time(nullptr);
        std::tm parts{};
        gmtime_r(&now, &parts);
        std::array<char, 64> buffer{};
        std::strftime(buffer.data(), buffer.size(), format, &parts);
        return buffer.data();
    }

    BugReport saveBugReport(const LogicalDevice* pDevice, const LogicalSwapchain* pSwapchain, Config& config)
    {
        ReportText report;
        report.line("vkBasalt-reloaded bug report, " + utcTime("%Y-%m-%d %H:%M UTC"));
        report.line("Attach this file to an issue: " + std::string(kIssuesUrl));
        report.line(
            "It names your game and lists your settings. User name, home folder and computer name are left out.");
        report.line("Look through it before you post it, everybody can read it there. You can delete lines.");

        addSystem(report);
        if (pDevice) addGpu(report, *pDevice);
        addGame(report);
        if (pSwapchain) {
            addPicture(report, *pSwapchain, config);
            addEffects(report, *pSwapchain, config);
        }
        addSettings(report, config);
        addLog(report);

        const PersonalData personal = collectPersonalData();
        const std::string text      = hidePersonalData(report.str(), personal);

        // Where the presets are exported to, browsers open there when a file is attached
        const std::string home   = environmentValue("HOME");
        const std::string folder = (home.empty() ? "." : home) + "/Downloads";
        std::error_code ec;
        std::filesystem::create_directories(folder, ec);
        std::string game = sanitizeGameName(hidePersonalData(getGameDisplayName(), personal));
        if (game.empty()) game = "game";
        const std::string stem = folder + "/vkbasalt-report-" + game + "-" + utcTime("%Y%m%d-%H%M%S");
        std::string path       = stem + ".txt";
        for (int i = 2; i < 100 && std::filesystem::exists(path, ec); i++)
            path = stem + "-" + std::to_string(i) + ".txt";

        std::ofstream file(path);
        file << text;
        file.close();
        if (!file) {
            Logger::err("Bug report: could not write " + path);
            return {.path = path, .error = "cannot write to " + folder};
        }
        Logger::info("Bug report saved: " + path);
        return {.path = path, .error = ""};
    }

    void saveRequestedBugReport(const LogicalDevice* pDevice, const LogicalSwapchain* pSwapchain, Config* pConfig)
    {
        static uint64_t s_frame = std::strtoull(environmentValue("VKBASALT_REPORT_AT_FRAME").c_str(), nullptr, 10);
        if (s_frame == 0 || g_globalFrameCounter.load(std::memory_order_relaxed) < s_frame || !pConfig) return;
        s_frame = 0;
        saveBugReport(pDevice, pSwapchain, *pConfig);
    }
} // namespace vkBasalt
