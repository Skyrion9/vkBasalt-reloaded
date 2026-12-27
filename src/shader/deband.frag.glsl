#version 450
#extension GL_GOOGLE_include_directive : enable
#include "color_space.h"
#include "filter_math.h"

/**
Deband shader by haasn, modified and optimized for ReShade by JPulowski
https://github.com/haasn/gentoo-conf/blob/xor/home/nand/.mpv/shaders/deband-pre.glsl
Copyright (c) 2015 Niklas Haas
Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:
The above copyright notice and this permission notice shall be included in
all copies or substantial portions of the Software.
THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
*/

layout(set = 0, binding = 0) uniform sampler2D img;

layout(constant_id = 0) const float screenWidth         = 1920;
layout(constant_id = 1) const float screenHeight        = 1080;
layout(constant_id = 2) const float reverseScreenWidth  = 1.0 / 1920.0;
layout(constant_id = 3) const float reverseScreenHeight = 1.0 / 1080.0;
layout(constant_id = 4) const float debandAvgdiff       = 3.4;
layout(constant_id = 5) const float debandMaxdiff       = 31.5;
layout(constant_id = 6) const float debandMiddiff       = 3.3;
layout(constant_id = 7) const float range               = 16.0;
layout(constant_id = 8) const int iterations            = 3;

layout(location = 0) in vec2 texcoord;
layout(location = 0) out vec4 fragColor;

#include "hdr_output_begin.h"

vec3 decodeFetch(vec4 raw)
{
    return decodeToSpatial(raw.rgb);
}

#define textureLod0Offset(img, coord, offset) decodeFetch(textureLodOffset(img, coord, 0.0f, offset))
#define textureLod0(img, coord)               decodeFetch(textureLod(img, coord, 0.0f))

float rand(float x)
{
    return fract(x / 41.0);
}

float permute(float x)
{
    return mod(((34.0 * x + 1.0) * x), 289.0);
}

void analyze_pixels(
    vec3 ori,
    sampler2D tex,
    vec2 texcoord,
    vec2 _range,
    vec2 dir,
    out vec3 ref_avg,
    out vec3 ref_avg_diff,
    out vec3 ref_max_diff,
    out vec3 ref_mid_diff1,
    out vec3 ref_mid_diff2)
{
    // Sample at quarter-turn intervals around the source pixel
    // South-east
    vec3 ref      = textureLod0(tex, texcoord + _range * dir);
    vec3 diff     = abs(ori - ref);
    ref_max_diff  = diff;
    ref_avg       = ref;
    ref_mid_diff1 = ref;

    // North-west
    ref          = textureLod0(tex, texcoord + _range * -dir);
    diff         = abs(ori - ref);
    ref_max_diff = max(ref_max_diff, diff);
    ref_avg += ref;
    ref_mid_diff1 = abs(((ref_mid_diff1 + ref) * 0.5) - ori);

    // North-east
    ref          = textureLod0(tex, texcoord + _range * vec2(-dir.y, dir.x));
    diff         = abs(ori - ref);
    ref_max_diff = max(ref_max_diff, diff);
    ref_avg += ref;
    ref_mid_diff2 = ref;

    // South-west
    ref          = textureLod0(tex, texcoord + _range * vec2(dir.y, -dir.x));
    diff         = abs(ori - ref);
    ref_max_diff = max(ref_max_diff, diff);
    ref_avg += ref;
    ref_mid_diff2 = abs(((ref_mid_diff2 + ref) * 0.5) - ori);

    ref_avg *= 0.25; // Normalize avg
    ref_avg_diff = abs(ori - ref_avg);
}

