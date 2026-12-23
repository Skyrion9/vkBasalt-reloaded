#pragma once

#include <cstdint>
#include <vector>

#include "vulkan_include.hpp"

namespace vkBasalt
{
    class HdrOutput;

    // An effect's fragment specialization constants plus the ones shared by all fragment effects: pixel size
    // (filter_math.h) and, when the effect converts to HDR itself, the tone mapper and highlight
    // expansion (hdr_output.h). Constants the effect sets itself win.
    // Must outlive the pipeline creation.
    class FragmentSpecialization
    {
    public:
        // hdrOutput may be null
        VkSpecializationInfo*
        extend(const VkSpecializationInfo* pInfo, VkExtent2D imageExtent, const HdrOutput* hdrOutput);

    private:
        void addUnlessPresent(uint32_t id, const void* value, size_t size);

        std::vector<VkSpecializationMapEntry> m_entries;
        std::vector<uint8_t> m_data;
        VkSpecializationInfo m_info{};
    };
} // namespace vkBasalt
