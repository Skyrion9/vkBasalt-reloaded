#include "hdr_detect.hpp"

#include <unistd.h>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>

#include "config.hpp"
#include "display_info.hpp"
#include "logger.hpp"
#include "surface_color.hpp"

namespace vkBasalt
{
    // Reference white of PQ content, ITU-R BT.2408
    static constexpr float kPqReferenceNits = 203.0f;

    static std::string readConfigFile(const char* name)
    {
        const char* home = std::getenv("HOME");
        if (!home) return "";
        std::ifstream file(std::string(home) + "/.config/" + name, std::ios::binary);
        return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
    }

    static float parseFloat(std::string_view text, float fallback)
    {
        float value = fallback;
        std::from_chars(text.data(), text.data() + text.size(), value);
        return value;
    }

    // Index after the string that starts at pos
    static size_t skipString(std::string_view text, size_t pos)
    {
        for (pos++; pos < text.size(); pos++) {
            if (text[pos] == '\\')
                pos++;
            else if (text[pos] == '"')
                return pos + 1;
        }
        return text.size();
    }

    // Index after the bracket that closes the object starting at pos
    static size_t skipObject(std::string_view text, size_t pos)
    {
        int depth = 0;
        while (pos < text.size()) {
            const char c = text[pos];
            if (c == '"') {
                pos = skipString(text, pos);
                continue;
            }
            if (c == '{' || c == '[') depth++;
            if (c == '}' || c == ']') depth--;
            pos++;
            if (depth == 0) return pos;
        }
        return text.size();
    }

    // Value of a key that belongs to the object itself, not to an object inside it. Strings come without quotes, a missing
    // key gives an empty result.
    static std::string_view objectValue(std::string_view object, std::string_view key)
    {
        size_t pos = 1;
        while (pos < object.size()) {
            const char c = object[pos];
            if (c == '{' || c == '[') {
                pos = skipObject(object, pos);
                continue;
            }
            if (c != '"') {
                pos++;
                continue;
            }
            const size_t end            = skipString(object, pos);
            const std::string_view name = object.substr(pos + 1, end - pos - 2);
            const size_t colon          = object.find_first_not_of(" \t\r\n", end);
            pos                         = end;
            if (name != key || colon == std::string_view::npos || object[colon] != ':') continue;

            const size_t value = object.find_first_not_of(" \t\r\n", colon + 1);
            if (value == std::string_view::npos) return {};
            if (object[value] == '"') return object.substr(value + 1, skipString(object, value) - value - 2);
            return object.substr(value, object.find_first_of(",}] \t\r\n", value) - value);
        }
        return {};
    }

    // kwinoutputconfig.json (Plasma 6): every display is an object with a connectorName and the settings next to it
    static std::vector<DisplayHdrInfo> parseKwinOutputs(std::string_view json)
    {
        std::vector<DisplayHdrInfo> displays;
        size_t pos = 0;
        while (pos < json.size()) {
            if (json[pos] == '"') {
                pos = skipString(json, pos);
                continue;
            }
            if (json[pos] != '{') {
                pos++;
                continue;
            }
            const size_t end              = skipObject(json, pos);
            const std::string_view object = json.substr(pos, end - pos);
            const std::string_view name   = objectValue(object, "connectorName");
            if (name.empty()) {
                pos++; // a wrapper, look inside
                continue;
            }
            pos = end;
            if (objectValue(object, "highDynamicRange") != "true") continue;

            DisplayHdrInfo info;
            info.name             = name;
            info.peakOverrideNits = parseFloat(objectValue(object, "maxPeakBrightnessOverride"), 0.0f);
            // Same formula as KWin: the brightness slider dims SDR white down to 5 nits
            const float sdr        = parseFloat(objectValue(object, "sdrBrightness"), info.sdrWhiteNits);
            const float brightness = std::clamp(parseFloat(objectValue(object, "brightness"), 1.0f), 0.0f, 1.0f);
            info.sdrWhiteNits      = 5.0f + (sdr - 5.0f) * brightness;
            displays.push_back(info);
        }
        return displays;
    }

    // What the compositor assumes about our image, in the image's own nits
    struct ContentRange
    {
        float referenceNits = kPqReferenceNits;
        float maxNits       = kMaxPeakNits; // everything above is cut off
    };

