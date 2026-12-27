#include "hooks_image.hpp"

#include <algorithm>
#include <cstring>
#include <iterator>
#include <mutex>
#include <string>
#include <vector>

#include "command_buffer.hpp"
#include "config.hpp"
#include "effect_timing.hpp"
#include "fake_image_tracker.hpp"
#include "format.hpp"
#include "image_view.hpp"
#include "layer_globals.hpp"
#include "logger.hpp"
#include "util.hpp"

namespace vkBasalt
{
    static void rerecordAllCommandBuffers(
        LogicalDevice* pLogicalDevice, VkImage depthImage, VkImageView depthImageView, VkFormat depthFormat)
    {
        // Wait for GPU to finish before freeing command buffers to prevent pending state validation errors.
        pLogicalDevice->vkd.QueueWaitIdle(pLogicalDevice->queue);
        for (auto& it_swap : swapchainMap) {
            LogicalSwapchain* pLogicalSwapchain = it_swap.second.get();
            if (pLogicalSwapchain->pLogicalDevice != pLogicalDevice) continue;
            if (pLogicalSwapchain->effects.empty() || pLogicalSwapchain->commandBuffersEffect.empty()) continue;

            pLogicalDevice->vkd.FreeCommandBuffers(
                pLogicalDevice->device, pLogicalDevice->commandPool, pLogicalSwapchain->commandBuffersEffect.size(),
                pLogicalSwapchain->commandBuffersEffect.data());

            pLogicalSwapchain->commandBuffersEffect.clear();
            pLogicalSwapchain->commandBuffersEffect =
                allocateCommandBuffer(pLogicalDevice, pLogicalSwapchain->imageCount);
            Logger::debug("allocated CommandBuffers for swapchain " + convertToString(it_swap.first));

            ChainTiming* timing = resolveTiming(
                pLogicalDevice, pLogicalSwapchain->timingMain, pConfig->getOption<bool>("effectTiming", true));
            writeCommandBuffers(
                pLogicalDevice, pLogicalSwapchain, pLogicalSwapchain->effects, depthImage, depthImageView, depthFormat,
                pLogicalSwapchain->commandBuffersEffect, timing);
            Logger::debug("wrote CommandBuffers");
        }
    }

    static void bindTrackedDepthImage(LogicalDevice* pLogicalDevice, VkImage image)
    {
        auto it = std::ranges::find(pLogicalDevice->depthImages, image);
        if (it == pLogicalDevice->depthImages.end()) return;

        size_t index = std::distance(pLogicalDevice->depthImages.begin(), it);

        if (pLogicalDevice->depthImageViews.size() <= index) {
            pLogicalDevice->depthImageViews.resize(index + 1, VK_NULL_HANDLE);
        }

        if (pLogicalDevice->depthImageViews[index] != VK_NULL_HANDLE) return;

        VkFormat depthFormat = pLogicalDevice->depthFormats[index];
        VkImageView depthImageView =
            createImageViews(pLogicalDevice, depthFormat, {image}, VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_ASPECT_DEPTH_BIT)[0];
        pLogicalDevice->depthImageViews[index] = depthImageView;

        // Only re-record for the first valid depth buffer
        bool isFirstDepthBuffer = true;
        for (size_t i = 0; i < index; ++i) {
            if (pLogicalDevice->depthImageViews[i] != VK_NULL_HANDLE) {
                isFirstDepthBuffer = false;
                break;
            }
        }
        if (isFirstDepthBuffer) {
            rerecordAllCommandBuffers(pLogicalDevice, image, depthImageView, depthFormat);
        }
    }

    static void untrackDepthImage(LogicalDevice* pLogicalDevice, VkImage image)
    {
        for (uint32_t i = 0; i < pLogicalDevice->depthImages.size(); i++) {
            if (pLogicalDevice->depthImages[i] != image) continue;

            pLogicalDevice->depthImages.erase(pLogicalDevice->depthImages.begin() + i);

            if (i < pLogicalDevice->depthImageViews.size()) {
                if (pLogicalDevice->depthImageViews[i] != VK_NULL_HANDLE) {
                    pLogicalDevice->vkd.DestroyImageView(
                        pLogicalDevice->device, pLogicalDevice->depthImageViews[i], nullptr);
                }
                pLogicalDevice->depthImageViews.erase(pLogicalDevice->depthImageViews.begin() + i);
            }
            pLogicalDevice->depthFormats.erase(pLogicalDevice->depthFormats.begin() + i);

            VkImageView depthImageView =
                pLogicalDevice->depthImageViews.empty() ? VK_NULL_HANDLE : pLogicalDevice->depthImageViews[0];
            VkImage depthImage = pLogicalDevice->depthImages.empty() ? VK_NULL_HANDLE : pLogicalDevice->depthImages[0];
            VkFormat depthFormat =
                pLogicalDevice->depthFormats.empty() ? VK_FORMAT_UNDEFINED : pLogicalDevice->depthFormats[0];

            rerecordAllCommandBuffers(pLogicalDevice, depthImage, depthImageView, depthFormat);
            return;
        }
    }

