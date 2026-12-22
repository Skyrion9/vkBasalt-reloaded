#version 450
#extension GL_GOOGLE_include_directive : enable
#include "color_space.h"

layout(set = 0, binding = 0) uniform sampler2D img;

layout(constant_id = 0) const float sdrWhitePoint = 203.0;
layout(constant_id = 1) const float hdrPeakNits   = 1000.0;
layout(constant_id = 2) const int autoHdrEnabled  = 0;
layout(constant_id = 3) const int applyGain       = 1; // 0=passthrough (game calibrated), 1=apply manual/auto gain
layout(constant_id = 4) const int hardwareDecoded = 0; // 1 = the input view is _SRGB, texels arrive linear

layout(set = 1, binding = 0) readonly buffer AdaptiveMetrics
{
    float targetWhite;   // [0] For tone mapper
    float targetPeak;    // [1] For tone mapper
    float intensity;     // [2] For tone mapper
    float measuredWhite; // [3] For UI (unused in shader)
    float measuredPeak;  // [4] For UI (unused in shader)
    float chromaticCeiling; // [5] For tone mapper, min(3 * targetWhite, targetPeak)
    float fastCompression;  // [6] For the fast tone mapper, targetWhite^2 / (4 * targetPeak)
    float padding1;
}
metrics;

#define HDR_TM_QUALITY 0
#define HDR_TM_FAST    1
#define HDR_TM_HERMITE 2

// Shifted down to avoid collision with colorSpaceMode (65535) from color_space.h
layout(constant_id = 65532) const int hdrToneMapperMode = HDR_TM_HERMITE;
layout(constant_id = 65533) const int sourceColorSpace  = CSP_SDR_SRGB;
layout(constant_id = 65534) const int destColorSpace    = CSP_SDR_SRGB;

layout(location = 0) in vec2 textureCoord;
layout(location = 0) out vec4 fragColor;

// Only for sources without hardware decode (10 bit SDR). Fitted for the smallest error after the PQ encode, so dark tones
// stay accurate: at most 2.8 of a 10 bit code value at 203 nits white.
vec3 srgb_to_linear_fast(vec3 c)
{
    return c * (c * (c * (c * -0.686604302 + 1.38279065) + 0.209769925) + 0.0685435086);
}

vec3 decodeSource(vec3 c)
{
    if (hardwareDecoded == 1) return c;
    if (sourceColorSpace == CSP_HDR10_PQ) return pq_to_linear(c);
    if (sourceColorSpace == CSP_HDR_HLG) return hlg_to_linear(c);
    if (sourceColorSpace == CSP_SDR_SRGB || sourceColorSpace == CSP_DISPLAY_P3_NONLINEAR) {
        return (hdrToneMapperMode == HDR_TM_FAST) ? srgb_to_linear_fast(c) : srgb_to_linear(c);
    }
    return c;
}

// PQ encode as a degree 7 minimax polynomial in log2 of the luminance, instead of the two pow and the division per
// channel in linear_to_pq. Max error over 0 to 10000 nits is 0.19 of a 10 bit code value. Below 2^-32 PQ is under
// 0.01 code values, so the clamp maps black to 0.
vec3 linear_to_pq_fast(vec3 c)
{
    vec3 t = clamp(log2(max(c, vec3(0.0)) * 0.01), -32.0, 0.0);
    vec3 r = vec3(3.2424205e-10);
    r      = r * t + 3.82980261e-08;
    r      = r * t + 1.65706638e-06;
    r      = r * t + 2.88941537e-05;
    r      = r * t + 9.00025916e-05;
    r      = r * t - 3.72052193e-04;
    r      = r * t + 7.33458772e-02;
    r      = r * t + 1.00014424;
    return r;
}

// Cheapest PQ encode, for the fast tone mapper: degree 5, off by up to 2.7 code values in dark tones. Black stays black.
vec3 linear_to_pq_fastest(vec3 c)
{
    vec3 t = clamp(log2(max(c, vec3(0.0)) * 0.01), -28.0, 0.0);
    vec3 r = vec3(-1.3349397e-07);
    r      = r * t - 1.31389324e-05;
    r      = r * t - 4.26004117e-04;
    r      = r * t - 3.46501614e-03;
    r      = r * t + 6.6212751e-02;
    r      = r * t + 9.97392714e-01;
    return r;
}

