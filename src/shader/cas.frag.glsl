#version 450
#extension GL_GOOGLE_include_directive : enable
#include "color_space.h"
#include "precision16.h"
#include "filter_math.h"

// LICENSE
// =======
// Copyright (c) 2017-2019 Advanced Micro Devices, Inc. All rights reserved.
// -------
// Permission is hereby granted, free of charge, to any person obtaining a copy of this software and associated documentation
// files (the "Software"), to deal in the Software without restriction, including without limitation the rights to use, copy,
// modify, merge, publish, distribute, sublicense, and/or sell copies of the Software, and to permit persons to whom the
// Software is furnished to do so, subject to the following conditions:
// -------
// The above copyright notice and this permission notice shall be included in all copies or substantial portions of the
// Software.
// -------
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE
// WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.  IN NO EVENT SHALL THE AUTHORS OR
// COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE,
// ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE

// AMD FidelityFX CAS - Algebraically Reduced & Optimized

layout(set = 0, binding = 0) uniform sampler2D img;

layout(constant_id = 0) const float sharpness     = 0.4;
layout(constant_id = 1) const float contrastLimit = 0.0; // Suppresses sharpening in low contrast/noisy areas

layout(location = 0) in vec2 textureCoord;
layout(location = 0) out vec4 fragColor;

#include "hdr_output_begin.h"

#ifdef VKB_FP16
// SDR only: decode/encode are identities there and 8 bit gamma texels are exact enough in half, so the whole filter
// runs packed and the fetches can return half directly (no conversions). HDR keeps the float path below.
void casHalf()
{
    Taps3x3 taps    = getTaps3x3(textureCoord);
    vec4 inputColor = textureLod(img, textureCoord, 0.0);
    hvec3 e         = hvec3(inputColor.rgb);
    hvec3 a         = hvec3(textureLod(img, vec2(taps.x.x, taps.y.x), 0.0).rgb);
    hvec3 b         = hvec3(textureLod(img, vec2(taps.x.y, taps.y.x), 0.0).rgb);
    hvec3 c         = hvec3(textureLod(img, vec2(taps.x.z, taps.y.x), 0.0).rgb);
    hvec3 d         = hvec3(textureLod(img, vec2(taps.x.x, taps.y.y), 0.0).rgb);
    hvec3 f         = hvec3(textureLod(img, vec2(taps.x.z, taps.y.y), 0.0).rgb);
    hvec3 g         = hvec3(textureLod(img, vec2(taps.x.x, taps.y.z), 0.0).rgb);
    hvec3 h         = hvec3(textureLod(img, vec2(taps.x.y, taps.y.z), 0.0).rgb);
    hvec3 i         = hvec3(textureLod(img, vec2(taps.x.z, taps.y.z), 0.0).rgb);

    hvec3 mnRGB     = min(min(min(d, e), min(f, b)), h);
    hvec3 mnRGB2    = min(min(min(mnRGB, a), min(g, c)), i);
    hvec3 trueMnRGB = mnRGB2;
    mnRGB += mnRGB2;

    hvec3 mxRGB     = max(max(max(d, e), max(f, b)), h);
    hvec3 mxRGB2    = max(max(max(mxRGB, a), max(g, c)), i);
    hvec3 trueMxRGB = mxRGB2;
    mxRGB += mxRGB2;

    hvec3 ampRGB    = clamp(min(mnRGB, H(2.0) - mxRGB) / max(mxRGB, hvec3(H(0.0001))), H(0.0), H(1.0));
    hvec3 invAmp    = inversesqrt(max(ampRGB, hvec3(H(0.0001))));
    hvec3 P         = invAmp * hfloat(8.0 - 3.0 * sharpness);
    hvec3 window    = (b + d) + (f + h);
    hvec3 sharpened = (e * P - window) / (P - H(4.0));

    hfloat limitMask = H(1.0);
    if (contrastLimit > 0.0) {
        hvec3 localContrast = trueMxRGB - trueMnRGB;
        hfloat maxContrast  = max(max(localContrast.r, localContrast.g), localContrast.b);
        hfloat thresh       = hfloat(contrastLimit);
        limitMask           = smoothstep(thresh * H(0.25), thresh, maxContrast);
    }

    fragColor = vec4(max(vec3(mix(e, sharpened, limitMask)), 0.0), inputColor.a);
}
#endif

