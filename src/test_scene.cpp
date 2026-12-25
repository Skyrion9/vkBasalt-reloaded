#include "test_scene.hpp"

#include <algorithm>
#include <cstring>
#include <iterator>

#include "buffer.hpp"
#include "descriptor_set.hpp"
#include "format.hpp"
#include "framebuffer.hpp"
#include "graphics_pipeline.hpp"
#include "image_view.hpp"
#include "layer_globals.hpp"
#include "logger.hpp"
#include "logical_device.hpp"
#include "renderpass.hpp"
#include "shader.hpp"
#include "shader_sources.hpp"

namespace vkBasalt
{
    TestScene::TestScene(
        LogicalDevice* pLogicalDevice,
        VkFormat format,
        VkColorSpaceKHR colorSpace,
        VkExtent2D imageExtent,
        const std::vector<VkImage>& gameImages) :
        pLogicalDevice(pLogicalDevice), m_extent(imageExtent), m_images(gameImages),
        m_views(createImageViews(pLogicalDevice, format, gameImages)), m_start(std::chrono::steady_clock::now())
    {
        const auto count         = static_cast<uint32_t>(gameImages.size());
        const VkDeviceSize align = std::max<VkDeviceSize>(
            pLogicalDevice->physicalDeviceProperties.limits.minUniformBufferOffsetAlignment, sizeof(int32_t));
        m_slotStride = (sizeof(int32_t) + align - 1) / align * align;
        createBuffer(
            pLogicalDevice, m_slotStride * count, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, m_slotBuffer, m_slotMemory);
        pLogicalDevice->vkd.MapMemory(pLogicalDevice->device, m_slotMemory, 0, VK_WHOLE_SIZE, 0, &m_mappedSlots);

        m_setLayout = createUniformBufferDescriptorSetLayout(pLogicalDevice);
        m_pool      = createDescriptorPool(
            pLogicalDevice, {{.type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, .descriptorCount = count}});
        for (uint32_t i = 0; i < count; i++) {
            m_sets.push_back(writeBufferDescriptorSet(
                pLogicalDevice, m_pool, m_setLayout, m_slotBuffer, i * m_slotStride, sizeof(int32_t)));
            update(i);
        }

        createShaderModule(pLogicalDevice, full_screen_triangle_vert, &m_vertexModule);
        createShaderModule(pLogicalDevice, test_scene_frag, &m_fragmentModule);
        m_renderPass     = createRenderPass(pLogicalDevice, format, false, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
        m_pipelineLayout = createGraphicsPipelineLayout(pLogicalDevice, {m_setLayout});

        const struct
        {
            float aspect;
            int32_t colorSpaceMode;
        } specData = {
            static_cast<float>(imageExtent.width) / static_cast<float>(imageExtent.height),
            static_cast<int32_t>(getColorSpaceMode(format, colorSpace))};
        const VkSpecializationMapEntry entries[] = {
            {.constantID = 0, .offset = 0, .size = sizeof(float)},
            {.constantID = 65535, .offset = sizeof(float), .size = sizeof(int32_t)}};
        VkSpecializationInfo specInfo = {
            .mapEntryCount = static_cast<uint32_t>(std::size(entries)),
            .pMapEntries   = entries,
            .dataSize      = sizeof(specData),
            .pData         = &specData};
        m_pipeline = createGraphicsPipeline(
            pLogicalDevice, m_vertexModule, nullptr, "main", m_fragmentModule, &specInfo, "main", imageExtent,
            m_renderPass, m_pipelineLayout);
        m_framebuffers = createFramebuffers(pLogicalDevice, m_renderPass, imageExtent, {m_views});
        Logger::debug("created test scene, it replaces the game's image");
    }

    TestScene::~TestScene()
    {
        const auto& vkd = pLogicalDevice->vkd;
        VkDevice device = pLogicalDevice->device;
        for (VkFramebuffer framebuffer : m_framebuffers)
            vkd.DestroyFramebuffer(device, framebuffer, nullptr);
        for (VkImageView view : m_views)
            vkd.DestroyImageView(device, view, nullptr);
        vkd.DestroyPipeline(device, m_pipeline, nullptr);
        vkd.DestroyPipelineLayout(device, m_pipelineLayout, nullptr);
        vkd.DestroyRenderPass(device, m_renderPass, nullptr);
        vkd.DestroyShaderModule(device, m_vertexModule, nullptr);
        vkd.DestroyShaderModule(device, m_fragmentModule, nullptr);
        vkd.DestroyDescriptorPool(device, m_pool, nullptr);
        vkd.DestroyDescriptorSetLayout(device, m_setLayout, nullptr);
        vkd.DestroyBuffer(device, m_slotBuffer, nullptr);
        vkd.FreeMemory(device, m_slotMemory, nullptr); // unmaps it too
    }

    void TestScene::update(uint32_t imageIndex)
    {
        if (!m_mappedSlots || imageIndex >= m_sets.size()) return;
        int32_t scene = g_testScene.load();
        if (scene == TestSceneAlternate) {
            const float seconds = std::chrono::duration<float>(std::chrono::steady_clock::now() - m_start).count();
            const bool bright   = static_cast<int64_t>(seconds / kAlternateSeconds) % 2 != 0;
            scene               = bright ? TestSceneBright : TestSceneDark;
        }
        // Switched off, but the chain was not rebuilt yet: any scene will do
        const int32_t index = std::max(scene - TestSceneDark, 0);
        std::memcpy(static_cast<uint8_t*>(m_mappedSlots) + imageIndex * m_slotStride, &index, sizeof(index));
    }

    void TestScene::record(VkCommandBuffer commandBuffer, uint32_t imageIndex) const
    {
        const VkRenderPassBeginInfo beginInfo = {
            .sType       = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
            .renderPass  = m_renderPass,
            .framebuffer = m_framebuffers[imageIndex],
            .renderArea  = {.offset = {0, 0}, .extent = m_extent}};
        pLogicalDevice->vkd.CmdBeginRenderPass(commandBuffer, &beginInfo, VK_SUBPASS_CONTENTS_INLINE);
        pLogicalDevice->vkd.CmdBindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, m_pipeline);
        pLogicalDevice->vkd.CmdBindDescriptorSets(
            commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, m_pipelineLayout, 0, 1, &m_sets[imageIndex], 0, nullptr);
        pLogicalDevice->vkd.CmdDraw(commandBuffer, 3, 1, 0, 0);
        pLogicalDevice->vkd.CmdEndRenderPass(commandBuffer);

        // The first effect of the chain can be a draw, a copy or a compute pass
        const VkImageMemoryBarrier barrier = {
            .sType               = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
            .srcAccessMask       = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
            .dstAccessMask       = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
            .oldLayout           = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
            .newLayout           = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image               = m_images[imageIndex],
            .subresourceRange    = {
                .aspectMask     = VK_IMAGE_ASPECT_COLOR_BIT,
                .baseMipLevel   = 0,
                .levelCount     = 1,
                .baseArrayLayer = 0,
                .layerCount     = 1}};
        pLogicalDevice->vkd.CmdPipelineBarrier(
            commandBuffer, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0,
            nullptr, 0, nullptr, 1, &barrier);
    }
} // namespace vkBasalt
