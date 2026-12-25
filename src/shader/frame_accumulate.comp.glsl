#version 450
#extension GL_GOOGLE_include_directive : enable
#include "color_space.h"

// Frame Analyzer Accumulate Pass: counts the pixels of one image into the buffers of the three scopes.
// It is recorded twice per frame, for the game's image before the effects and for the presented one. Both are put on the same
// axis, so that switching between them shows what the layer changed.

layout(local_size_x = 16, local_size_y = 16, local_size_z = 1) in;

layout(set = 0, binding = 0) uniform sampler2D inputImage;
layout(set = 0, binding = 1) buffer HistBuffer
{
    uint histData[1024]; // red, green, blue, luminance
};
layout(set = 0, binding = 2) buffer WaveBuffer
{
    uint waveData[65536]; // row = level, 0 is black
};
layout(set = 0, binding = 3) buffer VecBuffer
{
    uint vecData[65536];
};
layout(set = 0, binding = 4) readonly buffer Control
{
    uint shownSource; // 0 = scopes are not on screen
};

layout(constant_id = 0) const uint width          = 1920;
layout(constant_id = 1) const uint height         = 1080;
layout(constant_id = 2) const int hardwareDecoded = 0; // 1 = the input view is _SRGB, texels arrive linear
layout(constant_id = 3) const uint passSource     = 1; // which image this pass counts
layout(constant_id = 4) const float whiteNits     = 203.0;
layout(constant_id = 5) const float topNits       = 0.0; // end of the HDR axis (PQ, BT.2020), 0 = SDR axis (sRGB code values)
layout(constant_id = 6) const float codeNits      = 0.0; // CSP_DISPLAY_GAMMA22: level of a code of 1.0
layout(constant_id = 7) const float chromaZoom    = 1.0;

// Units of 100 nits on the HDR axis, 1.0 = white on the SDR axis
vec3 decodeForScopes(vec3 c)
{
    if (colorSpaceMode == CSP_DISPLAY_GAMMA22) return pow(c, vec3(2.2)) * (codeNits / 100.0);
    vec3 linear = (hardwareDecoded == 1) ? c : decodeToLinear(c);
    linear *= linearFormatScale(colorSpaceMode);
    if (topNits > 0.0 && !isHDR) linear *= whiteNits / 100.0;
    return linear;
}

vec3 toAxis(vec3 linear)
{
    if (topNits <= 0.0) return linear_to_srgb(clamp(linear, 0.0, 1.0));
    return clamp(linear_to_pq(linear) / linear_to_pq(vec3(topNits / 100.0)).x, 0.0, 1.0);
}

void main()
{
    if (shownSource != passSource) return;

    ivec2 pixel = ivec2(gl_GlobalInvocationID.xy);
    if (pixel.x >= int(width) || pixel.y >= int(height)) return;

    vec3 linear     = decodeForScopes(texelFetch(inputImage, pixel, 0).rgb);
    float luminance = dot(linear, getLumaCoeffs(colorSpaceMode));

    vec3 axisLuma = getLumaCoeffs(colorSpaceMode);
    if (topNits > 0.0) {
        axisLuma = LUMA_REC2020;
        if (getPrimaries(colorSpaceMode) == PRIMARIES_P3) linear = p3_to_rec709(linear);
        if (getPrimaries(colorSpaceMode) != PRIMARIES_REC2020) linear = rec709_to_rec2020(linear);
    }
    vec3 encoded = toAxis(linear);
    float level  = toAxis(vec3(luminance)).x;

    uvec3 bins    = uvec3(encoded * 255.0 + 0.5);
    uint levelBin = uint(level * 255.0 + 0.5);
    atomicAdd(histData[bins.r], 1u);
    atomicAdd(histData[256u + bins.g], 1u);
    atomicAdd(histData[512u + bins.b], 1u);
    atomicAdd(histData[768u + levelBin], 1u);

    uint waveX = uint(pixel.x) * 256u / width;
    atomicAdd(waveData[levelBin * 256u + waveX], 1u);

    // Cb to the right, Cr up. FrameAnalyzer::Axis::chroma places the marks the same way.
    float luma  = dot(encoded, axisLuma);
    vec2 chroma = vec2((encoded.b - luma) / (2.0 * (1.0 - axisLuma.b)), (encoded.r - luma) / (2.0 * (1.0 - axisLuma.r)));
    uvec2 cell  = uvec2(clamp(vec2(0.5, 0.5) + vec2(chroma.x, -chroma.y) * chromaZoom, 0.0, 1.0) * 255.0 + 0.5);
    atomicAdd(vecData[cell.y * 256u + cell.x], 1u);
}
