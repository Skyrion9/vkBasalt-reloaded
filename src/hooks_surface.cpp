#include "hooks_surface.hpp"

#include <vector>
#include <algorithm>
#include <string>
#include <unordered_map>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <set>
#include <string>

#define VK_USE_PLATFORM_WAYLAND_KHR
#include <vulkan/vulkan_wayland.h>

#define VK_USE_PLATFORM_XLIB_KHR
#include <X11/Xlib.h>
#include <X11/extensions/Xrandr.h>
#include <vulkan/vulkan_xlib.h>
// GLFW and Mesa zink (kopper) create X11 surfaces through XCB, so this hook is the only place
// those games reveal their window. Header only, no xcb calls.
#define VK_USE_PLATFORM_XCB_KHR
#include <xcb/xcb.h>
#include <vulkan/vulkan_xcb.h>
#undef None
#undef Bool
#undef Status
#undef Always
#undef Success
#undef True
#undef False

#include "keyboard_input.hpp"
#include "keyboard_input_wayland.hpp"
#include "keyboard_input_x11.hpp"
#include "config.hpp"
#include "format.hpp"
#include "hdr_detect.hpp"
#include "layer_globals.hpp"
#include "logger.hpp"
#include "surface_color.hpp"

namespace vkBasalt
{
    // Next function of each surface call, looked up while the instance is created. Loaders before about 1.3.275 answer a later
    // vkGetInstanceProcAddr with the top of the layer chain, which is this layer again: the call never came back.
    static std::unordered_map<void*, std::unordered_map<std::string, PFN_vkVoidFunction>> s_nextSurfaceFunctions;

    void rememberSurfaceFunctions(VkInstance instance, PFN_vkGetInstanceProcAddr gipa)
    {
        auto& functions = s_nextSurfaceFunctions[GetKey(instance)];
        functions.clear();
        for (const char* name : {"vkCreateWaylandSurfaceKHR", "vkCreateXlibSurfaceKHR", "vkCreateXcbSurfaceKHR"})
            functions[name] = gipa(instance, name);
    }

    static PFN_vkVoidFunction nextSurfaceFunction(VkInstance instance, const char* name)
    {
        return s_nextSurfaceFunctions[GetKey(instance)][name];
    }

#ifdef VK_USE_PLATFORM_XLIB_KHR
    static std::string getX11MonitorName(Display* dpy, Window win)
    {
        if (!dpy || !win) return "";
        int x = 0, y = 0;
        Window child = 0;
        XWindowAttributes win_attrs;
        if (!XGetWindowAttributes(dpy, win, &win_attrs)) return "";

        XTranslateCoordinates(dpy, win, DefaultRootWindow(dpy), 0, 0, &x, &y, &child);
        int win_center_x = x + (win_attrs.width / 2);
        int win_center_y = y + (win_attrs.height / 2);

        int nmonitors            = 0;
        XRRMonitorInfo* monitors = XRRGetMonitors(dpy, DefaultRootWindow(dpy), 1, &nmonitors);
        std::string monitor_name = "";

        if (monitors) {
            for (int i = 0; i < nmonitors; ++i) {
                if (win_center_x >= monitors[i].x && win_center_x < (monitors[i].x + monitors[i].width)
                    && win_center_y >= monitors[i].y && win_center_y < (monitors[i].y + monitors[i].height)) {
                    char* atom_name = XGetAtomName(dpy, monitors[i].name);
                    if (atom_name) {
                        monitor_name = atom_name;
                        XFree(atom_name);
                    }
                    break;
                }
            }
            XRRFreeMonitors(monitors);
        }
        return monitor_name;
    }
#endif

    std::string currentSurfaceMonitorName(const SurfacePlatformInfo& info)
    {
#ifdef VK_USE_PLATFORM_XLIB_KHR
        if (info.type == SurfacePlatformInfo::Type::Xlib) {
            std::string current = getX11MonitorName(static_cast<Display*>(info.display), (Window) info.window);
            if (!current.empty()) return current;
        }
#endif
        return info.monitor_name;
    }

#ifdef VK_USE_PLATFORM_WAYLAND_KHR
    static std::set<VkSurfaceKHR> g_waylandSurfaces; // guarded by globalLock