void main()
{
#ifdef VKB_FP16
    if (!isHDR) {
        casHalf();
        return;
    }
#endif
    // fetch a 3x3 neighborhood around the pixel 'e',
    //  a b c
    //  d(e)f
    //  g h i
    Taps3x3 taps    = getTaps3x3(textureCoord);
    vec4 inputColor = textureLod(img, textureCoord, 0.0);
    vec3 e          = decodeToSpatial(inputColor.rgb);

    // Hardware-accelerated offset fetches
    vec3 a = decodeToSpatial(textureLod(img, vec2(taps.x.x, taps.y.x), 0.0).rgb);
    vec3 b = decodeToSpatial(textureLod(img, vec2(taps.x.y, taps.y.x), 0.0).rgb);
    vec3 c = decodeToSpatial(textureLod(img, vec2(taps.x.z, taps.y.x), 0.0).rgb);
    vec3 d = decodeToSpatial(textureLod(img, vec2(taps.x.x, taps.y.y), 0.0).rgb);
    vec3 f = decodeToSpatial(textureLod(img, vec2(taps.x.z, taps.y.y), 0.0).rgb);
    vec3 g = decodeToSpatial(textureLod(img, vec2(taps.x.x, taps.y.z), 0.0).rgb);
    vec3 h = decodeToSpatial(textureLod(img, vec2(taps.x.y, taps.y.z), 0.0).rgb);
    vec3 i = decodeToSpatial(textureLod(img, vec2(taps.x.z, taps.y.z), 0.0).rgb);

    // AMD's intentional "soft min/max" bias.
    // Soft min and max.
    //  a b c             b
    //  d e f * 0.5  +  d e f * 0.5
    //  g h i             h
    vec3 mnRGB     = min5(d, e, f, b, h);
    vec3 mnRGB2    = min5(mnRGB, a, g, c, i);
    vec3 trueMnRGB = mnRGB2;
    mnRGB += mnRGB2;

    vec3 mxRGB     = max5(d, e, f, b, h);
    vec3 mxRGB2    = max5(mxRGB, a, g, c, i);
    vec3 trueMxRGB = mxRGB2;
    mxRGB += mxRGB2;

    // SDR formula uses absolute headroom (2.0 - mxRGB) which collapses to 0 when mxRGB > 2.0.
    // Use a scale invariant local contrast ratio for HDR.
    vec3 ampRGB;
    if (isHDR) {
        ampRGB = clamp(mnRGB / max(mxRGB, vec3(0.0001)), 0.0, 1.0);
    } else {
        ampRGB = clamp(min(mnRGB, 2.0 - mxRGB) / max(mxRGB, vec3(0.0001)), 0.0, 1.0);
    }

    float peak = 8.0 - 3.0 * sharpness;

    //                          0 w 0
    //  Filter shape:           w 1 w
    //                          0 w 0

    // Prevent divide-by-zero in inversesqrt
    vec3 invAmp = inversesqrt(max(ampRGB, vec3(0.0001)));

    // ALGEBRAIC REDUCTION:
    // P is always >= 5.0, so (P - 4.0) is always >= 1.0. Perfectly stable.
    vec3 P      = invAmp * peak;
    vec3 window = (b + d) + (f + h);

    // P is always >= 5.0, so (P - 4.0) is always >= 1.0. No divide-by-zero possible.
    vec3 sharpened = (e * P - window) / (P - 4.0);

    // In linear light the filter turns a pixel black that is only 1.5 stops darker than its neighbors, or less with more
    // sharpness. In the gamma space of SDR that takes far more contrast, this limit keeps HDR close to it.
    if (isHDR) {
        vec3 lowest = trueMnRGB * 0.25;
        if (isLinearFormat(colorSpaceMode)) lowest = min(lowest, trueMnRGB); // can be negative there
        sharpened = max(sharpened, lowest);
    }

    float limitMask = 1.0;
    if (contrastLimit > 0.0) {
        vec3 localContrast = trueMxRGB - trueMnRGB;
        float maxContrast  = max(max(localContrast.r, localContrast.g), localContrast.b);
        float refLuma      = (isHDR) ? max(max(trueMxRGB.r, trueMxRGB.g), trueMxRGB.b) : 1.0;
        float thresh       = contrastLimit * refLuma;
        limitMask          = smoothstep(thresh * 0.25, thresh, maxContrast);
    }

    vec3 outColor = mix(e, sharpened, limitMask);

    // Encode back to target color space. Lower bound clamped, upper bound left to hardware/AutoHDR.
    vec3 encodedColor = encodeFromSpatial(outColor);
    vec3 finalColor   = max(encodedColor, lowestColor(inputColor.rgb));
    fragColor         = vec4(finalColor, inputColor.a);
}

#include "hdr_output_end.h"
