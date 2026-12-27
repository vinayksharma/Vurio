#include "adjustments/render_plan.hpp"
#include "adjustments/chain_engine.hpp"
#include "adjustments/compiled_ops.hpp"
#include <opencv2/core/utility.hpp>
#include <cstdio>
#include "adjustments/blend.hpp"
#include "adjustments/tools/crop_tool.hpp"
#include "adjustments/tools/rotate_tool.hpp"
#include <cmath>
#include <opencv2/imgproc.hpp>
#include <vector>

namespace MediaDedup::Adjustments
{
    namespace
    {
        RenderPlan::Node cloneNode(const RenderPlan::Node &n)
        {
            RenderPlan::Node c;
            c.id = n.id;
            c.tool = n.tool;
            c.state = n.state ? n.state->clone() : nullptr;
            c.blend = n.blend;
            c.strength = n.strength;
            for (const RenderPlan::Lane &l : n.lanes)
            {
                RenderPlan::Lane lc;
                lc.id = l.id;
                lc.name = l.name;
                lc.mask = l.mask;
                lc.steps = l.steps ? std::make_shared<RenderPlan>(*l.steps) : nullptr;
                lc.blend = l.blend;
                lc.strength = l.strength;
                lc.no_op = l.no_op;
                lc.mask_hash = l.mask_hash;
                lc.steps_hash = l.steps_hash;
                c.lanes.push_back(std::move(lc));
            }
            c.prefix_hash = n.prefix_hash;
            c.doc_index = n.doc_index;
            return c;
        }

        // trunk = trunk + (blended − trunk) × strength × coverage, per pixel.
        // The smallest box holding every pixel a coverage reaches (> 0);
        // empty when it reaches none.
        cv::Rect reachedBox(const cv::Mat &coverage)
        {
            cv::Mat cols, rows;
            cv::reduce(coverage, cols, 0, cv::REDUCE_MAX); // 1 x width
            cv::reduce(coverage, rows, 1, cv::REDUCE_MAX); // height x 1
            int x0 = 0, x1 = coverage.cols - 1, y0 = 0, y1 = coverage.rows - 1;
            while (x0 <= x1 && cols.at<float>(0, x0) <= 0.0f)
                ++x0;
            while (x1 >= x0 && cols.at<float>(0, x1) <= 0.0f)
                --x1;
            while (y0 <= y1 && rows.at<float>(y0, 0) <= 0.0f)
                ++y0;
            while (y1 >= y0 && rows.at<float>(y1, 0) <= 0.0f)
                --y1;
            if (x0 > x1 || y0 > y1)
                return cv::Rect();
            return cv::Rect(x0, y0, x1 - x0 + 1, y1 - y0 + 1);
        }

        // §10: a run as it was executed, `run[M C]`.
        std::string runToken(const std::vector<Op> &ops)
        {
            std::string out = "run[";
            for (const Op &op : ops)
            {
                if (out.back() != '[')
                    out += ' ';
                out += op.kind == Op::Kind::Matrix ? 'M' : op.kind == Op::Kind::EncAffine ? 'A' : op.kind == Op::Kind::EncCurve ? 'C' : 'K';
            }
            return out + "]";
        }

        void mixMasked(cv::Mat &trunk, const cv::Mat &blended, double strength, const cv::Mat &coverage)
        {
            cv::Mat weight = coverage * strength; // CV_32FC1
            cv::Mat weight3;
            cv::merge(std::vector<cv::Mat>{weight, weight, weight}, weight3);
            cv::Mat diff = blended - trunk;
            trunk += diff.mul(weight3);
        }

        // PIPE-COMPILE-1 §4: a lane is merged into the trunk on linear
        // values, `trunk + coverage·strength·(lane − trunk)`. `linear_add`
        // adds light; every other blend mode is defined on encoded values
        // in 0..1, so it is taken there and its result brought back.
        void mergeLane(cv::Mat &trunk, const cv::Mat &lane, const std::string &blend, double strength, const cv::Mat &coverage)
        {
            if (blend == "normal")
            {
                mixMasked(trunk, lane, strength, coverage);
                return;
            }
            cv::Mat blended;
            if (blend == "linear_add")
                blended = trunk + lane;
            else
            {
                cv::Mat base = trunk.clone(), top = lane.clone();
                ChainEngine::toEncoded(base);
                ChainEngine::toEncoded(top);
                Blend::apply(blend, base, top, blended);
                ChainEngine::toLinear(blended);
            }
            mixMasked(trunk, blended, strength, coverage);
        }
    }

    RenderPlan::RenderPlan(const RenderPlan &other) : revision_(other.revision_)
    {
        for (const Node &n : other.nodes_)
            nodes_.push_back(cloneNode(n));
    }

    RenderPlan &RenderPlan::operator=(const RenderPlan &other)
    {
        if (this != &other)
        {
            nodes_.clear();
            for (const Node &n : other.nodes_)
                nodes_.push_back(cloneNode(n));
            revision_ = other.revision_;
        }
        return *this;
    }

