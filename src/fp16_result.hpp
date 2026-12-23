#pragma once

#include "vulkan_include.hpp"

#include <cstdint>
#include <optional>

namespace vkBasalt
{
    // Result of the CrystalClear FP32 vs FP16 test (Fp16Benchmark). It is measured once and then shared by all games through
    // a file next to the global config. A different GPU, driver version or kernel makes a saved result invalid.
    struct Fp16Result
    {
        uint32_t width  = 0;
        uint32_t height = 0;
        float fp32Ms    = 0.0f;
        float fp16Ms    = 0.0f;
    };

    std::optional<Fp16Result> loadFp16Result(const VkPhysicalDeviceProperties& gpu);
    void saveFp16Result(const VkPhysicalDeviceProperties& gpu, const Fp16Result& result);
} // namespace vkBasalt
