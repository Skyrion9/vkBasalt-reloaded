#include "vkdispatch.hpp"
#include <sys/types.h>
#include <vulkan/vk_layer.h>
#include <vulkan/vk_platform.h>
#include <vulkan/vulkan_core.h>
#include <vulkan/vulkan_wayland.h>
#include <sys/stat.h>
#include <unistd.h>
#define VK_USE_PLATFORM_WAYLAND_KHR
#include "vulkan_include.hpp"
#include "bug_report.hpp"

#include <cstdint>
#include <iterator>
#include <mutex>
#include <vector>
#include <unordered_map>
#include <chrono>
#include <string>
#include <memory>
#include <cstring>
#include <algorithm>
#include <span>
#include <cstdlib>

#ifdef VK_USE_PLATFORM_WAYLAND_KHR
#include "keyboard_input_wayland.hpp"
#include "surface_color.hpp"
#endif

#include "util.hpp"
#include "keyboard_input.hpp"
#include "keyboard_input_x11.hpp"
#include "hotkey_manager.hpp"
#include "imgui_overlay.hpp"
#include "overlay_manager.hpp"
#include "effect_chain.hpp"
#include "logical_device.hpp"
#include "logical_swapchain.hpp"
#include "image_view.hpp"
#include "pipeline_cache.hpp"
#include "command_buffer.hpp"
#include "config.hpp"
#include "fake_swapchain.hpp"
#include "hdr_output.hpp"
#include "screenshot.hpp"
#include "shader_sources.hpp"
#include "fp16_benchmark.hpp"
#include "format.hpp"
#include "logger.hpp"
#include "queue_lock.hpp"
#include "fake_image_tracker.hpp"
#include "layer_globals.hpp"
#include "hooks_image.hpp"
#include "hooks_surface.hpp"
#include "test_hooks.hpp"
#include "hdr_detect.hpp"

#define VKBASALT_NAME "VK_LAYER_VKBASALT_RELOADED_post_processing"

#if defined(__GNUC__) && __GNUC__ >= 4
#define VK_BASALT_EXPORT __attribute__((visibility("default")))
#else
#error "Unsupported platform!"
#endif

namespace vkBasalt
{
    Logger& Logger::s_instance = *new Logger(); // never destroyed, see deviceMap
    pid_t g_layer_init_pid = 0;

    static OverlayManager& g_overlayManager = *new OverlayManager(); // never destroyed, see deviceMap

#ifdef _GCC_
    using scoped_lock __attribute__((unused)) = std::lock_guard<std::mutex>;
#else
    using scoped_lock = std::scoped_lock<std::mutex>;
#endif

    static void ensureConfig()
    {
        if (pConfig == nullptr) {
            std::scoped_lock l(globalLock);
            if (pConfig == nullptr) {
                pConfig = std::make_shared<Config>();
            }
        }
    }


    VkResult VKAPI_CALL vkBasalt_CreateInstance(
        const VkInstanceCreateInfo* pCreateInfo, const VkAllocationCallbacks* pAllocator, VkInstance* pInstance)
    {
        if (g_layer_init_pid == 0) {
            g_layer_init_pid = getpid();
        }
        auto* layerCreateInfo = (VkLayerInstanceCreateInfo*) pCreateInfo->pNext;
        // step through the chain of pNext until we get to the link info
        while (layerCreateInfo
               && (layerCreateInfo->sType != VK_STRUCTURE_TYPE_LOADER_INSTANCE_CREATE_INFO
                   || layerCreateInfo->function != VK_LAYER_LINK_INFO)) {
            layerCreateInfo = (VkLayerInstanceCreateInfo*) layerCreateInfo->pNext;
        }
        Logger::trace("vkCreateInstance ENTERED");
        if (pCreateInfo) rememberApplication(pCreateInfo->pApplicationInfo);

        if (pCreateInfo && pCreateInfo->pApplicationInfo) {
            Logger::info(
                "vkCreateInstance: Game requested API version "
                + std::to_string(VK_API_VERSION_MAJOR(pCreateInfo->pApplicationInfo->apiVersion)) + "."
                + std::to_string(VK_API_VERSION_MINOR(pCreateInfo->pApplicationInfo->apiVersion)));
        } else {
            Logger::info("vkCreateInstance: Game requested API version (null pApplicationInfo, defaulting to 1.0)");
        }

        if (layerCreateInfo == nullptr) {
            Logger::err("vkCreateInstance FAILED: No loader instance create info");
            return VK_ERROR_INITIALIZATION_FAILED;
        }

        // 1. Get the function pointer FIRST
        PFN_vkGetInstanceProcAddr gpa = layerCreateInfo->u.pLayerInfo->pfnNextGetInstanceProcAddr;

        // 2. Move chain on for next layer
        auto* nextLayerInfo           = layerCreateInfo->u.pLayerInfo->pNext;
        layerCreateInfo->u.pLayerInfo = nextLayerInfo;
        auto createFunc               = reinterpret_cast<PFN_vkCreateInstance>(gpa(VK_NULL_HANDLE, "vkCreateInstance"));
        VkInstanceCreateInfo modifiedCreateInfo = *pCreateInfo;

        std::vector<const char*> enabledExtensionNames;
        if (modifiedCreateInfo.enabledExtensionCount) {
            enabledExtensionNames = std::vector<const char*>(
                modifiedCreateInfo.ppEnabledExtensionNames,
                modifiedCreateInfo.ppEnabledExtensionNames + modifiedCreateInfo.enabledExtensionCount);
        }

        // Always attempt to inject VK_EXT_swapchain_colorspace for AutoHDR.
        addUniqueCString(enabledExtensionNames, "VK_EXT_swapchain_colorspace");
        // VK_EXT_swapchain_colorspace strictly requires VK_KHR_surface. If the game/loader didn't explicitly add it,
        // The validation layer will flag VUID-vkCreateInstance-ppEnabledExtensionNames-01388.
        addUniqueCString(enabledExtensionNames, "VK_KHR_surface");

        modifiedCreateInfo.ppEnabledExtensionNames = enabledExtensionNames.data();
        modifiedCreateInfo.enabledExtensionCount   = enabledExtensionNames.size();

        // Advertise Vulkan 1.3 downstream.DXVK's HDR path and vkBasalt's HDR swapchain mutation rely on this.
        VkApplicationInfo appInfo{};
        if (modifiedCreateInfo.pApplicationInfo) {
            appInfo = *(modifiedCreateInfo.pApplicationInfo);
            if (appInfo.apiVersion < VK_API_VERSION_1_3) {
                appInfo.apiVersion = VK_API_VERSION_1_3;
            }
        } else {
            appInfo.sType              = VK_STRUCTURE_TYPE_APPLICATION_INFO;
            appInfo.pNext              = nullptr;
            appInfo.pApplicationName   = nullptr;
            appInfo.applicationVersion = 0;
            appInfo.pEngineName        = nullptr;
            appInfo.engineVersion      = 0;
            appInfo.apiVersion         = VK_API_VERSION_1_3;
        }
        modifiedCreateInfo.pApplicationInfo = &appInfo;

        Logger::info("vkCreateInstance: Calling next layer's vkCreateInstance (with colorspace ext)...");
        VkResult ret = createFunc(&modifiedCreateInfo, pAllocator, pInstance);

        bool supportsSwapchainColorspace = true;
        if (ret == VK_ERROR_EXTENSION_NOT_PRESENT) {
            Logger::warn("VK_EXT_swapchain_colorspace not supported by driver, retrying without it...");
            // Remove it and retry
            enabledExtensionNames.erase(
                std::remove_if(
                    enabledExtensionNames.begin(), enabledExtensionNames.end(),
                    [](const char* ext) { return std::strcmp(ext, "VK_EXT_swapchain_colorspace") == 0; }),
                enabledExtensionNames.end());
            modifiedCreateInfo.ppEnabledExtensionNames = enabledExtensionNames.data();
            modifiedCreateInfo.enabledExtensionCount   = enabledExtensionNames.size();
            layerCreateInfo->u.pLayerInfo              = nextLayerInfo; // the layers below advanced it already
            ret                                        = createFunc(&modifiedCreateInfo, pAllocator, pInstance);
            supportsSwapchainColorspace                = false;
        }

        if (ret != VK_SUCCESS) {
            Logger::err("vkCreateInstance FAILED with VkResult: " + std::to_string(static_cast<int>(ret)));
            return ret;
        }
        Logger::info("vkCreateInstance SUCCEEDED");

        // fetch our own dispatch table for the functions we need, into the next layer
        InstanceDispatch dispatchTable;
        fillDispatchTableInstance(*pInstance, gpa, &dispatchTable);

        // store the table by key
        {
            std::scoped_lock l(globalLock);
            rememberSurfaceFunctions(*pInstance, gpa);
            instanceDispatchMap[GetKey(*pInstance)]   = dispatchTable;
            instanceMap[GetKey(*pInstance)]           = *pInstance;
            instanceVersionMap[GetKey(*pInstance)]    = appInfo.apiVersion;
            instanceColorspaceMap[GetKey(*pInstance)] = supportsSwapchainColorspace;
        }

        Logger::info(
            "vkCreateInstance RETURNING success to app, instance="
            + std::to_string(reinterpret_cast<uintptr_t>(*pInstance))
            + ", colorspaceExt=" + std::to_string(supportsSwapchainColorspace)
            + ", usedApiVersion=" + std::to_string(VK_API_VERSION_MAJOR(appInfo.apiVersion)) + "."
            + std::to_string(VK_API_VERSION_MINOR(appInfo.apiVersion)) + "."
            + std::to_string(VK_API_VERSION_PATCH(appInfo.apiVersion)));

        return ret;
    }

    void VKAPI_CALL vkBasalt_DestroyInstance(VkInstance instance, const VkAllocationCallbacks* pAllocator)
    {
        Logger::trace("vkDestroyInstance ENTERED, instance=" + std::to_string(reinterpret_cast<uintptr_t>(instance)));

        if (!instance) return;
        std::scoped_lock l(globalLock);
        Logger::trace("vkDestroyInstance");
        // Don't shutdownWaylandInput() here. Games with launchers (Naraka/NEAC) destroy the launcher instance and create a new one for
        // the main game. Destroying Wayland input here kills hotkeys for the main game instance.
        // The key is read from inside the instance, so take it before the driver frees it
        void* key                      = GetKey(instance);
        InstanceDispatch dispatchTable = instanceDispatchMap[key];
        dispatchTable.DestroyInstance(instance, pAllocator);
        instanceDispatchMap.erase(key);
        instanceMap.erase(key);
        instanceVersionMap.erase(key);
        instanceColorspaceMap.erase(key);
    }

