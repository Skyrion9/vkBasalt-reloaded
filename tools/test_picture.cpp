// vkbasalt-test-picture: pictures that replace the game's image (VKBASALT_TEST_PICTURE), and the check of what an effect
// makes of them. For test_pictures.sh.
//
//   vkbasalt-test-picture list
//     Names of all pictures. flat_* have one color, the others have detail.
//   PICTURE below is a name, or NAME*PEAK to scale all codes: flat_white*0.75 is 1000 nits for an effect that takes it as PQ.
//   vkbasalt-test-picture make PICTURE VKFORMAT WIDTHxHEIGHT FILE
//     Raw texels in the swapchain's format (the number of the VkFormat): 8 bit RGBA or BGRA, 10 bit or half float.
//   vkbasalt-test-picture check PICTURE AFTER.exr MAX_CODES
//     The capture of a flat picture has to be flat and unchanged, up to MAX_CODES of 255 in every channel. A grey picture has
//     to stay grey. Black pixels in a bright picture fail: that is what NaN looks like after a UNORM image or the capture.
//
// Values are sRGB codes, 0 to 1. The layer decodes its captures as sRGB when the swapchain is SDR.

#include <tinyexr.h>

#include <vulkan/vulkan_core.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace
{
    using Color = std::array<double, 3>;

    uint32_t hash(uint32_t x, uint32_t y)
    {
        uint32_t h = x * 0x9E3779B1u ^ y * 0x85EBCA77u;
        h          = (h ^ (h >> 15)) * 0xC2B2AE3Du;
        return h ^ (h >> 13);
    }

    // Something of everything, 0 to 1: tilted edges, thin lines, a smooth ramp, texture and flat areas
    double detail(int x, int y, int width, int height)
    {
        const double u = static_cast<double>(x) / width;
        const double v = static_cast<double>(y) / height;
        if (v > 0.8) return u;                                                          // ramp
        if (u > 0.75) return 0.4 + 0.2 * (hash(x / 2, y / 2) % 256) / 255.0;            // texture
        if (u > 0.5) return (x + y / 3) % 24 < 1 || (y + x / 5) % 32 < 2 ? 0.95 : 0.15; // thin lines
        const double wedge = std::sin((x * 0.95 + y * 0.31) * 0.09) * std::sin((y * 0.97 - x * 0.24) * 0.07);
        return wedge > 0 ? 0.85 : 0.25; // edges in many directions
    }

    struct Picture
    {
        const char* name;
        bool flat;
        std::function<Color(int, int, int, int)> color; // x, y, width, height
    };

    Picture flat(const char* name, Color c)
    {
        return {name, true, [c](int, int, int, int) { return c; }};
    }

    // Detail between two colors
    Picture between(const char* name, Color a, Color b)
    {
        return {name, false, [a, b](int x, int y, int w, int h) {
                    const double t = detail(x, y, w, h);
                    Color c;
                    for (int i = 0; i < 3; i++)
                        c[i] = a[i] + (b[i] - a[i]) * t;
                    return c;
                }};
    }

    const std::vector<Picture>& pictures()
    {
        static const std::vector<Picture> list = {
            flat("flat_black", {0, 0, 0}),
            flat("flat_white", {1, 1, 1}),
            flat("flat_grey", {0.5, 0.5, 0.5}),
            flat("flat_red", {1, 0, 0}),
            flat("flat_green", {0, 1, 0}),
            flat("flat_blue", {0, 0, 1}),
            between("grey", {0, 0, 0}, {1, 1, 1}),
            between("mostly_black", {0, 0, 0}, {0.12, 0.12, 0.12}),
            between("mostly_white", {0.85, 0.85, 0.85}, {1, 1, 1}),
            between("red_blue", {1, 0, 0}, {0, 0, 1}),
            between("green_magenta", {0, 1, 0}, {1, 0, 1}),
            // Single dark pixels, a sixth of their neighbors' light in PQ at 1000 nits: sharpening must not turn them black
            {"dark_dots", false,
             [](int x, int y, int, int) {
                 const double v = x % 8 == 4 && y % 8 == 4 ? 0.74 : 1.0;
                 return Color{v, v, v};
             }},
            // About the same luma, where edge detection on luma alone finds nothing
            between("same_luma", {0.85, 0.2, 0.2}, {0.2, 0.5, 0.2}),
        };
        return list;
    }

    std::optional<Picture> findPicture(const std::string& name)
    {
        const size_t star = name.find('*');
        const double peak = star == std::string::npos ? 1.0 : std::atof(name.c_str() + star + 1);
        for (const Picture& p : pictures()) {
            if (name.substr(0, star) != p.name) continue;
            Picture scaled = p;
            scaled.color   = [color = p.color, peak](int x, int y, int width, int height) {
                Color c = color(x, y, width, height);
                for (double& v : c)
                    v *= peak;
                return c;
            };
            return scaled;
        }
        return std::nullopt;
    }

    double srgbDecode(double c)
    {
        return c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4);
    }
    double srgbEncode(double c)
    {
        c = std::clamp(c, 0.0, 1.0);
        return c <= 0.0031308 ? c * 12.92 : 1.055 * std::pow(c, 1 / 2.4) - 0.055;
    }

    uint16_t toHalf(double value)
    {
        if (value < 6.2e-5) return 0;
        int exponent          = 0;
        const double mantissa = std::frexp(value, &exponent); // 0.5 to 1
        return static_cast<uint16_t>(std::lround((mantissa * 2 - 1) * 1024) + (static_cast<long>(exponent + 14) << 10));
    }

    bool appendTexel(std::vector<uint8_t>& out, Color c, int format)
    {
        const auto append = [&out](const auto& texel) {
            const auto* bytes = reinterpret_cast<const uint8_t*>(&texel);
            out.insert(out.end(), bytes, bytes + sizeof(texel));
        };
        const auto code = [&c](int i, int scale) { return static_cast<uint32_t>(std::lround(c[i] * scale)); };
        switch (format) {
            case VK_FORMAT_B8G8R8A8_UNORM:
            case VK_FORMAT_B8G8R8A8_SRGB:
                append(code(2, 255) | code(1, 255) << 8 | code(0, 255) << 16 | 0xFF000000u);
                return true;
            case VK_FORMAT_R8G8B8A8_UNORM:
            case VK_FORMAT_R8G8B8A8_SRGB:
                append(code(0, 255) | code(1, 255) << 8 | code(2, 255) << 16 | 0xFF000000u);
                return true;
            case VK_FORMAT_A2B10G10R10_UNORM_PACK32:
                append(code(0, 1023) | code(1, 1023) << 10 | code(2, 1023) << 20 | 3u << 30);
                return true;
            case VK_FORMAT_A2R10G10B10_UNORM_PACK32:
                append(code(2, 1023) | code(1, 1023) << 10 | code(0, 1023) << 20 | 3u << 30);
                return true;
            case VK_FORMAT_R16G16B16A16_SFLOAT:
                append(
                    std::array<uint16_t, 4>{
                        toHalf(srgbDecode(c[0])), toHalf(srgbDecode(c[1])), toHalf(srgbDecode(c[2])), 0x3C00});
                return true;
            default: return false;
        }
    }

    int make(const Picture& picture, int format, int width, int height, const char* path)
    {
        std::vector<uint8_t> texels;
        for (int y = 0; y < height; y++) {
            for (int x = 0; x < width; x++) {
                if (!appendTexel(texels, picture.color(x, y, width, height), format)) {
                    std::fprintf(stderr, "format %d is not supported\n", format);
                    return 2;
                }
            }
        }
        std::ofstream file(path, std::ios::binary);
        file.write(reinterpret_cast<const char*>(texels.data()), static_cast<std::streamsize>(texels.size()));
        file.close();
        return file.good() ? 0 : 2;
    }

    int check(const Picture& picture, const char* path, double maxCodes)
    {
        float* rgba     = nullptr;
        int width       = 0;
        int height      = 0;
        const char* err = nullptr;
        if (LoadEXR(&rgba, &width, &height, path, &err) != TINYEXR_SUCCESS) {
            std::printf("cannot read %s: %s\n", path, err ? err : "unknown error");
            return 1;
        }
        const Color ref = picture.color(0, 0, width, height);
        const Color mid = picture.color(width / 2, height / 2, width, height);
        const bool grey = ref[0] == ref[1] && ref[1] == ref[2] && mid[0] == mid[1] && mid[1] == mid[2];
        double darkest  = 1;
        for (int y = 0; y < height; y++)
            for (int x = 0; x < width; x++)
                for (double v : picture.color(x, y, width, height))
                    darkest = std::min(darkest, v);
        size_t broken = 0;
        double worst = 0, tint = 0;
        Color worstColor{};
        for (size_t i = 0; i < static_cast<size_t>(width) * height; i++) {
            const float* px  = rgba + i * 4;
            const bool black = px[0] <= 0 || px[1] <= 0 || px[2] <= 0;
            if (!std::isfinite(px[0] + px[1] + px[2]) || (darkest > 0.5 && black)) {
                broken++;
                continue;
            }
            Color c;
            for (int k = 0; k < 3; k++) {
                c[k] = srgbEncode(px[k]) * 255;
            }
            for (int k = 0; k < 3 && picture.flat; k++) {
                if (std::abs(c[k] - ref[k] * 255) <= worst) continue;
                worst      = std::abs(c[k] - ref[k] * 255);
                worstColor = c;
            }
            if (grey) tint = std::max(tint, std::max({c[0], c[1], c[2]}) - std::min({c[0], c[1], c[2]}));
        }
        std::free(rgba);
        if (broken > 0) std::printf("%zu pixels are broken (NaN, Inf or black) ", broken);
        if (worst > maxCodes) {
            std::printf(
                "a flat color changed by %.1f codes, %.1f %.1f %.1f to %.1f %.1f %.1f ", worst, ref[0] * 255,
                ref[1] * 255, ref[2] * 255, worstColor[0], worstColor[1], worstColor[2]);
        }
        if (tint > maxCodes) std::printf("grey got a tint of %.1f codes ", tint);
        return broken > 0 || worst > maxCodes || tint > maxCodes ? 1 : 0;
    }
} // namespace

int main(int argc, char** argv)
{
    const std::string command = argc > 1 ? argv[1] : "";
    if (command == "list") {
        for (const Picture& p : pictures())
            std::printf("%s\n", p.name);
        return 0;
    }
    const std::optional<Picture> picture = argc > 2 ? findPicture(argv[2]) : std::nullopt;
    int width = 0, height = 0;
    if (picture && command == "make" && argc == 6 && std::sscanf(argv[4], "%dx%d", &width, &height) == 2)
        return make(*picture, std::atoi(argv[3]), width, height, argv[5]);
    if (picture && command == "check" && argc == 5) return check(*picture, argv[3], std::atof(argv[4]));
    std::fprintf(
        stderr, "usage: %s list | make PICTURE VKFORMAT WIDTHxHEIGHT FILE | check PICTURE AFTER.exr MAX_CODES\n",
        argv[0]);
    return 2;
}
