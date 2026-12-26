// vkbasalt-hdr-client: a small Wayland program that behaves like a game with SDR or HDR output, for test_hdr_formats.sh.
//
// It shows known levels in every swapchain format a game can use, switches between formats while it runs and can replace
// swapchains the way DXVK does. The layer's EXR capture of it can then be checked against calculated levels.
//
//   vkbasalt-hdr-client run [--dxvk] [--wine|--wine-fallback] [--size WxH] [--until FILE] FORMAT[:FRAMES]...
//     Runs the phases one after another, 120 frames each by default. --dxvk destroys the old swapchain before it creates the
//     next one, presents from another thread, waits for present fences and present ids and sets HDR metadata.
//     --wine owns the image description of pq and scrgb itself when the surface offers VK_COLOR_SPACE_PASS_THROUGH_EXT, like
//     Wine's Wayland driver. --wine-fallback also does it when only VK_COLOR_SPACE_SRGB_NONLINEAR_KHR is left, like Proton-GE
//     and Proton-CachyOS 11. With --until the last phase goes on until FILE exists, however fast frames are shown.
//     Exit status: 0 all phases done, 3 a wait timed out or the swapchain was replaced over and over, 1 other errors,
//     77 the display server does not offer a format.
//   vkbasalt-hdr-client check SOURCE OUTPUT PEAK WHITE FILE.exr
//     Compares a capture with what SOURCE has to look like in OUTPUT: levels above PEAK nits clipped (hdrHighlightRollOff=clip
//     or calibration off), SDR sources expanded from WHITE nits to PEAK with full strength (hdrAdaptive=false).
//     OUTPUT: display (encoded for the display), or the format of the swapchain.
//   vkbasalt-hdr-client check-pattern OUTPUT PEAK FILE.exr
//     The same for the layer's HDR debug pattern with its default sliders.
//   vkbasalt-hdr-client check-overlay OUTPUT WHITE RRGGBB FILE.exr
//     Whether the overlay's background is in the capture with this sRGB color, shown with white at WHITE nits.
//
// FORMAT: sdr8, sdr8srgb, sdr10, sdr10r (red and blue swapped), pq, scrgb, fp16 (float without an HDR color space), hlg, bt2020linear, p3linear

#include <tinyexr.h>

#include <poll.h>
#include <unistd.h>

#include <vulkan/vulkan.h>
#include <vulkan/vulkan_wayland.h>
#include <wayland-client.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <future>
#include <string>
#include <thread>
#include <vector>

#include "color-management-v1-client-protocol.h"
#include "xdg-shell-client-protocol.h"

namespace
{
    using Color = std::array<double, 3>;

    enum class Transfer { Srgb, Pq, Hlg, Linear80, Gamma22 };
    enum class Primaries { Rec709, Rec2020, P3 };

    struct Format
    {
        const char* name;
        VkFormat format;
        VkColorSpaceKHR colorSpace;
        Transfer transfer;
        Primaries primaries;
    };

    constexpr Format kFormats[] = {
        {"sdr8", VK_FORMAT_B8G8R8A8_UNORM, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR, Transfer::Srgb, Primaries::Rec709},
        {"sdr8srgb", VK_FORMAT_B8G8R8A8_SRGB, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR, Transfer::Srgb, Primaries::Rec709},
        {"sdr10", VK_FORMAT_A2B10G10R10_UNORM_PACK32, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR, Transfer::Srgb,
         Primaries::Rec709},
        {"sdr10r", VK_FORMAT_A2R10G10B10_UNORM_PACK32, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR, Transfer::Srgb,
         Primaries::Rec709},
        {"pq", VK_FORMAT_A2B10G10R10_UNORM_PACK32, VK_COLOR_SPACE_HDR10_ST2084_EXT, Transfer::Pq, Primaries::Rec2020},
        {"scrgb", VK_FORMAT_R16G16B16A16_SFLOAT, VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT, Transfer::Linear80,
         Primaries::Rec709},
        {"fp16", VK_FORMAT_R16G16B16A16_SFLOAT, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR, Transfer::Linear80,
         Primaries::Rec709},
        {"hlg", VK_FORMAT_A2B10G10R10_UNORM_PACK32, VK_COLOR_SPACE_HDR10_HLG_EXT, Transfer::Hlg, Primaries::Rec2020},
        {"bt2020linear", VK_FORMAT_R16G16B16A16_SFLOAT, VK_COLOR_SPACE_BT2020_LINEAR_EXT, Transfer::Linear80,
         Primaries::Rec2020},
        {"p3linear", VK_FORMAT_R16G16B16A16_SFLOAT, VK_COLOR_SPACE_DISPLAY_P3_LINEAR_EXT, Transfer::Linear80,
         Primaries::P3},
    };

    const Format* findFormat(const std::string& name)
    {
        for (const Format& f : kFormats)
            if (name == f.name) return &f;
        return nullptr;
    }

    // The picture: one column per level, one row per color. Nits for HDR formats, percent of white (as sRGB code) for SDR.
    constexpr double kLevels[]   = {0, 1, 5, 20, 50, 100, 203, 250, 400, 600, 790, 1000};
    constexpr double kSdrCodes[] = {0, 0.1, 0.2, 0.3, 0.4, 0.5, 0.6, 0.7, 0.8, 0.9, 0.96, 1};
    constexpr Color kColors[]    = {{1, 1, 1}, {1, 0.2, 0.2}, {0.2, 0.4, 1}};
    constexpr int kColumns       = std::size(kLevels);
    constexpr int kRows          = std::size(kColors);