    VKAPI_ATTR VkResult VKAPI_CALL vkBasalt_CreateWaylandSurfaceKHR(
        VkInstance instance,
        const VkWaylandSurfaceCreateInfoKHR* pCreateInfo,
        const VkAllocationCallbacks* pAllocator,
        VkSurfaceKHR* pSurface)
    {
        std::unique_lock l(globalLock);
        Logger::trace("vkCreateWaylandSurfaceKHR");

        // Grab display pointer
        if (pCreateInfo && pCreateInfo->display) {
            // Skip Wayland input init under Wine/Proton to avoid conflicting with winewayland.so's event loop
            // which causes deadlocks during vkCreateWaylandSurfaceKHR or the first QueuePresentKHR.
            bool isWine =
                (getenv("WINELOADER") != nullptr || getenv("WINEDLLPATH") != nullptr || getenv("WINEPREFIX") != nullptr
                 || getenv("STEAM_COMPAT_DATA_PATH") != nullptr);
            if (!isWine) {
                setInputBackend(true); // Confirm Wayland backend
                initWaylandInput(
                    reinterpret_cast<void*>(pCreateInfo->display), reinterpret_cast<void*>(pCreateInfo->surface));
            } else {
                Logger::info("Using Wine-safe pointer-only Wayland input with X11 keyboard fallback");
                setInputBackend(false); // Keep keyboard/hotkeys on X11

                const char* winePointerEnv = getenv("VKBASALT_WINE_WAYLAND_POINTER");
                if (!winePointerEnv || std::strcmp(winePointerEnv, "0") != 0) {
                    initWaylandPointerOnly(
                        reinterpret_cast<void*>(pCreateInfo->display), reinterpret_cast<void*>(pCreateInfo->surface));
                }
            }
        }

        auto fpCreateWaylandSurfaceKHR =
            reinterpret_cast<PFN_vkCreateWaylandSurfaceKHR>(nextSurfaceFunction(instance, "vkCreateWaylandSurfaceKHR"));
        l.unlock(); // see findInstanceFunction

        if (fpCreateWaylandSurfaceKHR) {
            const VkResult result = fpCreateWaylandSurfaceKHR(instance, pCreateInfo, pAllocator, pSurface);
            l.lock();
            if (result == VK_SUCCESS && pCreateInfo) {
                g_waylandSurfaces.insert(*pSurface);
                const bool layerMayDescribe =
                    kdeLimitsThisProcess() && pConfig && pConfig->getOption<bool>("hdrDisplayFormat", true);
                surfaceCreated(
                    reinterpret_cast<uint64_t>(*pSurface), pCreateInfo->display, pCreateInfo->surface,
                    layerMayDescribe);
            }
            return result;
        }

        return VK_ERROR_EXTENSION_NOT_PRESENT;
    }
#endif
#ifdef VK_USE_PLATFORM_XLIB_KHR
    VKAPI_ATTR VkResult VKAPI_CALL vkBasalt_CreateXlibSurfaceKHR(
        VkInstance instance,
        const VkXlibSurfaceCreateInfoKHR* pCreateInfo,
        const VkAllocationCallbacks* pAllocator,
        VkSurfaceKHR* pSurface)
    {
        std::unique_lock l(globalLock);
        Logger::trace("vkCreateXlibSurfaceKHR");
        // Grab display pointer and window handle for X11 input
        if (pCreateInfo && pCreateInfo->dpy) {
            setInputBackend(false); // Confirm X11/XWayland backend
            initX11Input(
                reinterpret_cast<void*>(pCreateInfo->dpy), (void*) static_cast<uintptr_t>(pCreateInfo->window));
        }
        auto fpCreateXlibSurfaceKHR =
            reinterpret_cast<PFN_vkCreateXlibSurfaceKHR>(nextSurfaceFunction(instance, "vkCreateXlibSurfaceKHR"));
        l.unlock(); // see findInstanceFunction
        if (fpCreateXlibSurfaceKHR) {
            VkResult res = fpCreateXlibSurfaceKHR(instance, pCreateInfo, pAllocator, pSurface);
            l.lock();
            if (res == VK_SUCCESS) {
                SurfacePlatformInfo info;
                info.type         = SurfacePlatformInfo::Type::Xlib;
                info.display      = reinterpret_cast<void*>(pCreateInfo->dpy);
                info.window       = (void*) pCreateInfo->window;
                info.monitor_name = getX11MonitorName(pCreateInfo->dpy, pCreateInfo->window);
                if (!info.monitor_name.empty()) {
                    Logger::info("X11 Surface mapped to monitor: " + info.monitor_name);
                }
                g_surfaceMap[*pSurface] = info;
            }
            return res;
        }
        return VK_ERROR_EXTENSION_NOT_PRESENT;
    }
#endif
#ifdef VK_USE_PLATFORM_XCB_KHR
    VKAPI_ATTR VkResult VKAPI_CALL vkBasalt_CreateXcbSurfaceKHR(
        VkInstance instance,
        const VkXcbSurfaceCreateInfoKHR* pCreateInfo,
        const VkAllocationCallbacks* pAllocator,
        VkSurfaceKHR* pSurface)
    {
        std::unique_lock l(globalLock);
        Logger::trace("vkCreateXcbSurfaceKHR");

        auto fpCreateXcbSurfaceKHR =
            reinterpret_cast<PFN_vkCreateXcbSurfaceKHR>(nextSurfaceFunction(instance, "vkCreateXcbSurfaceKHR"));
        l.unlock(); // see findInstanceFunction
        if (!fpCreateXcbSurfaceKHR) return VK_ERROR_EXTENSION_NOT_PRESENT;

        VkResult res = fpCreateXcbSurfaceKHR(instance, pCreateInfo, pAllocator, pSurface);
        l.lock();
        if (res == VK_SUCCESS && pCreateInfo && pCreateInfo->window != 0) {
            setInputBackend(false); // An X11 surface implies native X11 or XWayland input

            // xcb_window_t shares the server wide XID space with Xlib Window, so it works with
            // XQueryPointer on any connection. An xcb_connection_t can't become a Display*, so
            // display stays null and X11 input uses its own DISPLAY connection.
            // initX11Input is deliberately not called: a null display would clobber g_gameDisplay.
            SurfacePlatformInfo info;
            info.type               = SurfacePlatformInfo::Type::Xlib;
            info.window             = reinterpret_cast<void*>(static_cast<uintptr_t>(pCreateInfo->window));
            g_surfaceMap[*pSurface] = info;
            Logger::debug("XCB surface window: " + std::to_string(pCreateInfo->window));
        }
        return res;
    }
#endif

