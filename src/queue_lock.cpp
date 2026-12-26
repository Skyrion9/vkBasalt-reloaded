#include "queue_lock.hpp"

#include <cstring>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <unordered_map>

#include "layer_globals.hpp"
#include "logger.hpp"

namespace vkBasalt
{
    namespace
    {
        struct QueueLock
        {
            std::mutex mutex; // held while a call uses layerQueue
            std::atomic<VkQueue> layerQueue{VK_NULL_HANDLE};
            VkDevice device = VK_NULL_HANDLE;
            DeviceDispatch real{};
            PFN_vkQueueSubmit2 queueSubmit2       = nullptr;
            PFN_vkQueueSubmit2 queueSubmit2KHR    = nullptr;
            PFN_vkQueueBindSparse queueBindSparse = nullptr;
            PFN_vkDeviceWaitIdle deviceWaitIdle   = nullptr;
            PFN_vkGetDeviceQueue2 getDeviceQueue2 = nullptr;

            std::mutex familyMutex;
            std::unordered_map<VkQueue, uint32_t> families;
            bool otherFamilyReported = false;

            // Locks only for the queue the layer uses. It can change while waiting, see followPresentQueue.
            std::unique_lock<std::mutex> lockFor(VkQueue queue)
            {
                if (queue != layerQueue.load(std::memory_order_acquire)) return {};
                return std::unique_lock(mutex);
            }
        };

        // Queues and devices share the loader's dispatch key, see GetKey. Not in deviceMap, because the layer calls these
        // functions with globalLock held and the game without it.
        std::shared_mutex s_locksMutex;
        std::unordered_map<void*, std::shared_ptr<QueueLock>> s_locks;

        std::shared_ptr<QueueLock> find(void* key)
        {
            std::shared_lock lock(s_locksMutex);
            auto it = s_locks.find(key);
            return it != s_locks.end() ? it->second : nullptr;
        }

        VKAPI_ATTR VkResult VKAPI_CALL
        lockedQueueSubmit(VkQueue queue, uint32_t count, const VkSubmitInfo* pSubmits, VkFence fence)
        {
            auto q = find(GetKey(queue));
            if (!q) return VK_ERROR_DEVICE_LOST;
            auto lock = q->lockFor(queue);
            return q->real.QueueSubmit(queue, count, pSubmits, fence);
        }

        VKAPI_ATTR VkResult VKAPI_CALL
        lockedQueueSubmit2(VkQueue queue, uint32_t count, const VkSubmitInfo2* pSubmits, VkFence fence)
        {
            auto q = find(GetKey(queue));
            if (!q) return VK_ERROR_DEVICE_LOST;
            auto lock = q->lockFor(queue);
            return (q->queueSubmit2 ? q->queueSubmit2 : q->queueSubmit2KHR)(queue, count, pSubmits, fence);
        }

        VKAPI_ATTR VkResult VKAPI_CALL
        lockedQueueBindSparse(VkQueue queue, uint32_t count, const VkBindSparseInfo* pBindInfo, VkFence fence)
        {
            auto q = find(GetKey(queue));
            if (!q) return VK_ERROR_DEVICE_LOST;
            auto lock = q->lockFor(queue);
            return q->queueBindSparse(queue, count, pBindInfo, fence);
        }

        VKAPI_ATTR VkResult VKAPI_CALL lockedQueuePresentKHR(VkQueue queue, const VkPresentInfoKHR* pPresentInfo)
        {
            auto q = find(GetKey(queue));
            if (!q) return VK_ERROR_DEVICE_LOST;
            auto lock = q->lockFor(queue);
            return q->real.QueuePresentKHR(queue, pPresentInfo);
        }

        VKAPI_ATTR VkResult VKAPI_CALL lockedQueueWaitIdle(VkQueue queue)
        {
            auto q = find(GetKey(queue));
            if (!q) return VK_ERROR_DEVICE_LOST;
            auto lock = q->lockFor(queue);
            return q->real.QueueWaitIdle(queue);
        }

        VKAPI_ATTR VkResult VKAPI_CALL lockedDeviceWaitIdle(VkDevice device)
        {
            auto q = find(GetKey(device));
            if (!q) return VK_ERROR_DEVICE_LOST;
            std::scoped_lock lock(q->mutex);
            return q->deviceWaitIdle(device);
        }

        // The layer's own wait. A plain vkQueueWaitIdle under the lock could wait for work that needs a semaphore signaled by
        // the game's next submit, which would wait for the lock. So only the submit of a fence is locked.
        VKAPI_ATTR VkResult VKAPI_CALL layerQueueWaitIdle(VkQueue queue)
        {
            auto q = find(GetKey(queue));
            if (!q) return VK_ERROR_DEVICE_LOST;
            VkFenceCreateInfo info = {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, .pNext = nullptr, .flags = 0};
            VkFence fence          = VK_NULL_HANDLE;
            if (q->real.CreateFence(q->device, &info, nullptr, &fence) != VK_SUCCESS) return lockedQueueWaitIdle(queue);
            VkResult result = lockedQueueSubmit(queue, 0, nullptr, fence);
            if (result == VK_SUCCESS) result = q->real.WaitForFences(q->device, 1, &fence, VK_TRUE, UINT64_MAX);
            q->real.DestroyFence(q->device, fence, nullptr);
            return result;
        }

        VKAPI_ATTR void VKAPI_CALL
        hookedGetDeviceQueue(VkDevice device, uint32_t family, uint32_t index, VkQueue* pQueue)
        {
            auto q = find(GetKey(device));
            if (!q) return;
            q->real.GetDeviceQueue(device, family, index, pQueue);
            std::scoped_lock lock(q->familyMutex);
            if (*pQueue) q->families[*pQueue] = family;
        }

