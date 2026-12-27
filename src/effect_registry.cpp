#include "effect_registry.hpp"

#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "effect.hpp"
#include "effect_cas.hpp"
#include "effect_clarity.hpp"
#include "effect_clarityrcas.hpp"
#include "effect_cmaa2.hpp"
#include "effect_crystalclear.hpp"
#include "effect_deband.hpp"
#include "effect_dls.hpp"
#include "effect_fxaa.hpp"
#include "effect_lut.hpp"
#include "effect_smaa.hpp"
#include "output_stages.hpp"

namespace vkBasalt
{
    namespace
    {
        // Effect Factory metadata
        struct EffectFactoryInfo
        {
            using Creator = std::function<std::shared_ptr<Effect>(
                LogicalDevice* pLogicalDevice,
                VkFormat unormFormat,
                VkFormat srgbFormat,
                VkExtent2D imageExtent,
                const std::vector<VkImage>& firstImages,
                const std::vector<VkImage>& secondImages,
                Config* pConfig,
                VkColorSpaceKHR colorSpace,
                const OutputStages& stages)>;

            Creator creator;
            bool requiresStorageBit; // effect writes into an image that must carry VK_IMAGE_USAGE_STORAGE_BIT
            bool supportsInPlace;    // effect may read and write the same image buffer (needs no second fake slice)
            bool supportsHdrOutput;  // effect has VKB_HDR_OUTPUT shader variants and accepts an HdrOutput
            bool supportsLutOutput;  // effect has VKB_LUT_OUTPUT shader variants and accepts a LutStage
            bool supportsClarityOutput; // effect has VKB_CLARITY_OUTPUT shader variants and accepts a ClarityStage
        };

        const std::unordered_map<std::string, EffectFactoryInfo> builtinEffects = {
            {"fxaa",
             {.creator =
                  [](LogicalDevice* dev,
                     VkFormat uf,
                     VkFormat /*sf*/,
                     VkExtent2D ext,
                     const std::vector<VkImage>& in,
                     const std::vector<VkImage>& out,
                     Config* cfg,
                     VkColorSpaceKHR cs,
                     const OutputStages& stages) {
                      return std::make_shared<FxaaEffect>(dev, uf, ext, in, out, cfg, cs, stages);
                  },
              .requiresStorageBit    = false,
              .supportsHdrOutput     = true,
              .supportsLutOutput     = true,
              .supportsClarityOutput = true}},
            {"cas",
             {.creator =
                  [](LogicalDevice* dev,
                     VkFormat uf,
                     VkFormat /*sf*/,
                     VkExtent2D ext,
                     const std::vector<VkImage>& in,
                     const std::vector<VkImage>& out,
                     Config* cfg,
                     VkColorSpaceKHR cs,
                     const OutputStages& stages) {
                      return std::make_shared<CasEffect>(dev, uf, ext, in, out, cfg, cs, stages);
                  },
              .requiresStorageBit    = false,
              .supportsHdrOutput     = true,
              .supportsLutOutput     = true,
              .supportsClarityOutput = true}},
            {"deband",
             {.creator =
                  [](LogicalDevice* dev,
                     VkFormat uf,
                     VkFormat /*sf*/,
                     VkExtent2D ext,
                     const std::vector<VkImage>& in,
                     const std::vector<VkImage>& out,
                     Config* cfg,
                     VkColorSpaceKHR cs,
                     const OutputStages& stages) {
                      return std::make_shared<DebandEffect>(dev, uf, ext, in, out, cfg, cs, stages);
                  },
              .requiresStorageBit = false,
              .supportsHdrOutput  = true,
              .supportsLutOutput  = true}},
            {"smaa",
             {.creator =
                  [](LogicalDevice* dev,
                     VkFormat uf,
                     VkFormat /*sf*/,
                     VkExtent2D ext,
                     const std::vector<VkImage>& in,
                     const std::vector<VkImage>& out,
                     Config* cfg,
                     VkColorSpaceKHR cs,
                     const OutputStages& stages) {
                      return std::make_shared<SmaaEffect>(dev, uf, ext, in, out, cfg, cs, stages);
                  },
              .requiresStorageBit    = false,
              .supportsHdrOutput     = true,
              .supportsLutOutput     = true,
              .supportsClarityOutput = true}},
            {"lut",
             {.creator =
                  [](LogicalDevice* dev,
                     VkFormat uf,
                     VkFormat /*sf*/,
                     VkExtent2D ext,
                     const std::vector<VkImage>& in,
                     const std::vector<VkImage>& out,
                     Config* cfg,
                     VkColorSpaceKHR cs,
                     const OutputStages& stages) {
                      return std::make_shared<LutEffect>(dev, uf, ext, in, out, cfg, cs, stages);
                  },
              .requiresStorageBit = false,
              .supportsHdrOutput  = true}},
            {"dls",
             {.creator =
                  [](LogicalDevice* dev,
                     VkFormat uf,
                     VkFormat /*sf*/,
                     VkExtent2D ext,
                     const std::vector<VkImage>& in,
                     const std::vector<VkImage>& out,
                     Config* cfg,
                     VkColorSpaceKHR cs,
                     const OutputStages& stages) {
                      return std::make_shared<DlsEffect>(dev, uf, ext, in, out, cfg, cs, stages);
                  },
              .requiresStorageBit    = false,
              .supportsHdrOutput     = true,
              .supportsLutOutput     = true,
              .supportsClarityOutput = true}},
            {"clarity",
             {.creator =
                  [](LogicalDevice* dev,
                     VkFormat uf,
                     VkFormat /*sf*/,
                     VkExtent2D ext,
                     const std::vector<VkImage>& in,
                     const std::vector<VkImage>& out,
                     Config* cfg,
                     VkColorSpaceKHR cs,
                     const OutputStages& stages) {
                      return std::make_shared<ClarityEffect>(dev, uf, ext, in, out, cfg, cs, stages);
                  },
              .requiresStorageBit = false,
              .supportsHdrOutput  = true,
              .supportsLutOutput  = true}},
            {"clarityrcas",
             {.creator =
                  [](LogicalDevice* dev,
                     VkFormat uf,
                     VkFormat /*sf*/,
                     VkExtent2D ext,
                     const std::vector<VkImage>& in,
                     const std::vector<VkImage>& out,
                     Config* cfg,
                     VkColorSpaceKHR cs,
                     const OutputStages& stages) {
                      return std::make_shared<ClarityRcasEffect>(dev, uf, ext, in, out, cfg, cs, stages);
                  },
              .requiresStorageBit = false,
              .supportsHdrOutput  = true,
              .supportsLutOutput  = true}},
            {"crystalclear",
             {.creator =
                  [](LogicalDevice* dev,
                     VkFormat uf,
                     VkFormat /*sf*/,
                     VkExtent2D ext,
                     const std::vector<VkImage>& in,
                     const std::vector<VkImage>& out,
                     Config* cfg,
                     VkColorSpaceKHR cs,
                     const OutputStages& stages) {
                      return std::make_shared<CrystalClearEffect>(dev, uf, ext, in, out, cfg, cs, stages);
                  },
              .requiresStorageBit = false,
              .supportsHdrOutput  = true,
              .supportsLutOutput  = true}},
            {"cmaa2",
             {
                 .creator =
                     [](LogicalDevice* dev,
                        VkFormat uf,
                        VkFormat sf,
                        VkExtent2D ext,
                        const std::vector<VkImage>& in,
                        const std::vector<VkImage>& out,
                        Config* cfg,
                        VkColorSpaceKHR cs,
                        const OutputStages& /*stages*/) {
                         return std::make_shared<Cmaa2Effect>(dev, uf, ext, in, out, cfg, cs);
                     },
                 .requiresStorageBit = true, // needs STORAGE_BIT on the image it writes
                 .supportsInPlace    = true  // its deferred apply pass writes back into the image it sampled
             }},
        };

    } // namespace

