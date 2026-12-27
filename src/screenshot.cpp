#include "screenshot.hpp"
#include "memory.hpp"

#include "color_math.hpp"
#include "format.hpp"
#include "game_detect.hpp"
#include "hdr_jpeg.hpp"
#include "logger.hpp"

#include <stb_image_write.h>
#include <tinyexr.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <string>
#include <chrono>
#include <future>
#include <mutex>
#include <system_error>
#include <vector>

namespace vkBasalt
{

    namespace
    {
        // For the two copies below: devices can present from threads of their own, and one can go while another presents
        std::recursive_mutex g_mutex;

        // one at a time is sufficient for screenshots
        struct PendingScreenshot
        {
            bool active                       = false;
            LogicalDevice* device             = nullptr;
            VkCommandBuffer cmdBuf            = VK_NULL_HANDLE;
            VkFence fence                     = VK_NULL_HANDLE;
            VkBuffer stagingBuffer            = VK_NULL_HANDLE;
            VkBuffer stagingBufferBefore      = VK_NULL_HANDLE;
            VkDeviceMemory bufferMemory       = VK_NULL_HANDLE;
            VkDeviceMemory bufferMemoryBefore = VK_NULL_HANDLE;
            VkDeviceSize bufferSize           = 0;
            VkDeviceSize bufferSizeBefore     = 0; // the game's format can be larger than the presented one
            VkCommandBuffer cmdBufBefore      = VK_NULL_HANDLE;
            uint32_t width                    = 0;
            uint32_t height                   = 0;
            bool saveBefore                   = false;
            PictureReceiver receiver;
            std::optional<AutoHdrCurve> autoHdr;
            std::string outputDir;
            std::string format;
            int quality              = 95;
            float sdrWhitePointNits  = 203.0f;
            float displayCodeNits    = 0.0f; // of the image after the effects, see HdrPeak::codeNits
            VkFormat vkFormatAfter   = VK_FORMAT_UNDEFINED;
            ColorSpaceMode csmAfter  = ColorSpaceMode::SDR_SRGB;
            VkFormat vkFormatBefore  = VK_FORMAT_UNDEFINED;
            ColorSpaceMode csmBefore = ColorSpaceMode::SDR_SRGB;
        };

        PendingScreenshot g_pending;

        // The game's image, copied ahead of the effect chain. captureScreenshot takes it over in the same frame.
        struct BeforeCopy
        {
            LogicalDevice* device             = nullptr;
            const LogicalSwapchain* swapchain = nullptr;
            VkCommandBuffer cmdBuf            = VK_NULL_HANDLE;
            VkBuffer buffer                   = VK_NULL_HANDLE;
            VkDeviceMemory memory             = VK_NULL_HANDLE;
            VkDeviceSize size                 = 0;
        };
        BeforeCopy g_before;

        // Leaked on purpose: destroying a future waits, and static destructors run too late for that
        auto& g_writers = *new std::vector<std::future<void>>();

        struct ScreenshotWriteTask
        {
            std::string path;
            PictureReceiver receiver; // gets the picture in place of the file
            std::optional<AutoHdrCurve> autoHdr;
            std::vector<uint8_t> pixels;
            std::string format;
            int quality;
            int width;
            int height;
            VkFormat vkFormat;
            ColorSpaceMode csm;
            float sdrWhitePointNits = 203.0f;
            float displayCodeNits   = 0.0f;
        };

        std::string formatToExtension(const std::string& format)
        {
            if (format == "jpg" || format == "jpeg") return ".jpg";
            if (format == "bmp") return ".bmp";
            if (format == "tga") return ".tga";
            if (format == "hdr") return ".hdr";
            if (format == "exr") return ".exr";
            return ".png";
        }

        std::string
        generateScreenshotPath(const std::string& baseDir, const std::string& suffix, const std::string& format)
        {
            static const std::string gameId = computeGameId();

            std::time_t now = std::time(nullptr);
            std::tm t{};
            localtime_r(&now, &t);

            char timeBuf[64];
            std::strftime(timeBuf, sizeof(timeBuf), "%Y%m%d_%H%M%S", &t);

            std::string filename = std::string(timeBuf) + suffix + "_" + gameId + formatToExtension(format);
            return (std::filesystem::path(baseDir) / filename).string();
        }

        // A decoded frame for the page of Share My Look
        struct SharedFrame
        {
            std::vector<uint8_t> rgb; // not filled for a native HDR frame, see toneMapToSdr
            std::vector<float> hdr;   // Rec.709, 1.0 = white. Empty for an SDR frame.
        };

