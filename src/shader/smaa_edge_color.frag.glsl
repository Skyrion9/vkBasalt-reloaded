#version 450
#extension GL_GOOGLE_include_directive : enable
#include "smaa_settings.h"
#include "color_space.h"

layout(set = 0, binding = 0) uniform sampler2D colorImg;

layout(location = 0) out vec4 fragColor;
layout(location = 0) in vec2 textureCoord;

vec4 SMAADecodeFetch(vec4 raw)
{
    // Map HDR nits into a perceptual [0, ~1] range so SMAA's color delta thresholds work correctly.
    // For SDR, getEdgeColor passes through the gamma spatial color unchanged.
    return vec4(getEdgeColor(decodeToSpatial(raw.rgb)), raw.a);
}

#define SMAASamplePointColor(tex, coord)     SMAADecodeFetch(textureLod(tex, coord, 0.0))
#define SMAASampleLevelZeroColor(tex, coord) SMAADecodeFetch(textureLod(tex, coord, 0.0))

// Coordinate setup of the SMAA vertex shaders, done per pixel: a few additions cost less than interpolating the results.
#define SMAA_INCLUDE_VS 1
#define SMAA_INCLUDE_PS 1
#include "smaa.h"

void main()
{
    vec4 offsets[3];
    SMAAEdgeDetectionVS(textureCoord, offsets);
    fragColor = vec4(SMAAColorEdgeDetectionPS(textureCoord, offsets, colorImg), 0.0, 0.0);
}
