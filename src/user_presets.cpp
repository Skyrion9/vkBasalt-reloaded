#include "user_presets.hpp"

#include "effect_registry.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace vkBasalt
{
    namespace
    {
        constexpr const char* kNewIssue =
            "https://github.com/Skyrion9/vkBasalt-reloaded/issues/new?template=user_preset.yml";
        // GitHub refuses longer addresses. The user then copies the text from the page.
        constexpr size_t kMaxAddress  = 7500;
        constexpr size_t kMaxText     = 240;
        constexpr size_t kMaxValue    = 32;
        constexpr size_t kMaxSettings = 400;

        std::string_view trimmed(std::string_view s)
        {
            const size_t start = s.find_first_not_of(" \t\r");
            return start == std::string_view::npos ? std::string_view()
                                                   : s.substr(start, s.find_last_not_of(" \t\r") - start + 1);
        }

        bool isLetterOrDigit(char c)
        {
            return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
        }

        // Numbers and names of choices, such as "Color (High Quality)". No slash, so never a path.
        bool isPlainValue(std::string_view value)
        {
            return !value.empty() && value.size() <= kMaxValue && std::ranges::all_of(value, [](char c) {
                return isLetterOrDigit(c) || c == '.' || c == '-' || c == '_' || c == ' ' || c == '(' || c == ')';
            });
        }

        bool isShareableChain(std::string_view chain)
        {
            for (size_t start = 0; start <= chain.size();) {
                const size_t end = std::min(chain.find(':', start), chain.size());
                if (!isShareableEffect(std::string(chain.substr(start, end - start)))) return false;
                start = end + 1;
            }
            return true;
        }

        std::string percentEncoded(std::string_view text)
        {
            static constexpr char kHex[] = "0123456789ABCDEF";
            std::string result;
            for (const char c : text) {
                if (isLetterOrDigit(c) || c == '-' || c == '.' || c == '_') {
                    result += c;
                } else {
                    const auto byte = static_cast<unsigned char>(c);
                    result += '%';
                    result += kHex[byte >> 4];
                    result += kHex[byte & 15];
                }
            }
            return result;
        }

        std::string base64(std::span<const uint8_t> data)
        {
            static constexpr char kDigits[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
            std::string result;
            result.reserve((data.size() + 2) / 3 * 4);
            for (size_t i = 0; i < data.size(); i += 3) {
                const size_t left    = data.size() - i;
                const uint32_t three = static_cast<uint32_t>(data[i]) << 16
                                       | (left > 1 ? static_cast<uint32_t>(data[i + 1]) << 8 : 0)
                                       | (left > 2 ? static_cast<uint32_t>(data[i + 2]) : 0);
                result += kDigits[three >> 18];
                result += kDigits[three >> 12 & 63];
                result += left > 1 ? kDigits[three >> 6 & 63] : '=';
                result += left > 2 ? kDigits[three & 63] : '=';
            }
            return result;
        }

        std::string htmlEscaped(std::string_view text)
        {
            std::string result;
            for (const char c : text) {
                switch (c) {
                    case '&': result += "&amp;"; break;
                    case '<': result += "&lt;"; break;
                    case '>': result += "&gt;"; break;
                    case '"': result += "&quot;"; break;
                    default: result += c; break;
                }
            }
            return result;
        }
    } // namespace

    bool isEffectSetting(std::string_view key)
    {
        const size_t capital =
            static_cast<size_t>(std::ranges::find_if(key, [](char c) { return c >= 'A' && c <= 'Z'; }) - key.begin());
        return capital < key.size() && std::ranges::all_of(key, isLetterOrDigit)
               && isBuiltinEffect(std::string(key.substr(0, capital)));
    }

    bool isShareableSetting(std::string_view key)
    {
        return isEffectSetting(key) && !key.starts_with("lut") && key.find("Debug") == std::string_view::npos;
    }

    bool isShareableEffect(const std::string& name)
    {
        return name != "lut" && isBuiltinEffect(name);
    }

    UserPreset parseUserPreset(const std::string& id, std::string_view text)
    {
        UserPreset preset{.id = id};
        while (!text.empty()) {
            const size_t end            = std::min(text.find('\n'), text.size());
            const std::string_view line = trimmed(text.substr(0, end));
            text.remove_prefix(std::min(end + 1, text.size()));

            if (line.starts_with('#')) {
                const size_t colon = line.find(':');
                if (colon == std::string_view::npos) continue;
                const std::string_view field = trimmed(line.substr(1, colon - 1));
                const std::string value(trimmed(line.substr(colon + 1)).substr(0, kMaxText));
                if (field == "name") preset.name = value;
                if (field == "by") preset.author = value;
                if (field == "game") preset.game = value;
                if (field == "about") preset.about = value;
                continue;
            }
            const size_t equals = line.find('=');
            if (equals == std::string_view::npos) continue;
            const std::string_view key   = trimmed(line.substr(0, equals));
            const std::string_view value = trimmed(line.substr(equals + 1));
            if (key == "effects") {
                if (isShareableChain(value)) preset.effects = value;
            } else if (isShareableSetting(key) && isPlainValue(value) && preset.settings.size() < kMaxSettings) {
                preset.settings.emplace_back(key, value);
            }
        }
        if (preset.effects.empty()) preset.name.clear();
        return preset;
    }

    const std::vector<UserPreset>& userPresets()
    {
        static const std::vector<UserPreset> presets = [] {
            std::vector<UserPreset> result;
            const auto add = [&](const std::string& id, std::string_view text) {
                UserPreset preset = parseUserPreset(id, text);
                if (!preset.name.empty()) result.push_back(std::move(preset));
            };
            // Test only: a folder of presets in place of the built in ones, also to try a preset before it is accepted
            if (const char* folder = std::getenv("VKBASALT_TEST_USER_PRESETS")) {
                std::error_code ec;
                for (const auto& entry : std::filesystem::directory_iterator(folder, ec)) {
                    if (entry.path().extension() != ".conf") continue;
                    std::ifstream file(entry.path(), std::ios::binary);
                    const std::string text{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
                    add(entry.path().stem().string(), text);
                }
            } else {
                for (const PackedPreset* packed = kPackedPresets; packed->id; packed++)
                    add(packed->id, packed->text);
            }
            std::ranges::sort(result, {}, &UserPreset::name);
            return result;
        }();
        return presets;
    }

    std::string makeSharePage(
        const std::string& game, const std::string& presetText, const SharePicture& picture, const std::string& name)
    {
        std::string address     = std::string(kNewIssue) + "&game=" + percentEncoded(game);
        const std::string whole = address + "&preset=" + percentEncoded(presetText);
        const bool filledIn     = whole.size() <= kMaxAddress;
        if (filledIn) address = whole;

        std::string page = R"(<!DOCTYPE html>
<html lang="en"><head><meta charset="utf-8"><title>Share a vkBasalt-reloaded preset</title>
<style>
body { font: 16px/1.5 sans-serif; max-width: 75em; margin: 2em auto; padding: 0 1em; background: #1a0d33; color: #d9f2de }
a { display: inline-block; padding: .6em 1.2em; border-radius: 4px; background: #47bf59; color: #10081f; font-weight: bold; text-decoration: none }
pre { padding: 1em; background: #10081f; overflow: auto; max-height: 20em }
img { max-width: 100%; border-radius: 4px }
figure { margin: 1em 0 } figcaption { font-weight: bold }
figure img { cursor: zoom-in }
code { background: #10081f; padding: .1em .3em }
label { display: block; margin: 1em 0; font-weight: bold }
label input, label textarea { display: block; box-sizing: border-box; width: 100%; margin-top: .3em; padding: .5em; font: inherit; font-weight: normal; border: 1px solid #47bf59; border-radius: 4px; background: #10081f; color: inherit }
#viewer { background: #000; cursor: zoom-out }
#viewer:not(:fullscreen) { display: none }
#viewer img { width: 100%; height: 100%; object-fit: contain; border-radius: 0 }
#viewer span { position: fixed; left: 1em; bottom: 1em; padding: .3em .6em; background: #10081fc0; border-radius: 4px }
</style></head><body>
<h1>Share your look</h1>
<p>Nothing was sent yet. The button opens a form on GitHub, where you look at everything once more and send it. That needs a GitHub account, and everybody can see the preset, the picture and your GitHub name.</p>
)";
        if (!filledIn) page += "<p><b>Copy the text below first</b>, it is too long to fill in by itself.</p>\n";
        page += "<label>Name of the preset<input id=\"name\" maxlength=\"40\" placeholder=\"Clear night\" value=\""
                + htmlEscaped(name)
                + "\"></label>\n<label>What makes it unique?<textarea id=\"about\" maxlength=\"240\" rows=\"3\" "
                  "placeholder=\"What does it change, for which kind of scenes, and why did you make "
                  "it?\"></textarea></label>\n"
                  "<p>English letters only, up to 40 and 240.</p>\n";
        page += "<p><a id=\"open\" rel=\"noreferrer\" href=\"" + htmlEscaped(address)
                + "\">Open the form on GitHub</a></p>\n";
        if (!picture.sdr.empty()) {
            const bool isHdr  = !picture.hdr.empty();
            const bool hasOff = !picture.off.empty();
            page += "<p id=\"paste\" hidden><b>The button also copies "
                    + std::string(hasOff ? "one picture with the preset on and off" : "the picture")
                    + ".</b> In the form, click into <b>Screenshots</b> and press <code>Ctrl+V</code>.</p>\n";
            std::string files;
            for (const std::string* file : {&picture.hdrFile, &picture.sdrFile, &picture.offFile})
                if (!file->empty()) files += (files.empty() ? "<code>" : ", <code>") + htmlEscaped(*file) + "</code>";
            if (!files.empty()) {
                page += (isHdr ? "<p><b>To share it in HDR and in full size:</b> drag these files from your Downloads "
                                 "folder into "
                                 "<b>Screenshots</b>, a pasted picture is never HDR: "
                               : "<p>For the full size, drag these files from your Downloads folder into "
                                 "<b>Screenshots</b>: ")
                        + files + "</p>\n";
            }
            page +=
                "<p>Look at the picture first: does it show a name or a chat that others shouldn't see? Then leave it "
                "out.</p>\n";
            page += "<p>Click a picture to see it fullscreen"
                    + std::string(isHdr || hasOff ? ", the arrow keys then switch between them" : "") + ".</p>\n";
            const auto figure = [&](const char* id, const std::string& caption, std::span<const uint8_t> jpeg) {
                page += "<figure><figcaption>" + caption + "</figcaption><img id=\"" + id + "\" alt=\"" + caption
                        + "\" src=\"data:image/jpeg;base64," + base64(jpeg) + "\"></figure>\n";
            };
            if (isHdr) figure("hdr", "Preset on, HDR (needs an HDR screen and browser)", picture.hdr);
            figure("picture", isHdr ? "Preset on, SDR" : "Preset on", picture.sdr);
            if (hasOff) figure("off", "Preset off", picture.off);
        }
        page += "<p>Game: " + htmlEscaped(game) + "</p>\n<pre>" + htmlEscaped(presetText) + "</pre>\n";
        if (!picture.sdr.empty()) {
            page += R"(<div id="viewer"><img alt=""><span></span></div>
<script>
const viewer = document.getElementById("viewer"), shown = [...document.querySelectorAll("figure img")];
let current = 0;
const show = index => {
  current = (index + shown.length) % shown.length;
  viewer.firstChild.src = shown[current].src;
  viewer.lastChild.textContent = shown[current].alt;
};
shown.forEach((image, index) => image.addEventListener("click", () => { show(index); viewer.requestFullscreen(); }));
viewer.addEventListener("click", () => document.exitFullscreen());
document.addEventListener("keydown", event => {
  if (!document.fullscreenElement) return;
  if (event.key === "ArrowRight" || event.key === "ArrowDown") show(current + 1);
  if (event.key === "ArrowLeft" || event.key === "ArrowUp") show(current - 1);
});
</script>
)";
        }
        page += R"(<script>
const fields = { "preset-name": document.getElementById("name"), about: document.getElementById("about") };
const fill = () => {
  const link = document.getElementById("open"), address = new URL(link.href);
  for (const [key, field] of Object.entries(fields)) address.searchParams.set(key, field.value.trim());
  address.searchParams.set("title", "Preset: " + fields["preset-name"].value.trim());
  link.href = address.href;
};
for (const field of Object.values(fields)) field.addEventListener("input", fill);
fill();
</script>
)";
        // Browsers only copy PNG. Scaled down, because GitHub takes 10 MB per picture.
        if (!picture.sdr.empty() && filledIn) {
            page += R"(<script>
const link = document.getElementById("open"), pictures = ["picture", "off"].map(id => document.getElementById(id)).filter(p => p);
if (window.ClipboardItem && navigator.clipboard) {
  document.getElementById("paste").hidden = false;
  link.addEventListener("click", async event => {
    event.preventDefault();
    try {
      const png = Promise.all(pictures.map(p => p.decode())).then(() => {
        const wide = Math.min(pictures[0].naturalWidth, pictures.length > 1 ? 1600 : 1920);
        const high = Math.round(wide * pictures[0].naturalHeight / pictures[0].naturalWidth);
        const canvas = document.createElement("canvas"), bar = pictures.length > 1 ? 40 : 0;
        canvas.width = wide;
        canvas.height = (high + bar) * pictures.length;
        const draw = canvas.getContext("2d");
        draw.fillStyle = "#10081f";
        draw.fillRect(0, 0, canvas.width, canvas.height);
        draw.fillStyle = "#ffffff";
        draw.font = "bold 26px sans-serif";
        pictures.forEach((p, i) => {
          const top = i * (high + bar);
          if (bar) draw.fillText(p.alt, 12, top + 29);
          draw.drawImage(p, 0, top + bar, wide, high);
        });
        return new Promise(done => canvas.toBlob(done, "image/png"));
      });
      await navigator.clipboard.write([new ClipboardItem({ "image/png": png })]);
    } catch (error) {
      alert("The picture could not be copied. Drag its file into the form instead.");
    }
    location.href = link.href;
  });
}
</script>
)";
        }
        return page + "</body></html>\n";
    }
} // namespace vkBasalt
