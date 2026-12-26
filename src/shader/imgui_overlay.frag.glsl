#version 450
#extension GL_GOOGLE_include_directive : require
#include "color_space.h"

// The overlay's SDR colors in the encoding of an HDR image, with white as bright as in the desktop's other windows.

layout(set = 0, binding = 0) uniform texture2D image;
layout(set = 1, binding = 0) uniform sampler imageSampler;

// CSP_DISPLAY_GAMMA22: white relative to a code of 1.0. All others: in units of 100 nits.
layout(constant_id = 0) const float white = 2.03;

layout(location = 0) in vec4 color;
layout(location = 1) in vec2 texCoord;
layout(location = 0) out vec4 outColor;

void main()
{
    vec4 c      = color * texture(sampler2D(image, imageSampler), texCoord);
    vec3 linear = srgb_to_linear(c.rgb);

    int primaries = getPrimaries(colorSpaceMode);
    if (primaries == PRIMARIES_REC2020) linear = rec709_to_rec2020(linear);
    if (primaries == PRIMARIES_P3) linear = rec709_to_p3(linear);
    linear *= white;

    if (colorSpaceMode == CSP_DISPLAY_GAMMA22) {
        outColor = vec4(pow(min(linear, vec3(1.0)), vec3(1.0 / 2.2)), c.a);
        return;
    }
    if (linearFormatScale(colorSpaceMode) != 1.0) {
        // Blending happens in linear light here, where a dark window lets much more of a bright game through and thin bright
        // text gets too bold. Exact for black over the game and for white on black, in between it is a mix.
        float brightness = dot(c.rgb, LUMA_REC709);
        float alpha      = mix(1.0 - pow(1.0 - c.a, 2.2), pow(c.a, 2.2), brightness);
        outColor         = vec4(linear / linearFormatScale(colorSpaceMode), alpha);
        return;
    }
    outColor = vec4(encodeFromLinear(linear), c.a);
}