    double srgbDecode(double c)
    {
        return c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4);
    }
    double pqEncode(double nits)
    {
        const double y = std::pow(std::clamp(nits / 10000, 0.0, 1.0), 0.1593017578125);
        return std::pow((0.8359375 + 18.8515625 * y) / (1 + 18.6875 * y), 78.84375);
    }
    // The layer takes HLG as scene light with 1.0 = 1000 nits, without the OOTF
    double hlgEncode(double nits)
    {
        const double e = std::clamp(nits / 1000, 0.0, 1.0);
        return e <= 1.0 / 12 ? std::sqrt(3 * e) : 0.17883277 * std::log(12 * e - 0.28466892) + 0.55991073;
    }

    // Color of a cell in the format's own primaries: nits, for SDR gamma encoded 0 to 1
    Color cellColor(const Format& f, int column, int row)
    {
        Color c = kColors[row];
        for (double& v : c)
            v *= f.transfer == Transfer::Srgb ? kSdrCodes[column] : kLevels[column];
        return c;
    }

    uint16_t toHalf(double value)
    {
        if (value < 6.2e-5) return 0;
        int exponent          = 0;
        const double mantissa = std::frexp(value, &exponent); // 0.5 to 1
        const long bits       = std::lround((mantissa * 2 - 1) * 1024) + (static_cast<long>(exponent + 14) << 10);
        return static_cast<uint16_t>(std::clamp(bits, 0L, 0x7bffL));
    }

    std::vector<uint8_t> makePicture(const Format& f, uint32_t width, uint32_t height)
    {
        const bool half    = f.format == VK_FORMAT_R16G16B16A16_SFLOAT;
        const size_t texel = half ? 8 : 4;
        std::vector<uint8_t> data(texel * width * height);
        for (uint32_t y = 0; y < height; y++) {
            for (uint32_t x = 0; x < width; x++) {
                const Color c = cellColor(f, x * kColumns / width, y * kRows / height);
                uint8_t* out  = data.data() + texel * (static_cast<size_t>(y) * width + x);
                Color code    = c;
                for (double& v : code) {
                    if (f.transfer == Transfer::Pq) v = pqEncode(v);
                    if (f.transfer == Transfer::Hlg) v = hlgEncode(v);
                    if (f.transfer == Transfer::Linear80) v /= 80;
                }
                if (half) {
                    const uint16_t px[4] = {toHalf(code[0]), toHalf(code[1]), toHalf(code[2]), 0x3c00};
                    std::memcpy(out, px, sizeof(px));
                } else if (
                    f.format == VK_FORMAT_A2B10G10R10_UNORM_PACK32 || f.format == VK_FORMAT_A2R10G10B10_UNORM_PACK32) {
                    if (f.format == VK_FORMAT_A2R10G10B10_UNORM_PACK32) std::swap(code[0], code[2]);
                    const auto n      = [&](int i) { return static_cast<uint32_t>(std::lround(code[i] * 1023)); };
                    const uint32_t px = n(0) | n(1) << 10 | n(2) << 20 | 3u << 30;
                    std::memcpy(out, &px, sizeof(px));
                } else {
                    for (int i = 0; i < 3; i++)
                        out[2 - i] = static_cast<uint8_t>(std::lround(code[i] * 255));
                    out[3] = 255;
                }
            }
        }
        return data;
    }

    // --- check ---

    using Matrix = std::array<Color, 3>; // rows

    // The layer's own matrices with four digits, so the comparison only sees its conversions
    constexpr Matrix k709To2020 = {{{0.6274, 0.3293, 0.0433}, {0.0691, 0.9195, 0.0114}, {0.0164, 0.0880, 0.8956}}};
    constexpr Matrix k2020To709 = {
        {{1.6605, -0.5876, -0.0728}, {-0.1246, 1.1330, -0.0084}, {-0.0182, -0.1006, 1.1187}}};
    constexpr Matrix k709ToP3 = {{{0.8225, 0.1774, 0.0}, {0.0332, 0.9669, 0.0}, {0.0171, 0.0724, 0.9108}}};
    constexpr Matrix kP3To709 = {{{1.2249, -0.2247, 0.0}, {-0.0420, 1.0419, 0.0}, {-0.0196, -0.0786, 1.0984}}};

    Color transform(const Matrix& m, const Color& c)
    {
        Color out{};
        for (int i = 0; i < 3; i++)
            out[i] = m[i][0] * c[0] + m[i][1] * c[1] + m[i][2] * c[2];
        return out;
    }

    Color convert(Color c, Primaries from, Primaries to)
    {
        if (from == to) return c;
        if (from == Primaries::Rec2020) c = transform(k2020To709, c);
        if (from == Primaries::P3) c = transform(kP3To709, c);
        if (to == Primaries::Rec2020) c = transform(k709To2020, c);
        if (to == Primaries::P3) c = transform(k709ToP3, c);
        return c;
    }

    int check(int argc, char** argv)
    {
        if (argc != 5) return std::fprintf(stderr, "check SOURCE OUTPUT PEAK WHITE FILE.exr\n"), 1;
        const Format* source = findFormat(argv[0]);
        constexpr Format display{
            "display", VK_FORMAT_UNDEFINED, VK_COLOR_SPACE_PASS_THROUGH_EXT, Transfer::Gamma22, Primaries::Rec2020};
        const Format* output = std::string(argv[1]) == "display" ? &display : findFormat(argv[1]);
        const double peak    = std::atof(argv[2]);
        const double white   = std::atof(argv[3]);
        if (!source || !output || peak <= 0) return std::fprintf(stderr, "unknown format or peak\n"), 1;

        float* pixels     = nullptr;
        const char* error = nullptr;
        int width = 0, height = 0;
        if (LoadEXR(&pixels, &width, &height, argv[4], &error) != TINYEXR_SUCCESS)
            return std::fprintf(stderr, "%s: %s\n", argv[4], error ? error : "cannot read"), 1;

        double worst = 0;
        int failed   = 0;
        for (int row = 0; row < kRows; row++) {
            for (int column = 0; column < kColumns; column++) {
                Color c = cellColor(*source, column, row);
                if (source->transfer == Transfer::Srgb) {
                    for (double& v : c)
                        v = srgbDecode(v);
                    c                     = convert(c, Primaries::Rec709, output->primaries);
                    const Color w         = output->primaries == Primaries::Rec2020 ? Color{0.2627, 0.6780, 0.0593}
                                            : output->primaries == Primaries::P3    ? Color{0.2289, 0.6917, 0.0793}
                                                                                    : Color{0.2126, 0.7152, 0.0722};
                    const double luma     = w[0] * c[0] + w[1] * c[1] + w[2] * c[2];
                    const double t        = std::max(luma - 0.2, 0.0) / 0.8;
                    const double gain     = white + std::max(peak - white, 0.0) * t * t;
                    const double top      = std::max({c[0], c[1], c[2]});
                    const double shoulder = peak / (peak + top * std::max(white - peak, 0.0));
                    for (double& v : c)
                        v *= gain * shoulder;
                } else {
                    c                  = convert(c, source->primaries, output->primaries);
                    const double scale = std::min(peak / std::max({c[0], c[1], c[2], 1e-6}), 1.0);
                    for (double& v : c)
                        v = std::max(v * scale, 0.0);
                }

                const size_t x = (2 * column + 1) * width / (2 * kColumns), y = (2 * row + 1) * height / (2 * kRows);
                const float* p = pixels + 4 * (y * width + x);
                for (int i = 0; i < 3; i++) {
                    // Captures keep the units of the format: 80 nits for the linear ones, 100 for the others
                    const double nits  = p[i] * (output->transfer == Transfer::Linear80 ? 80 : 100);
                    const double limit = output->transfer == Transfer::Hlg ? 1000 : 10000;
                    const double want  = std::min(c[i], limit);
                    const double off   = std::abs(nits - want) / std::max(want, 5.0);
                    worst              = std::max(worst, off);
                    if (off > 0.03 && failed++ < 8) {
                        std::printf(
                            "  row %d column %d channel %d: %.2f nits, expected %.2f\n", row, column, i, nits, want);
                    }
                }
            }
        }
        std::free(pixels);
        std::printf("%s -> %s: worst difference %.2f %%\n", source->name, output->name, worst * 100);
        return failed ? 1 : 0;
    }

    // The overlay's window covers a good part of the image, but where exactly depends on its layout. So count the pixels.
    int checkOverlay(int argc, char** argv)
    {
        if (argc != 4) return std::fprintf(stderr, "check-overlay OUTPUT WHITE RRGGBB FILE.exr\n"), 1;
        const bool display   = std::string(argv[0]) == "display";
        const Format* output = findFormat(argv[0]);
        if (!display && !output) return std::fprintf(stderr, "unknown format\n"), 1;
        const unsigned long hex = std::strtoul(argv[2], nullptr, 16);
        Color want{};
        for (int i = 0; i < 3; i++)
            want[i] = srgbDecode(static_cast<double>(hex >> (16 - 8 * i) & 0xff) / 255) * std::atof(argv[1]);
        want              = convert(want, Primaries::Rec709, display ? Primaries::Rec2020 : output->primaries);
        const double unit = !display && output->transfer == Transfer::Linear80 ? 80 : 100;

        float* pixels     = nullptr;
        const char* error = nullptr;
        int width = 0, height = 0;
        if (LoadEXR(&pixels, &width, &height, argv[3], &error) != TINYEXR_SUCCESS)
            return std::fprintf(stderr, "%s: %s\n", argv[3], error ? error : "cannot read"), 1;
        const size_t total = static_cast<size_t>(width) * height;
        size_t found       = 0;
        for (size_t p = 0; p < total; p++) {
            bool same = true;
            for (int i = 0; i < 3; i++)
                same = same && std::abs(pixels[4 * p + i] * unit - want[i]) <= std::max(want[i], 5.0) * 0.03;
            found += same;
        }
        std::free(pixels);
        const double percent = 100.0 * static_cast<double>(found) / static_cast<double>(total);
        std::printf(
            "%.1f %% of the image has the overlay's color, %.1f %.1f %.1f nits\n", percent, want[0], want[1], want[2]);
        return percent < 5 ? 1 : 0;
    }

    // The HDR debug pattern with its default sliders: 950 nits in the middle, 50 around it, both at most the output's peak
    int checkPattern(int argc, char** argv)
    {
        if (argc != 3) return std::fprintf(stderr, "check-pattern OUTPUT PEAK FILE.exr\n"), 1;
        const Format* output = findFormat(argv[0]); // none for "display"
        const double peak    = std::atof(argv[1]);
        const double unit    = output && output->transfer == Transfer::Linear80 ? 80 : 100;

        float* pixels     = nullptr;
        const char* error = nullptr;
        int width = 0, height = 0;
        if (LoadEXR(&pixels, &width, &height, argv[2], &error) != TINYEXR_SUCCESS)
            return std::fprintf(stderr, "%s: %s\n", argv[2], error ? error : "cannot read"), 1;
        const auto wrong = [&](int x, int y, double want) {
            const float* p = pixels + 4 * (static_cast<size_t>(y) * width + x);
            want           = std::min(want, peak);
            for (int i = 0; i < 3; i++) {
                if (std::abs(p[i] * unit - want) <= want * 0.03) continue;
                std::printf("pattern at %d,%d: %.1f nits, expected %.1f\n", x, y, p[i] * unit, want);
                return true;
            }
            return false;
        };
        const bool center = wrong(width / 2, height / 2, 950);
        const bool corner = wrong(width / 20, height / 20, 50);
        std::free(pixels);
        return center || corner ? 1 : 0;
    }

    // --- run ---

    [[noreturn]] void die(const char* what, int status = 1)
    {
        std::fprintf(stderr, "hdr-client: %s\n", what);
        std::fflush(nullptr);
        std::_Exit(status); // a stuck driver thread must not keep the process alive
    }

    void must(VkResult result, const char* what)
    {
        if (result == VK_TIMEOUT || result == VK_NOT_READY) {
            std::fprintf(stderr, "hdr-client: STUCK in %s\n", what);
            die("timeout", 3);
        }
        if (result < 0) {
            std::fprintf(stderr, "hdr-client: %s failed with %d\n", what, result);
            die("Vulkan error");
        }
    }

    struct Window
    {
        wl_display* display                          = nullptr;
        wl_compositor* compositor                    = nullptr;
        xdg_wm_base* shell                           = nullptr;
        wl_surface* surface                          = nullptr;
        wp_color_manager_v1* colors                  = nullptr;
        wp_color_management_surface_v1* colorSurface = nullptr; // with --wine
        bool configured                              = false;
    };

    void openWindow(Window& w)
    {
        w.display = wl_display_connect(nullptr);
        if (!w.display) die("no Wayland display");
        static const wl_registry_listener registryListener = {
            .global =
                [](void* data, wl_registry* registry, uint32_t name, const char* interface, uint32_t) {
                    auto* window = static_cast<Window*>(data);
                    if (!std::strcmp(interface, wl_compositor_interface.name))
                        window->compositor =
                            static_cast<wl_compositor*>(wl_registry_bind(registry, name, &wl_compositor_interface, 4));
                    if (!std::strcmp(interface, wp_color_manager_v1_interface.name))
                        window->colors = static_cast<wp_color_manager_v1*>(
                            wl_registry_bind(registry, name, &wp_color_manager_v1_interface, 1));
                    if (!std::strcmp(interface, xdg_wm_base_interface.name))
                        window->shell =
                            static_cast<xdg_wm_base*>(wl_registry_bind(registry, name, &xdg_wm_base_interface, 1));
                },
            .global_remove = [](void*, wl_registry*, uint32_t) {}};
        wl_registry_add_listener(wl_display_get_registry(w.display), &registryListener, &w);
        wl_display_roundtrip(w.display);
        if (!w.compositor || !w.shell) die("display server without xdg-shell");

        static const xdg_wm_base_listener shellListener = {
            .ping = [](void*, xdg_wm_base* shell, uint32_t serial) { xdg_wm_base_pong(shell, serial); }};
        xdg_wm_base_add_listener(w.shell, &shellListener, nullptr);
        w.surface                                         = wl_compositor_create_surface(w.compositor);
        xdg_surface* xdg                                  = xdg_wm_base_get_xdg_surface(w.shell, w.surface);
        static const xdg_surface_listener surfaceListener = {
            .configure = [](void* data, xdg_surface* s, uint32_t serial) {
                xdg_surface_ack_configure(s, serial);
                static_cast<Window*>(data)->configured = true;
            }};
        xdg_surface_add_listener(xdg, &surfaceListener, &w);
        xdg_toplevel* toplevel = xdg_surface_get_toplevel(xdg);
        // Version 1 of xdg_wm_base only sends the first two
        static const xdg_toplevel_listener toplevelListener = {
            .configure        = [](void*, xdg_toplevel*, int32_t, int32_t, wl_array*) {},
            .close            = [](void*, xdg_toplevel*) {},
            .configure_bounds = nullptr,
            .wm_capabilities  = nullptr};
        xdg_toplevel_add_listener(toplevel, &toplevelListener, nullptr);
        xdg_toplevel_set_title(toplevel, "vkbasalt-hdr-client");
        // Like Wine, every output has to be one of the client's own. The compositor also announces the ones that others bound
        // on this connection, and Wine crashes on those. The client binds none, so any is wrong.
        static const wl_surface_listener outputListener = {
            .enter = [](void*, wl_surface*, wl_output*) { die("FOREIGN OUTPUT: somebody bound a wl_output here"); },
            .leave = [](void*, wl_surface*, wl_output*) {},
            .preferred_buffer_scale     = nullptr, // not sent for version 4
            .preferred_buffer_transform = nullptr};
        wl_surface_add_listener(w.surface, &outputListener, nullptr);
        wl_surface_commit(w.surface);
        while (!w.configured)
            if (wl_display_roundtrip(w.display) < 0) die("display connection lost");
    }

    struct Phase
    {
        const Format* format;
        int frames;
        const char* until = nullptr; // goes on until this file exists
    };

    enum class Wine { No, Upstream, Fallback };

    constexpr uint64_t kTimeout = 5'000'000'000; // ns, software drivers are slow

    class Client
    {
    public:
        Client(bool dxvk, Wine wine, uint32_t width, uint32_t height) :
            m_dxvk(dxvk), m_wine(wine), m_extent{width, height}
        {
            openWindow(m_window);
            createDevice();
        }

        void run(const Phase& phase)
        {
            m_format = phase.format;
            createSwapchain();
            int replaced = 0;
            for (int frame = 0; frame < phase.frames || (phase.until && access(phase.until, F_OK) != 0);) {
                if (drawFrame()) {
                    frame++;
                    continue;
                }
                // The layer may ask for a few new swapchains while it settles, but not for one after another
                if (++replaced > 8) die("LOOP: the swapchain is replaced over and over", 3);
                createSwapchain();
            }
            std::printf(
                "phase %s done, %d frames, swapchain replaced %d times\n", phase.format->name, phase.frames, replaced);
            std::fflush(stdout);
        }

        void finish()
        {
            destroySwapchain(m_swapchain);
            vkDestroySurfaceKHR(m_instance, m_surface, nullptr);
            vkDestroyFence(m_device, m_frameFence, nullptr);
            vkDestroySemaphore(m_device, m_acquired, nullptr);
            vkDestroyBuffer(m_device, m_buffer, nullptr);
            vkFreeMemory(m_device, m_memory, nullptr);
            vkDestroyCommandPool(m_device, m_pool, nullptr);
            vkDestroyDevice(m_device, nullptr);
            vkDestroyInstance(m_instance, nullptr);
        }

    private:
        struct Image
        {
            VkImage image         = VK_NULL_HANDLE;
            VkImageView view      = VK_NULL_HANDLE; // only so the layer sees one being made
            VkSemaphore rendered  = VK_NULL_HANDLE;
            VkFence presented     = VK_NULL_HANDLE;
            bool presentFenceUsed = false;
        };

        void createDevice()
        {
            const char* instanceExtensions[] = {
                VK_KHR_SURFACE_EXTENSION_NAME, VK_KHR_WAYLAND_SURFACE_EXTENSION_NAME,
                VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME, VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME,
                VK_EXT_SURFACE_MAINTENANCE_1_EXTENSION_NAME};
            const VkApplicationInfo app = {
                .sType            = VK_STRUCTURE_TYPE_APPLICATION_INFO,
                .pApplicationName = "vkbasalt-hdr-client",
                .apiVersion       = VK_API_VERSION_1_3};
            const VkInstanceCreateInfo instanceInfo = {
                .sType                   = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
                .pApplicationInfo        = &app,
                .enabledExtensionCount   = m_dxvk ? 5u : 3u,
                .ppEnabledExtensionNames = instanceExtensions};
            must(vkCreateInstance(&instanceInfo, nullptr, &m_instance), "vkCreateInstance");

            uint32_t count = 1;
            must(vkEnumeratePhysicalDevices(m_instance, &count, &m_gpu), "vkEnumeratePhysicalDevices");
            if (!count) die("no GPU");

            const VkWaylandSurfaceCreateInfoKHR surfaceInfo = {
                .sType   = VK_STRUCTURE_TYPE_WAYLAND_SURFACE_CREATE_INFO_KHR,
                .display = m_window.display,
                .surface = m_window.surface};
            must(vkCreateWaylandSurfaceKHR(m_instance, &surfaceInfo, nullptr, &m_surface), "vkCreateWaylandSurfaceKHR");

            uint32_t extensionCount = 0;
            vkEnumerateDeviceExtensionProperties(m_gpu, nullptr, &extensionCount, nullptr);
            std::vector<VkExtensionProperties> available(extensionCount);
            vkEnumerateDeviceExtensionProperties(m_gpu, nullptr, &extensionCount, available.data());
            const auto has = [&](const char* name) {
                return std::ranges::any_of(
                    available, [&](const auto& e) { return !std::strcmp(e.extensionName, name); });
            };
            std::vector<const char*> extensions = {VK_KHR_SWAPCHAIN_EXTENSION_NAME};
            m_presentFences                     = m_dxvk && has(VK_EXT_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME);
            m_presentWait = m_dxvk && has(VK_KHR_PRESENT_ID_EXTENSION_NAME) && has(VK_KHR_PRESENT_WAIT_EXTENSION_NAME);
            m_metadata    = m_dxvk && has(VK_EXT_HDR_METADATA_EXTENSION_NAME);

            VkPhysicalDeviceSwapchainMaintenance1FeaturesEXT maintenance = {
                .sType                 = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SWAPCHAIN_MAINTENANCE_1_FEATURES_EXT,
                .swapchainMaintenance1 = VK_TRUE};
            VkPhysicalDevicePresentIdFeaturesKHR ids = {
                .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_ID_FEATURES_KHR, .presentId = VK_TRUE};
            VkPhysicalDevicePresentWaitFeaturesKHR waits = {
                .sType       = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_WAIT_FEATURES_KHR,
                .pNext       = &ids,
                .presentWait = VK_TRUE};
            void* features = nullptr;
            if (m_presentFences) {
                extensions.push_back(VK_EXT_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME);
                features = &maintenance;
            }
            if (m_presentWait) {
                extensions.push_back(VK_KHR_PRESENT_ID_EXTENSION_NAME);
                extensions.push_back(VK_KHR_PRESENT_WAIT_EXTENSION_NAME);
                ids.pNext = features;
                features  = &waits;
            }
            if (m_metadata) extensions.push_back(VK_EXT_HDR_METADATA_EXTENSION_NAME);

            const float priority                    = 1;
            const VkDeviceQueueCreateInfo queueInfo = {
                .sType            = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
                .queueFamilyIndex = 0, // graphics and present on every driver we test with
                .queueCount       = 1,
                .pQueuePriorities = &priority};
            VkBool32 supported = VK_FALSE;
            vkGetPhysicalDeviceSurfaceSupportKHR(m_gpu, 0, m_surface, &supported);
            if (!supported) die("queue family 0 cannot present");
            const VkDeviceCreateInfo deviceInfo = {
                .sType                   = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
                .pNext                   = features,
                .queueCreateInfoCount    = 1,
                .pQueueCreateInfos       = &queueInfo,
                .enabledExtensionCount   = static_cast<uint32_t>(extensions.size()),
                .ppEnabledExtensionNames = extensions.data()};
            must(vkCreateDevice(m_gpu, &deviceInfo, nullptr, &m_device), "vkCreateDevice");
            vkGetDeviceQueue(m_device, 0, 0, &m_queue);

            const VkCommandPoolCreateInfo poolInfo = {
                .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
                .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT};
            must(vkCreateCommandPool(m_device, &poolInfo, nullptr, &m_pool), "vkCreateCommandPool");
            const VkCommandBufferAllocateInfo commandInfo = {
                .sType              = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                .commandPool        = m_pool,
                .level              = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
                .commandBufferCount = 1};
            must(vkAllocateCommandBuffers(m_device, &commandInfo, &m_commands), "vkAllocateCommandBuffers");
            m_acquired   = createSemaphore();
            m_frameFence = createFence(VK_FENCE_CREATE_SIGNALED_BIT);

            const VkBufferCreateInfo bufferInfo = {
                .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                .size  = VkDeviceSize{8} * m_extent.width * m_extent.height,
                .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT};
            must(vkCreateBuffer(m_device, &bufferInfo, nullptr, &m_buffer), "vkCreateBuffer");
            VkMemoryRequirements needs;
            vkGetBufferMemoryRequirements(m_device, m_buffer, &needs);
            VkPhysicalDeviceMemoryProperties memory;
            vkGetPhysicalDeviceMemoryProperties(m_gpu, &memory);
            constexpr VkMemoryPropertyFlags wanted =
                VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
            uint32_t type = 0;
            while (!(needs.memoryTypeBits >> type & 1) || (memory.memoryTypes[type].propertyFlags & wanted) != wanted)
                if (++type == memory.memoryTypeCount) die("no host visible memory");
            const VkMemoryAllocateInfo allocation = {
                .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = needs.size, .memoryTypeIndex = type};
            must(vkAllocateMemory(m_device, &allocation, nullptr, &m_memory), "vkAllocateMemory");
            must(vkBindBufferMemory(m_device, m_buffer, m_memory, 0), "vkBindBufferMemory");
            must(vkMapMemory(m_device, m_memory, 0, VK_WHOLE_SIZE, 0, &m_mapped), "vkMapMemory");
        }

        VkSemaphore createSemaphore()
        {
            const VkSemaphoreCreateInfo info = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
            VkSemaphore semaphore            = VK_NULL_HANDLE;
            must(vkCreateSemaphore(m_device, &info, nullptr, &semaphore), "vkCreateSemaphore");
            return semaphore;
        }

        VkFence createFence(VkFenceCreateFlags flags)
        {
            const VkFenceCreateInfo info = {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, .flags = flags};
            VkFence fence                = VK_NULL_HANDLE;
            must(vkCreateFence(m_device, &info, nullptr, &fence), "vkCreateFence");
            return fence;
        }

        void destroySwapchain(VkSwapchainKHR swapchain)
        {
            if (!swapchain) return;
            for (Image& image : m_images) {
                if (image.presentFenceUsed)
                    must(
                        vkWaitForFences(m_device, 1, &image.presented, VK_TRUE, kTimeout),
                        "waiting for a present fence");
            }
            must(vkDeviceWaitIdle(m_device), "vkDeviceWaitIdle");
            for (Image& image : m_images) {
                vkDestroyImageView(m_device, image.view, nullptr);
                vkDestroySemaphore(m_device, image.rendered, nullptr);
                vkDestroyFence(m_device, image.presented, nullptr);
            }
            m_images.clear();
            vkDestroySwapchainKHR(m_device, swapchain, nullptr);
        }

        void createSwapchain()
        {
            uint32_t count = 0;
            vkGetPhysicalDeviceSurfaceFormatsKHR(m_gpu, m_surface, &count, nullptr);
            std::vector<VkSurfaceFormatKHR> formats(count);
            vkGetPhysicalDeviceSurfaceFormatsKHR(m_gpu, m_surface, &count, formats.data());
            if (std::ranges::none_of(formats, [&](const VkSurfaceFormatKHR& f) {
                    return f.format == m_format->format && f.colorSpace == m_format->colorSpace;
                })) {
                std::fprintf(stderr, "hdr-client: UNSUPPORTED %s\n", m_format->name);
                die("format not offered", 77);
            }

            VkSwapchainKHR old         = m_swapchain;
            VkColorSpaceKHR colorSpace = m_format->colorSpace;
            if (m_dxvk) {
                destroySwapchain(old);
                old = VK_NULL_HANDLE;
            }
            if (m_wine != Wine::No) colorSpace = claimLikeWine(formats);
            const VkSwapchainCreateInfoKHR info = {
                .sType            = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR,
                .surface          = m_surface,
                .minImageCount    = 4,
                .imageFormat      = m_format->format,
                .imageColorSpace  = colorSpace,
                .imageExtent      = m_extent,
                .imageArrayLayers = 1,
                .imageUsage       = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
                .imageSharingMode = VK_SHARING_MODE_EXCLUSIVE,
                .preTransform     = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR,
                .compositeAlpha   = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR,
                .presentMode      = VK_PRESENT_MODE_MAILBOX_KHR,
                .clipped          = VK_TRUE,
                .oldSwapchain     = old};
            VkSwapchainKHR next = VK_NULL_HANDLE;
            must(vkCreateSwapchainKHR(m_device, &info, nullptr, &next), "vkCreateSwapchainKHR");
            destroySwapchain(old);
            m_swapchain = next;
            m_presentId = 0;

            if (m_metadata && m_format->transfer != Transfer::Srgb) {
                const VkHdrMetadataEXT metadata = {
                    .sType                     = VK_STRUCTURE_TYPE_HDR_METADATA_EXT,
                    .displayPrimaryRed         = {0.708f, 0.292f},
                    .displayPrimaryGreen       = {0.170f, 0.797f},
                    .displayPrimaryBlue        = {0.131f, 0.046f},
                    .whitePoint                = {0.3127f, 0.3290f},
                    .maxLuminance              = 1000,
                    .minLuminance              = 0.01f,
                    .maxContentLightLevel      = 1000,
                    .maxFrameAverageLightLevel = 400};
                const auto set =
                    reinterpret_cast<PFN_vkSetHdrMetadataEXT>(vkGetDeviceProcAddr(m_device, "vkSetHdrMetadataEXT"));
                if (set) set(m_device, 1, &m_swapchain, &metadata);
            }

            vkGetSwapchainImagesKHR(m_device, m_swapchain, &count, nullptr);
            std::vector<VkImage> images(count);
            must(vkGetSwapchainImagesKHR(m_device, m_swapchain, &count, images.data()), "vkGetSwapchainImagesKHR");
            for (VkImage handle : images) {
                Image image{.image = handle, .rendered = createSemaphore(), .presented = createFence(0)};
                const VkImageViewCreateInfo viewInfo = {
                    .sType            = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
                    .image            = handle,
                    .viewType         = VK_IMAGE_VIEW_TYPE_2D,
                    .format           = m_format->format,
                    .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
                must(vkCreateImageView(m_device, &viewInfo, nullptr, &image.view), "vkCreateImageView");
                m_images.push_back(image);
            }

            must(vkWaitForFences(m_device, 1, &m_frameFence, VK_TRUE, kTimeout), "waiting for the GPU");
            const auto picture = makePicture(*m_format, m_extent.width, m_extent.height);
            std::memcpy(m_mapped, picture.data(), picture.size());
        }

        // What Wine's Wayland driver does before it creates the host swapchain. Returns the color space for it.
        VkColorSpaceKHR claimLikeWine(const std::vector<VkSurfaceFormatKHR>& formats)
        {
            const auto offered = [&](VkColorSpaceKHR colorSpace) {
                return std::ranges::any_of(formats, [&](const VkSurfaceFormatKHR& f) {
                    return f.format == m_format->format && f.colorSpace == colorSpace;
                });
            };
            VkColorSpaceKHR result = m_format->colorSpace;
            const bool mapped      = m_window.colors
                                     && (m_format->colorSpace == VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT
                                         || m_format->colorSpace == VK_COLOR_SPACE_HDR10_ST2084_EXT);
            if (mapped && offered(VK_COLOR_SPACE_PASS_THROUGH_EXT))
                result = VK_COLOR_SPACE_PASS_THROUGH_EXT;
            else if (mapped && m_wine == Wine::Fallback && offered(VK_COLOR_SPACE_SRGB_NONLINEAR_KHR))
                result = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;

            if (result == m_format->colorSpace) {
                if (mapped && m_wine == Wine::Fallback) return result; // it keeps what it has
                if (m_window.colorSurface) wp_color_management_surface_v1_destroy(m_window.colorSurface);
                m_window.colorSurface = nullptr;
                return result;
            }
            std::printf("the client owns the image description\n");
            wp_image_description_v1* description = nullptr;
            if (m_format->transfer == Transfer::Linear80) {
                description = wp_color_manager_v1_create_windows_scrgb(m_window.colors);
            } else {
                auto* creator = wp_color_manager_v1_create_parametric_creator(m_window.colors);
                wp_image_description_creator_params_v1_set_tf_named(
                    creator, WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_ST2084_PQ);
                wp_image_description_creator_params_v1_set_primaries_named(
                    creator, WP_COLOR_MANAGER_V1_PRIMARIES_BT2020);
                description = wp_image_description_creator_params_v1_create(creator);
            }
            if (!m_window.colorSurface)
                m_window.colorSurface = wp_color_manager_v1_get_surface(m_window.colors, m_window.surface);
            wp_color_management_surface_v1_set_image_description(
                m_window.colorSurface, description, WP_COLOR_MANAGER_V1_RENDER_INTENT_PERCEPTUAL);
            wp_image_description_v1_destroy(description);
            return result;
        }

        // Reads everything that arrived without waiting, also for the queues of the driver and the layer, like Wine does
        void readEvents()
        {
            wl_display* display = m_window.display;
            while (wl_display_prepare_read(display) != 0)
                wl_display_dispatch_pending(display);
            wl_display_flush(display);
            pollfd fd = {.fd = wl_display_get_fd(display), .events = POLLIN, .revents = 0};
            if (poll(&fd, 1, 0) > 0)
                wl_display_read_events(display);
            else
                wl_display_cancel_read(display);
            wl_display_dispatch_pending(display);
            if (wl_display_get_error(display)) die("display connection lost, protocol error?");
        }

        // False when the swapchain has to be replaced
        bool drawFrame()
        {
            // About the frame rate of a game: the layer needs some frames to learn about the display
            std::this_thread::sleep_for(std::chrono::milliseconds(8));
            readEvents();
            must(vkWaitForFences(m_device, 1, &m_frameFence, VK_TRUE, kTimeout), "waiting for the GPU");

            uint32_t index = 0;
            VkResult result =
                vkAcquireNextImageKHR(m_device, m_swapchain, kTimeout, m_acquired, VK_NULL_HANDLE, &index);
            if (result == VK_ERROR_OUT_OF_DATE_KHR) return false;
            must(result, "vkAcquireNextImageKHR");
            Image& image = m_images[index];
            if (image.presentFenceUsed) {
                must(vkWaitForFences(m_device, 1, &image.presented, VK_TRUE, kTimeout), "waiting for a present fence");
                vkResetFences(m_device, 1, &image.presented);
            }

            record(image.image);
            vkResetFences(m_device, 1, &m_frameFence);
            constexpr VkPipelineStageFlags stage = VK_PIPELINE_STAGE_TRANSFER_BIT;
            const VkSubmitInfo submit            = {
                .sType                = VK_STRUCTURE_TYPE_SUBMIT_INFO,
                .waitSemaphoreCount   = 1,
                .pWaitSemaphores      = &m_acquired,
                .pWaitDstStageMask    = &stage,
                .commandBufferCount   = 1,
                .pCommandBuffers      = &m_commands,
                .signalSemaphoreCount = 1,
                .pSignalSemaphores    = &image.rendered};
            must(vkQueueSubmit(m_queue, 1, &submit, m_frameFence), "vkQueueSubmit");

            VkSwapchainPresentFenceInfoEXT fenceInfo = {
                .sType          = VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_FENCE_INFO_EXT,
                .swapchainCount = 1,
                .pFences        = &image.presented};
            const uint64_t id  = ++m_presentId;
            VkPresentIdKHR ids = {.sType = VK_STRUCTURE_TYPE_PRESENT_ID_KHR, .swapchainCount = 1, .pPresentIds = &id};
            const void* next   = nullptr;
            if (m_presentFences) next = &fenceInfo;
            if (m_presentWait) {
                ids.pNext = next;
                next      = &ids;
            }
            const VkPresentInfoKHR present = {
                .sType              = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR,
                .pNext              = next,
                .waitSemaphoreCount = 1,
                .pWaitSemaphores    = &image.rendered,
                .swapchainCount     = 1,
                .pSwapchains        = &m_swapchain,
                .pImageIndices      = &index};
            image.presentFenceUsed = m_presentFences;
            if (m_dxvk) {
                auto task = std::async(std::launch::async, [&] { return vkQueuePresentKHR(m_queue, &present); });
                if (task.wait_for(std::chrono::nanoseconds(kTimeout)) != std::future_status::ready)
                    must(VK_TIMEOUT, "vkQueuePresentKHR");
                result = task.get();
            } else {
                result = vkQueuePresentKHR(m_queue, &present);
            }
            if (result != VK_ERROR_OUT_OF_DATE_KHR) must(result, "vkQueuePresentKHR");

            // DXVK's frame pacing waits for every frame, also for the one that reported the swapchain as outdated
            if (m_presentWait && (result == VK_SUCCESS || result == VK_SUBOPTIMAL_KHR)) {
                const auto wait =
                    reinterpret_cast<PFN_vkWaitForPresentKHR>(vkGetDeviceProcAddr(m_device, "vkWaitForPresentKHR"));
                const VkResult waited = wait(m_device, m_swapchain, id, kTimeout);
                if (waited != VK_ERROR_OUT_OF_DATE_KHR) must(waited, "vkWaitForPresentKHR");
            }
            return result != VK_ERROR_OUT_OF_DATE_KHR;
        }

        void record(VkImage image)
        {
            const VkCommandBufferBeginInfo begin = {
                .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
            must(vkBeginCommandBuffer(m_commands, &begin), "vkBeginCommandBuffer");
            VkImageMemoryBarrier barrier = {
                .sType               = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                .dstAccessMask       = VK_ACCESS_TRANSFER_WRITE_BIT,
                .oldLayout           = VK_IMAGE_LAYOUT_UNDEFINED,
                .newLayout           = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .image               = image,
                .subresourceRange    = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
            vkCmdPipelineBarrier(
                m_commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr,
                1, &barrier);
            const VkBufferImageCopy copy = {
                .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                .imageExtent      = {m_extent.width, m_extent.height, 1}};
            vkCmdCopyBufferToImage(m_commands, m_buffer, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
            barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            barrier.dstAccessMask = 0;
            barrier.oldLayout     = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            barrier.newLayout     = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
            vkCmdPipelineBarrier(
                m_commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, nullptr, 0,
                nullptr, 1, &barrier);
            must(vkEndCommandBuffer(m_commands), "vkEndCommandBuffer");
        }

        bool m_dxvk;
        Wine m_wine;
        VkExtent2D m_extent;
        Window m_window;
        const Format* m_format = nullptr;
        bool m_presentFences = false, m_presentWait = false, m_metadata = false;

        VkInstance m_instance      = VK_NULL_HANDLE;
        VkPhysicalDevice m_gpu     = VK_NULL_HANDLE;
        VkSurfaceKHR m_surface     = VK_NULL_HANDLE;
        VkDevice m_device          = VK_NULL_HANDLE;
        VkQueue m_queue            = VK_NULL_HANDLE;
        VkCommandPool m_pool       = VK_NULL_HANDLE;
        VkCommandBuffer m_commands = VK_NULL_HANDLE;
        VkSemaphore m_acquired     = VK_NULL_HANDLE;
        VkFence m_frameFence       = VK_NULL_HANDLE;
        VkBuffer m_buffer          = VK_NULL_HANDLE;
        VkDeviceMemory m_memory    = VK_NULL_HANDLE;
        void* m_mapped             = nullptr;
        VkSwapchainKHR m_swapchain = VK_NULL_HANDLE;
        uint64_t m_presentId       = 0;
        std::vector<Image> m_images;
    };

    int run(int argc, char** argv)
    {
        bool dxvk      = false;
        Wine wine      = Wine::No;
        const char* until = nullptr;
        unsigned width = 1280, height = 720;
        std::vector<Phase> phases;
        for (int i = 0; i < argc; i++) {
            const std::string arg = argv[i];
            if (arg == "--dxvk") {
                dxvk = true;
            } else if (arg == "--wine") {
                wine = Wine::Upstream;
            } else if (arg == "--wine-fallback") {
                wine = Wine::Fallback;
            } else if (arg == "--until" && i + 1 < argc) {
                until = argv[++i];
            } else if (arg == "--size" && i + 1 < argc) {
                if (std::sscanf(argv[++i], "%ux%u", &width, &height) != 2) die("--size WxH");
            } else {
                const size_t colon   = arg.find(':');
                const Format* format = findFormat(arg.substr(0, colon));
                if (!format) die(("unknown format " + arg).c_str());
                phases.push_back({format, colon == std::string::npos ? 120 : std::atoi(arg.c_str() + colon + 1)});
            }
        }
        if (phases.empty()) die("no phases");
        phases.back().until = until;
        Client client(dxvk, wine, width, height);
        for (const Phase& phase : phases)
            client.run(phase);
        client.finish();
        return 0;
    }
} // namespace

int main(int argc, char** argv)
{
    if (argc > 1 && !std::strcmp(argv[1], "run")) return run(argc - 2, argv + 2);
    if (argc > 1 && !std::strcmp(argv[1], "check")) return check(argc - 2, argv + 2);
    if (argc > 1 && !std::strcmp(argv[1], "check-pattern")) return checkPattern(argc - 2, argv + 2);
    if (argc > 1 && !std::strcmp(argv[1], "check-overlay")) return checkOverlay(argc - 2, argv + 2);
    std::fprintf(
        stderr, "usage: %s run|check|check-pattern|check-overlay ..., see the top of tools/hdr_client.cpp\n", argv[0]);
    return 1;
}
