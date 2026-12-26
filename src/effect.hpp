#ifndef EFFECT_HPP_INCLUDED
#define EFFECT_HPP_INCLUDED
#include <vector>
#include <fstream>
#include <string>
#include <iostream>
#include <unordered_map>

#include "vulkan_include.hpp"

namespace vkBasalt
{
    class HdrOutput; // Forward declaration to satisfy RTTI free polymorphic access
    enum class ParamType { Float, Int, Bool, Combo, FilePath };

    struct EffectParamDesc
    {
        std::string key;
        std::string label;
        ParamType type;
        double defaultVal{};
        double minVal{};
        double maxVal{};
        double step{};
        double dragSpeed{}; // Float only: change per pixel of mouse movement, 0 = from the range
        std::vector<std::string> comboOptions;
        std::string category;     // optional, empty auto-detects.
        std::string tooltip = ""; // optional, empty auto-generates, shown on hover.
        std::string parentKey;    // if not empty, used to hide this param when the parent toggle is off
        bool snapToStep   = false; // Float only: just the values minVal + n * step are valid
        int32_t specId    = -1;
        size_t specOffset = 0;
        size_t specSize   = 0;
    };

    class Effect
    {
    public:
        virtual void applyEffect(uint32_t imageIndex, VkCommandBuffer commandBuffer) = 0;
        // Called every frame before the command buffer for imageIndex is submitted. Per frame GPU data must be
        // written to imageIndex's own copy: earlier frames for other images may still be in flight.
        virtual void updateEffect(uint32_t imageIndex) {}
        virtual void useDepthImage(VkImageView depthImageView) {};

        virtual void setChainPosition(bool isFirst, bool isLast)
        {
            isFirstInChain = isFirst;
            isLastInChain  = isLast;
        }

        // Effects that support in place modification return true. The chain manager will pass the same image as both input and output.
        // This eliminates the need for a separate output buffer and fullscreen copy.
        virtual bool supportsInPlace() const { return false; }

        void setInPlace(bool inPlace) { m_isInPlace = inPlace; }
        bool isInPlace() const { return m_isInPlace; }

        // True when the effect was created with its FP16 shader variant (see pickFp16Shader).
        bool usesFp16() const { return m_usesFp16; }

        // True when applyEffect, as the first effect, leaves its input image in PRESENT_SRC again like the game handed it over.
        virtual bool restoresInputLayout() const { return false; }

        virtual ~Effect() = default;

        // Functions for UI related Read/Updating of params.
        virtual std::string getName() const { return "unknown"; }

        virtual const std::vector<EffectParamDesc>& getParamDescs() const
        {
            static const std::vector<EffectParamDesc> empty;
            return empty;
        }

        // Called every frame before imageIndex is submitted; reads back that image's completed GPU results.
        virtual void updateHdrMetadata(VkSwapchainKHR swapchain, uint32_t imageIndex) {}
        // Set when this effect writes the HDR output
        virtual const HdrOutput* getHdrOutput() const { return nullptr; }
        // The effects whose work this one does in its own shader (ClarityStage, LutStage), so they have no entry of their own in the
        // chain. In the order they run, null after the last one.
        virtual Effect* getMergedEffect(size_t /*index*/) const { return nullptr; }

        // Gets current live value of a parameter by key.
        virtual double getParam(const std::string& key) const
        {
            auto it = m_paramValues.find(key);
            return (it != m_paramValues.end()) ? it->second : 0.0;
        }

        // Returns the maximum quality level at which a parameter is active. If current quality level > returned value, the param is disabled in UI. Default 4 = always active (iGPU minimum). Effects override as needed.
        virtual int minQualityForParam(const std::string& /*key*/) const { return 4; }

        // Key of the param that picks a preset, empty when the effect has none
        virtual std::string getPresetKey() const { return ""; }
        // Values of a preset. Params it does not name have their default, null = all of them.
        virtual const std::unordered_map<std::string, double>* getPresetValues(const std::string& /*preset*/) const
        {
            return nullptr;
        }

        virtual bool setParam(const std::string& key, double value)
        {
            auto it = m_paramValues.find(key);
            if (it == m_paramValues.end()) return false;
            if (it->second == value) return false;
            it->second = value;
            return true;
        }

    protected:
        bool isFirstInChain = false;
        bool isLastInChain  = false;
        bool m_isInPlace    = false;
        bool m_usesFp16     = false;

        std::unordered_map<std::string, double> m_paramValues;

    private:
    };
} // namespace vkBasalt

#endif // EFFECT_HPP_INCLUDED