    VkResult VKAPI_CALL vkBasalt_CreateDevice(
        VkPhysicalDevice physicalDevice,
        const VkDeviceCreateInfo* pCreateInfo,
        const VkAllocationCallbacks* pAllocator,
        VkDevice* pDevice)
    {
        Logger::trace(
            "vkCreateDevice ENTERED, physicalDevice=" + std::to_string(reinterpret_cast<uintptr_t>(physicalDevice)));
        std::scoped_lock l(globalLock);
        Logger::trace("vkCreateDevice");
        auto* layerCreateInfo = (VkLayerDeviceCreateInfo*) pCreateInfo->pNext;

        // step through the chain of pNext until we get to the link info
        while (layerCreateInfo
               && (layerCreateInfo->sType != VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO
                   || layerCreateInfo->function != VK_LAYER_LINK_INFO)) {
            layerCreateInfo = (VkLayerDeviceCreateInfo*) layerCreateInfo->pNext;
        }

        if (layerCreateInfo == nullptr) {
            // No loader instance create info
            return VK_ERROR_INITIALIZATION_FAILED;
        }

        PFN_vkGetInstanceProcAddr gipa = layerCreateInfo->u.pLayerInfo->pfnNextGetInstanceProcAddr;
        PFN_vkGetDeviceProcAddr gdpa   = layerCreateInfo->u.pLayerInfo->pfnNextGetDeviceProcAddr;
        // move chain on for next layer
        layerCreateInfo->u.pLayerInfo = layerCreateInfo->u.pLayerInfo->pNext;

        // vkCreateDevice is not a global command: with a null instance the next layer may return null for it.
        auto createFunc =
            reinterpret_cast<PFN_vkCreateDevice>(gipa(instanceMap[GetKey(physicalDevice)], "vkCreateDevice"));
        if (createFunc == nullptr) return VK_ERROR_INITIALIZATION_FAILED;

        // A device without a graphics queue (video encoders, compute libraries inside the game) can't run the effects. It stays
        // exactly as the program asked for it.
        uint32_t familyCount = 0;
        instanceDispatchMap[GetKey(physicalDevice)].GetPhysicalDeviceQueueFamilyProperties(
            physicalDevice, &familyCount, nullptr);
        std::vector<VkQueueFamilyProperties> families(familyCount);
        instanceDispatchMap[GetKey(physicalDevice)].GetPhysicalDeviceQueueFamilyProperties(
            physicalDevice, &familyCount, families.data());
        const std::span askedQueues(pCreateInfo->pQueueCreateInfos, pCreateInfo->queueCreateInfoCount);
        if (std::ranges::none_of(askedQueues, [&](const VkDeviceQueueCreateInfo& asked) {
                return asked.queueFamilyIndex < familyCount
                       && (families[asked.queueFamilyIndex].queueFlags & VK_QUEUE_GRAPHICS_BIT);
            })) {
            const VkResult ret = createFunc(physicalDevice, pCreateInfo, pAllocator, pDevice);
            if (ret != VK_SUCCESS) return ret;
            auto untouched            = std::make_shared<LogicalDevice>();
            untouched->vki            = instanceDispatchMap[GetKey(physicalDevice)];
            untouched->device         = *pDevice;
            untouched->physicalDevice = physicalDevice;
            untouched->instance       = instanceMap[GetKey(physicalDevice)];
            fillDispatchTableDevice(*pDevice, gdpa, &untouched->vkd);
            deviceMap[GetKey(*pDevice)] = untouched;
            Logger::info("a device without a graphics queue: no effects there");
            return VK_SUCCESS;
        }

        // check and activate extentions
        uint32_t extensionCount = 0;

        instanceDispatchMap[GetKey(physicalDevice)].EnumerateDeviceExtensionProperties(
            physicalDevice, nullptr, &extensionCount, nullptr);
        std::vector<VkExtensionProperties> extensionProperties(extensionCount);
        instanceDispatchMap[GetKey(physicalDevice)].EnumerateDeviceExtensionProperties(
            physicalDevice, nullptr, &extensionCount, extensionProperties.data());

        bool supportsMutableFormat = false;
        bool supportsHdrMetadata   = false;
        bool hasFloat16Int8Ext     = false;
        for (VkExtensionProperties properties : extensionProperties) {
            if (properties.extensionName == std::string("VK_KHR_shader_float16_int8")) hasFloat16Int8Ext = true;
            if (properties.extensionName == std::string("VK_KHR_swapchain_mutable_format")) {
                Logger::debug("device supports VK_KHR_swapchain_mutable_format");
                supportsMutableFormat = true;
            } else if (properties.extensionName == std::string("VK_EXT_hdr_metadata")) {
                Logger::debug("device supports VK_EXT_hdr_metadata");
                supportsHdrMetadata = true;
            }
        }

        VkPhysicalDeviceProperties deviceProps;
        instanceDispatchMap[GetKey(physicalDevice)].GetPhysicalDeviceProperties(physicalDevice, &deviceProps);

        VkDeviceCreateInfo modifiedCreateInfo = *pCreateInfo;
        std::vector<const char*> enabledExtensionNames;
        if (modifiedCreateInfo.enabledExtensionCount) {
            enabledExtensionNames = std::vector<const char*>(
                modifiedCreateInfo.ppEnabledExtensionNames,
                modifiedCreateInfo.ppEnabledExtensionNames + modifiedCreateInfo.enabledExtensionCount);
        }

        if (supportsMutableFormat) {
            Logger::debug("activating mutable_format");
            addUniqueCString(enabledExtensionNames, "VK_KHR_swapchain_mutable_format");
        }
        if (supportsHdrMetadata) {
            Logger::debug("activating hdr_metadata");
            addUniqueCString(enabledExtensionNames, "VK_EXT_hdr_metadata");
        }
        if (deviceProps.apiVersion < VK_API_VERSION_1_2
            || instanceVersionMap[GetKey(physicalDevice)] < VK_API_VERSION_1_2) {
            addUniqueCString(enabledExtensionNames, "VK_KHR_image_format_list");
        }

        // FP16 shader variants (see pickFp16Shader) need shaderFloat16, which the app rarely enables, so query it
        // here and enable it below. The instance is always 1.3 (vkBasalt_CreateInstance raises it), so the device
        // version decides: 1.2 has it in core, 1.1 needs VK_KHR_shader_float16_int8. VKBASALT_FP16=0 leaves the
        // device exactly as the app created it.
        bool supportsFloat16    = false;
        const char* fp16Env     = std::getenv("VKBASALT_FP16");
        const bool fp16Disabled = fp16Env && fp16Env[0] == '0';
        auto& vkiPhys           = instanceDispatchMap[GetKey(physicalDevice)];
        if (!fp16Disabled && vkiPhys.GetPhysicalDeviceFeatures2 && deviceProps.apiVersion >= VK_API_VERSION_1_1
            && (deviceProps.apiVersion >= VK_API_VERSION_1_2 || hasFloat16Int8Ext)) {
            VkPhysicalDeviceShaderFloat16Int8Features f16Query{
                .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_FLOAT16_INT8_FEATURES};
            VkPhysicalDeviceFeatures2 query{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &f16Query};
            vkiPhys.GetPhysicalDeviceFeatures2(physicalDevice, &query);
            supportsFloat16 = f16Query.shaderFloat16 == VK_TRUE;
        }
        Logger::debug("shaderFloat16 " + std::string(supportsFloat16 ? "supported, enabling" : "not used"));
        if (supportsFloat16 && deviceProps.apiVersion < VK_API_VERSION_1_2) {
            addUniqueCString(enabledExtensionNames, "VK_KHR_shader_float16_int8");
        }
        modifiedCreateInfo.ppEnabledExtensionNames = enabledExtensionNames.data();
        modifiedCreateInfo.enabledExtensionCount   = enabledExtensionNames.size();

        // Active needed Features
        VkPhysicalDeviceFeatures deviceFeatures = {};
        if (modifiedCreateInfo.pEnabledFeatures) {
            deviceFeatures = *(modifiedCreateInfo.pEnabledFeatures);
        }
        // Only what the GPU has: vkCreateDevice fails with VK_ERROR_FEATURE_NOT_PRESENT for anything else, and the game with it.
        VkPhysicalDeviceVulkanMemoryModelFeatures memModelQuery{
            .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_MEMORY_MODEL_FEATURES};
        VkPhysicalDeviceFeatures2 supported{
            .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &memModelQuery};
        const bool canAsk = vkiPhys.GetPhysicalDeviceFeatures2 != nullptr;
        if (canAsk) vkiPhys.GetPhysicalDeviceFeatures2(physicalDevice, &supported);
        const bool supportsGather       = !canAsk || supported.features.shaderImageGatherExtended == VK_TRUE;
        const bool supportsStorageWrite = !canAsk || supported.features.shaderStorageImageWriteWithoutFormat == VK_TRUE;
        const bool supportsDeviceScope  = !canAsk || memModelQuery.vulkanMemoryModelDeviceScope == VK_TRUE;
        if (!supportsGather) Logger::warn("the GPU has no shaderImageGatherExtended, some effects may not work");
        if (!supportsStorageWrite)
            Logger::warn("the GPU can't write images without a format, CMAA2 and Auto HDR may not work");
        if (!supportsDeviceScope) Logger::warn("the GPU has no device scope atomics, CMAA2 and Auto HDR may not work");
        if (supportsGather) deviceFeatures.shaderImageGatherExtended = VK_TRUE;
        if (supportsStorageWrite) deviceFeatures.shaderStorageImageWriteWithoutFormat = VK_TRUE;

        // VUID-VkDeviceCreateInfo-pNext-00373: pEnabledFeatures must be NULL when Features2 is chained.
        // zink/Mesa chain Features2 with a long feature list, so patch it in place. Both bits we force
        // are Vulkan 1.0 core features and live in Features2::features.
        // The chain belongs to the app, so every field changed below is put back after vkCreateDevice.
        std::vector<std::pair<VkBool32*, VkBool32>> appFields;
        const auto setAppField = [&](VkBool32& field) {
            appFields.emplace_back(&field, field);
            field = VK_TRUE;
        };
        bool patchedFeatures2 = false;
        for (auto* s = reinterpret_cast<VkBaseOutStructure*>(const_cast<void*>(modifiedCreateInfo.pNext)); s;
             s       = s->pNext) {
            if (s->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2) {
                auto* f2 = reinterpret_cast<VkPhysicalDeviceFeatures2*>(s);
                if (supportsGather) setAppField(f2->features.shaderImageGatherExtended);
                if (supportsStorageWrite) setAppField(f2->features.shaderStorageImageWriteWithoutFormat);
                patchedFeatures2 = true;
                break;
            }
        }
        modifiedCreateInfo.pEnabledFeatures = patchedFeatures2 ? nullptr : &deviceFeatures;

        if (supportsFloat16) {
            // Set the bit in a struct the app already chains: adding a separate Float16Int8 struct next to
            // Vulkan12Features is invalid (VUID-VkDeviceCreateInfo-pNext-02830), and so is a duplicate struct.
            bool patchedFloat16 = false;
            for (auto* s = reinterpret_cast<VkBaseOutStructure*>(const_cast<void*>(modifiedCreateInfo.pNext)); s;
                 s       = s->pNext) {
                if (s->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES) {
                    setAppField(reinterpret_cast<VkPhysicalDeviceVulkan12Features*>(s)->shaderFloat16);
                    patchedFloat16 = true;
                    break;
                }
                if (s->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_FLOAT16_INT8_FEATURES) {
                    setAppField(reinterpret_cast<VkPhysicalDeviceShaderFloat16Int8Features*>(s)->shaderFloat16);
                    patchedFloat16 = true;
                    break;
                }
            }
            if (!patchedFloat16) {
                // Safe to use static here because globalLock is held at the top of vkBasalt_CreateDevice
                static VkPhysicalDeviceShaderFloat16Int8Features s_float16Features{};
                s_float16Features = {
                    .sType         = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_FLOAT16_INT8_FEATURES,
                    .pNext         = const_cast<void*>(modifiedCreateInfo.pNext),
                    .shaderFloat16 = VK_TRUE};
                modifiedCreateInfo.pNext = &s_float16Features;
            }
        }

        // Force enable vulkanMemoryModelDeviceScope to prevent VUID-RuntimeSpirv-vulkanMemoryModel-06265.
        // Some of our shaders use atomic operations with Device scope.
        bool foundMemModel   = false;
        void** appendedToApp = nullptr;

        // Safely cast away constness from pNext to walk and potentially modify the chain
        void** ppNext               = const_cast<void**>(&modifiedCreateInfo.pNext);
        VkBaseOutStructure* current = reinterpret_cast<VkBaseOutStructure*>(*ppNext);

        while (supportsDeviceScope && current) {
            if (current->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_MEMORY_MODEL_FEATURES) {
                auto* existing = reinterpret_cast<VkPhysicalDeviceVulkanMemoryModelFeatures*>(current);
                setAppField(existing->vulkanMemoryModelDeviceScope);
                foundMemModel = true;
                break;
            }
            if (current->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES) {
                auto* existing = reinterpret_cast<VkPhysicalDeviceVulkan12Features*>(current);
                setAppField(existing->vulkanMemoryModelDeviceScope);
                foundMemModel = true;
                break;
            }
            ppNext  = reinterpret_cast<void**>(&current->pNext);
            current = current->pNext;
        }

        if (supportsDeviceScope && !foundMemModel) {
            // Safe to use static here because globalLock is held at the top of vkBasalt_CreateDevice
            static VkPhysicalDeviceVulkanMemoryModelFeatures s_memModelFeatures{};
            s_memModelFeatures.sType             = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_MEMORY_MODEL_FEATURES;
            s_memModelFeatures.pNext             = nullptr;
            s_memModelFeatures.vulkanMemoryModel = VK_TRUE;
            s_memModelFeatures.vulkanMemoryModelDeviceScope = VK_TRUE;
            *ppNext                                         = &s_memModelFeatures;
            if (ppNext != const_cast<void**>(&modifiedCreateInfo.pNext)) appendedToApp = ppNext;
        }

        VkResult ret = createFunc(physicalDevice, &modifiedCreateInfo, pAllocator, pDevice);

        for (auto it = appFields.rbegin(); it != appFields.rend(); ++it)
            *it->first = it->second;
        if (appendedToApp) *appendedToApp = nullptr;

        if (ret != VK_SUCCESS) return ret;

        std::shared_ptr<LogicalDevice> pLogicalDevice = std::make_shared<LogicalDevice>();
        pLogicalDevice->vki                           = instanceDispatchMap[GetKey(physicalDevice)];
        pLogicalDevice->device                        = *pDevice;
        pLogicalDevice->physicalDevice                = physicalDevice;
        pLogicalDevice->instance                      = instanceMap[GetKey(physicalDevice)];
        pLogicalDevice->queue                         = VK_NULL_HANDLE;
        pLogicalDevice->queueFamilyIndex              = 0;
        pLogicalDevice->commandPool                   = VK_NULL_HANDLE;
        pLogicalDevice->supportsMutableFormat         = supportsMutableFormat;
        pLogicalDevice->supportsSwapchainColorspace   = instanceColorspaceMap[GetKey(pLogicalDevice->instance)];
        pLogicalDevice->supportsHdrMetadata           = supportsHdrMetadata;
        pLogicalDevice->supportsFloat16               = supportsFloat16;
        pLogicalDevice->physicalDeviceProperties      = deviceProps;

        fillDispatchTableDevice(*pDevice, gdpa, &pLogicalDevice->vkd);

        uint32_t count = 0;

        pLogicalDevice->vki.GetPhysicalDeviceQueueFamilyProperties(pLogicalDevice->physicalDevice, &count, nullptr);

        std::vector<VkQueueFamilyProperties> queueProperties(count);

        pLogicalDevice->vki.GetPhysicalDeviceQueueFamilyProperties(
            pLogicalDevice->physicalDevice, &count, queueProperties.data());
        for (uint32_t i = 0; i < pCreateInfo->queueCreateInfoCount; i++) {
            auto& queueInfo = pCreateInfo->pQueueCreateInfos[i];
            if ((queueProperties[queueInfo.queueFamilyIndex].queueFlags & VK_QUEUE_GRAPHICS_BIT)) {
                pLogicalDevice->vkd.GetDeviceQueue(
                    pLogicalDevice->device, queueInfo.queueFamilyIndex, 0, &pLogicalDevice->queue);

                VkCommandPoolCreateInfo commandPoolCreateInfo;
                commandPoolCreateInfo.sType            = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
                commandPoolCreateInfo.pNext            = nullptr;
                commandPoolCreateInfo.flags            = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
                commandPoolCreateInfo.queueFamilyIndex = queueInfo.queueFamilyIndex;

                Logger::debug("Found graphics capable queue");
                pLogicalDevice->vkd.CreateCommandPool(
                    pLogicalDevice->device, &commandPoolCreateInfo, nullptr, &pLogicalDevice->commandPool);
                pLogicalDevice->queueFamilyIndex = queueInfo.queueFamilyIndex;

                // Cache timestamp capabilities from the queue we actually submit to. deviceProps was
                // already fetched above, so timestampPeriod needs no extra driver call.
                pLogicalDevice->timestampValidBits = queueProperties[queueInfo.queueFamilyIndex].timestampValidBits;
                pLogicalDevice->timestampPeriod    = deviceProps.limits.timestampPeriod;
                Logger::debug(
                    "Timestamp queries: validBits=" + std::to_string(pLogicalDevice->timestampValidBits)
                    + " period=" + std::to_string(pLogicalDevice->timestampPeriod) + " ns/tick");
                initializeDispatchTable(pLogicalDevice->queue, pLogicalDevice->device);

                break;
            }
        }

        if (!pLogicalDevice->queue) Logger::err("Did not find a graphics queue!");
        installQueueLock(pLogicalDevice.get());
        countSubmitsForTest(pLogicalDevice->vkd); // after the lock, so it only counts the layer's own submits
        // Cache memory properties before any fork so ImGui can use them without calling vkGetPhysicalDeviceMemoryProperties through the loader
        pLogicalDevice->vki.GetPhysicalDeviceMemoryProperties(
            pLogicalDevice->physicalDevice, &pLogicalDevice->memoryProperties);

        // Initialize pipeline cache (loaded from disk, saved on device destroy)
        pLogicalDevice->pipelineCachePath   = getPipelineCachePath(pLogicalDevice->physicalDevice, pLogicalDevice->vki);
        VkPipelineCacheCreateInfo cacheInfo = {};
        cacheInfo.sType                     = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO;
        std::vector<uint8_t> cacheData      = loadPipelineCacheData(pLogicalDevice->pipelineCachePath);
        if (!cacheData.empty()) {
            cacheInfo.initialDataSize = cacheData.size();
            cacheInfo.pInitialData    = cacheData.data();
        }
        pLogicalDevice->vkd.CreatePipelineCache(
            pLogicalDevice->device, &cacheInfo, nullptr, &pLogicalDevice->pipelineCache);
        if (pLogicalDevice->supportsFloat16) {
            pLogicalDevice->fp16Result          = loadFp16Result(pLogicalDevice->physicalDeviceProperties);
            pLogicalDevice->fp16AutoTestPending = !pLogicalDevice->fp16Result;
            if (pLogicalDevice->fp16Result) Logger::debug("FP16 test: using the saved result");
        }
        deviceMap[GetKey(*pDevice)] = pLogicalDevice;
        return VK_SUCCESS;
    }

