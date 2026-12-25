#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "effect.hpp"
#include "vulkan_include.hpp"

namespace vkBasalt
{
    struct LogicalDevice;
    class Config;

    // The color lookup of the lut effect: the texture from lutFile and what a shader needs to read it (lut_output.h). Used by
    // LutEffect, and by the effect right before a lut when its shader does the lookup itself. The lut then has no pass in the
    // chain, so this is also the Effect the overlay finds its settings through (see findEffect). It never draws.
    class LutStage : public Effect
    {
    public:
        LutStage(LogicalDevice* pLogicalDevice, Config* pConfig);
        ~LutStage() override;
        LutStage(const LutStage&)            = delete;
        LutStage& operator=(const LutStage&) = delete;

        void applyEffect(uint32_t /*imageIndex*/, VkCommandBuffer /*commandBuffer*/) override {}
        std::string getName() const override { return "lut"; }
        const std::vector<EffectParamDesc>& getParamDescs() const override { return paramDescs(); }
        static const std::vector<EffectParamDesc>& paramDescs();

        [[nodiscard]] int32_t size() const { return m_size; } // edge length of the cube
        [[nodiscard]] VkDescriptorSetLayout setLayout() const { return m_setLayout; }
        [[nodiscard]] VkDescriptorSet set() const { return m_set; }

    private:
        LogicalDevice* pLogicalDevice;
        int32_t m_size                    = 0;
        VkImage m_image                   = VK_NULL_HANDLE;
        VkDeviceMemory m_memory           = VK_NULL_HANDLE;
        VkImageView m_view                = VK_NULL_HANDLE;
        VkSampler m_sampler               = VK_NULL_HANDLE;
        VkDescriptorSetLayout m_setLayout = VK_NULL_HANDLE;
        VkDescriptorPool m_pool           = VK_NULL_HANDLE;
        VkDescriptorSet m_set             = VK_NULL_HANDLE;
    };
} // namespace vkBasalt