        bool writeImage(
            const std::string& path,
            int width,
            int height,
            const std::vector<uint8_t>& pixels,
            const std::string& format,
            int quality,
            VkFormat vkFormat,
            ColorSpaceMode csm,
            float sdrWhitePointNits,
            float displayCodeNits,
            const std::optional<AutoHdrCurve>& autoHdr,
            SharedFrame* shared)
        {
            size_t pixelCount         = static_cast<size_t>(width) * height;
            constexpr int dstChannels = 3;
            bool wantHDR              = !shared && (format == "hdr" || format == "exr");

            std::vector<float> linearPixels;
            std::vector<uint8_t> rgbPixels;

            if (wantHDR) {
                linearPixels.resize(pixelCount * dstChannels);
            } else {
                rgbPixels.resize(pixelCount * dstChannels);
                if (shared && isHDRTransferFunction(csm)) linearPixels.resize(pixelCount * dstChannels);
            }

            // The other formats have 1.0 = 100 nits after decoding, these 80. EXR files keep the 80, see tools/hdr_client.cpp.
            const bool in80Nits = csm == ColorSpaceMode::HDR_SCRGB || csm == ColorSpaceMode::HDR_BT2020_LINEAR
                                  || csm == ColorSpaceMode::HDR_DISPLAY_P3_LINEAR;
            const float unit    = shared && in80Nits ? 0.8f : 1.0f;

            const auto decode = [&](float c) {
                if (csm != ColorSpaceMode::DISPLAY_GAMMA22) return decodeColor(c, csm) * unit;
                return std::pow(c, 2.2f) * displayCodeNits * 0.01f;
            };

            const auto toByte = [](float c) {
                return static_cast<uint8_t>(std::clamp(c * 255.0f, 0.0f, 255.0f) + 0.5f);
            };

            // Unified pixel unpacker: always decodes to linear light
            auto unpackPixel = [&](size_t i, float& r, float& g, float& b) {
                switch (vkFormat) {
                    case VK_FORMAT_A2B10G10R10_UNORM_PACK32:
                    case VK_FORMAT_A2R10G10B10_UNORM_PACK32: {
                        const auto* packed = reinterpret_cast<const uint32_t*>(pixels.data());
                        bool isA2R10       = (vkFormat == VK_FORMAT_A2R10G10B10_UNORM_PACK32);
                        uint32_t p         = packed[i];
                        r                  = isA2R10 ? ((p >> 20) & 0x3FF) / 1023.0f : ((p >> 0) & 0x3FF) / 1023.0f;
                        g                  = ((p >> 10) & 0x3FF) / 1023.0f;
                        b                  = isA2R10 ? ((p >> 0) & 0x3FF) / 1023.0f : ((p >> 20) & 0x3FF) / 1023.0f;
                        r                  = decode(r);
                        g                  = decode(g);
                        b                  = decode(b);
                        break;
                    }
                    case VK_FORMAT_R16G16B16A16_SFLOAT:
                    case VK_FORMAT_R16G16B16_SFLOAT:
                    case VK_FORMAT_R32G32B32A32_SFLOAT:
                    case VK_FORMAT_R32G32B32_SFLOAT: {
                        bool isFP32 =
                            (vkFormat == VK_FORMAT_R32G32B32A32_SFLOAT || vkFormat == VK_FORMAT_R32G32B32_SFLOAT);
                        uint32_t channels = getBytesPerPixel(vkFormat) / (isFP32 ? 4 : 2);
                        if (isFP32) {
                            const auto* fpixels = reinterpret_cast<const float*>(pixels.data());
                            r                   = fpixels[i * channels + 0];
                            g                   = fpixels[i * channels + 1];
                            b                   = fpixels[i * channels + 2];
                        } else {
                            const auto* fpixels = reinterpret_cast<const uint16_t*>(pixels.data());
                            r                   = halfToFloat(fpixels[i * channels + 0]);
                            g                   = halfToFloat(fpixels[i * channels + 1]);
                            b                   = halfToFloat(fpixels[i * channels + 2]);
                        }
                        r = decode(r);
                        g = decode(g);
                        b = decode(b);
                        break;
                    }
                    default: {
                        bool isBGR      = isBGRFormat(vkFormat);
                        uint32_t stride = getBytesPerPixel(vkFormat);
                        uint8_t r8 = 0, g8 = 0, b8 = 0;
                        if (isBGR) {
                            r8 = pixels[i * stride + 2];
                            g8 = pixels[i * stride + 1];
                            b8 = pixels[i * stride + 0];
                        } else {
                            r8 = pixels[i * stride + 0];
                            g8 = pixels[i * stride + 1];
                            b8 = pixels[i * stride + 2];
                        }
                        r = decode(r8 / 255.0f);
                        g = decode(g8 / 255.0f);
                        b = decode(b8 / 255.0f);
                        break;
                    }
                }
            };

            if (wantHDR) {
                for (size_t i = 0; i < pixelCount; i++) {
                    float r = NAN, g = NAN, b = NAN;
                    unpackPixel(i, r, g, b);
                    // .hdr/.exr expect linear light. Clamp negatives to 0.
                    linearPixels[i * 3 + 0] = std::max(0.0f, r);
                    linearPixels[i * 3 + 1] = std::max(0.0f, g);
                    linearPixels[i * 3 + 2] = std::max(0.0f, b);
                }
            } else {
                // 8-bit formats (PNG, JPG, BMP, TGA) expect sRGB gamma-encoded values in [0, 1] with Rec.709 primaries.
                bool isHDRSource         = isHDRTransferFunction(csm);
                ColorPrimaries primaries = getPrimaries(csm);

                for (size_t i = 0; i < pixelCount; i++) {
                    float r = NAN, g = NAN, b = NAN;
                    unpackPixel(i, r, g, b);

                    float sdrR = NAN, sdrG = NAN, sdrB = NAN; // with Auto HDR off
                    if (shared && autoHdr) {
                        sdrR = r, sdrG = g, sdrB = b;
                        if (primaries == ColorPrimaries::Rec709)
                            rec709ToRec2020(sdrR, sdrG, sdrB);
                        else if (primaries == ColorPrimaries::DisplayP3)
                            displayP3ToRec709(sdrR, sdrG, sdrB), rec709ToRec2020(sdrR, sdrG, sdrB);
                        undoAutoHdr(*autoHdr, sdrR, sdrG, sdrB);
                        rec2020ToRec709(sdrR, sdrG, sdrB);
                    }

                    // Gamut map wide color spaces to Rec.709 before tonemapping/sRGB encoding
                    if (primaries == ColorPrimaries::Rec2020) {
                        rec2020ToRec709(r, g, b);
                    } else if (primaries == ColorPrimaries::DisplayP3) {
                        displayP3ToRec709(r, g, b);
                    }

                    if (isHDRSource) {
                        // Normalize by SDR white point so tonemapACES receives values where 1.0 = reference white. Our linear values use 1.0 = 100 nits.
                        float sdrWhiteLinear = sdrWhitePointNits * 0.01f;
                        if (!linearPixels.empty()) {
                            linearPixels[i * 3 + 0] = r / sdrWhiteLinear;
                            linearPixels[i * 3 + 1] = g / sdrWhiteLinear;
                            linearPixels[i * 3 + 2] = b / sdrWhiteLinear;
                        }
                        r /= sdrWhiteLinear;
                        g /= sdrWhiteLinear;
                        b /= sdrWhiteLinear;
                        if (shared && autoHdr) {
                            r = sdrR, g = sdrG, b = sdrB;
                        } else if (shared) {
                            continue; // needs the whole picture first, see writeSharedPictures
                        } else {
                            r = tonemapACES(r);
                            g = tonemapACES(g);
                            b = tonemapACES(b);
                        }
                    }

                    // Encode to sRGB gamma and pack into 8-bit RGB
                    r                    = linearToSrgb(r);
                    g                    = linearToSrgb(g);
                    b                    = linearToSrgb(b);
                    rgbPixels[i * 3 + 0] = toByte(r);
                    rgbPixels[i * 3 + 1] = toByte(g);
                    rgbPixels[i * 3 + 2] = toByte(b);
                }
            }

            if (shared) {
                shared->rgb = std::move(rgbPixels);
                shared->hdr = std::move(linearPixels);
                return true;
            }

            // Format writers
            if (format == "jpg" || format == "jpeg") {
                const std::vector<uint8_t> jpeg = encodeJpeg(width, height, rgbPixels, quality);
                std::ofstream file(path, std::ios::binary);
                file.write(reinterpret_cast<const char*>(jpeg.data()), static_cast<std::streamsize>(jpeg.size()));
                file.close();
                return !jpeg.empty() && file.good();
            } else if (format == "bmp") {
                return stbi_write_bmp(path.c_str(), width, height, dstChannels, rgbPixels.data()) != 0;
            } else if (format == "tga") {
                return stbi_write_tga(path.c_str(), width, height, dstChannels, rgbPixels.data()) != 0;
            } else if (format == "hdr") {
                return stbi_write_hdr(path.c_str(), width, height, dstChannels, linearPixels.data()) != 0;
            } else if (format == "exr") {
                const char* err = nullptr;
                EXRHeader header;
                InitEXRHeader(&header);
                EXRImage image;
                InitEXRImage(&image);

                image.num_channels = 3;
                image.width        = width;
                image.height       = height;

                std::vector<float> channelR(pixelCount), channelG(pixelCount), channelB(pixelCount);
                for (size_t i = 0; i < pixelCount; i++) {
                    channelR[i] = linearPixels[i * 3 + 0];
                    channelG[i] = linearPixels[i * 3 + 1];
                    channelB[i] = linearPixels[i * 3 + 2];
                }

                float* image_ptr[3];
                image_ptr[0] = channelB.data();
                image_ptr[1] = channelG.data();
                image_ptr[2] = channelR.data();
                image.images = reinterpret_cast<unsigned char**>(image_ptr);

                header.num_channels = 3;

                std::vector<EXRChannelInfo> channels(3);
                std::snprintf(channels[0].name, 256, "B");
                std::snprintf(channels[1].name, 256, "G");
                std::snprintf(channels[2].name, 256, "R");
                header.channels = channels.data();

                std::vector<int> pixel_types(3, TINYEXR_PIXELTYPE_FLOAT);
                std::vector<int> requested_pixel_types(3, TINYEXR_PIXELTYPE_HALF);
                header.pixel_types           = pixel_types.data();
                header.requested_pixel_types = requested_pixel_types.data();

                float chromaticities[8];
                ColorPrimaries primaries = getPrimaries(csm);

                if (primaries == ColorPrimaries::Rec2020) {
                    chromaticities[0] = 0.708f;
                    chromaticities[1] = 0.292f; // Red
                    chromaticities[2] = 0.170f;
                    chromaticities[3] = 0.797f; // Green
                    chromaticities[4] = 0.131f;
                    chromaticities[5] = 0.046f; // Blue
                } else if (primaries == ColorPrimaries::DisplayP3) {
                    chromaticities[0] = 0.680f;
                    chromaticities[1] = 0.320f; // Red
                    chromaticities[2] = 0.265f;
                    chromaticities[3] = 0.690f; // Green
                    chromaticities[4] = 0.150f;
                    chromaticities[5] = 0.060f; // Blue
                } else {
                    chromaticities[0] = 0.6400f;
                    chromaticities[1] = 0.3300f; // Red
                    chromaticities[2] = 0.3000f;
                    chromaticities[3] = 0.6000f; // Green
                    chromaticities[4] = 0.1500f;
                    chromaticities[5] = 0.0600f; // Blue
                }
                chromaticities[6] = 0.3127f;
                chromaticities[7] = 0.3290f; // White (D65)

                std::vector<EXRAttribute> custom_attributes(1);
                std::snprintf(custom_attributes[0].name, 256, "chromaticities");
                std::snprintf(custom_attributes[0].type, 256, "chromaticities");
                custom_attributes[0].value = reinterpret_cast<unsigned char*>(chromaticities);
                custom_attributes[0].size  = sizeof(chromaticities);

                header.num_custom_attributes = 1;
                header.custom_attributes     = custom_attributes.data();

                int ret = SaveEXRImageToFile(&image, &header, path.c_str(), &err);

                if (ret != TINYEXR_SUCCESS) {
                    if (err) {
                        Logger::err(std::string("EXR write failed: ") + err);
                        FreeEXRErrorMessage(err);
                    }
                    return false;
                }
                return true;
            }

            // Default to PNG
            return stbi_write_png(path.c_str(), width, height, dstChannels, rgbPixels.data(), width * dstChannels) != 0;
        }

