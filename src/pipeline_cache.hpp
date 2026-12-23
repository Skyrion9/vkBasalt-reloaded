#pragma once

#include "vulkan_include.hpp"
#include "vkdispatch.hpp"
#include <string>
#include <vector>

namespace vkBasalt
{
    // Identifies the GPU and driver version. Whatever is saved under it (pipeline cache, FP16 test result) becomes invalid
    // together when either one changes.
    std::string gpuDriverKey(const VkPhysicalDeviceProperties& gpu);

    // Cache path for this GPU and driver version. Automatically invalidates when the driver is updated.
    std::string getPipelineCachePath(VkPhysicalDevice physicalDevice, InstanceDispatch& vki);

    // Load serialized cache data from disk. Returns empty vector if missing/corrupt.
    std::vector<uint8_t> loadPipelineCacheData(const std::string& path);

    // Serialize and save cache data to disk.
    void savePipelineCacheData(VkDevice device, DeviceDispatch& vkd, VkPipelineCache cache, const std::string& path);
} // namespace vkBasalt
