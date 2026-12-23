#ifndef LOGICAL_DEVICE_HPP_INCLUDED
#define LOGICAL_DEVICE_HPP_INCLUDED
#include <chrono>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "fp16_result.hpp"
#include "vulkan_include.hpp"
#include "vkdispatch.hpp"

namespace vkBasalt
{
    class Fp16Benchmark;

    struct LogicalDevice
    {
        DeviceDispatch vkd;
        InstanceDispatch vki;
        VkDevice device{};
        VkPhysicalDevice physicalDevice{};
        VkInstance instance{};
        VkQueue queue{};
        uint32_t queueFamilyIndex{};
        VkCommandPool commandPool{};

        // Timestamp query support, cached at device creation. timestampValidBits == 0 means the queue
        // can't write timestamps at all, so every GPU timing path must gate on it.
        // timestampPeriod is nanoseconds per tick, used to convert query deltas into milliseconds.
        uint32_t timestampValidBits = 0;
        float timestampPeriod       = 0.0f;
        bool supportsMutableFormat{};
        bool supportsSwapchainColorspace = false;
        bool supportsHdrMetadata         = false;
        // shaderFloat16 was supported and enabled at vkCreateDevice, so FP16 shader variants may be used.
        bool supportsFloat16             = false;
        VkFormat swapchainFormat         = VK_FORMAT_UNDEFINED;
        std::vector<VkImage> depthImages;
        std::vector<VkFormat> depthFormats;
        std::vector<VkImageView> depthImageViews;
        VkPhysicalDeviceMemoryProperties memoryProperties{};
        VkPhysicalDeviceProperties physicalDeviceProperties{};
        VkPipelineCache pipelineCache = VK_NULL_HANDLE;
        std::string pipelineCachePath;

        // FP16 test: the running one (or the last one when it failed), the result for this GPU and driver, and whether the
        // test still has to start by itself because there is no result yet.
        std::shared_ptr<Fp16Benchmark> fp16Bench;
        std::optional<Fp16Result> fp16Result;
        bool fp16AutoTestPending = false;
        // Finished runs of a test that is being repeated because its first result was unexpected, and when the next one starts
        std::vector<Fp16Result> fp16Runs;
        std::chrono::steady_clock::time_point fp16NextRun;
    };
} // namespace vkBasalt

#endif // LOGICAL_DEVICE_HPP_INCLUDED
