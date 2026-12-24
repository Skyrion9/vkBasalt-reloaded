#version 450
#extension GL_GOOGLE_include_directive : enable
#include "color_space.h"

layout(local_size_x = 16, local_size_y = 16, local_size_z = 1) in;

// No format: it is the game's own one, mostly 8 or 10 bit UNORM. A different declared format makes every write undefined.
layout(set = 0, binding = 0) writeonly uniform image2D outImage;

layout(set = 0, binding = 1) uniform UboData
{
    float peakNits;
    float windowSize; // Area percentage (e.g., 0.10 for 10%)
    int patternType;
    int padding;
}
pc;

void main()
{
    ivec2 pos  = ivec2(gl_GlobalInvocationID.xy);
    ivec2 size = imageSize(outImage);
    if (pos.x >= size.x || pos.y >= size.y) return;

    vec2 uv = vec2(pos) / vec2(size);

    // Calculate window dimensions for target APL area
    float halfW   = sqrt(pc.windowSize) / 2.0;
    bool inWindow = abs(uv.x - 0.5) < halfW && abs(uv.y - 0.5) < halfW;

    float lumaNits = 0.0;

    if (pc.patternType == 0) { // 10% APL Pattern
        lumaNits = inWindow ? (pc.peakNits * 0.95) : (pc.peakNits * 0.05);
    } else if (pc.patternType == 1) { // Flat 100%
        lumaNits = pc.peakNits;
    } else if (pc.patternType == 2) { // Flat 5%
        lumaNits = pc.peakNits * 0.05;
    }

    // As PQ whatever the game's format is, because only PQ fits every level into an 8 bit image. The HDR pass knows about it
    // (debugPattern in nit_calibration.frag.glsl) and shows these nits without any tone mapping.
    imageStore(outImage, pos, vec4(linear_to_pq(vec3(lumaNits / 100.0)), 1.0));
}