vec3 encodeDest(vec3 c)
{
    if (destColorSpace == CSP_HDR10_PQ) {
        // Native HDR games keep the exact encode, passthrough must not alter their image.
        if (autoHdrEnabled == 0 || hdrToneMapperMode == HDR_TM_QUALITY) return linear_to_pq(c);
        return (hdrToneMapperMode == HDR_TM_FAST) ? linear_to_pq_fastest(c) : linear_to_pq_fast(c);
    }
    if (destColorSpace == CSP_HDR_HLG) return linear_to_hlg(c);
    if (destColorSpace == CSP_SDR_SRGB || destColorSpace == CSP_DISPLAY_P3_NONLINEAR) return linear_to_srgb(c);
    return c;
}

const float SDR_WHITE_LINEAR = 2.03; // 203 nits / 100

const mat3 MAT_709_TO_2020 = mat3(0.6274, 0.0691, 0.0164, 0.3293, 0.9195, 0.0880, 0.0433, 0.0114, 0.8956);

const mat3 MAT_709_TO_P3 = mat3(0.8225, 0.0332, 0.0171, 0.1774, 0.9669, 0.0724, 0.0000, 0.0000, 0.9108);

const mat3 MAT_2020_TO_709 = mat3(1.6605, -0.1246, -0.0182, -0.5876, 1.1330, -0.1006, -0.0728, -0.0084, 1.1187);

const mat3 MAT_P3_TO_709 = mat3(1.2249, -0.0420, -0.0196, -0.2247, 1.0419, -0.0786, 0.0000, 0.0000, 1.0984);

const mat3 MAT_P3_TO_2020 = MAT_709_TO_2020 * MAT_P3_TO_709;
const mat3 MAT_2020_TO_P3 = MAT_709_TO_P3 * MAT_2020_TO_709;

vec3 maxRgbPeakClamp(vec3 c, float peakLinear)
{
    float maxC  = max(c.r, max(c.g, c.b));
    float scale = min(peakLinear / max(maxC, 0.0001), 1.0);
    return max(c * scale, vec3(0.0));
}

vec3 achromaticGamutClip(vec3 c, float mappedLuma, float peakLinear)
{
    float minC = min(c.r, min(c.g, c.b));
    float maxC = max(c.r, max(c.g, c.b));

    // Distance to peak: naturally >= 1.0 if in gamut, < 1.0 if out of gamut.
    float distToMax = (peakLinear - mappedLuma) / max(maxC - mappedLuma, 0.0001);
    // Distance to zero: naturally >= 1.0 if in gamut, < 1.0 if out of gamut.
    float distToMin = mappedLuma / max(mappedLuma - minC, 0.0001);
    // Take the most restrictive constraint and clamp to [0, 1]. If both distances are >= 1.0, clipFactor becomes 1.0 and the color is unchanged.
    float clipFactor = clamp(min(distToMax, distToMin), 0.0, 1.0);

    vec3 chroma = c - mappedLuma;
    return mappedLuma + chroma * clipFactor;
}