        VKAPI_ATTR void VKAPI_CALL
        hookedGetDeviceQueue2(VkDevice device, const VkDeviceQueueInfo2* pQueueInfo, VkQueue* pQueue)
        {
            auto q = find(GetKey(device));
            if (!q) return;
            q->getDeviceQueue2(device, pQueueInfo, pQueue);
            std::scoped_lock lock(q->familyMutex);
            // The layer's command pool is not protected, so it can't work on a protected queue
            if (*pQueue && pQueueInfo->flags == 0) q->families[*pQueue] = pQueueInfo->queueFamilyIndex;
        }
    } // namespace

    void installQueueLock(LogicalDevice* pLogicalDevice)
    {
        auto q        = std::make_shared<QueueLock>();
        q->device     = pLogicalDevice->device;
        q->real       = pLogicalDevice->vkd;
        q->layerQueue = pLogicalDevice->queue;
        auto load     = [&](auto& func, const char* name) {
            func =
                reinterpret_cast<std::remove_reference_t<decltype(func)>>(q->real.GetDeviceProcAddr(q->device, name));
        };
        load(q->queueSubmit2, "vkQueueSubmit2");
        load(q->queueSubmit2KHR, "vkQueueSubmit2KHR");
        load(q->queueBindSparse, "vkQueueBindSparse");
        load(q->deviceWaitIdle, "vkDeviceWaitIdle");
        load(q->getDeviceQueue2, "vkGetDeviceQueue2");
        {
            std::unique_lock lock(s_locksMutex);
            s_locks[GetKey(q->device)] = q;
        }
        pLogicalDevice->vkd.QueueSubmit     = lockedQueueSubmit;
        pLogicalDevice->vkd.QueueWaitIdle   = layerQueueWaitIdle;
        pLogicalDevice->vkd.QueuePresentKHR = lockedQueuePresentKHR;
    }

    void removeQueueLock(LogicalDevice* pLogicalDevice)
    {
        std::unique_lock lock(s_locksMutex);
        s_locks.erase(GetKey(pLogicalDevice->device));
    }

    PFN_vkVoidFunction getQueueHook(VkDevice device, const char* pName)
    {
        if (std::strncmp(pName, "vkQueue", 7) != 0 && std::strcmp(pName, "vkDeviceWaitIdle") != 0
            && std::strncmp(pName, "vkGetDeviceQueue", 16) != 0)
            return nullptr;
        auto q = find(GetKey(device));
        if (!q) return nullptr;
        const auto is = [&](const char* name) { return std::strcmp(pName, name) == 0; };
        if (is("vkQueueSubmit")) return reinterpret_cast<PFN_vkVoidFunction>(lockedQueueSubmit);
        if (is("vkQueueWaitIdle")) return reinterpret_cast<PFN_vkVoidFunction>(lockedQueueWaitIdle);
        if (is("vkGetDeviceQueue")) return reinterpret_cast<PFN_vkVoidFunction>(hookedGetDeviceQueue);
        if (is("vkDeviceWaitIdle")) return reinterpret_cast<PFN_vkVoidFunction>(lockedDeviceWaitIdle);
        if ((is("vkQueueSubmit2") && q->queueSubmit2) || (is("vkQueueSubmit2KHR") && q->queueSubmit2KHR))
            return reinterpret_cast<PFN_vkVoidFunction>(lockedQueueSubmit2);
        if (is("vkQueueBindSparse") && q->queueBindSparse)
            return reinterpret_cast<PFN_vkVoidFunction>(lockedQueueBindSparse);
        if (is("vkGetDeviceQueue2") && q->getDeviceQueue2)
            return reinterpret_cast<PFN_vkVoidFunction>(hookedGetDeviceQueue2);
        return nullptr;
    }

    VKAPI_ATTR VkResult VKAPI_CALL
    submitToLayerQueue(VkQueue queue, uint32_t submitCount, const VkSubmitInfo* pSubmits, VkFence fence)
    {
        auto q = find(GetKey(queue));
        if (!q) return VK_ERROR_DEVICE_LOST;
        return lockedQueueSubmit(q->layerQueue.load(), submitCount, pSubmits, fence);
    }

    void followPresentQueue(LogicalDevice* pLogicalDevice, VkQueue presentQueue)
    {
        if (!pLogicalDevice->queue || presentQueue == pLogicalDevice->queue)
            return; // no queue: no effects on this device
        auto q = find(GetKey(presentQueue));
        if (!q) return;
        uint32_t family = VK_QUEUE_FAMILY_IGNORED;
        {
            std::scoped_lock lock(q->familyMutex);
            if (auto it = q->families.find(presentQueue); it != q->families.end()) family = it->second;
        }
        if (family != pLogicalDevice->queueFamilyIndex) {
            if (!q->otherFamilyReported) {
                q->otherFamilyReported = true;
                Logger::warn(
                    "The game presents from queue family " + std::to_string(family) + ", effects run on family "
                    + std::to_string(pLogicalDevice->queueFamilyIndex) + ". This can add latency.");
            }
            return;
        }
        // The last frame's work on the old queue may still use the command buffers this frame records again
        pLogicalDevice->vkd.QueueWaitIdle(pLogicalDevice->queue);
        std::scoped_lock lock(q->mutex);
        q->layerQueue         = presentQueue;
        pLogicalDevice->queue = presentQueue;
        Logger::info("Effects now run on the queue the game presents from");
    }
} // namespace vkBasalt