    void VKAPI_CALL vkBasalt_DestroyDevice(VkDevice device, const VkAllocationCallbacks* pAllocator)
    {
        if (!device) return;

        std::scoped_lock l(globalLock);

        Logger::trace("vkDestroyDevice");

        // The key is read from inside the device, so take it before the driver frees it
        void* key                     = GetKey(device);
        LogicalDevice* pLogicalDevice = deviceMap[key].get();
        finishScreenshots(pLogicalDevice);

        // Some games destroy the device while a swapchain still exists. Our part of it holds a pointer to this device, so it
        // has to go first, or the next present walks into freed memory.
        for (auto it = swapchainMap.begin(); it != swapchainMap.end();) {
            LogicalSwapchain* pLogicalSwapchain = it->second.get();
            if (pLogicalSwapchain->pLogicalDevice != pLogicalDevice) {
                ++it;
                continue;
            }
            Logger::warn("swapchain was not destroyed before its device");
            pLogicalDevice->vkd.QueueWaitIdle(pLogicalDevice->queue);
            unregisterFakeImageUsages(pLogicalSwapchain->fakeImages);
            unregisterFakeImageUsages(pLogicalSwapchain->images);
            if (pLogicalSwapchain->rebuildFence != VK_NULL_HANDLE) {
                pLogicalDevice->vkd.DestroyFence(device, pLogicalSwapchain->rebuildFence, nullptr);
                pLogicalSwapchain->rebuildFence = VK_NULL_HANDLE;
            }
            pLogicalSwapchain->destroy();
            g_overlayManager.destroyOverlay(pLogicalDevice, it->first);
            it = swapchainMap.erase(it);
        }

        if (pLogicalDevice->fp16Bench) pLogicalDevice->fp16Bench->releaseGpuResources(); // waits for its own fence
        destroyTestPicture(pLogicalDevice);
        // Save pipeline cache to disk before destroying
        savePipelineCacheData(
            device, pLogicalDevice->vkd, pLogicalDevice->pipelineCache, pLogicalDevice->pipelineCachePath);

        if (pLogicalDevice->pipelineCache != VK_NULL_HANDLE) {
            pLogicalDevice->vkd.DestroyPipelineCache(device, pLogicalDevice->pipelineCache, nullptr);
            pLogicalDevice->pipelineCache = VK_NULL_HANDLE;
        }

        if (pLogicalDevice->commandPool != VK_NULL_HANDLE) {
            Logger::debug("DestroyCommandPool");
            // Created without the app's allocator, so it has to be destroyed without it
            pLogicalDevice->vkd.DestroyCommandPool(device, pLogicalDevice->commandPool, nullptr);
        }

        removeQueueLock(pLogicalDevice);
        pLogicalDevice->vkd.DestroyDevice(device, pAllocator);

        deviceMap.erase(key);
    }

    // Call it without globalLock, see findInstanceFunction
    static std::vector<VkSurfaceFormatKHR> querySurfaceFormats(LogicalDevice* pLogicalDevice, VkSurfaceKHR surface)
    {
        uint32_t count = 0;
        pLogicalDevice->vki.GetPhysicalDeviceSurfaceFormatsKHR(
            pLogicalDevice->physicalDevice, surface, &count, nullptr);
        std::vector<VkSurfaceFormatKHR> formats(count);
        pLogicalDevice->vki.GetPhysicalDeviceSurfaceFormatsKHR(
            pLogicalDevice->physicalDevice, surface, &count, formats.data());
        formats.resize(count);
        return formats;
    }

    // Best HDR format the surface offers for Auto HDR, by preference: HDR10 PQ (A2B10G10R10, then A2R10G10B10), scRGB,
    // HLG, BT.2020 linear, Display P3 linear. format is VK_FORMAT_UNDEFINED when the surface offers none of them.
    static VkSurfaceFormatKHR pickAutoHdrSurfaceFormat(const std::vector<VkSurfaceFormatKHR>& surfaceFormats)
    {
        struct HdrTarget
        {
            VkFormat format;
            VkColorSpaceKHR colorSpace;
            int priority; // lower is better
        };
        HdrTarget bestTarget = {
            .format = VK_FORMAT_UNDEFINED, .colorSpace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR, .priority = 999};

        for (const auto& f : surfaceFormats) {
            int prio = 999;
            // 1. HDR10 PQ (10 bit) - Standard for HDR TVs/Monitors
            // Prefer A2B10G10R10 (Rgb10A2) because our compute shaders (HdrDebugEffect) are compiled expecting this format for storage images.
            // Using A2R10G10B10 causes Undefined-Value-StorageImage-FormatMismatch-ImageView validation warnings.
            if (f.colorSpace == VK_COLOR_SPACE_HDR10_ST2084_EXT && f.format == VK_FORMAT_A2B10G10R10_UNORM_PACK32) {
                prio = 1;
            }
            // 2. HDR 10 PQ (10 bit) - ARGB
            else if (
                f.colorSpace == VK_COLOR_SPACE_HDR10_ST2084_EXT && f.format == VK_FORMAT_A2R10G10B10_UNORM_PACK32) {
                prio = 2;
            }
            // 3. scRGB (FP16 linear) - Standard Windows HDR path
            else if (
                f.colorSpace == VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT && f.format == VK_FORMAT_R16G16B16A16_SFLOAT) {
                prio = 3;
            }
            // 4. HLG (10 bit) - Broadcast standard
            else if (
                f.colorSpace == VK_COLOR_SPACE_HDR10_HLG_EXT
                && (f.format == VK_FORMAT_A2B10G10R10_UNORM_PACK32 || f.format == VK_FORMAT_A2R10G10B10_UNORM_PACK32)) {
                prio = 4;
            }
            // 5. BT.2020 Linear (FP16 linear) - Wide Gamut Linear
            else if (f.colorSpace == VK_COLOR_SPACE_BT2020_LINEAR_EXT && f.format == VK_FORMAT_R16G16B16A16_SFLOAT) {
                prio = 5;
            }
            // 6. Display P3 Linear (FP16 linear) - Wide Gamut Linear
            else if (
                f.colorSpace == VK_COLOR_SPACE_DISPLAY_P3_LINEAR_EXT && f.format == VK_FORMAT_R16G16B16A16_SFLOAT) {
                prio = 6;
            }
            // Test only: VKBASALT_TEST_AUTOHDR_TARGET=<VkColorSpaceKHR> converts to that color space, as if the surface
            // offered no better one
            static const char* testTarget = std::getenv("VKBASALT_TEST_AUTOHDR_TARGET");
            if (testTarget && f.colorSpace != std::atoi(testTarget)) continue;
            if (prio < bestTarget.priority) {
                bestTarget = {.format = f.format, .colorSpace = f.colorSpace, .priority = prio};
            }
        }
        return {.format = bestTarget.format, .colorSpace = bestTarget.colorSpace};
    }

    // Swapchains that are encoded for the display use this format whatever the game's is: 10 bits are plenty for a gamma
    // encoding up to the display's own peak, and it is half the size of a float format.
    static constexpr VkSurfaceFormatKHR kDisplayEncoding = {
        .format = VK_FORMAT_A2B10G10R10_UNORM_PACK32, .colorSpace = VK_COLOR_SPACE_PASS_THROUGH_EXT};

    static bool canEncodeForDisplay(
        LogicalDevice* pLogicalDevice,
        const VkSwapchainCreateInfoKHR* pCreateInfo,
        const std::vector<VkSurfaceFormatKHR>& surfaceFormats)
    {
        // With this color space the game's side already describes the surface
        if (pCreateInfo->imageColorSpace == VK_COLOR_SPACE_PASS_THROUGH_EXT || !pLogicalDevice->supportsMutableFormat
            || !pLogicalDevice->supportsSwapchainColorspace
            || !layerMayDescribe(reinterpret_cast<uint64_t>(pCreateInfo->surface)))
            return false;

        return std::ranges::any_of(surfaceFormats, [&](const VkSurfaceFormatKHR& f) {
            return f.format == kDisplayEncoding.format && f.colorSpace == kDisplayEncoding.colorSpace;
        });
    }

