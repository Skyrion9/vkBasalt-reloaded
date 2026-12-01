#ifndef COMMAND_BUFFER_HPP_INCLUDED
#define COMMAND_BUFFER_HPP_INCLUDED
#include <vector>
#include <fstream>
#include <string>
#include <iostream>
#include <vector>
#include <memory>

#include "vulkan_include.hpp"
#include "logical_device.hpp"
#include "effect_timing.hpp"
#include "effect.hpp"

namespace vkBasalt
{

    std::vector<VkCommandBuffer> allocateCommandBuffer(LogicalDevice* pLogicalDevice, uint32_t count);

    // Allocates a primary command buffer from the device pool and begins it for a single submit.
    VkCommandBuffer beginSingleTimeCommands(LogicalDevice* pLogicalDevice);
    // Ends commandBuffer, submits it, waits for the queue to go idle and frees it. Blocking: setup paths only (resource
    // uploads, initial layouts), never per frame.
    void endSingleTimeCommands(LogicalDevice* pLogicalDevice, VkCommandBuffer commandBuffer);

    struct LogicalSwapchain;

    void writeCommandBuffers(
        LogicalDevice* pLogicalDevice,
        LogicalSwapchain* pLogicalSwapchain,
        const std::vector<std::shared_ptr<Effect>>& effects,
        VkImage depthImage,
        VkImageView depthImageView,
        VkFormat depthFormat,
        std::vector<VkCommandBuffer> commandBuffers,
        ChainTiming* timing = nullptr);

    std::vector<VkSemaphore> createSemaphores(LogicalDevice* pLogicalDevice, uint32_t count);
} // namespace vkBasalt

#endif // COMMAND_BUFFER_HPP_INCLUDED
