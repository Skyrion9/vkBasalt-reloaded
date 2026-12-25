#pragma once

#include <memory>

#include "clarity_stage.hpp"
#include "hdr_output.hpp"
#include "lut_stage.hpp"

namespace vkBasalt
{
    // Work that would be a full screen pass of its own after an effect, done at the end of the effect's shader instead, which saves
    // writing and reading a whole image. Exact merge: lut and hdr only need the pixel the effect just calculated. Approximate
    // merge: clarity also reads around it, and gets the effect's input there instead of its output. In the order they run, each
    // may be null. See hdr_output_begin.h for the shader side.
    struct OutputStages
    {
        std::shared_ptr<ClarityStage> clarity;
        std::shared_ptr<LutStage> lut;
        std::shared_ptr<HdrOutput> hdr;

        // For Effect::getMergedEffect
        [[nodiscard]] Effect* mergedEffect(size_t index) const
        {
            if (clarity && index-- == 0) return clarity.get();
            return index == 0 ? lut.get() : nullptr;
        }
    };
} // namespace vkBasalt
