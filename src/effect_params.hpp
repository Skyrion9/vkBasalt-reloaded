#pragma once

#include "effect.hpp"

#include <functional>
#include <initializer_list>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace vkBasalt
{
    class Config;

    // How an effect turns its EffectParamDesc list into config values and specialization constants. Shared by every
    // native effect so the read, clamp and spec write rules are the same everywhere.

    // Value of p from the config, clamped to [minVal, maxVal]: Combo by option name, Int and Bool as int32 and Float
    // as float. A missing value, or a Combo value that is not one of its options, falls back to def, so a config
    // without the key runs what the UI shows as the default.
    double readParamValue(Config* pConfig, const EffectParamDesc& p, double def);

    // For every param with a spec constant: reads it (readParamValue), records it in paramValues, writes it into
    // specData at p.specOffset (float for Float, int32 otherwise) and appends its map entry. defaultFor, when set,
    // replaces p.defaultVal (NitCalibration uses display detected defaults).
    void loadSpecParams(
        Config* pConfig,
        const std::vector<EffectParamDesc>& params,
        void* specData,
        std::vector<VkSpecializationMapEntry>& mapEntries,
        std::unordered_map<std::string, double>& paramValues,
        const std::function<double(const EffectParamDesc&)>& defaultFor = nullptr);

    // When preset differs from the one recorded under appliedKey, writes the preset's values (presetValues, or each
    // param's default when it has none or presetValues is null) into the config for every param except skipKeys,
    // then records preset under appliedKey. Later per key edits survive until the preset changes again.
    void applyPresetBaseline(
        Config* pConfig,
        const std::vector<EffectParamDesc>& params,
        const std::unordered_map<std::string, double>* presetValues,
        const std::string& preset,
        const std::string& appliedKey,
        std::initializer_list<std::string_view> skipKeys);
} // namespace vkBasalt
