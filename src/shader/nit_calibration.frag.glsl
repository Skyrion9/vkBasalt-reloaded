#version 450
#extension GL_GOOGLE_include_directive : enable
#include "color_space.h"
#include "hdr_output.h"

layout(set = 0, binding = 0) uniform sampler2D img;

layout(constant_id = 0) const float sdrWhitePoint = 203.0;
layout(constant_id = 1) const float hdrPeakNits   = 1000.0;
layout(constant_id = 2) const int autoHdrEnabled  = 0;
layout(constant_id = 3) const int applyGain       = 1; // 0=passthrough (game calibrated), 1=apply manual/auto gain
layout(constant_id = 5) const int highlightClip   = 0; // native HDR above the display peak: 0=BT.2390 roll off, 1=clip
layout(constant_id = 4) const int hardwareDecoded = 0; // 1 = the input view is _SRGB, texels arrive linear

// Shifted down to avoid collision with colorSpaceMode (65535) from color_space.h
layout(constant_id = 65533) const int sourceColorSpace = CSP_SDR_SRGB;
layout(constant_id = 65534) const int destColorSpace   = CSP_SDR_SRGB;

layout(location = 0) in vec2 textureCoord;
layout(location = 0) out vec4 fragColor;

vec3 decodeSource(vec3 c)
{
    if (hardwareDecoded == 1) return c;
    if (sourceColorSpace == CSP_HDR10_PQ) return pq_to_linear(c);
    if (sourceColorSpace == CSP_HDR_HLG) return hlg_to_linear(c);
    if (sourceColorSpace == CSP_SDR_SRGB || sourceColorSpace == CSP_DISPLAY_P3_NONLINEAR) {
        return (hdrToneMapperMode == HDR_TM_FAST) ? srgb_to_linear_fast(c) : srgb_to_linear(c);
    }
    return c * linearFormatScale(sourceColorSpace);
}

vec3 encodeDest(vec3 c)
{
    if (destColorSpace == CSP_HDR10_PQ) {
        // Native HDR games keep the exact encode, passthrough must not alter their image.
        return (autoHdrEnabled == 0) ? linear_to_pq(c) : encodeAutoHdrPq(max(c * 0.01, vec3(0.0)));
    }
    if (destColorSpace == CSP_HDR_HLG) return linear_to_hlg(c);
    if (destColorSpace == CSP_SDR_SRGB || destColorSpace == CSP_DISPLAY_P3_NONLINEAR) return linear_to_srgb(c);
    return c / linearFormatScale(destColorSpace);
}

const float SDR_WHITE_LINEAR = 2.03; // 203 nits / 100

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

// Highlight roll off of ITU-R BT.2390 (the EETF without black level lift): unchanged up to a knee, then a Hermite spline
// that ends at the display's peak where the game's peak was. Works on the brightest channel in PQ and scales the color, so
// hue and saturation stay.
vec3 bt2390RollOff(vec3 c, float displayPeak)
{
    float maxC     = max(c.r, max(c.g, c.b));
    float sourcePq = metrics.contentPeakPq;
    float maxLum   = linear_to_pq(vec3(displayPeak)).r / sourcePq;
    if (maxLum >= 1.0) return maxRgbPeakClamp(c, displayPeak); // the game stays within the display's peak
    float knee = 1.5 * maxLum - 0.5;
    float e    = linear_to_pq(vec3(maxC)).r / sourcePq;
    if (e <= knee) return maxRgbPeakClamp(c, displayPeak);

    float t      = min((e - knee) / (1.0 - knee), 1.0);
    float t2     = t * t;
    float t3     = t2 * t;
    float mapped = (2.0 * t3 - 3.0 * t2 + 1.0) * knee + (t3 - 2.0 * t2 + t) * (1.0 - knee) + (3.0 * t2 - 2.0 * t3) * maxLum;
    return max(c * (pq_to_linear(vec3(mapped * sourcePq)).r / maxC), vec3(0.0));
}

// PQ code of the brightest channel up to which a native HDR10 game is shown as it is: the knee of the roll off, or the
// display's peak when the game stays within it or highlights are clipped.
float unchangedUpToPq()
{
    float peakPq = linear_to_pq(vec3(hdrPeakNits * 0.01)).r;
    if (highlightClip != 0 || metrics.contentPeakPq <= peakPq) return peakPq;
    return 1.5 * peakPq - 0.5 * metrics.contentPeakPq;
}

void main()
{
    vec4 raw = textureLod(img, textureCoord, 0.0);

    // Scene Analysis Only on a HDR10 game: most pixels need no change, which the PQ code already tells. They skip the decode
    // and the encode, and stay bit exact.
    if (autoHdrEnabled == 0 && applyGain == 0 && sourceColorSpace == CSP_HDR10_PQ && destColorSpace == CSP_HDR10_PQ) {
        if (max(raw.r, max(raw.g, raw.b)) <= unchangedUpToPq()) {
            fragColor = vec4(max(raw.rgb, vec3(0.0)), raw.a);
            return;
        }
    }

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

    if (autoHdrEnabled == 1 && sourceColorSpace == CSP_SDR_SRGB) {
        linear = expandSdr(linear, dot(linear, getLumaCoeffs(destColorSpace)), 1.0);
    } else {
        // Native HDR path (HDR -> HDR)
        // Manual Calibration applies its gain. Passthrough (Scene Analysis Only) shows the game as it is. Highlights are then
        // fitted to the display, which changes nothing in a game that stays within the display's peak.
        if (applyGain == 1) linear *= metrics.targetWhite / SDR_WHITE_LINEAR;
        float displayPeak = hdrPeakNits * 0.01;
        linear = (highlightClip == 0) ? bt2390RollOff(linear, displayPeak) : maxRgbPeakClamp(linear, displayPeak);
    }

    vec3 encoded = encodeDest(linear);
    fragColor    = vec4(encoded, raw.a);
}