        // The first one is the frame as the player saw it, the second one the same without the effects
        void writeSharedPictures(const std::vector<ScreenshotWriteTask>& tasks)
        {
            constexpr size_t kMaxBytes = 9'500'000; // GitHub takes up to 10 MB per picture

            std::vector<SharedFrame> frames(tasks.size());
            for (size_t i = 0; i < tasks.size(); i++) {
                const ScreenshotWriteTask& t = tasks[i];
                writeImage(
                    t.path, t.width, t.height, t.pixels, t.format, t.quality, t.vkFormat, t.csm, t.sdrWhitePointNits,
                    t.displayCodeNits, i == 0 ? t.autoHdr : std::nullopt, &frames[i]);
            }
            // picture: the frame with the full quality, which both versions of it start with
            const auto encode = [&](const SharedFrame& frame, int quality) {
                return encodeJpeg(tasks[0].width, tasks[0].height, frame.rgb, quality);
            };
            const auto fitSdr = [&](const SharedFrame& frame, std::vector<uint8_t> picture) {
                for (int q = tasks[0].quality - kJpegQualityStep; q >= kLowestJpegQuality; q -= kJpegQualityStep) {
                    if (picture.size() <= kMaxBytes) break;
                    picture = encode(frame, q);
                }
                return picture;
            };
            const auto encodeHdr = [&](const SharedFrame& frame, std::vector<uint8_t> picture) {
                return encodeHdrJpeg(
                    tasks[0].width, tasks[0].height, frame.rgb, frame.hdr, tasks[0].quality, kMaxBytes,
                    std::move(picture));
            };

            // Both with the range of the frame the player saw. The game's own can go far above what the display shows, which would
            // darken the picture with the effects.
            const float peak = framePeak(frames[0].hdr);
            SharedPictures pictures;
            pictures.autoHdr = tasks[0].autoHdr.has_value() && !frames[0].hdr.empty();
            for (size_t i = 0; i < frames.size(); i++) {
                const bool nativeHdr = !frames[i].hdr.empty() && !(i == 0 && pictures.autoHdr);
                if (nativeHdr) frames[i].rgb = toneMapToSdr(frames[i].hdr, tasks[i].sdrWhitePointNits, peak);
            }
            const std::vector<uint8_t> shown = encode(frames[0], tasks[0].quality);
            pictures.sdr                     = fitSdr(frames[0], shown);
            if (!frames[0].hdr.empty()) pictures.hdr = encodeHdr(frames[0], shown);
            if (frames.size() > 1) {
                const std::vector<uint8_t> off = encode(frames[1], tasks[0].quality);
                if (!frames[1].hdr.empty()) pictures.off = encodeHdr(frames[1], off);
                if (pictures.off.empty()) pictures.off = fitSdr(frames[1], off); // also when it is too large for HDR
            }
            tasks[0].receiver(pictures);
        }

