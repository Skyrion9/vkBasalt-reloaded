#ifndef FILTER_MATH_GLSL
#define FILTER_MATH_GLSL

// Cheaper forms of common filter math. Same results as the plain GLSL up to float rounding.

// Set by SimpleEffect::init for every fragment effect. Reserved ids, see also color_space.h and hdr_output.h.
layout(constant_id = 65528) const float outputPixelWidth  = 1.0 / 1920.0; // 1 / width of the image
layout(constant_id = 65529) const float outputPixelHeight = 1.0 / 1080.0;

// Texture coordinates of the 3x3 pixels around uv, for passes that read an image of the output's size: x of the left,
// center and right column, y of the top, center and bottom row. Four additions for all eight neighbors, while
// textureLodOffset needs a register load per offset (RADV). Neighbors stay within 1/1000 texel of their center, so the
// linear sampler returns the plain texel.
struct Taps3x3
{
    vec3 x;
    vec3 y;
};
Taps3x3 getTaps3x3(vec2 uv)
{
    return Taps3x3(
        vec3(uv.x - outputPixelWidth, uv.x, uv.x + outputPixelWidth),
        vec3(uv.y - outputPixelHeight, uv.y, uv.y + outputPixelHeight));
}

// smoothstep for edges that are constants and never equal: the ramp is one clamped multiply add instead of a subtraction
// and a multiply.
float smoothRamp(float edge0, float edge1, float x)
{
    float scale = 1.0 / (edge1 - edge0);
    float t     = clamp(x * scale - edge0 * scale, 0.0, 1.0);
    return t * t * (3.0 - 2.0 * t);
}

// Chained so that the compiler can fuse pairs into three operand min / max.
vec3 min5(vec3 a, vec3 b, vec3 c, vec3 d, vec3 e)
{
    return min(min(min(min(a, b), c), d), e);
}
vec3 max5(vec3 a, vec3 b, vec3 c, vec3 d, vec3 e)
{
    return max(max(max(max(a, b), c), d), e);
}
float min5(float a, float b, float c, float d, float e)
{
    return min(min(min(min(a, b), c), d), e);
}
float max5(float a, float b, float c, float d, float e)
{
    return max(max(max(max(a, b), c), d), e);
}

#endif