    const RenderPlan &RenderPlan::identity()
    {
        static const RenderPlan empty;
        return empty;
    }

    void RenderPlan::add(Node node)
    {
        if (!node.isSplit() && !node.state)
            return;
        nodes_.push_back(std::move(node));
    }

    bool RenderPlan::hasLane(const std::string &lane_id) const
    {
        for (const Node &n : nodes_)
            for (const Lane &l : n.lanes)
                if (l.id == lane_id || (l.steps && l.steps->hasLane(lane_id)))
                    return true;
        return false;
    }

    RenderPlan RenderPlan::prefix(size_t count) const
    {
        RenderPlan out;
        for (size_t i = 0; i < nodes_.size() && i < count; ++i)
            out.nodes_.push_back(cloneNode(nodes_[i]));
        out.revision_ = revision_;
        return out;
    }

    void RenderPlan::append(const RenderPlan &other)
    {
        for (const Node &n : other.nodes_)
            nodes_.push_back(cloneNode(n));
    }

    const ToolState *RenderPlan::firstStateOf(const std::string &tool_id) const
    {
        for (const Node &n : nodes_)
            if (n.tool->id() == tool_id)
                return n.state.get();
        return nullptr;
    }

    Size RenderPlan::sizeBefore(size_t index, Size base) const
    {
        if (base.width <= 0 || base.height <= 0)
            return base;
        Size s = base;
        for (size_t i = 0; i < nodes_.size() && i < index; ++i)
            if (!nodes_[i].isSplit())
                s = nodes_[i].tool->transformSize(*nodes_[i].state, s);
        return s;
    }

    Size RenderPlan::displaySize(Size base) const
    {
        return sizeBefore(nodes_.size(), base);
    }

    DisplayDims RenderPlan::displayDims(int base_width, int base_height) const
    {
        if (base_width <= 0 || base_height <= 0)
            return {};
        Size s = displaySize({static_cast<double>(base_width), static_cast<double>(base_height)});
        int w = static_cast<int>(std::lround(s.width));
        int h = static_cast<int>(std::lround(s.height));
        if (w <= 0 || h <= 0)
            return {};
        return {w, h};
    }

    bool RenderPlan::validate(Size base, std::string &error, int depth) const
    {
        auto nodeTag = [](const Node &n) { return n.id.empty() ? std::string() : "node=" + n.id + " "; };
        Size input = base;
        for (size_t i = 0; i < nodes_.size(); ++i)
        {
            const Node &n = nodes_[i];
            if (n.isSplit())
            {
                if (depth + 1 > kMaxLaneDepth)
                {
                    error = nodeTag(n) + "split: lanes nest at most " + std::to_string(kMaxLaneDepth) + " deep";
                    return false;
                }
                for (const Lane &l : n.lanes)
                {
                    if (!isBlendMode(l.blend))
                    {
                        error = nodeTag(n) + "lane " + l.id + ": unknown merge blend '" + l.blend + "'";
                        return false;
                    }
                    if (l.strength < 0.0 || l.strength > 1.0)
                    {
                        error = nodeTag(n) + "lane " + l.id + ": merge strength must be within [0, 1]";
                        return false;
                    }
                    if (l.steps)
                    {
                        for (const Node &step : l.steps->nodes())
                            if (!step.isSplit() && step.tool->category() == ToolCategory::Geometry)
                            {
                                error = "node=" + step.id + " " + step.tool->id() +
                                        ": a geometry tool cannot live in a lane, the lane must keep its canvas (docs §3.2)";
                                return false;
                            }
                        if (!l.steps->validate(input, error, depth + 1))
                            return false;
                    }
                }
                continue;
            }
            if (n.tool->category() == ToolCategory::Geometry &&
                (n.blend != "normal" || std::fabs(n.strength - 1.0) > 1e-9))
            {
                error = nodeTag(n) + n.tool->id() + ": a geometry node takes no blend or strength (docs §3.2)";
                return false;
            }
            if (!isBlendMode(n.blend))
            {
                error = nodeTag(n) + n.tool->id() + ": unknown blend mode '" + n.blend + "'";
                return false;
            }
            if (n.tool->category() == ToolCategory::Raster && n.blend != "normal")
            {
                error = nodeTag(n) + n.tool->id() + ": a raster node takes a strength but no blend mode (docs §3.2)";
                return false;
            }
            if (n.strength < 0.0 || n.strength > 1.0)
            {
                error = nodeTag(n) + n.tool->id() + ": strength must be within [0, 1]";
                return false;
            }
            std::string tool_error;
            if (!n.tool->validate(*n.state, input, tool_error))
            {
                error = nodeTag(n) + tool_error;
                return false;
            }

            // A straighten angle exposes empty corners; the next geometry
            // node must be a crop that lies inside the rotated content.
            if (n.tool->id() == RotateTool::kId)
            {
                const auto &rotate = static_cast<const RotateState &>(*n.state);
                if (std::fabs(rotate.angle) >= 1e-9)
                {
                    const Node *next_geometry = nullptr;
                    for (size_t j = i + 1; j < nodes_.size(); ++j)
                        if (!nodes_[j].isSplit() && nodes_[j].tool->category() == ToolCategory::Geometry)
                        {
                            next_geometry = &nodes_[j];
                            break;
                        }
                    if (!next_geometry || next_geometry->tool->id() != CropTool::kId)
                    {
                        error = nodeTag(n) + "rotate: a straighten angle requires a following crop (docs §3.3)";
                        return false;
                    }
                    const auto &crop = static_cast<const CropState &>(*next_geometry->state);
                    if (input.width > 0 && input.height > 0 &&
                        !cropInsideContent(input, rotate.quarter_turns, rotate.angle, crop.rect))
                    {
                        error = nodeTag(*next_geometry) + "crop: rectangle leaves the rotated image (empty corners)";
                        return false;
                    }
                }
            }
            input = n.tool->transformSize(*n.state, input);
        }
        return true;
    }

