#ifndef HDR_OUTPUT_GLSL
#define HDR_OUTPUT_GLSL

// Auto HDR conversion of an SDR color to HDR10, shared by the separate HDR pass (nit_calibration) and the effects that
// convert in their own shader when they run last (VKB_HDR_OUTPUT variants, see hdr_output_begin.h).

// Descriptor set of the metrics, the one after the effect's own sets.
#ifndef HDR_METRICS_SET
#define HDR_METRICS_SET 1
#endif

layout(set = HDR_METRICS_SET, binding = 0) readonly buffer AdaptiveMetrics
{
    float targetWhite;   // [0] For tone mapper
    float targetPeak;    // [1] For tone mapper
    float intensity;     // [2] For tone mapper
    float measuredWhite; // [3] For UI (unused in shader)
    float measuredPeak;  // [4] For UI (unused in shader)
    float contentPeakPq;    // [5] For the native HDR roll off, the game's peak after the calibration gain, PQ encoded
    float fastCompression;  // [6] For the fast tone mapper, targetWhite^2 / (4 * targetPeak)
    float highlightGain;    // [7] Extra gain of SDR white over targetWhite
}
metrics;

#define HDR_TM_QUALITY 0
#define HDR_TM_FAST    1

// Shifted down to avoid collision with colorSpaceMode (65535) from color_space.h
layout(constant_id = 65532) const int hdrToneMapperMode = HDR_TM_QUALITY;
layout(constant_id = 65531) const int hdrHighlights     = 1; // 0 compiles the highlight expansion out

const mat3 MAT_709_TO_2020 = mat3(0.6274, 0.0691, 0.0164, 0.3293, 0.9195, 0.0880, 0.0433, 0.0114, 0.8956);

// Only for sources without hardware decode (10 bit SDR). Fitted for the smallest error after the PQ encode, so dark tones
// stay accurate: at most 2.8 of a 10 bit code value at 203 nits white.
vec3 srgb_to_linear_fast(vec3 c)
{
    return c * (c * (c * (c * -0.686604302 + 1.38279065) + 0.209769925) + 0.0685435086);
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

vec3 encodeAutoHdrPq(vec3 c)
{
    return (hdrToneMapperMode == HDR_TM_FAST) ? linear_to_pq_fastest(c) : linear_to_pq_fast(c);
}

// Highlight expansion: extra gain that starts at HIGHLIGHT_START (sRGB code 124, so midtones and faces keep their
// brightness) and grows with the square up to metrics.highlightGain at white, without a visible kink.
const float HIGHLIGHT_START = 0.2;
float highlightExpansion(float luma)
{
    if (hdrHighlights == 0) return 0.0;
    float t = max(luma - HIGHLIGHT_START, 0.0) / (1.0 - HIGHLIGHT_START);
    return metrics.highlightGain * t * t;
}

// Caps the gain where the brightest channel reaches the display peak. Lowering the brightness keeps hue and saturation;
// fading to grey instead turned bright skies white as soon as the white point came close to the peak.
float limitToPeak(float gain, vec3 linear)
{
    return min(gain, metrics.targetPeak / max(max(linear.r, max(linear.g, linear.b)), 0.0001));
}

// linear: SDR color in the destination primaries, 1.0 = SDR white. luma: its luminance.
vec3 expandSdr(vec3 linear, float luma)
{
    // AutoHDR path (SDR -> HDR). Source is SDR. 1.0 in linear space = SDR white.
    float targetWhite = metrics.targetWhite;

    // SDR input keeps luma within 0 to 1, so every curve is luma times a gain that needs no division, and scaling the
    // color by that gain keeps its hue and saturation.
    if (hdrToneMapperMode == HDR_TM_FAST) {
        float gain = targetWhite - luma * metrics.fastCompression + highlightExpansion(luma);
        gain       = limitToPeak(gain, linear);
        linear     = mix(vec3(luma * gain), linear * gain, 1.0 - 0.10 * (luma * luma));
    } else {
        // Midtones stay proportional to the game's image, so contrast and edges around bright objects are preserved.
        linear *= limitToPeak(targetWhite + highlightExpansion(luma), linear);
    }
    return linear;
}

// Gamma encoded SDR color of an effect to HDR10 code values. The clamp is what writing to an 8 bit image did before.
vec3 sdrToHdr10(vec3 c)
{
    c           = clamp(c, 0.0, 1.0);
    vec3 linear = (hdrToneMapperMode == HDR_TM_FAST) ? srgb_to_linear_fast(c) : srgb_to_linear(c);
    linear      = MAT_709_TO_2020 * linear;
    return encodeAutoHdrPq(expandSdr(linear, dot(linear, LUMA_REC2020)));
}

#endif