void main()
{
    vec4 raw    = textureLod(img, textureCoord, 0.0);
    vec3 linear = decodeSource(raw.rgb);

    // Gamut Mapping (Source Primaries -> Dest Primaries)
    int srcPrim = getPrimaries(sourceColorSpace);
    int dstPrim = getPrimaries(destColorSpace);
    if (srcPrim != dstPrim) {
        if (srcPrim == PRIMARIES_REC709 && dstPrim == PRIMARIES_REC2020)
            linear = MAT_709_TO_2020 * linear;
        else if (srcPrim == PRIMARIES_REC709 && dstPrim == PRIMARIES_P3)
            linear = MAT_709_TO_P3 * linear;
        else if (srcPrim == PRIMARIES_P3 && dstPrim == PRIMARIES_REC2020)
            linear = MAT_P3_TO_2020 * linear;
        else if (srcPrim == PRIMARIES_P3 && dstPrim == PRIMARIES_REC709)
            linear = MAT_P3_TO_709 * linear;
        else if (srcPrim == PRIMARIES_REC2020 && dstPrim == PRIMARIES_P3)
            linear = MAT_2020_TO_P3 * linear;
        else if (srcPrim == PRIMARIES_REC2020 && dstPrim == PRIMARIES_REC709)
            linear = MAT_2020_TO_709 * linear;
    }

    float luma       = dot(linear, getLumaCoeffs(destColorSpace));
    float mappedLuma = luma;

    if (autoHdrEnabled == 1 && sourceColorSpace == CSP_SDR_SRGB) {
        // AutoHDR path (SDR -> HDR). Source is SDR. 1.0 in linear space = SDR white.
        float targetWhite = metrics.targetWhite;
        float targetPeak  = metrics.targetPeak;

        // SDR input keeps luma within 0 to 1, so every curve is luma times a gain that needs no division, and scaling the
        // color by that gain keeps its hue and saturation.
        if (hdrToneMapperMode == HDR_TM_QUALITY || hdrToneMapperMode == HDR_TM_HERMITE) {
            float gain = targetWhite;

            if (hdrToneMapperMode == HDR_TM_HERMITE) {
                // Hermite spline from (0, 0) to (1, targetWhite), start slope targetWhite, end slope
                // targetWhite * (peak - targetWhite) / peak, divided by luma. Achromatic pixels (light sources) use the
                // full peak, chromatic pixels (surfaces) a lower ceiling.
                float chromaRatio   = length(linear - vec3(luma)) / max(luma, 0.0001);
                float achromWeight  = 1.0 - clamp(chromaRatio, 0.0, 1.0);
                float effectivePeak = mix(metrics.chromaticCeiling, targetPeak, achromWeight);
                gain += luma * (1.0 - luma) * targetWhite * targetWhite / max(effectivePeak, 0.0001);
            }

            mappedLuma = luma * gain;
            linear *= gain;

            // Gamut clip toward the achromatic axis. All channels are positive here, so only the peak can be exceeded.
            float maxC       = max(linear.r, max(linear.g, linear.b));
            float clipFactor = clamp((targetPeak - mappedLuma) / max(maxC - mappedLuma, 0.0001), 0.0, 1.0);
            linear           = mappedLuma + (linear - mappedLuma) * clipFactor;
        } else {
            // HDR_TM_FAST
            float gain = targetWhite - luma * metrics.fastCompression;
            mappedLuma = luma * gain;
            linear     = mix(vec3(mappedLuma), linear * gain, 1.0 - 0.10 * (luma * luma));
            linear     = min(linear, vec3(targetPeak));
        }
    } else {
        // Native HDR path (HDR -> HDR)
        if (applyGain == 1) {
            // Manual Calibration: Apply gain and scene-adaptive clipping
            float gain = metrics.targetWhite / SDR_WHITE_LINEAR;
            linear *= gain;
            mappedLuma = luma * gain;

            float peakLinear = metrics.targetPeak;

            if (hdrToneMapperMode == HDR_TM_QUALITY || hdrToneMapperMode == HDR_TM_HERMITE) {
                linear = achromaticGamutClip(linear, mappedLuma, peakLinear);
            } else {
                linear = maxRgbPeakClamp(linear, peakLinear);
            }
        } else {
            // Passthrough (Scene Analysis Only) The game is already calibrated. Don't do scene adaptive clipping,
            // as clipping to the scene's P99 would crush highlights to grayscale. Only apply a hard safety clamp to the display's physical peak.
            float physicalPeak = hdrPeakNits * 0.01; // Convert nits to linear space (1.0 = 100 nits)
            linear             = maxRgbPeakClamp(linear, physicalPeak);
            mappedLuma         = luma;
        }
    }

    vec3 encoded = encodeDest(linear);
    fragColor    = vec4(encoded, raw.a);
}
