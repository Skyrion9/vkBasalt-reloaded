#include "overlay_manager.hpp"

#include <sys/types.h>
#include <unistd.h>
#include <vulkan/vulkan_core.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>

#include "imgui_overlay.hpp"
#include "logical_device.hpp"
#include "logical_swapchain.hpp"
#include "config.hpp"
#include "command_buffer.hpp"
#include "format.hpp"
#include "logger.hpp"

namespace vkBasalt
{
    extern pid_t g_layer_init_pid;

    OverlayManager::OverlayManager()  = default;
    OverlayManager::~OverlayManager() = default;

    void OverlayManager::initOverlay(
        LogicalDevice* pDevice,
        LogicalSwapchain* pSwapchain,
        VkSwapchainKHR swapchain,
        VkFormat format,
        Config* pConfig)
    {
        std::scoped_lock lock(m_mutex);
        // Skip in forked child processes (Vulkan Loader invalidates handles)
        if (getpid() != g_layer_init_pid) {
            Logger::debug("Fork detected! Skipping ImGui initialization in child process.");
            return;
        }

        // There is one ImGui context with the Vulkan objects of one device. Sharing it with a second device (a launcher and
        // its game in one process) mixes their handles, and crashes once the first device is gone.
        if (m_imguiDevice && m_imguiDevice != pDevice) {
            Logger::warn("the overlay is in use on another Vulkan device, this swapchain gets none");
            return;
        }
        m_imguiDevice = pDevice;

        auto overlay = std::make_shared<ImGuiOverlay>(pDevice, pSwapchain, pConfig);
        overlay->initImGui(format);

        // The swapchain this one replaces is destroyed already, or will be soon when the game passed it as oldSwapchain
        std::shared_ptr<ImGuiOverlay> previous = std::move(m_retiredOverlay);
        for (const auto& [other, candidate] : m_overlayMap)
            if (candidate && candidate->surface() == pSwapchain->surface) previous = candidate;
        if (previous) previous->moveUiStateTo(*overlay);

        m_overlayMap[swapchain]        = overlay;
        m_commandBuffersMap[swapchain] = allocateCommandBuffer(pDevice, pSwapchain->imageCount);
        m_semaphoresMap[swapchain]     = createSemaphores(pDevice, pSwapchain->imageCount);

        // Created signaled so the first frame of every image passes the wait without blocking.
        auto& fences = m_fencesMap[swapchain];
        fences.assign(pSwapchain->imageCount, VK_NULL_HANDLE);
        VkFenceCreateInfo fenceInfo = {
            .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, .flags = VK_FENCE_CREATE_SIGNALED_BIT};
        for (auto& fence : fences) {
            pDevice->vkd.CreateFence(pDevice->device, &fenceInfo, nullptr, &fence);
        }
    }

    bool OverlayManager::renderOverlay(
        LogicalDevice* pDevice, LogicalSwapchain* pSwapchain, VkSwapchainKHR swapchain, uint32_t imageIndex)
    {
        std::scoped_lock lock(m_mutex);
        auto overlayIt = m_overlayMap.find(swapchain);
        if (overlayIt == m_overlayMap.end() || !overlayIt->second) {
            return false;
        }

        // Propagate overlay visibility to all compute passes so they can skip GPU work when UI is hidden
        bool overlayOpen = overlayIt->second->isOverlayOpen();
        for (auto& pass : pSwapchain->computePasses) {
            pass->setOverlayVisible(overlayOpen);
        }

        // Closed: nothing to draw, the present waits on the effect chain's semaphore directly
        if (!overlayOpen && !overlayIt->second->showsMessage()) return false;

        VkCommandBuffer overlayCmdBuf = m_commandBuffersMap[swapchain][imageIndex];
        // Normally already signaled (the image's previous frame finished long ago), so this costs nothing; it only
        // blocks when resetting would otherwise hit a command buffer that is still pending.
        VkFence overlayFence = m_fencesMap[swapchain][imageIndex];
        pDevice->vkd.WaitForFences(pDevice->device, 1, &overlayFence, VK_TRUE, UINT64_MAX);
        pDevice->vkd.ResetFences(pDevice->device, 1, &overlayFence);
        pDevice->vkd.ResetCommandBuffer(overlayCmdBuf, 0);

        VkCommandBufferBeginInfo beginInfo = {};
        beginInfo.sType                    = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        beginInfo.flags                    = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        pDevice->vkd.BeginCommandBuffer(overlayCmdBuf, &beginInfo);

        VkFormat unormFormat = convertToUNORM(pSwapchain->format);
        overlayIt->second->processFrame(
            overlayCmdBuf, imageIndex, unormFormat, pSwapchain->imageExtent.width, pSwapchain->imageExtent.height);

        pDevice->vkd.EndCommandBuffer(overlayCmdBuf);

        VkSemaphore effectSem                 = pSwapchain->semaphores[imageIndex];
        VkSemaphore overlaySem                = m_semaphoresMap[swapchain][imageIndex];
        VkPipelineStageFlags overlayWaitStage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;

        VkSubmitInfo overlaySubmitInfo         = {};
        overlaySubmitInfo.sType                = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        overlaySubmitInfo.waitSemaphoreCount   = 1;
        overlaySubmitInfo.pWaitSemaphores      = &effectSem;
        overlaySubmitInfo.pWaitDstStageMask    = &overlayWaitStage;
        overlaySubmitInfo.commandBufferCount   = 1;
        overlaySubmitInfo.pCommandBuffers      = &overlayCmdBuf;
        overlaySubmitInfo.signalSemaphoreCount = 1;
        overlaySubmitInfo.pSignalSemaphores    = &overlaySem;

        pDevice->vkd.QueueSubmit(pDevice->queue, 1, &overlaySubmitInfo, overlayFence);
        return true;
    }