    VKAPI_ATTR VkResult VKAPI_CALL vkBasalt_CreateSwapchainKHR(
        VkDevice device,
        const VkSwapchainCreateInfoKHR* pCreateInfo,
        const VkAllocationCallbacks* pAllocator,
        VkSwapchainKHR* pSwapchain)
    {
        std::unique_lock l(globalLock);
        LogicalDevice* pLogicalDevice               = deviceMap[GetKey(device)].get();
        VkSwapchainCreateInfoKHR modifiedCreateInfo = *pCreateInfo;
        l.unlock();
        if (!pLogicalDevice->queue)
            return pLogicalDevice->vkd.CreateSwapchainKHR(device, pCreateInfo, pAllocator, pSwapchain);
        const std::vector<VkSurfaceFormatKHR> surfaceFormats =
            querySurfaceFormats(pLogicalDevice, pCreateInfo->surface);
        l.lock();

        // The game has given this one up, also when the new one fails. It can still present what it acquired, but takes no
        // part in rebuilds.
        if (const auto old = swapchainMap.find(pCreateInfo->oldSwapchain); old != swapchainMap.end())
            old->second->retired = true;

        VkFormat format = modifiedCreateInfo.imageFormat;

        VkFormat srgbFormat  = isSRGB(format) ? format : convertToSRGB(format);
        VkFormat unormFormat = isSRGB(format) ? convertToUNORM(format) : format;
        Logger::debug(std::to_string(srgbFormat) + " " + std::to_string(unormFormat));

        std::shared_ptr<LogicalSwapchain> pLogicalSwapchain = std::make_shared<LogicalSwapchain>();
        pLogicalSwapchain->pLogicalDevice                   = pLogicalDevice;

        std::vector<VkFormat> mergedFormats;
        std::vector<std::unique_ptr<uint8_t[]>> pNextCopies;

        // 1. Extract game's format list if any
        const VkImageFormatListCreateInfo* gameFormatList = nullptr;
        const void* currentPNext                          = pCreateInfo->pNext;
        while (currentPNext) {
            const VkBaseInStructure* base = reinterpret_cast<const VkBaseInStructure*>(currentPNext);
            if (base->sType == VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO) {
                gameFormatList = reinterpret_cast<const VkImageFormatListCreateInfo*>(base);
            }
            currentPNext = base->pNext;
        }

        // 2. Build merged format list
        if (gameFormatList && gameFormatList->viewFormatCount > 0 && gameFormatList->pViewFormats) {
            for (uint32_t i = 0; i < gameFormatList->viewFormatCount; i++) {
                mergedFormats.push_back(gameFormatList->pViewFormats[i]);
            }
        } else {
            mergedFormats.push_back(unormFormat);
            if (srgbFormat != unormFormat) {
                mergedFormats.push_back(srgbFormat);
            }
        }

        auto addFormat = [&](VkFormat fmt) {
            if (fmt != VK_FORMAT_UNDEFINED
                && std::find(mergedFormats.begin(), mergedFormats.end(), fmt) == mergedFormats.end()) {
                mergedFormats.push_back(fmt);
            }
        };

        // Fake images are created as UNORM so compute effects can write them.
        // That format must be present in the view format list, even when the game's own list omitted the UNORM variant.
        addFormat(unormFormat);

        // Injecting VK_SWAPCHAIN_CREATE_MUTABLE_FORMAT_BIT_KHR flag breaks direct scanout on Linux compositors.
        // However, if Auto HDR mutates the format, we MUST set it so the game can still create SDR views on the HDR images.
        modifiedCreateInfo.imageUsage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT
                                         | VK_IMAGE_USAGE_TRANSFER_SRC_BIT; // Required for screenshot readback

        // No effect writes the real images from a compute shader, so storage is never added: it can cost color compression.
        // If the format doesn't support storage, strip STORAGE_BIT even if the game requested it.
        // This prevents validation errors when the game later creates image views that inherit the image usage.
        if (!pLogicalDevice->supportsMutableFormat
            || !supportsStorageImage(pLogicalDevice, modifiedCreateInfo.imageFormat)) {
            modifiedCreateInfo.imageUsage &= ~VK_IMAGE_USAGE_STORAGE_BIT;
        }

        // 3. Rebuild pNext chain, skipping the game's old format list
        VkBaseOutStructure* newPNextHead  = nullptr;
        VkBaseOutStructure** newPNextTail = &newPNextHead;
        // The game's own structures and where they pointed, to put that back after the call
        std::vector<std::pair<VkBaseOutStructure*, VkBaseOutStructure*>> relinked;

        currentPNext = pCreateInfo->pNext;
        while (currentPNext) {
            const VkBaseInStructure* base = reinterpret_cast<const VkBaseInStructure*>(currentPNext);
            if (base->sType == VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO) {
                currentPNext = base->pNext;
                continue; // Skip the game's format list
            }

            size_t structSize = 0;
            switch (base->sType) {
                case VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_MODES_CREATE_INFO_EXT:
                    structSize = sizeof(VkSwapchainPresentModesCreateInfoEXT);
                    break;
                case VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_SCALING_CREATE_INFO_EXT:
                    structSize = sizeof(VkSwapchainPresentScalingCreateInfoEXT);
                    break;
                case VK_STRUCTURE_TYPE_DEVICE_GROUP_SWAPCHAIN_CREATE_INFO_KHR:
                    structSize = sizeof(VkDeviceGroupSwapchainCreateInfoKHR);
                    break;
                case VK_STRUCTURE_TYPE_SWAPCHAIN_COUNTER_CREATE_INFO_EXT:
                    structSize = sizeof(VkSwapchainCounterCreateInfoEXT);
                    break;
                default: structSize = 0; break; // Unknown: pass through original pointer
            }

            if (structSize > 0) {
                // Known struct: deep copy with exact size (no truncation risk)
                auto copy = std::make_unique<uint8_t[]>(structSize);
                std::memcpy(copy.get(), base, structSize);

                VkBaseOutStructure* newBase = reinterpret_cast<VkBaseOutStructure*>(copy.get());
                newBase->pNext              = nullptr;
                *newPNextTail               = newBase;
                newPNextTail                = &newBase->pNext;

                pNextCopies.push_back(std::move(copy));
            } else {
                // Unknown struct: pass through the original pointer directly. Safe as vkCreateSwapchainKHR is called synchronously on this thread.
                // The game's original structs are still alive. Temporarily overwrite pNext to relink the chain (skipping the format list).
                VkBaseOutStructure* passthrough =
                    const_cast<VkBaseOutStructure*>(reinterpret_cast<const VkBaseOutStructure*>(base));
                relinked.emplace_back(passthrough, passthrough->pNext);
                *newPNextTail = passthrough;
                newPNextTail  = &passthrough->pNext;
            }
            currentPNext = base->pNext;
        }

        modifiedCreateInfo.imageUsage |= VK_IMAGE_USAGE_TRANSFER_DST_BIT;

        Logger::debug("format " + std::to_string(modifiedCreateInfo.imageFormat));
        Logger::debug("colorSpace " + std::to_string(modifiedCreateInfo.imageColorSpace));

        pLogicalSwapchain->swapchainCreateInfo = *pCreateInfo;
        // The game's memory is only valid during this call, and the families are only set for concurrent sharing
        pLogicalSwapchain->swapchainCreateInfo.pNext = nullptr;
        if (pCreateInfo->imageSharingMode == VK_SHARING_MODE_CONCURRENT && pCreateInfo->pQueueFamilyIndices)
            pLogicalSwapchain->queueFamilyIndices.assign(
                pCreateInfo->pQueueFamilyIndices,
                pCreateInfo->pQueueFamilyIndices + pCreateInfo->queueFamilyIndexCount);
        pLogicalSwapchain->swapchainCreateInfo.queueFamilyIndexCount =
            static_cast<uint32_t>(pLogicalSwapchain->queueFamilyIndices.size());
        pLogicalSwapchain->swapchainCreateInfo.pQueueFamilyIndices = pLogicalSwapchain->queueFamilyIndices.data();
        pLogicalSwapchain->imageExtent         = modifiedCreateInfo.imageExtent;
        pLogicalSwapchain->sourceFormat        = pCreateInfo->imageFormat;
        pLogicalSwapchain->sourceColorSpace    = pCreateInfo->imageColorSpace;
        pLogicalSwapchain->destFormat          = pCreateInfo->imageFormat;
        pLogicalSwapchain->destColorSpace      = pCreateInfo->imageColorSpace;

        pLogicalSwapchain->surface = pCreateInfo->surface;

        // Platform monitor detection: Map surface to physical connector name
        auto surfIt = g_surfaceMap.find(pCreateInfo->surface);
        if (surfIt != g_surfaceMap.end()) {
            // Re-evaluated for X11 in case the window moved since surface creation
            pLogicalSwapchain->monitorName    = currentSurfaceMonitorName(surfIt->second);
            pLogicalSwapchain->surfaceDisplay = surfIt->second.display;
            pLogicalSwapchain->surfaceWindow  = surfIt->second.window;
        }

        // Auto HDR: Mutate real swapchain to HDR10 if display supports it and config is enabled
        ColorSpaceMode srcCsm = getColorSpaceMode(pCreateInfo->imageFormat, pCreateInfo->imageColorSpace);

        // For PGO training force HDR mutation even if AutoHDR is disabled in config.
        bool forceHdrPgo = (std::getenv("VKBASALT_FORCE_HDR_PGO") != nullptr);
        if (forceHdrPgo) {
            Logger::info("PGO Training: Forcing HDR swapchain mutation via VKBASALT_FORCE_HDR_PGO");
        }

        // Auto HDR requires mutable format to bridge SDR fake images and HDR real swapchain images.
        // Skip HDR mutation on X11/Xwayland surfaces as X11 compositors don't support HDR.
        bool isX11Surface = (surfIt != g_surfaceMap.end() && surfIt->second.type == SurfacePlatformInfo::Type::Xlib);

        pLogicalSwapchain->autoHdrSupported =
            pLogicalDevice->supportsMutableFormat && pLogicalDevice->supportsSwapchainColorspace && !isX11Surface;

        // rebuildEffectChain compares with it to detect a change, see LogicalSwapchain::autoHdrWanted.
        pLogicalSwapchain->autoHdrWanted =
            wantsAutoHdr(pConfig.get(), pCreateInfo->imageFormat, pCreateInfo->imageColorSpace, pCreateInfo->surface);

        Logger::trace(
            "CreateSwapchainKHR: autoHdr config='" + pConfig->getOption<std::string>("autoHdr", "on") + "' forceHdrPgo="
            + std::to_string(forceHdrPgo) + " passthroughActive=" + std::to_string(pLogicalSwapchain->passthroughActive)
            + " isX11Surface=" + std::to_string(isX11Surface));

        // Auto HDR: mutate swapchain to HDR format/colorspace if SDR and autoHdr is enabled
        Logger::debug(
            "AutoHDR check: srcCsm=" + std::to_string(static_cast<int>(srcCsm)) + " autoHdrWanted="
            + std::to_string(pLogicalSwapchain->autoHdrWanted) + " forceHdrPgo=" + std::to_string(forceHdrPgo)
            + " supportsMutableFormat=" + std::to_string(pLogicalDevice->supportsMutableFormat)
            + " isX11Surface=" + std::to_string(isX11Surface));

        // Strictly require the instance extension to be enabled. If it wasn't supported by the driver,
        // We can't mutate the swapchain to HDR10 without triggering validation errors and game crashes.
        // A surface that the game's side describes itself has to keep its color space.
        if ((pLogicalSwapchain->autoHdrWanted || forceHdrPgo)
            && pCreateInfo->imageColorSpace != VK_COLOR_SPACE_PASS_THROUGH_EXT && pLogicalSwapchain->autoHdrSupported) {
            const VkSurfaceFormatKHR bestTarget = pickAutoHdrSurfaceFormat(surfaceFormats);

            if (bestTarget.format != VK_FORMAT_UNDEFINED) {
                modifiedCreateInfo.imageFormat     = bestTarget.format;
                modifiedCreateInfo.imageColorSpace = bestTarget.colorSpace;
                pLogicalSwapchain->autoHdrActive   = true;
                // Must flag as mutable and add the HDR format to the view list, otherwise the game will crash when creating SDR ImageViews on the HDR swapchain images.
                modifiedCreateInfo.flags |= VK_SWAPCHAIN_CREATE_MUTABLE_FORMAT_BIT_KHR;

                // NitCalibration reads the fake images through the sRGB view (hardware decode), even if the game's list lacks it.
                addFormat(srgbFormat);
                addFormat(bestTarget.format);
                addFormat(getAlternate10BitFormat(bestTarget.format));

                pLogicalSwapchain->destFormat             = modifiedCreateInfo.imageFormat;
                pLogicalSwapchain->destColorSpace         = modifiedCreateInfo.imageColorSpace;
                pLogicalSwapchain->swapchainMutableFormat = true;

                // If mutated to HDR, can't use passthrough mode. Passthrough returns real images to the game.
                // Force fake image allocation and build the NitCalibrationEffect.
                pLogicalSwapchain->passthroughActive      = false;
                pLogicalSwapchain->passthroughTimerActive = false;
                pLogicalSwapchain->passthroughEligible    = false;

                Logger::info(
                    "Auto HDR: Mutating swapchain to format " + std::to_string(bestTarget.format) + " / colorspace "
                    + std::to_string(modifiedCreateInfo.imageColorSpace) + " (forced passthroughActive=false)");
            }
        }

        // HDR output for this display instead of a general HDR format, see LogicalSwapchain::displayEncoded
        const bool nativeHdr = srcCsm == ColorSpaceMode::HDR10_PQ || srcCsm == ColorSpaceMode::HDR_SCRGB;
        pLogicalSwapchain->canEncodeForDisplay = (pLogicalSwapchain->autoHdrActive || nativeHdr)
                                                 && canEncodeForDisplay(pLogicalDevice, pCreateInfo, surfaceFormats);
        if (wantsDisplayEncoding(pConfig.get(), pLogicalSwapchain.get())) {
            modifiedCreateInfo.imageFormat     = kDisplayEncoding.format;
            modifiedCreateInfo.imageColorSpace = kDisplayEncoding.colorSpace;
            addFormat(kDisplayEncoding.format);
            pLogicalSwapchain->destFormat     = kDisplayEncoding.format;
            pLogicalSwapchain->destColorSpace = kDisplayEncoding.colorSpace;
            pLogicalSwapchain->displayEncoded = true;
            Logger::info("HDR output is encoded for the display, the compositor's limits for Wine games don't apply");
        }

        pLogicalSwapchain->format       = pLogicalSwapchain->destFormat;
        pLogicalSwapchain->colorSpace   = pLogicalSwapchain->destColorSpace;
        pLogicalDevice->swapchainFormat = pLogicalSwapchain->destFormat;
        pLogicalSwapchain->imageCount   = 0;

        // Non-HDR direct write mutable format setup
        if (!pLogicalSwapchain->autoHdrActive && pLogicalDevice->supportsMutableFormat) {
            VkFormat directWriteViewFormat = convertToUNORM(modifiedCreateInfo.imageFormat);
            if (directWriteViewFormat != VK_FORMAT_UNDEFINED
                && directWriteViewFormat != modifiedCreateInfo.imageFormat) {
                addFormat(directWriteViewFormat);
                modifiedCreateInfo.flags |= VK_SWAPCHAIN_CREATE_MUTABLE_FORMAT_BIT_KHR;
                pLogicalSwapchain->swapchainMutableFormat = true;

                Logger::debug(
                    "CreateSwapchainKHR: enabling non-HDR mutable swapchain for direct final effect writes, "
                    "base format="
                    + std::to_string(modifiedCreateInfo.imageFormat)
                    + " view format=" + std::to_string(directWriteViewFormat));
            }
        }

        // Views need the texel size of their image. Only matters when the presented images have another
        // one than the game's, from or to a float format: both then have their own list.
        const auto formatsOfSize = [&](VkFormat imageFormat) {
            std::vector<VkFormat> formats = mergedFormats;
            std::erase_if(formats, [&](VkFormat f) { return getBytesPerPixel(f) != getBytesPerPixel(imageFormat); });
            return formats;
        };
        std::vector<VkFormat> presentedFormats = formatsOfSize(modifiedCreateInfo.imageFormat);
        mergedFormats                          = formatsOfSize(pCreateInfo->imageFormat);

        // If the merged format list has more than 1 format, we've to set the mutable format flag.
        // This satisfies VUID-VkSwapchainCreateInfoKHR-flags-04100, which requires the flag if viewFormatCount > 1.
        // The game may have forgotten it, or we added HDR/direct write formats ourselves.
        if (presentedFormats.size() > 1 && pLogicalDevice->supportsMutableFormat) {
            modifiedCreateInfo.flags |= VK_SWAPCHAIN_CREATE_MUTABLE_FORMAT_BIT_KHR;
            pLogicalSwapchain->swapchainMutableFormat = true;
        }

        // Allocate our new format list struct at the end, after all formats are added.
        // This prevents dangling pointers if the vector reallocates during addFormat().
        auto formatListCopy = std::make_unique<uint8_t[]>(sizeof(VkImageFormatListCreateInfo));
        VkImageFormatListCreateInfo* newFormatList =
            reinterpret_cast<VkImageFormatListCreateInfo*>(formatListCopy.get());
        newFormatList->sType           = VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO;
        newFormatList->pNext           = nullptr;
        newFormatList->viewFormatCount = static_cast<uint32_t>(presentedFormats.size());
        newFormatList->pViewFormats    = presentedFormats.data();
        *newPNextTail                  = reinterpret_cast<VkBaseOutStructure*>(newFormatList);
        pNextCopies.push_back(std::move(formatListCopy));

        // Move the temporary vectors into the swapchain object so they live as long as the swapchain.
        // E.g. validation layer caches the VkImageFormatListCreateInfo pointer for the VkImage.
        pLogicalSwapchain->mergedViewFormats    = std::move(mergedFormats);
        pLogicalSwapchain->presentedViewFormats = std::move(presentedFormats);
        pLogicalSwapchain->pNextChainCopies  = std::move(pNextCopies);

        // After the move, the vector storage is owned by pLogicalSwapchain.
        // Update the format list pointer to reference the surviving vector data.
        newFormatList->pViewFormats = pLogicalSwapchain->presentedViewFormats.data();

        modifiedCreateInfo.pNext = newPNextHead;

        // Store the actual usage flags the images will be created with, so that
        // fake image tracker correctly strips STORAGE_BIT for SRGB views on real swapchain images.
        pLogicalSwapchain->actualImageUsage = modifiedCreateInfo.imageUsage;

        // The driver describes the surface again. A display encoded swapchain does it with its first chain, after the driver has
        // let go of the surface in this call.
        if (!pLogicalSwapchain->displayEncoded) undescribeSurface(reinterpret_cast<uint64_t>(pCreateInfo->surface));

        // Loaders take their lock in here as well. Nobody else knows the new swapchain yet, and the old one is retired.
        l.unlock();
        VkResult result = pLogicalDevice->vkd.CreateSwapchainKHR(device, &modifiedCreateInfo, pAllocator, pSwapchain);
        l.lock();
        // The game may use its structures again, long after our part of the chain is gone
        for (const auto& [structure, next] : relinked)
            structure->pNext = next;

        Logger::info(
            "CreateSwapchainKHR RESULT=" + std::to_string(static_cast<int>(result))
            + " format=" + std::to_string(modifiedCreateInfo.imageFormat)
            + " colorSpace=" + std::to_string(modifiedCreateInfo.imageColorSpace)
            + " extent=" + std::to_string(modifiedCreateInfo.imageExtent.width) + "x"
            + std::to_string(modifiedCreateInfo.imageExtent.height)
            + " imageCount=" + std::to_string(modifiedCreateInfo.minImageCount) + " usage=0x"
            + std::to_string(modifiedCreateInfo.imageUsage)
            + " presentMode=" + std::to_string(modifiedCreateInfo.presentMode));

        if (result == VK_SUCCESS) {
            swapchainMap[*pSwapchain] = pLogicalSwapchain;
        } else {
            Logger::err("CreateSwapchainKHR FAILED with VkResult=" + std::to_string(static_cast<int>(result)));
        }
        return result;
    }