        void writeScreenshotsInBackground(std::vector<ScreenshotWriteTask> tasks)
        {
            if (tasks[0].receiver) {
                writeSharedPictures(tasks);
                return;
            }
            for (auto& task : tasks) {
                if (writeImage(
                        task.path, task.width, task.height, task.pixels, task.format, task.quality, task.vkFormat,
                        task.csm, task.sdrWhitePointNits, task.displayCodeNits, task.autoHdr, nullptr)) {
                    Logger::info("Screenshot saved: " + task.path);
                } else {
                    Logger::err("Failed to write screenshot: " + task.path);
                }
            }
        }

        bool createReadbackBuffer(LogicalDevice* pDevice, VkDeviceSize size, VkBuffer& buffer, VkDeviceMemory& memory)
        {
            const VkBufferCreateInfo bufferInfo = {
                .sType       = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                .size        = size,
                .usage       = VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                .sharingMode = VK_SHARING_MODE_EXCLUSIVE};
            if (pDevice->vkd.CreateBuffer(pDevice->device, &bufferInfo, nullptr, &buffer) != VK_SUCCESS) {
                Logger::err("Screenshot: Failed to create staging buffer");
                buffer = VK_NULL_HANDLE;
                return false;
            }

            VkMemoryRequirements memReqs;
            pDevice->vkd.GetBufferMemoryRequirements(pDevice->device, buffer, &memReqs);
            const VkMemoryAllocateInfo allocInfo = {
                .sType           = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
                .allocationSize  = memReqs.size,
                .memoryTypeIndex = findMemoryType(
                    pDevice, memReqs.memoryTypeBits,
                    VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)};
            if (allocInfo.memoryTypeIndex == kNoMemoryType
                || pDevice->vkd.AllocateMemory(pDevice->device, &allocInfo, nullptr, &memory) != VK_SUCCESS) {
                Logger::err("Screenshot: Failed to allocate staging buffer memory");
                pDevice->vkd.DestroyBuffer(pDevice->device, buffer, nullptr);
                buffer = VK_NULL_HANDLE;
                memory = VK_NULL_HANDLE;
                return false;
            }
            pDevice->vkd.BindBufferMemory(pDevice->device, buffer, memory, 0);
            return true;
        }

