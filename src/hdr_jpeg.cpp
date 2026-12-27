#include "hdr_jpeg.hpp"

#include "color_math.hpp"

#include <stb_image_write.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <string>

namespace vkBasalt
{
    namespace
    {
        // Added to both pictures before dividing them, so that black doesn't end in a division by zero
        constexpr float kOffset = 1.0f / 64.0f;
        // Start of image and the JFIF segment, as stb writes them. The other segments go behind these.
        constexpr size_t kJfifEnd = 20;

        // The gain map as it is described to the program that shows the picture, in powers of two. One range for all three
        // colors: Google's library refuses a file with one for each, although the format has them.
        struct GainRange
        {
            float low;
            float high;
            float headroom; // of the display from which on the whole gain is used
        };

        void addBigEndian(std::vector<uint8_t>& out, uint32_t value, int bytes)
        {
            for (int shift = (bytes - 1) * 8; shift >= 0; shift -= 8)
                out.push_back(static_cast<uint8_t>(value >> shift));
        }

        std::string number(float value)
        {
            char text[32];
            std::snprintf(text, sizeof(text), "%.6f", static_cast<double>(value));
            std::replace(text, text + sizeof(text), ',', '.'); // some games set a locale
            return text;
        }

        std::vector<uint8_t> xmpSegment(const std::string& description)
        {
            static constexpr char kName[] = "http://ns.adobe.com/xap/1.0/"; // with the null at its end
            const std::string xml =
                "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\"><rdf:RDF "
                "xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\"><rdf:Description rdf:about=\"\" "
                "xmlns:hdrgm=\"http://ns.adobe.com/hdr-gain-map/1.0/\" hdrgm:Version=\"1.0\""
                + description + "</rdf:Description></rdf:RDF></x:xmpmeta>";
            std::vector<uint8_t> segment = {0xFF, 0xE1};
            addBigEndian(segment, static_cast<uint32_t>(2 + sizeof(kName) + xml.size()), 2);
            segment.insert(segment.end(), kName, kName + sizeof(kName));
            segment.insert(segment.end(), xml.begin(), xml.end());
            return segment;
        }

        // The same description as in ISO 21496-1, for programs that don't read Google's older one. The normal picture only gets
        // the version. Numbers are fractions with one common denominator.
        std::vector<uint8_t> isoSegment(const GainRange* range)
        {
            static constexpr char kName[] = "urn:iso:std:iso:ts:21496:-1"; // with the null at its end
            std::vector<uint8_t> content(kName, kName + sizeof(kName));
            addBigEndian(content, 0, 4); // oldest reader and writer version
            if (range) {
                constexpr uint32_t kDenominator = 1'000'000;
                const auto addNumber            = [&](float value) {
                    addBigEndian(
                        content, static_cast<uint32_t>(static_cast<int32_t>(std::lround(value * kDenominator))), 4);
                };
                constexpr uint8_t kSameColors = 64, kCommonDenominator = 8;
                content.push_back(kSameColors | kCommonDenominator);
                addBigEndian(content, kDenominator, 4);
                for (const float value : {0.0f, range->headroom, range->low, range->high, 1.0f, kOffset, kOffset})
                    addNumber(value);
            }
            std::vector<uint8_t> segment = {0xFF, 0xE2};
            addBigEndian(segment, static_cast<uint32_t>(2 + content.size()), 2);
            segment.insert(segment.end(), content.begin(), content.end());
            return segment;
        }

