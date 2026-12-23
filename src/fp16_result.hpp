#pragma once

#include "vulkan_include.hpp"

#include <cstdint>
#include <optional>

namespace vkBasalt
{
    // Result of the CrystalClear FP32 vs FP16 test (Fp16Benchmark). It is measured once and then shared by all games through
    // a file next to the global config. It is invalidated together with the pipeline cache, by another GPU or driver
    // version (gpuDriverKey). The cache itself can't hold it: its content belongs to the driver, and it is gone after a
    // driver update, when the earlier results are needed to judge the new one.
    struct Fp16Result
    {
        enum class Verdict { Faster = -1, Same = 0, Slower = 1 };

        uint32_t width  = 0;
        uint32_t height = 0;
        float fp32Ms    = 0.0f;
        float fp16Ms    = 0.0f;

        // How much longer FP16 takes than FP32, negative when it is faster
        float changePercent() const { return (fp16Ms - fp32Ms) / fp32Ms * 100.0f; }
        Verdict verdict() const;
    };

    std::optional<Fp16Result> loadFp16Result(const VkPhysicalDeviceProperties& gpu);
    void saveFp16Result(const VkPhysicalDeviceProperties& gpu, const Fp16Result& result);

    // True when the result says the opposite of what most earlier drivers showed on this GPU. That is more likely a
    // disturbed measurement than a real change. Without earlier results FP16 is expected to help.
    bool isUnexpectedFp16Result(const VkPhysicalDeviceProperties& gpu, const Fp16Result& result);
} // namespace vkBasalt