    const std::vector<std::string> &RenderPlan::blendModes() { return Blend::modes(); }

    bool RenderPlan::isBlendMode(const std::string &name) { return Blend::isMode(name); }

    void RenderPlan::applySplit(const Node &node, Frame &frame, const RenderOptions &options, const std::string &scope)
    {
        // Lanes fork from the split's input and are mixed back in order: the
        // second lane sees the first's merge on the trunk, never in its own
        // input (docs §3.3).
        // PIPE-OPT-1: a lane's parts are timed one level below the split.
        RenderTimings *timings = options.timings.get();
        const int inner = options.timing_depth + 1;
        RenderOptions lane_options = options;
        // The size limit is the whole render's, applied once at its end: a
        // lane keeps the size of the picture it is merged onto.
        lane_options.fit_max_side = 0;
        lane_options.timing_depth = inner + 1;
        // Every lane starts from the fork, so a split inside any of them
        // is told apart by the lane steps before it, not by the lane.
        lane_options.cache_scope = scope + ">";
        lane_options.fuse_break_before = static_cast<size_t>(-1);
        LaneCache *cache = options.lane_cache;
        // PIPE-COMPILE-1 §4: the fork, the lane pictures and the merges
        // are linear light; a tonal mask reads an encoded copy of the fork
        // (masks.cpp) and the view aids are drawn on encoded values.
        ChainEngine::ensure(frame, Frame::Domain::Linear);
        if (applyMaskedLanes(node, frame, options, scope))
            return;
        Frame fork;
        {
            StageTimer timer(timings, "fork", inner);
            fork.pixels = frame.pixels.clone();
            fork.base_to_canvas = frame.base_to_canvas;
            fork.domain = frame.domain;
        }
        // PIPE-FIX-1: this split is the outermost when nothing above it
        // started a view; the views of an inner lane are finished here.
        const bool outermost = !options.lane_view;
        std::shared_ptr<RenderOptions::LaneView> view =
            options.lane_view ? options.lane_view : std::make_shared<RenderOptions::LaneView>();
        lane_options.lane_view = view;
        // A view changes what a lane's steps render to (a soloed or tinted
        // lane inside them), so the kept pictures are neither read nor
        // written while one is on.
        LaneCache *steps_cache = options.any() ? nullptr : cache;
        if (timings)
            timings->note("split{");
        // (Closes the split's part of the plan line on every way out.)
        struct CloseNote
        {
            RenderTimings *t;
            ~CloseNote()
            {
                if (t)
                    t->note("}");
            }
        } close_note{timings};
        bool first_lane = true;
        for (const Lane &lane : node.lanes)
        {
            if (timings && !first_lane)
                timings->note("|");
            first_lane = false;
            // The mask first: the lanes inside this one are held to it.
            cv::Mat coverage;
            MaskContext ctx;
            ctx.file_path = options.file_path;
            ctx.inline_detection = options.inline_masks;
            const std::string mask_key = cache && !lane.mask_hash.empty() ? scope + "|m" + lane.mask_hash : std::string();
            if (mask_key.empty() || !cache->get(mask_key, coverage))
            {
                StageTimer timer(timings, "lane mask", inner);
                lane.mask.coverage(fork, coverage, ctx);
                if (!mask_key.empty() && !ctx.pending)
                    cache->put(mask_key, coverage);
            }
            // Where this lane can reach at all: its own coverage inside
            // every lane that holds it.
            cv::Mat effective = options.parent_coverage ? cv::Mat(coverage.mul(*options.parent_coverage)) : coverage;
            RenderOptions steps_options = lane_options;
            steps_options.parent_coverage = &effective;
            steps_options.parent_mask_key = options.parent_mask_key + "/" + lane.mask_hash;

            Frame laneOut;
            laneOut.base_to_canvas = fork.base_to_canvas;
            laneOut.domain = fork.domain;
            const bool has_steps = lane.steps && !lane.steps->nodes().empty();

            // PIPE-FIX-1, the optimisation: where can this lane change
            // anything? Nowhere: it is skipped. In a box smaller than the
            // picture: it is merged only there, and when its steps are all
            // point-wise it is rendered only there too (a spatial step
            // needs its surroundings, and a split inside places its masks
            // on the whole frame, so those still render whole).
            const bool viewed = options.any();
            cv::Rect box(0, 0, frame.pixels.cols, frame.pixels.rows);
            bool steps_in_box = false;
            if (options.lane_regions && !viewed && !ctx.pending)
            {
                StageTimer timer(timings, "lane box", inner);
                box = reachedBox(effective);
                if (box.area() == 0)
                {
                    if (timings)
                        timings->note("-");
                    continue; // reaches nothing
                }
                if (box.area() * 10 >= frame.pixels.cols * frame.pixels.rows * 9)
                    box = cv::Rect(0, 0, frame.pixels.cols, frame.pixels.rows); // nearly all of it: no gain
                else if (has_steps)
                {
                    steps_in_box = true;
                    for (const Node &n : lane.steps->nodes())
                        steps_in_box = steps_in_box && isPointwise(n);
                }
            }
            const bool whole = box.width == frame.pixels.cols && box.height == frame.pixels.rows;
            if (steps_in_box)
            {
                // The lane's picture exists only inside the box.
                const std::string box_key = cache && !lane.steps_hash.empty()
                                                ? scope + "|s" + lane.steps_hash + "|r" + std::to_string(box.x) + "," + std::to_string(box.y) +
                                                      "," + std::to_string(box.width) + "," + std::to_string(box.height)
                                                : std::string();
                cv::Mat part;
                if (!box_key.empty() && cache->get(box_key, part))
                {
                    if (timings)
                        timings->note("kept");
                }
                else
                {
                    StageTimer timer(timings, "lane steps", inner);
                    Frame region;
                    region.pixels = fork.pixels(box).clone();
                    region.base_to_canvas = fork.base_to_canvas;
                    region.domain = fork.domain;
                    lane.steps->render(region, 0, nullptr, steps_options);
                    ChainEngine::ensure(region, Frame::Domain::Linear);
                    part = region.pixels;
                    if (!box_key.empty())
                        cache->put(box_key, part);
                }
                StageTimer merge_timer(timings, "lane merge", inner);
                if (!lane.no_op)
                {
                    ChainEngine::ensure(frame, Frame::Domain::Linear);
                    cv::Mat trunk = frame.pixels(box);
                    mergeLane(trunk, part, lane.blend, lane.strength, coverage(box));
                }
                continue;
            }

            // A lane with a split inside renders that split only where this
            // lane (and its parents) reach, so its kept picture belongs to
            // these masks as well as to its steps.
            bool split_inside = false;
            if (has_steps)
                for (const Node &n : lane.steps->nodes())
                    split_inside = split_inside || n.isSplit();
            std::string steps_key =
                steps_cache && has_steps && !lane.steps_hash.empty() ? scope + "|s" + lane.steps_hash : std::string();
            if (!steps_key.empty() && split_inside)
            {
                if (lane.mask_hash.empty())
                    steps_key.clear();
                else
                    steps_key += "|p" + steps_options.parent_mask_key;
            }
            if (!has_steps)
            {
                // Nothing changes the fork: read it where it is.
                laneOut.pixels = fork.pixels;
                if (timings)
                    timings->note("-");
            }
            else if (!steps_key.empty() && steps_cache->get(steps_key, laneOut.pixels))
            {
                if (timings)
                    timings->note("kept");
            }
            else
            {
                StageTimer timer(timings, "lane steps", inner);
                const size_t pending_before = options.pending_lanes ? options.pending_lanes->size() : 0;
                laneOut.pixels = fork.pixels.clone();
                laneOut.domain = fork.domain;
                lane.steps->render(laneOut, 0, nullptr, steps_options);
                // (A finished view of a lane inside is left as it is.)
                if (!view->solo_done)
                    ChainEngine::ensure(laneOut, Frame::Domain::Linear);
                // A lane inside still waiting for its mask rendered as a
                // no-op: that is not the result to keep.
                const bool settled = !options.pending_lanes || options.pending_lanes->size() == pending_before;
                if (!steps_key.empty() && settled)
                    steps_cache->put(steps_key, laneOut.pixels);
            }
            if (ctx.pending && options.pending_lanes)
                options.pending_lanes->push_back(lane.id);
            if (view->solo_done)
            {
                // A lane inside this one is being shown alone: what came
                // up is the finished view, not something to merge.
                frame.pixels = laneOut.pixels;
                frame.domain = laneOut.domain;
                return;
            }
            StageTimer merge_timer(timings, "lane merge", inner);

            if (lane.id == options.solo_lane_id && !options.solo_lane_id.empty())
            {
                // The lane alone over mid-grey, where it reaches: its own
                // mask inside its parents'.
                // A view aid, so on encoded values: grey is encoded 0.5.
                cv::Mat shown = laneOut.pixels.clone();
                ChainEngine::toEncoded(shown);
                cv::Mat grey(frame.pixels.size(), CV_32FC3, cv::Scalar(0.5f, 0.5f, 0.5f));
                mixMasked(grey, shown, 1.0, effective);
                frame.pixels = grey;
                frame.domain = Frame::Domain::Encoded;
                view->solo_done = true;
                return;
            }
            // A no-op lane merges nothing (mixing its untouched fork back
            // would undo the lanes before it); it is here to be looked at.
            if (!lane.no_op)
            {
                // Only inside the box the lane reaches (the whole picture
                // when no smaller one was found).
                // (An overlay drawn for the lane before left the trunk
                // encoded.)
                ChainEngine::ensure(frame, Frame::Domain::Linear);
                cv::Mat trunk = whole ? frame.pixels : frame.pixels(box);
                cv::Mat lane_px = whole ? laneOut.pixels : laneOut.pixels(box);
                mergeLane(trunk, lane_px, lane.blend, lane.strength, whole ? coverage : coverage(box));
            }

            if (lane.id == options.overlay_lane_id && !options.overlay_lane_id.empty())
            {
                // Lightroom's convention: the coverage as a 50 % red tint.
                // Inside a lane this is merged through the parents' masks
                // with the lane's picture, so it marks the effective reach.
                ChainEngine::ensure(frame, Frame::Domain::Encoded);
                cv::Mat red(frame.pixels.size(), CV_32FC3, cv::Scalar(0.1f, 0.1f, 1.0f));
                mixMasked(frame.pixels, red, 0.5, coverage);
            }
            if (lane.id == options.focus_lane_id && !options.focus_lane_id.empty())
                view->focus = effective.clone();
        }
        // The thumbnail's dimming is done once, by the outermost split, on
        // the merged picture: done by an inner split it would itself be
        // merged through the parents' masks and leave the rest undimmed.
        if (outermost && !view->focus.empty())
        {
            // The picture as it is where the lane reaches; a dark grey
            // version of itself everywhere else.
            ChainEngine::ensure(frame, Frame::Domain::Encoded);
            cv::Mat grey, dim, outside = 1.0f - view->focus;
            cv::transform(frame.pixels, grey, cv::Matx13f(0.0722f, 0.7152f, 0.2126f));
            grey *= 0.3f;
            cv::merge(std::vector<cv::Mat>{grey, grey, grey}, dim);
            mixMasked(frame.pixels, dim, 1.0, outside);
        }
    }

