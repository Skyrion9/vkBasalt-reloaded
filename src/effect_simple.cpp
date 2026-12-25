#include "effect_simple.hpp"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <vector>
#include <vulkan/vulkan_core.h>

#include "config.hpp"
#include "image_view.hpp"
#include "descriptor_set.hpp"
#include "logger.hpp"
#include "logical_device.hpp"
#include "renderpass.hpp"
#include "graphics_pipeline.hpp"
#include "framebuffer.hpp"
#include "shader.hpp"
#include "sampler.hpp"
#include "fragment_specialization.hpp"
#include "util.hpp"

namespace vkBasalt
{
    SimpleEffect::SimpleEffect() :
        imageSamplerDescriptorSetLayout(VK_NULL_HANDLE), descriptorPool(VK_NULL_HANDLE), vertexModule(VK_NULL_HANDLE),
        fragmentModule(VK_NULL_HANDLE), renderPass(VK_NULL_HANDLE), pipelineLayout(VK_NULL_HANDLE),
        graphicsPipeline(VK_NULL_HANDLE), sampler(VK_NULL_HANDLE), uniformBuffer(VK_NULL_HANDLE),
        uniformMemory(VK_NULL_HANDLE), mappedUniform(nullptr)
    {
    }

    void SimpleEffect::init(
        LogicalDevice* pLogicalDevice,
        VkFormat format,
        VkExtent2D imageExtent,
        const std::vector<VkImage>& inputImages,
        const std::vector<VkImage>& outputImages,
        Config* pConfig)
    {
        Logger::debug("in creating SimpleEffect");

        this->pLogicalDevice = pLogicalDevice;
        this->format         = format;
        this->imageExtent    = imageExtent;
        this->inputImages    = inputImages;
        this->outputImages   = outputImages;
        this->pConfig        = pConfig;

        if (inputViewFormatOverride != VK_FORMAT_UNDEFINED) {
            // SAMPLED only: the images can carry STORAGE, which _SRGB views don't support
            // (VUID-VkImageViewCreateInfo-usage-02275).
            for (VkImage image : inputImages) {
                inputImageViews.push_back(createImageView(
                    pLogicalDevice, image, inputViewFormatOverride, VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_ASPECT_COLOR_BIT,
                    VK_IMAGE_USAGE_SAMPLED_BIT));
            }
        } else {
            inputImageViews = createImageViews(pLogicalDevice, format, inputImages);
        }
        Logger::debug("created input ImageViews");
        const VkFormat outputFormat = outputStages.hdr ? outputStages.hdr->destFormat() : format;
        outputImageViews            = createImageViews(pLogicalDevice, outputFormat, outputImages);
        Logger::debug("created ImageViews");
        sampler = createSampler(pLogicalDevice);
        Logger::debug("created sampler");

        // Descriptor set & ubo layout creation
        if (needsUniformBuffer && uniformSize > 0) {
            // Create layout with 2 bindings: 0 = sampler, 1 = UBO
            std::vector<VkDescriptorSetLayoutBinding> bindings(2);

            bindings[0].binding            = 0;
            bindings[0].descriptorType     = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            bindings[0].descriptorCount    = 1;
            bindings[0].stageFlags         = VK_SHADER_STAGE_FRAGMENT_BIT | VK_SHADER_STAGE_VERTEX_BIT;
            bindings[0].pImmutableSamplers = nullptr;

            bindings[1].binding            = 1;
            bindings[1].descriptorType     = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
            bindings[1].descriptorCount    = 1;
            bindings[1].stageFlags         = VK_SHADER_STAGE_FRAGMENT_BIT | VK_SHADER_STAGE_VERTEX_BIT;
            bindings[1].pImmutableSamplers = nullptr;

            VkDescriptorSetLayoutCreateInfo layoutInfo = {};
            layoutInfo.sType                           = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
            layoutInfo.bindingCount                    = 2;
            layoutInfo.pBindings                       = bindings.data();

            pLogicalDevice->vkd.CreateDescriptorSetLayout(
                pLogicalDevice->device, &layoutInfo, nullptr, &imageSamplerDescriptorSetLayout);
            Logger::debug("created descriptorSetLayout with UBO");

            // Create UBO: one aligned slot per swapchain image (one descriptor set per input image).
            const VkDeviceSize align = std::max<VkDeviceSize>(
                pLogicalDevice->physicalDeviceProperties.limits.minUniformBufferOffsetAlignment, 1);
            uniformStride    = (uniformSize + align - 1) / align * align;
            uniformSlotCount = static_cast<uint32_t>(inputImages.size());

            VkBufferCreateInfo bufferInfo = {};
            bufferInfo.sType              = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
            bufferInfo.size               = uniformStride * uniformSlotCount;
            bufferInfo.usage              = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
            bufferInfo.sharingMode        = VK_SHARING_MODE_EXCLUSIVE;
            pLogicalDevice->vkd.CreateBuffer(pLogicalDevice->device, &bufferInfo, nullptr, &uniformBuffer);

            // Allocate and Map Memory
            VkMemoryRequirements memRequirements;
            pLogicalDevice->vkd.GetBufferMemoryRequirements(pLogicalDevice->device, uniformBuffer, &memRequirements);

            VkPhysicalDeviceMemoryProperties memProperties;
            pLogicalDevice->vki.GetPhysicalDeviceMemoryProperties(pLogicalDevice->physicalDevice, &memProperties);
            uint32_t memoryTypeIndex = 0;
            for (uint32_t i = 0; i < memProperties.memoryTypeCount; i++) {
                if ((memRequirements.memoryTypeBits & (1 << i))
                    && (memProperties.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT)
                    && (memProperties.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) {
                    memoryTypeIndex = i;
                    break;
                }
            }

            VkMemoryAllocateInfo allocInfo = {};
            allocInfo.sType                = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
            allocInfo.allocationSize       = memRequirements.size;
            allocInfo.memoryTypeIndex      = memoryTypeIndex;
            pLogicalDevice->vkd.AllocateMemory(pLogicalDevice->device, &allocInfo, nullptr, &uniformMemory);
            pLogicalDevice->vkd.BindBufferMemory(pLogicalDevice->device, uniformBuffer, uniformMemory, 0);
            pLogicalDevice->vkd.MapMemory(
                pLogicalDevice->device, uniformMemory, 0, uniformStride * uniformSlotCount, 0, &mappedUniform);

            // Zero out the mapped memory to prevent garbage data on frame 0
            memset(mappedUniform, 0, uniformStride * uniformSlotCount);
        } else {
            imageSamplerDescriptorSetLayout = createImageSamplerDescriptorSetLayout(pLogicalDevice, 1);
            Logger::debug("created descriptorSetLayouts (Sampler only)");
        }

        VkDescriptorPoolSize imagePoolSize;
        imagePoolSize.type            = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        imagePoolSize.descriptorCount = inputImages.size() + 10;

        std::vector<VkDescriptorPoolSize> poolSizes = {imagePoolSize};

        if (needsUniformBuffer && uniformSize > 0) {
            VkDescriptorPoolSize uboPoolSize;
            uboPoolSize.type            = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
            uboPoolSize.descriptorCount = inputImages.size() + 10;
            poolSizes.push_back(uboPoolSize);
        }

        descriptorPool = createDescriptorPool(pLogicalDevice, poolSizes);
        Logger::debug("created descriptorPool");

        createShaderModule(pLogicalDevice, vertexCode, &vertexModule);
        createShaderModule(pLogicalDevice, fragmentCode, &fragmentModule);

        // Pass the dynamic clear and layout flags to the render pass creator
        renderPass = createRenderPass(pLogicalDevice, outputFormat, needsClear, finalLayout);

        descriptorSetLayouts.insert(descriptorSetLayouts.begin(), imageSamplerDescriptorSetLayout);
        if (outputStages.lut) {
            lutSetIndex = static_cast<uint32_t>(descriptorSetLayouts.size());
            descriptorSetLayouts.push_back(outputStages.lut->setLayout());
        }
        if (outputStages.hdr) {
            hdrMetricsSetIndex = static_cast<uint32_t>(descriptorSetLayouts.size());
            descriptorSetLayouts.push_back(outputStages.hdr->metricsSetLayout());
        }
        FragmentSpecialization fragmentSpecialization;
        pFragmentSpecInfo =
            fragmentSpecialization.extend(pFragmentSpecInfo, format, imageExtent, pConfig, outputStages);

        // Pass the dynamic pushConstantSize to the layout creator
        pipelineLayout = createGraphicsPipelineLayout(pLogicalDevice, descriptorSetLayouts, this->pushConstantSize);

        graphicsPipeline = createGraphicsPipeline(
            pLogicalDevice, vertexModule, pVertexSpecInfo, "main", fragmentModule, pFragmentSpecInfo, "main",
            imageExtent, renderPass, pipelineLayout);

        imageDescriptorSets = allocateAndWriteImageSamplerDescriptorSets(
            pLogicalDevice, descriptorPool, imageSamplerDescriptorSetLayout, {sampler},
            std::vector<std::vector<VkImageView>>(1, inputImageViews));

        // UBO to descriptor sets
        if (uniformBuffer != VK_NULL_HANDLE) {
            std::vector<VkDescriptorBufferInfo> bufferInfos(imageDescriptorSets.size());
            std::vector<VkWriteDescriptorSet> uboWrites(imageDescriptorSets.size());

            for (size_t i = 0; i < imageDescriptorSets.size(); i++) {
                bufferInfos[i].buffer = uniformBuffer;
                bufferInfos[i].offset = i * uniformStride; // image i reads only its own slot
                bufferInfos[i].range  = uniformSize;

                uboWrites[i].sType            = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
                uboWrites[i].pNext            = nullptr;
                uboWrites[i].dstSet           = imageDescriptorSets[i];
                uboWrites[i].dstBinding       = 1;
                uboWrites[i].dstArrayElement  = 0;
                uboWrites[i].descriptorCount  = 1;
                uboWrites[i].descriptorType   = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
                uboWrites[i].pImageInfo       = nullptr;
                uboWrites[i].pBufferInfo      = &bufferInfos[i];
                uboWrites[i].pTexelBufferView = nullptr;
            }
            pLogicalDevice->vkd.UpdateDescriptorSets(
                pLogicalDevice->device, static_cast<uint32_t>(uboWrites.size()), uboWrites.data(), 0, nullptr);
            Logger::debug("wrote UBO to descriptor sets");
        }

        framebuffers = createFramebuffers(pLogicalDevice, renderPass, imageExtent, {outputImageViews});

        // Pre-compute push constants once (texel sizes are constant per pipeline lifetime).
        if (pushConstantSize > 0) {
            pushConstants.texelSizeX  = 1.0f / static_cast<float>(imageExtent.width);
            pushConstants.texelSizeY  = 1.0f / static_cast<float>(imageExtent.height);
            pushConstants.texelSizeX2 = pushConstants.texelSizeX;
            pushConstants.texelSizeY2 = pushConstants.texelSizeY;
        }
    }

    void SimpleEffect::recordInputAcquireBarrier(
        VkCommandBuffer commandBuffer, uint32_t imageIndex, VkPipelineStageFlags dstStages) const
    {
        VkImageMemoryBarrier memoryBarrier = {};
        memoryBarrier.sType                = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        memoryBarrier.srcAccessMask        = isFirstInChain
                                                 ? VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT
                                                 : (VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT);
        memoryBarrier.dstAccessMask        = VK_ACCESS_SHADER_READ_BIT;
        memoryBarrier.oldLayout =
            isFirstInChain ? VK_IMAGE_LAYOUT_PRESENT_SRC_KHR : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        memoryBarrier.newLayout           = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        memoryBarrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        memoryBarrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        memoryBarrier.image               = inputImages[imageIndex];
        memoryBarrier.subresourceRange    = {
            .aspectMask     = VK_IMAGE_ASPECT_COLOR_BIT,
            .baseMipLevel   = 0,
            .levelCount     = 1,
            .baseArrayLayer = 0,
            .layerCount     = 1};

        pLogicalDevice->vkd.CmdPipelineBarrier(
            commandBuffer,
            isFirstInChain ? VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT
                           : (VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT
                              | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT),
            dstStages, 0, 0, nullptr, 0, nullptr, 1, &memoryBarrier);
    }

    void SimpleEffect::beginRenderPass(VkCommandBuffer commandBuffer, uint32_t imageIndex) const
    {
        VkRenderPassBeginInfo renderPassBeginInfo = {};
        renderPassBeginInfo.sType                 = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
        renderPassBeginInfo.renderPass            = renderPass;
        renderPassBeginInfo.framebuffer           = framebuffers[imageIndex];
        renderPassBeginInfo.renderArea.offset     = {.x = 0, .y = 0};
        renderPassBeginInfo.renderArea.extent     = imageExtent;

        VkClearValue clearValue = {{{0.0f, 0.0f, 0.0f, 0.0f}}};
        if (needsClear) {
            renderPassBeginInfo.clearValueCount = 1;
            renderPassBeginInfo.pClearValues    = &clearValue;
        }

        pLogicalDevice->vkd.CmdBeginRenderPass(commandBuffer, &renderPassBeginInfo, VK_SUBPASS_CONTENTS_INLINE);
        pLogicalDevice->vkd.CmdBindDescriptorSets(
            commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelineLayout, 0, 1, &(imageDescriptorSets[imageIndex]), 0,
            nullptr);
    }

    void SimpleEffect::recordInputReleaseBarrier(VkCommandBuffer commandBuffer, uint32_t imageIndex) const
    {
        VkImageMemoryBarrier secondBarrier = {};
        secondBarrier.sType                = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        secondBarrier.srcAccessMask        = VK_ACCESS_SHADER_READ_BIT;
        secondBarrier.dstAccessMask        = isFirstInChain ? VK_ACCESS_MEMORY_READ_BIT : 0;
        secondBarrier.oldLayout            = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        secondBarrier.newLayout =
            isFirstInChain ? VK_IMAGE_LAYOUT_PRESENT_SRC_KHR : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        secondBarrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        secondBarrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        secondBarrier.image               = inputImages[imageIndex];
        secondBarrier.subresourceRange    = {
            .aspectMask     = VK_IMAGE_ASPECT_COLOR_BIT,
            .baseMipLevel   = 0,
            .levelCount     = 1,
            .baseArrayLayer = 0,
            .layerCount     = 1};

        pLogicalDevice->vkd.CmdPipelineBarrier(
            commandBuffer, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, nullptr,
            0, nullptr, 1, &secondBarrier);
    }

    void SimpleEffect::recordOutputBarrier(VkCommandBuffer commandBuffer, uint32_t imageIndex) const
    {
        VkImageMemoryBarrier thirdBarrier = {};
        thirdBarrier.sType                = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        thirdBarrier.srcAccessMask        = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        thirdBarrier.dstAccessMask = isLastInChain ? VK_ACCESS_MEMORY_READ_BIT
                                                   : (VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT);
        thirdBarrier.oldLayout     = finalLayout; // Left by render pass
        thirdBarrier.newLayout =
            isLastInChain ? VK_IMAGE_LAYOUT_PRESENT_SRC_KHR : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        thirdBarrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        thirdBarrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        thirdBarrier.image               = outputImages[imageIndex];
        thirdBarrier.subresourceRange    = {
            .aspectMask     = VK_IMAGE_ASPECT_COLOR_BIT,
            .baseMipLevel   = 0,
            .levelCount     = 1,
            .baseArrayLayer = 0,
            .layerCount     = 1};

        pLogicalDevice->vkd.CmdPipelineBarrier(
            commandBuffer, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
            isLastInChain ? VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT
                          : (VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT
                             | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT),
            0, 0, nullptr, 0, nullptr, 1, &thirdBarrier);
    }

    void SimpleEffect::applyEffect(uint32_t imageIndex, VkCommandBuffer commandBuffer)
    {
        VkPipelineStageFlags readStages = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
        if (outputStages.hdr) readStages |= VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT; // the analyzer reads the input too
        recordInputAcquireBarrier(commandBuffer, imageIndex, readStages);
        if (outputStages.hdr) outputStages.hdr->recordAnalysis(commandBuffer, imageIndex);

        beginRenderPass(commandBuffer, imageIndex);
        if (outputStages.lut) {
            VkDescriptorSet lutSet = outputStages.lut->set();
            pLogicalDevice->vkd.CmdBindDescriptorSets(
                commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelineLayout, lutSetIndex, 1, &lutSet, 0, nullptr);
        }
        if (outputStages.hdr) {
            VkDescriptorSet metricsSet = outputStages.hdr->metricsSet(imageIndex);
            pLogicalDevice->vkd.CmdBindDescriptorSets(
                commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelineLayout, hdrMetricsSetIndex, 1, &metricsSet, 0,
                nullptr);
        }
        pLogicalDevice->vkd.CmdBindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, graphicsPipeline);

        if (pushConstantSize > 0) {
            pLogicalDevice->vkd.CmdPushConstants(
                commandBuffer, pipelineLayout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, pushConstantSize, &pushConstants);
        }

        pLogicalDevice->vkd.CmdDraw(commandBuffer, 3, 1, 0, 0);
        pLogicalDevice->vkd.CmdEndRenderPass(commandBuffer);
        recordInputReleaseBarrier(commandBuffer, imageIndex);

        // No barrier 3 for the HDR output when last: the render pass already leaves the real swapchain image in PRESENT_SRC
        // and the present (or the overlay's ALL_COMMANDS barrier) is ordered by the submit semaphore. Clean under
        // synchronization validation (2026-12-02).
        if (!outputStages.hdr || !isLastInChain) recordOutputBarrier(commandBuffer, imageIndex);
    }

