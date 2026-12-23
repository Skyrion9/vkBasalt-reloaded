#ifndef EFFECT_TRANSFER_HPP_INCLUDED
#define EFFECT_TRANSFER_HPP_INCLUDED
#include <vector>
#include <string>
#include <vector>

#include "effect.hpp"
#include "config.hpp"

#include "logical_device.hpp"

namespace vkBasalt
{
    class TransferEffect : public Effect
    {
    public:
        std::string getName() const override { return "transfer"; }

        TransferEffect(
            LogicalDevice* pLogicalDevice,
            VkFormat format,
            VkExtent2D imageExtent,
            std::vector<VkImage> inputImages,
            std::vector<VkImage> outputImages,
            Config* pConfig);
        void applyEffect(uint32_t imageIndex, VkCommandBuffer commandBuffer) override;
        ~TransferEffect() override;
        // The input release barrier returns it to PRESENT_SRC when first in the chain
        bool restoresInputLayout() const override { return true; }

    private:
        LogicalDevice* pLogicalDevice;
        std::vector<VkImage> inputImages;
        std::vector<VkImage> outputImages;
        VkExtent2D imageExtent{};
    };
} // namespace vkBasalt
#endif // EFFECT_TRANSFER_HPP_INCLUDED
