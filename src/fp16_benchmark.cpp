#include "fp16_benchmark.hpp"

#include "command_buffer.hpp"
#include "config.hpp"
#include "effect_crystalclear.hpp"
#include "format.hpp"
#include "image.hpp"
#include "logger.hpp"
#include "logical_device.hpp"
#include "logical_swapchain.hpp"
#include "shader_sources.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>

namespace vkBasalt
{
    namespace
    {
        uint32_t hash2(uint32_t x, uint32_t y)
        {
            uint32_t h = x * 374761393u + y * 668265263u;
            h          = (h ^ (h >> 13)) * 1274126177u;
            return h ^ (h >> 16);
        }

        // Test image in [0, 1] covering what CrystalClear branches on: a smooth gradient (banding guards), hard edges
        // and thin diagonals (FXAA and edge masks), fine noise texture (micro detail, bilateral gates) and a dark
        // region with highlights (dark and specular guards). Values are display referred, so they are valid
        // encoded values in SDR, PQ and HLG and plausible linear values in scRGB.
        void testPixel(uint32_t x, uint32_t y, uint32_t w, uint32_t h, float rgb[3])
        {
            const float fx    = static_cast<float>(x) / static_cast<float>(w);
            const float fy    = static_cast<float>(y) / static_cast<float>(h);
            const float noise = static_cast<float>(hash2(x, y) & 0xFFFFu) / 65535.0f;
            const bool right  = x * 2 >= w;
            const bool bottom = y * 2 >= h;
            if (!right && !bottom) {
                rgb[0] = 0.05f + 0.9f * fx * 2.0f;
                rgb[1] = 0.05f + 0.9f * fy * 2.0f;
                rgb[2] = 0.9f - 0.8f * fx * fy * 4.0f;
            } else if (right && !bottom) {
                const bool checker = ((x / 16) + (y / 16)) % 2 == 0;
                const bool line    = ((x + y) % 23) < 2;
                const float v      = line ? 0.95f : (checker ? 0.75f : 0.2f);
                rgb[0]             = v;
                rgb[1]             = v * 0.9f;
                rgb[2]             = v * 0.8f;
            } else if (!right && bottom) {
                const float n2 = static_cast<float>(hash2(x / 3, y / 3) & 0xFFFFu) / 65535.0f;
                rgb[0]         = 0.35f + 0.25f * n2 + 0.08f * noise;
                rgb[1]         = 0.45f + 0.15f * n2 + 0.08f * noise;
                rgb[2]         = 0.25f + 0.2f * n2 + 0.08f * noise;
            } else {
                const bool speck = (hash2(x / 4, y / 4) % 97) == 0;
                const float v    = speck ? 0.97f : 0.02f + 0.12f * fx * (1.0f - fy) + 0.03f * noise;
                rgb[0]           = v;
                rgb[1]           = v;
                rgb[2]           = v * 1.1f;
            }
            for (int c = 0; c < 3; c++)
                rgb[c] = std::clamp(rgb[c], 0.0f, 1.0f);
        }

        uint16_t toHalf(float f)
        {
            // Inputs are in [0, 1]: no NaN, infinity or overflow handling needed; values below the half normal
            // range flush to zero.
            uint32_t bits;
            std::memcpy(&bits, &f, sizeof(bits));
            const int32_t exp = static_cast<int32_t>((bits >> 23) & 0xFF) - 127 + 15;
            if (exp <= 0) return 0;
            const uint32_t mant = (bits >> 13) & 0x3FF;
            const uint32_t half = (static_cast<uint32_t>(exp) << 10) | mant;
            return static_cast<uint16_t>(half + ((bits >> 12) & 1)); // round half up
        }