    bool RenderPlan::applyMaskedLanes(const Node &node, Frame &frame, const RenderOptions &options, const std::string &scope)
    {
        // Every lane's steps must compile to one run, and nothing may be
        // looking at a lane (a view needs the lane's picture).
        if (!options.optimise || !options.fuse_pointwise || options.any() ||
            frame.pixels.type() != CV_32FC3)
            return false;
        for (const Lane &lane : node.lanes)
            if (lane.steps)
                for (const Node &n : lane.steps->nodes())
                    if (!isPointwise(n))
                        return false;

        RenderTimings *timings = options.timings.get();
        const int inner = options.timing_depth + 1;
        LaneCache *cache = options.lane_cache;
        struct Pass
        {
            const Lane *lane;
            std::vector<Op> ops;
            std::shared_ptr<const Compiled::Program> program;
            cv::Mat coverage;
            cv::Rect box;
        };
        std::vector<Pass> passes;
        std::string noted = "split{";
        // The masks are read from the split's input, which the frame still
        // is: nothing is merged until every mask is known.
        Frame fork;
        fork.pixels = frame.pixels;
        fork.base_to_canvas = frame.base_to_canvas;
        fork.domain = frame.domain;
        const cv::Rect all(0, 0, frame.pixels.cols, frame.pixels.rows);
        for (const Lane &lane : node.lanes)
        {
            Pass pass;
            pass.lane = &lane;
            MaskContext ctx;
            ctx.file_path = options.file_path;
            ctx.inline_detection = options.inline_masks;
            const std::string mask_key = cache && !lane.mask_hash.empty() ? scope + "|m" + lane.mask_hash : std::string();
            if (mask_key.empty() || !cache->get(mask_key, pass.coverage))
            {
                StageTimer timer(timings, "lane mask", inner);
                lane.mask.coverage(fork, pass.coverage, ctx);
                if (!mask_key.empty() && !ctx.pending)
                    cache->put(mask_key, pass.coverage);
            }
            if (ctx.pending && options.pending_lanes)
                options.pending_lanes->push_back(lane.id);
            if (&lane != &node.lanes.front())
                noted += " | ";
            if (lane.no_op)
            {
                noted += "-";
                continue; // merges nothing
            }
            pass.box = all;
            if (options.lane_regions && !ctx.pending)
            {
                StageTimer timer(timings, "lane box", inner);
                pass.box = reachedBox(options.parent_coverage ? cv::Mat(pass.coverage.mul(*options.parent_coverage)) : pass.coverage);
                if (pass.box.area() == 0)
                {
                    noted += "-";
                    continue; // reaches nothing
                }
            }
            if (lane.steps)
                for (const Node &n : lane.steps->nodes())
                    Compiled::lowerNode(*n.tool, *n.state, n.blend, n.strength, pass.ops);
            Compiled::optimise(pass.ops);
            pass.program = Compiled::program(pass.ops, Frame::Domain::Linear, Frame::Domain::Linear);
            noted += runToken(pass.ops);
            passes.push_back(std::move(pass));
        }
        if (timings)
            timings->note(noted + "}");
        if (passes.empty())
            return true;

        // Strip by strip, every lane in order while the rows sit in a
        // core's cache: lane = run(input), trunk += coverage·strength·
        // (blend(trunk, lane) − trunk). A second lane starts from the
        // split's input, not from the first lane's merge, so the strip's
        // input is kept aside when there is more than one.
        StageTimer timer(timings, "masked lanes x" + std::to_string(passes.size()), inner);
        const int rows = frame.pixels.rows;
        const size_t row_bytes = static_cast<size_t>(frame.pixels.cols) * frame.pixels.elemSize();
        const int strip = std::max(4, static_cast<int>((512 * 1024) / std::max<size_t>(1, row_bytes)));
        const int strips = (rows + strip - 1) / strip;
        cv::Mat &pixels = frame.pixels;
        const bool keep_input = passes.size() > 1;
        cv::parallel_for_(cv::Range(0, strips), [&](const cv::Range &range)
        {
            for (int s = range.start; s < range.end; ++s)
            {
                const int y0 = s * strip, y1 = std::min(rows, y0 + strip);
                cv::Mat trunk = pixels.rowRange(y0, y1);
                cv::Mat input = keep_input ? trunk.clone() : trunk;
                for (const Pass &pass : passes)
                {
                    const int r0 = std::max(y0, pass.box.y), r1 = std::min(y1, pass.box.y + pass.box.height);
                    if (r0 >= r1)
                        continue;
                    const cv::Rect in_strip(pass.box.x, r0 - y0, pass.box.width, r1 - r0);
                    Frame lane;
                    lane.pixels = input(in_strip).clone();
                    lane.domain = Frame::Domain::Linear;
                    Compiled::execute(*pass.program, lane.pixels);
                    lane.domain = Compiled::leaving(*pass.program);
                    ChainEngine::ensure(lane, Frame::Domain::Linear);
                    ChainEngine::guard(lane); // §2: at the end of a lane's steps
                    cv::Mat into = trunk(in_strip);
                    mergeLane(into, lane.pixels, pass.lane->blend, pass.lane->strength,
                              pass.coverage(cv::Rect(pass.box.x, r0, pass.box.width, r1 - r0)));
                }
            }
        });
        return true;
    }

