#include "vkdispatch.hpp"

#include "vkfuncs.hpp"
#include <cstring>
#include <vulkan/vulkan_core.h>

namespace vkBasalt
{

    void fillDispatchTableInstance(VkInstance instance, PFN_vkGetInstanceProcAddr gipa, InstanceDispatch* table)
    {
        table->GetInstanceProcAddr = gipa;
#define FORVKFUNC(func) \
    do { \
        if (!table->func) table->func = (PFN_vk##func) gipa(instance, "vk" #func); \
    } while (false);
        VK_INSTANCE_FUNCS
#undef FORVKFUNC
    }

    PFN_vkVoidFunction findInstanceFunction(const InstanceDispatch& table, const char* name)
    {
#define FORVKFUNC(func) \
    if (std::strcmp(name, "vk" #func) == 0) return reinterpret_cast<PFN_vkVoidFunction>(table.func);
        VK_INSTANCE_FUNCS
#undef FORVKFUNC
        return nullptr;
    }

    PFN_vkVoidFunction findDeviceFunction(const DeviceDispatch& table, const char* name)
    {
#define FORVKFUNC(func) \
    if (std::strcmp(name, "vk" #func) == 0) return reinterpret_cast<PFN_vkVoidFunction>(table.func);
        VK_DEVICE_FUNCS
#undef FORVKFUNC
        return nullptr;
    }

    void fillDispatchTableDevice(VkDevice device, PFN_vkGetDeviceProcAddr gdpa, DeviceDispatch* table)
    {
        table->GetDeviceProcAddr = gdpa;
#define FORVKFUNC(func) \
    do { \
        if (!table->func) table->func = (PFN_vk##func) gdpa(device, "vk" #func); \
    } while (false);
        VK_DEVICE_FUNCS
#undef FORVKFUNC
    }

} // namespace vkBasalt

#undef VK_INSTANCE_FUNCS
#undef VK_DEVICE_FUNCS
