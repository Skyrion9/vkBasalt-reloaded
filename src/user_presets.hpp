#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// Presets that players shared, see presets/README.md. No ImGui and no Vulkan in here.
namespace vkBasalt
{
    // The files in presets/, written by pack_user_presets.sh. Ends with an entry of null pointers.
    struct PackedPreset
    {
        const char* id; // file name without .conf
        const char* text;
    };
    extern const PackedPreset kPackedPresets[];

    using PresetSettings = std::vector<std::pair<std::string, std::string>>;

    struct UserPreset
    {
        std::string id;
        std::string name;
        std::string author; // name on GitHub
        std::string game;   // it was made for, may be empty
        std::string about;  // may be empty
        std::string effects;
        PresetSettings settings; // without the effects
    };

    // Whether key is a setting of a built in effect: these start with the effect's name, as in smaaThreshold. Only such
    // settings can be in a user preset, so it never touches hotkeys, folders or the HDR calibration.
    bool isEffectSetting(std::string_view key);
    // The same without the ones that only make sense on the player's own computer: files, and debug views
    bool isShareableSetting(std::string_view key);
    // Whether everybody has the effect: built in, and works without a file
    bool isShareableEffect(const std::string& name);

    // Skips every line that is not a setting allowed in a user preset. Without a name or without effects it has no name.
    UserPreset parseUserPreset(const std::string& id, std::string_view text);
    // The ones built into the layer, sorted by name
    const std::vector<UserPreset>& userPresets();

    struct SharePicture
    {
        std::span<const uint8_t> sdr; // JPEG, empty = no picture
        std::span<const uint8_t> hdr; // JPEG of the same frame, empty = it was not HDR
        std::span<const uint8_t> off; // JPEG of the same frame without the effects, empty = there is none
        std::string sdrFile;          // the same next to the page, empty = there is none
        std::string hdrFile;
        std::string offFile;
        bool autoHdr = false; // the HDR comes from Auto HDR, not from the game
    };

    // A web page for the browser that shows the picture and the settings and leads to the filled in form on GitHub. Sends
    // nothing by itself. A link can't carry a picture, so the page copies it and the player pastes it into the form.
    // name: of the preset when the player saved it under one, can be changed in the page.
    std::string makeSharePage(
        const std::string& game,
        const std::string& presetText,
        const SharePicture& picture = {},
        const std::string& name     = "");
} // namespace vkBasalt
