#include "adjustments/tool_registry.hpp"
#include "adjustments/tools/crop_tool.hpp"
#include "adjustments/tools/detail_tools.hpp"
#include "adjustments/tools/lens_tool.hpp"
#include "adjustments/tools/local_tone_tools.hpp"
#include "adjustments/tools/perspective_tool.hpp"
#include "adjustments/tools/layer_tools.hpp"
#include "adjustments/tools/look_tools.hpp"
#include "adjustments/tools/rotate_tool.hpp"
#include "adjustments/tools/tone_tools.hpp"

namespace MediaDedup::Adjustments
{
    const ToolRegistry &ToolRegistry::instance()
    {
        static const ToolRegistry registry;
        return registry;
    }

    ToolRegistry::ToolRegistry()
    {
        // Catalogue order: geometry, then the layer tools, then raster.
        owned_.push_back(std::make_unique<RotateTool>());
        owned_.push_back(std::make_unique<CropTool>());
        owned_.push_back(std::make_unique<PerspectiveTool>()); // CHAIN-7f
        owned_.push_back(std::make_unique<ExposureTool>());
        owned_.push_back(std::make_unique<BrightContrastTool>());
        owned_.push_back(std::make_unique<WhiteBalanceTool>());
        owned_.push_back(std::make_unique<SaturationTool>());
        owned_.push_back(std::make_unique<HueTool>());
        owned_.push_back(std::make_unique<MonochromeTool>());
        owned_.push_back(std::make_unique<ColorFilterTool>());
        owned_.push_back(std::make_unique<GammaTool>());
        owned_.push_back(std::make_unique<VignetteTool>());
        // CHAIN-7a
        owned_.push_back(std::make_unique<LevelsTool>());
        owned_.push_back(std::make_unique<CurvesTool>());
        owned_.push_back(std::make_unique<HslTool>());
        owned_.push_back(std::make_unique<GrainTool>());
        owned_.push_back(std::make_unique<SharpenTool>());
        owned_.push_back(std::make_unique<DenoiseTool>());
        owned_.push_back(std::make_unique<ClarityTool>());
        owned_.push_back(std::make_unique<DehazeTool>());
        // LOOK-1/2
        owned_.push_back(std::make_unique<BlurTool>());
        owned_.push_back(std::make_unique<LumaKeyTool>());
        owned_.push_back(std::make_unique<ChannelMixerTool>());
        owned_.push_back(std::make_unique<ColorGradeTool>());
        // CATCHUP-1 (CAP-1d local tone)
        owned_.push_back(std::make_unique<LocalToneTool>());
        owned_.push_back(std::make_unique<TextureTool>());
        // CATCHUP-7
        owned_.push_back(std::make_unique<LutTool>());
        // CATCHUP-3
        owned_.push_back(std::make_unique<LensTool>());
        for (const auto &t : owned_)
            order_.push_back(t.get());
    }

    const AdjustmentTool *ToolRegistry::find(const std::string &id) const
    {
        for (const AdjustmentTool *t : order_)
            if (t->id() == id)
                return t;
        return nullptr;
    }

    std::vector<ToolDescriptor> ToolRegistry::descriptors() const
    {
        std::vector<ToolDescriptor> out;
        for (const AdjustmentTool *t : order_)
            out.push_back(t->descriptor());
        return out;
    }
}