        // Encodes the test image in the fake image format. Returns an empty vector for formats it does not know.
        std::vector<uint8_t> makeTestImage(VkFormat format, uint32_t w, uint32_t h)
        {
            uint32_t bytesPerPixel = 0;
            switch (format) {
                case VK_FORMAT_B8G8R8A8_UNORM:
                case VK_FORMAT_R8G8B8A8_UNORM:
                case VK_FORMAT_A8B8G8R8_UNORM_PACK32:
                case VK_FORMAT_A2B10G10R10_UNORM_PACK32:
                case VK_FORMAT_A2R10G10B10_UNORM_PACK32: bytesPerPixel = 4; break;
                case VK_FORMAT_R16G16B16A16_SFLOAT: bytesPerPixel = 8; break;
                default: return {};
            }
            std::vector<uint8_t> data(static_cast<size_t>(w) * h * bytesPerPixel);
            uint8_t* p = data.data();
            float rgb[3];
            for (uint32_t y = 0; y < h; y++) {
                for (uint32_t x = 0; x < w; x++, p += bytesPerPixel) {
                    testPixel(x, y, w, h, rgb);
                    auto u8  = [](float v) { return static_cast<uint8_t>(std::lround(v * 255.0f)); };
                    auto u10 = [](float v) { return static_cast<uint32_t>(std::lround(v * 1023.0f)); };
                    uint32_t packed;
                    switch (format) {
                        case VK_FORMAT_B8G8R8A8_UNORM:
                            p[0] = u8(rgb[2]), p[1] = u8(rgb[1]), p[2] = u8(rgb[0]), p[3] = 255;
                            break;
                        case VK_FORMAT_R8G8B8A8_UNORM:
                        case VK_FORMAT_A8B8G8R8_UNORM_PACK32: // same byte order in memory on little endian
                            p[0] = u8(rgb[0]), p[1] = u8(rgb[1]), p[2] = u8(rgb[2]), p[3] = 255;
                            break;
                        case VK_FORMAT_A2B10G10R10_UNORM_PACK32:
                            packed = (3u << 30) | (u10(rgb[2]) << 20) | (u10(rgb[1]) << 10) | u10(rgb[0]);
                            std::memcpy(p, &packed, 4);
                            break;
                        case VK_FORMAT_A2R10G10B10_UNORM_PACK32:
                            packed = (3u << 30) | (u10(rgb[0]) << 20) | (u10(rgb[1]) << 10) | u10(rgb[2]);
                            std::memcpy(p, &packed, 4);
                            break;
                        default: { // R16G16B16A16_SFLOAT
                            const uint16_t px[4] = {toHalf(rgb[0]), toHalf(rgb[1]), toHalf(rgb[2]), toHalf(1.0f)};
                            std::memcpy(p, px, 8);
                            break;
                        }
                    }
                }
            }
            return data;
        }
    } // namespace

    Fp16Benchmark::Fp16Benchmark(LogicalDevice* pDevice, const LogicalSwapchain& swapchain, const Config& config) :
        m_pDevice(pDevice), m_config(std::make_unique<Config>(config)), m_extent(swapchain.imageExtent),
        m_colorSpace(swapchain.sourceColorSpace)
    {
        if (!pDevice->supportsFloat16) {
            fail("this device has no shaderFloat16, so there is no FP16 variant to compare");
            return;
        }
        if (pDevice->timestampValidBits == 0 || pDevice->timestampPeriod <= 0.0f) {
            fail("GPU timestamps are not supported on this queue");
            return;
        }

        // Same format choice as buildEffectChain for the fake images the effects run on.
        m_format = convertToUNORM(swapchain.sourceFormat);
        if (isExtendedRangeFormat(swapchain.sourceFormat)) m_format = swapchain.sourceFormat;

        m_pixels = std::async(std::launch::async, makeTestImage, m_format, m_extent.width, m_extent.height);
    }

    bool Fp16Benchmark::readyForSetup() const
    {
        return m_state == State::Preparing && m_pixels.valid()
               && m_pixels.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
    }

    void Fp16Benchmark::setup()
    {
        const std::vector<uint8_t> pixels = m_pixels.get();
        if (createResources(pixels)) m_state = State::Running;
    }

