#include "hdr_jpeg.hpp"

#include "color_math.hpp"

#include "jpeg_writer.h"
#include "logger.hpp"

#include <ultrahdr_api.h>

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdlib>
#include <memory>
#include <string>

namespace vkBasalt
{
    namespace
    {
        // In this order, std::max gives 0 for a broken value (NaN), which float games can have
        float valid(float value)
        {
            return std::max(0.0f, value);
        }

        float brightest(const std::vector<float>& hdr, size_t i)
        {
            return std::max({valid(hdr[i]), valid(hdr[i + 1]), valid(hdr[i + 2])});
        }
    } // namespace

    float framePeak(const std::vector<float>& hdr)
    {
        // Single hot pixels don't count, they would darken the rest
        std::vector<float> samples;
        samples.reserve(hdr.size() / 12 + 1);
        for (size_t i = 0; i + 2 < hdr.size(); i += 12)
            samples.push_back(brightest(hdr, i));
        if (samples.empty()) return 1.0f;
        const auto top = samples.begin() + static_cast<std::ptrdiff_t>((samples.size() - 1) * 999 / 1000);
        std::ranges::nth_element(samples, top);
        return std::max(*top, 1.0f);
    }

    std::vector<uint8_t> toneMapToSdr(const std::vector<float>& hdr, float whiteNits, float peak)
    {
        const auto toPq = [&](float light) { return linearToPq(light * whiteNits * 0.01f); };

        // Works in PQ, where equal steps look equal. Up to a quarter of white nothing changes, from there a soft curve ends at
        // white where the frame has its peak. BT.2390, which fits HDR to an HDR display, starts later and leaves the highlights
        // so few steps that they look overexposed here. The brightest channel decides and the whole color is scaled: with a
        // curve for each channel bright orange turns yellow.
        const float knee = toPq(0.25f);
        const float bend = 1.0f / (toPq(1.0f) - knee) - 1.0f / (toPq(peak) - knee);
        std::vector<uint8_t> rgb(hdr.size());
        for (size_t i = 0; i + 2 < hdr.size(); i += 3) {
            const float light = std::min(brightest(hdr, i), 100.0f);
            const float above = light > 0.25f ? toPq(light) - knee : 0.0f;
            float gain =
                above > 0.0f ? pqToLinear(knee + above / (1.0f + above * bend)) * 100.0f / whiteNits / light : 1.0f;
            if (light > 0.0f) gain = std::min(gain, 1.0f / light); // above the peak: white, with its hue
            for (size_t c = 0; c < 3; c++) {
                const float value = linearToSrgb(std::clamp(valid(hdr[i + c]) * gain, 0.0f, 1.0f));
                rgb[i + c]        = static_cast<uint8_t>(std::clamp(value, 0.0f, 1.0f) * 255.0f + 0.5f);
            }
        }
        return rgb;
    }

    std::vector<uint8_t> encodeJpeg(int width, int height, const std::vector<uint8_t>& rgb, int quality)
    {
        size_t size   = 0;
        uint8_t* jpeg = vkbWriteJpeg(width, height, rgb.data(), quality, &size);
        if (!jpeg) return {};
        std::vector<uint8_t> out(jpeg, jpeg + size);
        std::free(jpeg);
        return out;
    }

    namespace
    {
        constexpr float kWhiteNits = 203.0f;                // what 1.0 stands for in libultrahdr
        constexpr float kBrightest = 10000.0f / kWhiteNits; // more is not allowed

        // Only for 0 to kBrightest
        uint16_t toHalf(float value)
        {
            if (value < 0x1p-14f) return static_cast<uint16_t>(value * 0x1p24f + 0.5f);
            return static_cast<uint16_t>((std::bit_cast<uint32_t>(value) + 0x1000u - (112u << 23)) >> 13);
        }

        // The frame as libultrahdr takes it, the same for every try with another size
        struct HdrInput
        {
            std::vector<uint8_t> sdr;
            std::vector<uint16_t> hdr;
            float peak = 1.0f;
        };

        HdrInput makeInput(const std::vector<uint8_t>& rgb, const std::vector<float>& hdr)
        {
            HdrInput input;
            const size_t pixels = rgb.size() / 3;
            input.sdr.resize(pixels * 4, 255);
            input.hdr.resize(pixels * 4, toHalf(1.0f));
            for (size_t i = 0; i < pixels; i++) {
                for (size_t c = 0; c < 3; c++) {
                    const float light    = std::min(valid(hdr[i * 3 + c]), kBrightest);
                    input.peak           = std::max(input.peak, light);
                    input.hdr[i * 4 + c] = toHalf(light);
                    input.sdr[i * 4 + c] = rgb[i * 3 + c];
                }
            }
            return input;
        }

