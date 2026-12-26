#pragma once
#include "vulkan_include.hpp"

namespace vkBasalt
{
    struct LogicalDevice;
    struct LogicalSwapchain;

    // Draws the overlay into HDR images. ImGui's own pipeline writes SDR colors as they are, which an HDR format shows with the
    // wrong brightness and saturation. This one converts them and puts white at the desktop's white. It is made for
    // ImGui_ImplVulkan_RenderDrawData, so its layout has to stay compatible with the one of ImGui's Vulkan backend.
    class ImGuiHdrPipeline
    {
    public:
        // The pipeline for the image as it is presented now, VK_NULL_HANDLE for SDR images, which need no conversion.
        // Cheap unless the format or the display's levels changed.
        VkPipeline get(LogicalDevice* pDevice, const LogicalSwapchain& swapchain, VkRenderPass renderPass);
        // The GPU must be done with it
        void destroy(LogicalDevice* pDevice);

    private:
        void create(LogicalDevice* pDevice, VkRenderPass renderPass);

        VkPipeline m_pipeline                 = VK_NULL_HANDLE;
        VkPipelineLayout m_layout             = VK_NULL_HANDLE;
        VkDescriptorSetLayout m_imageLayout   = VK_NULL_HANDLE;
        VkDescriptorSetLayout m_samplerLayout = VK_NULL_HANDLE;
        // What m_pipeline was made for
        int32_t m_colorSpaceMode = 0;
        float m_white            = 0.0f;
    };
} // namespace vkBasalt