    VKAPI_ATTR VkResult VKAPI_CALL vkBasalt_GetSwapchainImagesKHR(
        VkDevice device, VkSwapchainKHR swapchain, uint32_t* pCount, VkImage* pSwapchainImages)
    {
        std::scoped_lock l(globalLock);
        Logger::trace(
            "GetSwapchainImagesKHR ENTERED pCount=" + std::to_string(pCount ? *pCount : 0)
            + " pSwapchainImages=" + std::to_string(pSwapchainImages ? 1 : 0));
        Logger::trace("vkGetSwapchainImagesKHR " + std::to_string(*pCount));

        LogicalDevice* pLogicalDevice = deviceMap[GetKey(device)].get();

        if (pSwapchainImages == nullptr || !pLogicalDevice->queue) {
            return pLogicalDevice->vkd.GetSwapchainImagesKHR(device, swapchain, pCount, pSwapchainImages);
        }

        LogicalSwapchain* pLogicalSwapchain = swapchainMap[swapchain].get();

        // If the images got already requested once, return them again instead of creating new images
        if (pLogicalSwapchain->fakeImages.size()) {
            *pCount = std::min<uint32_t>(*pCount, pLogicalSwapchain->imageCount);
            std::memcpy(pSwapchainImages, pLogicalSwapchain->fakeImages.data(), sizeof(VkImage) * (*pCount));
            return *pCount < pLogicalSwapchain->imageCount ? VK_INCOMPLETE : VK_SUCCESS;
        }

        pLogicalDevice->vkd.GetSwapchainImagesKHR(device, swapchain, &pLogicalSwapchain->imageCount, nullptr);
        pLogicalSwapchain->images.resize(pLogicalSwapchain->imageCount);
        pLogicalDevice->vkd.GetSwapchainImagesKHR(
            device, swapchain, &pLogicalSwapchain->imageCount, pLogicalSwapchain->images.data());

        // Track real swapchain images so SRGB views created by the game get STORAGE_BIT stripped. Must use actualImageUsage
        // (which lost STORAGE_BIT if the format does not support it) rather than the game's original request.
        for (uint32_t i = 0; i < pLogicalSwapchain->imageCount; i++) {
            registerFakeImageUsage(pLogicalSwapchain->images[i], pLogicalSwapchain->actualImageUsage);
        }

        // A rebuild creates a fresh LogicalSwapchain with passthroughActive=false, which would  re-allocate the fake pool.
        // Derive again the passthrough decision here so the rebuilt swapchain goes straight to zero overhead mode.
        // Two cases qualify:
        //  1. No effects configured at all - nothing to re-enable, skip the idle timeout (15s).
        //  2. Effects bypassed/toggled off and VRAM reclaimed.
        // Doesn't qualify: if scopes are requested, we need fake images for FrameAnalyzer to read from.
        {
            bool hdrNeeded               = isHdrOutputNeeded(pConfig.get(), pLogicalSwapchain);
            auto passthroughCheckEffects = pConfig->getOption<std::vector<std::string>>("effects", {});
            pruneEmptyEffectNames(passthroughCheckEffects);
            bool noEffectsConfigured  = passthroughCheckEffects.empty();
            bool bypassedAndReclaimed = !g_effectsEnabled.load() && g_vramReclaimedForCurrentBypass;

            if (!hdrNeeded && (noEffectsConfigured || bypassedAndReclaimed) && !scopesActivelyViewed()) {
                pLogicalSwapchain->passthroughActive = true;
            }
        }

        // Passthrough mode: return real images directly, skip fake image allocation entirely
        Logger::trace(
            "GetSwapchainImagesKHR: passthroughActive=" + std::to_string(pLogicalSwapchain->passthroughActive)
            + " returning " + (pLogicalSwapchain->passthroughActive ? "real" : "fake") + " images");
        if (pLogicalSwapchain->passthroughActive) {
            // Guard: if overlay already exists for this swapchain, just return the real images. Games often call vkGetSwapchainImagesKHR twice (count query + data query).
            if (g_overlayManager.hasOverlay(swapchain)) {
                *pCount = std::min<uint32_t>(*pCount, pLogicalSwapchain->imageCount);
                std::memcpy(pSwapchainImages, pLogicalSwapchain->images.data(), sizeof(VkImage) * (*pCount));
                return *pCount < pLogicalSwapchain->imageCount ? VK_INCOMPLETE : VK_SUCCESS;
            }

            // Free stale command buffers that reference the now destroyed fake images
            if (!pLogicalSwapchain->commandBuffersEffect.empty()) {
                pLogicalDevice->vkd.FreeCommandBuffers(
                    pLogicalDevice->device, pLogicalDevice->commandPool, pLogicalSwapchain->commandBuffersEffect.size(),
                    pLogicalSwapchain->commandBuffersEffect.data());
                pLogicalSwapchain->commandBuffersEffect.clear();
            }
            if (!pLogicalSwapchain->commandBuffersNoEffect.empty()) {
                pLogicalDevice->vkd.FreeCommandBuffers(
                    pLogicalDevice->device, pLogicalDevice->commandPool,
                    pLogicalSwapchain->commandBuffersNoEffect.size(), pLogicalSwapchain->commandBuffersNoEffect.data());
                pLogicalSwapchain->commandBuffersNoEffect.clear();
            }
            pLogicalSwapchain->fakeImages.clear();
            pLogicalSwapchain->effects.clear();
            pLogicalSwapchain->computePasses.clear();
            pLogicalSwapchain->defaultTransfer.reset();
            pLogicalSwapchain->defaultHdrEffect.reset();
            pLogicalSwapchain->passthroughEligible = true;

            if (pLogicalSwapchain->semaphores.empty()) {
                pLogicalSwapchain->semaphores = createSemaphores(pLogicalDevice, pLogicalSwapchain->imageCount);
            }

            // Init overlay (renders on top of real images)
            VkFormat overlayFormat = convertToUNORM(pLogicalSwapchain->destFormat);
            g_overlayManager.initOverlay(pLogicalDevice, pLogicalSwapchain, swapchain, overlayFormat, pConfig.get());

            *pCount = std::min<uint32_t>(*pCount, pLogicalSwapchain->imageCount);
            std::memcpy(pSwapchainImages, pLogicalSwapchain->images.data(), sizeof(VkImage) * (*pCount));
            return *pCount < pLogicalSwapchain->imageCount ? VK_INCOMPLETE : VK_SUCCESS;
        }

        auto effectStrings = pConfig->getOption<std::vector<std::string>>("effects", {});
        pruneEmptyEffectNames(effectStrings);
        bool hdrOutputNeeded = isHdrOutputNeeded(pConfig.get(), pLogicalSwapchain);

        // For pool allocation slice count has to agree with buildEffectChain's slice assignment.
        // Mismatch here means the chain indexes past fakeImages.end().
        // getRequiredFakeSlices is now shared by this site and rebuildEffectChain.
        bool bypassedAndReclaimed = !g_effectsEnabled.load() && g_vramReclaimedForCurrentBypass;
        uint32_t requiredSlices   = getRequiredFakeSlices(
            pLogicalDevice, pConfig.get(), pLogicalSwapchain, effectStrings, hdrOutputNeeded, bypassedAndReclaimed);

        uint32_t fakeImageCount = pLogicalSwapchain->imageCount * requiredSlices;

        pLogicalSwapchain->fakeImagesHaveStorage =
            chainNeedsStorageImages(pLogicalDevice, pLogicalSwapchain, effectStrings);
        pLogicalSwapchain->fakeImages            = createFakeSwapchainImages(
            pLogicalDevice, pLogicalSwapchain->swapchainCreateInfo, fakeImageCount, pLogicalSwapchain->fakeImageMemory,
            pLogicalSwapchain->mergedViewFormats, pLogicalSwapchain->fakeImagesHaveStorage);

        Logger::debug("created fake swapchain images");

        // Fake images are already registered with their actual usage inside createFakeSwapchainImages.
        // Don't register again with actualImageUsage here as that overwrites the correct usage with the real swapchain's usage,
        // which can lack STORAGE_BIT. This would break the SRGB view restriction in vkBasalt_CreateImageView.

        buildEffectChain(pLogicalDevice, pLogicalSwapchain, swapchain, pConfig.get(), g_overlayManager);
        Logger::trace("vkGetSwapchainImagesKHR");

        *pCount = std::min<uint32_t>(*pCount, pLogicalSwapchain->imageCount);
        std::memcpy(pSwapchainImages, pLogicalSwapchain->fakeImages.data(), sizeof(VkImage) * (*pCount));
        return *pCount < pLogicalSwapchain->imageCount ? VK_INCOMPLETE : VK_SUCCESS;
    }

