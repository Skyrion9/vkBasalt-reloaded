#pragma once
#include "effect_simple.hpp"

#include <vulkan/vulkan_core.h>

#include <vector>
#include <memory>

#include "config.hpp"
#include "format.hpp"
#include "hdr_detect.hpp"

namespace vkBasalt
{

    class NitCalibrationEffect : public SimpleEffect
    {
    public:
        NitCalibrationEffect(
            LogicalDevice* pLogicalDevice,
            VkFormat sourceFormat,
            VkFormat destFormat,
            VkExtent2D imageExtent,
            std::vector<VkImage> inputImages,
            std::vector<VkImage> outputImages,
            Config* pConfig,
            VkColorSpaceKHR sourceColorSpace,
            VkColorSpaceKHR destColorSpace,
            bool autoHdrActive,
            HdrPeak peak);

        const std::vector<EffectParamDesc>& getParamDescs() const override { return getCalibrationParams(); }

        std::string getName() const override { return "nitcalibration"; }
        static const std::vector<EffectParamDesc>& getCalibrationParams();

    private:
        struct NitCalibrationSpecData
        {
            float sdrWhitePoint;
            float hdrPeakNits;
            float displayCodeNits;
            int32_t autoHdrEnabled;
            int32_t applyGain;
            int32_t hardwareDecoded;
            int32_t debugPattern;
            int32_t highlightClip;
            int32_t toneMapperMode;
            int32_t sourceColorSpace;
            int32_t destColorSpace;
        };

        NitCalibrationSpecData m_specData{};
        std::vector<VkSpecializationMapEntry> m_specMapEntries;
        VkSpecializationInfo m_specInfo{};
    };
} // namespace vkBasalt
