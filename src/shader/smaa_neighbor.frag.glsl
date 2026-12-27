#version 450
#extension GL_GOOGLE_include_directive : enable
#include "smaa_settings.h"
#include "color_space.h"
#include "precision16.h"

layout(set = 0, binding = 0) uniform sampler2D colorImg;
layout(set = 0, binding = 4) uniform sampler2D blendTex;

layout(location = 0) out vec4 fragColor;
layout(location = 0) in vec2 textureCoord;

#define CLARITY_INPUT colorImg
#include "hdr_output_begin.h"

vec4 SMAADecodeFetch(vec4 raw)
{
    return vec4(decodeToSpatial(raw.rgb), raw.a);
}

#define SMAASamplePointColor(tex, coord)     SMAADecodeFetch(textureLod(tex, coord, 0.0))
#define SMAASampleLevelZeroColor(tex, coord) SMAADecodeFetch(textureLod(tex, coord, 0.0))

// Coordinate setup of the SMAA vertex shaders, done per pixel: a few additions cost less than interpolating the results.
#define SMAA_INCLUDE_VS 1
#define SMAA_INCLUDE_PS 1
#include "smaa.h"

void main()
{
    vec4 offset;
    SMAANeighborhoodBlendingVS(textureCoord, offset);
    vec4 smaaColor = SMAANeighborhoodBlendingPS(textureCoord, offset, colorImg, blendTex);

    // Encode back to target color space. Lower bound clamped, upper bound left to hardware/AutoHDR.
    vec3 encodedColor = encodeFromSpatial(smaaColor.rgb);
    vec3 lowest       = vec3(0.0);
    if (isLinearFormat(colorSpaceMode)) lowest = lowestColor(textureLod(colorImg, textureCoord, 0.0).rgb);
    vec3 outColor = max(encodedColor, lowest);

    fragColor = vec4(outColor, smaaColor.a);
}

#include "hdr_output_end.h"
