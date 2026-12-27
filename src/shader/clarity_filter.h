// Copyright (c) 2026 Skyrion9
//
// Permission is hereby granted, free of charge, to any person obtaining a copy
// of this software and associated documentation files (the "Software"), to deal
// in the Software without restriction, including without limitation the rights
// to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
// copies of the Software, and to permit persons to whom the Software is
// furnished to do so, subject to the following conditions:
//
// The above copyright notice and this permission notice shall be included in all
// copies or substantial portions of the Software.
//
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
// IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
// FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
// AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
// LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
// OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
// SOFTWARE.

#ifndef CLARITY_FILTER_GLSL
#define CLARITY_FILTER_GLSL

// The Clarity filter, shared by its own pass (clarity.frag.glsl) and the effects that run it at the end of their shader when
// Clarity comes right after them (VKB_CLARITY_OUTPUT variants, see hdr_output_begin.h).
// Define before including: CLARITY_INPUT, the image the contrast reads take, and CLARITY_ID_BASE, added to the ids of the
// specialization constants.

#include "color_space.h"
#include "precision16.h"
#include "filter_math.h"

layout(constant_id = CLARITY_ID_BASE + 2) const float clarityStrength       = 1.0;
layout(constant_id = CLARITY_ID_BASE + 3) const int clarityBlendMode        = 1;
layout(constant_id = CLARITY_ID_BASE + 4) const int clarityBlendIfDark      = 40;
layout(constant_id = CLARITY_ID_BASE + 5) const int clarityBlendIfLight     = 220;
layout(constant_id = CLARITY_ID_BASE + 6) const float clarityEdgeThreshLow  = 0.05;
layout(constant_id = CLARITY_ID_BASE + 7) const float clarityEdgeThreshHigh = 0.25;
layout(constant_id = CLARITY_ID_BASE + 8) const int clarityEnableDithering  = 1;
layout(constant_id = CLARITY_ID_BASE + 9) const float clarityStep1_x        = 0.0;
layout(constant_id = CLARITY_ID_BASE + 10) const float clarityStep1_y       = 0.0;
layout(constant_id = CLARITY_ID_BASE + 11) const float clarityStep2_x       = 0.0;
layout(constant_id = CLARITY_ID_BASE + 12) const float clarityStep2_y       = 0.0;

// Bilateral difference of four neighbors: d = lE - neighbor, faded out by a smoothstep over the edge thresholds. The
// ramp is one clamped multiply add with a precomputed 1 / (high - low). Half safe, because d is subtracted in float and
// converted once.
hvec4 clarityBilateralDiff4(hvec4 d, hfloat threshLow, hfloat invThreshRange)
{
    hvec4 t = clamp(abs(d) * invThreshRange - threshLow * invThreshRange, H(0.0), H(1.0));
    return d * (H(1.0) - t * t * (H(3.0) - H(2.0) * t));
}

float clarityLuma(vec3 rgb)
{
    return dot(rgb, getClarityLumaCoeffs(colorSpaceMode));
}

// Soft light as in the W3C recommendation "Compositing and Blending Level 1"
float claritySoftLight(float base, float blend)
{
    if (blend <= 0.5) return base - (1.0 - 2.0 * blend) * base * (1.0 - base);
    float lifted = (base <= 0.25) ? ((16.0 * base - 12.0) * base + 4.0) * base : sqrt(base);
    return base + (2.0 * blend - 1.0) * (lifted - base);
}

float clarityBlend(float luma, float sharp, float norm)
{
    if (clarityBlendMode == 5) return luma + (sharp - 0.5) * norm;
    float nl = isHDR ? luma / norm : luma;
    float r;
    if (clarityBlendMode == 0)
        r = claritySoftLight(nl, sharp);
    else if (clarityBlendMode == 1)
        r = mix(2.0 * nl * sharp, 1.0 - 2.0 * (1.0 - nl) * (1.0 - sharp), step(0.50, nl));
    else if (clarityBlendMode == 2)
        r = mix(2.0 * nl * sharp, 1.0 - 2.0 * (1.0 - nl) * (1.0 - sharp), step(0.50, sharp));
    else if (clarityBlendMode == 3)
        r = clamp(2.0 * nl * sharp, 0.0, 1.0);
    else if (clarityBlendMode == 4)
        r = mix(2.0 * nl * sharp, nl / max(2.0 * (1.0 - sharp), 0.0001), step(0.50, sharp));
    else
        r = clamp(nl + (sharp - 0.5), 0.0, 1.0);
    return isHDR ? r * norm : r;
}

