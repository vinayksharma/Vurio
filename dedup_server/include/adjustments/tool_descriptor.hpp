#pragma once

// ADJ-1 / CHAIN-1 (docs/todo_tool_chain.md §5.6): what a tool tells the UI
// about itself. The server is the single owner of parameter limits and
// defaults; the client builds its controls from this and never hard-codes a
// range. The category decides how the engine composes the tool and where a
// node may be placed (§3.2).

#include <string>
#include <utility>
#include <vector>

namespace MediaDedup::Adjustments
{
    struct ParamSpec
    {
        enum class Kind
        {
            Number,  // double within [min, max], stepped by `step` (0 = free)
            Integer, // integer within [min, max]
            Enum,    // one of `options`
            Bool,    // true/false; `def` != 0 means true
            Text,    // free text (prompt masks); `default_option` is the default
            // CHAIN-7: array-valued kinds. The value is JSON; `default_json`
            // holds the default and the limits live in the kind:
            Curve,   // [[x, y], …], 2..16 points, x strictly increasing in [0,1], y in [0,1]
            Strokes  // [{r, e, p: [[x, y], …]}, …], ≤ 200 strokes in base space (brush mask)
        };

        std::string id;    // "angle"
        std::string label; // "Straighten"
        Kind kind = Kind::Number;
        double min = 0;
        double max = 0;
        double step = 0;
        double def = 0;                   // Number/Integer/Bool default
        std::string default_option;       // Enum/Text default
        std::vector<std::string> options; // Enum choices
        std::string default_json;         // Curve/Strokes default, serialised
        // CHAIN-7: params sharing a group are shown one group at a time
        // behind a chip row (HSL's bands, Curves' channels); empty = none.
        std::string group;
        // An Enum whose options are shortcuts for values of OTHER params
        // (Monochrome's filters → its red/green/blue weights). Picking an
        // option with a preset sets those params; editing any param a preset
        // names selects `custom_option`. The client keeps the two in step,
        // so the controls always show the values the engine applies.
        std::vector<std::pair<std::string, std::vector<std::pair<std::string, double>>>> presets;
        std::string custom_option; // "" = none
        // A Number whose slider track is drawn as a gradient through these
        // "#RRGGBB" stops, left to right — what moving the slider does to
        // the picture (Color Mixer: a band's hue range, grey → the band's
        // colour, its dark → light). Empty = the plain track.
        std::vector<std::string> track_colors;

        static constexpr int kCurveMaxPoints = 16;
        static constexpr int kStrokesMax = 200;
        static constexpr int kStrokePointsMax = 2000;

        static const char *kindName(Kind k)
        {
            switch (k)
            {
            case Kind::Number: return "number";
            case Kind::Integer: return "integer";
            case Kind::Enum: return "enum";
            case Kind::Bool: return "bool";
            case Kind::Text: return "text";
            case Kind::Curve: return "curve";
            case Kind::Strokes: return "strokes";
            }
            return "number";
        }
    };

    enum class ToolCategory
    {
        Geometry, // changes the canvas; trunk only
        Raster,   // rewrites pixels, keeps the canvas; optional mix
        Layer,    // derived image blended onto its input
        Mask,     // coverage, lane mask slot only
        Split     // structural
    };

    inline const char *categoryName(ToolCategory c)
    {
        switch (c)
        {
        case ToolCategory::Geometry: return "geometry";
        case ToolCategory::Raster: return "raster";
        case ToolCategory::Layer: return "layer";
        case ToolCategory::Mask: return "mask";
        case ToolCategory::Split: return "split";
        }
        return "layer";
    }

    // PIPE-COMPILE-1 §4: what a tool's numbers are. Encoded: sRGB-encoded
    // values (what the tool was written for). Linear: linear light.
    // Either: the tool moves pixels and does not care (geometry).
    enum class ToolDomain
    {
        Encoded,
        Linear,
        Either
    };

    struct ToolDescriptor
    {
        std::string id;    // "rotate", "crop"
        std::string label; // "Rotate", "Crop"
        int version = 1;   // the params version this build writes
        ToolCategory category = ToolCategory::Layer;
        std::string icon;                   // SF Symbol name
        bool lane_allowed = true;           // false for geometry
        bool resolution_dependent = false;  // wants RenderContext::pixel_scale
        // PIPE-OPT-1: an output pixel depends on that input pixel and the
        // params alone: not on its position, its neighbours, the frame's
        // size or anything measured over the picture. The engine runs a
        // row of such nodes as one pass, strip by strip, on every core.
        bool pointwise = false;
        // PIPE-COMPILE-1 §4. The engine hands the tool a frame in this
        // domain. `clips_input`: the tool reads 0..1 only, so what an
        // earlier step pushed outside is white or black to it. No tool
        // clips its output: the chain clips once, at its end.
        ToolDomain domain = ToolDomain::Encoded;
        bool clips_input = false;
        std::string summary;                // chain-row template, e.g. "{angle:+.1f}°"
        bool active_at_defaults = false;    // true when the defaults already change pixels (Monochrome)
        // Non-empty: the tool can set its params from a point picked on the
        // image (AdjustmentTool::pick); the text says what to click on
        // ("Click something that should be neutral grey").
        std::string pick_hint;
        // How the eyedropper is used. False: one click sets params (the
        // values `pick` returns are the new values — White Balance). True:
        // press and drag — `pick` returns a WEIGHT per param for the colour
        // pressed on, and while the button is held the client moves those
        // params together in that ratio, within the param group on show
        // (Color Mixer's targeted adjustment).
        bool pick_drag = false;
        std::vector<ParamSpec> params;
    };
}
