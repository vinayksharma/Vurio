#pragma once

// CATCHUP-1 / CAP-1d "local tone": Shadows & Highlights and Texture.
// ParamTools on encoded values; the formulas are in the class comments
// and in spec/pipeline/v1/rendering.md §6, pinned by test_local_tone.cpp
// and the render vectors. Lengths are fractions of the frame's shorter
// side, so the result is the same at every working size.

#include "adjustments/tools/param_tool.hpp"

namespace MediaDedup::Adjustments
{
    // Shadows, highlights, whites and blacks.
    //
    // Shadows and highlights are LOCAL: how much a pixel is lifted or held
    // back is decided by the brightness of its surroundings, not its own,
    // so the detail inside a shadow or a bright sky keeps its contrast.
    // With v the pixel's encoded values and L its encoded luma:
    //
    //   B  = the guided filter of L against itself (He et al.), box radius
    //        `radius` of the short side, eps 0.01: L smoothed, edges kept
    //   b  = clip01(B)
    //   wS = 1 − smoothstep(0, 0.6, b)      wH = smoothstep(0.4, 1, b)
    //   v1 = v · 2^(1.25·shadows·wS + 0.75·highlights·wH)
    //
    // A gain, so black stays black and a value above white comes back
    // under it when the highlights are held back. Whites and blacks then
    // move the two ends, each pixel by its own brightness,
    // l = clip01(luma of v1):
    //
    //   out = v1 · (1 + 0.25·whites·l²) + 0.12·blacks·(1 − l)³
    //
    // Nothing is clipped. Identity when the four amounts are 0, whatever
    // the radius.
    class LocalToneTool final : public ParamTool
    {
    public:
        static constexpr const char *kId = "local_tone";
        LocalToneTool();
        bool isIdentity(const ToolState &state) const override;
        void apply(const ToolState &, Frame &io, const RenderContext &) const override;
        // The base B for a luma plane (CV_32FC1), box radius in pixels.
        static cv::Mat base(const cv::Mat &luma, int radius_px);
    };

    // Texture: the detail between the finest (noise, the sharpen tool's)
    // and the coarse (clarity's). With L the encoded luma and
    // s = max(0.8, radius of the short side in pixels):
    //
    //   d   = blur(L, s/4) − blur(L, s)        a band of detail
    //   d'  = d / (1 + |d|/0.1)                strong edges count for less
    //   out = in + g·d'   on every channel,  g = 1.5·amount when amount > 0,
    //                                        else amount
    //
    // A blur narrower than 0.3 px is no blur. Negative amount smooths
    // (skin); −1 takes the band out. Identity when amount is 0.
    class TextureTool final : public ParamTool
    {
    public:
        static constexpr const char *kId = "texture";
        TextureTool();
        bool isIdentity(const ToolState &state) const override;
        void apply(const ToolState &, Frame &io, const RenderContext &) const override;
    };
}
