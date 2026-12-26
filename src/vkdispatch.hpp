#pragma once

#include "vulkan_include.hpp"

#include "vkfuncs.hpp"

#define FORVKFUNC(func) PFN_vk##func func = nullptr;

namespace vkBasalt
{

    struct InstanceDispatch
    {
        VK_INSTANCE_FUNCS
    };

    struct DeviceDispatch
    {
        VK_DEVICE_FUNCS
    };

    void fillDispatchTableInstance(VkInstance instance, PFN_vkGetInstanceProcAddr gipa, InstanceDispatch* table);
    // Look a function up by name in the table, nullptr when it is not in there. Safe with globalLock held, unlike
    // vkGetInstanceProcAddr and vkGetDeviceProcAddr: newer loaders take a lock of their own in these two, in vkCreateSwapchainKHR
    // and in all functions for surfaces. A thread in vkCreateDevice holds that lock while it waits for globalLock, so calling
    // one of them with globalLock held can freeze the game.
    PFN_vkVoidFunction findInstanceFunction(const InstanceDispatch& table, const char* name);
    PFN_vkVoidFunction findDeviceFunction(const DeviceDispatch& table, const char* name);
    void fillDispatchTableDevice(VkDevice device, PFN_vkGetDeviceProcAddr gdpa, DeviceDispatch* table);

} // namespace vkBasalt

#undef FORVKFUNC
#undef VK_INSTANCE_FUNCS
#undef VK_DEVICE_FUNCS
