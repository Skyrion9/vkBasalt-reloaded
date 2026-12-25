#version 450
#extension GL_GOOGLE_include_directive : enable
#include "color_space.h"
#include "precision16.h"

// clarity inspired optimized single-pass cross-convolution contrast
// pure 9-tap architecture with gaussian bilateral weights and  smooth transitions

layout(set = 0, binding = 0) uniform sampler2D img;

layout(location = 0) in vec2 textureCoord;
layout(location = 0) out vec4 fragColor;

#define CLARITY_INPUT   img
#define CLARITY_ID_BASE 0
#include "clarity_filter.h"
#include "hdr_output_begin.h"

void main()
{
    fragColor = applyClarity(textureLod(img, textureCoord, 0.0));
}

#include "hdr_output_end.h"
