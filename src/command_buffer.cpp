#include "command_buffer.hpp"

#include <cstdint>
#include <memory>
#include <vector>
#include <vulkan/vulkan_core.h>

#include "effect.hpp"
#include "format.hpp"
#include "logger.hpp"
#include "logical_device.hpp"
#include "logical_swapchain.hpp"
#include "util.hpp"
#include "vulkan_include.hpp"
#include "compute_pass.hpp"
#include "test_hooks.hpp"

namespace vkBasalt
{
    std::vector<VkCommandBuffer> allocateCommandBuffer(LogicalDevice* pLogicalDevice, uint32_t count)
    {
        std::vector<VkCommandBuffer> commandBuffers(count);

        VkCommandBufferAllocateInfo allocInfo;
        allocInfo.sType              = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
        allocInfo.pNext              = nullptr;
        allocInfo.level              = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        allocInfo.commandPool        = pLogicalDevice->commandPool;
        allocInfo.commandBufferCount = count;

        VkResult result =
            pLogicalDevice->vkd.AllocateCommandBuffers(pLogicalDevice->device, &allocInfo, commandBuffers.data());
        ASSERT_VULKAN(result);
        for (uint32_t i = 0; i < count; i++) {
            // initialize dispatch tables for commandBuffers since the are dispatchable objects
            initializeDispatchTable(commandBuffers[i], pLogicalDevice->device);
        }

        return commandBuffers;
    }

