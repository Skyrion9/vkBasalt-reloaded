#pragma once

#include "vulkan_include.hpp"

#include <array>
#include <atomic>
#include <future>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace vkBasalt
{
    struct LogicalDevice;
    struct LogicalSwapchain;
    class Config;
    class Effect;

    // Measures CrystalClear with its FP32 and FP16 shader variants on the GPU, independent of the current chain,
    // so the global "prefer FP16" choice can be judged on this device immediately.
    //
    // Both variants render the same generated test image at the swapchain's size and format into an offscreen
    // image. Submissions alternate between the variants, one per frame and gated by a fence, so clock changes and
    // background load hit both equally and nothing ever stalls the present thread. GPU time comes from a timestamp
    // pair around each pass; the result is the median after a warm up.
    //
    // Belongs to the device, not to a swapchain: starting it often comes with a reload that recreates the swapchain, which
    // must not end the test. It keeps its own copy of the config for the same reason.
    //
    // Threading: construct, setup() and releaseGpuResources() under globalLock (the last two use the shared command
    // pool, and setup waits for the queue once for the upload). The test image is generated on its own thread, at 4K that
    // takes too long for a frame. tick() only submits prerecorded work and reads queries, so it needs no lock.
    class Fp16Benchmark
    {
    public:
        enum class State { Preparing, Running, Done, Failed };

        static constexpr int kWarmupSamples = 6;  // per variant, discarded (pipeline first use, clocks ramping)
        static constexpr int kSamples       = 48; // per variant, kept

        Fp16Benchmark(LogicalDevice* pDevice, const LogicalSwapchain& swapchain, const Config& config);
        ~Fp16Benchmark();
        Fp16Benchmark(const Fp16Benchmark&)            = delete;
        Fp16Benchmark& operator=(const Fp16Benchmark&) = delete;

        // True once the test image is ready, setup() then creates everything else.
        bool readyForSetup() const;
        void setup();
        void tick();
        void releaseGpuResources();
        bool hasGpuResources() const { return !m_images.empty(); }

        State state() const { return m_state; }
        bool unfinished() const { return m_state == State::Preparing || m_state == State::Running; }
        const std::string& error() const { return m_error; }
        int samples(bool fp16) const { return static_cast<int>(m_samples[fp16 ? 1 : 0].size()); }
        float medianMs(bool fp16) const;
        VkExtent2D extent() const { return m_extent; }

    private:
        void fail(const std::string& why);
        bool createResources(const std::vector<uint8_t>& pixels);

        LogicalDevice* m_pDevice = nullptr;
        std::unique_ptr<Config> m_config;
        VkExtent2D m_extent{};
        VkFormat m_format            = VK_FORMAT_UNDEFINED;
        VkColorSpaceKHR m_colorSpace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
        std::atomic<State> m_state   = State::Preparing;
        std::string m_error;
        std::future<std::vector<uint8_t>> m_pixels;
        std::mutex m_mutex; // tick() against another presenting thread and releaseGpuResources()

        std::vector<VkImage> m_images; // [0] input (test image), [1] output
        VkDeviceMemory m_memory = VK_NULL_HANDLE;
        std::array<std::shared_ptr<Effect>, 2> m_effects;     // [0] FP32, [1] FP16
        std::array<VkCommandBuffer, 2> m_commandBuffers = {}; // one prerecorded pass per variant
        VkQueryPool m_queryPool                         = VK_NULL_HANDLE;
        VkFence m_fence                                 = VK_NULL_HANDLE;

        bool m_inFlight             = false;
        int m_inFlightVariant       = 0;
        int m_nextVariant           = 0;
        std::array<int, 2> m_warmup = {0, 0};
        std::array<std::vector<float>, 2> m_samples;
    };
} // namespace vkBasalt
