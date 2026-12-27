#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace vkBasalt
{
    // Finished JPEGs of one and the same frame
    struct SharedPictures
    {
        std::vector<uint8_t> sdr; // empty = the picture failed
        std::vector<uint8_t> hdr; // with a gain map, only when the frame was HDR
        std::vector<uint8_t>
            off; // without the effects, in a native HDR game with a gain map. Empty when there is none.
        bool autoHdr = false;     // then sdr is what the game shows with Auto HDR off
    };
    // Called once, from the thread that encoded them
    using PictureReceiver = std::function<void(const SharedPictures& pictures)>;

    // "Share My Look": takes a picture of the next frame without the overlay, and writes the page for the browser with it to
    // the player's Downloads folder. The picture also becomes a file next to the page,
    // with one for HDR and one without the effects.
    // name: of the preset, empty when it has none.
    void requestSharePage(const std::string& game, const std::string& look, const std::string& name = "");
    bool sharePageRequested();
    // For the frame that gets captured: hands the request over, empty without one
    PictureReceiver takeSharePageRequest();

    struct ShareResult
    {
        bool failed = false;
        std::string text; // for the player
    };
    // Once, when the page is written
    std::optional<ShareResult> takeShareResult();
} // namespace vkBasalt