    void RenderPlan::applyNode(const Node &node, Frame &frame, const RenderOptions &options, const std::string &scope)
    {
        if (node.isSplit())
        {
            applySplit(node, frame, options, scope);
            return;
        }
        // PIPE-COMPILE-1: a colour node is its ops (the node's strength
        // and blend folded in), run through the same executor a run uses.
        std::vector<Op> ops;
        if (frame.pixels.type() == CV_32FC3 && Compiled::lowerNode(*node.tool, *node.state, node.blend, node.strength, ops))
        {
            if (options.optimise)
                Compiled::optimise(ops);
            if (options.timings)
                options.timings->note(runToken(ops));
            Compiled::run(ops, frame);
            return;
        }
        // Any other tool is handed the frame in the domain it declares.
        if (options.timings)
            options.timings->note(node.tool->id());
        const ToolDomain wants = node.tool->descriptor().domain;
        if (wants != ToolDomain::Either && frame.pixels.depth() == CV_32F)
            ChainEngine::ensure(frame, wants == ToolDomain::Linear ? Frame::Domain::Linear : Frame::Domain::Encoded);
        RenderContext ctx;
        ctx.pixel_scale = frame.pixelScale();
        const bool composed = node.tool->category() != ToolCategory::Geometry &&
                              (node.blend != "normal" || node.strength < 1.0 - 1e-9);
        if (!composed)
        {
            node.tool->apply(*node.state, frame, ctx);
            return;
        }
        // Derived image, then the engine's composition (docs §3.3): blend
        // onto the input, then keep `strength` of the result:
        // in + (blend(in, derived) − in) × s. A raster node has no blend
        // (always "normal"), only the mix. The plain mix is taken in the
        // tool's domain; a blend mode is defined on encoded values (§4).
        Frame derived;
        derived.pixels = frame.pixels.clone();
        derived.domain = frame.domain;
        derived.base_to_canvas = frame.base_to_canvas;
        node.tool->apply(*node.state, derived, ctx);
        cv::Mat blended;
        if (node.blend == "normal")
        {
            ChainEngine::ensure(derived, frame.domain);
            blended = derived.pixels;
        }
        else if (node.blend == "linear_add")
        {
            // Light added to light.
            ChainEngine::ensure(frame, Frame::Domain::Linear);
            ChainEngine::ensure(derived, Frame::Domain::Linear);
            blended = frame.pixels + derived.pixels;
        }
        else
        {
            ChainEngine::ensure(frame, Frame::Domain::Encoded);
            ChainEngine::ensure(derived, Frame::Domain::Encoded);
            Blend::apply(node.blend, frame.pixels, derived.pixels, blended);
        }
        if (node.strength >= 1.0 - 1e-9)
        {
            frame.pixels = blended;
            return;
        }
        cv::addWeighted(frame.pixels, 1.0 - node.strength, blended, node.strength, 0.0, frame.pixels);
    }

