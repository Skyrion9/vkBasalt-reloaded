#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "surface_color.hpp"

namespace vkBasalt
{

    // Config key of the manual SDR white point: nits, or with a % sign relative to the automatic one ("120%"), so it keeps
    // following the desktop. Missing or 0 = automatic.
    inline constexpr const char* kWhitePointKey = "sdrWhitePointOverride";
    // Its key in older versions, which also wrote their default there. Only native HDR games still use it, see
    // resolveWhiteNits.
    inline constexpr const char* kOldWhitePointKey = "sdrWhitePointNits";
    // Automatic in a native HDR game with Manual Calibration, where it is a gain on an image that is bright already (203 =
    // unchanged). The game doesn't tell its own white, so there is nothing to match.
    inline constexpr float kDefaultNativeHdrWhiteNits = 220.0f;
    // Peak when nothing reports one. Too low only costs some highlight brightness, too high clips.
    inline constexpr float kFallbackPeakNits = 400.0f;
    // Config key of the manual peak. Missing or 0 = automatic.
    inline constexpr const char* kPeakOverrideKey = "hdrPeakOverride";
    inline constexpr float kMinPeakNits           = 200.0f;
    inline constexpr float kMaxPeakNits           = 10000.0f;

    // An HDR display from KWin's settings file
    struct DisplayHdrInfo
    {
        std::string name;                // connector, e.g. "DP-1"
        float peakOverrideNits = 0.0f;   // set by the user in KDE, 0 = the display's own value
        float sdrWhiteNits     = 200.0f; // brightness KWin shows SDR white at
    };

    // The brightest PQ level that is still visible on the display. Compositors scale HDR content so that its reference white
    // (203 nits) lands on the SDR brightness of the display, so this differs from the peak in the monitor's data sheet.
    struct HdrPeak
    {
        enum class Source : uint8_t { Override, Compositor, Kde, KdeCalibration, Edid, Fallback };
        float nits    = kFallbackPeakNits;
        Source source = Source::Fallback;
        // Level a code of 1.0 stands for in an image encoded for the display (LogicalSwapchain::displayEncoded), 0 = HDR10
        float codeNits = 0.0f;
    };

    class Config; // Forward declaration

    // surfaceKey: the VkSurfaceKHR of the swapchain. allowOverride = false ignores the user's value.
    HdrPeak
    resolveHdrPeak(Config* pConfig, uint64_t surfaceKey, const std::string& monitorName, bool allowOverride = true);
    // The same for a swapchain with displayEncoded, where only the display itself limits the image. shown is what the
    // image description in use says.
    HdrPeak resolveDisplayEncodedPeak(Config* pConfig, const SurfaceLuminance& shown, bool allowOverride = true);
    // The brightest level for the white of SDR games. With the display's whole peak their whites would stay at full brightness
    // however far the desktop is dimmed. The geometric mean of desktop white and peak always follows the brightness setting and
    // leaves room for highlights. A manual peak, or one without knowing the desktop's white, stays as it is.
    HdrPeak autoHdrPeak(HdrPeak peak);
    // Whether KWin applies the limits of KDE's HDR calibration to this process
    bool kdeLimitsThisProcess();
    // Whether KWin would cut off levels that the display can show
    bool kdeLimitCostsHighlights(const SurfaceLuminance& luminance);
    const char* hdrPeakSourceName(HdrPeak::Source source);

    // White of SDR games that looks as bright as white in the desktop's other windows: the level the compositor takes for the
    // reference white of our image. It follows the desktop's brightness by itself, only KDE's HDR calibration changes it.
    float automaticWhiteNits(bool nativeHdr);
    // The user's value, or the automatic one
    float resolveWhiteNits(Config* pConfig, bool nativeHdr);
    // The config value for a white point of percent of the automatic one
    std::string whitePercentToConfig(float percent);

    // Returns a list of all detected HDR displays for the UI dropdown
    const std::vector<DisplayHdrInfo>& getAllDetectedHdrDisplays();

} // namespace vkBasalt