        // Tells where the second picture begins (CIPA DC-007, Multi-Picture Format)
        constexpr uint32_t kMpfSize = 90;
        std::vector<uint8_t> multiPictureSegment(uint32_t firstSize, uint32_t secondSize, uint32_t segmentStart)
        {
            constexpr uint32_t kHeader = 8; // of the segment, offsets count from behind it
            std::vector<uint8_t> out   = {0xFF, 0xE2};
            addBigEndian(out, kMpfSize - 2, 2);
            out.insert(out.end(), {'M', 'P', 'F', 0, 'M', 'M', 0, 42});
            addBigEndian(out, 8, 4);
            addBigEndian(out, 3, 2); // entries, each with tag, type, count and value
            addBigEndian(out, 0xB000, 2), addBigEndian(out, 7, 2), addBigEndian(out, 4, 4);
            out.insert(out.end(), {'0', '1', '0', '0'});
            addBigEndian(out, 0xB001, 2), addBigEndian(out, 4, 2), addBigEndian(out, 1, 4), addBigEndian(out, 2, 4);
            addBigEndian(out, 0xB002, 2), addBigEndian(out, 7, 2), addBigEndian(out, 32, 4), addBigEndian(out, 50, 4);
            addBigEndian(out, 0, 4);
            // Per picture: kind, size, place, two unused numbers
            addBigEndian(out, 0x00030000, 4), addBigEndian(out, firstSize, 4), addBigEndian(out, 0, 4);
            addBigEndian(out, 0, 4);
            addBigEndian(out, 0, 4), addBigEndian(out, secondSize, 4);
            addBigEndian(out, firstSize - segmentStart - kHeader, 4), addBigEndian(out, 0, 4);
            return out;
        }

