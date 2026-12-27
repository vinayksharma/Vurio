#pragma once

// CATCHUP-3: lens corrections. One geometry tool (trunk only, like
// Perspective): distortion, lateral colour fringes and lens vignetting,
// from numbers. The numbers are set by hand or come from a lens profile
// (adjustments/lens_profiles.hpp fills them in when the user asks); the
// tool never looks anything up. Formula in spec/pipeline/v1/rendering.md
// §6, pinned by test_lens_tool.cpp and the vectors lens/a, lens/b.
//
// The lens belongs to the photograph as it was taken, so everything is
// measured on the BASE (the picture before any crop or turn), found
// through the frame's base→canvas transform: with n a point of the base
// in 0..1 and W:H the base's shape,
//
//   u = (2·hx·(nx − ½), 2·hy·(ny − ½)),  hx = W/min(W,H), hy = H/min(W,H)
//
// so |u| = 1 at the middle of the long edge and the corner is at
// R = sqrt(hx² + hy²). On linear values:
//
//   1. Vignetting. A pixel at u is multiplied by
//        1 / max(0.1, 1 − v1·ρ² − v2·ρ⁴ − v3·ρ⁶),   ρ = |u|/R
//      (v1 `vignetting`, v2 `vignetting_r4`, v3 `vignetting_r6`):
//      positive brightens the corners.
//   2. Distortion. The corrected picture's point u is read from
//        x = k·u,  r = |x|,  x' = x·(1 + c·r + b·r² + a·r³)
//      (b `distortion`, a `distortion_r3`, c `distortion_r1`): negative b
//      straightens barrel distortion, positive pincushion.
//   3. Colour fringes. Green is read at x'; red at
//      x'·(1 + ca_red + ca_red_edge·|x'|²), blue likewise.
//   k is 1, or with `fill` the value in [0.5, 2] up to which x' of every
//   point on the base's border is inside the base and the radial map
//   still grows at the corner (1 + 2c·r + 3b·r² + 4a·r³ > 0 at r = k·R):
//   no empty edge appears and nothing the lens saw is thrown away. It is
//   looked for upward from 0.5 in steps of 1/64, then by bisection; 33
//   points on each side of the border are tried.
//
// One Lanczos-4 resampling (one per channel when there are fringes),
// the frame's edge repeated for the filter's reach; a place more than
// half a pixel outside the frame is black. The canvas keeps its size. Identity when
// the ten numbers are 0. Put the step first: after a crop it still
// corrects about the lens's centre, but what the crop removed cannot be
// read back.

#include "adjustments/tools/param_tool.hpp"

namespace MediaDedup::Adjustments
{
    class LensTool final : public ParamTool
    {
    public:
        static constexpr const char *kId = "lens";
        LensTool();
        bool isIdentity(const ToolState &state) const override;
        void apply(const ToolState &, Frame &io, const RenderContext &) const override;

        // x·(1 + c·r + b·r² + a·r³).
        static cv::Point2d distort(cv::Point2d x, double a, double b, double c);
        // The k of `fill` for a base of half extents hx, hy.
        static double fillScale(double hx, double hy, double a, double b, double c);
        // Values from a profile, held inside the tool's limits.
        nlohmann::json withinLimits(const nlohmann::json &params) const;
    };
}
