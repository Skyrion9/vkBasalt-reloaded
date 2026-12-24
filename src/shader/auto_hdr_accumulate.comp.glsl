#version 450
#extension GL_GOOGLE_include_directive : enable
#include "color_space.h"

layout(local_size_x = 16, local_size_y = 16, local_size_z = 1) in;

layout(set = 0, binding = 0) uniform sampler2D inputImage;
layout(set = 0, binding = 1) buffer HistogramBuffer
{
    uint bins[256];
};

// Resolution and color space are constant per pipeline lifetime -> Spec Constants
layout(constant_id = 0) const uint width          = 1920;
layout(constant_id = 1) const uint height         = 1080;
layout(constant_id = 2) const int hardwareDecoded = 0; // 1 = the input view is _SRGB, texels arrive linear
layout(constant_id = 3) const int stride          = 2; // pixels between samples, 4 for the fast tone mapper

// Each thread takes BLOCKS x BLOCKS samples, so a workgroup covers BLOCKS * 16 * stride pixels per axis. Fewer workgroups mean
// fewer global atomics on the 256 shared bins. Keep in sync with AutoHdrAnalyzer::kAccumulateGroupSamples.
const int BLOCKS = 4;

shared uint sharedBins[256];

void main()
{
    // Parallel initialization: 16x16 = 256 threads for the 256 bins
    sharedBins[gl_LocalInvocationIndex] = 0;
    barrier();

    // Opt: stride 2 sampling reduces read bandwidth by 4x with negligible impact on luminance statistics.
    // The threads of a group read one compact block of 16x16 samples per iteration, which keeps the texture cache coherent.
    ivec2 origin = (ivec2(gl_WorkGroupID.xy) * BLOCKS * 16 + ivec2(gl_LocalInvocationID.xy)) * stride;
    for (int i = 0; i < BLOCKS * BLOCKS; i++) {
        ivec2 pixel = origin + ivec2(i % BLOCKS, i / BLOCKS) * 16 * stride;
        if (pixel.x >= int(width) || pixel.y >= int(height)) continue;

        vec3 raw    = texelFetch(inputImage, pixel, 0).rgb;
        vec3 linear = (hardwareDecoded == 1) ? raw : decodeToLinear(raw) * linearFormatScale(colorSpaceMode);

        float luma = dot(linear, getLumaCoeffs(colorSpaceMode));

        // HDR aware - map [0, infinity] to [0, 1] using Reinhard compression. Prevents HDR highlights (e.g. 10.0 linear = 1000 nits) from clamping into the final bin.
        float mappedLuma = luma / (1.0 + luma);
        uint bin         = min(uint(mappedLuma * 256.0), 255u);

        atomicAdd(sharedBins[bin], 1);
    }

    barrier();

    // Parallel flush to global memory
    if (sharedBins[gl_LocalInvocationIndex] > 0) {
        atomicAdd(bins[gl_LocalInvocationIndex], sharedBins[gl_LocalInvocationIndex]);
    }
}
