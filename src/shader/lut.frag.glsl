#version 450
#extension GL_GOOGLE_include_directive : enable
#include "color_space.h"

layout(set = 0, binding = 0) uniform sampler2D img;

layout(location = 0) in vec2 textureCoord;
layout(location = 0) out vec4 fragColor;

// The LUT as a pass of its own: reads the pixel, the shared output stage does the lookup
#define VKB_LUT_OUTPUT
#include "hdr_output_begin.h"

void main()
{
    fragColor = textureLod(img, textureCoord, 0.0);
}

#include "hdr_output_end.h"
