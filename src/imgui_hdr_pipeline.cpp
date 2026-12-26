#include "imgui_hdr_pipeline.hpp"

#include <array>
#include <cstddef>
#include <string>

#include "format.hpp"
#include "hdr_detect.hpp"
#include "imgui.h"
#include "logger.hpp"
#include "logical_device.hpp"
#include "logical_swapchain.hpp"
#include "shader.hpp"
#include "shader_sources.hpp"

namespace vkBasalt
{
    VkPipeline ImGuiHdrPipeline::get(LogicalDevice* pDevice, const LogicalSwapchain& swapchain, VkRenderPass renderPass)
    {
        const ColorSpaceMode mode = swapchain.displayEncoded
                                        ? getDisplayEncodedMode(swapchain.destFormat, swapchain.destColorSpace)
                                        : getColorSpaceMode(swapchain.destFormat, swapchain.destColorSpace);
        const bool forDisplay     = mode == ColorSpaceMode::DISPLAY_GAMMA22;
        if (!forDisplay && !isHDRTransferFunction(mode)) return VK_NULL_HANDLE;
        if (forDisplay && swapchain.hdrPeak.codeNits <= 0.0f) return VK_NULL_HANDLE;

        const float white = automaticWhiteNits(false) / (forDisplay ? swapchain.hdrPeak.codeNits : 100.0f);
        if (m_pipeline && m_colorSpaceMode == static_cast<int32_t>(mode) && m_white == white) return m_pipeline;

        if (m_pipeline) {
            // Frames in flight still use the old one. Only happens when the desktop's brightness changes.
            pDevice->vkd.QueueWaitIdle(pDevice->queue);
            pDevice->vkd.DestroyPipeline(pDevice->device, m_pipeline, nullptr);
            m_pipeline = VK_NULL_HANDLE;
        }
        m_colorSpaceMode = static_cast<int32_t>(mode);
        m_white          = white;
        create(pDevice, renderPass);
        Logger::debug(
            "Overlay: colors converted for color space mode " + std::to_string(m_colorSpaceMode) + ", white at "
            + std::to_string(m_white));
        return m_pipeline;
    }