    bool RenderPlan::isPointwise(const Node &node)
    {
        return !node.isSplit() && node.tool && node.tool->descriptor().pointwise;
    }

    void RenderPlan::applyPointwiseRun(size_t first, size_t last, Frame &frame, const RenderOptions &options) const
    {
        // PIPE-COMPILE-1: the run is compiled, then executed. Every node's
        // ops in order, what changes nothing dropped, neighbours merged
        // (six colour steps are often two or three ops), then strip by
        // strip on every core.
        std::vector<Op> ops;
        for (size_t i = first; i <= last; ++i)
            Compiled::lowerNode(*nodes_[i].tool, *nodes_[i].state, nodes_[i].blend, nodes_[i].strength, ops);
        if (options.optimise)
            Compiled::optimise(ops);
        if (options.timings)
            options.timings->note(runToken(ops));
        Compiled::run(ops, frame);
    }

    bool RenderPlan::isGeometry(const Node &node)
    {
        return !node.isSplit() && node.tool && node.tool->category() == ToolCategory::Geometry;
    }

    bool RenderPlan::applyGeometryRun(size_t first, size_t last, Frame &frame, int fit, bool &fitted) const
    {
        fitted = false;
        if (frame.pixels.depth() != CV_32F)
            return false;
        cv::Matx33d pixels = cv::Matx33d::eye(), canvas = cv::Matx33d::eye();
        cv::Size size(frame.width(), frame.height());
        bool exact = true;
        for (size_t i = first; i <= last; ++i)
        {
            AdjustmentTool::Warp w;
            if (!nodes_[i].tool->warp(*nodes_[i].state, size, w) || w.size.area() == 0)
                return false;
            pixels = w.pixels * pixels;
            canvas = w.canvas * canvas;
            size = w.size;
            exact = exact && w.exact;
        }
        // Crops and quarter turns move whole pixels: nothing to merge, and
        // a crop alone stays a view of what it was cut from.
        if (exact)
            return false;
        // The fit, when it is no more than a halving.
        const int longest = std::max(size.width, size.height);
        if (fit > 0 && longest > fit && fit * 2 >= longest)
        {
            const double scale = static_cast<double>(fit) / longest;
            const int nw = std::max(1, static_cast<int>(std::lround(size.width * scale)));
            const int nh = std::max(1, static_cast<int>(std::lround(size.height * scale)));
            const double sx = static_cast<double>(nw) / size.width, sy = static_cast<double>(nh) / size.height;
            // A resize puts the centre of pixel x at (x + ½)·s − ½.
            pixels = cv::Matx33d(sx, 0, 0.5 * sx - 0.5, 0, sy, 0.5 * sy - 0.5, 0, 0, 1) * pixels;
            canvas = cv::Matx33d(sx, 0, 0, 0, sy, 0, 0, 0, 1) * canvas;
            size = cv::Size(nw, nh);
            fitted = true;
        }
        // §4: light is what is averaged.
        ChainEngine::ensure(frame, Frame::Domain::Linear);
        cv::Mat out;
        const bool affine = std::fabs(pixels(2, 0)) < 1e-12 && std::fabs(pixels(2, 1)) < 1e-12 && std::fabs(pixels(2, 2) - 1.0) < 1e-12;
        if (affine)
            cv::warpAffine(frame.pixels, out, cv::Matx23d(pixels(0, 0), pixels(0, 1), pixels(0, 2), pixels(1, 0), pixels(1, 1), pixels(1, 2)),
                           size, cv::INTER_LANCZOS4, cv::BORDER_CONSTANT, cv::Scalar(0, 0, 0));
        else
            cv::warpPerspective(frame.pixels, out, pixels, size, cv::INTER_LANCZOS4, cv::BORDER_CONSTANT, cv::Scalar(0, 0, 0));
        frame.pixels = out;
        frame.composeHomography(canvas);
        return true;
    }

