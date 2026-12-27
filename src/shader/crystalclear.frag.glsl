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
//
// The parts from CAS and FXAA keep their own licenses, see below.

#version 450
#extension GL_GOOGLE_include_directive : enable
#include "color_space.h"
#include "precision16.h"
#include "filter_math.h"

// ===============================================================================
// crystalclear: All-in-one spatial filter combining bilateral macro-contrast,
// CAS micro-sharpening, FXAA anti-aliasing, film grain, and artifact guards.
// Single pass, reuses fetches across stages for peak performance.
// Intelligently masks effects & amplifies best of both worlds instead of artifacts.
// Combat TAA blur & artifacts, enhanced image quality with heuristics.
// ===============================================================================
//
// Portions derived from AMD FidelityFX CAS:
// Copyright (c) 2017-2019 Advanced Micro Devices, Inc. All rights reserved.
// Permission is hereby granted, free of charge, to any person obtaining a copy
// of this software and associated documentation files (the "Software"), to deal
// in the Software without restriction, including without limitation the rights
// to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
// copies of the Software, and to permit persons to whom the Software is
// furnished to do so, subject to the following conditions:
// The above copyright notice and this permission notice shall be included in
// all copies or substantial portions of the Software.
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
// IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
// FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
// AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
// LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
// OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
// THE SOFTWARE.
//
// Portions derived from FXAA 3.11:
// Copyright (c) 2010, 2011 NVIDIA Corporation. All rights reserved.
// Copyright (c) 2010, 2011 Timothy Lottes. All rights reserved.
// Redistribution and use in source and binary forms, with or without
// modification, are permitted provided that the following conditions are met:
// 1. Redistributions of source code must retain the above copyright notice,
//    this list of conditions and the following disclaimer.
// 2. Redistributions in binary form must reproduce the above copyright notice,
//    this list of conditions and the following disclaimer in the documentation
//    and/or other materials provided with the distribution.
// 3. Neither the name of the NVIDIA Corporation nor the names of its
//    contributors may be used to endorse or promote products derived from this
//    software without specific prior written permission.
// THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
// AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
// IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
// ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE
// LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
// CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
// SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
// INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
// CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
// ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
// POSSIBILITY OF SUCH DAMAGE.
//
// Bilateral sharpening inspired by ReShade's Clarity shader.
// ===============================================================================
// The finetuned sharpen filters effectively counteract TAA blur without the eye-straining artifacts. We mask or filter out the worst artifacts.
// Single pass, absolute peak performance we re-use the same fetches and calculations whenever possible, saving about 50% frametime delay as opposed to running these as seperate shaders back-to-back.
// They are also aware of each other and are adjusted to complement each other.
// A clarity-inspired bilateral sharpen, CAS, FXAA, dithering and filmgrain to add subtle, non-distracting "detail"
// We effectively increase macro-contrast (bilateral sharpen), micro detail (CAS), reduce aliasing/shimmering (FXAA + extras) and a natural texture (subtle film grain)
// Note that FXAA is disabled by default and you should use SMAA/CMAA where possible. It's a great alternative for extra FPS as it re-uses CAS' pixel fetches.
//
// HDR:'hdrNorm' is the local adaptation luminance (SDR=1.0). Used for values above SDR white instead of collapsing to zero.
// It only suits contrasts between neighbors: a pixel divided by its own luminance is always about 1. Everything that depends on
// how bright a pixel is (grading, Blend If) uses toGrade, where 1.0 is a fixed white.
// Guard: 'guardStrength' is a master multiplier (0-1) for all protective masks.
// At 0, guards are bypassed, more artifacts. At 1, no artifacting but minor effect (Only sharpen if 100% certain no artifacting.)
// Individual knobs (bandPassWidth, extremeProtection, shimmerReduction) give targeted control.

layout(set = 0, binding = 0) uniform sampler2D img;

layout(constant_id = 2) const float clarityStrength           = 5.0;
layout(constant_id = 3) const int blendMode                   = 5;
layout(constant_id = 4) const int blendIfDark                 = 8;
layout(constant_id = 5) const int blendIfLight                = 248;
layout(constant_id = 6) const float casSharpness              = 1.0;
layout(constant_id = 7) const float casStrength               = 3.0;
layout(constant_id = 8) const float edgeThreshLow             = 0.04;
layout(constant_id = 9) const float edgeThreshHigh            = 0.325;
layout(constant_id = 10) const int enableDithering            = 1;
layout(constant_id = 11) const int enableAA                   = 0;
layout(constant_id = 12) const int enableRGBEdgeDetection     = 1;
layout(constant_id = 13) const float fxaaEdgeThreshold        = 0.05;
layout(constant_id = 14) const float fxaaSubpixAmount         = 1.0;
layout(constant_id = 15) const float fxaaSearchScale          = 1.0;
layout(constant_id = 16) const float fxaaHardEdgeThreshold    = 0.08;
layout(constant_id = 17) const float clarityTextureProtection = 0.35;
layout(constant_id = 18) const float fxaaEdgeThresholdMin     = 0.0312;
layout(constant_id = 19) const int fxaaOnlyMode               = 0;
layout(constant_id = 20) const int enableDebugAA              = 0;
layout(constant_id = 21) const int enableDebugCAS             = 0;
layout(constant_id = 22) const int enableDebugClarity         = 0;
layout(constant_id = 23) const int enableFilmGrain            = 0;
layout(constant_id = 24) const float filmGrainStrength        = 1.0;
layout(constant_id = 25) const float filmGrainMinimum         = 0.0;
layout(constant_id = 26) const int enableDebugGrain           = 0;
layout(constant_id = 27) const float fineGrainWeight          = 0.4;
layout(constant_id = 28) const float coarseGrainWeight        = 0.8;
layout(constant_id = 30) const float guardStrength            = 0.5;
layout(constant_id = 31) const float bandPassWidth            = 1.105;
layout(constant_id = 32) const float extremeProtection        = 0.4;
layout(constant_id = 33) const float shimmerReduction         = 0.4;
layout(constant_id = 34) const float vibrance                 = 0.3; // -1.0 to 1.0
layout(constant_id = 35) const int enableDeband               = 0;
layout(constant_id = 36) const float debandStrength           = 0.5;
layout(constant_id = 37) const float toneCurve                = 0.0; // filmic highlight rolloff, 0.0 = off
layout(constant_id = 38) const int enableChromaSmooth         = 1;
layout(constant_id = 39) const float chromaSmoothStrength     = 0.4;
layout(constant_id = 40) const float specularDesat            = 0.0; // 0.0 = off, 0.4 = subtle, 1.0 = max
layout(constant_id = 41) const float localContrastStrength    = 2.0; // Clarity local contrast knob
layout(constant_id = 42) const int enableDespeckle            = 1;
layout(constant_id = 43) const float despeckleThreshold       = 0.15;
layout(constant_id = 44) const int enableFringeFix            = 0;
layout(constant_id = 45) const float fringeStrength           = 0.4;
layout(constant_id = 46) const float saturation               = 0.0; // -1.0 (grayscale) to 1.0 (double), 0.0 = off
layout(constant_id = 47) const int enableCDL                  = 0;
layout(constant_id = 48) const float cdlSlopeR                = 1.0;
layout(constant_id = 49) const float cdlSlopeG                = 1.0;
layout(constant_id = 50) const float cdlSlopeB                = 1.0;
layout(constant_id = 51) const float cdlOffsetR               = 0.0;
layout(constant_id = 52) const float cdlOffsetG               = 0.0;
layout(constant_id = 53) const float cdlOffsetB               = 0.0;
layout(constant_id = 54) const float cdlPowerR                = 1.0;
layout(constant_id = 55) const float cdlPowerG                = 1.0;
layout(constant_id = 56) const float cdlPowerB                = 1.0;
layout(constant_id = 57) const int enableSplitTone            = 0;
layout(constant_id = 58) const float stShadowR                = 0.0;
layout(constant_id = 59) const float stShadowG                = 0.5;
layout(constant_id = 60) const float stShadowB                = 0.5;
layout(constant_id = 61) const float stHighR                  = 0.5;
layout(constant_id = 62) const float stHighG                  = 0.3;
layout(constant_id = 63) const float stHighB                  = 0.0;
layout(constant_id = 64) const float splitToneStrength        = 0.0;
layout(constant_id = 65) const float temperature = 0.0; // -1.0 (cool/blue) to 1.0 (warm/amber), 0 = neutral
layout(constant_id = 66) const float tint        = 0.0; // -1.0 (magenta) to 1.0 (green), 0 = neutral
layout(constant_id = 67) const float gammaAdjust = 0.0; // -0.9 to 0.9, 0 = off
layout(constant_id = 68) const float blackLift   = 0.0; // 0.0 to 0.5, raises black floor (faded film)
layout(constant_id = 69) const float whiteClip   = 0.0; // 0.0 to 0.5, lowers white ceiling
layout(constant_id = 70) const
    int enableCheckerboardFix = 0; // removes checker board transparency effect used for camera obstruction