        // Google's library makes the gain map and puts it behind the picture. Empty when it fails.
        // This product includes Gain Map technology under license by Adobe. (Their license asks for this line in the source and
        // the documentation, it is in THIRD_PARTY_NOTICES.md too.)
        std::vector<uint8_t>
        addGainMap(int width, int height, HdrInput& input, std::vector<uint8_t>& picture, int quality, int mapScale)
        {
            const std::unique_ptr<uhdr_codec_private_t, decltype(&uhdr_release_encoder)> encoder(
                uhdr_create_encoder(), uhdr_release_encoder);
            if (!encoder) return {};

            uhdr_raw_image_t hdr{};
            hdr.fmt                       = UHDR_IMG_FMT_64bppRGBAHalfFloat;
            hdr.cg                        = UHDR_CG_BT_709;
            hdr.ct                        = UHDR_CT_LINEAR;
            hdr.range                     = UHDR_CR_FULL_RANGE;
            hdr.w                         = static_cast<unsigned int>(width);
            hdr.h                         = static_cast<unsigned int>(height);
            hdr.planes[UHDR_PLANE_PACKED] = input.hdr.data();
            hdr.stride[UHDR_PLANE_PACKED] = hdr.w;

            uhdr_raw_image_t sdr          = hdr;
            sdr.fmt                       = UHDR_IMG_FMT_32bppRGBA8888;
            sdr.ct                        = UHDR_CT_SRGB;
            sdr.planes[UHDR_PLANE_PACKED] = input.sdr.data();

            uhdr_compressed_image_t jpeg{};
            jpeg.data    = picture.data();
            jpeg.data_sz = jpeg.capacity = picture.size();
            jpeg.cg                      = UHDR_CG_BT_709;
            jpeg.ct                      = UHDR_CT_SRGB;
            jpeg.range                   = UHDR_CR_FULL_RANGE;

            // Displays use the whole gain from this peak on. Without it the library writes 10000 nits, and every real display
            // would show the picture too dark.
            const float peakNits = std::clamp(input.peak * kWhiteNits, kWhiteNits * 1.2f, 10000.0f);

            uhdr_codec_private_t* e = encoder.get();
            const auto works        = [](const uhdr_error_info_t& status) {
                if (status.error_code == UHDR_CODEC_OK) return true;
                Logger::err(
                    std::string("HDR picture failed: ") + (status.has_detail ? status.detail : "no reason given"));
                return false;
            };
            if (!works(uhdr_enc_set_raw_image(e, &hdr, UHDR_HDR_IMG))
                || !works(uhdr_enc_set_raw_image(e, &sdr, UHDR_SDR_IMG))
                || !works(uhdr_enc_set_compressed_image(e, &jpeg, UHDR_SDR_IMG))
                || !works(uhdr_enc_set_quality(e, quality, UHDR_GAIN_MAP_IMG))
                || !works(uhdr_enc_set_using_multi_channel_gainmap(e, 1))
                || !works(uhdr_enc_set_gainmap_scale_factor(e, mapScale))
                || !works(uhdr_enc_set_target_display_peak_brightness(e, peakNits))
                || !works(uhdr_enc_set_preset(e, UHDR_USAGE_BEST_QUALITY)) || !works(uhdr_encode(e)))
                return {};
            const uhdr_compressed_image_t* out = uhdr_get_encoded_stream(e);
            if (!out) return {};
            const auto* bytes = static_cast<const uint8_t*>(out->data);
            return {bytes, bytes + out->data_sz};
        }
    } // namespace

    std::vector<uint8_t> encodeHdrJpeg(
        int width,
        int height,
        const std::vector<uint8_t>& rgb,
        const std::vector<float>& hdr,
        int quality,
        size_t maxBytes,
        std::vector<uint8_t> picture)
    {
        // How large a file gets depends on the picture, so this looks at the result. A smaller map comes first: it only costs
        // some glow at hard edges between dark and bright, a lower quality is seen everywhere, also without HDR.
        if (picture.empty()) picture = encodeJpeg(width, height, rgb, quality);
        HdrInput input            = makeInput(rgb, hdr);
        std::vector<uint8_t> jpeg = addGainMap(width, height, input, picture, quality, 1);
        while (jpeg.size() > maxBytes) {
            jpeg = addGainMap(width, height, input, picture, quality, 2);
            quality -= kJpegQualityStep;
            if (jpeg.size() <= maxBytes || quality < kLowestJpegQuality) break;
            picture = encodeJpeg(width, height, rgb, quality);
        }
        return jpeg;
    }
} // namespace vkBasalt
