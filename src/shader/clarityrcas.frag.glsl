// This file is part of the FidelityFX SDK.
//
// Copyright (C) 2026 Advanced Micro Devices, Inc.
//
// Permission is hereby granted, free of charge, to any person obtaining a copy
// of this software and associated documentation files(the "Software"), to deal
// in the Software without restriction, including without limitation the rights
// to use, copy, modify, merge, publish, distribute, sublicense, and /or sell
// copies of the Software, and to permit persons to whom the Software is
// furnished to do so, subject to the following conditions :
//
// The above copyright notice and this permission notice shall be included in
// all copies or substantial portions of the Software.
//
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
// IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
// FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
// AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
// LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
// OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
// THE SOFTWARE.

// RCAS is part of AMD's fideltyfix FSR1 implementation

#version 450
#extension GL_GOOGLE_include_directive : enable
#include "color_space.h"
#include "precision16.h"

// clarity rcas: hybrid macro-contrast and robust micro-sharpening
// comes with various artifacting protections, film grain.
// Recommend you use crystalclear instead. This is meant for lower-end systems which can't spare VRAM bandwidth.
// More prone to artifacts than crystalclear but can look sharper if you like the crunchy FSR look.

layout(set = 0, binding = 0) uniform sampler2D img;

layout(constant_id = 0) const float radius             = 2.0;
layout(constant_id = 1) const float offset             = 1.5;
layout(constant_id = 2) const float clarityStrength    = 1.0;
layout(constant_id = 3) const int blendMode            = 1;
layout(constant_id = 4) const int blendIfDark          = 40;
layout(constant_id = 5) const int blendIfLight         = 220;
layout(constant_id = 6) const float rcasSharpness      = 0.8;
layout(constant_id = 7) const float rcasStrength       = 1.0;
layout(constant_id = 8) const float edgeThreshLow      = 0.05;
layout(constant_id = 9) const float edgeThreshHigh     = 0.35;
layout(constant_id = 10) const int enableDithering     = 1;
layout(constant_id = 11) const int enableFilmGrain     = 1;
layout(constant_id = 12) const float filmGrainStrength = 1.0;
layout(constant_id = 13) const float filmGrainMinimum  = 0.0;
layout(constant_id = 14) const float fineGrainWeight   = 0.4;
layout(constant_id = 15) const float coarseGrainWeight = 0.8;
layout(constant_id = 16) const float step1_x           = 0.0;
layout(constant_id = 17) const float step1_y           = 0.0;
layout(constant_id = 18) const float step2_x           = 0.0;
layout(constant_id = 19) const float step2_y           = 0.0;

layout(set = 0, binding = 1) uniform FrameData
{
    uint frameCounter;
}
frameData;

layout(location = 0) in vec2 textureCoord;
layout(location = 0) out vec4 fragColor;

#include "hdr_output_begin.h"

#define BILATERAL_WEIGHT(diff) (1.0 - smoothstep(edgeThreshLow * hdrNorm, edgeThreshHigh * hdrNorm, abs(diff)))
#define BILATERAL_DIFF(neighbor, weight) ((lE - neighbor) * BILATERAL_WEIGHT(lE - neighbor) * weight)

#ifdef VKB_FP16
// Packed form of BILATERAL_DIFF for four neighbors: d is the float difference lE - neighbor converted once (no
// cancellation in half), the smoothstep weight is expanded by hand with a precomputed 1 / (high - low).
hvec4 bilateralDiff4(hvec4 d, hfloat threshLow, hfloat invThreshRange)
{
    hvec4 t = clamp((abs(d) - threshLow) * invThreshRange, H(0.0), H(1.0));
    return d * (H(1.0) - t * t * (H(3.0) - H(2.0) * t));
}
#endif

float getLuma(vec3 rgb)
{
    return dot(rgb, vec3(0.32786885, 0.655737705, 0.0163934436));
}