    void RenderPlan::render(Frame &frame, size_t first, const Observer &observer, const RenderOptions &options) const
    {
        bool fitted = false;
        // PIPE-COMPILE-1: the frame is in whatever domain the last segment
        // left it (its tag says which); each segment brings it to the one
        // it needs, so neighbours in one domain share a conversion. (The
        // frame handed to render is the caller's own copy: nodes have
        // always written in place.)
        for (size_t i = first; i < nodes_.size(); ++i)
        {
            if (frame.empty())
                return;
            if (options.fuse_pointwise && isPointwise(nodes_[i]) && frame.pixels.type() == CV_32FC3)
            {
                // PIPE-OPT-1, step 3: this node and the point-wise nodes
                // after it, as one pass. Only the run's result is handed
                // to the observer: the pictures between them never exist.
                size_t last = i;
                while (last + 1 < nodes_.size() && last + 1 != options.fuse_break_before && isPointwise(nodes_[last + 1]))
                    ++last;
                {
                    StageTimer timer(options.timings.get(),
                                     last == i ? nodes_[i].tool->id() : "colour run x" + std::to_string(last - i + 1),
                                     options.timing_depth);
                    applyPointwiseRun(i, last, frame, options);
                    ChainEngine::guard(frame); // §2: at the end of every run
                }
                i = last;
                if (observer)
                    observer(i, frame);
                continue;
            }
            if (options.optimise && isGeometry(nodes_[i]))
            {
                // §7: this geometry node and the ones after it as one map.
                // Cut, like a colour run, in front of the node being
                // changed: dragging a crop behind a straighten then moves
                // a view over the kept rotation and resamples nothing.
                size_t last = i;
                while (last + 1 < nodes_.size() && last + 1 != options.fuse_break_before && isGeometry(nodes_[last + 1]))
                    ++last;
                const bool ends = last + 1 == nodes_.size();
                bool merged = false;
                if (last > i || (ends && options.fit_max_side > 0))
                {
                    StageTimer timer(options.timings.get(), "geometry x" + std::to_string(last - i + 1), options.timing_depth);
                    merged = applyGeometryRun(i, last, frame, ends ? options.fit_max_side : 0, fitted);
                    if (merged)
                    {
                        ChainEngine::guard(frame);
                        if (options.timings)
                        {
                            std::string token = "geometry[";
                            for (size_t g = i; g <= last; ++g)
                                token += (g > i ? " " : "") + nodes_[g].tool->id();
                            options.timings->note(token + (fitted ? " fit]" : "]"));
                        }
                    }
                }
                if (merged)
                {
                    i = last;
                    if (observer)
                        observer(i, frame);
                    continue;
                }
            }
            {
                // PIPE-OPT-1: the node alone; what the observer does with
                // its output (the preview's cache) is timed by the caller.
                StageTimer timer(options.timings.get(),
                                 nodes_[i].isSplit() ? std::string("split") : nodes_[i].tool->id(), options.timing_depth);
                // The frame entering node i is the scope's picture after
                // the nodes before i.
                std::string scope;
                if (options.lane_cache && nodes_[i].isSplit())
                    scope = options.cache_scope + "/" + (i > 0 ? nodes_[i - 1].prefix_hash : std::string("0"));
                applyNode(nodes_[i], frame, options, scope);
                // §2: after every node that is not part of a run (a split
                // guards inside, at the end of each lane's steps).
                if (!nodes_[i].isSplit())
                    ChainEngine::guard(frame);
            }
            if (observer)
                observer(i, frame);
        }
        if (options.fit_max_side > 0 && !fitted && !frame.empty())
        {
            StageTimer timer(options.timings.get(), "fit", options.timing_depth);
            ChainEngine::fitFrame(frame, options.fit_max_side);
        }
    }

    double RenderTimings::total() const
    {
        double sum = 0;
        for (const Stage &s : stages)
            if (s.depth == 0)
                sum += s.ms;
        return sum;
    }

    std::string RenderTimings::summary() const
    {
        // A split's stage is recorded after its lanes' (it ends last), so
        // the deeper stages that precede a stage are its parts.
        std::string out;
        char buf[64];
        for (size_t i = 0; i < stages.size(); ++i)
        {
            const Stage &s = stages[i];
            if (!out.empty())
                out += " | ";
            out += std::string(static_cast<size_t>(s.depth) * 2, '>');
            std::snprintf(buf, sizeof(buf), " %.1f", s.ms);
            out += s.name + buf;
        }
        return out;
    }
}