        std::vector<uint8_t> makeGainMap(
            int width,
            int height,
            const std::vector<uint8_t>& rgb,
            const std::vector<float>& hdr,
            int mapScale,
            GainRange& range)
        {
            std::array<float, 256> linear{};
            for (size_t i = 0; i < linear.size(); i++)
                linear[i] = srgbToLinear(static_cast<float>(i) / 255.0f);

            const int mapWidth  = (width + mapScale - 1) / mapScale;
            const int mapHeight = (height + mapScale - 1) / mapScale;
            std::vector<float> gains(static_cast<size_t>(mapWidth) * mapHeight * 3);
            float brightest = 1.0f;
            range.low       = 1e6f;
            range.high      = -1e6f;
            for (int y = 0; y < mapHeight; y++) {
                for (int x = 0; x < mapWidth; x++) {
                    for (size_t c = 0; c < 3; c++) {
                        float sum = 0.0f;
                        int count = 0;
                        for (int sy = y * mapScale; sy < std::min((y + 1) * mapScale, height); sy++) {
                            for (int sx = x * mapScale; sx < std::min((x + 1) * mapScale, width); sx++) {
                                const size_t i    = (static_cast<size_t>(sy) * width + sx) * 3 + c;
                                const float light = std::clamp(hdr[i], 0.0f, 100.0f); // also catches NaN below
                                brightest         = std::max(brightest, light);
                                sum +=
                                    std::log2(((light >= 0.0f ? light : 0.0f) + kOffset) / (linear[rgb[i]] + kOffset));
                                count++;
                            }
                        }
                        const float gain                                       = sum / static_cast<float>(count);
                        gains[(static_cast<size_t>(y) * mapWidth + x) * 3 + c] = gain;

                        range.low  = std::min(range.low, gain);
                        range.high = std::max(range.high, gain);
                    }
                }
            }
            range.headroom = std::max(std::log2(brightest), 0.25f);

            std::vector<uint8_t> map(gains.size());
            range.high = std::max(range.high, range.low + 0.01f);
            for (size_t i = 0; i < gains.size(); i++) {
                const float value = (gains[i] - range.low) / (range.high - range.low);
                map[i]            = static_cast<uint8_t>(std::clamp(value, 0.0f, 1.0f) * 255.0f + 0.5f);
            }
            return map;
        }
    } // namespace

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
        std::vector<uint8_t> out;
        const auto append = [](void* context, void* data, int size) {
            const auto* bytes = static_cast<const uint8_t*>(data);
            auto& target      = *static_cast<std::vector<uint8_t>*>(context);
            target.insert(target.end(), bytes, bytes + size);
        };
        if (!stbi_write_jpg_to_func(append, &out, width, height, 3, rgb.data(), quality)) out.clear();
        return out;
    }

    namespace
    {
        std::vector<uint8_t> encodeGainMap(
            int width,
            int height,
            const std::vector<uint8_t>& rgb,
            const std::vector<float>& hdr,
            int quality,
            int mapScale)
        {
            GainRange range{};
            const std::vector<uint8_t> gains = makeGainMap(width, height, rgb, hdr, mapScale, range);
            std::vector<uint8_t> map =
                encodeJpeg((width + mapScale - 1) / mapScale, (height + mapScale - 1) / mapScale, gains, quality);
            if (map.size() < kJfifEnd) return {};

            std::vector<uint8_t> mapInfo = xmpSegment(
                " hdrgm:GainMapMin=\"" + number(range.low) + "\" hdrgm:GainMapMax=\"" + number(range.high)
                + "\" hdrgm:Gamma=\"1.0\" hdrgm:OffsetSDR=\"" + number(kOffset) + "\" hdrgm:OffsetHDR=\""
                + number(kOffset) + "\" hdrgm:HDRCapacityMin=\"0.0\" hdrgm:HDRCapacityMax=\"" + number(range.headroom)
                + "\" hdrgm:BaseRenditionIsHDR=\"False\">");
            const std::vector<uint8_t> isoInfo = isoSegment(&range);
            mapInfo.insert(mapInfo.end(), isoInfo.begin(), isoInfo.end());
            map.insert(map.begin() + kJfifEnd, mapInfo.begin(), mapInfo.end());
            return map;
        }

        // Puts the gain map behind the picture and describes it in the picture's header
        std::vector<uint8_t> joinPictures(std::vector<uint8_t> picture, const std::vector<uint8_t>& map)
        {
            if (picture.size() < kJfifEnd || map.size() < kJfifEnd) return {};

            std::vector<uint8_t> info = xmpSegment(
                " xmlns:Container=\"http://ns.google.com/photos/1.0/container/\" "
                "xmlns:Item=\"http://ns.google.com/photos/1.0/container/item/\"><Container:Directory><rdf:Seq>"
                "<rdf:li rdf:parseType=\"Resource\"><Container:Item Item:Semantic=\"Primary\" "
                "Item:Mime=\"image/jpeg\"/>"
                "</rdf:li><rdf:li rdf:parseType=\"Resource\"><Container:Item Item:Semantic=\"GainMap\" "
                "Item:Mime=\"image/jpeg\" Item:Length=\""
                + std::to_string(map.size()) + "\"/></rdf:li></rdf:Seq></Container:Directory>");
            const std::vector<uint8_t> isoVersion = isoSegment(nullptr);
            info.insert(info.end(), isoVersion.begin(), isoVersion.end());
            const auto firstSize              = static_cast<uint32_t>(picture.size() + info.size() + kMpfSize);
            const std::vector<uint8_t> places = multiPictureSegment(
                firstSize, static_cast<uint32_t>(map.size()), static_cast<uint32_t>(kJfifEnd + info.size()));
            info.insert(info.end(), places.begin(), places.end());

            picture.insert(picture.begin() + kJfifEnd, info.begin(), info.end());
            picture.insert(picture.end(), map.begin(), map.end());
            return picture;
        }
    } // namespace

    std::vector<uint8_t> encodeHdrJpeg(
        int width,
        int height,
        const std::vector<uint8_t>& rgb,
        const std::vector<float>& hdr,
        int quality,
        size_t maxBytes)
    {
        // How large a file gets depends on the picture, so this looks at the result. A smaller map comes first: it only costs
        // some glow at hard edges between dark and bright, a lower quality is seen everywhere, also without HDR.
        std::vector<uint8_t> picture = encodeJpeg(width, height, rgb, quality);
        std::vector<uint8_t> jpeg    = joinPictures(picture, encodeGainMap(width, height, rgb, hdr, quality, 1));
        while (jpeg.size() > maxBytes) {
            jpeg = joinPictures(picture, encodeGainMap(width, height, rgb, hdr, quality, 2));
            quality -= kJpegQualityStep;
            if (jpeg.size() <= maxBytes || quality < kLowestJpegQuality) break;
            picture = encodeJpeg(width, height, rgb, quality);
        }
        return jpeg;
    }
} // namespace vkBasalt
