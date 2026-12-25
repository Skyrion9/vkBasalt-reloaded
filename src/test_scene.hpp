#pragma once

#include <chrono>
#include <cstdint>
#include <vector>

#include "vulkan_include.hpp"

namespace vkBasalt
{
    struct LogicalDevice;

    // What the Auto HDR tab can show instead of the game's image, in g_testScene
    enum TestSceneMode : int { TestSceneOff, TestSceneDark, TestSceneNormal, TestSceneBright, TestSceneAlternate };

    // Draws a dark, normal or bright scene over the game's image, before the first effect, so the user can see what the Auto HDR
    // settings do without looking for such a place in the game. Exists only while a scene is chosen. Changing from one scene to
    // another needs no rebuild: that would reset the adaptation, which is what the scenes are for.
    class TestScene
    {
    public:
        // gameImages: what the game renders to, one per swapchain image. format: of their views, without sRGB encoding
        TestScene(
            LogicalDevice* pLogicalDevice,
            VkFormat format,
            VkColorSpaceKHR colorSpace,
            VkExtent2D imageExtent,
            const std::vector<VkImage>& gameImages);
        ~TestScene();
        TestScene(const TestScene&)            = delete;
        TestScene& operator=(const TestScene&) = delete;

        // The image is in PRESENT_SRC_KHR before and after, like the game leaves it
        void record(VkCommandBuffer commandBuffer, uint32_t imageIndex) const;
        // Picks the scene for imageIndex, before it is submitted
        void update(uint32_t imageIndex);

    private:
        static constexpr float kAlternateSeconds = 10.0f;

        LogicalDevice* pLogicalDevice;
        VkExtent2D m_extent;
        std::vector<VkImage> m_images;
        std::vector<VkImageView> m_views;
        std::vector<VkFramebuffer> m_framebuffers;
        std::vector<VkDescriptorSet> m_sets;
        VkBuffer m_slotBuffer             = VK_NULL_HANDLE; // one slot per swapchain image, others can be in flight
        VkDeviceMemory m_slotMemory       = VK_NULL_HANDLE;
        VkDeviceSize m_slotStride         = 0;
        void* m_mappedSlots               = nullptr;
        VkDescriptorSetLayout m_setLayout = VK_NULL_HANDLE;
        VkDescriptorPool m_pool           = VK_NULL_HANDLE;
        VkShaderModule m_vertexModule     = VK_NULL_HANDLE;
        VkShaderModule m_fragmentModule   = VK_NULL_HANDLE;
        VkRenderPass m_renderPass         = VK_NULL_HANDLE;
        VkPipelineLayout m_pipelineLayout = VK_NULL_HANDLE;
        VkPipeline m_pipeline             = VK_NULL_HANDLE;
        std::chrono::steady_clock::time_point m_start;
    };
} // namespace vkBasalt
