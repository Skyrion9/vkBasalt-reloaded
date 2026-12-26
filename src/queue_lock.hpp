#pragma once

#include "vulkan_include.hpp"
#include "vkdispatch.hpp"

namespace vkBasalt
{
    struct LogicalDevice;

    // The layer submits its own work to one of the game's queues. Vulkan wants every queue used by one thread at a time, and
    // the game only guards the calls it makes itself. So the game's calls on that queue and the layer's take the same lock.
    // Calls on other queues only pay for a lookup.

    // Replaces the queue functions in the device's dispatch table with locking ones, so every call of the layer goes through.
    void installQueueLock(LogicalDevice* pLogicalDevice);
    void removeQueueLock(LogicalDevice* pLogicalDevice);

    // Hooks for the game's calls, nullptr when the name is another function or the device doesn't have it.
    PFN_vkVoidFunction getQueueHook(VkDevice device, const char* pName);

    // For ImGui, which keeps the queue it was initialized with: submits to the layer's current queue.
    VKAPI_ATTR VkResult VKAPI_CALL
    submitToLayerQueue(VkQueue queue, uint32_t submitCount, const VkSubmitInfo* pSubmits, VkFence fence);

    // Moves the layer's work to the queue the game presents on, if it is of the same family. The present then does not wait
    // behind work on a queue the game uses for something else. Call it with globalLock held.
    void followPresentQueue(LogicalDevice* pLogicalDevice, VkQueue presentQueue);
} // namespace vkBasalt