        VkCommandBuffer beginCopyCommands(LogicalDevice* pDevice)
        {
            const VkCommandBufferAllocateInfo allocInfo = {
                .sType              = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                .commandPool        = pDevice->commandPool,
                .level              = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
                .commandBufferCount = 1};
            VkCommandBuffer cmdBuf = VK_NULL_HANDLE;
            if (pDevice->vkd.AllocateCommandBuffers(pDevice->device, &allocInfo, &cmdBuf) != VK_SUCCESS) {
                Logger::err("Screenshot: Failed to allocate command buffer");
                return VK_NULL_HANDLE;
            }
            // Command buffers are dispatchable: layers below this one (validation, capture tools) look them up by
            // the loader dispatch pointer, which a layer allocated handle only gets when the layer copies it in.
            initializeDispatchTable(cmdBuf, pDevice->device);

            const VkCommandBufferBeginInfo beginInfo = {
                .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
            pDevice->vkd.BeginCommandBuffer(cmdBuf, &beginInfo);
            return cmdBuf;
        }

        // The image is in PRESENT_SRC before and after. nextStage and nextAccess: what has to wait for the copy.
        void recordCopy(
            LogicalDevice* pDevice,
            VkCommandBuffer cmdBuf,
            VkImage srcImage,
            VkBuffer dstBuffer,
            VkExtent2D extent,
            VkPipelineStageFlags nextStage,
            VkAccessFlags nextAccess)
        {
            VkImageMemoryBarrier barrier = {
                .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                .srcAccessMask =
                    VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_MEMORY_READ_BIT,
                .dstAccessMask       = VK_ACCESS_TRANSFER_READ_BIT,
                .oldLayout           = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
                .newLayout           = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .image               = srcImage,
                .subresourceRange    = {
                    .aspectMask     = VK_IMAGE_ASPECT_COLOR_BIT,
                    .baseMipLevel   = 0,
                    .levelCount     = 1,
                    .baseArrayLayer = 0,
                    .layerCount     = 1}};
            pDevice->vkd.CmdPipelineBarrier(
                cmdBuf, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr,
                1, &barrier);

            const VkBufferImageCopy region = {
                .imageSubresource =
                    {.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, .mipLevel = 0, .baseArrayLayer = 0, .layerCount = 1},
                .imageExtent = {.width = extent.width, .height = extent.height, .depth = 1}};
            pDevice->vkd.CmdCopyImageToBuffer(
                cmdBuf, srcImage, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dstBuffer, 1, &region);

            barrier.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
            barrier.dstAccessMask = nextAccess;
            barrier.oldLayout     = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
            barrier.newLayout     = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
            pDevice->vkd.CmdPipelineBarrier(
                cmdBuf, VK_PIPELINE_STAGE_TRANSFER_BIT, nextStage, 0, 0, nullptr, 0, nullptr, 1, &barrier);

            // A fence alone does not make the copied pixels visible to the CPU
            const VkMemoryBarrier hostBarrier = {
                .sType         = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
                .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
                .dstAccessMask = VK_ACCESS_HOST_READ_BIT};
            pDevice->vkd.CmdPipelineBarrier(
                cmdBuf, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &hostBarrier, 0, nullptr, 0,
                nullptr);
        }

    } // namespace

