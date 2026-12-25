#ifndef EFFECT_SIMPLE_HPP_INCLUDED
#define EFFECT_SIMPLE_HPP_INCLUDED
#include <vector>
#include <fstream>
#include <string>
#include <iostream>
#include <unordered_map>
#include <memory>

#include "vulkan_include.hpp"

#include "effect.hpp"
#include "config.hpp"
#include "output_stages.hpp"

#include "logical_device.hpp"

namespace vkBasalt
{
    // Lightweight vec2 to mirror GLSL's vec2 without needing GLM
    struct PushVec2
    {
        float x;
        float y;
    };

    // UBO Struct for per-frame temporal data
    struct FrameData
    {
        uint32_t frameCounter;
    };

    // Push constants for basic spatial geometry (texel sizes). Pre-computed once in init() to avoid per frame divisions.
    struct SimplePushConstants
    {
        float texelSizeX;
        float texelSizeY;
        float reserved0;
        float reserved1;
        float texelSizeX2;
        float texelSizeY2;
    };

    class SimpleEffect : public Effect
    {
    public:
        SimpleEffect();
        void applyEffect(uint32_t imageIndex, VkCommandBuffer commandBuffer) override;
        ~SimpleEffect() override;
        // The input release barrier returns it to PRESENT_SRC when first in the chain
        bool restoresInputLayout() const override { return true; }

        void updateHdrMetadata(VkSwapchainKHR swapchain, uint32_t imageIndex) override
        {
            if (outputStages.hdr) outputStages.hdr->update(swapchain, imageIndex);
        }
        const HdrOutput* getHdrOutput() const override { return outputStages.hdr.get(); }
        Effect* getMergedEffect(size_t index) const override { return outputStages.mergedEffect(index); }

    protected:
        LogicalDevice* pLogicalDevice{};
        std::vector<VkImage> inputImages;
        std::vector<VkImage> outputImages;
        std::vector<VkImageView> inputImageViews;
        std::vector<VkImageView> outputImageViews;
        std::vector<VkDescriptorSet> imageDescriptorSets;
        std::vector<VkFramebuffer> framebuffers;
        VkDescriptorSetLayout imageSamplerDescriptorSetLayout;
        VkDescriptorPool descriptorPool;
        VkShaderModule vertexModule;
        VkShaderModule fragmentModule;
        VkRenderPass renderPass;
        VkPipelineLayout pipelineLayout;
        VkPipeline graphicsPipeline;
        VkExtent2D imageExtent{};
        VkFormat format;
        VkSampler sampler;
        Config* pConfig{};
        std::vector<uint32_t> vertexCode;
        std::vector<uint32_t> fragmentCode;
        VkSpecializationInfo* pVertexSpecInfo{};
        VkSpecializationInfo* pFragmentSpecInfo{};
        uint32_t pushConstantSize = 0; // Defaults to 0 (no push constants). Override per effect as necessary.

        // UBO support for per-frame data (e.g., temporal frame counters)
        // Subclasses can set needsUniformBuffer = true and uniformSize = sizeof(Struct) in their constructor.
        // The buffer holds one slot per swapchain image, each bound by that image's descriptor set, so writing
        // frame N's data never touches a slot a still in flight frame is reading. Use uniformSlot(imageIndex).
        VkBuffer uniformBuffer       = VK_NULL_HANDLE;
        VkDeviceMemory uniformMemory = VK_NULL_HANDLE;
        void* mappedUniform          = nullptr;
        size_t uniformSize           = 0;
        VkDeviceSize uniformStride   = 0; // uniformSize rounded up to minUniformBufferOffsetAlignment
        uint32_t uniformSlotCount    = 0;
        bool needsUniformBuffer      = false;

        // Mapped slot of imageIndex, or nullptr without a UBO.
        void* uniformSlot(uint32_t imageIndex) const
        {
            if (!mappedUniform || imageIndex >= uniformSlotCount) return nullptr;
            return static_cast<uint8_t*>(mappedUniform) + imageIndex * uniformStride;
        }

        bool needsClear           = false;
        VkImageLayout finalLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;

        // Pre-computed push constants for basic texel sizes
        SimplePushConstants pushConstants = {};

        // Set before init(). With an HDR stage this effect writes the HDR swapchain itself, init() then uses its format for the
        // output. init() also passes the specialization constants of the stages and adds their descriptor sets as the last ones.
        OutputStages outputStages;
        // For effects whose input has another format than their output. Set before init, UNDEFINED = init's format
        VkFormat inputViewFormatOverride = VK_FORMAT_UNDEFINED;
        uint32_t lutSetIndex             = 0;
        uint32_t hdrMetricsSetIndex      = 0;

        // subclasses can put DescriptorSets in here, but the first one will be the input image descriptorSet
        std::vector<VkDescriptorSetLayout> descriptorSetLayouts;

        // The steps of applyEffect, for subclasses that record extra work around the draw (NitCalibrationEffect).
        // Barrier 1: makes inputImages[imageIndex] readable as SHADER_READ_ONLY by dstStages, after the previous
        // effect's (or, when first in chain, the game's) writes.
        void recordInputAcquireBarrier(
            VkCommandBuffer commandBuffer, uint32_t imageIndex, VkPipelineStageFlags dstStages) const;
        // Begins the render pass on framebuffers[imageIndex] (clearing when needsClear) and binds the image
        // descriptor set as set 0.
        void beginRenderPass(VkCommandBuffer commandBuffer, uint32_t imageIndex) const;
        // Barrier 2: returns inputImages[imageIndex] to the layout the previous user expects.
        void recordInputReleaseBarrier(VkCommandBuffer commandBuffer, uint32_t imageIndex) const;
        // Barrier 3: hands outputImages[imageIndex] to the next effect, or to presentation when last in chain.
        void recordOutputBarrier(VkCommandBuffer commandBuffer, uint32_t imageIndex) const;

        void init(
            LogicalDevice* pLogicalDevice,
            VkFormat format,
            VkExtent2D imageExtent,
            const std::vector<VkImage>& inputImages,
            const std::vector<VkImage>& outputImages,
            Config* pConfig);
    };
} // namespace vkBasalt

#endif // EFFECT_SIMPLE_HPP_INCLUDED
