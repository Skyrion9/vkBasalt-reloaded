// vkbasalt-image-diff: compare two capture sets written by test_perf.sh --capture, or two EXR screenshots.
//
// Each capture set holds one directory per case with before.exr (effect input) and after.exr (effect output),
// written by the layer's screenshot code as linear light decoded from the swapchain values. Pixels are
// re-encoded to sRGB code values (8 bit by default) so differences are reported in display codes.
//
//   before.exr  must match between the two sets, otherwise the inputs differed and the comparison is void.
//   after.exr   max / mean code difference, share of differing pixels, PSNR.
//
// --hdr compares after.exr as 10 bit PQ code values instead, for captures of an HDR10 swapchain (autoHdr=on). The sRGB
// codes clamp at 100 nits, which hides every difference in brighter pixels. before.exr stays in sRGB codes, it is the
// game's SDR image.
//
// --max-differing PERCENT: that share of the pixels may exceed --max-code-diff, for effects that are not deterministic.
//
// Exit status: 0 when every case stays within --max-code-diff, 1 otherwise or on missing files / mismatched
// inputs, 2 on usage errors.
//
// Usage:
//   vkbasalt-image-diff REF_DIR TEST_DIR [--hdr] [--max-code-diff N] [--max-differing PERCENT] [--bits 8|10] [--ignore-below N] [--heatmap DIR]
//   vkbasalt-image-diff REF.exr TEST.exr [same options]