    bool isBuiltinEffect(const std::string& effectName)
    {
        return builtinEffects.contains(effectName);
    }

    bool effectRequiresStorageBit(const std::string& name)
    {
        auto it = builtinEffects.find(name);
        return (it != builtinEffects.end()) ? it->second.requiresStorageBit : false;
    }

    bool effectSupportsInPlace(const std::string& name)
    {
        auto it = builtinEffects.find(name);
        return (it != builtinEffects.end()) ? it->second.supportsInPlace : false;
    }

    bool effectSupportsHdrOutput(const std::string& name)
    {
        auto it = builtinEffects.find(name);
        return (it != builtinEffects.end()) ? it->second.supportsHdrOutput : false;
    }

    bool effectSupportsLutOutput(const std::string& name)
    {
        auto it = builtinEffects.find(name);
        return (it != builtinEffects.end()) ? it->second.supportsLutOutput : false;
    }

    bool effectSupportsClarityOutput(const std::string& name)
    {
        auto it = builtinEffects.find(name);
        return (it != builtinEffects.end()) ? it->second.supportsClarityOutput : false;
    }

    std::shared_ptr<Effect> createBuiltinEffect(
        const std::string& name,
        LogicalDevice* pLogicalDevice,
        VkFormat unormFormat,
        VkFormat srgbFormat,
        VkExtent2D imageExtent,
        const std::vector<VkImage>& firstImages,
        const std::vector<VkImage>& secondImages,
        Config* pConfig,
        VkColorSpaceKHR colorSpace,
        const OutputStages& stages)
    {
        auto it = builtinEffects.find(name);
        if (it == builtinEffects.end()) return nullptr;
        return it->second.creator(
            pLogicalDevice, unormFormat, srgbFormat, imageExtent, firstImages, secondImages, pConfig, colorSpace,
            stages);
    }
} // namespace vkBasalt