    // Starts the FP16 test when requested or when this GPU and driver have no result yet, and stores the result. Creating and
    // releasing its resources uses the shared command pool, so it runs under globalLock. Returns the test while it runs.
    static std::shared_ptr<Fp16Benchmark>
    updateFp16Test(LogicalDevice* pLogicalDevice, const LogicalSwapchain& swapchain, Config& config)
    {
        std::shared_ptr<Fp16Benchmark>& bench = pLogicalDevice->fp16Bench;

        std::vector<Fp16Result>& runs = pLogicalDevice->fp16Runs;

        bool start = g_triggerFp16Bench.exchange(false);
        if (start) runs.clear();
        if (!runs.empty() && !bench && std::chrono::steady_clock::now() >= pLogicalDevice->fp16NextRun) start = true;
        if (pLogicalDevice->fp16AutoTestPending && !start) {
            // Not during loading screens or in a launcher window: the first frames are busy, and a tiny image measures little
            // besides overhead. Without effects nobody needs the answer.
            constexpr uint64_t kFirstFrame = 300;
            constexpr uint32_t kMinPixels  = 1280 * 720;
            start = swapchain.presentCount >= kFirstFrame && !swapchain.passthroughActive
                    && swapchain.imageExtent.width * swapchain.imageExtent.height >= kMinPixels;
            if (start && (!config.getOption<bool>("fp16AutoTest", true) || std::getenv("VKBASALT_FP16"))) {
                pLogicalDevice->fp16AutoTestPending = false;
                start                               = false;
            }
        }
        if (start) {
            pLogicalDevice->fp16AutoTestPending = false;
            if (bench) bench->releaseGpuResources();
            bench = std::make_shared<Fp16Benchmark>(pLogicalDevice, swapchain, config);
        }
        if (!bench) return nullptr;

        if (bench->readyForSetup()) bench->setup();
        if (bench->unfinished()) return bench;

        if (bench->hasGpuResources()) bench->releaseGpuResources();
        if (bench->state() != Fp16Benchmark::State::Done) {
            runs.clear(); // failed, the overlay shows why
            return nullptr;
        }

        const float testScale = testFp16Scale(runs.size());
        runs.push_back(
            {.width  = bench->extent().width,
             .height = bench->extent().height,
             .fp32Ms = bench->medianMs(false),
             .fp16Ms = bench->medianMs(true) * (testScale > 0.0f ? testScale : 1.0f)});
        bench.reset();

        // An unexpected result is repeated after a pause, so a short disturbance does not hit all runs. The middle one of
        // three counts: a single bad run gets outvoted, a real change is confirmed.
        constexpr size_t kRuns                = 3;
        const VkPhysicalDeviceProperties& gpu = pLogicalDevice->physicalDeviceProperties;
        if (runs.size() < kRuns && (runs.size() > 1 || isUnexpectedFp16Result(gpu, runs[0]))) {
            Logger::info(
                "FP16 test: unexpected result, repeating it (" + std::to_string(runs.size()) + " of 3 runs done)");
            pLogicalDevice->fp16NextRun =
                std::chrono::steady_clock::now() + std::chrono::seconds(testScale > 0.0f ? 0 : 10);
            return nullptr;
        }
        std::ranges::sort(runs, {}, &Fp16Result::changePercent);
        const bool preferredBefore = prefersFp16(pLogicalDevice, &config);
        pLogicalDevice->fp16Result = runs[runs.size() / 2];
        saveFp16Result(gpu, *pLogicalDevice->fp16Result);
        runs.clear();
        // The variant is picked when an effect is created. Rebuild from the config in memory, it may hold unsaved changes.
        if (const bool preferred = prefersFp16(pLogicalDevice, &config); preferred != preferredBefore) {
            Logger::info(std::string("FP16 test: effects now use ") + (preferred ? "FP16" : "FP32"));
            g_triggerPreviewReload = true;
        }
        return nullptr;
    }

