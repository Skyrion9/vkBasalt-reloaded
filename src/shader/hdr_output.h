#ifndef HDR_OUTPUT_GLSL
#define HDR_OUTPUT_GLSL

// Auto HDR conversion of an SDR color to HDR10 and the calibration of native HDR games, shared by the separate HDR pass
// (nit_calibration) and the effects that do it in their own shader when they run last (VKB_HDR_OUTPUT variants, see hdr_output_begin.h).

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
    float eyeStops;         // [8] For UI (unused in shader)
    float nativeGain;       // [9] For native HDR games: calibration and eye adaptation
}
metrics;

#define HDR_TM_QUALITY 0
#define HDR_TM_FAST    1

// Shifted down to avoid collision with colorSpaceMode (65535) from color_space.h
layout(constant_id = 65532) const int hdrToneMapperMode = HDR_TM_QUALITY;
layout(constant_id = 65531) const int hdrHighlights     = 1; // 0 compiles the highlight expansion out

// 0: the output is HDR10. Otherwise the output is encoded for the display with a 2.2 gamma, and this is the level a code of 1
// stands for (LogicalSwapchain::displayEncoded).
layout(constant_id = 65524) const float displayCodeNits = 0.0;

const mat3 MAT_709_TO_2020 = mat3(0.6274, 0.0691, 0.0164, 0.3293, 0.9195, 0.0880, 0.0433, 0.0114, 0.8956);

// For everything that is not decoded in hardware: 10 bit SDR sources and effects that convert to HDR themselves. Fitted for
// the smallest error after the PQ encode, so dark tones stay accurate: at most 2.2 of a 10 bit code value for greys. The
// coefficients add up to 1, because the highlight expansion amplifies any error at white.
vec3 srgb_to_linear_fast(vec3 c)
{
    return c * (c * (c * (c * (c * 0.998866489 - 2.35489833) + 2.18796758) + 0.0964869696) + 0.0715772918);
}

// Cheapest PQ encode, for the fast tone mapper: degree 5, off by up to 2.7 code values in dark tones. Black stays black.
vec3 pq_encode_fastest(vec3 c)
{
    vec3 t = clamp(log2(c), -28.0, 0.0);
    vec3 r = vec3(-1.3349397e-07);
    r      = r * t - 1.31389324e-05;
    r      = r * t - 4.26004117e-04;
    r      = r * t - 3.46501614e-03;
    r      = r * t + 6.6212751e-02;
    r      = r * t + 9.97392714e-01;
    return r;
}

// Units of 100 nits to what encodeAutoHdr takes
float autoHdrScale()
{
    return (displayCodeNits > 0.0) ? 100.0 / displayCodeNits : 0.01;
}

