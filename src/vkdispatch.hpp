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
    // Looks a function up by name in the table, nullptr when it is not in there. Unlike vkGetInstanceProcAddr this is safe with
    // globalLock held: newer loaders take their own lock in there, which another thread holds while it waits for globalLock
    // in vkCreateDevice.
    PFN_vkVoidFunction findInstanceFunction(const InstanceDispatch& table, const char* name);
    void fillDispatchTableDevice(VkDevice device, PFN_vkGetDeviceProcAddr gdpa, DeviceDispatch* table);

} // namespace vkBasalt

#undef FORVKFUNC
#undef VK_INSTANCE_FUNCS
#undef VK_DEVICE_FUNCS
