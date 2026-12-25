#pragma once

#include <string>
#include <vector>

#include "effect.hpp"
#include "vulkan_include.hpp"

namespace vkBasalt
{
    struct LogicalDevice;
    class Config;

    // The clarity effect when the effect right before it runs it at the end of its own shader (option approximateMerge). It has no
    // pass in the chain then, so this is also the Effect the overlay finds its settings through (see findEffect). It never draws.
    class ClarityStage : public Effect
    {
    public:
        // host: name of the effect that runs it
        ClarityStage(LogicalDevice* pLogicalDevice, Config* pConfig, const std::string& host);

        void applyEffect(uint32_t /*imageIndex*/, VkCommandBuffer /*commandBuffer*/) override {}
        std::string getName() const override { return "clarity"; }
        const std::vector<EffectParamDesc>& getParamDescs() const override;
    };
} // namespace vkBasalt