// c = nits / 10000 for HDR10, 1 = the brightest code for the display encoding. Not negative.
vec3 encodeAutoHdr(vec3 c)
{
    if (displayCodeNits > 0.0) return pow(min(c, vec3(1.0)), vec3(1.0 / 2.2));
    return (hdrToneMapperMode == HDR_TM_FAST) ? pq_encode_fastest(c) : pq_encode_fast(c);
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

// Fits the gain to the display when the midtone lift puts SDR white above the peak. Cutting off there made every color
// from the peak upwards equally bright, which erased the detail in bright areas. This curve keeps the full lift in dark
// tones, eases off with the brightest channel and puts SDR white exactly on the peak. The gain never falls below
// targetPeak, so nothing gets darker than with a white point at the peak. Up to the peak it changes nothing: the highlight
// expansion then ends at the peak at most. Scaling the whole color keeps hue and saturation; fading to grey instead turned
// bright skies white as soon as the white point came close to the peak.
float shoulderToPeak(float gain, vec3 linear)
{
    float excess = max(metrics.targetWhite - metrics.targetPeak, 0.0);
    float maxC   = max(linear.r, max(linear.g, linear.b));
    return gain * (metrics.targetPeak / (metrics.targetPeak + maxC * excess));
}

// linear: SDR color in the destination primaries, 1.0 = SDR white. luma: its luminance. The result is in units of
// 100 nits times scale, which folds a constant factor of the encode into the gain.
vec3 expandSdr(vec3 linear, float luma, float scale)
{
    // AutoHDR path (SDR -> HDR). Source is SDR. 1.0 in linear space = SDR white.
    float targetWhite = metrics.targetWhite;

    // SDR input keeps luma within 0 to 1, so every curve is luma times a gain that needs no division, and scaling the
    // color by that gain keeps its hue and saturation.
    if (hdrToneMapperMode == HDR_TM_FAST) {
        // Its own compression follows the luma, so saturated colors could still pass the peak. The shoulder catches those.
        float lifted = targetWhite + highlightExpansion(luma);
        float gain   = min(lifted - luma * metrics.fastCompression, shoulderToPeak(lifted, linear)) * scale;
        linear       = mix(vec3(luma * gain), linear * gain, 1.0 - 0.10 * (luma * luma));
    } else {
        // Midtones stay proportional to the game's image while SDR white fits below the display peak, so contrast and edges
        // around bright objects are preserved.
        linear *= shoulderToPeak(targetWhite + highlightExpansion(luma), linear) * scale;
    }
    return linear;
}

// Gamma encoded SDR color of an effect to code values of the output. The clamp is what writing to an 8 bit image did before.
vec3 sdrToHdr10(vec3 c)
{
    c           = clamp(c, 0.0, 1.0);
    vec3 linear = (hdrToneMapperMode == HDR_TM_FAST) ? srgb_to_linear_fast(c) : srgb_to_linear(c);
    linear      = MAT_709_TO_2020 * linear;
    return encodeAutoHdr(expandSdr(linear, dot(linear, LUMA_REC2020), autoHdrScale()));
}

// Native HDR games: the calibration gain and fitting highlights to the display.
layout(constant_id = 65527) const float hdrPeakNits = 1000.0;
layout(constant_id = 65526) const int applyGain     = 1; // 0=the game as it is, 1=apply metrics.nativeGain
layout(constant_id = 65525) const int highlightClip = 0; // above the display peak: 0=BT.2390 roll off, 1=clip

const float SDR_WHITE_LINEAR = 2.03; // 203 nits / 100

vec3 maxRgbPeakClamp(vec3 c, float peakLinear)
{
    float maxC  = max(c.r, max(c.g, c.b));
    float scale = min(peakLinear / max(maxC, 0.0001), 1.0);
    return c * scale; // the negative parts of scRGB are colors outside of sRGB, they stay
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
    return c * (pq_to_linear(vec3(mapped * sourcePq)).r / maxC);
}

// PQ code of the brightest channel up to which a native HDR10 game is shown as it is: the knee of the roll off, or the
// display's peak when the game stays within it or highlights are clipped.
float unchangedUpToPq()
{
    float peakPq = linear_to_pq(vec3(hdrPeakNits * 0.01)).r;
    if (highlightClip != 0 || metrics.contentPeakPq <= peakPq) return peakPq;
    return 1.5 * peakPq - 0.5 * metrics.contentPeakPq;
}

// First the brightness of Manual Calibration and the eye adaptation. The result is then fitted to the display, which changes
// nothing in a game that stays within the display's peak.
vec3 fitNativeHdr(vec3 linear)
{
    if (applyGain == 1) linear *= metrics.nativeGain;
    float displayPeak = hdrPeakNits * 0.01;
    return (highlightClip == 0) ? bt2390RollOff(linear, displayPeak) : maxRgbPeakClamp(linear, displayPeak);
}

// For pixels that change anyway. The error stays below a quarter of a 10 bit code value.
vec3 decodeNativePq(vec3 c)
{
    return (hdrFastPq != 0) ? pq_to_linear_fast(c) : pq_to_linear(c);
}

// HDR10 code values of a native HDR10 game to the ones of the output.
vec3 calibrateHdr10(vec3 c)
{
    if (displayCodeNits > 0.0) return encodeAutoHdr(max(fitNativeHdr(decodeNativePq(c)) * autoHdrScale(), vec3(0.0)));

    // Without a gain most pixels need no change, which the PQ code already tells. They skip the decode and the encode, and
    // stay bit exact. The eye adaptation has none in scenes of normal brightness.
    bool noGain = applyGain == 0 || metrics.nativeGain == 1.0;
    if (noGain && max(c.r, max(c.g, c.b)) <= unchangedUpToPq()) return c;
    return linear_to_pq(fitNativeHdr(decodeNativePq(c)));
}

// scRGB of a native HDR game to the output, which is scRGB as well or encoded for the display.
vec3 calibrateScrgb(vec3 c)
{
    float scale = linearFormatScale(CSP_HDR_SCRGB);
    if (displayCodeNits > 0.0)
        return encodeAutoHdr(max(fitNativeHdr(MAT_709_TO_2020 * (c * scale)) * autoHdrScale(), vec3(0.0)));
    return fitNativeHdr(c * scale) / scale;
}

// Output of an effect that runs last to code values of the HDR output. Effects keep their input's color space, so in a native
// HDR game it is already HDR. The clamp of PQ is what writing to a UNORM image in between did.
vec3 effectToHdrOutput(vec3 c)
{
    if (colorSpaceMode == CSP_HDR10_PQ) return calibrateHdr10(clamp(c, 0.0, 1.0));
    if (colorSpaceMode == CSP_HDR_SCRGB) return calibrateScrgb(c);
    return sdrToHdr10(c);
}

#endif
