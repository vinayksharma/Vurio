#pragma once

// CHAIN-1 (docs/todo_tool_chain.md §3.3, §5.2): a document compiled into the
// user's node order. This is the only thing the render paths consume: the
// size transform for display geometry, the validation rules that need the
// image, the revision that keys every cache, and `render`, which runs the
// nodes through the engine. Blend and strength are applied here, per node,
// so a tool only ever produces its derived frame.
//
// A node is a tool node or a split node (CHAIN-4): lanes forked from the
// split's input, each with a mask, its own sub-plan and a merge, mixed back
// onto the trunk in lane order (docs §3.3).

#include "adjustments/adjustment_tool.hpp"
#include "adjustments/masks.hpp"
#include "utils/display_geometry.hpp"
#include <functional>
#include <memory>
#include <chrono>
#include <string>
#include <vector>

namespace MediaDedup::Adjustments
{
    // PIPE-OPT-1: where a render's time went, stage by stage in the order
    // they ran. Developer instrumentation: it changes nothing about how a
    // picture is rendered. A stage at depth 0 is on the trunk; a split's
    // own stage includes its lanes' stages, which sit deeper, so only
    // depth 0 adds up to the whole.
    struct RenderTimings
    {
        struct Stage
        {
            std::string name;
            double ms = 0;
            int depth = 0;
        };
        std::vector<Stage> stages;
        // PIPE-COMPILE-1 §10: what the render was compiled to, in the
        // order it ran: `run[M C] sharpen run[M] split{run[C] | kept}`.
        // A run names its ops after merging (M a matrix, A an affine on
        // encoded values, C a curve, K a kernel); `geometry[rotate crop]`
        // is one resampling; in a split the lanes are parted by `|`, `-`
        // is a lane with nothing to run and `kept` one whose picture was
        // taken from the cache.
        std::string plan;
        void note(const std::string &token)
        {
            if (!plan.empty() && plan.back() != '{' && token != "}")
                plan += ' ';
            plan += token;
        }

        void add(std::string name, double ms, int depth = 0) { stages.push_back({std::move(name), ms, depth}); }
        // The sum of the trunk stages.
        double total() const;
        // One line: "base 1.2 | exposure 3.4 | split 20.1 [ mask 2.0 | ... ]".
        std::string summary() const;
    };

    // PIPE-OPT-1: somewhere a split can keep a lane's coverage (one
    // channel) and its rendered steps (three) between renders. What is
    // handed over or back is shared, not copied: neither side may change
    // the pixels afterwards.
    class LaneCache
    {
    public:
        virtual ~LaneCache() = default;
        virtual bool get(const std::string &key, cv::Mat &out) = 0;
        virtual void put(const std::string &key, const cv::Mat &pixels) = 0;
    };

    // Adds the time between its construction and its end to `timings`,
    // when there are any.
    class StageTimer
    {
    public:
        StageTimer(RenderTimings *timings, std::string name, int depth = 0)
            : timings_(timings), name_(std::move(name)), depth_(depth), start_(std::chrono::steady_clock::now()) {}
        ~StageTimer() { stop(); }
        void stop()
        {
            if (!timings_)
                return;
            timings_->add(std::move(name_), std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start_).count(), depth_);
            timings_ = nullptr;
        }