float applyBlendMode(float luma, float sharp, float norm)
{
    if (blendMode == 5) return luma + (sharp - 0.5) * norm;
    float nl = isHDR ? luma / norm : luma;
    float r;
    if (blendMode == 0)
        r =
            mix(2.0 * nl * sharp + nl * nl * (1.0 - 2.0 * sharp),
                2.0 * nl * (1.0 - sharp) + sqrt(max(nl, 0.0)) * (2.0 * sharp - 1.0), step(0.49, sharp));
    else if (blendMode == 1)
        r = mix(2.0 * nl * sharp, 1.0 - 2.0 * (1.0 - nl) * (1.0 - sharp), step(0.50, nl));
    else if (blendMode == 2)
        r = mix(2.0 * nl * sharp, 1.0 - 2.0 * (1.0 - nl) * (1.0 - sharp), step(0.50, sharp));
    else if (blendMode == 3)
        r = clamp(2.0 * nl * sharp, 0.0, 1.0);
    else if (blendMode == 4)
        r = mix(2.0 * nl * sharp, nl / max(2.0 * (1.0 - sharp), 0.0001), step(0.50, sharp));
    else
        r = clamp(nl + (sharp - 0.5), 0.0, 1.0);
    return isHDR ? r * norm : r;
}

void main()
{
    vec4 centerColor = textureLod(img, textureCoord, 0.0);
    vec3 e           = decodeToSpatial(centerColor.rgb);
    float lE         = getLuma(e);

    if (lE <= 0.0001) {
        fragColor = centerColor;
        return;
    }

    float hdrNorm = isHDR ? clamp(lE, 0.18, 16.0) : 1.0;

    // phase 1: rcas 5-tap cross fetches
    vec3 b = decodeToSpatial(textureLodOffset(img, textureCoord, 0.0, ivec2(0, -1)).rgb);
    vec3 d = decodeToSpatial(textureLodOffset(img, textureCoord, 0.0, ivec2(-1, 0)).rgb);
    vec3 f = decodeToSpatial(textureLodOffset(img, textureCoord, 0.0, ivec2(1, 0)).rgb);
    vec3 h = decodeToSpatial(textureLodOffset(img, textureCoord, 0.0, ivec2(0, 1)).rgb);

    float lB = getLuma(b);
    float lD = getLuma(d);
    float lF = getLuma(f);
    float lH = getLuma(h);

    // phase 2: clarity wide fetches (early to hide latency)
    float h1_raw = getLuma(decodeToSpatial(textureLod(img, textureCoord + vec2(step1_x, 0.0), 0.0).rgb));
    float h2_raw = getLuma(decodeToSpatial(textureLod(img, textureCoord - vec2(step1_x, 0.0), 0.0).rgb));
    float h3_raw = getLuma(decodeToSpatial(textureLod(img, textureCoord + vec2(step2_x, 0.0), 0.0).rgb));
    float h4_raw = getLuma(decodeToSpatial(textureLod(img, textureCoord - vec2(step2_x, 0.0), 0.0).rgb));

    float v1_raw = getLuma(decodeToSpatial(textureLod(img, textureCoord + vec2(0.0, step1_y), 0.0).rgb));
    float v2_raw = getLuma(decodeToSpatial(textureLod(img, textureCoord - vec2(0.0, step1_y), 0.0).rgb));
    float v3_raw = getLuma(decodeToSpatial(textureLod(img, textureCoord + vec2(0.0, step2_y), 0.0).rgb));
    float v4_raw = getLuma(decodeToSpatial(textureLod(img, textureCoord - vec2(0.0, step2_y), 0.0).rgb));

    // phase 3: native rgb rcas math and local contrast
    vec3 mnRGB = min(min(b, d), min(f, h));
    mnRGB      = min(mnRGB, e);

    vec3 mxRGB = max(max(b, d), max(f, h));
    mxRGB      = max(mxRGB, e);

    float localContrast = getLuma(mxRGB) - getLuma(mnRGB);

#ifdef VKB_FP16
    // Four masks share the localContrast input: one packed smoothstep on contrast / hdrNorm (same as scaling the
    // edges by hdrNorm). x = lowFreqFade, y = highFreqFade edge, z = texturePenalty, w = edgeProtection edge.
    hfloat hLc         = hfloat(isHDR ? localContrast / hdrNorm : localContrast);
    hvec4 lcMask       = smoothstep(hvec4(H(0.01), H(0.35), H(0.4), H(0.15)), hvec4(H(0.05), H(0.65), H(0.8), H(0.35)), hvec4(hLc));
    float bandPassMask = float(lcMask.x * (H(1.0) - lcMask.y));
#else
    float lowFreqFade  = smoothstep(0.01 * hdrNorm, 0.05 * hdrNorm, localContrast);
    float highFreqFade = 1.0 - smoothstep(0.35 * hdrNorm, 0.65 * hdrNorm, localContrast);
    float bandPassMask = lowFreqFade * highFreqFade;
#endif

    vec3 delta      = 4.0 * e - (b + d + f + h);
    vec3 sharpDelta = delta * rcasSharpness;
    vec3 safeDelta  = clamp(sharpDelta, mnRGB - e, mxRGB - e);

    vec3 casDeltaRGB = safeDelta * rcasStrength * bandPassMask;
    if (isHDR) casDeltaRGB *= 0.5; // HDR scale for CAS delta

    // phase 4: bilateral delta accumulation (5-tap anchored)
#ifdef VKB_FP16
    hfloat hThreshLow      = hfloat(edgeThreshLow * hdrNorm);
    hfloat hInvThreshRange = hfloat(1.0 / max((edgeThreshHigh - edgeThreshLow) * hdrNorm, 0.0001));
    hvec4 dCross           = hvec4(lE - vec4(lB, lD, lF, lH));
    hvec4 dStep1           = hvec4(lE - vec4(h1_raw, h2_raw, v1_raw, v2_raw));
    hvec4 dStep2           = hvec4(lE - vec4(h3_raw, h4_raw, v3_raw, v4_raw));
    float diff = float(dot(bilateralDiff4(dCross, hThreshLow, hInvThreshRange), hvec4(H(2.0)))
                       + dot(bilateralDiff4(dStep1, hThreshLow, hInvThreshRange), hvec4(H(0.5)))
                       + dot(bilateralDiff4(dStep2, hThreshLow, hInvThreshRange), hvec4(H(0.25))))
                 * 0.0625;
#else
    float diff = (BILATERAL_DIFF(lB, 2.0) + BILATERAL_DIFF(lD, 2.0) + BILATERAL_DIFF(lF, 2.0) + BILATERAL_DIFF(lH, 2.0)
                  + BILATERAL_DIFF(h1_raw, 0.5) + BILATERAL_DIFF(h2_raw, 0.5) + BILATERAL_DIFF(v1_raw, 0.5)
                  + BILATERAL_DIFF(v2_raw, 0.5) + BILATERAL_DIFF(h3_raw, 0.25) + BILATERAL_DIFF(h4_raw, 0.25)
                  + BILATERAL_DIFF(v3_raw, 0.25) + BILATERAL_DIFF(v4_raw, 0.25))
                 / 16.0;
#endif

    // phase 5: clarity gates and s-curve
    diff *= bandPassMask;

#ifdef VKB_FP16
    float texturePenalty = float(lcMask.z);
#else
    float texturePenalty = smoothstep(0.4 * hdrNorm, 0.8 * hdrNorm, localContrast);
#endif
    diff *= (1.0 - texturePenalty * 0.5);

    float maxCenterRGB    = max(max(e.r, e.g), e.b);
    float minCenterRGB    = min(min(e.r, e.g), e.b);
    float localSaturation = maxCenterRGB - minCenterRGB;
    float saturationGuard = 1.0 - smoothstep(0.4 * hdrNorm, 0.9 * hdrNorm, localSaturation);
    diff *= saturationGuard;

    float maxNeighborLuma    = max(max(lB, lH), max(lD, lF));
    float brightnessContrast = maxNeighborLuma - lE;
    float edgeProximityGuard = 1.0 - smoothstep(0.0, 0.15 * hdrNorm, brightnessContrast);

    float darkSmearGuard = isHDR ? (1.0 - smoothstep(0.0, 0.18, lE)) : (1.0 - min(lE, 1.0));
    float combinedGuard  = min(darkSmearGuard, edgeProximityGuard);
    diff                 = diff > 0.0 ? diff : diff * combinedGuard;

    if (isHDR) {
        float shadowProtect = smoothstep(0.0, 0.18, lE);
        diff *= shadowProtect;
    } else {
        float lumaDev       = lE - 0.5;
        float distFromMidSq = lumaDev * lumaDev;
        diff *= clamp(1.0 - distFromMidSq * 4.0, 0.0, 1.0);
    }

    diff = clamp(diff, -0.15 * hdrNorm, 0.15 * hdrNorm);

    float blendMask = clamp(0.5 + diff / hdrNorm, 0.0, 1.0);
    float sharpLuma = applyBlendMode(lE, blendMask, hdrNorm);

    if (blendIfDark > 0 || blendIfLight < 255) {
        float blendIfD = ((float(blendIfDark) / 255.0) + 0.0001) * hdrNorm;
        float blendIfL = ((float(blendIfLight) / 255.0) - 0.0001) * hdrNorm;
        float mask     = 1.0;
        if (blendIfDark > 0) mask = smoothstep(blendIfD * 0.8, blendIfD * 1.2, lE);
        if (blendIfLight < 255) mask *= 1.0 - smoothstep(blendIfL * 0.8, blendIfL * 1.2, lE);
        sharpLuma = mix(lE, sharpLuma, mask);
    }

    // phase 6: final composite
    float lumaScale   = (lE > 0.0001) ? mix(lE, sharpLuma, clarityStrength) / lE : 1.0;
    vec3 clarityColor = e * lumaScale;

    vec3 rgbRange        = mxRGB - mnRGB;
    float maxChromaRange = max(max(rgbRange.r, rgbRange.g), rgbRange.b);
    float chromaNoise    = (localContrast < 0.3 * hdrNorm) ? max(0.0, maxChromaRange - localContrast) : 0.0;
    float chromaPenalty  = smoothstep(0.05 * hdrNorm, 0.2 * hdrNorm, chromaNoise);
    casDeltaRGB *= (1.0 - chromaPenalty * 0.8);

    vec3 finalColor = clarityColor + casDeltaRGB;

    float overshootScale = isHDR ? 0.5 : 1.0;
    vec3 overshoot =
        min(vec3(0.08 * hdrNorm * overshootScale), max(vec3(0.03 * hdrNorm * overshootScale), rgbRange * 0.15));
    finalColor = clamp(finalColor, mnRGB - overshoot, mxRGB + overshoot);

    // phase 7: shimmer reduction isolation gate
    float avgLuma   = (lB + lD + lF + lH) * 0.25;
    float isolation = abs(lE - avgLuma);

#ifdef VKB_FP16
    float edgeProtection = float(H(1.0) - lcMask.w);
#else
    float edgeProtection = 1.0 - smoothstep(0.15 * hdrNorm, 0.35 * hdrNorm, localContrast);
#endif
    float shimmerMask = smoothstep(0.05 * hdrNorm, 0.15 * hdrNorm, isolation) * (1.0 - texturePenalty) * edgeProtection;

    float finalLuma = getLuma(finalColor);
    if (shimmerMask > 0.0) {
        float clampedLuma  = mix(finalLuma, avgLuma, shimmerMask * 0.5);
        float shimmerScale = clampedLuma / max(finalLuma, 0.0001);
        finalColor *= shimmerScale;
        finalLuma *= shimmerScale;
    }

    // phase 8: unified noise generation for hybrid multi-scale procedural grain
    float noise = 0.0;
    if (enableFilmGrain == 1 || enableDithering == 1) {
        uint fineSeed = uint(gl_FragCoord.x) * 747796405u + uint(gl_FragCoord.y) * 2891336453u
                        + frameData.frameCounter * 2654435761u;

        uint fineHash   = (fineSeed ^ (fineSeed >> 16)) * 0x85ebca6bu;
        fineHash        = (fineHash ^ (fineHash >> 13)) * 0xc2b2ae35u;
        fineHash        = fineHash ^ (fineHash >> 16);
        float fineNoise = (float(fineHash & 0xFFFFu) / 65535.0) * 2.0 - 1.0;

        vec2 coarseCoord = floor(gl_FragCoord.xy * 0.25);
        uint coarseFrame = frameData.frameCounter / 2u;

        uint coarseSeed = uint(coarseCoord.x) * 1013904223u + uint(coarseCoord.y) * 16807u + coarseFrame * 48271u;

        uint coarseHash   = (coarseSeed ^ (coarseSeed >> 16)) * 0x85ebca6bu;
        coarseHash        = (coarseHash ^ (coarseHash >> 13)) * 0xc2b2ae35u;
        coarseHash        = coarseHash ^ (coarseHash >> 16);
        float coarseNoise = (float(coarseHash & 0xFFFFu) / 65535.0) * 2.0 - 1.0;

        noise = (fineNoise * fineGrainWeight) + (coarseNoise * coarseGrainWeight);
    }

    // phase 9: perceptual film grain
    float finalGrainIntensity = 0.0;
    if (enableFilmGrain == 1) {
        float normalizedLuma = isHDR ? finalLuma / max(hdrNorm, 0.0001) : finalLuma;
        float lumaForGrain   = clamp(normalizedLuma * 0.5, 0.0, 1.0);
        float hvsLumaWeight  = 4.0 * lumaForGrain * (1.0 - lumaForGrain);

        float baseFloor    = 0.15;
        float textureBoost = smoothstep(0.02 * hdrNorm, 0.12 * hdrNorm, localContrast) * 0.85;
        float spatialGrain = baseFloor + textureBoost;

        float edgeFade = 1.0 - smoothstep(0.2 * hdrNorm, 0.5 * hdrNorm, localContrast);

        float clarityDelta        = abs(sharpLuma - lE);
        float casDelta            = length(casDeltaRGB);
        float sharpeningIntensity = max(clarityDelta, casDelta);
        float sharpeningFade      = 1.0 - smoothstep(0.2 * hdrNorm, 0.8 * hdrNorm, sharpeningIntensity);

        float perceptualMask = hvsLumaWeight * spatialGrain * edgeFade * sharpeningFade;
        float finalMask      = max(perceptualMask, filmGrainMinimum * hvsLumaWeight);

        float grain = noise * finalMask * filmGrainStrength * 0.06 * min(hdrNorm, 1.0);
        finalColor += vec3(grain);
        finalGrainIntensity = abs(grain);
    }

    // phase 10: dithering that complements grain
    if (enableDithering == 1) {
        float ditherScale = isHDR ? 0.15 : 1.0;
        if (enableFilmGrain == 1) {
            float grainAmplitude  = finalGrainIntensity;
            float ditherThreshold = 0.003 * min(hdrNorm, 1.0);
            float ditherStrength  = clamp((ditherThreshold - grainAmplitude) / ditherThreshold, 0.0, 1.0);
            finalColor += noise * 0.0019607843 * min(hdrNorm, 1.0) * ditherScale * ditherStrength;
        } else {
            finalColor += noise * 0.0019607843 * min(hdrNorm, 1.0) * ditherScale;
        }
    }

    // Encode back to target color space. Lower bound clamped, upper bound left to hardware/AutoHDR.
    vec3 encodedColor = encodeFromSpatial(finalColor);
    vec3 outColor     = max(encodedColor, 0.0);
    fragColor         = vec4(outColor, centerColor.a);
}

//##############P##############
//##############P##############
//#############################
//#############################
//#############################
//#############################
//#############################
//#############################
//#############################
//#############################
//##############P##############
//##############P##############
//#############################
//##############C##############
//PP########PP#C0C#PP########PP
//##############C##############
//#############################
//##############P##############
//##############P##############
//#############################
//#############################
//#############################
//#############################
//#############################
//#############################
//#############################
//#############################
//##############P##############
//##############P##############

#include "hdr_output_end.h"