    VkCommandBuffer copyBeforeEffects(LogicalDevice* pDevice, const LogicalSwapchain* pSwapchain, uint32_t imageIndex)
    {
        std::scoped_lock lock(g_mutex);
        if (g_pending.active || imageIndex >= pSwapchain->fakeImages.size()) return VK_NULL_HANDLE;
        dropBeforeCopy();

        BeforeCopy copy;
        copy.device             = pDevice;
        copy.swapchain          = pSwapchain;
        const VkExtent2D extent = pSwapchain->imageExtent;
        copy.size =
            static_cast<VkDeviceSize>(extent.width) * extent.height * getBytesPerPixel(pSwapchain->sourceFormat);
        if (!createReadbackBuffer(pDevice, copy.size, copy.buffer, copy.memory)) return VK_NULL_HANDLE;
        copy.cmdBuf = beginCopyCommands(pDevice);
        if (copy.cmdBuf != VK_NULL_HANDLE) {
            // Whatever effect comes first waits for the image with stages of its own
            recordCopy(
                pDevice, copy.cmdBuf, pSwapchain->fakeImages[imageIndex], copy.buffer, extent,
                VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT);
            pDevice->vkd.EndCommandBuffer(copy.cmdBuf);
        } else {
            pDevice->vkd.DestroyBuffer(pDevice->device, copy.buffer, nullptr);
            pDevice->vkd.FreeMemory(pDevice->device, copy.memory, nullptr);
            return VK_NULL_HANDLE;
        }
        g_before = copy;
        return copy.cmdBuf;
    }

    void dropBeforeCopy()
    {
        std::scoped_lock lock(g_mutex);
        if (!g_before.device) return;
        LogicalDevice* pDevice = g_before.device;
        // Rare: the copy was submitted, but no screenshot followed in its frame
        pDevice->vkd.QueueWaitIdle(pDevice->queue);
        pDevice->vkd.FreeCommandBuffers(pDevice->device, pDevice->commandPool, 1, &g_before.cmdBuf);
        pDevice->vkd.DestroyBuffer(pDevice->device, g_before.buffer, nullptr);
        pDevice->vkd.FreeMemory(pDevice->device, g_before.memory, nullptr);
        g_before = BeforeCopy{};
    }

    bool hasPendingScreenshot()
    {
        std::scoped_lock lock(g_mutex);
        return g_pending.active;
    }