    VKAPI_ATTR VkResult VKAPI_CALL vkBasalt_CreateImageView(
        VkDevice device,
        const VkImageViewCreateInfo* pCreateInfo,
        const VkAllocationCallbacks* pAllocator,
        VkImageView* pView)
    {
        std::scoped_lock l(globalLock);
        LogicalDevice* pLogicalDevice = deviceMap[GetKey(device)].get();

        if (pCreateInfo) {
            VkImageUsageFlags restrictedUsage = 0;
            bool needsRestriction             = false;

            // Only restrict if the image is tracked (i.e., we might have added STORAGE_BIT to it). If it's untracked, it's a regular game image.
            // Therefore we can't safely guess the usage subset without risking VUID-VkImageViewCreateInfo-pNext-02662 or 08931.
            if (getStorageStrippedViewUsage(
                    pLogicalDevice, pCreateInfo->image, pCreateInfo->format, &restrictedUsage)) {
                needsRestriction = true;
            }

            if (needsRestriction) {
                // Patch the game's usage restriction without dropping any other pNext struct.
                // Use VkBaseOutStructure because we temporarily relink the chain, then restore it.
                VkBaseOutStructure* prev = nullptr;
                const void* pNext        = pCreateInfo->pNext;

                while (pNext) {
                    auto* base = const_cast<VkBaseOutStructure*>(reinterpret_cast<const VkBaseOutStructure*>(pNext));

                    if (base->sType == VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO) {
                        VkImageViewUsageCreateInfo patched = *reinterpret_cast<const VkImageViewUsageCreateInfo*>(base);
                        patched.usage &= ~VK_IMAGE_USAGE_STORAGE_BIT;
                        patched.pNext = base->pNext;

                        // Save the original predecessor target, which is base itself, not base->pNext.
                        VkBaseOutStructure* savedPrevNext = base;
                        if (prev) prev->pNext = reinterpret_cast<VkBaseOutStructure*>(&patched);

                        VkImageViewCreateInfo modifiedCreateInfo = *pCreateInfo;
                        if (!prev) modifiedCreateInfo.pNext = &patched;

                        VkResult r =
                            pLogicalDevice->vkd.CreateImageView(device, &modifiedCreateInfo, pAllocator, pView);
                        if (prev) prev->pNext = savedPrevNext;
                        return r;
                    }

#ifdef VK_KHR_extended_flags // Vulkan headers before 1.4.342 don't have it
                    if (base->sType == VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_2_CREATE_INFO_KHR) {
                        VkImageViewUsage2CreateInfoKHR patched =
                            *reinterpret_cast<const VkImageViewUsage2CreateInfoKHR*>(base);
                        patched.usage &= ~VK_IMAGE_USAGE_2_STORAGE_BIT_KHR;
                        patched.pNext = base->pNext;

                        VkBaseOutStructure* savedPrevNext = base;
                        if (prev) prev->pNext = reinterpret_cast<VkBaseOutStructure*>(&patched);

                        VkImageViewCreateInfo modifiedCreateInfo = *pCreateInfo;
                        if (!prev) modifiedCreateInfo.pNext = &patched;

                        VkResult r =
                            pLogicalDevice->vkd.CreateImageView(device, &modifiedCreateInfo, pAllocator, pView);
                        if (prev) prev->pNext = savedPrevNext;
                        return r;
                    }
#endif

                    prev  = base;
                    pNext = base->pNext;
                }

                // No existing structure found, safely prepend ours.
                VkImageViewUsageCreateInfo usageRestriction = {};
                usageRestriction.sType                      = VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO;
                usageRestriction.pNext                      = pCreateInfo->pNext;
                usageRestriction.usage                      = restrictedUsage;

                VkImageViewCreateInfo modifiedCreateInfo = *pCreateInfo;
                modifiedCreateInfo.pNext                 = &usageRestriction;
                return pLogicalDevice->vkd.CreateImageView(device, &modifiedCreateInfo, pAllocator, pView);
            }
        }

        return pLogicalDevice->vkd.CreateImageView(device, pCreateInfo, pAllocator, pView);
    }

