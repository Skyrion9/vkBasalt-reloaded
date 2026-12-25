#version 450
#extension GL_GOOGLE_include_directive : enable
#include "color_space.h"

// Test patterns for the Auto HDR tab, drawn over the game's image: a flat field with a small white window and a grey ramp. Only
// the field changes, so the average is about 3.5 stops below mid grey, at mid grey, or 2 stops above it.

layout(set = 0, binding = 0) uniform SceneSlot
{
    int scene; // 0 dark, 1 normal, 2 bright. Written per frame, see TestScene::update
}
slot;

layout(constant_id = 0) const float aspect = 16.0 / 9.0;

layout(location = 0) in vec2 textureCoord;
layout(location = 0) out vec4 fragColor;

void main()
{
    // Linear light, 1.0 = SDR white
    float level = (slot.scene == 0) ? 0.005 : (slot.scene == 1) ? 0.17 : 0.75;

    vec2 p = (textureCoord - 0.5) * vec2(aspect, 1.0);
    if (abs(p.x) < 0.05 && abs(p.y) < 0.05) level = 1.0;

    // Eleven steps from black to white, the same in every pattern
    vec2 r = p - vec2(0.0, 0.3);
    if (abs(r.x) < 0.44 && abs(r.y) < 0.015) level = srgb_to_linear(vec3(floor((r.x / 0.88 + 0.5) * 11.0) / 10.0)).r;

    vec3 color = vec3(level);
    // A native HDR game gets the image with white at 203 nits. The linear formats don't have 100 nits at 1.0.
    if (isHDR) color *= 2.03 / linearFormatScale(colorSpaceMode);
    fragColor = vec4(encodeFromLinear(color), 1.0);
}
