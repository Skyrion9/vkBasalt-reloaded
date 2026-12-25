#include "effect_params.hpp"

#include "config.hpp"
#include "logger.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>

namespace vkBasalt
{
    double readParamValue(Config* pConfig, const EffectParamDesc& p, double def)
    {
        double val = def;
        if (p.type == ParamType::Combo) {
            const auto strVal = pConfig->getOption<std::string>(p.key, "");
            int idx           = static_cast<int>(def);
            for (size_t ci = 0; ci < p.comboOptions.size(); ci++) {
                if (p.comboOptions[ci] == strVal) {
                    idx = static_cast<int>(ci);
                    break;
                }
            }
            val = static_cast<double>(idx);
        } else if (p.type == ParamType::Float) {
            val = static_cast<double>(pConfig->getOption<float>(p.key, static_cast<float>(def)));
            if (p.snapToStep) val = p.minVal + std::round((val - p.minVal) / p.step) * p.step;
        } else {
            val = static_cast<double>(pConfig->getOption<int32_t>(p.key, static_cast<int32_t>(def)));
        }
        return std::clamp(val, p.minVal, p.maxVal);
    }

    double
    legacyPixelOffset(Config* pConfig, const std::string& radiusKey, const std::string& offsetKey, float defaultRadius)
    {
        const float radius = pConfig->getOption<float>(radiusKey, defaultRadius);
        const float offset = pConfig->getOption<float>(offsetKey, 1.5f);
        return std::floor(1.5f * radius * offset) + 0.5f;
    }

    void loadSpecParams(
        Config* pConfig,
        const std::vector<EffectParamDesc>& params,
        void* specData,
        std::vector<VkSpecializationMapEntry>& mapEntries,
        std::unordered_map<std::string, double>& paramValues,
        const std::function<double(const EffectParamDesc&)>& defaultFor)
    {
        auto* bytes = static_cast<uint8_t*>(specData);
        for (const auto& p : params) {
            if (p.specId < 0) continue;

            const double val   = readParamValue(pConfig, p, defaultFor ? defaultFor(p) : p.defaultVal);
            paramValues[p.key] = val;

            if (p.type == ParamType::Float) {
                const auto f = static_cast<float>(val);
                std::memcpy(bytes + p.specOffset, &f, sizeof(float));
            } else {
                const auto i = static_cast<int32_t>(val);
                std::memcpy(bytes + p.specOffset, &i, sizeof(int32_t));
            }

            mapEntries.push_back(
                {.constantID = static_cast<uint32_t>(p.specId),
                 .offset     = static_cast<uint32_t>(p.specOffset),
                 .size       = p.specSize});
        }
    }

    bool differsFromPreset(const Effect& effect)
    {
        const std::string presetKey = effect.getPresetKey();
        const auto& params          = effect.getParamDescs();
        const auto presetParam      = std::ranges::find(params, presetKey, &EffectParamDesc::key);
        if (presetKey.empty() || presetParam == params.end()) return false;
        const auto index = static_cast<size_t>(effect.getParam(presetKey));
        if (index >= presetParam->comboOptions.size()) return false;
        const auto* values = effect.getPresetValues(presetParam->comboOptions[index]);

        return std::ranges::any_of(params, [&](const EffectParamDesc& p) {
            // Without a constant it is not part of the presets
            if (p.specId < 0 || p.key == presetKey) return false;
            double expected = p.defaultVal;
            if (values) {
                if (const auto it = values->find(p.key); it != values->end())
                    expected = std::clamp(it->second, p.minVal, p.maxVal);
            }
            return std::abs(effect.getParam(p.key) - expected) > 1e-4; // the config stores six digits
        });
    }

    void applyPresetBaseline(
        Config* pConfig,
        const std::vector<EffectParamDesc>& params,
        const std::unordered_map<std::string, double>* presetValues,
        const std::string& preset,
        const std::string& appliedKey,
        const std::vector<std::string_view>& skipKeys)
    {
        if (preset == pConfig->getOption<std::string>(appliedKey, "")) return;
        Logger::debug("Applying preset baseline " + preset + " (" + appliedKey + ")");

        for (const auto& p : params) {
            if (std::ranges::find(skipKeys, std::string_view(p.key)) != skipKeys.end()) continue;

            double val = p.defaultVal;
            if (presetValues) {
                auto it = presetValues->find(p.key);
                if (it != presetValues->end()) val = std::clamp(it->second, p.minVal, p.maxVal);
            }

            if (p.type == ParamType::Combo) {
                if (!p.comboOptions.empty()) {
                    const size_t idx = std::min(static_cast<size_t>(val), p.comboOptions.size() - 1);
                    pConfig->setOption(p.key, p.comboOptions[idx]);
                }
            } else if (p.type == ParamType::Int || p.type == ParamType::Bool) {
                pConfig->setOption(p.key, std::to_string(static_cast<int32_t>(val)));
            } else {
                std::string s = std::to_string(val);
                std::ranges::replace(s, ',', '.');
                pConfig->setOption(p.key, s);
            }
        }
        pConfig->setOption(appliedKey, preset);
    }
} // namespace vkBasalt
