#pragma once

#include "layer_globals.hpp"
#include <mutex>
#include <unordered_map>
#include <vector>
#include <memory>

namespace vkBasalt
{
    struct LogicalDevice;
    struct LogicalSwapchain;
    class Config;
    class ImGuiOverlay;

    class OverlayManager
    {
    public:
        OverlayManager();
        ~OverlayManager();

        // Initialize overlay for a newly created swapchain. Called from initializeSwapchainEffects when swapchain != VK_NULL_HANDLE.
        void initOverlay(
            LogicalDevice* pDevice,
            LogicalSwapchain* pSwapchain,
            VkSwapchainKHR swapchain,
            VkFormat format,
            Config* pConfig);

        // Submits the overlay if it is open. Called from QueuePresentKHR after effect submission.
        // Returns true if it submitted, the present then has to wait on getOverlaySemaphore
        bool renderOverlay(
            LogicalDevice* pDevice, LogicalSwapchain* pSwapchain, VkSwapchainKHR swapchain, uint32_t imageIndex);

        // Cleanup overlay resources when swapchain is destroyed.
        void destroyOverlay(LogicalDevice* pDevice, VkSwapchainKHR swapchain);
        bool hasOverlay(VkSwapchainKHR swapchain) const
        {
            std::scoped_lock lock(m_mutex);
            return m_overlayMap.count(swapchain) > 0;
        }

        // Update overlay config pointers after config reload.
        void updateAllOverlays(Config* pConfig, bool reinit);

        bool isOverlayOpen(VkSwapchainKHR swapchain) const;

        // Opens the overlay again that its Take Screenshot button closed.
        void reopenAfterScreenshot();

        // Close all open overlays.
        void closeAllOverlays();

        // Toggle overlay for all swapchains.
        void toggleAllOverlays();

        // Select a tab in all overlays.
        void setActiveTab(int tab);

        // Check if any overlay is in key-binding mode.
        bool anyBinding() const;

        // Get the overlay semaphore for a swapchain/index (used to update present semaphore)
        VkSemaphore getOverlaySemaphore(VkSwapchainKHR swapchain, uint32_t index) const;

        // Get overlay for a specific swapchain (may return nullptr).
        std::shared_ptr<ImGuiOverlay> getOverlay(VkSwapchainKHR swapchain) const;

    private:
        // The maps and ImGui's one global context are used by every thread that presents. Always taken after globalLock.
        mutable std::recursive_mutex m_mutex;

        // The device that ImGui's Vulkan objects belong to, null while no overlay exists
        LogicalDevice* m_imguiDevice = nullptr;

        // Overlay of the last destroyed swapchain, without Vulkan objects. Only holds what the user had on screen.
        std::shared_ptr<ImGuiOverlay> m_retiredOverlay;

        std::unordered_map<VkSwapchainKHR, std::shared_ptr<ImGuiOverlay>> m_overlayMap;
        std::unordered_map<VkSwapchainKHR, std::vector<VkCommandBuffer>> m_commandBuffersMap;
        std::unordered_map<VkSwapchainKHR, std::vector<VkSemaphore>> m_semaphoresMap;
        // One fence per image, signaled by that image's last overlay submission. Re-acquiring an image does not
        // prove its previous GPU work finished (mailbox can hand back an image that was replaced before display),
        // so the command buffer may only be reset once this fence is signaled.
        std::unordered_map<VkSwapchainKHR, std::vector<VkFence>> m_fencesMap;
    };
} // namespace vkBasalt