layout(constant_id = 71) const float checkerboardStrength = 0.5;
layout(constant_id = 72) const int qualityLevel           = 1;   // 0=Perfect, 1=Ultra, 2=High, 3=Medium, 4=iGPU
layout(constant_id = 73) const int enableBC1Fix           = 1;   // BC1/DXT1 green/magenta artifact suppression
layout(constant_id = 74) const float bc1FixStrength       = 0.3; // 0.0 = off, 1.0 = maximum correction
layout(constant_id = 75) const float exposure             = 0.0; // -2.0 to 2.0 stops
layout(constant_id = 76) const float brightness           = 0.0; // -0.5 to 0.5 additive lift
layout(constant_id = 77) const float contrast             = 0.2; // -1.0 to 1.0 linear scale
layout(constant_id = 78) const float step1_x              = 0.0;
layout(constant_id = 79) const float step1_y              = 0.0;
layout(constant_id = 80) const float step2_x              = 0.0;
layout(constant_id = 81) const float step2_y              = 0.0;
layout(constant_id = 82) const float pixelSize_x          = 0.0;
layout(constant_id = 83) const float pixelSize_y          = 0.0;

// uniform buffer object (UBO) for per-frame temporal data
layout(set = 0, binding = 1) uniform FrameData
{
    uint frameCounter;
}
frameData;

layout(location = 0) in vec2 textureCoord;
layout(location = 0) out vec4 fragColor;

#include "hdr_output_begin.h"

// perceptual green heavy luma for edge detection, sharpening masks, and FXAA.
float getLuma(vec3 rgb)
{
    return dot(rgb, getClarityLumaCoeffs(colorSpaceMode));
}

float getNeutralLuma(vec3 rgb)
{
    return (rgb.r + rgb.g + rgb.b) * 0.33333333;
}

// invThreshRange = 1.0 / (threshHigh - threshLow), precomputed once per pixel to avoid 16 divisions inside smoothstep. Manual smoothstep expansion.
// Half safe: d is computed by a float subtraction first (no cancellation in half), the rest are weights in [0, 1].
hvec4 bilateralDiff4(hvec4 d, hfloat threshLow, hfloat invThreshRange)
{
    hvec4 t = clamp(abs(d) * invThreshRange - threshLow * invThreshRange, H(0.0), H(1.0));
    return d * (H(1.0) - t * t * (H(3.0) - H(2.0) * t));
}

// smoothRamp for four values in half precision.
hvec4 smoothRamp4(float edge0, float edge1, hvec4 x)
{
    float scale = 1.0 / (edge1 - edge0);
    hvec4 t     = clamp(x * hfloat(scale) - hfloat(edge0 * scale), H(0.0), H(1.0));
    return t * t * (H(3.0) - H(2.0) * t);
}

// Grading space: gamma values with 1.0 = white, like SDR ones, so that the controls mean the same in HDR. There, highlights
// are above 1. White is 203 nits (BT.2408), linear values are in units of 100 nits, or 80 in the linear formats.
float gradeWhite()
{
    return 2.03 / linearFormatScale(colorSpaceMode);
}
float toGrade(float c)
{
    return (isHDR) ? pow(max(c, 0.0) / gradeWhite(), 1.0 / 2.2) : c;
}
vec3 toGrade(vec3 c)
{
    return (isHDR) ? pow(max(c, vec3(0.0)) / gradeWhite(), vec3(1.0 / 2.2)) : c;
}
float fromGrade(float c)
{
    return (isHDR) ? pow(max(c, 0.0), 2.2) * gradeWhite() : c;
}
vec3 fromGrade(vec3 c)
{
    return (isHDR) ? pow(max(c, vec3(0.0)), vec3(2.2)) * gradeWhite() : c;
}

// Soft light as in the W3C recommendation "Compositing and Blending Level 1"
float softLight(float base, float blend)
{
    if (blend <= 0.5) return base - (1.0 - 2.0 * blend) * base * (1.0 - base);
    float lifted = (base <= 0.25) ? ((16.0 * base - 12.0) * base + 4.0) * base : sqrt(base);
    return base + (2.0 * blend - 1.0) * (lifted - base);
}

// HDR: 'norm' is the adaptation factor (hdrNorm). Mode 5 (Linear Light) is additive, self-normalizing via the downstream luma ratio, so it stays on raw values.
// The other modes need their 0, 0.5 and 1.0 reference points, so HDR evaluates them in the grading space. Highlights above white
// have no such points and use mode 5.
float applyBlendMode(float luma, float sharp, float norm)
{
    float additive = luma + (sharp - 0.5) * norm;
    if (blendMode == 5) return additive;

    float nl = toGrade(luma);
    if (isHDR && nl > 1.0) return additive;
    float r;
    if (blendMode == 0)
        r = softLight(nl, sharp);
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
    return fromGrade(r);
}

// Hue preserving chroma rescale: shifts all channels so the min channel lands at (maxC - newChroma),
// preserving relative chroma ratios. Shared by vibrance/saturation and specular desat.
vec3 rescaleChroma(vec3 color, float minC, float maxC, float newChroma, float oldChroma)
{
    vec3 chroma = color - minC;
    chroma *= newChroma / max(oldChroma, 0.0001);
    return chroma + (maxC - newChroma);
}