    void OverlayManager::destroyOverlay(LogicalDevice* pDevice, VkSwapchainKHR swapchain)
    {
        std::scoped_lock lock(m_mutex);
        // Let in flight overlay submissions finish before anything they use is freed.
        if (m_fencesMap.count(swapchain)) {
            auto& fences = m_fencesMap[swapchain];
            if (!fences.empty()) {
                pDevice->vkd.WaitForFences(
                    pDevice->device, static_cast<uint32_t>(fences.size()), fences.data(), VK_TRUE, UINT64_MAX);
            }
            for (auto fence : fences) {
                pDevice->vkd.DestroyFence(pDevice->device, fence, nullptr);
            }
            m_fencesMap.erase(swapchain);
        }

        auto it = m_overlayMap.find(swapchain);
        if (it != m_overlayMap.end() && it->second) {
            // Kept for the next swapchain, unless one took over already
            const bool replaced = std::ranges::any_of(m_overlayMap, [&](const auto& other) {
                return other.first != swapchain && other.second && other.second->surface() == it->second->surface();
            });
            it->second->releaseResources();
            if (!replaced) m_retiredOverlay = it->second;
        }
        m_overlayMap.erase(swapchain);
        if (m_overlayMap.empty()) m_imguiDevice = nullptr;

        if (m_commandBuffersMap.count(swapchain)) {
            auto& cmds = m_commandBuffersMap[swapchain];
            if (!cmds.empty()) {
                pDevice->vkd.FreeCommandBuffers(pDevice->device, pDevice->commandPool, cmds.size(), cmds.data());
            }
            m_commandBuffersMap.erase(swapchain);
        }

        if (m_semaphoresMap.count(swapchain)) {
            for (auto sem : m_semaphoresMap[swapchain]) {
                pDevice->vkd.DestroySemaphore(pDevice->device, sem, nullptr);
            }
            m_semaphoresMap.erase(swapchain);
        }
    }

    void OverlayManager::updateAllOverlays(Config* pConfig, bool reinit)
    {
        std::scoped_lock lock(m_mutex);
        for (auto& pair : m_overlayMap) {
            if (pair.second) {
                pair.second->updateConfig(pConfig);
                if (reinit) pair.second->reinitImGui();
            }
        }
    }

    bool OverlayManager::isOverlayOpen(VkSwapchainKHR swapchain) const
    {
        std::scoped_lock lock(m_mutex);
        auto it = m_overlayMap.find(swapchain);
        return it != m_overlayMap.end() && it->second && it->second->isOverlayOpen();
    }

    void OverlayManager::reopenAfterScreenshot()
    {
        std::scoped_lock lock(m_mutex);
        for (auto& pair : m_overlayMap) {
            if (pair.second) pair.second->reopenAfterScreenshot();
        }
    }

    void OverlayManager::closeAllOverlays()
    {
        std::scoped_lock lock(m_mutex);
        for (auto& pair : m_overlayMap) {
            if (pair.second && pair.second->isOverlayOpen()) {
                pair.second->toggleOverlay();
            }
        }
    }

    void OverlayManager::toggleAllOverlays()
    {
        std::scoped_lock lock(m_mutex);
        Logger::debug("INSERT KEY DETECTED! Toggling overlay. overlayMap size: " + std::to_string(m_overlayMap.size()));
        for (auto& pair : m_overlayMap) {
            if (pair.second) {
                pair.second->toggleOverlay();
                Logger::debug(
                    std::string("Overlay state is now: ") + (pair.second->isOverlayOpen() ? "OPEN" : "CLOSED"));
            }
        }
    }

    void OverlayManager::setActiveTab(int tab)
    {
        for (auto& pair : m_overlayMap) {
            if (pair.second) pair.second->setActiveTab(tab);
        }
    }

    bool OverlayManager::anyBinding() const
    {
        std::scoped_lock lock(m_mutex);
        for (auto& pair : m_overlayMap) {
            if (pair.second && pair.second->isOverlayOpen() && pair.second->isBindingKeys()) {
                return true;
            }
        }
        return false;
    }

    VkSemaphore OverlayManager::getOverlaySemaphore(VkSwapchainKHR swapchain, uint32_t index) const
    {
        std::scoped_lock lock(m_mutex);
        auto it = m_semaphoresMap.find(swapchain);
        if (it != m_semaphoresMap.end() && index < it->second.size()) {
            return it->second[index];
        }
        return VK_NULL_HANDLE;
    }

    std::shared_ptr<ImGuiOverlay> OverlayManager::getOverlay(VkSwapchainKHR swapchain) const
    {
        std::scoped_lock lock(m_mutex);
        auto it = m_overlayMap.find(swapchain);
        return (it != m_overlayMap.end()) ? it->second : nullptr;
    }
} // namespace vkBasalt
