#pragma once

#include "vulkan_include.hpp"

#include <array>
#include <memory>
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
    // Threading: construct and releaseGpuResources() under globalLock (they allocate from and free to the shared
    // command pool and wait for the queue once for the upload). tick() only submits prerecorded work and reads
    // queries, so it runs on the present thread inside the per swapchain section.
    class Fp16Benchmark
    {
    public:
        enum class State { Running, Done, Failed };

        static constexpr int kWarmupSamples = 6;  // per variant, discarded (pipeline first use, clocks ramping)
        static constexpr int kSamples       = 48; // per variant, kept

        Fp16Benchmark(LogicalDevice* pDevice, LogicalSwapchain* pSwapchain, Config* pConfig);
        ~Fp16Benchmark();
        Fp16Benchmark(const Fp16Benchmark&)            = delete;
        Fp16Benchmark& operator=(const Fp16Benchmark&) = delete;

        void tick();
        void releaseGpuResources();
        bool hasGpuResources() const { return m_fence != VK_NULL_HANDLE; }

        State state() const { return m_state; }
        const std::string& error() const { return m_error; }
        int samples(bool fp16) const { return static_cast<int>(m_samples[fp16 ? 1 : 0].size()); }
        float medianMs(bool fp16) const;
        VkExtent2D extent() const { return m_extent; }

    private:
        void fail(const std::string& why);

        LogicalDevice* m_pDevice = nullptr;
        VkExtent2D m_extent{};
        State m_state = State::Running;
        std::string m_error;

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