void main()
{
    vec4 centerColor = textureLod(img, textureCoord, 0.0);
    vec3 e           = decodeToSpatial(centerColor.rgb);
    float lE         = getLuma(e);

    // Black needs no filtering, unless something lifts it or FXAA smooths an edge next to it.
    bool processBlack =
        enableAA == 1 || blackLift > 0.0 || brightness > 0.0 || enableCDL == 1 || enableSplitTone == 1;
    if (lE <= 0.0001 && !processBlack) {
        fragColor = centerColor;
        return;
    }

    // HDR adaptation luminance: reference level for relative threshold scaling. SDR -> 1.0 (no-op). HDR -> tracks local luminance.
    // Floor avoids division blowup in shadows; ceiling avoids absurd thresholds in extreme highlights.
    float hdrNorm       = (isHDR) ? clamp(lE, 0.18, 16.0) : 1.0;
    float hdrNormCapped = min(hdrNorm, 1.0); // SDR=1.0, HDR=caps at SDR white
    // One reciprocal per pixel: HDR thresholds compare normalized values (x / hdrNorm against constant edges)
    // instead of scaling each edge pair, which turns every smoothstep and division into a multiply. SDR folds to 1.
    float invHdrNorm = (isHDR) ? 1.0 / hdrNorm : 1.0;

    // phase 1: shared 3x3 grid fetch
    Taps3x3 taps = getTaps3x3(textureCoord);

    vec3 a = decodeToSpatial(textureLod(img, vec2(taps.x.x, taps.y.x), 0.0).rgb);
    vec3 b = decodeToSpatial(textureLod(img, vec2(taps.x.y, taps.y.x), 0.0).rgb);
    vec3 c = decodeToSpatial(textureLod(img, vec2(taps.x.z, taps.y.x), 0.0).rgb);
    vec3 d = decodeToSpatial(textureLod(img, vec2(taps.x.x, taps.y.y), 0.0).rgb);
    vec3 f = decodeToSpatial(textureLod(img, vec2(taps.x.z, taps.y.y), 0.0).rgb);
    vec3 g = decodeToSpatial(textureLod(img, vec2(taps.x.x, taps.y.z), 0.0).rgb);
    vec3 h = decodeToSpatial(textureLod(img, vec2(taps.x.y, taps.y.z), 0.0).rgb);
    vec3 i = decodeToSpatial(textureLod(img, vec2(taps.x.z, taps.y.z), 0.0).rgb);

    float lA = getLuma(a);
    float lB = getLuma(b);
    float lC = getLuma(c);
    float lD = getLuma(d);
    float lF = getLuma(f);
    float lG = getLuma(g);
    float lH = getLuma(h);
    float lI = getLuma(i);

    vec3 eCenter = e;

    vec3 sumBHrgb = b + h;
    vec3 sumDFrgb = d + f;
    // Early, so the four neighbors do not stay live. Later it costs 8 VGPRs in exact PQ and HLG.
    vec3 crossAvgRGB = (sumBHrgb + sumDFrgb) * 0.25;

    // Pair sums shared by the averages, the edge detection and the Sobel gradient.
    float sumBH = lB + lH;
    float sumDF = lD + lF;
    float sumAC = lA + lC;
    float sumGI = lG + lI;
    float sumAG = lA + lG;
    float sumCI = lC + lI;
    float crossAvg = (sumBH + sumDF) * 0.25;
    // Luma is linear, so getLuma of the diagonal average equals the average of the diagonal lumas.
    float diagLumaSum = sumAC + sumGI;
    float sobelRawX = (sumCI + 2.0 * lF) - (sumAG + 2.0 * lD);
    float sobelRawY = (sumGI + 2.0 * lH) - (sumAC + 2.0 * lB);
    float gradRawSq = sobelRawX * sobelRawX + sobelRawY * sobelRawY;

    // phase 1.1: min/max, local contrast, band-pass, macro edge choke mask
    vec3 mnRGB     = min5(d, e, f, b, h);
    vec3 mnRGB2    = min5(mnRGB, a, g, c, i);
    vec3 trueMnRGB = mnRGB2;
    mnRGB += mnRGB2;
    vec3 mxRGB     = max5(d, e, f, b, h);
    vec3 mxRGB2    = max5(mxRGB, a, g, c, i);
    vec3 trueMxRGB = mxRGB2;
    mxRGB += mxRGB2;
    // Luma is linear, so this equals getLuma(trueMxRGB - trueMnRGB). The per channel range is only formed late
    // (chroma penalty, overshoot) from the min/max that stay live anyway, instead of keeping a third vec3 live.
    float localMinLuma  = getLuma(trueMnRGB);
    float localContrast = getLuma(trueMxRGB) - localMinLuma;
    float lcN           = localContrast * invHdrNorm;
    float lowFreqFade   = smoothRamp(0.013, 0.013 + 0.052, lcN);
    float bandPassMask  = lowFreqFade;

    // SDR input is UNORM (float formats resolve to scRGB in getColorSpaceMode), so localContrast <= 1. With
    // bandPassWidth >= 1 the high frequency fade and the extreme contrast fade are then constant 1. Spec constant
    // conditions, so the dead code is removed at pipeline creation.
    if (isHDR || bandPassWidth < 1.0) {
        bandPassMask *= 1.0 - smoothRamp(bandPassWidth, bandPassWidth + 1.50, lcN);
    }
    if (isHDR) {
        bandPassMask *= 1.0 - smoothRamp(3.0, 5.0, lcN);
    }

    // phase 1.2: full edge detection, edge mask, and micro texture mask
    float crossMaxSM    = max(lH, lE);
    float crossMinSM    = min(lH, lE);
    float crossMaxESM   = max(lF, crossMaxSM);
    float crossMinESM   = min(lF, crossMinSM);
    float crossMaxWN    = max(lB, lD);
    float crossMinWN    = min(lB, lD);
    float crossRangeMax = max(crossMaxWN, crossMaxESM);
    float crossRange    = 0.0;

    if (enableAA == 1) {
        float crossRangeMin = min(crossMinWN, crossMinESM);
        crossRange          = crossRangeMax - crossRangeMin;
    }

    float fxaaThreshMin   = max(fxaaEdgeThresholdMin, 0.0001) * hdrNorm; // above 0 also for black, see rcpRange
    float rangeMaxClamped = max(fxaaThreshMin, crossRangeMax * fxaaEdgeThreshold);
    bool earlyExit        = crossRange < rangeMaxClamped;
    float lumaEdgeD1      = abs(lA + lI - 2.0 * lE);
    float lumaEdgeD2      = abs(lC + lG - 2.0 * lE);
    float pureLumaEdgeH   = abs(sumBH - 2.0 * lE);
    float pureLumaEdgeV   = abs(sumDF - 2.0 * lE);
    float lumaDiagRatio   = min(pureLumaEdgeH, pureLumaEdgeV) / max(max(pureLumaEdgeH, pureLumaEdgeV), 0.0001);
    float edgeHorz2       = (-2.0 * lF) + sumCI;
    float edgeVert2       = (-2.0 * lB) + sumAC;
    float edgeHorz3       = (-2.0 * lD) + sumAG;
    float edgeVert3       = (-2.0 * lH) + sumGI;
    float edgeHorz4       = pureLumaEdgeH * 2.0 + abs(edgeHorz2);
    float edgeVert4       = pureLumaEdgeV * 2.0 + abs(edgeVert2);
    float edgeH           = abs(edgeHorz3) + edgeHorz4;
    float edgeV           = abs(edgeVert3) + edgeVert4;
    // Per channel edge disagreement for the fringe fix (phase 1.8). Reduced here so the two RGB edge vectors
    // do not stay live through the source corrections.
    float fringeRange     = 0.0;
    if ((enableRGBEdgeDetection == 1 || enableFringeFix == 1) && qualityLevel == 0) {
        vec3 edgeH_rgb  = abs(sumBHrgb - 2.0 * e);
        vec3 edgeV_rgb  = abs(sumDFrgb - 2.0 * e);
        float edgeHmax  = max(edgeH_rgb.r, max(edgeH_rgb.g, edgeH_rgb.b));
        float edgeVmax  = max(edgeV_rgb.r, max(edgeV_rgb.g, edgeV_rgb.b));
        // On top of the luma edge, in its scale: a straight edge counts four times there. Grey edges give the same value as at the
        // other quality levels, colored ones more.
        edgeH += 4.0 * max(edgeHmax - pureLumaEdgeH, 0.0);
        edgeV += 4.0 * max(edgeVmax - pureLumaEdgeV, 0.0);
        float hMin      = min(edgeH_rgb.r, min(edgeH_rgb.g, edgeH_rgb.b));
        float vMin      = min(edgeV_rgb.r, min(edgeV_rgb.g, edgeV_rgb.b));
        fringeRange     = max(edgeHmax - hMin, edgeVmax - vMin);
        vec3 edgeD1_rgb = abs(a + i - 2.0 * e);
        vec3 edgeD2_rgb = abs(c + g - 2.0 * e);
        lumaEdgeD1      = max(edgeD1_rgb.r, max(edgeD1_rgb.g, edgeD1_rgb.b));
        lumaEdgeD2      = max(edgeD2_rgb.r, max(edgeD2_rgb.g, edgeD2_rgb.b));
    }
    float maxOrthoEdge      = max(edgeH, edgeV);
    float maxDiag           = max(lumaEdgeD1, lumaEdgeD2);
    float maxCombinedEdge   = max(maxOrthoEdge, maxDiag);
    // rangeMaxClamped >= fxaaThreshMin > 0, so the reciprocal is safe.
    // Shared with the film grain edgeFade. Equivalent to 1 - smoothstep(r, 4r, maxCombinedEdge).
    float rcpRange          = 1.0 / rangeMaxClamped;
    float edgeMaskT         = clamp((maxCombinedEdge * rcpRange - 1.0) * (1.0 / 3.0), 0.0, 1.0);
    float edgeMask          = 1.0 - edgeMaskT * edgeMaskT * (3.0 - 2.0 * edgeMaskT);
    float isDiagonalEdge    = smoothRamp(0.6, 0.85, lumaDiagRatio);
    float edgeTotal         = edgeH + edgeV;
    float totalEdgeEnergy   = edgeTotal + lumaEdgeD1 + lumaEdgeD2;
    float directionalPurity = maxCombinedEdge * (1.0 / max(totalEdgeEnergy, 0.0001));
    float effectivePurity   = max(directionalPurity, isDiagonalEdge);
    float microTextureMask  = smoothRamp(0.25, 0.55, effectivePurity);
    bool isEdge             = !earlyExit && (maxCombinedEdge > (fxaaEdgeThreshold * 0.5 * hdrNorm));

    // phase 1.3: local saturation from source center pixel
    float localSaturation = 0.0;
    if (qualityLevel <= 3) {
        localSaturation = max(max(e.r, e.g), e.b) - min(min(e.r, e.g), e.b);
    }

    // phase 1.4: shared values for source corrections
    float maxNeighborLuma = max(max(lB, lH), max(lD, lF));

    // Precomputed for all guard masks: mix(1.0, X, guardStrength) == invGuard + guardStrength * X
    float invGuard = 1.0 - guardStrength;

    if ((enableDespeckle == 1 || enableCheckerboardFix == 1) && qualityLevel <= 2) {
        float minNeighborLuma = min(min(lB, lH), min(lD, lF));
        float neighborSpread  = maxNeighborLuma - minNeighborLuma;

        // Checkerboard transparency correction (structured alternating pattern)
        if (enableCheckerboardFix == 1) {
            float isolation    = abs(lE - crossAvg);
            float crossUniform = 1.0 - smoothRamp(0.04, 0.15, neighborSpread * invHdrNorm);

            float diagAgree     = 1.0 - smoothRamp(0.03, 0.12, abs(lE - diagLumaSum * 0.25) * invHdrNorm);
            float crossMismatch = smoothRamp(0.04, 0.15, isolation * invHdrNorm);

            float checkerMask = diagAgree * crossMismatch * crossUniform;
            float checkerMix  = checkerMask * checkerboardStrength;
            e                 = mix(e, crossAvgRGB, checkerMix);
            lE                = mix(lE, crossAvg, checkerMix); // getLuma(crossAvgRGB) == crossAvg
        }

        // Impulse noise despeckle (random isolated outliers)
        if (enableDespeckle == 1) {
            float isolation     = abs(lE - crossAvg); // recomputed if checkerboard modified lE
            float neighborAgree = 1.0 - smoothRamp(0.05, 0.2, neighborSpread * invHdrNorm);
            // Plain smoothstep: at threshold 0 both edges are equal, which smoothRamp cannot handle.
            float outlierMask =
                smoothstep(despeckleThreshold, despeckleThreshold * 2.5, isolation * invHdrNorm) * neighborAgree;
            float targetLuma = mix(lE, crossAvg, outlierMask);
            e                = e * (targetLuma / max(lE, 0.0001));
            lE               = targetLuma;
        }
    }

    // Shared BC1/DXT1 4x4 block boundary proximity (reused by chroma smooth boost and local contrast suppression).
    float blockEdge = 0.0;
    if (enableBC1Fix == 1 && qualityLevel <= 2) {
        // BC1 blocks are always 4x4 aligned to gl_FragCoord, artifact corrections are strongest at block edges.
        // gl_FragCoord is the center of the pixel, so this gives 0 to 3.
        vec2 blockPos = mod(gl_FragCoord.xy - 0.5, 4.0);
        blockEdge =
            1.0 - smoothRamp(0.0, 1.5, min(min(blockPos.x, 3.0 - blockPos.x), min(blockPos.y, 3.0 - blockPos.y)));
    }

    // phase 1.6: BC1/DXT1 green/magenta bias correction on the source. BC1 encodes green with 6 bits vs 5 bits for R/B.
    // creating green/magenta bias in low-saturation regions. Gated by saturation + neighbor agreement to avoid touching intentional green content.
    // Detects artifacts by measuring green bias disagreement between center and neighbors as BC1 artifacts cause inconsistent bias within 4x4 block
    if (enableBC1Fix == 1 && qualityLevel <= 2) {
        if (localSaturation < 0.08 * hdrNorm) {
            float bc1SatGate = 1.0 - smoothRamp(0.02, 0.08, localSaturation * invHdrNorm);

            // Bias disagreement: BC1 artifacts cause the center pixel's green bias to
            // differ from its neighbors. Intentional color has uniform bias across the area.
            float centerBias      = e.g - (e.r + e.b) * 0.5;
            float neighborBias    = crossAvgRGB.g - (crossAvgRGB.r + crossAvgRGB.b) * 0.5;
            float biasDiff        = abs(centerBias - neighborBias);
            float bc1ArtifactMask = smoothRamp(0.003, 0.015, biasDiff * invHdrNorm);

            float correction = clamp(centerBias, -bc1FixStrength * 0.03 * hdrNorm, bc1FixStrength * 0.03 * hdrNorm);
            e.g -= correction * bc1SatGate * bc1ArtifactMask * guardStrength;
            // Only recompute lE here if Chroma Smooth won't do it downstream.
            if (enableChromaSmooth == 0) {
                lE = getLuma(e);
            }
        }
    }

    // phase 1.7: Edge-Aware Chroma Smoothing on source (color denoise).
    // Kills TAA/compression color noise BEFORE sharpening amplifies it.
    if (enableChromaSmooth == 1) {
        float cross_luma   = getNeutralLuma(crossAvgRGB);
        float center_luma  = getNeutralLuma(e);
        float flatMask     = 1.0 - smoothRamp(0.05, 0.25, lcN);
        float smoothAmount = flatMask * edgeMask * chromaSmoothStrength;
        // Chroma discontinuities are sharpest at BC1 block boundaries, so boost chroma smoothing there.
        if (enableBC1Fix == 1 && qualityLevel <= 2) {
            smoothAmount *= mix(1.0, 1.2, blockEdge * bc1FixStrength);
        }
        e  = mix(e, crossAvgRGB + vec3(center_luma - cross_luma), smoothAmount);
        lE = getLuma(e);
    }

    // phase 1.8: Chromatic Aberration (fringe) correction on source.
    // Detects per-channel edge disagreement and desaturates fringing zones BEFORE
    // sharpening amplifies them.
    if (enableFringeFix == 1 && qualityLevel == 0) {
        float fringe  = fringeRange;
        float satGate = 1.0 - smoothRamp(0.15, 0.4, localSaturation * invHdrNorm);
        float fringeMask =
            smoothRamp(0.1, 0.3, fringe * invHdrNorm) * fringeStrength * bandPassMask * satGate * edgeMask;
        float lumaHere = getNeutralLuma(e);
        e              = mix(e, vec3(lumaHere), fringeMask);
        lE             = getLuma(e);
    }

    // phase 1.9: Shimmer reduction on source (stabilizes isolated pixels).
    // Removes isolated flicker pixels BEFORE sharpening amplifies them.
    if (qualityLevel <= 3 && shimmerReduction > 0.0) {
        float isolation    = abs(lE - crossAvg);
        float shimmerChoke = 1.0 - smoothRamp(0.2, 0.4, lcN);
        float shimmerMask  = smoothRamp(0.08, 0.2, isolation * invHdrNorm) * microTextureMask * edgeMask * shimmerChoke
                             * shimmerReduction;
        if (shimmerMask > 0.0) {
            float clampedLuma  = mix(lE, crossAvg, shimmerMask * 0.5);
            float shimmerScale = clampedLuma / max(lE, 0.0001);
            e *= shimmerScale;
            lE = clampedLuma;
        }
    }

    // phase 2: clarity wide fetches for latency hiding
    float h1_raw = getLuma(decodeToSpatial(textureLod(img, textureCoord + vec2(step1_x, 0.0), 0.0).rgb));
    float h2_raw = getLuma(decodeToSpatial(textureLod(img, textureCoord - vec2(step1_x, 0.0), 0.0).rgb));
    float v1_raw = getLuma(decodeToSpatial(textureLod(img, textureCoord + vec2(0.0, step1_y), 0.0).rgb));
    float v2_raw = getLuma(decodeToSpatial(textureLod(img, textureCoord - vec2(0.0, step1_y), 0.0).rgb));
    float h3_raw = 0.0;
    float h4_raw = 0.0;
    float v3_raw = 0.0;
    float v4_raw = 0.0;
    if (qualityLevel <= 1) {
        h3_raw = getLuma(decodeToSpatial(textureLod(img, textureCoord + vec2(step2_x, 0.0), 0.0).rgb));
        h4_raw = getLuma(decodeToSpatial(textureLod(img, textureCoord - vec2(step2_x, 0.0), 0.0).rgb));
        v3_raw = getLuma(decodeToSpatial(textureLod(img, textureCoord + vec2(0.0, step2_y), 0.0).rgb));
        v4_raw = getLuma(decodeToSpatial(textureLod(img, textureCoord - vec2(0.0, step2_y), 0.0).rgb));
    }

    // phase 3: CAS math
    vec3 ampRGB;
    if (isHDR) {
        ampRGB = clamp(mnRGB / max(mxRGB, 0.0001), 0.0, 1.0);
    } else {
        ampRGB = clamp(min(mnRGB, 2.0 - mxRGB) / max(mxRGB, 0.0001), 0.0, 1.0);
    }
    float peak       = 8.0 - 3.0 * casSharpness;
    vec3 invAmp      = inversesqrt(max(ampRGB, 0.0625)); // at most 4
    vec3 P           = invAmp * peak;
    // 4 * (e - (b + d + f + h) / 4) == 4e - (b + d + f + h): reuses crossAvgRGB instead of a second neighbor sum.
    vec3 casDeltaRGB = 4.0 * (e - crossAvgRGB) / (P - 4.0);

    // lE is final from here on. One reciprocal shared by the oiliness and silhouette gates.
    float rcpLE = 1.0 / max(lE, 0.0001);

    // Phase 3.5: directional coherence gate to suppress amplification of compression artifacts (DCT ringing, oiliness etc.)
    float oilinessGate = 1.0;
    if (qualityLevel <= 2) {
        // SDR: 1 / max(lE, 0.01) == min(1 / max(lE, 0.0001), 100). HDR keeps its own clamp, which depends on hdrNorm.
        float invCenterLuma   = (isHDR) ? 1.0 / max(lE, 0.01 * hdrNorm) : min(rcpLE, 100.0);
        float gradMagSq       = gradRawSq * (invCenterLuma * invCenterLuma);
        float edgeThresholdSq = 0.04;
        float isDirectional   = smoothRamp(edgeThresholdSq, edgeThresholdSq * 4.0, gradMagSq);
        oilinessGate          = invGuard + guardStrength * isDirectional;
    }

    // phase 5: FXAA Preset 39 and some extras.
    vec3 aaColor        = e;
    float lumaAA        = lE;
    float neutralLumaAA = getNeutralLuma(e);
    if (isEdge && enableAA == 1) {
        bool isHorizontal = edgeH > edgeV;

        float subpixNSWE     = crossAvg * 4.0;
        float subpixNWSWNESE = diagLumaSum;
        float subpixA        = subpixNSWE * 2.0 + subpixNWSWNESE;
        float subpixB        = subpixA * 0.08333333 - lE;
        float subpixRcpRange = 1.0 / max(crossRange, 0.0001);
        float subpixC        = clamp(abs(subpixB) * subpixRcpRange, 0.0, 1.0);
        float subpixD        = (-2.0 * subpixC) + 3.0;
        float subpixE        = subpixC * subpixC;
        float subpixF        = subpixD * subpixE;
        float subpixG        = subpixF * subpixF;
        float subpixH        = subpixG * fxaaSubpixAmount;

        float lengthSign = 1.0;
        float lumaN_fxaa = isHorizontal ? lB : lD;
        float lumaS_fxaa = isHorizontal ? lH : lF;
        float gradientN  = lumaN_fxaa - lE;
        float gradientS  = lumaS_fxaa - lE;
        bool pairN       = abs(gradientN) >= abs(gradientS);

        if (pairN) lengthSign = -1.0;

        float lumaNN         = (pairN ? lumaN_fxaa : lumaS_fxaa) + lE;
        float gradient       = max(abs(gradientN), abs(gradientS));
        float gradientScaled = gradient * 0.25;
        float lumaMM         = lE - lumaNN * 0.5;
        bool lumaMLTZero     = lumaMM < 0.0;

        vec2 posM  = textureCoord;
        vec2 posB  = posM;
        vec2 offNP = isHorizontal ? vec2(pixelSize_x * fxaaSearchScale, 0.0) : vec2(0.0, pixelSize_y * fxaaSearchScale);

        if (isHorizontal)
            posB.y += lengthSign * 0.5 * pixelSize_y;
        else
            posB.x += lengthSign * 0.5 * pixelSize_x;

        vec2 posN = posB - offNP * 1.0;
        vec2 posP = posB + offNP * 1.0;

        float halfLumaNN = lumaNN * 0.5;
        float lumaEndN   = getLuma(decodeToSpatial(textureLod(img, posN, 0.0).rgb)) - halfLumaNN;
        float lumaEndP   = getLuma(decodeToSpatial(textureLod(img, posP, 0.0).rgb)) - halfLumaNN;

        bool doneN = abs(lumaEndN) >= gradientScaled;
        bool doneP = abs(lumaEndP) >= gradientScaled;

        const float steps[11] = float[](1.0, 1.0, 1.0, 1.0, 1.5, 2.0, 2.0, 2.0, 2.0, 4.0, 8.0);

        for (int j = 0; j < 11; j++) {
            if (doneN && doneP) break;
            float stepSize = steps[j];
            vec2 step      = offNP * stepSize;
            if (!doneN) {
                posN -= step;
                lumaEndN = getLuma(decodeToSpatial(textureLod(img, posN, 0.0).rgb)) - halfLumaNN;
                doneN    = abs(lumaEndN) >= gradientScaled;
            }
            if (!doneP) {
                posP += step;
                lumaEndP = getLuma(decodeToSpatial(textureLod(img, posP, 0.0).rgb)) - halfLumaNN;
                doneP    = abs(lumaEndP) >= gradientScaled;
            }
        }

        float dstN = isHorizontal ? abs(posM.x - posN.x) : abs(posM.y - posN.y);
        float dstP = isHorizontal ? abs(posP.x - posM.x) : abs(posP.y - posM.y);

        bool goodSpanN  = (lumaEndN < 0.0) != lumaMLTZero;
        bool goodSpanP  = (lumaEndP < 0.0) != lumaMLTZero;
        bool directionN = dstN < dstP;
        bool goodSpan   = directionN ? goodSpanN : goodSpanP;

        float spanLength    = dstN + dstP;
        float spanLengthRcp = 1.0 / max(spanLength, 0.0001);
        float dst           = min(dstN, dstP);

        float pixelOffset       = (dst * (-spanLengthRcp)) + 0.5;
        float pixelOffsetGood   = goodSpan ? pixelOffset : 0.0;
        float pixelOffsetSubpix = max(pixelOffsetGood, subpixH);

        float thinLineMask = smoothRamp(0.7, 0.95, subpixE);
        float finalShift   = mix(pixelOffsetSubpix, 0.0, thinLineMask);

        float diagVectorWeight = smoothRamp(0.85, 0.98, lumaDiagRatio);
        float sharpShift       = clamp(finalShift * 1.25, -0.5, 0.5);
        finalShift             = mix(finalShift, sharpShift, diagVectorWeight);

        finalShift = clamp(finalShift * lengthSign, -0.5, 0.5);

        vec2 perpOffset = isHorizontal ? vec2(0.0, pixelSize_y) : vec2(pixelSize_x, 0.0);
        vec2 finalUV    = posM + finalShift * perpOffset;

        // The sample blends this pixel with its neighbor, from the image before the source corrections. Add them back with the
        // weight this pixel has in it, or FXAA would undo the despeckle and the other corrections.
        aaColor       = decodeToSpatial(textureLod(img, finalUV, 0.0).rgb) + (e - eCenter) * (1.0 - abs(finalShift));
        aaColor       = max(aaColor, lowestColor(centerColor.rgb));
        lumaAA        = getLuma(aaColor);
        neutralLumaAA = getNeutralLuma(aaColor);

        // CAS was calculated from the pixel before FXAA and would add the stair step back. The neighbor blended in lies across
        // the edge, where CAS pushes about as far the other way, so 1 - 2 * shift of it is left in the blend. A thin line has
        // the same contrast on both sides instead (edgeShare 0) and keeps its CAS, or it would fade.
        float edgeShare = min(abs(lumaN_fxaa - lumaS_fxaa) / max(gradient, 0.0001), 1.0);
        casDeltaRGB *= 1.0 - 2.0 * edgeShare * abs(finalShift);
    }

    // phase 6: clarity bilateral deltas and weights with 3x3 anchor, Perceptual luma: sharpening context. Only recompute if FXAA modified aaColor.

    float bilateralThreshLow      = edgeThreshLow * hdrNorm;
    float bilateralThreshHighBase = edgeThreshHigh * hdrNorm;

    float edgeChoke         = smoothRamp(0.195, 0.585, lcN);
    float dynamicThreshHigh = mix(bilateralThreshHighBase, bilateralThreshLow + 0.026 * hdrNorm, edgeChoke);

    float invThreshRange = 1.0 / max(dynamicThreshHigh - bilateralThreshLow, 0.0001);

    // Normalization: weight sum = 14 (3x3 + step1) for quality >= 2, 16 (3x3 + step1 + step2) for quality <= 1
    float bilateralNorm = (qualityLevel >= 2) ? 0.0714 : 0.0625;

    hfloat hThreshLow      = hfloat(bilateralThreshLow);
    hfloat hInvThreshRange = hfloat(invThreshRange);

    // 3x3 grid diffs (always active, weight sum = 12) vec4 packed for SIMD efficiency
    hvec4 dCross = hvec4(lumaAA - vec4(lB, lD, lF, lH));
    hvec4 dDiag  = hvec4(lumaAA - vec4(lA, lC, lG, lI));
    float diff   = float(
                       dot(bilateralDiff4(dCross, hThreshLow, hInvThreshRange), hvec4(H(2.0)))
                       + dot(bilateralDiff4(dDiag, hThreshLow, hInvThreshRange), hvec4(H(1.0))))
                   * bilateralNorm;

    // Edge crossing gate: if a wide sample deviates significantly from the local crossaverage,
    // it's likely on the other side of an edge. Suppress its contribution to prevent halos.
    hvec4 dStep1         = hvec4(lumaAA - vec4(h1_raw, h2_raw, v1_raw, v2_raw));
    vec4 step1CrossDist  = abs(vec4(h1_raw, h2_raw, v1_raw, v2_raw) - vec4(crossAvg));
    hvec4 step1EdgeGate  = H(1.0) - smoothRamp4(0.12, 0.35, hvec4(step1CrossDist * invHdrNorm));
    hvec4 step1Weights   = H(0.5) * step1EdgeGate;
    diff += float(dot(bilateralDiff4(dStep1, hThreshLow, hInvThreshRange), step1Weights)) * bilateralNorm;

    // Step2 wide diffs (Perfect/Ultra only) vec4 packed
    if (qualityLevel <= 1) {
        // suppress step2 when wide samples form a smooth monotonic gradient to reduce long range banding artifacts.
        float hSpan             = abs(h4_raw - h3_raw);
        float vSpan             = abs(v4_raw - v3_raw);
        float gradientCoherence = smoothRamp(0.01, 0.06, max(hSpan, vSpan) * invHdrNorm);
        hvec4 dStep2            = hvec4(lumaAA - vec4(h3_raw, h4_raw, v3_raw, v4_raw));
        // Edge crossing gate for step2 (same principle as step1, wider thresholds since
        // step2 samples are at 3x distance and naturally see more variation)
        vec4 step2CrossDist = abs(vec4(h3_raw, h4_raw, v3_raw, v4_raw) - vec4(crossAvg));
        hvec4 step2EdgeGate = H(1.0) - smoothRamp4(0.15, 0.45, hvec4(step2CrossDist * invHdrNorm));
        hvec4 step2Weights  = H(0.5) * step2EdgeGate;
        diff += float(dot(bilateralDiff4(dStep2, hThreshLow, hInvThreshRange), step2Weights)) * 0.0625
                * (invGuard + guardStrength * gradientCoherence);
    }

    if (localContrastStrength > 0.0) {
        float wideAvg;
        if (qualityLevel <= 1) {
            // Perfect/Ultra: 8 tap macro contrast (step1 + step2)
            wideAvg = (h1_raw + h2_raw + h3_raw + h4_raw + v1_raw + v2_raw + v3_raw + v4_raw) * 0.125;
        } else {
            // High: 4 tap meso contrast. Smaller radius naturally yields a more conservative boost.
            wideAvg = (h1_raw + h2_raw + v1_raw + v2_raw) * 0.25;
        }
        // Halo prevention by clamping wide blur to the 3x3 bounds already computed by CAS.
        float localMaxLuma = localMinLuma + lcN * hdrNorm; // == localContrast; keeps only lcN live this late
        wideAvg            = clamp(wideAvg, localMinLuma, localMaxLuma);
        float lcRatio      = lumaAA / max(wideAvg, 0.0001 * hdrNorm);
        float lcBoost      = pow(clamp(lcRatio, 0.25, 4.0), localContrastStrength) - 1.0;

        // Scale down the final injection for High to prevent 'blindly' boosting that could artifact more easily.
        float lcMultiplier = (qualityLevel <= 1) ? 0.08 : 0.05;

        // BC1 fix: local contrast is the biggest amplifier of BC1 block-boundary luma steps.
        // Suppress it at 4px block edges in low-detail regions where the artifacts are visible.
        if (enableBC1Fix == 1 && qualityLevel <= 2) {
            float lowDetail = 1.0 - smoothRamp(0.06, 0.2, lcN);
            lcBoost *= mix(1.0, 1.0 - blockEdge * lowDetail, bc1FixStrength * guardStrength);
        }
        diff += lcBoost * lcMultiplier * hdrNorm * edgeMask;
    }

    // phase 7: clarity gates and s-curve with saturation and edge guards
    // Also part of the CAS mask below.
    float sharedGate = (invGuard + guardStrength * bandPassMask) * (invGuard + guardStrength * edgeMask);
    diff *= sharedGate;
    diff *= invGuard + guardStrength * mix(1.0 - clarityTextureProtection, 1.0, microTextureMask);

    // localSaturation already computed in phase 1.3 from source center pixel
    if (qualityLevel <= 3) {
        float saturationGuard = 1.0 - smoothRamp(0.4, 0.9, localSaturation * invHdrNorm);
        diff *= invGuard + guardStrength * saturationGuard;
    }

    float adjustedGuard = 1.0;
    if (qualityLevel <= 3) {
        float darkSmearGuard     = (isHDR) ? (1.0 - smoothRamp(0.0, 0.18, lumaAA)) : (1.0 - min(lumaAA, 1.0));
        float brightnessContrast = maxNeighborLuma - lumaAA;
        float edgeProximityGuard = 1.0 - smoothRamp(0.0, 0.15, brightnessContrast * invHdrNorm);
        float combinedGuard      = min(darkSmearGuard, edgeProximityGuard);
        adjustedGuard            = invGuard + guardStrength * combinedGuard;
    }

    // Only apply positive bilateral boosts to directional detail. Darkening remains for shadow definition.
    diff = diff > 0.0 ? diff * oilinessGate : diff * adjustedGuard;

    float silhouetteGate = 1.0;
    if (qualityLevel <= 2) {
        float minCrossLuma = min(min(lB, lH), min(lD, lF));
        // smoothstep(0.005 lE, 0.05 lE, x) == smoothstep(0.005, 0.05, x / lE), reusing rcpLE.
        float silT         = clamp((minCrossLuma * rcpLE - 0.005) * (1.0 / 0.045), 0.0, 1.0);
        silhouetteGate     = silT * silT * (3.0 - 2.0 * silT);
        diff *= invGuard + guardStrength * silhouetteGate;
    }

    // Extreme protection: At 0: no penalty at brightness extremes (sharpen everything equally).
    // At 1: full protection (old behavior). Default 0.5 is a middle ground.
    if (isHDR) {
        float shadowProtect = smoothRamp(0.0, 0.18, lumaAA);
        diff *= mix(1.0, shadowProtect, extremeProtection);
    } else {
        float lumaAADev      = lumaAA - 0.5;
        float distFromMidSq  = lumaAADev * lumaAADev;
        float extremePenalty = clamp(1.0 - distFromMidSq * 2.5, 0.0, 1.0);
        diff *= mix(1.0, extremePenalty, extremeProtection);
    }

    // HDR: diff is naturally ~hdrNorm times larger in HDR. Scale the clamp.
    float maxDiffClamp = 0.15 * hdrNorm;
    diff               = clamp(diff, -maxDiffClamp, maxDiffClamp);

    float blendMask = clamp(0.5 + diff * invHdrNorm, 0.0, 1.0);
    float sharpLuma = applyBlendMode(neutralLumaAA, blendMask, hdrNorm);

    if (blendIfDark > 0 || blendIfLight < 255) {
        float blendIfD = (float(blendIfDark) / 255.0) + 0.0001;
        float blendIfL = (float(blendIfLight) / 255.0) - 0.0001;
        // Highlights above white count as white, SDR has nothing brighter either
        float lumaN    = (isHDR) ? min(toGrade(neutralLumaAA), 1.0) : neutralLumaAA;
        float mask     = 1.0;
        if (blendIfDark > 0) mask = smoothRamp(blendIfD * 0.8, blendIfD * 1.2, lumaN);
        if (blendIfLight < 255) mask *= 1.0 - smoothRamp(blendIfL * 0.8, blendIfL * 1.2, lumaN);
        sharpLuma = mix(neutralLumaAA, sharpLuma, mask);
    }

    // phase 8: final composite & shimmer reduction
    vec3 finalColor;

    if (fxaaOnlyMode == 1) {
        finalColor = aaColor;

        if (enableAA == 1 && enableDebugAA == 1) {
            float intensity = clamp(length(aaColor - eCenter) * 8.0 * invHdrNorm, 0.0, 1.0);
            finalColor      = mix(finalColor, vec3(1.0, 0.2, 0.2) * hdrNorm, intensity);
        }
    } else {
        float lumaScale =
            (neutralLumaAA > 0.0001) ? mix(neutralLumaAA, sharpLuma, clarityStrength) / neutralLumaAA : 1.0;
        vec3 clarityColor = aaColor * lumaScale;

        vec3 rgbRange        = trueMxRGB - trueMnRGB;
        float maxChromaRange = max(max(rgbRange.r, rgbRange.g), rgbRange.b);

        // Normalized chroma noise (chromaNoise / hdrNorm), so only lcN stays live this late.
        float chromaNoiseN  = (lcN < 0.3) ? max(0.0, maxChromaRange * invHdrNorm - lcN) : 0.0;
        float chromaPenalty = smoothRamp(0.05, 0.2, chromaNoiseN);

        // Compute the scalar attenuation mask first (guarantees scalar ALU, not vector)
        float casMask = (1.0 - chromaPenalty * 0.8 * guardStrength) * sharedGate
                        * (invGuard + guardStrength * silhouetteGate) * oilinessGate;

        vec3 casDeltaFinal = casDeltaRGB * casMask;

        float casScale       = (isHDR) ? 0.5 : 1.0;
        finalColor           = clarityColor + (casDeltaFinal * casStrength * casScale);
        float overshootBoost = 1.0 + (1.0 - guardStrength) * 0.5;

        float overshootScale    = (isHDR) ? 0.5 : 1.0;
        float edgeIntensityNorm = clamp(lcN, 0.0, 1.0);
        float adaptiveTighten   = mix(1.0, 0.6, edgeIntensityNorm);
        vec3 overshoot =
            min(vec3(0.08 * hdrNorm * overshootBoost * overshootScale * adaptiveTighten),
                max(vec3(0.03 * hdrNorm * overshootBoost * overshootScale), rgbRange * 0.15));

        finalColor = clamp(finalColor, trueMnRGB - overshoot, trueMxRGB + overshoot);

        // The grade can't work with the negative parts of the linear formats, so they wait until it is done
        vec3 outsideGamut = isLinearFormat(colorSpaceMode) ? clamp(finalColor, lowestColor(centerColor.rgb), vec3(0.0)) : vec3(0.0);
        finalColor -= outsideGamut;

        // phase 10: Exposure (multiplicative gain in stops) + Brightness (additive lift)
        if (exposure != 0.0 || brightness != 0.0) {
            if (exposure != 0.0) {
                finalColor *= exp2(exposure);
            }
            if (brightness != 0.0) {
                finalColor = fromGrade(toGrade(finalColor) + brightness);
            }
        }

        // phase 10.2: Contrast (S-curve based). Apply S-curve to luma only (hue preserving), then crush chroma toward neutral gray
        // in deep shadows. This hides CAS/Clarity color bleed on dark silhouettes while preserving perfect hue on midtones and highlights.
        if (contrast != 0.0) {
            float lumaIn  = getNeutralLuma(finalColor);
            float lumaT   = toGrade(lumaIn);
            float inRange = step(0.0, lumaT) * step(lumaT, 1.0);

            // Apply S-curve to luma only (to preserve hue)
            float sCurveLuma = smoothRamp(0.0, 1.0, lumaT);
            float shapedLuma = fromGrade(mix(lumaT, sCurveLuma, contrast * inRange));

            // Shadow chroma crush: 0 at black (pure gray), 1 at midtones (preserve color), modeling real world shadow desaturation and hides color bleed.
            // Threshold 0.08 = bottom 8% of the tonal range (where CAS bleed is visible). Fades in up to a contrast of 0.1, so that
            // the slider does not jump when it leaves 0.
            float crushAmount = min(abs(contrast) * 10.0, 1.0);
            float crushFactor = 1.0 - crushAmount * (1.0 - smoothRamp(0.0, 0.08, lumaT));

            // Luma-scaled color (to preserve hue)
            vec3 lumaScaled = finalColor * (shapedLuma / max(lumaIn, 0.0001));

            // Blend: pure gray in deep shadows, hue-preserved in midtones/highlights
            vec3 shaped = mix(vec3(shapedLuma), lumaScaled, crushFactor);

            finalColor = max(shaped, 0.0);
        }

        // phase 10.4: Gamma / B/W tone response shaping. HDR aware.
        if (gammaAdjust != 0.0 || blackLift != 0.0 || whiteClip != 0.0) {
            // The lift, the clip and the curve shape black to white. Highlights above white only follow the lowered white.
            vec3 graded = max(toGrade(finalColor), vec3(0.0));
            vec3 bright = graded * (1.0 - whiteClip);
            vec3 shaped = graded;
            if (blackLift > 0.0) {
                shaped = shaped * (1.0 - blackLift) + blackLift;
            }
            if (whiteClip > 0.0) {
                shaped = min(shaped, vec3(1.0 - whiteClip));
            }
            if (gammaAdjust != 0.0) {
                shaped = pow(shaped, vec3(1.0 / (1.0 + gammaAdjust)));
                bright *= pow(1.0 - whiteClip, 1.0 / (1.0 + gammaAdjust) - 1.0); // meets the curve at white
            }
            if (isHDR) shaped = mix(shaped, bright, greaterThan(graded, vec3(1.0)));
            finalColor = fromGrade(shaped);
        }

        // phase 10.6: Temperature / Tint (white balance).
        if (temperature != 0.0 || tint != 0.0) {
            vec3 wb = vec3(1.0 + temperature, 1.0 + tint, 1.0 - temperature);
            wb /= getNeutralLuma(wb);
            finalColor *= wb;
        }

        // phase 10.8: CDL (per channel grade)
        if (enableCDL == 1) {
            vec3 cdlSlope  = vec3(cdlSlopeR, cdlSlopeG, cdlSlopeB);
            vec3 cdlOffset = vec3(cdlOffsetR, cdlOffsetG, cdlOffsetB);
            vec3 cdlPower  = vec3(cdlPowerR, cdlPowerG, cdlPowerB);
            vec3 cdl       = toGrade(finalColor);
            cdl            = cdl * cdlSlope + cdlOffset;
            cdl            = max(cdl, 0.0);
            cdl            = pow(cdl, cdlPower);
            finalColor     = fromGrade(cdl);
        }

        // phase 10.9: Vibrance + Saturation (merged chroma pass)
        if (vibrance != 0.0 || saturation != 0.0) {
            float max_c  = max(finalColor.r, max(finalColor.g, finalColor.b));
            float min_c  = min(finalColor.r, min(finalColor.g, finalColor.b));
            float chroma = max_c - min_c;
            if (chroma > 0.0001) {
                float sat_factor = 1.0;
                if (vibrance != 0.0) {
                    float sat_rel = chroma / max(max_c, 0.0001);
                    sat_factor += vibrance * (1.0 - clamp(sat_rel, 0.0, 1.0));
                }
                if (saturation != 0.0) {
                    sat_factor += saturation;
                }
                float new_chroma = clamp(chroma * sat_factor, 0.0, max_c);
                finalColor       = rescaleChroma(finalColor, min_c, max_c, new_chroma, chroma);
            }
        }

        // phase 11: Split toning cinematic shadow/highlight tint.
        if (enableSplitTone == 1) {
            float stLuma          = toGrade(getNeutralLuma(finalColor));
            float shadowWeight    = 1.0 - smoothRamp(0.0, 0.5, stLuma);
            float highlightWeight = smoothRamp(0.5, 1.0, stLuma);
            vec3 shadowTint       = vec3(stShadowR, stShadowG, stShadowB);
            vec3 highlightTint    = vec3(stHighR, stHighG, stHighB);
            vec3 tint             = shadowTint * shadowWeight + highlightTint * highlightWeight;
            finalColor = fromGrade(toGrade(finalColor) + tint * splitToneStrength);
        }

        // phase 11.5: Specular Highlight Desaturation.
        if (specularDesat != 0.0) {
            float max_spec = max(finalColor.r, max(finalColor.g, finalColor.b));
            float min_c    = min(finalColor.r, min(finalColor.g, finalColor.b));
            float chroma   = max_spec - min_c;
            if (chroma > 0.0001) {
                // Brightness gate: only very bright pixels. SDR ends at 1.0, HDR reaches the full effect at 2.0 (about 930 nits).
                float spec_mask = (isHDR) ? smoothRamp(0.95, 2.0, toGrade(max_spec)) : smoothRamp(0.85, 1.0, max_spec);
                // Localization gate: specular highlights stand out from neighbors (high local contrast). Flat bright surfaces have low local contrast and are skipped.
                float localization = smoothRamp(0.08, 0.25, lcN);
                spec_mask *= localization;
                float desat_factor = 1.0 - (spec_mask * specularDesat);
                float new_chroma   = chroma * desat_factor;
                finalColor         = rescaleChroma(finalColor, min_c, max_spec, new_chroma, chroma);
            }
        }

        float finalLuma = 0.0;
        if (toneCurve != 0.0 || (enableFilmGrain == 1 && qualityLevel <= 3)) {
            finalLuma = getLuma(finalColor);
        }

        // phase 13: Filmic tone curve / highlight rolloff
        if (toneCurve != 0.0) {
            float knee = (isHDR) ? gradeWhite() : 0.9;
            if (finalLuma > knee) {
                float excess = finalLuma - knee;
                // Rational soft-clip: smoothly compresses the excess above the knee
                float compressed = excess / (1.0 + excess / knee * toneCurve);
                finalColor *= (knee + compressed) / finalLuma;
                finalLuma = knee + compressed;
            }
        }

        // phase 14: shared noise generation (reused by deband, film grain, and dither)
        float noise = 0.0;
        if (enableDithering == 1 && enableFilmGrain == 0 && enableDeband == 0) {
            // Dither only fast path that skips the coarse layer (floor, seed, hash chain) and the weighted blend.
            uint seed = uint(gl_FragCoord.x) * 747796405u + uint(gl_FragCoord.y) * 2891336453u
                        + frameData.frameCounter * 2654435761u;
            seed      = (seed ^ (seed >> 16)) * 0x85ebca6bu;
            seed      = (seed ^ (seed >> 13)) * 0xc2b2ae35u;
            seed      = seed ^ (seed >> 16);
            noise     = (float(seed & 0xFFFFu) / 65535.0) * 2.0 - 1.0;
        } else if ((enableFilmGrain == 1 && qualityLevel <= 3) || enableDithering == 1 || enableDeband == 1) {
            // fine grain layer at 1:1 pixel resolution updating every frame
            uint fineSeed   = uint(gl_FragCoord.x) * 747796405u + uint(gl_FragCoord.y) * 2891336453u
                              + frameData.frameCounter * 2654435761u;
            uint fineHash   = (fineSeed ^ (fineSeed >> 16)) * 0x85ebca6bu;
            fineHash        = (fineHash ^ (fineHash >> 13)) * 0xc2b2ae35u;
            fineHash        = fineHash ^ (fineHash >> 16);
            float fineNoise = (float(fineHash & 0xFFFFu) / 65535.0) * 2.0 - 1.0;
            // coarse grain layer at 1/4th resolution updating every 2 frames
            vec2 coarseCoord  = floor(gl_FragCoord.xy * 0.25);
            uint coarseFrame  = frameData.frameCounter / 2u;
            uint coarseSeed   = uint(coarseCoord.x) * 1013904223u + uint(coarseCoord.y) * 16807u + coarseFrame * 48271u;
            uint coarseHash   = (coarseSeed ^ (coarseSeed >> 16)) * 0x85ebca6bu;
            coarseHash        = (coarseHash ^ (coarseHash >> 13)) * 0xc2b2ae35u;
            coarseHash        = coarseHash ^ (coarseHash >> 16);
            float coarseNoise = (float(coarseHash & 0xFFFFu) / 65535.0) * 2.0 - 1.0;
            // hybrid blend of fine and coarse layers
            noise = (fineNoise * fineGrainWeight) + (coarseNoise * coarseGrainWeight);
        }

        // Black that stays black gets no noise, like the pixels that leave early.
        if (processBlack && max(max(finalColor.r, finalColor.g), finalColor.b) <= 0.0001) noise = 0.0;

        // phase 15: Debanding breaks up color banding in flat/gradient regions by adding a small amount of the shared noise,
        // weighted toward low local-contrast areas where banding is visible, protected from real edges. Reuses localContrast, edgeMask, and noise.
        if (enableDeband == 1) {
            float flatMask   = 1.0 - smoothRamp(0.004, 0.025, lcN);
            float debandMask = flatMask * edgeMask;
            // Direction aware debanding, when one edge axis dominates, boost amplitude we know where bands run. In ambiguity back off.
            float dirClarity = max(edgeH, edgeV) / max(edgeTotal, 0.0001);
            // Amplitude sized near a quantization step to effectively break bands, deband step is calibrated for 8-bit SDR quantization. Cap at SDR white to prevent massive noise in HDR highlights.
            finalColor += vec3(noise) * debandMask * debandStrength * 0.004 * hdrNormCapped * mix(0.7, 1.3, dirClarity);
        }

        // phase 16: perceptual film grain
        float perceptualMask      = 0.0;
        float finalGrainIntensity = 0.0;

        if (enableFilmGrain == 1 && qualityLevel <= 3) {
            // White maps to 0.5, the peak of the HVS curve
            float lumaForGrain   = clamp(toGrade(finalLuma) * 0.5, 0.0, 1.0);
            float hvsLumaWeight  = 4.0 * lumaForGrain * (1.0 - lumaForGrain);

            float baseFloor = 0.15;

            float textureBoost = smoothRamp(0.02, 0.12, lcN) * 0.85;
            float spatialGrain = baseFloor + textureBoost;

            // 1 - smoothstep(0, 0.8 r, x), reusing rcpRange from the edge mask (1 / 0.8 = 1.25).
            float edgeFadeT = clamp(maxCombinedEdge * rcpRange * 1.25, 0.0, 1.0);
            float edgeFade  = 1.0 - edgeFadeT * edgeFadeT * (3.0 - 2.0 * edgeFadeT);

            float clarityDelta        = abs(sharpLuma - neutralLumaAA);
            float casDelta            = max(abs(casDeltaFinal.r), max(abs(casDeltaFinal.g), abs(casDeltaFinal.b)));
            float sharpeningIntensity = max(clarityDelta, casDelta);

            float sharpeningFade = 1.0 - smoothRamp(0.12, 0.46, sharpeningIntensity * invHdrNorm);

            perceptualMask = hvsLumaWeight * spatialGrain * edgeFade * sharpeningFade;

            float finalMask = max(perceptualMask, filmGrainMinimum * hvsLumaWeight);

            float grain = noise * finalMask * filmGrainStrength * 0.06 * hdrNormCapped;
            finalColor += vec3(grain);
            finalGrainIntensity = abs(grain);
        }

        // phase 17: Contrast-adaptive dithering boosted in flat/low-contrast areas where banding is visible and reduced in textured areas where it's imperceptible. Reuses localContrast and shared noise.
        if (enableDithering == 1) {
            float flatBoost   = 1.0 - smoothRamp(0.01, 0.08, lcN);
            float ditherScale = (isHDR) ? 0.15 : 1.0;
            float ditherAmp   = 0.0019607843 * hdrNormCapped * mix(0.6, 1.6, flatBoost) * ditherScale;

            if (enableFilmGrain == 1) {
                float grainAmplitude  = finalGrainIntensity;
                float ditherThreshold = 0.003 * hdrNorm;
                float ditherStrength  = clamp((ditherThreshold - grainAmplitude) / ditherThreshold, 0.0, 1.0);
                finalColor += noise * ditherAmp * ditherStrength;
            } else {
                finalColor += noise * ditherAmp;
            }
        }

        finalColor += outsideGamut;

        // phase18: debug overlays
        if (enableAA == 1 && enableDebugAA == 1) {
            float intensity = clamp(length(aaColor - eCenter) * 8.0 * invHdrNorm, 0.0, 1.0);
            finalColor      = mix(finalColor, vec3(1.0, 0.2, 0.2) * hdrNorm, intensity);
        }

        if (enableDebugCAS == 1) {
            float intensity = clamp(length(casDeltaFinal) * casStrength * 2.0 * invHdrNorm, 0.0, 1.0);
            finalColor      = mix(finalColor, vec3(0.2, 1.0, 0.2) * hdrNorm, intensity);
        }

        if (enableDebugClarity == 1) {
            float clarityEffect = abs(sharpLuma - neutralLumaAA) * clarityStrength;
            float intensity     = clamp(clarityEffect * 20.0 * invHdrNorm, 0.0, 1.0);
            finalColor          = mix(finalColor, vec3(0.0, 0.8, 1.0) * hdrNorm, intensity);
        }

        if (enableFilmGrain == 1 && enableDebugGrain == 1) {
            float m = clamp(finalGrainIntensity * 25.0 * invHdrNorm, 0.0, 1.0);

            vec3 heatLow  = vec3(0.0, 0.0, 0.2);
            vec3 heatMid  = vec3(0.0, 0.8, 0.9);
            vec3 heatHigh = vec3(1.0, 1.0, 0.0);

            vec3 heatColor = mix(heatLow, heatMid, smoothRamp(0.0, 0.5, m));
            heatColor      = mix(heatColor, heatHigh, smoothRamp(0.5, 1.0, m));

            finalColor = mix(finalColor, heatColor * hdrNorm, 0.85);
        }
    }

    // Encode back to target color space. Lower bound clamped, upper bound left to hardware/AutoHDR.
    vec3 encodedColor = encodeFromSpatial(finalColor);
    vec3 outColor     = max(encodedColor, lowestColor(centerColor.rgb));
    fragColor         = vec4(outColor, centerColor.a);
}

#include "hdr_output_end.h"
