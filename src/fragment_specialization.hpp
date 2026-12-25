#pragma once

#include <cstdint>
#include <vector>

#include "vulkan_include.hpp"

namespace vkBasalt
{
    class Config;
    struct OutputStages;

    // An effect's fragment specialization constants plus the ones shared by all fragment effects: pixel size
    // (filter_math.h), hdrFastPq (color_space.h) and, for the output stages the effect does itself, the settings of
    // Clarity (clarity_filter.h), the size of the LUT (lut_output.h) or the tone mapper, highlight expansion and native HDR calibration (hdr_output.h). Constants the
    // effect sets itself win.
    // Must outlive the pipeline creation.
    class FragmentSpecialization
    {
    public:
        VkSpecializationInfo* extend(
            const VkSpecializationInfo* pInfo,
            VkFormat format,
            VkExtent2D imageExtent,
            Config* pConfig,
            const OutputStages& stages);

    private:
        void addUnlessPresent(uint32_t id, const void* value, size_t size);

        std::vector<VkSpecializationMapEntry> m_entries;
        std::vector<uint8_t> m_data;
        VkSpecializationInfo m_info{};
    };

    // The hdrFastPq option: approximate PQ decode in the spatial filters of HDR10 games. On by default, off for users who
    // want the exact curve, because filters can amplify its tiny error in single pixels.
    // Always off for float formats: the fit is only valid for 0 to 1, which UNORM guarantees.
    bool wantsFastPq(Config* pConfig, VkFormat format);
} // namespace vkBasalt
