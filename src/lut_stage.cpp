#include "lut_stage.hpp"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "stb_image.h"
#include <vulkan/vulkan_core.h>

#include "config.hpp"
#include "descriptor_set.hpp"
#include "effect_params.hpp"
#include "image.hpp"
#include "image_view.hpp"
#include "logger.hpp"
#include "logical_device.hpp"
#include "lut_cube.hpp"
#include "sampler.hpp"

namespace vkBasalt
{
    // A strip holds one tile per blue level, side by side: red goes to the right in a tile and green down. The 3D image wants
    // whole tiles one after another, with red on x, green on y and blue on z.
    static std::vector<stbi_uc> stripToCube(const stbi_uc* strip, size_t size)
    {
        std::vector<stbi_uc> cube(size * size * size * 4);
        for (size_t blue = 0; blue < size; blue++)
            for (size_t green = 0; green < size; green++)
                std::copy_n(
                    strip + (green * size * size + blue * size) * 4, size * 4,
                    cube.data() + (blue * size + green) * size * 4);
        return cube;
    }

    LutStage::LutStage(LogicalDevice* pLogicalDevice, Config* pConfig) : pLogicalDevice(pLogicalDevice)
    {
        auto lutFile             = pConfig->getOption<std::string>("lutFile", "");
        m_paramValues["lutFile"] = 0.0; // FilePath type, value unused in m_paramValues
        for (const EffectParamDesc& p : paramDescs()) {
            if (p.type == ParamType::Float) m_paramValues[p.key] = readParamValue(pConfig, p, p.defaultVal);
        }

        int height = 0;
        LutCube lutCube;
        std::vector<stbi_uc> stripCube;
        stbi_uc* pixels = nullptr;
        bool fileValid  = false;

        if (!lutFile.empty()) {
            std::ifstream testFile(lutFile);
            fileValid = testFile.good();
        }

        // 2x2x2 LUT pass through fallback when no file is configured or when loading/parsing fails.
        static stbi_uc identityLut[2 * 2 * 2 * 4] = {0,   0,   0,   255, 255, 0,   0,   255, 0,   255, 0,
                                                     255, 255, 255, 0,   255, 0,   0,   255, 255, 255, 0,
                                                     255, 255, 0,   255, 255, 255, 255, 255, 255, 255};

        auto useIdentityLut = [&]() {
            pixels = identityLut;
            height = 2;
        };

        if (!fileValid) {
            if (lutFile.empty()) {
                Logger::warn("LUT effect enabled but no lutFile configured. Using identity LUT (pass-through).");
            } else {
                Logger::warn("LUT file not found: " + lutFile + ". Using identity LUT (pass-through).");
            }
            useIdentityLut();
        } else {
            std::string extension = std::filesystem::path(lutFile).extension().string();
            std::ranges::transform(extension, extension.begin(), [](unsigned char c) { return std::tolower(c); });
            const bool isCube = extension == ".cube";
            if (isCube) {
                lutCube = LutCube(lutFile);
                if (lutCube.size == 0) {
                    Logger::err("Failed to parse LUT cube: " + lutFile + ". Falling back to identity LUT.");
                    useIdentityLut();
                } else {
                    pixels = lutCube.colorCube.data();
                    height = lutCube.size;
                }
            } else {
                int channels = 0, width = 0;
                pixels = stbi_load(lutFile.c_str(), &width, &height, &channels, STBI_rgb_alpha);
                if (!pixels) {
                    Logger::err("Failed to load LUT PNG: " + lutFile + ". Falling back to identity LUT.");
                    useIdentityLut();
                } else if (width != height * height) {
                    Logger::err(
                        "Invalid LUT PNG dimensions (width must equal height * height). Falling back to identity LUT.");
                    stbi_image_free(pixels);
                    useIdentityLut();
                } else {
                    stripCube = stripToCube(pixels, static_cast<size_t>(height));
                    stbi_image_free(pixels);
                    pixels = stripCube.data();
                }
            }
        }

        m_size = height;

        const auto edge         = static_cast<uint32_t>(height);
        const VkExtent3D extent = {.width = edge, .height = edge, .depth = edge};
        m_image                 = createImages(
            pLogicalDevice, 1, extent, VK_FORMAT_R8G8B8A8_UNORM,
            VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
            m_memory)[0];
        uploadToImage(pLogicalDevice, m_image, extent, edge * edge * edge * 4, pixels);

        m_view = createImageViews(
            pLogicalDevice, VK_FORMAT_R8G8B8A8_UNORM, std::vector<VkImage>(1, m_image), VK_IMAGE_VIEW_TYPE_3D)[0];
        m_sampler   = createSampler(pLogicalDevice);
        m_setLayout = createImageSamplerDescriptorSetLayout(pLogicalDevice, 1);

        const std::vector<VkDescriptorPoolSize> poolSizes = {
            {.type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .descriptorCount = 1}};
        m_pool = createDescriptorPool(pLogicalDevice, poolSizes);
        m_set  = allocateAndWriteImageSamplerDescriptorSets(
            pLogicalDevice, m_pool, m_setLayout, {m_sampler},
            std::vector<std::vector<VkImageView>>(1, std::vector<VkImageView>(1, m_view)))[0];
    }

