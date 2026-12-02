#pragma once

#include <string>

#include "vulkan_include.hpp"

namespace vkBasalt
{
    struct SurfacePlatformInfo;

    // Surface hooks: vkCreateWaylandSurfaceKHR, vkCreateXlibSurfaceKHR, vkCreateXcbSurfaceKHR record each surface's
    // platform window in g_surfaceMap and start the matching input backend; vkDestroySurfaceKHR drops the entry.
    // Returns our hook for pName, or nullptr when it is not a surface function. Kept apart from basalt.cpp so the
    // X11, XCB and Wayland headers (and their None/Bool/Status macros) stay in this one file.
    PFN_vkVoidFunction getSurfaceHook(const char* pName);

    // Monitor the surface's window is on now: for X11 the window may have moved since the surface was created, so the
    // position is looked up again; otherwise (or when that lookup fails) the name recorded at creation.
    std::string currentSurfaceMonitorName(const SurfacePlatformInfo& info);
} // namespace vkBasalt
