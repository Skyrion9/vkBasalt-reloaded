#include "auto_hdr_curve.hpp"

#include "color_math.hpp"

#include <algorithm>

namespace vkBasalt
{
    void undoAutoHdr(const AutoHdrCurve& curve, float& r, float& g, float& b)
    {
        constexpr float kHighlightStart = 0.2f; // HIGHLIGHT_START
        r = std::max(r, 0.0f), g = std::max(g, 0.0f), b = std::max(b, 0.0f);
        const float shown     = r * LUMA_REC2020[0] + g * LUMA_REC2020[1] + b * LUMA_REC2020[2];
        const float brightest = std::max({r, g, b});
        if (!(shown > 0.0f)) {
            r = g = b = 0.0f;
            return;
        }

        // Of the SDR color only the luminance is unknown: the shader multiplies the color, and the fast tone mapper mixes in a
        // known share of grey, which leaves the luminance as it is.
        const auto colorShare = [&](float luma) { return curve.fast ? 1.0f - 0.10f * luma * luma : 1.0f; };
        const auto channel    = [&](float c, float luma) {
            return std::max(luma * (1.0f + (c / shown - 1.0f) / colorShare(luma)), 0.0f);
        };
        const float excess  = std::max(curve.targetWhite - curve.targetPeak, 0.0f);
        const auto expanded = [&](float luma) {
            const float t      = std::max(luma - kHighlightStart, 0.0f) / (1.0f - kHighlightStart);
            const float lifted = curve.targetWhite + curve.highlightGain * t * t;
            float gain         = lifted * curve.targetPeak / (curve.targetPeak + channel(brightest, luma) * excess);
            if (curve.fast) gain = std::min(gain, lifted - luma * curve.fastCompression);
            return luma * gain;
        };
        // Brighter in, brighter out, so halving the range finds it. 18 steps are finer than a 16 bit image.
        float low = 0.0f, high = 1.0f;
        for (int i = 0; i < 18; i++) {
            const float middle                      = (low + high) * 0.5f;
            (expanded(middle) < shown ? low : high) = middle;
        }
        const float luma = (low + high) * 0.5f;
        r = channel(r, luma), g = channel(g, luma), b = channel(b, luma);
    }
} // namespace vkBasalt
