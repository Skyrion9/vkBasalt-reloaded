#pragma once

namespace vkBasalt
{
    // What Auto HDR did to a frame: the numbers that expandSdr in hdr_output.h reads from the metrics. 1.0 = 100 nits.
    struct AutoHdrCurve
    {
        float targetWhite     = 0.0f;
        float targetPeak      = 0.0f;
        float highlightGain   = 0.0f;
        float fastCompression = 0.0f;
        bool fast             = false; // tone mapper
    };

    // The opposite of expandSdr: takes a color of the HDR image, linear with Rec.2020 primaries, and gives the SDR color the
    // effects made, 1.0 = SDR white. That is the picture with Auto HDR off.
    void undoAutoHdr(const AutoHdrCurve& curve, float& r, float& g, float& b);
} // namespace vkBasalt