void main()
{
    // Normalize thresholds to [0,1]. All three are 8 bit code values, as in upstream ReShade Deband 2.0.
    float avgdiff = debandAvgdiff / 255.0;
    float maxdiff = debandMaxdiff / 255.0;
    float middiff = debandMiddiff / 255.0;

    vec4 ori_alpha = textureLod(img, texcoord, 0.0f);
    vec3 ori       = decodeToSpatial(ori_alpha.rgb);

    // HDR adaptation luminance: scale thresholds so debanding works above SDR white
    float maxRGB  = max(ori.r, max(ori.g, ori.b));
    float hdrNorm = isHDR ? clamp(maxRGB, 0.18, 16.0) : 1.0;

    // 3 / threshold, so each selection factor below is one clamped multiply add.
    float invHdrNorm = isHDR ? 1.0 / hdrNorm : 1.0;
    float avgScale   = 3.0 / avgdiff * invHdrNorm;
    float maxScale   = 3.0 / maxdiff * invHdrNorm;
    float midScale   = 3.0 / middiff * invHdrNorm;

    const int drandom = 436;

    // Initialize the PRNG by hashing the position + a random uniform
    float h = permute(permute(permute(texcoord.x) + texcoord.y) + drandom / 32767.0);

    vec3 ref_avg;
    vec3 ref_avg_diff;
    vec3 ref_max_diff;
    vec3 ref_mid_diff1;
    vec3 ref_mid_diff2;
    // Running result. Each pass compares its (wider, looser) reference ring against the previous pass's output
    // and blends into it, so every iteration removes a bit more banding instead of only the last one counting.
    vec3 res = ori;

    // Compute a random angle
    float dir = rand(permute(h)) * 6.2831853;
    vec2 o    = vec2(cos(dir), sin(dir));

    for (int i = 1; i <= iterations; ++i) {
        // Compute a random distance
        float dist = rand(h) * range * i;
        vec2 pt    = dist * vec2(reverseScreenWidth, reverseScreenHeight);

        analyze_pixels(res, img, texcoord, pt, o, ref_avg, ref_avg_diff, ref_max_diff, ref_mid_diff1, ref_mid_diff2);

        float inv_i = 1.0 / float(i); // thresholds grow with the ring

        // Fuzzy logic based pixel selection
        vec3 factor = pow(
            clamp(3.0 - ref_avg_diff * (avgScale * inv_i), 0, 1) * clamp(3.0 - ref_max_diff * (maxScale * inv_i), 0, 1)
                * clamp(3.0 - ref_mid_diff1 * (midScale * inv_i), 0, 1)
                * clamp(3.0 - ref_mid_diff2 * (midScale * inv_i), 0, 1),
            vec3(0.1));

        res = mix(res, ref_avg, factor);
        h   = permute(h);
    }

    /*------------------------.
    | :: Ordered Dithering :: |
    '------------------------*/
    //Calculate grid position
    float grid_position =
        fract(dot(texcoord, (vec2(screenWidth, screenHeight) * vec2(1.0 / 16.0, 10.0 / 36.0)) + 0.25));

    //Calculate how big the shift should be: up to half a code value, of 8 bit in SDR and 10 bit in HDR
    float dither_shift = 0.25 / (isHDR ? 1023.0 : 255.0);

    //Shift the individual colors differently, thus making it even harder to see the dithering pattern
    vec3 dither_shift_RGB = vec3(dither_shift, -dither_shift, dither_shift);

    //modify shift acording to grid position.
    dither_shift_RGB = mix(2.0 * dither_shift_RGB, -2.0 * dither_shift_RGB, grid_position);

    // Encode back to target color space. Lower bound clamped, upper bound left to hardware/AutoHDR.
    // The shift is added to the encoded color: in linear light it would be far too strong next to black.
    vec3 encodedColor;
    if (isHDR && colorSpaceMode != CSP_HDR10_PQ && colorSpaceMode != CSP_HDR_HLG) {
        // Linear formats have no code values, a square root is close enough to how the eye sees steps
        vec3 root    = sign(res) * sqrt(abs(res)) + dither_shift_RGB;
        encodedColor = root * abs(root);
    } else {
        encodedColor = encodeFromSpatial(res) + dither_shift_RGB;
    }
    vec3 finalColor   = max(encodedColor, lowestColor(ori_alpha.rgb));
    fragColor         = vec4(finalColor, ori_alpha.a);
}

#include "hdr_output_end.h"