    bool Fp16Benchmark::createResources(const std::vector<uint8_t>& pixels)
    {
        LogicalDevice* pDevice = m_pDevice;
        const VkFormat format  = m_format;
        if (pixels.empty()) {
            fail("test image not implemented for swapchain format " + std::to_string(static_cast<int>(format)));
            return false;
        }

        const VkExtent3D extent3D = {.width = m_extent.width, .height = m_extent.height, .depth = 1};
        m_images                  = createImages(
            pDevice, 2, extent3D, format,
            VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
            VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, m_memory);
        if (m_images.size() != 2 || m_memory == VK_NULL_HANDLE) {
            fail("could not create the benchmark images");
            return false;
        }
        // Both end in SHADER_READ_ONLY_OPTIMAL, the layout a mid chain SimpleEffect expects for its input and
        // restores after each pass; its render pass starts the output from UNDEFINED.
        uploadToImage(pDevice, m_images[0], extent3D, static_cast<uint32_t>(pixels.size()), pixels.data());
        changeImageLayout(pDevice, {m_images[1]});

        for (int v = 0; v < 2; v++) {
            ScopedFp16Variant force(v == 1);
            m_effects[v] = std::make_shared<CrystalClearEffect>(
                pDevice, format, m_extent, std::vector<VkImage>{m_images[0]}, std::vector<VkImage>{m_images[1]},
                m_config.get(), m_colorSpace);
            // Mid chain: input stays SHADER_READ_ONLY, output ends SHADER_READ_ONLY, so passes repeat cleanly.
            m_effects[v]->setChainPosition(false, false);
        }
        if (m_effects[0]->usesFp16() || !m_effects[1]->usesFp16()) {
            fail("could not create both shader variants");
            return false;
        }

        VkQueryPoolCreateInfo queryInfo = {
            .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, .queryType = VK_QUERY_TYPE_TIMESTAMP, .queryCount = 4};
        VkFenceCreateInfo fenceInfo = {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        if (pDevice->vkd.CreateQueryPool(pDevice->device, &queryInfo, nullptr, &m_queryPool) != VK_SUCCESS
            || pDevice->vkd.CreateFence(pDevice->device, &fenceInfo, nullptr, &m_fence) != VK_SUCCESS) {
            fail("could not create the query pool or fence");
            return false;
        }

        const std::vector<VkCommandBuffer> cmds = allocateCommandBuffer(pDevice, 2);
        for (int v = 0; v < 2; v++) {
            m_commandBuffers[v]                = cmds[v];
            VkCommandBufferBeginInfo beginInfo = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
            pDevice->vkd.BeginCommandBuffer(cmds[v], &beginInfo);
            pDevice->vkd.CmdResetQueryPool(cmds[v], m_queryPool, v * 2, 2);
            // BOTTOM_OF_PIPE for both ends, like ChainTiming: the first stamp lands once the frame's own chain,
            // submitted earlier on the same queue, has finished, so only this pass is measured.
            pDevice->vkd.CmdWriteTimestamp(cmds[v], VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, m_queryPool, v * 2);
            m_effects[v]->applyEffect(0, cmds[v]);
            pDevice->vkd.CmdWriteTimestamp(cmds[v], VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, m_queryPool, v * 2 + 1);
            pDevice->vkd.EndCommandBuffer(cmds[v]);
        }
        Logger::info(
            "FP16 benchmark: CrystalClear " + std::to_string(m_extent.width) + "x" + std::to_string(m_extent.height)
            + ", FP32 vs FP16, " + std::to_string(kSamples) + " samples each");
        return true;
    }

    Fp16Benchmark::~Fp16Benchmark()
    {
        releaseGpuResources();
    }

    void Fp16Benchmark::fail(const std::string& why)
    {
        m_error = why;
        m_state = State::Failed;
        Logger::warn("FP16 benchmark: " + why);
    }

    void Fp16Benchmark::tick()
    {
        const std::unique_lock<std::mutex> lock(m_mutex, std::try_to_lock);
        if (!lock) return;
        if (m_state != State::Running || m_fence == VK_NULL_HANDLE) return;

        if (m_inFlight) {
            const VkResult status = m_pDevice->vkd.GetFenceStatus(m_pDevice->device, m_fence);
            if (status == VK_NOT_READY) return;
            if (status != VK_SUCCESS) {
                fail("fence error " + std::to_string(static_cast<int>(status)));
                return;
            }
            uint64_t stamps[2] = {};
            const VkResult r   = m_pDevice->vkd.GetQueryPoolResults(
                m_pDevice->device, m_queryPool, m_inFlightVariant * 2, 2, sizeof(stamps), stamps, sizeof(uint64_t),
                VK_QUERY_RESULT_64_BIT);
            if (r == VK_SUCCESS) {
                const uint32_t bits = m_pDevice->timestampValidBits;
                const uint64_t mask = (bits >= 64) ? ~0ull : ((1ull << bits) - 1ull);
                const float ms      = static_cast<float>(
                    static_cast<double>((stamps[1] - stamps[0]) & mask) * m_pDevice->timestampPeriod / 1e6);
                if (m_warmup[m_inFlightVariant] < kWarmupSamples) {
                    m_warmup[m_inFlightVariant]++;
                } else {
                    m_samples[m_inFlightVariant].push_back(ms);
                }
            }
            m_pDevice->vkd.ResetFences(m_pDevice->device, 1, &m_fence);
            m_inFlight = false;
        }

        if (samples(false) >= kSamples && samples(true) >= kSamples) {
            m_state = State::Done;
            Logger::info(
                "FP16 benchmark: FP32 " + std::to_string(medianMs(false)) + " ms, FP16 "
                + std::to_string(medianMs(true)) + " ms");
            return;
        }

        const int v = m_nextVariant;
        m_effects[v]->updateEffect(0); // frame counter UBO; the previous pass of this effect has finished
        VkSubmitInfo submit = {
            .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &m_commandBuffers[v]};
        if (m_pDevice->vkd.QueueSubmit(m_pDevice->queue, 1, &submit, m_fence) != VK_SUCCESS) {
            fail("queue submit failed");
            return;
        }
        m_inFlight        = true;
        m_inFlightVariant = v;
        m_nextVariant     = 1 - v;
    }

    void Fp16Benchmark::releaseGpuResources()
    {
        if (!m_pDevice) return;
        const std::scoped_lock lock(m_mutex);
        if (m_pixels.valid()) m_pixels.wait();
        auto& vkd    = m_pDevice->vkd;
        VkDevice dev = m_pDevice->device;
        if (m_inFlight && m_fence != VK_NULL_HANDLE) {
            vkd.WaitForFences(dev, 1, &m_fence, VK_TRUE, 1000000000ull);
            m_inFlight = false;
        }
        if (unfinished()) fail("stopped before it finished");
        for (auto& cmd : m_commandBuffers) {
            if (cmd != VK_NULL_HANDLE) vkd.FreeCommandBuffers(dev, m_pDevice->commandPool, 1, &cmd);
            cmd = VK_NULL_HANDLE;
        }
        for (auto& e : m_effects)
            e.reset();
        if (m_queryPool != VK_NULL_HANDLE) vkd.DestroyQueryPool(dev, m_queryPool, nullptr);
        if (m_fence != VK_NULL_HANDLE) vkd.DestroyFence(dev, m_fence, nullptr);
        m_queryPool = VK_NULL_HANDLE;
        m_fence     = VK_NULL_HANDLE;
        for (VkImage img : m_images)
            if (img != VK_NULL_HANDLE) vkd.DestroyImage(dev, img, nullptr);
        m_images.clear();
        if (m_memory != VK_NULL_HANDLE) vkd.FreeMemory(dev, m_memory, nullptr);
        m_memory = VK_NULL_HANDLE;
    }

    float Fp16Benchmark::medianMs(bool fp16) const
    {
        std::vector<float> s = m_samples[fp16 ? 1 : 0];
        if (s.empty()) return 0.0f;
        std::nth_element(s.begin(), s.begin() + s.size() / 2, s.end());
        return s[s.size() / 2];
    }
} // namespace vkBasalt