    VKAPI_ATTR void VKAPI_CALL
    vkBasalt_DestroySurfaceKHR(VkInstance instance, VkSurfaceKHR surface, const VkAllocationCallbacks* pAllocator)
    {
        if (!surface) return;
        std::unique_lock l(globalLock);

        // Clean up platform surface tracking to prevent memory leaks and stale handle reuse
        g_surfaceMap.erase(surface);
        surfaceDestroyed(reinterpret_cast<uint64_t>(surface));
#ifdef VK_USE_PLATFORM_WAYLAND_KHR
        if (g_waylandSurfaces.erase(surface) != 0 && g_waylandSurfaces.empty()) closeWaylandOutputs();
#endif

        InstanceDispatch dispatchTable = instanceDispatchMap[GetKey(instance)];
        l.unlock();
        if (dispatchTable.DestroySurfaceKHR) {
            dispatchTable.DestroySurfaceKHR(instance, surface, pAllocator);
        }
    }

#ifdef VK_USE_PLATFORM_WAYLAND_KHR
    // Keeps Wine from describing the surfaces that the layer may describe, see surface_color.hpp
    VKAPI_ATTR VkResult VKAPI_CALL vkBasalt_GetPhysicalDeviceSurfaceFormatsKHR(
        VkPhysicalDevice physicalDevice, VkSurfaceKHR surface, uint32_t* pCount, VkSurfaceFormatKHR* pFormats)
    {
        PFN_vkGetPhysicalDeviceSurfaceFormatsKHR getFormats = nullptr;
        {
            std::scoped_lock l(globalLock);
            getFormats = instanceDispatchMap[GetKey(physicalDevice)].GetPhysicalDeviceSurfaceFormatsKHR;
        }
        if (!layerMayDescribe(reinterpret_cast<uint64_t>(surface)))
            return getFormats(physicalDevice, surface, pCount, pFormats);

        uint32_t count  = 0;
        VkResult result = getFormats(physicalDevice, surface, &count, nullptr);
        if (result != VK_SUCCESS) return result;
        std::vector<VkSurfaceFormatKHR> formats(count);
        result = getFormats(physicalDevice, surface, &count, formats.data());
        if (result < 0) return result;
        formats.resize(count);

        hideFormatsFromWine(formats);

        const auto available = static_cast<uint32_t>(formats.size());
        if (!pFormats) {
            *pCount = available;
            return VK_SUCCESS;
        }
        *pCount = std::min(*pCount, available);
        std::copy_n(formats.begin(), *pCount, pFormats);
        return *pCount < available ? VK_INCOMPLETE : VK_SUCCESS;
    }
#endif

#define VKBASALT_SURFACE_HOOK(func) \
    if (!std::strcmp(pName, "vk" #func)) return reinterpret_cast<PFN_vkVoidFunction>(&vkBasalt_##func);

    PFN_vkVoidFunction getSurfaceHook(const char* pName)
    {
#ifdef VK_USE_PLATFORM_WAYLAND_KHR
        VKBASALT_SURFACE_HOOK(CreateWaylandSurfaceKHR)
        VKBASALT_SURFACE_HOOK(GetPhysicalDeviceSurfaceFormatsKHR)
#endif
#ifdef VK_USE_PLATFORM_XLIB_KHR
        VKBASALT_SURFACE_HOOK(CreateXlibSurfaceKHR)
#endif
#ifdef VK_USE_PLATFORM_XCB_KHR
        VKBASALT_SURFACE_HOOK(CreateXcbSurfaceKHR)
#endif
        VKBASALT_SURFACE_HOOK(DestroySurfaceKHR)
        return nullptr;
    }
#undef VKBASALT_SURFACE_HOOK
} // namespace vkBasalt