    VkCommandBuffer beginSingleTimeCommands(LogicalDevice* pLogicalDevice)
    {
        VkCommandBufferAllocateInfo allocInfo = {
            .sType              = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
            .commandPool        = pLogicalDevice->commandPool,
            .level              = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
            .commandBufferCount = 1};
        VkCommandBuffer commandBuffer = nullptr;
        pLogicalDevice->vkd.AllocateCommandBuffers(pLogicalDevice->device, &allocInfo, &commandBuffer);
        // initialize dispatch table for commandBuffer since it is a dispatchable object
        initializeDispatchTable(commandBuffer, pLogicalDevice->device);

        VkCommandBufferBeginInfo beginInfo = {
            .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
        pLogicalDevice->vkd.BeginCommandBuffer(commandBuffer, &beginInfo);
        return commandBuffer;
    }

    void endSingleTimeCommands(LogicalDevice* pLogicalDevice, VkCommandBuffer commandBuffer)
    {
        pLogicalDevice->vkd.EndCommandBuffer(commandBuffer);
        VkSubmitInfo submitInfo = {
            .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &commandBuffer};
        pLogicalDevice->vkd.QueueSubmit(pLogicalDevice->queue, 1, &submitInfo, VK_NULL_HANDLE);
        pLogicalDevice->vkd.QueueWaitIdle(pLogicalDevice->queue);
        pLogicalDevice->vkd.FreeCommandBuffers(pLogicalDevice->device, pLogicalDevice->commandPool, 1, &commandBuffer);
    }

    void writeCommandBuffers(
        LogicalDevice* pLogicalDevice,
        LogicalSwapchain* pLogicalSwapchain,
        const std::vector<std::shared_ptr<vkBasalt::Effect>>& effects,
        VkImage depthImage,
        VkImageView depthImageView,
        VkFormat depthFormat,
        std::vector<VkCommandBuffer> commandBuffers,
        ChainTiming* timing)
    {
        // Slot layout must match exactly what gets recorded below. Any slot left unwritten makes
        // GetQueryPoolResults return VK_NOT_READY, so compute passes are only given slots
        // when the block that records them will actually run.
        if (timing) {
            std::vector<std::string> names;
            for (const auto& e : effects)
                names.push_back(e->getName());
            if (pLogicalSwapchain && !effects.empty()) {
                bool anyPassEnabled = false;
                for (const auto& p : pLogicalSwapchain->computePasses)
                    if (p->isEnabled()) {
                        anyPassEnabled = true;
                        break;
                    }
                if (anyPassEnabled)
                    for (const auto& p : pLogicalSwapchain->computePasses)
                        names.push_back(p->getName());
            }
            timing->ensure(pLogicalDevice, names, static_cast<uint32_t>(commandBuffers.size()));
        }

        VkCommandBufferBeginInfo beginInfo = {};

        beginInfo.sType            = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        beginInfo.pNext            = nullptr;
        beginInfo.flags            = VK_COMMAND_BUFFER_USAGE_SIMULTANEOUS_USE_BIT;
        beginInfo.pInheritanceInfo = nullptr;

        // Dynamically set chain position based on the effects vector being recorded.
        // This allows the same effect instances to be safely reused in different chains
        // (e.g., the main effect chain vs the bypassed effect chain, which can maintain HDR).
        for (size_t ei = 0; ei < effects.size(); ei++) {
            effects[ei]->useDepthImage(depthImageView);
            effects[ei]->setChainPosition(ei == 0, ei == effects.size() - 1);
        }

        for (uint32_t i = 0; i < commandBuffers.size(); i++) {
            VkResult result = pLogicalDevice->vkd.BeginCommandBuffer(commandBuffers[i], &beginInfo);
            ASSERT_VULKAN(result);
            if (timing) timing->recordBegin(pLogicalDevice, commandBuffers[i], i);

            VkImageMemoryBarrier memoryBarrier;
            memoryBarrier.sType     = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
            memoryBarrier.pNext     = nullptr;
            memoryBarrier.image     = depthImage;
            memoryBarrier.oldLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
            memoryBarrier.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

            // Fixed: Must match the srcStageMask (LATE_FRAGMENT_TESTS writes to depth)
            memoryBarrier.srcAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
            memoryBarrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;

            memoryBarrier.srcQueueFamilyIndex           = VK_QUEUE_FAMILY_IGNORED;
            memoryBarrier.dstQueueFamilyIndex           = VK_QUEUE_FAMILY_IGNORED;
            memoryBarrier.subresourceRange.aspectMask   = isStencilFormat(depthFormat)
                                                              ? VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT
                                                              : VK_IMAGE_ASPECT_DEPTH_BIT;
            memoryBarrier.subresourceRange.baseMipLevel = 0;
            memoryBarrier.subresourceRange.levelCount   = 1;
            memoryBarrier.subresourceRange.baseArrayLayer = 0;
            memoryBarrier.subresourceRange.layerCount     = 1;

            if (depthImageView) {
                pLogicalDevice->vkd.CmdPipelineBarrier(
                    commandBuffers[i],
                    VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT, // Don't need catch all flags.
                    VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1, &memoryBarrier);
            }

            if (!effects.empty()) recordTestPicture(pLogicalDevice, pLogicalSwapchain, commandBuffers[i], i);
            if (!effects.empty() && pLogicalSwapchain && pLogicalSwapchain->testScene)
                pLogicalSwapchain->testScene->record(commandBuffers[i], i);

            for (size_t ei = 0; ei < effects.size(); ei++) {
                Logger::debug("before applying effect " + convertToString(effects[ei]));
                const uint32_t slot = static_cast<uint32_t>(ei);
                if (timing) timing->recordSlot(pLogicalDevice, commandBuffers[i], i, slot, true);
                effects[ei]->applyEffect(i, commandBuffers[i]);
                if (timing) timing->recordSlot(pLogicalDevice, commandBuffers[i], i, slot, false);
            }

            if (pLogicalSwapchain && !pLogicalSwapchain->computePasses.empty() && !effects.empty()) {
                bool anyComputePassEnabled = false;
                for (auto& pass : pLogicalSwapchain->computePasses) {
                    if (pass->isEnabled()) {
                        anyComputePassEnabled = true;
                        break;
                    }
                }

                // Only transition the source images for compute passes. If lastEffectWroteToReal is false, FrameAnalyzer reads from fake images
                // which are already in SHADER_READ_ONLY_OPTIMAL (left by the previous effect), so no transition is needed.
                // If true, it reads from real images, which the last effect left in PRESENT_SRC_KHR: as last in chain its final barrier
                // (SimpleEffect, Cmaa2Effect) or its render pass finalLayout (clarity, SMAA, NitCalibration) ends there.
                if (anyComputePassEnabled) {
                    VkImageMemoryBarrier barrier = {};
                    barrier.sType                = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
                    barrier.srcQueueFamilyIndex  = VK_QUEUE_FAMILY_IGNORED;
                    barrier.dstQueueFamilyIndex  = VK_QUEUE_FAMILY_IGNORED;
                    barrier.subresourceRange     = {
                        .aspectMask     = VK_IMAGE_ASPECT_COLOR_BIT,
                        .baseMipLevel   = 0,
                        .levelCount     = 1,
                        .baseArrayLayer = 0,
                        .layerCount     = 1};

                    if (pLogicalSwapchain->lastEffectWroteToReal) {
                        barrier.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT;
                        barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
                        barrier.oldLayout     = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
                        barrier.newLayout     = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
                        barrier.image         = pLogicalSwapchain->images[i];
                    } else {
                        // Reading from fake images. If the only effect was Transfer or NitCalibration, it left the image in PRESENT_SRC_KHR.
                        // Otherwise, the last graphics effect left it in SHADER_READ_ONLY_OPTIMAL.
                        bool expectPresentSrc = false;
                        if (!pLogicalSwapchain->effects.empty() && pLogicalSwapchain->effects.size() == 1) {
                            std::string name = pLogicalSwapchain->effects.back()->getName();
                            if (name == "transfer" || name == "nitcalibration") {
                                expectPresentSrc = true;
                            }
                        }
                        barrier.srcAccessMask =
                            expectPresentSrc ? VK_ACCESS_MEMORY_READ_BIT : VK_ACCESS_SHADER_WRITE_BIT;
                        barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
                        barrier.oldLayout     = expectPresentSrc ? VK_IMAGE_LAYOUT_PRESENT_SRC_KHR
                                                                 : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
                        barrier.newLayout     = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

                        uint32_t srcSlice = pLogicalSwapchain->computeSrcSlice;
                        barrier.image     = pLogicalSwapchain->fakeImages[pLogicalSwapchain->imageCount * srcSlice + i];
                    }

                    pLogicalDevice->vkd.CmdPipelineBarrier(
                        commandBuffers[i], VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0,
                        0, nullptr, 0, nullptr, 1, &barrier);

                    for (size_t pj = 0; pj < pLogicalSwapchain->computePasses.size(); pj++) {
                        auto& pass          = pLogicalSwapchain->computePasses[pj];
                        const uint32_t slot = static_cast<uint32_t>(effects.size() + pj);
                        // Timestamps are written even for a disabled pass so every allocated slot is filled.
                        if (timing) timing->recordSlot(pLogicalDevice, commandBuffers[i], i, slot, true);
                        if (pass->isEnabled()) pass->recordCommands(commandBuffers[i], i);
                        if (timing) timing->recordSlot(pLogicalDevice, commandBuffers[i], i, slot, false);
                    }

                    // Restore layouts after compute pass
                    if (pLogicalSwapchain->lastEffectWroteToReal) {
                        barrier.srcAccessMask = VK_ACCESS_SHADER_READ_BIT;
                        barrier.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT;
                        barrier.oldLayout     = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
                        barrier.newLayout     = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
                        barrier.image         = pLogicalSwapchain->images[i];
                        pLogicalDevice->vkd.CmdPipelineBarrier(
                            commandBuffers[i], VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                            VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, nullptr, 0, nullptr, 1, &barrier);
                    } else {
                        // Restore fake image to PRESENT_SRC_KHR (the final restore barrier at the end of writeCommandBuffers
                        // uses UNDEFINED -> PRESENT_SRC_KHR, so we just need to ensure it's not in a conflicting state).
                        barrier.srcAccessMask = VK_ACCESS_SHADER_READ_BIT;
                        barrier.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT;
                        barrier.oldLayout     = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
                        barrier.newLayout     = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;

                        uint32_t srcSlice = pLogicalSwapchain->computeSrcSlice;
                        barrier.image     = pLogicalSwapchain->fakeImages[pLogicalSwapchain->imageCount * srcSlice + i];
                        pLogicalDevice->vkd.CmdPipelineBarrier(
                            commandBuffers[i], VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                            VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, nullptr, 0, nullptr, 1, &barrier);
                    }
                }
            }

            // Restore Slice 0 (the game's render target) to PRESENT_SRC_KHR so the game's next vkAcquireNextImageKHR doesn't fail
            // validation due to a layout mismatch, use UNDEFINED as oldLayout to safely discard contents and avoid validation errors.
            // Not needed when the first effect did that already: a second transition stalls the queue and, coming from UNDEFINED,
            // makes the driver reset the image's compression data. With three or more effects slice 0 can be written again later.
            const bool slice0Restored = !effects.empty() && effects.size() <= 2 && effects[0]->restoresInputLayout();
            if (pLogicalSwapchain && !pLogicalSwapchain->fakeImages.empty() && !slice0Restored) {
                VkImageMemoryBarrier restoreBarrier = {};
                restoreBarrier.sType                = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
                restoreBarrier.srcAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT
                                               | VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
                restoreBarrier.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT;
                restoreBarrier.oldLayout     = VK_IMAGE_LAYOUT_UNDEFINED;
                restoreBarrier.newLayout     = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
                restoreBarrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                restoreBarrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                restoreBarrier.image               = pLogicalSwapchain->fakeImages[i]; // Slice 0 for this frame index
                restoreBarrier.subresourceRange    = {
                    .aspectMask     = VK_IMAGE_ASPECT_COLOR_BIT,
                    .baseMipLevel   = 0,
                    .levelCount     = 1,
                    .baseArrayLayer = 0,
                    .layerCount     = 1};

                pLogicalDevice->vkd.CmdPipelineBarrier(
                    commandBuffers[i], VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0,
                    nullptr, 0, nullptr, 1, &restoreBarrier);
            }

            // Prepare the second barrier to transition depth back to the game
            memoryBarrier.oldLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            memoryBarrier.newLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;

            // Fixed: It was read by the fragment shader
            memoryBarrier.srcAccessMask = VK_ACCESS_SHADER_READ_BIT;
            // Fixed: The game will read/write depth in the next frame
            memoryBarrier.dstAccessMask =
                VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;

            if (depthImageView) {
                pLogicalDevice->vkd.CmdPipelineBarrier(
                    commandBuffers[i],
                    // Fixed: Wait for the fragment shader to finish reading
                    VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                    // Fixed: Only block the depth test stages of the next frame, not ALL_COMMANDS
                    VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT, 0, 0,
                    nullptr, 0, nullptr, 1, &memoryBarrier);
            }

            result = pLogicalDevice->vkd.EndCommandBuffer(commandBuffers[i]);
            ASSERT_VULKAN(result);
        }
    }

    std::vector<VkSemaphore> createSemaphores(LogicalDevice* pLogicalDevice, uint32_t count)
    {
        std::vector<VkSemaphore> semaphores(count);
        VkSemaphoreCreateInfo info;
        info.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
        info.pNext = nullptr;
        info.flags = 0;

        for (uint32_t i = 0; i < count; i++) {
            VkResult result =
                pLogicalDevice->vkd.CreateSemaphore(pLogicalDevice->device, &info, nullptr, &semaphores[i]);
            ASSERT_VULKAN(result);
        }
        return semaphores;
    }

} // namespace vkBasalt