    // KWin ignores the metadata of Wine games and assumes the calibration from KDE's HDR settings, see
    // SurfaceItemWayland::handleColorDescriptionChanged. Its reference white then replaces the usual 203 nits, and it clips
    // the image at MaxLuminance even when the display could show more. The fallbacks are KWin's.
    static const ContentRange& contentRange()
    {
        static const ContentRange range = []() -> ContentRange {
            char path[4096];
            const ssize_t length = readlink("/proc/self/exe", path, sizeof(path));
            const std::string_view exe(path, length > 0 ? static_cast<size_t>(length) : 0);
            if (!exe.ends_with("wine-preloader") && !exe.ends_with("wine64-preloader")) return {};

            const char* desktop = std::getenv("XDG_CURRENT_DESKTOP");
            if (!desktop || std::string_view(desktop).find("KDE") == std::string_view::npos) return {};

            ContentRange calibrated{.referenceNits = kPqReferenceNits, .maxNits = 1000.0f};
            const std::string kwinrc = readConfigFile("kwinrc");
            const size_t section     = kwinrc.find("[Windows_HDR]");
            if (section == std::string::npos) return calibrated;
            const size_t end = kwinrc.find("\n[", section);

            const auto readNits = [&](std::string_view name, float fallback) {
                const size_t key = kwinrc.find(name, section);
                if (key == std::string::npos || key > end) return fallback;
                const float value = parseFloat(std::string_view(kwinrc).substr(key + name.size()), fallback);
                return value > 0.0f ? value : fallback;
            };
            calibrated.referenceNits = readNits("\nReference=", calibrated.referenceNits);
            calibrated.maxNits       = std::min(readNits("\nMaxLuminance=", calibrated.maxNits), kMaxPeakNits);
            return calibrated;
        }();
        return range;
    }

    const std::vector<DisplayHdrInfo>& getAllDetectedHdrDisplays()
    {
        static const std::vector<DisplayHdrInfo> displays = parseKwinOutputs(readConfigFile("kwinoutputconfig.json"));
        return displays;
    }

    static const DisplayHdrInfo* selectDisplay(Config* pConfig, const std::string& monitorName)
    {
        const char* desktop  = std::getenv("XDG_CURRENT_DESKTOP");
        const auto& displays = getAllDetectedHdrDisplays();
        // The file stays behind after switching to another desktop
        if (displays.empty() || !desktop || std::string_view(desktop).find("KDE") == std::string_view::npos)
            return nullptr;

        const std::string selected = pConfig ? pConfig->getOption<std::string>("targetHdrDisplay", "auto") : "auto";
        for (const std::string& name : {monitorName, selected}) {
            for (const auto& display : displays) {
                if (display.name == name) return &display;
            }
        }
        return &displays[0];
    }

    // The EDID doesn't change while the game runs, and sysfs reads are too slow for every rebuild
    static float edidPeakNits(const std::string& connector)
    {
        static std::string cachedConnector;
        static std::optional<float> cachedPeak;
        if (!cachedPeak || cachedConnector != connector) {
            cachedConnector = connector;
            cachedPeak      = readEdidHdrCapabilities(connector).maxLuminance;
        }
        return *cachedPeak;
    }

    HdrPeak resolveHdrPeak(Config* pConfig, uint64_t surfaceKey, const std::string& monitorName, bool allowOverride)
    {
        if (allowOverride && pConfig) {
            const float manual = pConfig->getOption<float>(kPeakOverrideKey, 0.0f);
            if (manual > 0.0f)
                return {.nits = std::clamp(manual, kMinPeakNits, kMaxPeakNits), .source = HdrPeak::Source::Override};
        }

        // Content white lands on the display's SDR white, so the room above it is the same ratio in both. Below 1 makes no
        // sense, a display always reaches its own SDR white.
        const auto toContentPeak = [](float peak, float displayWhite, HdrPeak::Source source) -> HdrPeak {
            const ContentRange& range = contentRange();
            const float headroom      = std::max(peak / std::max(displayWhite, 1.0f), 1.0f);
            const float nits          = headroom * range.referenceNits;
            if (nits > range.maxNits && range.maxNits < kMaxPeakNits)
                return {.nits = range.maxNits, .source = HdrPeak::Source::KdeCalibration};
            return {.nits = std::min(nits, kMaxPeakNits), .source = source};
        };

        if (const auto luminance = getSurfaceLuminance(surfaceKey)) {
            return toContentPeak(luminance->targetPeak, luminance->referenceWhite, HdrPeak::Source::Compositor);
        }
        if (const DisplayHdrInfo* display = selectDisplay(pConfig, monitorName)) {
            const float peak =
                display->peakOverrideNits > 0.0f ? display->peakOverrideNits : edidPeakNits(display->name);
            if (peak > 0.0f) return toContentPeak(peak, display->sdrWhiteNits, HdrPeak::Source::Kde);
        }
        if (const float peak = edidPeakNits(monitorName); peak > 0.0f)
            return {.nits = std::clamp(peak, kMinPeakNits, kMaxPeakNits), .source = HdrPeak::Source::Edid};
        return {};
    }