#include <tinyexr.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <limits>
#include <optional>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace
{
    struct Options
    {
        std::string ref, test, heatmapDir;
        int maxCodeDiff     = 1;
        int bits            = 8;
        int ignoreBelow     = 0;
        bool hdr            = false;
        double maxDiffering = 0.0; // percent of the pixels that may exceed maxCodeDiff
    };

    struct Image
    {
        int width = 0, height = 0;
        std::vector<int32_t> codes; // RGB code values, width * height * 3
    };

    struct Stats
    {
        int maxDiff         = 0;
        double meanDiff     = 0.0;
        double differingPct = 0.0;
        double aboveIgnPct  = 0.0;
        double mse          = 0.0;
        std::vector<uint8_t> perPixel; // max channel difference, clamped to 255
    };

    int32_t linearToCode(float linear, int scale)
    {
        float c    = std::clamp(linear, 0.0f, 1.0f);
        float srgb = (c <= 0.0031308f) ? c * 12.92f : 1.055f * std::pow(c, 1.0f / 2.4f) - 0.055f;
        return static_cast<int32_t>(std::lround(srgb * static_cast<float>(scale)));
    }

    // Linear 1.0 = 100 nits, like the layer's screenshot code writes it.
    int32_t linearToPqCode(float linear)
    {
        const double l  = std::pow(std::clamp(static_cast<double>(linear) / 100.0, 0.0, 1.0), 0.1593017578125);
        const double pq = std::pow((0.8359375 + 18.8515625 * l) / (1.0 + 18.6875 * l), 78.84375);
        return static_cast<int32_t>(std::lround(pq * 1023.0));
    }

    std::optional<Image> loadCodes(const std::string& path, int bits, bool pq)
    {
        float* rgba     = nullptr;
        int w           = 0;
        int h           = 0;
        const char* err = nullptr;
        if (LoadEXR(&rgba, &w, &h, path.c_str(), &err) != TINYEXR_SUCCESS) {
            std::fprintf(stderr, "cannot read %s: %s\n", path.c_str(), err ? err : "unknown error");
            if (err) FreeEXRErrorMessage(err);
            return std::nullopt;
        }
        Image img;
        img.width  = w;
        img.height = h;
        img.codes.resize(static_cast<size_t>(w) * h * 3);
        const int scale = (1 << bits) - 1;
        for (size_t i = 0; i < static_cast<size_t>(w) * h; i++) {
            for (int c = 0; c < 3; c++) {
                img.codes[i * 3 + c] = pq ? linearToPqCode(rgba[i * 4 + c]) : linearToCode(rgba[i * 4 + c], scale);
            }
        }
        std::free(rgba);
        return img;
    }

    Stats compare(const Image& a, const Image& b, int ignoreBelow)
    {
        Stats s;
        const size_t pixels = static_cast<size_t>(a.width) * a.height;
        s.perPixel.resize(pixels);
        size_t differing = 0, aboveIgnore = 0;
        double sumAbs = 0.0, sumSq = 0.0;
        for (size_t i = 0; i < pixels; i++) {
            int pixelMax = 0;
            for (int c = 0; c < 3; c++) {
                int d    = std::abs(a.codes[i * 3 + c] - b.codes[i * 3 + c]);
                pixelMax = std::max(pixelMax, d);
                sumAbs += d;
                sumSq += static_cast<double>(d) * d;
            }
            s.maxDiff     = std::max(s.maxDiff, pixelMax);
            s.perPixel[i] = static_cast<uint8_t>(std::min(pixelMax, 255));
            if (pixelMax > 0) differing++;
            if (pixelMax > ignoreBelow) aboveIgnore++;
        }
        s.meanDiff     = sumAbs / static_cast<double>(pixels * 3);
        s.mse          = sumSq / static_cast<double>(pixels * 3);
        s.differingPct = 100.0 * static_cast<double>(differing) / static_cast<double>(pixels);
        s.aboveIgnPct  = 100.0 * static_cast<double>(aboveIgnore) / static_cast<double>(pixels);
        return s;
    }

    bool withinLimits(const Stats& s, const Options& o)
    {
        const auto over = std::ranges::count_if(s.perPixel, [&](uint8_t d) { return d > o.maxCodeDiff; });
        return 100.0 * static_cast<double>(over) <= o.maxDiffering * static_cast<double>(s.perPixel.size());
    }

    double psnr(double mse, int bits)
    {
        if (mse == 0.0) return std::numeric_limits<double>::infinity();
        const double peak = static_cast<double>((1 << bits) - 1);
        return 10.0 * std::log10(peak * peak / mse);
    }

    // Binary PPM: 0 = black, 1 code = dim green, >= 4 codes = full red, so single code noise stays visible
    // but distinct from real differences. PPM keeps the tool free of an image encoder dependency.
    void writeHeatmap(const Stats& s, int width, int height, const fs::path& path)
    {
        std::ofstream out(path, std::ios::binary);
        out << "P6\n" << width << " " << height << "\n255\n";
        for (uint8_t d : s.perPixel) {
            uint8_t px[3] = {
                static_cast<uint8_t>(std::min<int>(d, 4) * 255 / 4), static_cast<uint8_t>(d == 1 ? 96 : 0), 0};
            out.write(reinterpret_cast<const char*>(px), 3);
        }
    }

    // Compares one image pair; nullopt with a printed reason on failure.
    std::optional<Stats> comparePair(const fs::path& ref, const fs::path& test, const Options& o, bool pq)
    {
        auto a = loadCodes(ref.string(), o.bits, pq);
        auto b = loadCodes(test.string(), o.bits, pq);
        if (!a || !b) return std::nullopt;
        if (a->width != b->width || a->height != b->height) {
            std::printf("size mismatch %dx%d vs %dx%d", a->width, a->height, b->width, b->height);
            return std::nullopt;
        }
        return compare(*a, *b, o.ignoreBelow);
    }

    bool parseArgs(int argc, char** argv, Options& o)
    {
        std::vector<std::string> positional;
        for (int i = 1; i < argc; i++) {
            std::string a = argv[i];
            auto next     = [&]() -> const char* { return (i + 1 < argc) ? argv[++i] : nullptr; };
            if (a == "--max-code-diff" || a == "--bits" || a == "--ignore-below" || a == "--heatmap"
                || a == "--max-differing") {
                const char* v = next();
                if (!v) return false;
                if (a == "--max-code-diff") o.maxCodeDiff = std::atoi(v);
                if (a == "--bits") o.bits = std::atoi(v);
                if (a == "--ignore-below") o.ignoreBelow = std::atoi(v);
                if (a == "--heatmap") o.heatmapDir = v;
                if (a == "--max-differing") o.maxDiffering = std::atof(v);
            } else if (a == "--hdr") {
                o.hdr = true;
            } else if (a == "-h" || a == "--help" || a.rfind("--", 0) == 0) {
                return false;
            } else {
                positional.push_back(a);
            }
        }
        if (positional.size() != 2 || (o.bits != 8 && o.bits != 10)) return false;
        if (o.hdr) o.bits = 10; // PQ codes, also the PSNR scale
        o.ref  = positional[0];
        o.test = positional[1];
        return true;
    }
} // namespace

