#pragma once

#include <memory>

#include "hdr_output.hpp"
#include "lut_stage.hpp"

namespace vkBasalt
{
    // Work that would be a full screen pass of its own after an effect, done at the end of the effect's shader instead. It only
    // needs the pixel the effect just calculated, so that saves writing and reading a whole image. In the order they run, each
    // may be null. See hdr_output_begin.h for the shader side.
    struct OutputStages
    {
        std::shared_ptr<LutStage> lut;
        std::shared_ptr<HdrOutput> hdr;
    };
} // namespace vkBasalt
