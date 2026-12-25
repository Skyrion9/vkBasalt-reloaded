#pragma once

#include <algorithm>
#include <cmath>

namespace vkBasalt
{
    // ST 2084 encode, 1.0 = 100 nits
    inline float linearToPq(float c)
    {
        const float l = std::pow(std::clamp(c / 100.0f, 0.0f, 1.0f), 0.1593017578125f);
        return std::pow((0.8359375f + 18.8515625f * l) / (1.0f + 18.6875f * l), 78.84375f);
    }

    // ST 2084 decode, 1.0 = 100 nits
    inline float pqToLinear(float pq)
    {
        const float p = std::pow(std::clamp(pq, 0.0f, 1.0f), 1.0f / 78.84375f);
        return 100.0f
               * std::pow(std::max(p - 0.8359375f, 0.0f) / (18.8515625f - 18.6875f * p), 1.0f / 0.1593017578125f);
    }
} // namespace vkBasalt