    SimpleEffect::~SimpleEffect()
    {
        Logger::debug("destroying SimpleEffect " + convertToString(this));

        // UBO Cleanup
        if (mappedUniform && pLogicalDevice) pLogicalDevice->vkd.UnmapMemory(pLogicalDevice->device, uniformMemory);
        if (uniformBuffer && pLogicalDevice)
            pLogicalDevice->vkd.DestroyBuffer(pLogicalDevice->device, uniformBuffer, nullptr);
        if (uniformMemory && pLogicalDevice)
            pLogicalDevice->vkd.FreeMemory(pLogicalDevice->device, uniformMemory, nullptr);

        pLogicalDevice->vkd.DestroyPipeline(pLogicalDevice->device, graphicsPipeline, nullptr);
        pLogicalDevice->vkd.DestroyPipelineLayout(pLogicalDevice->device, pipelineLayout, nullptr);
        pLogicalDevice->vkd.DestroyRenderPass(pLogicalDevice->device, renderPass, nullptr);
        pLogicalDevice->vkd.DestroyDescriptorSetLayout(
            pLogicalDevice->device, imageSamplerDescriptorSetLayout, nullptr);
        pLogicalDevice->vkd.DestroyShaderModule(pLogicalDevice->device, vertexModule, nullptr);
        pLogicalDevice->vkd.DestroyShaderModule(pLogicalDevice->device, fragmentModule, nullptr);

        pLogicalDevice->vkd.DestroyDescriptorPool(pLogicalDevice->device, descriptorPool, nullptr);
        for (unsigned int i = 0; i < framebuffers.size(); i++) {
            pLogicalDevice->vkd.DestroyFramebuffer(pLogicalDevice->device, framebuffers[i], nullptr);
            pLogicalDevice->vkd.DestroyImageView(pLogicalDevice->device, inputImageViews[i], nullptr);
            pLogicalDevice->vkd.DestroyImageView(pLogicalDevice->device, outputImageViews[i], nullptr);
        }
        Logger::debug("after DestroyImageView");
        pLogicalDevice->vkd.DestroySampler(pLogicalDevice->device, sampler, nullptr);
    }
} // namespace vkBasalt