    bool captureScreenshot(
        LogicalDevice* pDevice,
        LogicalSwapchain* pSwapchain,
        uint32_t imageIndex,
        VkSemaphore waitSemaphore,
        VkSemaphore signalSemaphore,
        const std::string& outputPath,
        const std::string& format,
        int quality,
        float sdrWhitePointNits,
        const PictureReceiver& receiver,
        const std::optional<AutoHdrCurve>& autoHdr)
    {
        if (!pDevice || !pSwapchain) return false;
        std::scoped_lock lock(g_mutex);
        if (g_pending.active) {
            Logger::warn("Screenshot already in progress, skipping.");
            return false;
        }

        VkExtent2D extent       = pSwapchain->imageExtent;
        VkFormat vkFormat       = pSwapchain->format;
        uint32_t bytesPerPixel  = getBytesPerPixel(vkFormat);
        VkDeviceSize bufferSize = static_cast<VkDeviceSize>(extent.width) * extent.height * bytesPerPixel;

        std::string dir = outputPath;
        if (dir.empty()) {
            const char* home = std::getenv("HOME");
            if (home) {
                dir = std::string(home) + "/Pictures/vkBasalt-reloaded";
            } else {
                dir = ".";
            }
        }
        std::error_code error;
        if (!receiver) std::filesystem::create_directories(dir, error);
        if (error) {
            Logger::err("Screenshot: can't create the folder " + dir + ": " + error.message());
            return false;
        }

        // Helper to cleanup allocated resources on failure
        auto cleanupPending = [&]() {
            if (g_pending.stagingBuffer != VK_NULL_HANDLE) {
                pDevice->vkd.DestroyBuffer(pDevice->device, g_pending.stagingBuffer, nullptr);
                g_pending.stagingBuffer = VK_NULL_HANDLE;
            }
            if (g_pending.bufferMemory != VK_NULL_HANDLE) {
                pDevice->vkd.FreeMemory(pDevice->device, g_pending.bufferMemory, nullptr);
                g_pending.bufferMemory = VK_NULL_HANDLE;
            }
        };

        if (!createReadbackBuffer(pDevice, bufferSize, g_pending.stagingBuffer, g_pending.bufferMemory)) return false;

        VkCommandBuffer cmdBuf = beginCopyCommands(pDevice);
        if (cmdBuf == VK_NULL_HANDLE) {
            cleanupPending();
            return false;
        }
        recordCopy(
            pDevice, cmdBuf, pSwapchain->images[imageIndex], g_pending.stagingBuffer, extent,
            VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, VK_ACCESS_MEMORY_READ_BIT);
        pDevice->vkd.EndCommandBuffer(cmdBuf);

        VkFenceCreateInfo fenceInfo = {};
        fenceInfo.sType             = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
        if (pDevice->vkd.CreateFence(pDevice->device, &fenceInfo, nullptr, &g_pending.fence) != VK_SUCCESS) {
            Logger::err("Screenshot: Failed to create fence");
            pDevice->vkd.FreeCommandBuffers(pDevice->device, pDevice->commandPool, 1, &cmdBuf);
            cleanupPending();
            return false;
        }

        VkSubmitInfo submitInfo       = {};
        submitInfo.sType              = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        submitInfo.commandBufferCount = 1;
        submitInfo.pCommandBuffers    = &cmdBuf;

        const VkPipelineStageFlags waitStage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
        submitInfo.waitSemaphoreCount        = 1;
        submitInfo.pWaitSemaphores           = &waitSemaphore;
        submitInfo.pWaitDstStageMask         = &waitStage;
        submitInfo.signalSemaphoreCount      = 1;
        submitInfo.pSignalSemaphores         = &signalSemaphore;
        if (pDevice->vkd.QueueSubmit(pDevice->queue, 1, &submitInfo, g_pending.fence) != VK_SUCCESS) {
            Logger::err("Screenshot: Failed to submit the copy");
            pDevice->vkd.DestroyFence(pDevice->device, g_pending.fence, nullptr);
            g_pending.fence = VK_NULL_HANDLE;
            pDevice->vkd.FreeCommandBuffers(pDevice->device, pDevice->commandPool, 1, &cmdBuf);
            cleanupPending();
            return false;
        }

        g_pending.cmdBuf = cmdBuf;

        g_pending.device     = pDevice;
        g_pending.bufferSize = bufferSize;
        g_pending.width      = extent.width;
        g_pending.height     = extent.height;
        // Submitted earlier on the same queue, so the fence covers it too
        if (g_before.device == pDevice && g_before.swapchain == pSwapchain) {
            g_pending.saveBefore          = true;
            g_pending.stagingBufferBefore = g_before.buffer;
            g_pending.bufferMemoryBefore  = g_before.memory;
            g_pending.bufferSizeBefore    = g_before.size;
            g_pending.cmdBufBefore        = g_before.cmdBuf;
            g_before                      = BeforeCopy{};
        }
        g_pending.receiver   = receiver;
        g_pending.autoHdr    = autoHdr;
        g_pending.outputDir  = dir;
        g_pending.format     = format;
        g_pending.quality    = quality;

        // Store separate formats/colorspaces for before/after because the effect chain may convert SDR -> HDR
        g_pending.sdrWhitePointNits = sdrWhitePointNits;
        g_pending.vkFormatAfter     = pSwapchain->format;
        g_pending.displayCodeNits   = pSwapchain->hdrPeak.codeNits;
        g_pending.csmAfter          = pSwapchain->displayEncoded
                                          ? getDisplayEncodedMode(pSwapchain->format, pSwapchain->colorSpace)
                                          : getColorSpaceMode(pSwapchain->format, pSwapchain->colorSpace);
        g_pending.vkFormatBefore    = pSwapchain->sourceFormat;
        g_pending.csmBefore         = getColorSpaceMode(pSwapchain->sourceFormat, pSwapchain->sourceColorSpace);
        g_pending.active            = true;

        Logger::debug("Screenshot capture submitted (async).");
        return true;
    }