// centerColor: code values in the game's color space, as an effect writes them. In a pass of its own that is the texel of
// CLARITY_INPUT. Merged it is what the effect just calculated, while the reads around it still see the image before that effect:
// a little different, but they are at least 3.5 pixels away and only feed a wide blur.
vec4 applyClarity(vec4 centerColor)
{
    vec3 e   = decodeToSpatial(centerColor.rgb);
    float lE = clarityLuma(e);

    if (lE <= 0.0001) {
        return centerColor;
    }

    float hdrNorm    = isHDR ? clamp(lE, 0.18, 16.0) : 1.0;
    float invHdrNorm = isHDR ? 1.0 / hdrNorm : 1.0; // thresholds compare x / hdrNorm with constants

    // phase 1: clarity wide fetches (8 taps)
    float h1_raw =
        clarityLuma(decodeToSpatial(textureLod(CLARITY_INPUT, textureCoord + vec2(clarityStep1_x, 0.0), 0.0).rgb));
    float h2_raw =
        clarityLuma(decodeToSpatial(textureLod(CLARITY_INPUT, textureCoord - vec2(clarityStep1_x, 0.0), 0.0).rgb));
    float h3_raw =
        clarityLuma(decodeToSpatial(textureLod(CLARITY_INPUT, textureCoord + vec2(clarityStep2_x, 0.0), 0.0).rgb));
    float h4_raw =
        clarityLuma(decodeToSpatial(textureLod(CLARITY_INPUT, textureCoord - vec2(clarityStep2_x, 0.0), 0.0).rgb));

    float v1_raw =
        clarityLuma(decodeToSpatial(textureLod(CLARITY_INPUT, textureCoord + vec2(0.0, clarityStep1_y), 0.0).rgb));
    float v2_raw =
        clarityLuma(decodeToSpatial(textureLod(CLARITY_INPUT, textureCoord - vec2(0.0, clarityStep1_y), 0.0).rgb));
    float v3_raw =
        clarityLuma(decodeToSpatial(textureLod(CLARITY_INPUT, textureCoord + vec2(0.0, clarityStep2_y), 0.0).rgb));
    float v4_raw =
        clarityLuma(decodeToSpatial(textureLod(CLARITY_INPUT, textureCoord - vec2(0.0, clarityStep2_y), 0.0).rgb));

    // phase 2: bilateral delta accumulation
    // Thresholds are spec constants, so 1 / (high - low) folds at pipeline creation.
    hfloat threshLow      = hfloat(clarityEdgeThreshLow);
    hfloat invThreshRange = hfloat(1.0 / max(clarityEdgeThreshHigh - clarityEdgeThreshLow, 0.0001));
    hvec4 dStep1          = hvec4(lE - vec4(h1_raw, h2_raw, v1_raw, v2_raw));
    hvec4 dStep2          = hvec4(lE - vec4(h3_raw, h4_raw, v3_raw, v4_raw));
    float diff            = float(
        dot(clarityBilateralDiff4(dStep1, threshLow, invThreshRange), hvec4(H(0.16)))
        + dot(clarityBilateralDiff4(dStep2, threshLow, invThreshRange), hvec4(H(0.04))));

    // phase 3: clarity gates and s-curve
    diff *= smoothRamp(0.006, 0.018, abs(diff) * invHdrNorm);

    float distFromMidSq;
    if (isHDR) {
        float shadowProtect = smoothRamp(0.0, 0.18, lE);
        diff *= shadowProtect;
        distFromMidSq = 0.0;
    } else {
        distFromMidSq = (lE - 0.5) * (lE - 0.5);
    }
    float extremesMask = clamp(1.0 - distFromMidSq * 4.0, 0.0, 1.0);
    diff *= extremesMask;

    diff = clamp(diff, -0.02 * hdrNorm, 0.15 * hdrNorm);

    float blendMask = clamp(0.5 + diff * invHdrNorm, 0.0, 1.0);
    float sharpLuma = clarityBlend(lE, blendMask, hdrNorm);

    if (clarityBlendIfDark > 0 || clarityBlendIfLight < 255) {
        float blendIfD = (float(clarityBlendIfDark) / 255.0) + 0.0001;
        float blendIfL = (float(clarityBlendIfLight) / 255.0) - 0.0001;

        float mixVal = lE * invHdrNorm;
        float mask   = 1.0;
        if (clarityBlendIfDark > 0) mask = smoothRamp(blendIfD * 0.8, blendIfD * 1.2, mixVal);
        if (clarityBlendIfLight < 255) mask *= 1.0 - smoothRamp(blendIfL * 0.8, blendIfL * 1.2, mixVal);
        sharpLuma = mix(lE, sharpLuma, mask);
    }

    // phase 4: final composite and dithering
    float lumaScale = (lE > 0.0001) ? mix(lE, sharpLuma, clarityStrength) / lE : 1.0;
    vec3 finalColor = e * lumaScale;

    if (clarityEnableDithering == 1) {
        uint hash = uint(gl_FragCoord.x) * 1973u + uint(gl_FragCoord.y) * 9277u;
        hash      = (hash ^ (hash >> 16)) * 2654435769u;

        float dither      = float(hash & 255u) * 0.0039215686;
        float ditherScale = isHDR ? 0.15 : 1.0;
        finalColor += (dither - 0.5) * 0.0039215686 * min(hdrNorm, 1.0) * ditherScale;
    }

    // Encode back to target color space. Lower bound clamped, upper bound left to hardware/AutoHDR.
    vec3 encodedColor = encodeFromSpatial(finalColor);
    vec3 outColor     = max(encodedColor, lowestColor(centerColor.rgb));
    return vec4(outColor, centerColor.a);
}

#endif
