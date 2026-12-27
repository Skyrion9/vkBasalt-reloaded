#include "effect_hdr_debug.hpp"

#include <algorithm>
#include <cstring>

#include "shader_sources.hpp"
#include "logger.hpp"
#include "image_view.hpp"
#include "format.hpp"

namespace vkBasalt
{

    std::atomic<float> HdrDebugEffect::s_debugPeakNits{1000.0f};
    std::atomic<float> HdrDebugEffect::s_debugWhiteNits{203.0f};
    std::atomic<float> HdrDebugEffect::s_windowSize{0.10f};
    std::atomic<int> HdrDebugEffect::s_patternType{0};

    HdrDebugEffect::HdrDebugEffect(
        LogicalDevice* pLogicalDevice,
        VkFormat format,
        VkExtent2D imageExtent,
        const std::vector<VkImage>& outputImages,
        Config* /*pConfig*/) : m_dev(pLogicalDevice), m_extent(imageExtent), m_outImages(outputImages)
    {
        // Storage images can't have an sRGB format, the UNORM view writes the same codes
        m_outImageViews =
            createImageViews(pLogicalDevice, isSRGB(format) ? convertToUNORM(format) : format, outputImages);

        // Create UBO for live slider updates: one aligned slot per output image, so writing the next frame's
        // values never touches a slot an in flight frame is reading.
        const VkDeviceSize align =
            std::max<VkDeviceSize>(m_dev->physicalDeviceProperties.limits.minUniformBufferOffsetAlignment, 1);
        m_uboStride                = (sizeof(UboData) + align - 1) / align * align;
        const VkDeviceSize uboSize = m_uboStride * outputImages.size();

        VkBufferCreateInfo uboInfo = {};
        uboInfo.sType              = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        uboInfo.size               = uboSize;
        uboInfo.usage              = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
        m_dev->vkd.CreateBuffer(m_dev->device, &uboInfo, nullptr, &m_ubo);

        VkMemoryRequirements memReqs;
        m_dev->vkd.GetBufferMemoryRequirements(m_dev->device, m_ubo, &memReqs);
        VkMemoryAllocateInfo allocInfo = {};
        allocInfo.sType                = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        allocInfo.allocationSize       = memReqs.size;
        VkPhysicalDeviceMemoryProperties memProps;
        m_dev->vki.GetPhysicalDeviceMemoryProperties(m_dev->physicalDevice, &memProps);
        for (uint32_t i = 0; i < memProps.memoryTypeCount; i++) {
            if ((memReqs.memoryTypeBits & (1 << i))
                && (memProps.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT)
                && (memProps.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) {
                allocInfo.memoryTypeIndex = i;
                break;
            }
        }
        m_dev->vkd.AllocateMemory(m_dev->device, &allocInfo, nullptr, &m_uboMemory);
        m_dev->vkd.BindBufferMemory(m_dev->device, m_ubo, m_uboMemory, 0);
        m_dev->vkd.MapMemory(m_dev->device, m_uboMemory, 0, uboSize, 0, &m_mappedUbo);
        if (m_mappedUbo) std::memset(m_mappedUbo, 0, uboSize);

        // Create descriptor set layout for output storage image + UBO
        VkDescriptorSetLayoutBinding bindings[2] = {};
        bindings[0].binding                      = 0;
        bindings[0].descriptorType               = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
        bindings[0].descriptorCount              = 1;
        bindings[0].stageFlags                   = VK_SHADER_STAGE_COMPUTE_BIT;

        bindings[1].binding         = 1;
        bindings[1].descriptorType  = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
        bindings[1].descriptorCount = 1;
        bindings[1].stageFlags      = VK_SHADER_STAGE_COMPUTE_BIT;

        VkDescriptorSetLayoutCreateInfo layoutInfo = {};
        layoutInfo.sType                           = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
        layoutInfo.bindingCount                    = 2;
        layoutInfo.pBindings                       = bindings;
        m_dev->vkd.CreateDescriptorSetLayout(m_dev->device, &layoutInfo, nullptr, &m_setLayout);

        // Create descriptor pool
        VkDescriptorPoolSize poolSizes[2] = {
            {.type = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, .descriptorCount = static_cast<uint32_t>(m_outImages.size())},
            {.type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, .descriptorCount = static_cast<uint32_t>(m_outImages.size())}};
        VkDescriptorPoolCreateInfo poolInfo = {};
        poolInfo.sType                      = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
        poolInfo.maxSets                    = static_cast<uint32_t>(m_outImages.size());
        poolInfo.poolSizeCount              = 2;
        poolInfo.pPoolSizes                 = poolSizes;
        m_dev->vkd.CreateDescriptorPool(m_dev->device, &poolInfo, nullptr, &m_descPool);

        // Allocate descriptor sets
        m_descSets.resize(m_outImages.size());
        std::vector<VkDescriptorSetLayout> layouts(m_outImages.size(), m_setLayout);
        VkDescriptorSetAllocateInfo descAllocInfo = {};
        descAllocInfo.sType                       = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
        descAllocInfo.descriptorPool              = m_descPool;
        descAllocInfo.descriptorSetCount          = static_cast<uint32_t>(m_outImages.size());
        descAllocInfo.pSetLayouts                 = layouts.data();
        m_dev->vkd.AllocateDescriptorSets(m_dev->device, &descAllocInfo, m_descSets.data());

        // Update descriptor sets
        for (size_t i = 0; i < m_outImages.size(); i++) {
            VkDescriptorBufferInfo uboBufInfo = {.buffer = m_ubo, .offset = i * m_uboStride, .range = sizeof(UboData)};
            VkDescriptorImageInfo imgInfo = {};
            imgInfo.imageView             = m_outImageViews[i];
            imgInfo.imageLayout           = VK_IMAGE_LAYOUT_GENERAL;

            VkWriteDescriptorSet writes[2] = {};
            writes[0].sType                = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            writes[0].dstSet               = m_descSets[i];
            writes[0].dstBinding           = 0;
            writes[0].descriptorCount      = 1;
            writes[0].descriptorType       = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
            writes[0].pImageInfo           = &imgInfo;

            writes[1].sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            writes[1].dstSet          = m_descSets[i];
            writes[1].dstBinding      = 1;
            writes[1].descriptorCount = 1;
            writes[1].descriptorType  = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
            writes[1].pBufferInfo     = &uboBufInfo;

            m_dev->vkd.UpdateDescriptorSets(m_dev->device, 2, writes, 0, nullptr);
        }

        // Pipeline layout (no push constants, using UBO instead for live updates)
        VkPipelineLayoutCreateInfo plInfo = {};
        plInfo.sType                      = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
        plInfo.setLayoutCount             = 1;
        plInfo.pSetLayouts                = &m_setLayout;
        plInfo.pushConstantRangeCount     = 0;
        plInfo.pPushConstantRanges        = nullptr;
        m_dev->vkd.CreatePipelineLayout(m_dev->device, &plInfo, nullptr, &m_pipelineLayout);

        // Create compute pipeline
        VkShaderModuleCreateInfo smInfo = {};
        smInfo.sType                    = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
        const auto& spirv               = decompressShaderCached(hdr_debug_pattern_comp);
        smInfo.codeSize                 = spirv.size() * sizeof(uint32_t);
        smInfo.pCode                    = spirv.data();

        VkShaderModule shaderModule = VK_NULL_HANDLE;
        m_dev->vkd.CreateShaderModule(m_dev->device, &smInfo, nullptr, &shaderModule);

        VkComputePipelineCreateInfo cpInfo = {};
        cpInfo.sType                       = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
        cpInfo.stage.sType                 = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        cpInfo.stage.stage                 = VK_SHADER_STAGE_COMPUTE_BIT;
        cpInfo.stage.module                = shaderModule;
        cpInfo.stage.pName                 = "main";
        cpInfo.layout                      = m_pipelineLayout;
        m_dev->vkd.CreateComputePipelines(m_dev->device, m_dev->pipelineCache, 1, &cpInfo, nullptr, &m_computePipeline);

        m_dev->vkd.DestroyShaderModule(m_dev->device, shaderModule, nullptr);

        Logger::debug("HdrDebugEffect (Compute) initialized");
    }

    HdrDebugEffect::~HdrDebugEffect()
    {
        if (!m_dev) return;
        if (m_mappedUbo) m_dev->vkd.UnmapMemory(m_dev->device, m_uboMemory);
        if (m_ubo) m_dev->vkd.DestroyBuffer(m_dev->device, m_ubo, nullptr);
        if (m_uboMemory) m_dev->vkd.FreeMemory(m_dev->device, m_uboMemory, nullptr);
        if (m_computePipeline) m_dev->vkd.DestroyPipeline(m_dev->device, m_computePipeline, nullptr);
        if (m_pipelineLayout) m_dev->vkd.DestroyPipelineLayout(m_dev->device, m_pipelineLayout, nullptr);
        if (m_descPool) m_dev->vkd.DestroyDescriptorPool(m_dev->device, m_descPool, nullptr);
        if (m_setLayout) m_dev->vkd.DestroyDescriptorSetLayout(m_dev->device, m_setLayout, nullptr);

        for (auto view : m_outImageViews) {
            if (view) m_dev->vkd.DestroyImageView(m_dev->device, view, nullptr);
        }
    }

    void HdrDebugEffect::applyEffect(uint32_t imageIndex, VkCommandBuffer commandBuffer)
    {
        // Barrier 1: Transition output image to GENERAL for compute write. Use UNDEFINED oldLayout to discard previous contents since we are overwriting the entire image.
        VkImageMemoryBarrier barrier = {};
        barrier.sType                = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        barrier.srcAccessMask        = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT;
        barrier.dstAccessMask        = VK_ACCESS_SHADER_WRITE_BIT;
        barrier.oldLayout            = VK_IMAGE_LAYOUT_UNDEFINED;
        barrier.newLayout            = VK_IMAGE_LAYOUT_GENERAL;
        barrier.srcQueueFamilyIndex  = VK_QUEUE_FAMILY_IGNORED;
        barrier.dstQueueFamilyIndex  = VK_QUEUE_FAMILY_IGNORED;
        barrier.image                = m_outImages[imageIndex];
        barrier.subresourceRange     = {
            .aspectMask     = VK_IMAGE_ASPECT_COLOR_BIT,
            .baseMipLevel   = 0,
            .levelCount     = 1,
            .baseArrayLayer = 0,
            .layerCount     = 1};

        m_dev->vkd.CmdPipelineBarrier(
            commandBuffer,
            VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT
                | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1, &barrier);

        // Bind pipeline and descriptor set
        m_dev->vkd.CmdBindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE, m_computePipeline);
        m_dev->vkd.CmdBindDescriptorSets(
            commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE, m_pipelineLayout, 0, 1, &m_descSets[imageIndex], 0, nullptr);

        // Dispatch
        uint32_t groupCountX = (m_extent.width + 15) / 16;
        uint32_t groupCountY = (m_extent.height + 15) / 16;
        m_dev->vkd.CmdDispatch(commandBuffer, groupCountX, groupCountY, 1);

        // Barrier 2: Transition output image back to SHADER_READ_ONLY for the next effect (NitCalibration)
        VkImageMemoryBarrier barrier2 = {};
        barrier2.sType                = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        barrier2.srcAccessMask        = VK_ACCESS_SHADER_WRITE_BIT;
        barrier2.dstAccessMask        = VK_ACCESS_SHADER_READ_BIT;
        barrier2.oldLayout            = VK_IMAGE_LAYOUT_GENERAL;
        barrier2.newLayout = isLastInChain ? VK_IMAGE_LAYOUT_PRESENT_SRC_KHR : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        barrier2.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier2.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier2.image               = m_outImages[imageIndex];
        barrier2.subresourceRange    = {
            .aspectMask     = VK_IMAGE_ASPECT_COLOR_BIT,
            .baseMipLevel   = 0,
            .levelCount     = 1,
            .baseArrayLayer = 0,
            .layerCount     = 1};

        if (isLastInChain) {
            barrier2.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT;
            m_dev->vkd.CmdPipelineBarrier(
                commandBuffer, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0,
                nullptr, 0, nullptr, 1, &barrier2);
        } else {
            m_dev->vkd.CmdPipelineBarrier(
                commandBuffer, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr, 0, nullptr,
                1, &barrier2);
        }
    }

    void HdrDebugEffect::updateEffect(uint32_t imageIndex)
    {
        if (m_mappedUbo && imageIndex < m_descSets.size()) {
            UboData data = {
                .peakNits    = s_debugPeakNits.load(),
                .windowSize  = s_windowSize.load(),
                .patternType = s_patternType.load(),
                .padding     = 0};
            std::memcpy(static_cast<uint8_t*>(m_mappedUbo) + imageIndex * m_uboStride, &data, sizeof(UboData));
        }
    }
} // namespace vkBasalt
