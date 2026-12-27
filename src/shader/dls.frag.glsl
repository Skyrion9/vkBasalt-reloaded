#version 450
#extension GL_GOOGLE_include_directive : enable
#include "color_space.h"
#include "precision16.h"
#include "filter_math.h"

/*
  Image sharpening filter from GeForce Experience. Provided by NVIDIA Corporation.
  
  Copyright 2019 Suketu J. Shah. All rights reserved.
  Redistribution and use in source and binary forms, with or without modification, are permitted provided
  that the following conditions are met:
    1. Redistributions of source code must retain the above copyright notice, this list of conditions
       and the following disclaimer.
    2. Redistributions in binary form must reproduce the above copyright notice, this list of conditions
       and the following disclaimer in the documentation and/or other materials provided with the distribution.
    3. Neither the name of the copyright holder nor the names of its contributors may be used to endorse
       or promote products derived from this software without specific prior written permission.
  THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS" AND ANY EXPRESS OR IMPLIED
  WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A
  PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE LIABLE FOR
  ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT
  LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
  INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR
  TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF
  ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
*/

layout(set = 0, binding = 0) uniform sampler2D img;

layout(constant_id = 0) const float sharpen = 0.5;
layout(constant_id = 1) const float denoise = 0.17;

layout(location = 0) in vec2 textureCoord;
layout(location = 0) out vec4 fragColor;

#include "hdr_output_begin.h"

#define textureLod0Offset(img, coord, offset) textureLodOffset(img, coord, 0.0f, offset)
#define textureLod0(img, coord)               textureLod(img, coord, 0.0f)

float GetLumaComponents(float r, float g, float b)
{
    // Y from JPEG spec
    return 0.299 * r + 0.587 * g + 0.114 * b;
}

float GetLuma(vec3 p)
{
    return GetLumaComponents(p.r, p.g, p.b);
}

float GetLuma(vec4 p)
{
    return GetLumaComponents(p.x, p.y, p.z);
}

float Square(float v)
{
    return v * v;
}

// highlight fall-off start (prevents halos and noise in bright areas)
#define kHighBlock 0.65
// offset reducing sharpening in the shadows
#define kLowBlock     (1.0 / 256.0)
#define kSharpnessMin (-1.0 / 14.0)
#define kSharpnessMax (-1.0 / 6.5)
#define kDenoiseMin   (0.001)
#define kDenoiseMax   (-0.1)

void main()
{
    //  e  d  h
    //  a (x) b
    //  g  c  f

    Taps3x3 taps = getTaps3x3(textureCoord);
    vec4 x_raw   = textureLod0(img, textureCoord);
    vec3 x     = decodeToSpatial(x_raw.rgb);

    vec3 a = decodeToSpatial(textureLod(img, vec2(taps.x.x, taps.y.y), 0.0).rgb);
    vec3 b = decodeToSpatial(textureLod(img, vec2(taps.x.z, taps.y.y), 0.0).rgb);
    vec3 c = decodeToSpatial(textureLod(img, vec2(taps.x.y, taps.y.z), 0.0).rgb);
    vec3 d = decodeToSpatial(textureLod(img, vec2(taps.x.y, taps.y.x), 0.0).rgb);

    vec3 e = decodeToSpatial(textureLod(img, vec2(taps.x.x, taps.y.x), 0.0).rgb);
    vec3 f = decodeToSpatial(textureLod(img, vec2(taps.x.z, taps.y.z), 0.0).rgb);
    vec3 g = decodeToSpatial(textureLod(img, vec2(taps.x.x, taps.y.z), 0.0).rgb);
    vec3 h = decodeToSpatial(textureLod(img, vec2(taps.x.z, taps.y.x), 0.0).rgb);

    float lx = GetLuma(x);

    float la = GetLuma(a);
    float lb = GetLuma(b);
    float lc = GetLuma(c);
    float ld = GetLuma(d);

    float le = GetLuma(e);
    float lf = GetLuma(f);
    float lg = GetLuma(g);
    float lh = GetLuma(h);

    // HDR adaptation luminance: reference level for threshold scaling. SDR -> 1.0 (no-op).
    float hdrNorm = isHDR ? clamp(lx, 0.18, 16.0) : 1.0;
    // plus min/max
    float npmin = min5(la, lb, lc, ld, lx);
    float npmax = max5(la, lb, lc, ld, lx);

    // compute "soft" local dynamic range: sum of 3x3 and plus shape. Upstream takes the average; the factor 2 is folded
    // into the constants below.
    float lmin2 = min5(npmin, le, lf, lg, lh) + npmin;
    float lmax2 = max5(npmax, le, lf, lg, lh) + npmax;

    // compute local contrast enhancement kernel, scale kLowBlock with hdrNorm so shadow protection adapts to HDR luminance
    float lw = lmin2 / (lmax2 + 2.0 * kLowBlock * hdrNorm);
    // Scale kHighBlock with hdrNorm so highlight fall-off adapts to HDR luminance
    float invHdrNorm = isHDR ? 1.0 / hdrNorm : 1.0;
    float hw         = Square(
        1.0 - Square(max(lmax2 * (0.5 / (1.0 - kHighBlock)) * invHdrNorm - kHighBlock / (1.0 - kHighBlock), 0.0)));

    // noise suppression
    // Note: Ensure that the denoiseFactor is in the range of (10, 1000) on the CPU-side prior to launching this shader.
    // For example, you can do so by adding these lines
    //      const float kDenoiseMin = 0.001f;
    //      const float kDenoiseMax = 0.1f;
    //      float kernelDenoise = 1.0 / (kDenoiseMin + (kDenoiseMax - kDenoiseMin) * min(max(denoise, 0.0), 1.0));
    // where kernelDenoise is the value to be passed in to this shader (the amount of noise suppression is inversely proportional to this value),
    //       denoise is the value chosen by the user, in the range (0, 1)
    const float kernelDenoise = 1.0 / (kDenoiseMin + (kDenoiseMax - kDenoiseMin) * denoise);
    const float nw            = Square((lmax2 - lmin2) * (0.5 * kernelDenoise));

    // pick conservative boost
    const float boost = min(min(lw, hw), nw);

    // run variable-sigma 3x3 sharpening convolution
    // Note: Ensure that the sharpenFactor is in the range of (-1.0/14.0, -1.0/6.5f) on the CPU-side prior to launching this shader.
    // For example, you can do so by adding these lines
    //      const float kSharpnessMin = -1.0 / 14.0;
    //      const float kSharpnessMax = -1.0 / 6.5f;
    //      float kernelSharpness = kSharpnessMin + (kSharpnessMax - kSharpnessMin) * min(max(sharpen, 0.0), 1.0);
    // where kernelSharpness is the value to be passed in to this shader,
    //       sharpen is the value chosen by the user, in the range (0, 1)
    const float kernelSharpness = kSharpnessMin + (kSharpnessMax - kSharpnessMin) * sharpen;
    const float k               = boost * kernelSharpness;

    float accum = lx + k * ((la + lb + lc + ld) + 0.5 * (le + lf + lg + lh));

    // normalize (divide the accumulator by the sum of convolution weights)
    accum /= 1.0 + 6.0 * k;

    // accumulator is in linear light space
    float delta = accum - lx;
    x.x += delta;
    x.y += delta;
    x.z += delta;

    // Encode back to target color space. Lower bound clamped, upper bound left to hardware/AutoHDR.
    vec3 encodedColor = encodeFromSpatial(x);
    vec3 finalColor   = max(encodedColor, lowestColor(x_raw.rgb));
    fragColor         = vec4(finalColor, x_raw.a);
}

#include "hdr_output_end.h"