int main(int argc, char** argv)
{
    Options o;
    if (!parseArgs(argc, argv, o)) {
        std::fprintf(
            stderr,
            "usage: %s REF TEST [--hdr] [--max-code-diff N] [--max-differing PERCENT] [--bits 8|10] [--ignore-below N] "
            "[--heatmap DIR]\n"
            "  REF/TEST are capture directories from test_perf.sh --capture, or two .exr files.\n"
            "  --hdr compares after.exr in 10 bit PQ codes, use it for autoHdr=on captures.\n",
            argv[0]);
        return 2;
    }
    if (!o.heatmapDir.empty()) fs::create_directories(o.heatmapDir);

    // Single image mode
    if (fs::is_regular_file(o.ref) && fs::is_regular_file(o.test)) {
        auto s = comparePair(o.ref, o.test, o, o.hdr);
        if (!s) {
            std::printf("\nFAIL\n");
            return 1;
        }
        bool ok = withinLimits(*s, o);
        std::printf(
            "%s max %d  mean %.4f  differing %.3f%%  >%d: %.3f%%  PSNR %.2f dB\n", ok ? "OK  " : "FAIL", s->maxDiff,
            s->meanDiff, s->differingPct, o.ignoreBelow, s->aboveIgnPct, psnr(s->mse, o.bits));
        if (!o.heatmapDir.empty()) {
            auto img = loadCodes(o.ref, o.bits, o.hdr);
            if (img) writeHeatmap(*s, img->width, img->height, fs::path(o.heatmapDir) / "diff.ppm");
        }
        return ok ? 0 : 1;
    }

    std::vector<std::string> cases;
    if (fs::is_directory(o.ref)) {
        for (const auto& e : fs::directory_iterator(o.ref)) {
            if (e.is_directory()) cases.push_back(e.path().filename().string());
        }
    }
    std::sort(cases.begin(), cases.end());
    if (cases.empty()) {
        std::printf("No case directories in %s\n", o.ref.c_str());
        return 1;
    }

    bool failed = false;
    std::printf(
        "%-24s %-7s %4s %8s %9s %8s %9s\n", "case", "input", "max", "mean", "differ%",
        (">" + std::to_string(o.ignoreBelow) + "%").c_str(), "PSNR dB");
    for (const auto& c : cases) {
        fs::path rDir = fs::path(o.ref) / c, tDir = fs::path(o.test) / c;
        if (!fs::is_regular_file(rDir / "after.exr") || !fs::is_regular_file(tDir / "after.exr")) {
            std::printf("%-24s MISSING after.exr\n", c.c_str());
            failed = true;
            continue;
        }

        // The input must be identical, otherwise differences are not caused by the build.
        std::string input = "n/a";
        if (fs::is_regular_file(rDir / "before.exr") && fs::is_regular_file(tDir / "before.exr")) {
            auto b = comparePair(rDir / "before.exr", tDir / "before.exr", o, false);
            input  = (b && b->maxDiff == 0) ? "same" : "DIFFERS";
        }

        std::printf("%-24s %-7s ", c.c_str(), input.c_str());
        auto s = comparePair(rDir / "after.exr", tDir / "after.exr", o, o.hdr);
        if (!s) {
            std::printf("  FAIL\n");
            failed = true;
            continue;
        }
        bool bad = !withinLimits(*s, o) || input == "DIFFERS";
        failed |= bad;
        std::printf(
            "%4d %8.4f %9.3f %8.3f %9.2f%s\n", s->maxDiff, s->meanDiff, s->differingPct, s->aboveIgnPct,
            psnr(s->mse, o.bits), bad ? "  FAIL" : "");
        if (!o.heatmapDir.empty()) {
            auto img = loadCodes((rDir / "after.exr").string(), o.bits, o.hdr);
            if (img) writeHeatmap(*s, img->width, img->height, fs::path(o.heatmapDir) / (c + ".ppm"));
        }
    }

    std::printf("\n");
    if (failed) {
        std::printf(
            "FAIL: differences above %d code value(s), missing captures or mismatched inputs.\n", o.maxCodeDiff);
        return 1;
    }
    std::printf("OK: all cases within %d code value(s).\n", o.maxCodeDiff);
    return 0;
}
