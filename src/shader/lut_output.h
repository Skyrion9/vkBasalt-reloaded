#ifndef LUT_OUTPUT_GLSL
#define LUT_OUTPUT_GLSL

// The color lookup of the LUT effect, shared by its own pass (lut.frag.glsl) and the effects that do it in their own shader
// when the LUT comes right after them (VKB_LUT_OUTPUT variants, see hdr_output_begin.h).

layout(set = LUT_SET, binding = 0) uniform sampler3D lut;

// Only cubes, not cuboids
layout(constant_id = 65523) const int lutSize = 32;

// c: code values in the game's color space, as an effect writes them.
vec3 applyLut(vec3 c)
{
    // What writing to a UNORM image in between does. scRGB and the other linear formats are float and keep their range.
    bool linearFormat = linearFormatScale(colorSpaceMode) != 1.0;
    if (!linearFormat) c = clamp(c, 0.0, 1.0);

    // Gamma for SDR, linear light for HDR. One decode per pixel, so always the exact curve: hdrFastPq would trade accuracy for
    // almost nothing.
    vec3 spatialColor = (colorSpaceMode == CSP_HDR10_PQ) ? pq_to_linear(c) : decodeToSpatial(c);

    // LUTs are typically authored in sRGB/gamma space.  For HDR, we isolate the SDR white range [0, 1] in linear space.
    // Convert it to sRGB gamma for the LUT sampling, and preserve the HDR excess to add back later.
    vec3 excess         = isHDR ? max(spatialColor - 1.0, 0.0) : vec3(0.0);
    vec3 clampedSpatial = min(spatialColor, 1.0);

    vec3 lutInput = isHDR ? linear_to_srgb(clampedSpatial) : clampedSpatial;

    //see https://developer.nvidia.com/gpugems/GPUGems2/gpugems2_chapter24.html
    vec3 scale  = (vec3(lutSize) - 1.0) / vec3(lutSize);
    vec3 offset = 1.0 / (2.0 * vec3(lutSize));

    vec3 lutColor        = textureLod(lut, scale * lutInput + offset, 0.0).rgb;
    vec3 lutColorSpatial = isHDR ? srgb_to_linear(lutColor) : lutColor;

    // Add back HDR excess to preserve highlight intensity. Lower bound clamped, upper bound left to hardware/AutoHDR.
    return max(encodeFromSpatial(lutColorSpatial + excess), 0.0);
}

#endif