    static float displayContentPeak(const SurfaceLuminance& luminance)
    {
        const float headroom = std::max(luminance.targetPeak / std::max(luminance.referenceWhite, 1.0f), 1.0f);
        return std::min(headroom * contentRange().referenceNits, kMaxPeakNits);
    }

    HdrPeak resolveDisplayEncodedPeak(Config* pConfig, const SurfaceLuminance& shown, bool allowOverride)
    {
        const float display = displayContentPeak(shown);
        HdrPeak peak{.nits = display, .source = HdrPeak::Source::Compositor, .codeNits = display};
        const float manual = allowOverride ? pConfig->getOption<float>(kPeakOverrideKey, 0.0f) : 0.0f;
        if (manual > 0.0f) {
            peak.nits   = std::clamp(manual, kMinPeakNits, kMaxPeakNits);
            peak.source = HdrPeak::Source::Override;
        }
        return peak;
    }

    HdrPeak autoHdrPeak(HdrPeak peak)
    {
        const bool knowsDesktopWhite = peak.source == HdrPeak::Source::Compositor || peak.source == HdrPeak::Source::Kde
                                       || peak.source == HdrPeak::Source::KdeCalibration;
        const float white            = contentRange().referenceNits;
        if (knowsDesktopWhite && peak.nits > white) peak.nits = std::sqrt(white * peak.nits);
        return peak;
    }

    bool kdeLimitsThisProcess()
    {
        return contentRange().maxNits < kMaxPeakNits;
    }

    bool kdeLimitCostsHighlights(const SurfaceLuminance& luminance)
    {
        return displayContentPeak(luminance) > contentRange().maxNits * 1.05f;
    }

    float automaticWhiteNits(bool nativeHdr)
    {
        return nativeHdr ? kDefaultNativeHdrWhiteNits : contentRange().referenceNits;
    }

    float resolveWhiteNits(Config* pConfig, bool nativeHdr)
    {
        if (!pConfig) return automaticWhiteNits(nativeHdr);
        float manual = pConfig->getOption<float>(kWhitePointKey, -1.0f);
        // An old value would hide the automatic one in SDR games. In native HDR games nothing is detected, so it stays.
        if (manual < 0.0f && nativeHdr) manual = pConfig->getOption<float>(kOldWhitePointKey, 0.0f);
        if (manual > 0.0f && pConfig->getOption<std::string>(kWhitePointKey, "").ends_with('%'))
            return automaticWhiteNits(nativeHdr) * manual * 0.01f;
        return manual > 0.0f ? manual : automaticWhiteNits(nativeHdr);
    }

    std::string whitePercentToConfig(float percent)
    {
        return std::to_string(std::lround(percent)) + "%";
    }

    const char* hdrPeakSourceName(HdrPeak::Source source)
    {
        switch (source) {
            case HdrPeak::Source::Override: return "set manually";
            case HdrPeak::Source::Compositor: return "from the compositor";
            case HdrPeak::Source::Kde: return "from the KDE display settings";
            case HdrPeak::Source::KdeCalibration: return "limit of the KDE HDR calibration";
            case HdrPeak::Source::Edid: return "from the monitor (EDID)";
            case HdrPeak::Source::Fallback: break;
        }
        return "display unknown, safe default";
    }

} // namespace vkBasalt