    void ImGuiHdrPipeline::create(LogicalDevice* pDevice, VkRenderPass renderPass)
    {
        const auto& vkd = pDevice->vkd;
        if (!m_layout) {
            // Set 0 the image, set 1 the sampler, and the transform in the push constants
            const auto createSetLayout = [&](VkDescriptorType type, VkDescriptorSetLayout* pLayout) {
                const VkDescriptorSetLayoutBinding binding = {
                    .binding         = 0,
                    .descriptorType  = type,
                    .descriptorCount = 1,
                    .stageFlags      = VK_SHADER_STAGE_FRAGMENT_BIT};
                const VkDescriptorSetLayoutCreateInfo info = {
                    .sType        = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
                    .bindingCount = 1,
                    .pBindings    = &binding};
                ASSERT_VULKAN(vkd.CreateDescriptorSetLayout(pDevice->device, &info, nullptr, pLayout));
            };
            createSetLayout(VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, &m_imageLayout);
            createSetLayout(VK_DESCRIPTOR_TYPE_SAMPLER, &m_samplerLayout);

            const std::array setLayouts         = {m_imageLayout, m_samplerLayout};
            const VkPushConstantRange transform = {
                .stageFlags = VK_SHADER_STAGE_VERTEX_BIT, .offset = 0, .size = 4 * sizeof(float)};
            const VkPipelineLayoutCreateInfo info = {
                .sType                  = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                .setLayoutCount         = setLayouts.size(),
                .pSetLayouts            = setLayouts.data(),
                .pushConstantRangeCount = 1,
                .pPushConstantRanges    = &transform};
            ASSERT_VULKAN(vkd.CreatePipelineLayout(pDevice->device, &info, nullptr, &m_layout));
        }

        VkShaderModule vertexModule = VK_NULL_HANDLE, fragmentModule = VK_NULL_HANDLE;
        createShaderModule(pDevice, imgui_overlay_vert, &vertexModule);
        createShaderModule(pDevice, imgui_overlay_frag, &fragmentModule);

        struct
        {
            int32_t colorSpaceMode;
            float white;
        } const constants        = {.colorSpaceMode = m_colorSpaceMode, .white = m_white};
        const std::array entries = {
            VkSpecializationMapEntry{.constantID = 65535, .offset = 0, .size = sizeof(int32_t)},
            VkSpecializationMapEntry{.constantID = 0, .offset = sizeof(int32_t), .size = sizeof(float)}};
        const VkSpecializationInfo specialization = {
            .mapEntryCount = entries.size(),
            .pMapEntries   = entries.data(),
            .dataSize      = sizeof(constants),
            .pData         = &constants};
        const std::array stages = {
            VkPipelineShaderStageCreateInfo{
                .sType  = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                .stage  = VK_SHADER_STAGE_VERTEX_BIT,
                .module = vertexModule,
                .pName  = "main"},
            VkPipelineShaderStageCreateInfo{
                .sType               = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                .stage               = VK_SHADER_STAGE_FRAGMENT_BIT,
                .module              = fragmentModule,
                .pName               = "main",
                .pSpecializationInfo = &specialization}};

        const VkVertexInputBindingDescription binding = {
            .binding = 0, .stride = sizeof(ImDrawVert), .inputRate = VK_VERTEX_INPUT_RATE_VERTEX};
        const std::array attributes = {
            VkVertexInputAttributeDescription{
                .location = 0, .format = VK_FORMAT_R32G32_SFLOAT, .offset = offsetof(ImDrawVert, pos)},
            VkVertexInputAttributeDescription{
                .location = 1, .format = VK_FORMAT_R32G32_SFLOAT, .offset = offsetof(ImDrawVert, uv)},
            VkVertexInputAttributeDescription{
                .location = 2, .format = VK_FORMAT_R8G8B8A8_UNORM, .offset = offsetof(ImDrawVert, col)}};
        const VkPipelineVertexInputStateCreateInfo vertexInput = {
            .sType                           = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
            .vertexBindingDescriptionCount   = 1,
            .pVertexBindingDescriptions      = &binding,
            .vertexAttributeDescriptionCount = attributes.size(),
            .pVertexAttributeDescriptions    = attributes.data()};
        const VkPipelineInputAssemblyStateCreateInfo inputAssembly = {
            .sType    = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
            .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST};
        const VkPipelineViewportStateCreateInfo viewport = {
            .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, .viewportCount = 1, .scissorCount = 1};
        const VkPipelineRasterizationStateCreateInfo rasterization = {
            .sType       = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
            .polygonMode = VK_POLYGON_MODE_FILL,
            .cullMode    = VK_CULL_MODE_NONE,
            .lineWidth   = 1.0f};
        const VkPipelineMultisampleStateCreateInfo multisample = {
            .sType                = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
            .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT};
        const VkPipelineColorBlendAttachmentState blendAttachment = {
            .blendEnable         = VK_TRUE,
            .srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA,
            .dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
            .colorBlendOp        = VK_BLEND_OP_ADD,
            .srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE,
            .dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
            .alphaBlendOp        = VK_BLEND_OP_ADD,
            .colorWriteMask      = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT
                                   | VK_COLOR_COMPONENT_A_BIT};
        const VkPipelineColorBlendStateCreateInfo blend = {
            .sType           = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
            .attachmentCount = 1,
            .pAttachments    = &blendAttachment};
        const std::array dynamicStates                      = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
        const VkPipelineDynamicStateCreateInfo dynamicState = {
            .sType             = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
            .dynamicStateCount = dynamicStates.size(),
            .pDynamicStates    = dynamicStates.data()};

        const VkGraphicsPipelineCreateInfo info = {
            .sType               = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
            .stageCount          = stages.size(),
            .pStages             = stages.data(),
            .pVertexInputState   = &vertexInput,
            .pInputAssemblyState = &inputAssembly,
            .pViewportState      = &viewport,
            .pRasterizationState = &rasterization,
            .pMultisampleState   = &multisample,
            .pColorBlendState    = &blend,
            .pDynamicState       = &dynamicState,
            .layout              = m_layout,
            .renderPass          = renderPass};
        ASSERT_VULKAN(
            vkd.CreateGraphicsPipelines(pDevice->device, pDevice->pipelineCache, 1, &info, nullptr, &m_pipeline));

        vkd.DestroyShaderModule(pDevice->device, vertexModule, nullptr);
        vkd.DestroyShaderModule(pDevice->device, fragmentModule, nullptr);
    }

    void ImGuiHdrPipeline::destroy(LogicalDevice* pDevice)
    {
        const auto& vkd = pDevice->vkd;
        if (m_pipeline) vkd.DestroyPipeline(pDevice->device, m_pipeline, nullptr);
        if (m_layout) vkd.DestroyPipelineLayout(pDevice->device, m_layout, nullptr);
        if (m_imageLayout) vkd.DestroyDescriptorSetLayout(pDevice->device, m_imageLayout, nullptr);
        if (m_samplerLayout) vkd.DestroyDescriptorSetLayout(pDevice->device, m_samplerLayout, nullptr);
        *this = {};
    }
} // namespace vkBasalt
