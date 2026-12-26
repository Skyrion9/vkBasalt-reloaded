#ifndef LAYER_GLOBALS_HPP_INCLUDED
#define LAYER_GLOBALS_HPP_INCLUDED

#include <vulkan/vulkan_core.h>

#include <atomic>
#include <chrono>
#include <mutex>
#include <unordered_map>
#include <memory>
#include <string>

#include "logical_device.hpp"
#include "logical_swapchain.hpp"

namespace vkBasalt
{
    class Config; // Forward declaration for pConfig

    // Global config instance (defined in layer_globals.cpp, constructed by ensureConfig in basalt.cpp)
    extern std::shared_ptr<Config> pConfig;

    // Key of a dispatchable handle (instance, device, queue, command buffer) in the dispatch maps: the loader's
    // dispatch table pointer, shared by every handle of the same instance or device.
    template<typename DispatchableType>
    void* GetKey(DispatchableType inst)
    {
        return *(void**) inst;
    }

    // Synchronization
    extern std::mutex globalLock;

    // Dispatch / object maps (defined in layer_globals.cpp)
    extern std::unordered_map<void*, InstanceDispatch> instanceDispatchMap;
    extern std::unordered_map<void*, VkInstance> instanceMap;
    extern std::unordered_map<void*, uint32_t> instanceVersionMap;
    extern std::unordered_map<void*, bool> instanceColorspaceMap;
    // Never destroyed: a game that leaves with exit() keeps its devices and swapchains, and destroying ours then would call
    // into a driver that may be gone already.
    extern std::unordered_map<void*, std::shared_ptr<LogicalDevice>>& deviceMap;
    extern std::unordered_map<VkSwapchainKHR, std::shared_ptr<LogicalSwapchain>>& swapchainMap;

    //Surface tracking
    struct SurfacePlatformInfo
    {
        enum class Type { Xlib, Wayland, Unknown } type = Type::Unknown;
        void* display                                   = nullptr;
        void* window                                    = nullptr;
        std::string monitor_name;
    };
    extern std::unordered_map<VkSurfaceKHR, SurfacePlatformInfo> g_surfaceMap;

    // Frame counter + last frame the AutoHDR tab drew with scopes enabled.
    // Used to decide whether scopes are "actively viewed" (see scopesActivelyViewed()).
    extern std::atomic<uint64_t> g_globalFrameCounter;
    extern std::atomic<uint64_t> g_scopesLastViewedFrame;

    // Hotkey / UI triggers
    extern std::atomic<bool> g_triggerSoftReload;
    extern std::atomic<bool> g_triggerHotReload;
    extern std::atomic<bool> g_triggerPreviewReload;
    extern std::atomic<bool> g_triggerRevertReload;
    extern std::atomic<bool> g_effectsEnabled;
    extern std::atomic<bool> g_triggerScreenshot;
    extern std::atomic<bool> g_triggerFp16Bench;      // Settings tab: run the CrystalClear FP32 vs FP16 test
    extern std::atomic<bool> g_triggerOverlayRescale; // auto UI scale corrected once the display sizes arrived
    extern std::atomic<bool> g_hdrDebugToolActive;
    // Counts changes of the settings in AutoHdrAnalyzer::Tuning, each HDR output reads them again when it sees a new number
    extern std::atomic<uint32_t> g_hdrTuningRevision;
    extern std::atomic<int> g_testScene; // TestSceneMode, session only
    // AutoHDR hotkey in native HDR games: shows the game's own HDR in place of Manual Calibration. Session only, so
    // the mode chosen in the Auto HDR tab is never overwritten.
    extern std::atomic<bool> g_manualCalibrationPaused;
    extern std::atomic<bool> g_configDirty;
    extern std::atomic<int> g_scopeSource; // ScopeSource, session only

    // Bypass VRAM reclaim timer (defined in layer_globals.cpp)
    extern std::chrono::steady_clock::time_point g_effectsDisabledTime;
    extern bool g_effectsDisabledTimerActive;
    extern bool g_vramReclaimedForCurrentBypass;

} // namespace vkBasalt

#endif // LAYER_GLOBALS_HPP_INCLUDED
