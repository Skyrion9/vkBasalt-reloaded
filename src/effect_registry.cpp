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
                const std::string& name)>;

            Creator creator;
            bool requiresStorageBit; // effect writes into an image that must carry VK_IMAGE_USAGE_STORAGE_BIT
            bool supportsInPlace;    // effect may read and write the same image buffer (needs no second fake slice)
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
                     const std::string&) { return std::make_shared<FxaaEffect>(dev, uf, ext, in, out, cfg, cs); },
              .requiresStorageBit = false}},
            {"cas",
             {.creator = [](LogicalDevice* dev,
                            VkFormat uf,
                            VkFormat /*sf*/,
                            VkExtent2D ext,
                            const std::vector<VkImage>& in,
                            const std::vector<VkImage>& out,
                            Config* cfg,
                            VkColorSpaceKHR cs,
                            const std::string&) { return std::make_shared<CasEffect>(dev, uf, ext, in, out, cfg, cs); },
              .requiresStorageBit = false}},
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
                     const std::string&) { return std::make_shared<DebandEffect>(dev, uf, ext, in, out, cfg, cs); },
              .requiresStorageBit = false}},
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
                     const std::string&) { return std::make_shared<SmaaEffect>(dev, uf, ext, in, out, cfg, cs); },
              .requiresStorageBit = false}},
            {"lut",
             {.creator = [](LogicalDevice* dev,
                            VkFormat uf,
                            VkFormat /*sf*/,
                            VkExtent2D ext,
                            const std::vector<VkImage>& in,
                            const std::vector<VkImage>& out,
                            Config* cfg,
                            VkColorSpaceKHR cs,
                            const std::string&) { return std::make_shared<LutEffect>(dev, uf, ext, in, out, cfg, cs); },
              .requiresStorageBit = false}},
            {"dls",
             {.creator = [](LogicalDevice* dev,
                            VkFormat uf,
                            VkFormat /*sf*/,
                            VkExtent2D ext,
                            const std::vector<VkImage>& in,
                            const std::vector<VkImage>& out,
                            Config* cfg,
                            VkColorSpaceKHR cs,
                            const std::string&) { return std::make_shared<DlsEffect>(dev, uf, ext, in, out, cfg, cs); },
              .requiresStorageBit = false}},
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
                     const std::string&) { return std::make_shared<ClarityEffect>(dev, uf, ext, in, out, cfg, cs); },
              .requiresStorageBit = false}},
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
                     const std::string&) {
                      return std::make_shared<ClarityRcasEffect>(dev, uf, ext, in, out, cfg, cs);
                  },
              .requiresStorageBit = false}},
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
                     const std::string&) {
                      return std::make_shared<CrystalClearEffect>(dev, uf, ext, in, out, cfg, cs);
                  },
              .requiresStorageBit = false}},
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
                        const std::string&) { return std::make_shared<Cmaa2Effect>(dev, uf, ext, in, out, cfg, cs); },
                 .requiresStorageBit = true, // needs STORAGE_BIT on the image it writes
                 .supportsInPlace    = true  // its deferred apply pass writes back into the image it sampled
             }},
        };

    } // namespace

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

    std::shared_ptr<Effect> createBuiltinEffect(
        const std::string& name,
        LogicalDevice* pLogicalDevice,
        VkFormat unormFormat,
        VkFormat srgbFormat,
        VkExtent2D imageExtent,
        const std::vector<VkImage>& firstImages,
        const std::vector<VkImage>& secondImages,
        Config* pConfig,
        VkColorSpaceKHR colorSpace)
    {
        auto it = builtinEffects.find(name);
        if (it == builtinEffects.end()) return nullptr;
        return it->second.creator(
            pLogicalDevice, unormFormat, srgbFormat, imageExtent, firstImages, secondImages, pConfig, colorSpace, name);
    }
} // namespace vkBasalt
