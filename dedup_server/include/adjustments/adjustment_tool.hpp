#pragma once

// ADJ-1 / CHAIN-1 (docs/todo_tool_chain.md §5.2): the interface every
// adjustment tool implements. A tool is a self-contained unit: it owns its
// parameters and limits (descriptor), its JSON params (parse/serialize),
// its validation, and its application to a frame — ONE pixel implementation,
// in the server's engine, used for thumbnails, viewer renders, live preview
// frames and exports alike. Blend, strength, forks and merges are the
// engine's business (RenderPlan), never a tool's. The application never
// names a concrete tool outside the registry.

#include "adjustments/compiled_ops.hpp"
#include "adjustments/adjustment_geometry.hpp"
#include "adjustments/frame.hpp"
#include "adjustments/tool_descriptor.hpp"
#include <memory>
#include <nlohmann/json.hpp>
#include <string>
#include <utility>
#include <vector>

namespace MediaDedup::Adjustments
{
    // A tool's parameter values for one node. Each tool defines its own
    // concrete state; the plan holds them behind this base.
    class ToolState
    {
    public:
        virtual ~ToolState() = default;
        virtual std::unique_ptr<ToolState> clone() const = 0;
    };

    class AdjustmentTool
    {
    public:
        virtual ~AdjustmentTool() = default;

        // Stable id, also the node's "tool" value in the document.
        const std::string &id() const { return descriptor().id; }
        ToolCategory category() const { return descriptor().category; }

        // Parameters, limits and defaults — handed to the UI verbatim.
        virtual const ToolDescriptor &descriptor() const = 0;

        // A fresh identity state (every parameter at its default).
        virtual std::unique_ptr<ToolState> defaultState() const = 0;

        // Parse this tool's params object. Returns null and sets `error`
        // when the params are malformed or their version is newer than this
        // build understands. Values outside the limits are an error, not
        // clamped: a document is either valid or it is refused.
        virtual std::unique_ptr<ToolState> parse(const nlohmann::json &params, std::string &error) const = 0;

        // This tool's params for `state` (includes "version").
        virtual nlohmann::json serialize(const ToolState &state) const = 0;

        // True when applying `state` changes nothing.
        virtual bool isIdentity(const ToolState &state) const = 0;

        // Semantic validation against the image the node receives (`input`
        // is the canvas after the nodes before it). Limits are checked in
        // parse(); this is for rules that need the image.
        virtual bool validate(const ToolState &state, Size input, std::string &error) const = 0;

        // Apply `state` to `io` in place. Geometry tools replace the pixels
        // with a new canvas; everything else keeps the canvas. The engine
        // never calls this for an identity state.
        virtual void apply(const ToolState &state, Frame &io, const RenderContext &ctx) const = 0;

        // PIPE-COMPILE-1 §3: a tool that changes a pixel from that pixel
        // alone does not touch the picture: it appends the primitive
        // operations `state` amounts to and returns true (nothing appended
        // when the state changes nothing). The engine merges them with
        // its neighbours' and runs them; such a tool's `apply` is
        // `Compiled::apply`. False: the tool is applied whole.
        virtual bool lower(const ToolState &state, std::vector<Op> &out) const
        {
            (void)state;
            (void)out;
            return false;
        }

        // PIPE-COMPILE-1 §7, geometry merge: what a geometry tool does to
        // the picture as one map, so a row of them is resampled once.
        struct Warp
        {
            // Input pixel index → output pixel index (what cv::warp* takes).
            cv::Matx33d pixels = cv::Matx33d::eye();
            // What the tool composes onto Frame::base_to_canvas.
            cv::Matx33d canvas = cv::Matx33d::eye();
            cv::Size size;     // the canvas it leaves
            bool exact = true; // moves whole pixels (a crop, quarter turns): nothing is resampled
        };
        // False: the tool is not a map of the canvas (every tool that is
        // not geometry). `input` is the canvas it receives, in pixels.
        virtual bool warp(const ToolState &state, cv::Size input, Warp &out) const
        {
            (void)state;
            (void)input;
            (void)out;
            return false;
        }

        // The canvas after this tool, from the canvas it receives. Identity
        // for every non-geometry tool.
        virtual Size transformSize(const ToolState &state, Size input) const = 0;

        // Bring params written by an older version of this tool to the
        // version this build writes, in place, so that they render exactly
        // as they did. True when anything changed. The document parser
        // calls this for every node (chain, history, snapshots), so the
        // rest of the server and the client only ever see current params.
        virtual bool upgradeParams(nlohmann::json &params) const
        {
            (void)params;
            return false;
        }

        // The eyedropper (descriptor().pick_hint non-empty): the params a
        // picked point asks for. `input` is the colour ENTERING this node
        // at that point (gamma sRGB, [0,1]), averaged over a small patch.
        // `values` receives param id → value, within the limits; `note` a
        // remark for the user when the result is the nearest the tool can
        // do. False with `error` when the patch cannot be used.
        struct PickedColour
        {
            double r = 0, g = 0, b = 0;
        };
        virtual bool pick(const PickedColour &input, std::vector<std::pair<std::string, double>> &values,
                          std::string &note, std::string &error) const
        {
            (void)input;
            (void)values;
            (void)note;
            error = "this tool has no eyedropper";
            return false;
        }
    };
}
