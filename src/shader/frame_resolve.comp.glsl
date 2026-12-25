#version 450

// Frame Analyzer Resolve Pass: draws the counted pixels as three 256x256 images. The overlay adds scale lines and labels.

layout(local_size_x = 16, local_size_y = 16, local_size_z = 1) in;

layout(set = 0, binding = 0) readonly buffer HistBuffer
{
    uint histData[1024];
};
layout(set = 0, binding = 1) readonly buffer WaveBuffer
{
    uint waveData[65536];
};
layout(set = 0, binding = 2) readonly buffer VecBuffer
{
    uint vecData[65536];
};

layout(set = 0, binding = 3, rgba8) uniform writeonly image2D histImage;
layout(set = 0, binding = 4, rgba8) uniform writeonly image2D waveImage;
layout(set = 0, binding = 5, rgba8) uniform writeonly image2D vecImage;
layout(set = 0, binding = 6) readonly buffer Control
{
    uint shownSource;
};

layout(constant_id = 0) const uint width  = 1920;
layout(constant_id = 1) const uint height = 1080;

const vec3 BACKGROUND = vec3(0.03, 0.03, 0.05);

// All counts are shares of the image, so the scopes look the same at every resolution. The square root keeps small amounts
// visible next to large flat areas.
float strength(uint count, float total, float fullShare)
{
    return min(sqrt(float(count) / (total * fullShare)), 1.0);
}

vec3 heatMap(float v)
{
    const vec3 low = vec3(0.10, 0.30, 0.90), middle = vec3(0.15, 0.85, 0.45), high = vec3(1.0, 0.85, 0.25);
    if (v < 0.3) return mix(BACKGROUND, low, v / 0.3);
    if (v < 0.6) return mix(low, middle, (v - 0.3) / 0.3);
    if (v < 0.85) return mix(middle, high, (v - 0.6) / 0.25);
    return mix(high, vec3(1.0), (v - 0.85) / 0.15);
}

float barHeight(uint channel, int bin, float total)
{
    return strength(histData[channel * 256u + uint(clamp(bin, 0, 255))], total, 0.04) * 255.0;
}

void main()
{
    if (shownSource == 0u) return;

    ivec2 coord = ivec2(gl_GlobalInvocationID.xy);
    float total = float(width) * float(height);
    float row   = float(255 - coord.y); // 0 at the bottom

    // Histogram: the channels as filled areas, luminance as a line on top
    vec3 color = BACKGROUND;
    if (row < barHeight(0u, coord.x, total)) color.r = 0.65;
    if (row < barHeight(1u, coord.x, total)) color.g = 0.65;
    if (row < barHeight(2u, coord.x, total)) color.b = 0.75;
    float here   = barHeight(3u, coord.x, total);
    float before = barHeight(3u, coord.x - 1, total);
    if (row >= min(here, before) - 1.0 && row <= max(here, before)) color = vec3(1.0);
    imageStore(histImage, coord, vec4(color, 1.0));

    // Waveform: black at the bottom
    uint waveCount = waveData[uint(255 - coord.y) * 256u + uint(coord.x)];
    imageStore(waveImage, coord, vec4(heatMap(strength(waveCount, total / 256.0, 0.1)), 1.0));

    uint vecCount = vecData[uint(coord.y) * 256u + uint(coord.x)];
    imageStore(vecImage, coord, vec4(heatMap(strength(vecCount, total, 0.004)), 1.0));
}
