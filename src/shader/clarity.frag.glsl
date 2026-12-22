#version 450
#extension GL_GOOGLE_include_directive : enable
#include "color_space.h"
#include "precision16.h"

// clarity inspired optimized single-pass cross-convolution contrast
// pure 9-tap architecture with gaussian bilateral weights and  smooth transitions

layout(set = 0, binding = 0) uniform sampler2D img;

layout(constant_id = 0) const float radius         = 2.0;
layout(constant_id = 1) const float offset         = 1.5;
layout(constant_id = 2) const float strength       = 1.0;
layout(constant_id = 3) const int blendMode        = 1;
layout(constant_id = 4) const int blendIfDark      = 40;
layout(constant_id = 5) const int blendIfLight     = 220;
layout(constant_id = 6) const float edgeThreshLow  = 0.05;
layout(constant_id = 7) const float edgeThreshHigh = 0.25;
layout(constant_id = 8) const int enableDithering  = 1;
layout(constant_id = 9) const float step1_x        = 0.0;
layout(constant_id = 10) const float step1_y       = 0.0;
layout(constant_id = 11) const float step2_x       = 0.0;
layout(constant_id = 12) const float step2_y       = 0.0;

layout(location = 0) in vec2 textureCoord;
layout(location = 0) out vec4 fragColor;

#include "hdr_output_begin.h"

#define BILATERAL_WEIGHT(diff)           (1.0 - smoothstep(edgeThreshLow, edgeThreshHigh, abs(diff)))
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

    // phase 1: clarity wide fetches (8 taps)
    float h1_raw = getLuma(decodeToSpatial(textureLod(img, textureCoord + vec2(step1_x, 0.0), 0.0).rgb));
    float h2_raw = getLuma(decodeToSpatial(textureLod(img, textureCoord - vec2(step1_x, 0.0), 0.0).rgb));
    float h3_raw = getLuma(decodeToSpatial(textureLod(img, textureCoord + vec2(step2_x, 0.0), 0.0).rgb));
    float h4_raw = getLuma(decodeToSpatial(textureLod(img, textureCoord - vec2(step2_x, 0.0), 0.0).rgb));

    float v1_raw = getLuma(decodeToSpatial(textureLod(img, textureCoord + vec2(0.0, step1_y), 0.0).rgb));
    float v2_raw = getLuma(decodeToSpatial(textureLod(img, textureCoord - vec2(0.0, step1_y), 0.0).rgb));
    float v3_raw = getLuma(decodeToSpatial(textureLod(img, textureCoord + vec2(0.0, step2_y), 0.0).rgb));
    float v4_raw = getLuma(decodeToSpatial(textureLod(img, textureCoord - vec2(0.0, step2_y), 0.0).rgb));

    // phase 2: bilateral delta accumulation
#ifdef VKB_FP16
    // Thresholds are spec constants, so 1 / (high - low) folds at pipeline creation.
    hfloat hThreshLow      = hfloat(edgeThreshLow);
    hfloat hInvThreshRange = hfloat(1.0 / max(edgeThreshHigh - edgeThreshLow, 0.0001));
    hvec4 dStep1           = hvec4(lE - vec4(h1_raw, h2_raw, v1_raw, v2_raw));
    hvec4 dStep2           = hvec4(lE - vec4(h3_raw, h4_raw, v3_raw, v4_raw));
    float diff = float(dot(bilateralDiff4(dStep1, hThreshLow, hInvThreshRange), hvec4(H(0.16)))
                       + dot(bilateralDiff4(dStep2, hThreshLow, hInvThreshRange), hvec4(H(0.04))));
#else
    float diff =
        (BILATERAL_DIFF(h1_raw, 0.16) + BILATERAL_DIFF(h2_raw, 0.16) + BILATERAL_DIFF(v1_raw, 0.16)
         + BILATERAL_DIFF(v2_raw, 0.16) + BILATERAL_DIFF(h3_raw, 0.04) + BILATERAL_DIFF(h4_raw, 0.04)
         + BILATERAL_DIFF(v3_raw, 0.04) + BILATERAL_DIFF(v4_raw, 0.04));
#endif

    // phase 3: clarity gates and s-curve
    diff *= smoothstep(0.006 * hdrNorm, 0.018 * hdrNorm, abs(diff));

    float distFromMidSq;
    if (isHDR) {
        float shadowProtect = smoothstep(0.0, 0.18, lE);
        diff *= shadowProtect;
        distFromMidSq = 0.0;
    } else {
        distFromMidSq = (lE - 0.5) * (lE - 0.5);
    }
    float extremesMask = clamp(1.0 - distFromMidSq * 4.0, 0.0, 1.0);
    diff *= extremesMask;

    diff = clamp(diff, -0.02 * hdrNorm, 0.15 * hdrNorm);

    float blendMask = clamp(0.5 + diff / hdrNorm, 0.0, 1.0);
    float sharpLuma = applyBlendMode(lE, blendMask, hdrNorm);

    if (blendIfDark > 0 || blendIfLight < 255) {
        float blendIfD = ((float(blendIfDark) / 255.0) + 0.0001) * hdrNorm;
        float blendIfL = ((float(blendIfLight) / 255.0) - 0.0001) * hdrNorm;

        float mixVal = lE;
        float mask   = 1.0;
        if (blendIfDark > 0) mask = smoothstep(blendIfD * 0.8, blendIfD * 1.2, mixVal);
        if (blendIfLight < 255) mask *= 1.0 - smoothstep(blendIfL * 0.8, blendIfL * 1.2, mixVal);
        sharpLuma = mix(lE, sharpLuma, mask);
    }

    // phase 4: final composite and dithering
    float lumaScale = (lE > 0.0001) ? mix(lE, sharpLuma, strength) / lE : 1.0;
    vec3 finalColor = e * lumaScale;

    if (enableDithering == 1) {
        uint hash = uint(gl_FragCoord.x) * 1973u + uint(gl_FragCoord.y) * 9277u;
        hash      = (hash ^ (hash >> 16)) * 2654435769u;

        float dither      = float(hash & 255u) * 0.0039215686;
        float ditherScale = isHDR ? 0.15 : 1.0;
        finalColor += (dither - 0.5) * 0.0039215686 * min(hdrNorm, 1.0) * ditherScale;
    }

    // Encode back to target color space. Lower bound clamped, upper bound left to hardware/AutoHDR.
    vec3 encodedColor = encodeFromSpatial(finalColor);
    vec3 outColor     = max(encodedColor, 0.0);
    fragColor         = vec4(outColor, centerColor.a);
}

#include "hdr_output_end.h"
