#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace vkBasalt
{
    // rgb: 8 bit sRGB, three bytes per pixel, all of them with their own color in the file. Empty when it fails.
    std::vector<uint8_t> encodeJpeg(int width, int height, const std::vector<uint8_t>& rgb, int quality);

    // The normal version of a native HDR frame, 8 bit sRGB. hdr as below, whiteNits: what 1.0 stands for.
    // peak: the level that lands on white, from framePeak. The same one for pictures that get compared.
    std::vector<uint8_t> toneMapToSdr(const std::vector<float>& hdr, float whiteNits, float peak);
    // The brightest level of the frame without a few single hot pixels, at least 1.0
    float framePeak(const std::vector<float>& hdr);

    // A normal JPEG of rgb with a gain map behind it ("Ultra HDR"): programs that know it show the HDR picture, all others the
    // normal one. hdr is the same picture in linear light with Rec.709 primaries, 1.0 = white of an SDR game.
    // When the file gets larger than maxBytes, the gain map is made again with half the width and height, and only then the
    // quality goes down, to kLowestJpegQuality at most. The result may still be too large then. Empty when it fails, also for
    // pictures smaller than 8x8 or larger than 8192x8192, which libultrahdr doesn't take.
    // picture: rgb from encodeJpeg with the same quality, for callers that have it already. Encoding is slow.
    std::vector<uint8_t> encodeHdrJpeg(
        int width,
        int height,
        const std::vector<uint8_t>& rgb,
        const std::vector<float>& hdr,
        int quality,
        size_t maxBytes              = SIZE_MAX,
        std::vector<uint8_t> picture = {});

    inline constexpr int kLowestJpegQuality = 60;
    inline constexpr int kJpegQualityStep   = 4;
} // namespace vkBasalt