    private:
        RenderTimings *timings_;
        std::string name_;
        int depth_;
        std::chrono::steady_clock::time_point start_;
    };

    class RenderPlan
    {
    public:
        struct Lane;
        struct Node
        {
            std::string id;                        // document node id (empty for synthetic plans)
            const AdjustmentTool *tool = nullptr;  // null for a split node
            std::unique_ptr<ToolState> state;
            std::string blend = "normal";          // layer/raster only
            double strength = 1.0;                 // layer/raster only
            std::vector<Lane> lanes;               // split node only
            std::string prefix_hash;               // canonical hash of nodes[0..this], set by the compiler
            size_t doc_index = 0;                  // position in the document's chain, set by the compiler
            bool isSplit() const { return tool == nullptr; }
        };
        struct Lane
        {
            std::string id;
            std::string name;
            LaneMask mask;
            std::shared_ptr<RenderPlan> steps;     // the lane's sub-plan
            std::string blend = "normal";          // merge
            double strength = 1.0;                 // merge
            bool no_op = false;                    // changes no pixel; kept for a view mode only
            // PIPE-OPT-1: what the lane's coverage and its rendered steps
            // depend on beside the split's input, set by the compiler.
            // Empty (a plan built by hand): the lane is never cached.
            std::string mask_hash;
            std::string steps_hash;
        };

        // View modes the preview asks for (docs §5.4): render a lane alone
        // over mid-grey, or tint a lane's coverage red on the normal render.
        struct RenderOptions
        {
            std::string solo_lane_id;
            std::string overlay_lane_id;
            // The lane's thumbnail: once its split has merged, everything
            // outside the lane's coverage is dimmed and drained of colour.
            std::string focus_lane_id;
            // CHAIN-5: detected masks are looked up by file; a preview
            // never computes one inline (the lane renders as a no-op and
            // its id lands in `pending_lanes`), a thumbnail or full render
            // does.
            std::string file_path;
            bool inline_masks;
            std::shared_ptr<std::vector<std::string>> pending_lanes;
            // PIPE-OPT-1: when set, every stage of the render adds its
            // time here. `timing_depth` is how many lanes deep this
            // render is (0 on the trunk).
            std::shared_ptr<RenderTimings> timings;
            int timing_depth = 0;
            // PIPE-OPT-1: when set, a split keeps each lane's coverage and
            // rendered steps here and takes them back while what they
            // depend on is unchanged. `cache_scope` names everything the
            // frame entering this render depends on (the picture, its
            // size, the view mode, the steps before); the render adds the
            // rest.
            LaneCache *lane_cache = nullptr;
            std::string cache_scope;
            // PIPE-OPT-1, step 3: a row of point-wise nodes runs as one
            // pass over the picture, in strips. Off = node by node (tests).
            bool fuse_pointwise = true;
            // A run is not fused across this node of the plan being
            // rendered: the picture entering it is handed to the observer.
            // The preview sets it to the node being changed, so the next
            // tick resumes right before it. Not passed down into lanes.
            size_t fuse_break_before = static_cast<size_t>(-1);
            // PIPE-COMPILE-1 §10: off = the lowered plan as it stands,
            // nothing merged: every op of a run on its own, every lane
            // with its fork and its picture, every geometry node with its
            // own resampling. The tests' reference; there is no switch
            // back to the maths before the compile work.
            bool optimise = true;
            // §7: when above 0 the render ends by fitting the picture's
            // long side to this, so that a chain ending in geometry is
            // resampled once for both (a shrink by more than 2 stays a
            // step of its own: it wants the area filter). The observer
            // then sees the last node's frame already fitted, so a
            // caller that keeps what the observer hands it leaves this 0
            // and fits itself.
            int fit_max_side = 0;
            RenderOptions() : inline_masks(true) {}
            bool any() const { return !solo_lane_id.empty() || !overlay_lane_id.empty() || !focus_lane_id.empty(); }

            // PIPE-FIX-1: a lane inside a lane reaches no further than its
            // parents. Set by the engine while it renders a lane's steps:
            // the product of the enclosing lanes' coverages (null on the
            // trunk), and what a view of an inner lane has to tell the
            // splits around it.
            struct LaneView
            {
                bool solo_done = false; // an inner lane was soloed: the picture handed up is the result
                cv::Mat focus;          // the focused lane's effective coverage
            };
            // A lane is rendered and merged only inside the box its
            // effective coverage occupies, and not at all where that is
            // empty. Off = always the whole picture (tests).
            bool lane_regions = true;
            const cv::Mat *parent_coverage = nullptr;
            // The masks of the enclosing lanes, as a key: a lane's kept
            // picture depends on them once it has a split inside.
            std::string parent_mask_key;
            std::shared_ptr<LaneView> lane_view;
        };

        RenderPlan() = default;
        RenderPlan(const RenderPlan &other);
        RenderPlan &operator=(const RenderPlan &other);
        RenderPlan(RenderPlan &&) = default;
        RenderPlan &operator=(RenderPlan &&) = default;

        // The plan every un-edited file has.
        static const RenderPlan &identity();

        bool isIdentity() const { return nodes_.empty(); }
        int revision() const { return revision_; }
        void setRevision(int revision) { revision_ = revision; }

        // Append a non-identity node (a tool node or a split). Order of
        // calls is the user's order.
        void add(Node node);
        const std::vector<Node> &nodes() const { return nodes_; }
        size_t size() const { return nodes_.size(); }

        // The plan truncated before `count` nodes (crop editing: the canvas
        // a node receives). count >= size() returns a copy.
        RenderPlan prefix(size_t count) const;
        // Append copies of `other`'s nodes (the eyedropper: a trunk prefix
        // followed by the lane steps before the picked node). The result
        // is for rendering only: its prefix hashes are not those of a
        // compiled chain and must not key a cache.
        void append(const RenderPlan &other);

        // First node of a tool, or null.
        const ToolState *firstStateOf(const std::string &tool_id) const;

        // Display geometry: the size of the rendered result from the
        // auto-oriented base size. Unknown base (<= 0) stays unknown.
        Size displaySize(Size base) const;
        DisplayDims displayDims(int base_width, int base_height) const;
        // Canvas entering node `index` (index == size() → the output).
        Size sizeBefore(size_t index, Size base) const;

        // Placement and cross-node rules that need the image (§3.2, §3.3):
        // blend/strength refused on geometry, a straighten angle needs a
        // following crop that lies inside the rotated content, no geometry
        // inside a lane, lanes nest at most `kMaxLaneDepth` deep. A base of
        // unknown size skips the geometry check (it cannot be verified).
        bool validate(Size base, std::string &error) const { return validate(base, error, 0); }
        static constexpr int kMaxLaneDepth = 3;

        // Run nodes [first, size()) on `frame` in place. `first` lets a
        // caller resume from a cached intermediate frame (§5.4). After each
        // node `observer`, when set, sees the index and the frame.
        using Observer = std::function<void(size_t index, const Frame &after)>;
        void render(Frame &frame, size_t first = 0, const Observer &observer = nullptr,
                    const RenderOptions &options = RenderOptions()) const;

        // Does a lane with this id exist anywhere in the plan?
        bool hasLane(const std::string &lane_id) const;

        // The blend names the engine implements (CHAIN-1: "normal" only;
        // CHAIN-2 adds the sixteen modes of docs §5.3).
        static const std::vector<std::string> &blendModes();
        static bool isBlendMode(const std::string &name);

    private:
        bool validate(Size base, std::string &error, int depth) const;
        // `scope` names the frame entering the node, for the lane cache.
        static void applyNode(const Node &node, Frame &frame, const RenderOptions &options, const std::string &scope);
        static void applySplit(const Node &node, Frame &frame, const RenderOptions &options, const std::string &scope);
        // PIPE-COMPILE-1 §7, masked lanes: a split whose lanes are all
        // colour runs is rendered strip by strip with no fork and no lane
        // picture. False when the split does not qualify (nothing done).
        static bool applyMaskedLanes(const Node &node, Frame &frame, const RenderOptions &options, const std::string &scope);
        // PIPE-OPT-1, step 3: nodes [first, last], all point-wise, as one
        // pass: each strip of rows goes through every node while it sits
        // in the processor's cache, strips in parallel.
        void applyPointwiseRun(size_t first, size_t last, Frame &frame, const RenderOptions &options) const;
        // PIPE-COMPILE-1 §7: geometry nodes [first, last] as one map and
        // one resampling. `fit` (0 = none) is a long side to fit as part
        // of it. False: not merged, nothing done (the nodes only move
        // whole pixels, or one of them is no map); `fitted` says whether
        // the fit was taken in.
        bool applyGeometryRun(size_t first, size_t last, Frame &frame, int fit, bool &fitted) const;
        static bool isGeometry(const Node &node);
        static bool isPointwise(const Node &node);
        std::vector<Node> nodes_;
        int revision_ = 0;
    };
}
