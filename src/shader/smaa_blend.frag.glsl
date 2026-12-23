#version 450
#extension GL_GOOGLE_include_directive : require

layout(set = 0, binding = 1) uniform sampler2D edgesTex;
layout(set = 0, binding = 2) uniform sampler2D areaTex;
layout(set = 0, binding = 3) uniform sampler2D searchTex;

layout(location = 0) out vec4 fragColor;
layout(location = 0) in vec2 textureCoord;

#include "smaa_settings.h"

// Coordinate setup of the SMAA vertex shaders, done per pixel: a few additions cost less than interpolating the results.
#define SMAA_INCLUDE_VS 1
#define SMAA_INCLUDE_PS 1
#include "smaa.h"

void main()
{
    vec2 pixelCoord;
    vec4 offsets[3];
    SMAABlendingWeightCalculationVS(textureCoord, pixelCoord, offsets);
    fragColor =
        SMAABlendingWeightCalculationPS(textureCoord, pixelCoord, offsets, edgesTex, areaTex, searchTex, vec4(0.0));
}