    VKAPI_ATTR VkResult VKAPI_CALL vkBasalt_QueuePresentKHR(VkQueue queue, const VkPresentInfoKHR* pPresentInfo)
    {
        std::shared_ptr<LogicalDevice> pLogicalDevice;
        // Only copy the swapchains we actually present (typically 1-3), not the entire map
        std::vector<std::pair<VkSwapchainKHR, std::shared_ptr<LogicalSwapchain>>> localSwapchains;
        std::shared_ptr<Fp16Benchmark> fp16Bench; // only set while the FP16 test runs
        {
            std::unique_lock<std::mutex> l(globalLock);

            // CI/Test script reload trigger. Alternative to SIGUSR1 (which breaks runtime Proton/Wine). Touching this file triggers a hot reload.
            // Every process running the layer polls the same default path and consumes it, so a test with its own
            // VKBASALT_RELOAD_TRIGGER path neither loses triggers to other apps nor reloads them.
            static const std::string s_reloadTriggerPath = []() -> std::string {
                const char* v = std::getenv("VKBASALT_RELOAD_TRIGGER");
                return (v && *v) ? v : "/tmp/vkbasalt_reload_trigger";
            }();
            struct stat st;
            if (stat(s_reloadTriggerPath.c_str(), &st) == 0) {
                unlink(s_reloadTriggerPath.c_str()); // Consume the trigger
                g_triggerHotReload.store(true);
            }

            uint64_t frameNumber = g_globalFrameCounter.fetch_add(1, std::memory_order_relaxed) + 1;
            processTestHooks(frameNumber, g_overlayManager);

            // A rebuild presents the current image without rendering to it. An image that was never drawn has to be rendered
            // first, the reload then waits for the next frame.
            bool imagesDrawn = true;
            for (uint32_t i = 0; i < pPresentInfo->swapchainCount; i++) {
                auto it = swapchainMap.find(pPresentInfo->pSwapchains[i]);
                if (it != swapchainMap.end() && !it->second->passthroughActive)
                    imagesDrawn &= (it->second->drawnImages >> pPresentInfo->pImageIndices[i] & 1) != 0;
            }

            if (imagesDrawn && processHotkeysAndReloads(pConfig, swapchainMap, g_overlayManager)) {
                LogicalDevice* pDev = deviceMap[GetKey(queue)].get();
                l.unlock(); // Release lock before blocking GPU work to prevent deadlock with CreateSwapchainKHR
                return pDev->vkd.QueuePresentKHR(queue, pPresentInfo);
            }

            // Bypass VRAM Reclaim Timer
            bool currentlyEnabled         = g_effectsEnabled.load();
            static bool previouslyEnabled = true;
            if (previouslyEnabled && !currentlyEnabled) {
                g_effectsDisabledTime           = std::chrono::steady_clock::now();
                g_effectsDisabledTimerActive    = true;
                g_vramReclaimedForCurrentBypass = false;
            } else if (!previouslyEnabled && currentlyEnabled) {
                g_effectsDisabledTimerActive = false;
                // Immediately exit passthrough so the next rebuild creates fake images
                for (auto& [sc, lsc] : swapchainMap) {
                    lsc->passthroughActive      = false;
                    lsc->passthroughTimerActive = false;
                }
                if (g_vramReclaimedForCurrentBypass) {
                    // Pool was shrunk, must grow it back for the full effect chain
                    for (auto& [sc, lsc] : swapchainMap) {
                        lsc->forceSwapchainRebuild = true;
                    }
                }
                g_vramReclaimedForCurrentBypass = false;
            }
            previouslyEnabled = currentlyEnabled;

            if (g_effectsDisabledTimerActive && !g_vramReclaimedForCurrentBypass) {
                auto elapsed = std::chrono::steady_clock::now() - g_effectsDisabledTime;
                if (std::chrono::duration_cast<std::chrono::seconds>(elapsed).count() >= 15) {
                    g_vramReclaimedForCurrentBypass = true;

                    // Check if we can go straight to passthrough (0 MB) or if we must keep 1 slice for HDR
                    for (auto& [sc, lsc] : swapchainMap) {
                        bool hdrNeeded = isHdrOutputNeeded(pConfig.get(), lsc.get());
                        if (!hdrNeeded) {
                            lsc->passthroughActive      = true;
                            lsc->passthroughTimerActive = false;
                        } else {
                            lsc->passthroughTimerActive = false;
                            lsc->passthroughActive      = false;
                        }
                        lsc->forceSwapchainRebuild = true;
                    }
                }
            }

            // Passthrough Mode Timer (Per swapchain)
            for (auto& [sc, lsc] : swapchainMap) {
                if (lsc->retired) continue;
                if (lsc->passthroughEligible && !lsc->passthroughActive) {
                    if (!lsc->passthroughTimerActive) {
                        lsc->passthroughTimerStart  = std::chrono::steady_clock::now();
                        lsc->passthroughTimerActive = true;
                    }
                    auto elapsed = std::chrono::steady_clock::now() - lsc->passthroughTimerStart;
                    if (std::chrono::duration_cast<std::chrono::seconds>(elapsed).count() >= 15) {
                        lsc->passthroughActive      = true;
                        lsc->passthroughTimerActive = false;
                        lsc->forceSwapchainRebuild  = true;
                    }
                } else if (!lsc->passthroughEligible) {
                    lsc->passthroughTimerActive = false;
                    // Don't undo passthrough if the bypass timer just activated it.
                    if (lsc->passthroughActive && !g_vramReclaimedForCurrentBypass) {
                        lsc->passthroughActive     = false;
                        lsc->forceSwapchainRebuild = true;
                    }
                }
            }

            // When scopes stop being actively viewed (tab closed/navigated away), the pool they  becomes reclaimable.
            // Re-arm passthroughEligible here because buildEffectChain (the only other writer) won't run again until the next rebuild.
            // The 15s timer above then handles the actual reclaim, giving a grace period in case the tab is reopened quickly.
            {
                static bool prevScopesViewed = false;
                bool currScopesViewed        = scopesActivelyViewed();
                if (prevScopesViewed && !currScopesViewed) {
                    for (auto& [sc, lsc] : swapchainMap) {
                        if (lsc->passthroughActive || lsc->fakeImages.empty()) continue;
                        bool hdrNeeded = isHdrOutputNeeded(pConfig.get(), lsc.get());
                        auto effStrs   = pConfig->getOption<std::vector<std::string>>("effects", {});
                        pruneEmptyEffectNames(effStrs);
                        bool bypassedAndReclaimed = !g_effectsEnabled.load() && g_vramReclaimedForCurrentBypass;
                        if (!hdrNeeded && (effStrs.empty() || bypassedAndReclaimed)) {
                            lsc->passthroughEligible = true;
                        }
                    }
                }

                prevScopesViewed = currScopesViewed;

                // Every frame, because a rebuild right after the scopes were closed can still create an analyzer
                if (!currScopesViewed)
                    for (auto& [sc, lsc] : swapchainMap)
                        removeUnviewedScopes(lsc.get(), pConfig.get());

                // The window moved to another monitor, or its brightness settings changed. The config in memory may hold
                // unsaved changes, so it is not reread.
                if (pollSurfaceColors()) {
                    for (auto& [sc, lsc] : swapchainMap)
                        if (!lsc->retired && hdrPeakOutdated(pConfig.get(), lsc.get())) g_triggerPreviewReload = true;
                }
                for (uint32_t i = 0; i < pPresentInfo->swapchainCount; i++) {
                    auto it = swapchainMap.find(pPresentInfo->pSwapchains[i]);
                    if (it == swapchainMap.end()) continue;
                    it->second->presentCount++;
                    it->second->drawnImages |= uint64_t{1} << pPresentInfo->pImageIndices[i];
                }
            }

            pLogicalDevice = deviceMap[GetKey(queue)];
            if (pLogicalDevice) followPresentQueue(pLogicalDevice.get(), queue);
            localSwapchains.reserve(pPresentInfo->swapchainCount);
            for (unsigned int i = 0; i < pPresentInfo->swapchainCount; i++) {
                auto it = swapchainMap.find(pPresentInfo->pSwapchains[i]);
                if (it != swapchainMap.end()) {
                    localSwapchains.emplace_back(it->first, it->second);
                }
            }

            if (pLogicalDevice && !localSwapchains.empty()
                && (pLogicalDevice->fp16AutoTestPending || pLogicalDevice->fp16Bench
                    || !pLogicalDevice->fp16Runs.empty() || g_triggerFp16Bench.load())) {
                fp16Bench = updateFp16Test(pLogicalDevice.get(), *localSwapchains.front().second, *pConfig);
            }
        }

        if (!pLogicalDevice) return VK_ERROR_DEVICE_LOST;
        if (!pLogicalDevice->queue) return pLogicalDevice->vkd.QueuePresentKHR(queue, pPresentInfo);

#ifdef VK_USE_PLATFORM_WAYLAND_KHR
        ensureWaylandRegistryBound();
#endif

        // Stack allocated for the common case (up to 3 swapchains) with safe headroom at 8. Heap fallback for safety.
        VkSemaphore presentSemStack[8];
        std::vector<VkSemaphore> presentSemHeap;
        VkSemaphore* presentSemaphores = presentSemStack;
        uint32_t presentSemCount       = 0;
        if (pPresentInfo->swapchainCount > 8) {
            presentSemHeap.resize(pPresentInfo->swapchainCount);
            presentSemaphores = presentSemHeap.data();
        }

        VkPipelineStageFlags waitStagesStack[8];
        std::vector<VkPipelineStageFlags> waitStagesHeap;
        VkPipelineStageFlags* waitStages = waitStagesStack;
        if (pPresentInfo->waitSemaphoreCount > 8) {
            waitStagesHeap.resize(pPresentInfo->waitSemaphoreCount, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
            waitStages = waitStagesHeap.data();
        } else {
            for (uint32_t wi = 0; wi < pPresentInfo->waitSemaphoreCount; wi++)
                waitStages[wi] = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
        }

        if (!localSwapchains.empty())
            saveRequestedBugReport(pLogicalDevice.get(), localSwapchains.front().second.get(), pConfig.get());

        bool forceOutOfDate = false;
        // Nothing was submitted, so the present keeps the game's own wait semaphores
        bool presentUntouched = false;

        // Copies the finished image (async, the file is written once the GPU is done). Only called when one was requested, after
        // the last submit for this swapchain, whose semaphore is the last entry of presentSemaphores.
        auto takeScreenshot = [&](LogicalSwapchain* pSwapchain, VkSwapchainKHR swapchain, uint32_t index,
                                  bool overlayDrawn) {
            // The overlay's own button closes it, but it is still in this frame's image. The next one is clean.
            if (overlayDrawn && !g_overlayManager.isOverlayOpen(swapchain)) {
                dropBeforeCopy();
                return;
            }
            g_triggerScreenshot = false;

            // Of the image's two semaphores one is waited on by the present, the other one is free: the overlay either did not
            // run and never signaled its own, or it already waited on the effect chain's.
            VkSemaphore& presentSemaphore = presentSemaphores[presentSemCount - 1];
            VkSemaphore freeSemaphore =
                overlayDrawn ? pSwapchain->semaphores[index] : g_overlayManager.getOverlaySemaphore(swapchain, index);
            const PictureReceiver receiver = takeSharePageRequest();
            std::optional<AutoHdrCurve> autoHdr;
            if (receiver) {
                const Effect* effect =
                    g_effectsEnabled.load() ? pSwapchain->nitCalibrationEffect : pSwapchain->defaultHdrEffect.get();
                const HdrOutput* output = effect ? effect->getHdrOutput() : nullptr;
                if (output) autoHdr = output->autoHdrCurve();
            }
            if (freeSemaphore != VK_NULL_HANDLE
                && captureScreenshot(
                    pLogicalDevice.get(), pSwapchain, index, presentSemaphore, freeSemaphore,
                    pConfig->getOption<std::string>("screenshotPath", ""),
                    receiver ? "jpg" : pConfig->getOption<std::string>("screenshotFormat", "png"),
                    receiver ? 95 : pConfig->getOption<int>("screenshotQuality", 95),
                    // A shared picture is as bright as the player saw it next to the desktop's white
                    receiver ? automaticWhiteNits(false) : resolveWhiteNits(pConfig.get(), !pSwapchain->autoHdrActive),
                    receiver, autoHdr)) {
                presentSemaphore = freeSemaphore;
            } else if (receiver) {
                receiver({});
            }
            dropBeforeCopy(); // still there only when the capture failed
            g_overlayManager.reopenAfterScreenshot();
        };

        for (unsigned int i = 0; i < (*pPresentInfo).swapchainCount; i++) {
            uint32_t index                      = (*pPresentInfo).pImageIndices[i];
            VkSwapchainKHR swapchain            = (*pPresentInfo).pSwapchains[i];
            LogicalSwapchain* pLogicalSwapchain = nullptr;
            for (auto& [sc, lsc] : localSwapchains) {
                if (sc == swapchain) {
                    pLogicalSwapchain = lsc.get();
                    break;
                }
            }
            if (!pLogicalSwapchain) continue;

            // Passthrough mode: no effect chain, just forward semaphore for overlay
            if (pLogicalSwapchain->passthroughActive) {
                // Handle forced rebuild (e.g., user toggled effects back on, or passthrough just activated)
                if (pLogicalSwapchain->forceSwapchainRebuild) {
                    forceOutOfDate                           = true;
                    pLogicalSwapchain->forceSwapchainRebuild = false;
                    // Still present something valid: forward the semaphore
                    VkSubmitInfo forwardSubmit         = {};
                    forwardSubmit.sType                = VK_STRUCTURE_TYPE_SUBMIT_INFO;
                    forwardSubmit.waitSemaphoreCount   = i == 0 ? pPresentInfo->waitSemaphoreCount : 0;
                    forwardSubmit.pWaitSemaphores      = i == 0 ? pPresentInfo->pWaitSemaphores : nullptr;
                    forwardSubmit.pWaitDstStageMask    = i == 0 ? waitStages : nullptr;
                    forwardSubmit.commandBufferCount   = 0;
                    forwardSubmit.signalSemaphoreCount = 1;
                    forwardSubmit.pSignalSemaphores    = &(pLogicalSwapchain->semaphores[index]);
                    pLogicalDevice->vkd.QueueSubmit(pLogicalDevice->queue, 1, &forwardSubmit, VK_NULL_HANDLE);
                    presentSemaphores[presentSemCount++] = pLogicalSwapchain->semaphores[index];
                    continue;
                }

                // Nothing to draw or capture. With several swapchains another one may need the wait semaphores, so keep forwarding.
                if (pPresentInfo->swapchainCount == 1 && !g_overlayManager.isOverlayOpen(swapchain)
                    && !g_triggerScreenshot.load()) {
                    presentUntouched = true;
                    continue;
                }

                VkSubmitInfo forwardSubmit         = {};
                forwardSubmit.sType                = VK_STRUCTURE_TYPE_SUBMIT_INFO;
                forwardSubmit.waitSemaphoreCount   = i == 0 ? pPresentInfo->waitSemaphoreCount : 0;
                forwardSubmit.pWaitSemaphores      = i == 0 ? pPresentInfo->pWaitSemaphores : nullptr;
                forwardSubmit.pWaitDstStageMask    = i == 0 ? waitStages : nullptr;
                forwardSubmit.commandBufferCount   = 0; // Just semaphore forwarding
                forwardSubmit.signalSemaphoreCount = 1;
                forwardSubmit.pSignalSemaphores    = &(pLogicalSwapchain->semaphores[index]);
                pLogicalDevice->vkd.QueueSubmit(pLogicalDevice->queue, 1, &forwardSubmit, VK_NULL_HANDLE);
                presentSemaphores[presentSemCount++] = pLogicalSwapchain->semaphores[index];

                // Overlay still renders on top of the game's direct render
                const bool overlayDrawn =
                    g_overlayManager.renderOverlay(pLogicalDevice.get(), pLogicalSwapchain, swapchain, index);
                if (overlayDrawn) {
                    presentSemaphores[presentSemCount - 1] = g_overlayManager.getOverlaySemaphore(swapchain, index);
                }
                if (g_triggerScreenshot.load()) takeScreenshot(pLogicalSwapchain, swapchain, index, overlayDrawn);
                continue;
            }

            // If the effect chain grew dynamically submit the fallback and signal OUT_OF_DATE
            if (pLogicalSwapchain->forceSwapchainRebuild) {
                forceOutOfDate                           = true;
                pLogicalSwapchain->forceSwapchainRebuild = false;

                VkSubmitInfo submitInfo         = {};
                submitInfo.sType                = VK_STRUCTURE_TYPE_SUBMIT_INFO;
                submitInfo.waitSemaphoreCount   = i == 0 ? pPresentInfo->waitSemaphoreCount : 0;
                submitInfo.pWaitSemaphores      = i == 0 ? pPresentInfo->pWaitSemaphores : nullptr;
                submitInfo.pWaitDstStageMask    = i == 0 ? waitStages : nullptr;
                submitInfo.signalSemaphoreCount = 1;
                submitInfo.pSignalSemaphores    = &(pLogicalSwapchain->semaphores[index]);

                // Coming from passthrough: no command buffers exist, just forward the semaphore
                if (pLogicalSwapchain->commandBuffersNoEffect.empty()
                    || index >= pLogicalSwapchain->commandBuffersNoEffect.size()) {
                    submitInfo.commandBufferCount = 0;
                } else {
                    submitInfo.commandBufferCount = 1;
                    submitInfo.pCommandBuffers    = &(pLogicalSwapchain->commandBuffersNoEffect[index]);
                }

                pLogicalDevice->vkd.QueueSubmit(pLogicalDevice->queue, 1, &submitInfo, VK_NULL_HANDLE);
                presentSemaphores[presentSemCount++] = pLogicalSwapchain->semaphores[index];
                continue;
            }

            {
                std::scoped_lock lock(pLogicalSwapchain->effectMutex);
                // Update effects and compute passes even when main effects are bypassed,
                // HDR related effects (NitCalibration, HdrDebug) and FrameAnalyzer still need their
                // UBOs and state updated per frame if they are part of the active "effects bypassed" chain.
                // CPU attribution only maps to the main chain's slot names. The bypass chain records
                // noEffectChain, whose slots do not correspond to pLogicalSwapchain->effects.
                ChainTiming& cpuTiming = pLogicalSwapchain->timingMain;
                const bool sampleCpu   = g_effectsEnabled.load() && cpuTiming.active();

                if (pLogicalSwapchain->testScene) pLogicalSwapchain->testScene->update(index);

                for (size_t ei = 0; ei < pLogicalSwapchain->effects.size(); ei++) {
                    auto t0 = std::chrono::steady_clock::now();
                    pLogicalSwapchain->effects[ei]->updateEffect(index);
                    if (sampleCpu) {
                        cpuTiming.addCpuSample(
                            static_cast<uint32_t>(ei),
                            std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - t0).count());
                    }
                }
                for (size_t pj = 0; pj < pLogicalSwapchain->computePasses.size(); pj++) {
                    auto t0 = std::chrono::steady_clock::now();
                    pLogicalSwapchain->computePasses[pj]->updatePass();
                    if (sampleCpu) {
                        cpuTiming.addCpuSample(
                            static_cast<uint32_t>(pLogicalSwapchain->effects.size() + pj),
                            std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - t0).count());
                    }
                }

                // Read the previous execution of this image index. The submit below resets the range,
                // so this gives one frame of latency and no stall. Both chains are read because either
                // may be the one submitted, and an inactive chain returns immediately.
                if (pLogicalSwapchain->timingMain.active())
                    pLogicalSwapchain->timingMain.read(pLogicalDevice.get(), index);
                if (pLogicalSwapchain->timingBypass.active())
                    pLogicalSwapchain->timingBypass.read(pLogicalDevice.get(), index);
                // Use the correct NitCalibrationEffect based on bypass state.
                // Main chain's effect reads from the last processed slice (correct when effects are enabled).
                // Bypassed effect chain's effect reads from slice 0.
                if (g_effectsEnabled.load() && pLogicalSwapchain->nitCalibrationEffect) {
                    pLogicalSwapchain->nitCalibrationEffect->updateHdrMetadata(swapchain, index);
                } else if (!g_effectsEnabled.load()) {
                    if (pLogicalSwapchain->defaultHdrDebugEffect) {
                        pLogicalSwapchain->defaultHdrDebugEffect->updateEffect(index);
                    }
                    if (pLogicalSwapchain->defaultHdrEffect) {
                        pLogicalSwapchain->defaultHdrEffect->updateHdrMetadata(swapchain, index);
                    }
                }
            }

            VkSubmitInfo submitInfo;
            submitInfo.sType              = VK_STRUCTURE_TYPE_SUBMIT_INFO;
            submitInfo.pNext              = nullptr;
            submitInfo.waitSemaphoreCount = i == 0 ? pPresentInfo->waitSemaphoreCount : 0;
            submitInfo.pWaitSemaphores    = i == 0 ? pPresentInfo->pWaitSemaphores : nullptr;
            submitInfo.pWaitDstStageMask  = i == 0 ? waitStages : nullptr;
            // Guard: fall back to commandBuffersNoEffect if commandBuffersEffect is empty or effects were cleared
            // (e.g., during a forced swapchain rebuild for pool growth).
            // Submitting stale command buffers that reference destroyed effect resources causes a GPU crash.
            bool useEffectChain             = g_effectsEnabled.load() && !pLogicalSwapchain->effects.empty()
                                              && !pLogicalSwapchain->commandBuffersEffect.empty()
                                              && index < pLogicalSwapchain->commandBuffersEffect.size();
            bool useNoEffectChain           = !useEffectChain && !pLogicalSwapchain->commandBuffersNoEffect.empty()
                                              && index < pLogicalSwapchain->commandBuffersNoEffect.size();
            submitInfo.commandBufferCount   = (useEffectChain || useNoEffectChain) ? 1 : 0;
            submitInfo.pCommandBuffers      = useEffectChain     ? &(pLogicalSwapchain->commandBuffersEffect[index])
                                              : useNoEffectChain ? &(pLogicalSwapchain->commandBuffersNoEffect[index])
                                                                 : nullptr;

            const bool screenshotRequested = g_triggerScreenshot.load();
            VkCommandBuffer copyThenChain[2]; // only for the frame of a screenshot with a picture before the effects
            if (screenshotRequested && submitInfo.commandBufferCount == 1
                && (sharePageRequested() || pConfig->getOption<bool>("screenshotBeforeAfter", false))) {
                copyThenChain[0] = copyBeforeEffects(pLogicalDevice.get(), pLogicalSwapchain, index);
                copyThenChain[1] = submitInfo.pCommandBuffers[0];
                if (copyThenChain[0] != VK_NULL_HANDLE) {
                    submitInfo.commandBufferCount = 2;
                    submitInfo.pCommandBuffers    = copyThenChain;
                }
            }
            submitInfo.signalSemaphoreCount = 1;
            submitInfo.pSignalSemaphores    = &(pLogicalSwapchain->semaphores[index]);

            presentSemaphores[presentSemCount++] = pLogicalSwapchain->semaphores[index];

            VkResult vr = pLogicalDevice->vkd.QueueSubmit(pLogicalDevice->queue, 1, &submitInfo, VK_NULL_HANDLE);
            if (vr != VK_SUCCESS) {
                Logger::err("QueueSubmit FAILED with VkResult=" + std::to_string(static_cast<int>(vr)));
                return vr;
            }

            // Only the chain and image index actually submitted have had their query range reset.
            // Reading any other range would query never reset queries.
            if (useEffectChain) {
                pLogicalSwapchain->timingMain.markSubmitted(index);
            } else if (useNoEffectChain) {
                pLogicalSwapchain->timingBypass.markSubmitted(index);
            }

            // ImGui use return value to decide semaphore swap not isOverlayOpen() as the overlay may close itself during rendering.
            const bool overlayDrawn =
                g_overlayManager.renderOverlay(pLogicalDevice.get(), pLogicalSwapchain, swapchain, index);
            if (overlayDrawn) {
                presentSemaphores[presentSemCount - 1] = g_overlayManager.getOverlaySemaphore(swapchain, index);
            }
            // One requested since the submit waits for the next frame, which can copy the game's image first
            if (screenshotRequested) takeScreenshot(pLogicalSwapchain, swapchain, index, overlayDrawn);
        }

