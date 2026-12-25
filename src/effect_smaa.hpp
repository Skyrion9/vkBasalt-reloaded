#ifndef EFFECT_SMAA_HPP_INCLUDED
#define EFFECT_SMAA_HPP_INCLUDED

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
    class SmaaEffect : public Effect
    {
    public:
        SmaaEffect(
            LogicalDevice* pLogicalDevice,
            VkFormat format,
            VkExtent2D imageExtent,
            const std::vector<VkImage>& inputImages,
            const std::vector<VkImage>& outputImages,
            Config* pConfig,
            VkColorSpaceKHR colorSpace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR,
            OutputStages stages        = {});
        void applyEffect(uint32_t imageIndex, VkCommandBuffer commandBuffer) override;
        ~SmaaEffect() override;
        // The input release barrier returns it to PRESENT_SRC when first in the chain
        bool restoresInputLayout() const override { return true; }

        std::string getName() const override { return "smaa"; }
        const std::vector<EffectParamDesc>& getParamDescs() const override;
        std::string getPresetKey() const override { return "smaaPreset"; }
        const std::unordered_map<std::string, double>* getPresetValues(const std::string& preset) const override;

        using PresetMap = std::unordered_map<std::string, double>;

        void updateHdrMetadata(VkSwapchainKHR swapchain, uint32_t imageIndex) override
        {
            if (outputStages.hdr) outputStages.hdr->update(swapchain, imageIndex);
        }
        const HdrOutput* getHdrOutput() const override { return outputStages.hdr.get(); }
        Effect* getMergedEffect(size_t index) const override { return outputStages.mergedEffect(index); }

    private:
        OutputStages outputStages; // done by the last pass

        struct SmaaOptions
        {
            float screenWidth;
            float screenHeight;
            float reverseScreenWidth;
            float reverseScreenHeight;
            float threshold;
            int32_t maxSearchSteps;
            int32_t maxSearchStepsDiag;
            int32_t cornerRounding;
            int32_t disableDiagDetection;
            int32_t colorSpaceMode;
        };

        LogicalDevice* pLogicalDevice;
        std::vector<VkImage> inputImages;
        std::vector<VkImage> edgeImages;
        std::vector<VkImage> blendImages;
        std::vector<VkImage> outputImages;
        std::vector<VkImageView> inputImageViews;
        std::vector<VkImageView> edgeImageViews;
        std::vector<VkImageView> blendImageViews;
        std::vector<VkImageView> outputImageViews;
        std::vector<VkDescriptorSet> imageDescriptorSets;
        std::vector<VkFramebuffer> edgeFramebuffers;
        std::vector<VkFramebuffer> blendFramebuffers;
        std::vector<VkFramebuffer> neighborFramebuffers;
        VkImage areaImage;
        VkImage searchImage;
        VkImageView areaImageView;
        VkImageView searchImageView;
        VkDescriptorSetLayout imageSamplerDescriptorSetLayout;
        VkDescriptorPool descriptorPool;
        VkShaderModule vertexModule{}; // shared by all three passes
        VkShaderModule edgeFragmentModule{};
        VkShaderModule blendFragmentModule{};
        VkShaderModule neighborFragmentModule{};
        VkRenderPass renderPass;
        VkRenderPass unormRenderPass;
        VkPipelineLayout pipelineLayout;
        VkPipeline edgePipeline;
        VkPipeline blendPipeline;
        VkPipeline neighborPipeline;
        VkExtent2D imageExtent{};
        VkDeviceMemory imageMemory{};
        VkDeviceMemory areaMemory{};
        VkDeviceMemory searchMemory{};
        VkSampler sampler;
    };

} // namespace vkBasalt

#endif // EFFECT_SMAA_HPP_INCLUDED
