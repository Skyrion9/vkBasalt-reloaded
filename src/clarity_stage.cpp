#include "clarity_stage.hpp"

#include <string>
#include <vector>

#include "effect_clarity.hpp"
#include "effect_params.hpp"
#include "shader_sources.hpp"

namespace vkBasalt
{
    ClarityStage::ClarityStage(LogicalDevice* pLogicalDevice, Config* pConfig, const std::string& host)
    {
        for (const EffectParamDesc& p : getParamDescs())
            m_paramValues[p.key] = readParamValue(pConfig, p, ClarityEffect::paramDefault(pConfig, p));

        // One shader for both, so FP16 only when neither of them is set to FP32
        m_usesFp16 = wantsFp16(pLogicalDevice, pConfig, getName())
                     && (!effectHasFp16Variant(host) || wantsFp16(pLogicalDevice, pConfig, host));
    }

    const std::vector<EffectParamDesc>& ClarityStage::getParamDescs() const
    {
        return ClarityEffect::paramDescs();
    }
} // namespace vkBasalt