        // Submitted after everything else on the same queue, so it never delays this frame. It only adds one CrystalClear pass
        // per frame while the FP16 test runs.
        if (fp16Bench) fp16Bench->tick();

        // Process any pending screenshot from the previous frame
        processPendingScreenshot();
        VkPresentInfoKHR presentInfo = *pPresentInfo;
        if (!presentUntouched) {
            presentInfo.waitSemaphoreCount = presentSemCount;
            presentInfo.pWaitSemaphores    = presentSemaphores;
        }

        VkResult result = pLogicalDevice->vkd.QueuePresentKHR(queue, &presentInfo);

        // If any swapchain requested a rebuild, force OUT_OF_DATE so the game engine handles it cleanly
        if (forceOutOfDate) {
            return VK_ERROR_OUT_OF_DATE_KHR;
        }

        return result;
    }


    VKAPI_ATTR void VKAPI_CALL
    vkBasalt_DestroySwapchainKHR(VkDevice device, VkSwapchainKHR swapchain, const VkAllocationCallbacks* pAllocator)
    {
        if (!swapchain) return;
        std::scoped_lock l(globalLock);

        auto it = swapchainMap.find(swapchain);
        if (it == swapchainMap.end()) {
            // Swapchain not tracked by us, just pass through
            LogicalDevice* pLogicalDevice = deviceMap[GetKey(device)].get();
            pLogicalDevice->vkd.DestroySwapchainKHR(device, swapchain, pAllocator);
            return;
        }

        // we need to delete the infos of the oldswapchain
        Logger::trace("vkDestroySwapchainKHR " + convertToString(swapchain));
        LogicalDevice* pLogicalDevice = deviceMap[GetKey(device)].get();

        // Drop fake and real image usage records before the handles go away
        unregisterFakeImageUsages(it->second->fakeImages);
        unregisterFakeImageUsages(it->second->images);

        // Wait for the GPU to finish using our internal resources before destroying them.
        pLogicalDevice->vkd.QueueWaitIdle(pLogicalDevice->queue);

        // Cleanup rebuild fence before destroying the swapchain
        if (it->second->rebuildFence != VK_NULL_HANDLE) {
            pLogicalDevice->vkd.DestroyFence(pLogicalDevice->device, it->second->rebuildFence, nullptr);
            it->second->rebuildFence = VK_NULL_HANDLE;
        }
        it->second->destroy();
        const VkSurfaceKHR surface = it->second->surface;
        const bool displayEncoded  = it->second->displayEncoded;
        swapchainMap.erase(it);
        if (displayEncoded && std::ranges::none_of(swapchainMap, [&](const auto& entry) {
                return entry.second->surface == surface && entry.second->displayEncoded;
            })) {
            undescribeSurface(reinterpret_cast<uint64_t>(surface));
        }

        // Cleanup Overlay Resources
        g_overlayManager.destroyOverlay(pLogicalDevice, swapchain);

        pLogicalDevice->vkd.DestroySwapchainKHR(device, swapchain, pAllocator);
    }


    // Enumeration function
    VkResult VKAPI_CALL
    vkBasalt_EnumerateInstanceLayerProperties(uint32_t* pPropertyCount, VkLayerProperties* pProperties)
    {
        if (pPropertyCount) *pPropertyCount = 1;

        if (pProperties) {
            std::strcpy(pProperties->layerName, VKBASALT_NAME);
            std::strcpy(pProperties->description, "a post processing layer");
            pProperties->implementationVersion = 1;
            pProperties->specVersion           = VK_MAKE_VERSION(1, 2, 0);
        }

        return VK_SUCCESS;
    }

    VkResult VKAPI_CALL vkBasalt_EnumerateDeviceLayerProperties(
        VkPhysicalDevice /*physicalDevice*/, uint32_t* pPropertyCount, VkLayerProperties* pProperties)
    {
        return vkBasalt_EnumerateInstanceLayerProperties(pPropertyCount, pProperties);
    }

    VkResult VKAPI_CALL vkBasalt_EnumerateInstanceExtensionProperties(
        const char* pLayerName, uint32_t* pPropertyCount, VkExtensionProperties* /*pProperties*/)
    {
        // If pLayerName is null, the loader is querying global extensions. Return 0 with SUCCESS.
        if (pLayerName != nullptr && std::strcmp(pLayerName, VKBASALT_NAME) != 0) {
            return VK_ERROR_LAYER_NOT_PRESENT;
        }

        // don't expose any extensions
        if (pPropertyCount) {
            *pPropertyCount = 0;
        }
        return VK_SUCCESS;
    }

    VkResult VKAPI_CALL vkBasalt_EnumerateDeviceExtensionProperties(
        VkPhysicalDevice physicalDevice,
        const char* pLayerName,
        uint32_t* pPropertyCount,
        VkExtensionProperties* pProperties)
    {
        // pass through any queries that aren't to us
        if (pLayerName == nullptr || std::strcmp(pLayerName, VKBASALT_NAME) != 0) {
            if (physicalDevice == VK_NULL_HANDLE) {
                return VK_SUCCESS;
            }

            PFN_vkEnumerateDeviceExtensionProperties next = nullptr;
            {
                std::scoped_lock l(globalLock);
                next = instanceDispatchMap[GetKey(physicalDevice)].EnumerateDeviceExtensionProperties;
            }
            return next(physicalDevice, pLayerName, pPropertyCount, pProperties);
        }

        // don't expose any extensions
        if (pPropertyCount) {
            *pPropertyCount = 0;
        }
        return VK_SUCCESS;
    }
} // namespace vkBasalt

extern "C"
{ // these are the entry points for the layer, so they need to be c-linkeable

    VK_BASALT_EXPORT PFN_vkVoidFunction VKAPI_CALL vkBasalt_GetDeviceProcAddr(VkDevice device, const char* pName);
    VK_BASALT_EXPORT PFN_vkVoidFunction VKAPI_CALL vkBasalt_GetInstanceProcAddr(VkInstance instance, const char* pName);

#define GETPROCADDR(func) \
    if (!std::strcmp(pName, "vk" #func)) return (PFN_vkVoidFunction) & vkBasalt::vkBasalt_##func;
    /*
    Return our funktions for the funktions we want to intercept
    the macro takes the name and returns our vkBasalt_##func, if the name is equal
    */

    // vkGetDeviceProcAddr needs to behave like vkGetInstanceProcAddr thanks to some games

#define INTERCEPT_CALLS \
    /* instance chain functions we intercept */ \
    if (!std::strcmp(pName, "vkGetInstanceProcAddr")) return (PFN_vkVoidFunction) & vkBasalt_GetInstanceProcAddr; \
    GETPROCADDR(CreateInstance); \
    GETPROCADDR(DestroyInstance); \
    if (PFN_vkVoidFunction fn = vkBasalt::getSurfaceHook(pName)) return fn; \
\
    /* device chain functions we intercept*/ \
    if (!std::strcmp(pName, "vkGetDeviceProcAddr")) return (PFN_vkVoidFunction) & vkBasalt_GetDeviceProcAddr; \
    GETPROCADDR(CreateDevice); \
    GETPROCADDR(DestroyDevice); \
    GETPROCADDR(CreateSwapchainKHR); \
    GETPROCADDR(GetSwapchainImagesKHR); \
    GETPROCADDR(QueuePresentKHR); \
    GETPROCADDR(DestroySwapchainKHR); \
    if (PFN_vkVoidFunction fn = vkBasalt::getImageHook(pName)) return fn;

    VK_BASALT_EXPORT PFN_vkVoidFunction VKAPI_CALL vkBasalt_GetDeviceProcAddr(VkDevice device, const char* pName)
    {
        vkBasalt::ensureConfig();

        INTERCEPT_CALLS
        if (PFN_vkVoidFunction fn = vkBasalt::getQueueHook(device, pName)) return fn;

        // Called without the lock, see findInstanceFunction
        PFN_vkGetDeviceProcAddr next = nullptr;
        {
            std::scoped_lock l(vkBasalt::globalLock);
            next = vkBasalt::deviceMap[vkBasalt::GetKey(device)]->vkd.GetDeviceProcAddr;
        }
        return next(device, pName);
    }

    VK_BASALT_EXPORT PFN_vkVoidFunction VKAPI_CALL vkBasalt_GetInstanceProcAddr(VkInstance instance, const char* pName)
    {
        if (pName != nullptr) {
            vkBasalt::Logger::trace(std::string("GIPA requested: ") + pName);
        } else {
            vkBasalt::Logger::trace("GIPA requested: nullptr");
        }
        vkBasalt::ensureConfig();
        INTERCEPT_CALLS
        PFN_vkGetInstanceProcAddr next = nullptr;
        {
            std::scoped_lock l(vkBasalt::globalLock);
            next = vkBasalt::instanceDispatchMap[vkBasalt::GetKey(instance)].GetInstanceProcAddr;
        }
        return next(instance, pName);
    }

} // extern "C"
