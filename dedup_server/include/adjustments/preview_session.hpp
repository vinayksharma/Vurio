#pragma once

// CHAIN-1 (docs/todo_tool_chain.md §5.4): the viewer's live preview. One
// session per open file holds the decoded base at the preview resolution
// and a node-output cache keyed by the canonical hash of the chain prefix
// (plus the working size), so a slider on the last node re-runs one node,
// an insert re-runs from its position and a reorder re-runs from the first
// changed prefix. Sessions are bounded in number and bytes and expire when
// idle.

#include "adjustments/adjustment_document.hpp"
#include "adjustments/frame.hpp"
#include "adjustments/render_plan.hpp"
#include <chrono>
#include <cstdint>
#include <functional>
#include <list>
#include <memory>
#include <mutex>
#include <deque>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace MediaDedup::Adjustments
{
    struct PreviewRequest
    {
        std::string document_json;      // "" = the committed document
        int max_side = 2560;
        int quality = 85;
        std::string truncate_at_node_id; // render only the nodes before this one
        bool before = false;             // identity render
        std::string solo_lane_id;        // CHAIN-4: the lane alone over grey
        std::string overlay_lane_id;     // CHAIN-4: red tint where the lane's mask covers
        std::string focus_lane_id;       // lane thumbnail: dim and grey outside the lane's mask
        bool raw_pixels = false;         // PIPE-OPT-1: the frame as 8-bit pixels (PreviewResult.bgrx8), not a JPEG
    };

    struct PreviewResult
    {
        std::vector<uint8_t> jpeg;
        cv::Mat bgrx8; // PIPE-OPT-1: set in place of `jpeg` when the request asked for raw pixels (CV_8UC4)
        int width = 0;
        int height = 0;
        int render_ms = 0;
        Size base_full;     // full-resolution base (EXIF-oriented)
        Size display_full;  // full-resolution size of what the frame shows
        cv::Matx33d base_to_canvas = cv::Matx33d::eye(); // normalised base → frame pixels (3×3, CHAIN-7f)
        std::vector<std::string> pending_lanes; // CHAIN-5: lanes whose detected mask is still computing
        // PIPE-OPT-1: where render_ms went: "base", "resume" (the cached
        // prefix found and copied; its name carries how many nodes were
        // skipped), each node that ran, "store" (their outputs copied into
        // the cache), "fit" and "encode".
        RenderTimings timings;
    };

    // PIPE-OPT-1: hands a frame to a client on this machine as a POSIX
    // shared memory object, so nothing is encoded, sent or decoded. The
    // client unlinks the name once it has mapped it; a name nobody came
    // for is unlinked here once `kKeep` newer frames exist, and all of
    // them when the process ends.
    class SharedFrames
    {
    public:
        static constexpr size_t kKeep = 4;
        static SharedFrames &instance();
        ~SharedFrames();
        // False where shared memory cannot be used (or failed): send a JPEG.
        bool publish(const cv::Mat &bgrx8, std::string &name_out);
        // Names created and not yet unlinked here (tests).
        size_t pending() const;

    private:
        mutable std::mutex mutex_;
        std::deque<std::string> names_;
        uint64_t counter_ = 0;
    };

    class PreviewSession
    {
    public:
        // `base_bgr8` is the decoded base at the session resolution (longest
        // side <= the configured preview size); `base_full` the base's
        // full-resolution dimensions for display geometry.
        PreviewSession(std::string file_path, const cv::Mat &base_bgr8, Size base_full, size_t cache_bytes);

        const std::string &filePath() const { return file_path_; }
        std::chrono::steady_clock::time_point lastUsed() const { return last_used_; }
        void touch() { last_used_ = std::chrono::steady_clock::now(); }

        // Render `plan` (already compiled from the request's document, and
        // already truncated) at `max_side`. Serialised per session.
        // `raw_pixels`: fill `out.bgrx8` in place of `out.jpeg` (PIPE-OPT-1).
        bool render(const RenderPlan &plan, int max_side, int quality, PreviewResult &out, std::string &error,
                    const RenderPlan::RenderOptions &options = RenderPlan::RenderOptions(), bool raw_pixels = false);

        // The eyedropper: the mean colour (gamma sRGB, [0,1]) of a small
        // patch of `plan`'s output around a normalised base point. Rendered
        // at `max_side` without the node cache (the plan may be a spliced
        // one whose prefix hashes are not cache keys). False with `error`
        // when the point lies outside the rendered canvas.
        bool sample(const RenderPlan &plan, int max_side, double nx, double ny, AdjustmentTool::PickedColour &out,
                    std::string &error);

        // For tests and the debug overlay.
        size_t cachedFrames() const;
        size_t cachedBytes() const;
        int lastCacheHits() const { return last_cache_hits_; }

    private:
        struct Cached
        {
            Frame frame;
            std::list<std::string>::iterator lru;
            // PIPE-OPT-1, step 5: a picture from the node being changed
            // onward is passing: the next change makes another. It is
            // dropped once two renders of its view have gone by without
            // reading it. `scope` is the view (size and mode) it belongs
            // to, `used` that view's render count when it was last stored
            // or read; 0 = kept until the byte limit says otherwise.
            std::string scope;
            uint64_t used = 0;
            // A node's picture: the node's prefix hash. When room is
            // needed, a picture of a chain that is no longer the one being
            // rendered goes before any picture of the one that is.
            std::string hash;
        };
        std::string workingKey(const Frame &base_scaled) const;
        // `share`: keep the caller's pixels instead of a copy; the caller
        // must not change them afterwards.
        void put(const std::string &key, const Frame &frame, bool share = false, bool passing = false,
                 const std::string &hash = std::string());
        // Drops the passing pictures of the current view that went unread.
        void sweep();
        const Frame *get(const std::string &key);

        std::string file_path_;
        Frame base_;
        Size base_full_;
        size_t cache_limit_;
        size_t cache_bytes_ = 0;
        std::unordered_map<std::string, Cached> cache_;
        std::list<std::string> lru_;
        int last_cache_hits_ = 0;
        // PIPE-OPT-1, step 3: the last plan's node hashes, and the first
        // node that differed from the plan before it: the node being
        // changed, which a fused run stops in front of.
        std::vector<std::string> last_hashes_;
        size_t changing_node_ = static_cast<size_t>(-1);
        // Step 5: the view being rendered and how many renders each view has had.
        std::string scope_;
        std::unordered_set<std::string> live_; // the prefix hashes of the plan being rendered
        std::unordered_map<std::string, uint64_t> renders_;
        uint64_t now_ = 0;
        mutable std::mutex mutex_;
        std::chrono::steady_clock::time_point last_used_ = std::chrono::steady_clock::now();
    };

    class PreviewSessionManager
    {
    public:
        // Decodes a file's base for a session: BGR8 at (about) `max_side`,
        // and the full-resolution base dimensions. Empty Mat = failure.
        using BaseLoader = std::function<cv::Mat(const std::string &file_path, int max_side, Size &base_full)>;
        // The committed document of a file ("" when none).
        using DocumentLookup = std::function<std::string(const std::string &file_path)>;

        static PreviewSessionManager &instance();

        void configure(int max_sessions, size_t cache_bytes_per_session, int idle_seconds, int session_side,
                       BaseLoader loader, DocumentLookup documents);
        void reset();
        // FULLRES-1: run before a session's base is decoded (never for the
        // mask or signal services' own decodes): the place to make sure the
        // image the session should stand on exists — a RAW's developed
        // original — so live frames never run on a stand-in.
        using SessionPrepare = std::function<void(const std::string &file_path)>;
        void setSessionPrepare(SessionPrepare prepare);
        // CHAIN-5: the same decode the sessions use, for the mask service.
        cv::Mat loadBase(const std::string &file_path, int max_side, Size &base_full) const;

        enum class Outcome { Ok, Invalid, NotFound, Internal };
        struct Response
        {
            Outcome outcome = Outcome::Internal;
            std::string error;
            PreviewResult result;
        };
        Response render(const std::string &file_path, const PreviewRequest &request);

        // The eyedropper: pick the params of node `node_id` from a point
        // of the image (normalised base coordinates, as mask pins use). The
        // chain is rendered up to that node — the trunk before it, or the
        // trunk before its split plus the lane steps before it — the patch
        // under the point is read there, and the node's tool solves for it.
        struct PickResponse
        {
            Outcome outcome = Outcome::Internal;
            std::string error;
            std::vector<std::pair<std::string, double>> values;
            std::string note;
        };
        PickResponse pick(const std::string &file_path, const std::string &document_json, const std::string &node_id,
                          double nx, double ny);
        void release(const std::string &file_path);
        // Drop sessions idle longer than the configured limit.
        void expire();
        size_t sessionCount() const;

    private:
        PreviewSessionManager() = default;
        std::shared_ptr<PreviewSession> sessionFor(const std::string &file_path, std::string &error);

        mutable std::mutex mutex_;
        int max_sessions_ = 3;
        size_t cache_bytes_ = 384ull * 1024 * 1024;
        int idle_seconds_ = 120;
        int session_side_ = 2560;
        BaseLoader loader_;
        SessionPrepare prepare_;
        DocumentLookup documents_;
        std::unordered_map<std::string, std::shared_ptr<PreviewSession>> sessions_;
    };
}
