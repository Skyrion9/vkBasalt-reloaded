#pragma once
#include <string>
#include <vector>

namespace vkBasalt
{

    // SDR white when neither the config nor the display says otherwise. Brighter than the 203 nits of ITU-R BT.2408, which
    // looks dim next to HDR highlights in games.
    inline constexpr float kDefaultSdrWhiteNits = 220.0f;

    struct DisplayHdrInfo
    {
        std::string name;
        std::string monitorName;
        float peakBrightnessNits = 1000.0f;
        float sdrWhitePointNits  = kDefaultSdrWhiteNits;
        bool detected            = false;
        std::string source       = "default";
    };

    class Config; // Forward declaration

    DisplayHdrInfo detectDisplayHdrCalibration(Config* pConfig, const std::string& monitorName = "");

    // Returns a list of all detected HDR displays for the UI dropdown
    std::vector<DisplayHdrInfo> getAllDetectedHdrDisplays();

} // namespace vkBasalt