    VKAPI_ATTR VkResult VKAPI_CALL vkBasalt_CreateImage(
        VkDevice device, const VkImageCreateInfo* pCreateInfo, const VkAllocationCallbacks* pAllocator, VkImage* pImage)
    {
        std::scoped_lock l(globalLock);
        LogicalDevice* pLogicalDevice        = deviceMap[GetKey(device)].get();
        VkImageCreateInfo modifiedCreateInfo = *pCreateInfo;

        // Fix game bugs: if the game provides a format list with >1 formats but forgets MUTABLE_FORMAT_BIT, add it.
        // This prevents VUID-VkImageCreateInfo-flags-04738 validation errors from poorly written game engines.
        const void* pNext = modifiedCreateInfo.pNext;
        while (pNext) {
            const VkBaseInStructure* base = reinterpret_cast<const VkBaseInStructure*>(pNext);
            if (base->sType == VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO) {
                const VkImageFormatListCreateInfo* formatList =
                    reinterpret_cast<const VkImageFormatListCreateInfo*>(base);
                if (formatList->viewFormatCount > 1
                    && !(modifiedCreateInfo.flags & VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT)) {
                    modifiedCreateInfo.flags |= VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
                }
                break;
            }
            pNext = base->pNext;
        }

        bool isDepth = isDepthFormat(pCreateInfo->format) && pCreateInfo->samples == VK_SAMPLE_COUNT_1_BIT
                       && (pCreateInfo->usage & VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT);
        if (isDepth) {
            // SAMPLED_BIT is required for depth capture visualization and effects that sample depth.
            // TRANSFER_SRC_BIT is required for async screenshot readback of the depth buffer.
            modifiedCreateInfo.usage |= VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        }

        VkResult result = pLogicalDevice->vkd.CreateImage(device, &modifiedCreateInfo, pAllocator, pImage);
        if (result == VK_SUCCESS && pImage && *pImage) {
            // Only track actual depth images for depth capture feature.
            if (isDepth) {
                pLogicalDevice->depthImages.push_back(*pImage);
                pLogicalDevice->depthFormats.push_back(pCreateInfo->format);
            }
        }

        return result;
    }

    VKAPI_ATTR VkResult VKAPI_CALL
    vkBasalt_BindImageMemory(VkDevice device, VkImage image, VkDeviceMemory memory, VkDeviceSize memoryOffset)
    {
        std::scoped_lock l(globalLock);
        LogicalDevice* pLogicalDevice = deviceMap[GetKey(device)].get();

        VkResult result = pLogicalDevice->vkd.BindImageMemory(device, image, memory, memoryOffset);
        bindTrackedDepthImage(pLogicalDevice, image);
        return result;
    }

    VKAPI_ATTR void VKAPI_CALL
    vkBasalt_DestroyImage(VkDevice device, VkImage image, const VkAllocationCallbacks* pAllocator)
    {
        if (!image) return;
        std::scoped_lock l(globalLock);
        LogicalDevice* pLogicalDevice = deviceMap[GetKey(device)].get();

        unregisterFakeImageUsage(image);
        untrackDepthImage(pLogicalDevice, image);
        pLogicalDevice->vkd.DestroyImage(pLogicalDevice->device, image, pAllocator);
    }

#define VKBASALT_IMAGE_HOOK(func) \
    if (!std::strcmp(pName, "vk" #func)) return reinterpret_cast<PFN_vkVoidFunction>(&vkBasalt_##func);

    PFN_vkVoidFunction getImageHook(const char* pName)
    {
        VKBASALT_IMAGE_HOOK(CreateImageView)
        if (std::strcmp(pName, "vkCreateImage") != 0 && std::strcmp(pName, "vkBindImageMemory") != 0
            && std::strcmp(pName, "vkDestroyImage") != 0)
            return nullptr;
        if (pConfig->getOption<std::string>("depthCapture", "off") != "on") return nullptr;
        VKBASALT_IMAGE_HOOK(CreateImage)
        VKBASALT_IMAGE_HOOK(BindImageMemory)
        VKBASALT_IMAGE_HOOK(DestroyImage)
        return nullptr;
    }
#undef VKBASALT_IMAGE_HOOK
} // namespace vkBasalt