    LutStage::~LutStage()
    {
        pLogicalDevice->vkd.DestroyDescriptorPool(pLogicalDevice->device, m_pool, nullptr);
        pLogicalDevice->vkd.DestroyDescriptorSetLayout(pLogicalDevice->device, m_setLayout, nullptr);
        pLogicalDevice->vkd.DestroySampler(pLogicalDevice->device, m_sampler, nullptr);
        pLogicalDevice->vkd.DestroyImageView(pLogicalDevice->device, m_view, nullptr);
        pLogicalDevice->vkd.DestroyImage(pLogicalDevice->device, m_image, nullptr);
        pLogicalDevice->vkd.FreeMemory(pLogicalDevice->device, m_memory, nullptr);
    }

    const std::vector<EffectParamDesc>& LutStage::paramDescs()
    {
        // A small step already changes the whole picture, so the mouse has to be finer than the range alone would make it
        constexpr double kDragSpeed = 0.0025;

        static const std::vector<EffectParamDesc> params = {
            {.key        = "lutFile",
             .label      = "LUT File (.cube/.png)",
             .type       = ParamType::FilePath,
             .defaultVal = 0.0,
             .minVal     = 0.0,
             .maxVal     = 0.0,
             .step       = 0.0,
             .category   = "Color Grading",
             .tooltip = "Path to a color lookup table file. Supports .cube (ReShade-compatible 3D LUT) and .png (tiled "
                        "2D strip). "
                        "Apply cinematic color grades, film emulation, or per-game color correction. "
                        "If empty or invalid, the effect acts as a pass-through (identity LUT)."},
            // The spec constants are in lut_output.h. FragmentSpecialization adds them for the shader that does the lookup.
            {.key        = "lutStrength",
             .label      = "Intensity",
             .type       = ParamType::Float,
             .defaultVal = 1.0,
             .minVal     = 0.0,
             .maxVal     = 1.0,
             .step       = 0.05,
             .dragSpeed  = kDragSpeed,
             .category   = "Color Grading",
             .tooltip = "How much of the LUT you see. 0 = the picture without it, 1 = the LUT as its author made it.",
             .specId  = 65522},
            {.key        = "lutColor",
             .label      = "Color Amount",
             .type       = ParamType::Float,
             .defaultVal = 1.0,
             .minVal     = 0.0,
             .maxVal     = 2.0,
             .step       = 0.05,
             .dragSpeed  = kDragSpeed,
             .category   = "Color Grading",
             .tooltip = "How strongly the LUT changes hue and saturation. 0 = only its brightness and contrast, 1 = as "
                        "made, above 1 = exaggerated.",
             .specId  = 65521},
            {.key        = "lutBrightness",
             .label      = "Brightness Amount",
             .type       = ParamType::Float,
             .defaultVal = 1.0,
             .minVal     = 0.0,
             .maxVal     = 2.0,
             .step       = 0.05,
             .dragSpeed  = kDragSpeed,
             .category   = "Color Grading",
             .tooltip =
                 "How strongly the LUT changes brightness and contrast. 0 = only its colors, 1 = as made, above 1 "
                 "= exaggerated. Lower it when a LUT crushes shadows or makes the game too dark.",
             .specId = 65520},
        };
        return params;
    }
} // namespace vkBasalt