    void finishScreenshots(LogicalDevice* pDevice)
    {
        std::scoped_lock lock(g_mutex);
        if (pDevice && g_before.device == pDevice) dropBeforeCopy();
        if (pDevice && g_pending.active && g_pending.device == pDevice) {
            pDevice->vkd.WaitForFences(pDevice->device, 1, &g_pending.fence, VK_TRUE, UINT64_MAX);
            if (!processPendingScreenshot()) g_pending = PendingScreenshot{}; // the device is lost
        }
        g_writers.clear();
    }

    bool processPendingScreenshot()
    {
        std::scoped_lock lock(g_mutex);
        if (!g_pending.active) return false;
        LogicalDevice* pDevice = g_pending.device;

        // Check if GPU work is complete (non blocking poll with no timeout)
        VkResult fenceStatus = pDevice->vkd.GetFenceStatus(pDevice->device, g_pending.fence);
        if (fenceStatus != VK_SUCCESS) {
            return false; // GPU still working, try again next frame
        }

        std::vector<ScreenshotWriteTask> tasks;

        // Write after screenshot
        auto readbackBuffer = [&](VkDeviceMemory memory, VkDeviceSize size, const std::string& suffix,
                                  VkFormat vkFormat, ColorSpaceMode csm) {
            void* mapped = nullptr;
            if (pDevice->vkd.MapMemory(pDevice->device, memory, 0, size, 0, &mapped) == VK_SUCCESS) {
                ScreenshotWriteTask task;
                task.pixels.resize(size);
                std::memcpy(task.pixels.data(), mapped, size);
                pDevice->vkd.UnmapMemory(pDevice->device, memory);
                task.path              = generateScreenshotPath(g_pending.outputDir, suffix, g_pending.format);
                task.receiver          = g_pending.receiver;
                task.autoHdr           = g_pending.autoHdr;
                task.format            = g_pending.format;
                task.quality           = g_pending.quality;
                task.width             = static_cast<int>(g_pending.width);
                task.height            = static_cast<int>(g_pending.height);
                task.vkFormat          = vkFormat;
                task.csm               = csm;
                task.sdrWhitePointNits = g_pending.sdrWhitePointNits;
                task.displayCodeNits   = g_pending.displayCodeNits;
                tasks.push_back(std::move(task));
            } else {
                Logger::err("Screenshot: Failed to map memory for readback");
                if (g_pending.receiver && tasks.empty()) g_pending.receiver({}), g_pending.receiver = {};
            }
        };

        readbackBuffer(
            g_pending.bufferMemory, g_pending.bufferSize, "_after", g_pending.vkFormatAfter, g_pending.csmAfter);
        // Write before screenshot
        if (g_pending.saveBefore && g_pending.stagingBufferBefore != VK_NULL_HANDLE) {
            readbackBuffer(
                g_pending.bufferMemoryBefore, g_pending.bufferSizeBefore, "_before", g_pending.vkFormatBefore,
                g_pending.csmBefore);
        }

        // Free all GPU resources immediately
        pDevice->vkd.FreeCommandBuffers(pDevice->device, pDevice->commandPool, 1, &g_pending.cmdBuf);
        pDevice->vkd.DestroyFence(pDevice->device, g_pending.fence, nullptr);
        pDevice->vkd.DestroyBuffer(pDevice->device, g_pending.stagingBuffer, nullptr);
        pDevice->vkd.FreeMemory(pDevice->device, g_pending.bufferMemory, nullptr);

        if (g_pending.stagingBufferBefore != VK_NULL_HANDLE) {
            pDevice->vkd.DestroyBuffer(pDevice->device, g_pending.stagingBufferBefore, nullptr);
            pDevice->vkd.FreeMemory(pDevice->device, g_pending.bufferMemoryBefore, nullptr);
            pDevice->vkd.FreeCommandBuffers(pDevice->device, pDevice->commandPool, 1, &g_pending.cmdBufBefore);
        }

        // Reset pending state before spawning the thread
        g_pending = PendingScreenshot{};

        if (!tasks.empty()) {
            std::erase_if(g_writers, [](const std::future<void>& writer) {
                return writer.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
            });
            g_writers.push_back(std::async(std::launch::async, writeScreenshotsInBackground, std::move(tasks)));
        }
        return true;
    }

} // namespace vkBasalt
