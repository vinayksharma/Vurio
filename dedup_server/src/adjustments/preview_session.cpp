#include <set>
#include "adjustments/preview_session.hpp"
#include <opencv2/imgproc.hpp>
#include <cstring>
#if defined(__APPLE__) || defined(__linux__)
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#endif
#include "adjustments/chain_engine.hpp"
#include "adjustments/tool_registry.hpp"
#include <Poco/Logger.h>
#include <algorithm>
#include <cmath>
#include <opencv2/imgproc.hpp>

namespace MediaDedup::Adjustments
{
    // ---- PIPE-OPT-1: frames in shared memory ---------------------------

    SharedFrames &SharedFrames::instance()
    {
        static SharedFrames frames;
        return frames;
    }

    size_t SharedFrames::pending() const
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return names_.size();
    }

#if defined(__APPLE__) || defined(__linux__)
    SharedFrames::~SharedFrames()
    {
        for (const std::string &name : names_)
            ::shm_unlink(name.c_str());
    }

    bool SharedFrames::publish(const cv::Mat &bgrx8, std::string &name_out)
    {
        if (bgrx8.empty() || bgrx8.type() != CV_8UC4)
            return false;
        const size_t row = static_cast<size_t>(bgrx8.cols) * 4;
        const size_t bytes = row * static_cast<size_t>(bgrx8.rows);
        std::string name;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            // macOS allows 31 characters: "/vurio." + pid + "." + count.
            name = "/vurio." + std::to_string(static_cast<long>(::getpid())) + "." + std::to_string(++counter_ % 100000000ull);
        }
        ::shm_unlink(name.c_str()); // a leftover of an earlier process with this pid
        int fd = ::shm_open(name.c_str(), O_CREAT | O_EXCL | O_RDWR, 0600);
        if (fd < 0)
            return false;
        bool ok = ::ftruncate(fd, static_cast<off_t>(bytes)) == 0;
        void *memory = ok ? ::mmap(nullptr, bytes, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0) : MAP_FAILED;
        ok = ok && memory != MAP_FAILED;
        if (ok)
        {
            auto *dst = static_cast<uint8_t *>(memory);
            if (bgrx8.isContinuous())
                std::memcpy(dst, bgrx8.data, bytes);
            else
                for (int y = 0; y < bgrx8.rows; ++y)
                    std::memcpy(dst + static_cast<size_t>(y) * row, bgrx8.ptr(y), row);
            ::munmap(memory, bytes);
        }
        ::close(fd);
        if (!ok)
        {
            ::shm_unlink(name.c_str());
            return false;
        }
        std::lock_guard<std::mutex> lock(mutex_);
        names_.push_back(name);
        // The client unlinks what it collects, so these usually fail with
        // "no such name"; they matter for a frame nobody came for.
        while (names_.size() > kKeep)
        {
            ::shm_unlink(names_.front().c_str());
            names_.pop_front();
        }
        name_out = name;
        return true;
    }
#else
    SharedFrames::~SharedFrames() = default;
    bool SharedFrames::publish(const cv::Mat &, std::string &) { return false; }
#endif

    namespace
    {
        Poco::Logger &log() { return Poco::Logger::get("PreviewSession"); }
    }

    // ------------------------------------------------------------ session

    PreviewSession::PreviewSession(std::string file_path, const cv::Mat &base_bgr8, Size base_full, size_t cache_bytes)
        : file_path_(std::move(file_path)), base_(ChainEngine::fromBgr8(base_bgr8)), base_full_(base_full),
          cache_limit_(cache_bytes)
    {
        if (base_full_.width <= 0 || base_full_.height <= 0)
            base_full_ = base_.size();
    }

    std::string PreviewSession::workingKey(const Frame &base_scaled) const
    {
        return "@" + std::to_string(base_scaled.width()) + "x" + std::to_string(base_scaled.height());
    }

    void PreviewSession::sweep()
    {
        for (auto it = cache_.begin(); it != cache_.end();)
        {
            const Cached &c = it->second;
            if (c.used != 0 && c.scope == scope_ && c.used + 2 <= now_)
            {
                cache_bytes_ -= c.frame.bytes();
                lru_.erase(c.lru);
                it = cache_.erase(it);
            }
            else
                ++it;
        }
    }

    void PreviewSession::put(const std::string &key, const Frame &frame, bool share, bool passing, const std::string &hash)
    {
        size_t bytes = frame.bytes();
        if (bytes == 0 || bytes > cache_limit_)
            return;
        auto it = cache_.find(key);
        if (it != cache_.end())
        {
            cache_bytes_ -= it->second.frame.bytes();
            lru_.erase(it->second.lru);
            cache_.erase(it);
        }
        while (cache_bytes_ + bytes > cache_limit_ && !lru_.empty())
        {
            // Step 5: the least recently used picture of a chain that is
            // not the one being rendered (the values a slider has left
            // behind); failing that, the least recently used of all. Plain
            // LRU threw out the rest size's pictures in front of a dragged
            // node, which the frame after the drag resumes from, to keep
            // the ones behind it, which nothing reads again.
            auto pick = std::prev(lru_.end());
            for (auto r = lru_.rbegin(); r != lru_.rend(); ++r)
            {
                auto c = cache_.find(*r);
                if (c != cache_.end() && !c->second.hash.empty() && !live_.count(c->second.hash))
                {
                    pick = std::prev(r.base());
                    break;
                }
            }
            auto victim = cache_.find(*pick);
            if (victim != cache_.end())
            {
                cache_bytes_ -= victim->second.frame.bytes();
                cache_.erase(victim);
            }
            lru_.erase(pick);
        }
        lru_.push_front(key);
        Cached c;
        c.frame.pixels = share ? frame.pixels : frame.pixels.clone();
        c.frame.base_to_canvas = frame.base_to_canvas;
        c.frame.domain = frame.domain;
        c.lru = lru_.begin();
        if (passing)
        {
            c.scope = scope_;
            c.used = now_;
        }
        c.hash = hash;
        cache_bytes_ += bytes;
        cache_.emplace(key, std::move(c));
    }

    const Frame *PreviewSession::get(const std::string &key)
    {
        auto it = cache_.find(key);
        if (it == cache_.end())
            return nullptr;
        lru_.splice(lru_.begin(), lru_, it->second.lru);
        if (it->second.used != 0 && it->second.scope == scope_)
            it->second.used = now_;
        return &it->second.frame;
    }

    bool PreviewSession::render(const RenderPlan &plan, int max_side, int quality, PreviewResult &out, std::string &error,
                                const RenderPlan::RenderOptions &options, bool raw_pixels)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        auto t0 = std::chrono::steady_clock::now();
        touch();
        if (base_.empty())
        {
            error = "preview session has no base image";
            return false;
        }

        // PIPE-OPT-1: every stage below is timed into the result.
        auto timings = std::make_shared<RenderTimings>();
        // The base at this request's working size, cached like any node.
        double scale = ChainEngine::workingScale(plan, base_.size(), max_side);
        Frame scaled;
        {
            StageTimer timer(timings.get(), "base");
            int sw = std::max(1, static_cast<int>(std::lround(base_.width() * scale)));
            int sh = std::max(1, static_cast<int>(std::lround(base_.height() * scale)));
            std::string base_key = "base@" + std::to_string(sw) + "x" + std::to_string(sh);
            if (const Frame *hit = get(base_key))
            {
                scaled.pixels = hit->pixels;
                scaled.domain = hit->domain;
            }
            else
            {
                scaled.pixels = base_.pixels;
                scaled.domain = base_.domain;
                scaled.base_to_canvas = base_.base_to_canvas;
                ChainEngine::scaleFrame(scaled, scale);
                if (scaled.pixels.data == base_.pixels.data)
                    scaled.pixels = base_.pixels; // scale 1: share, never mutated below before the clone
                put(base_key, scaled);
            }
            scaled.base_to_canvas = base_.base_to_canvas;
            if (std::fabs(scale - 1.0) > 1e-9)
                scaled.composeAffine(cv::Matx23d(static_cast<double>(scaled.width()) / base_.width(), 0, 0, 0,
                                                 static_cast<double>(scaled.height()) / base_.height(), 0));
        }
        // View modes change every node's output: their own cache lines.
        const std::string wk = workingKey(scaled) + (options.any() ? "|solo=" + options.solo_lane_id + "|ov=" + options.overlay_lane_id + "|fo=" + options.focus_lane_id : "");

        // Step 5: this view's render count, for the passing pictures.
        scope_ = wk;
        now_ = ++renders_[wk];
        live_.clear();
        for (const auto &n : plan.nodes())
            live_.insert(n.prefix_hash);

        // Longest cached prefix.
        const auto &nodes = plan.nodes();
        size_t start = 0;
        Frame frame;
        last_cache_hits_ = 0;
        const auto resume_from = std::chrono::steady_clock::now();
        for (size_t i = nodes.size(); i > 0; --i)
        {
            if (const Frame *hit = get(nodes[i - 1].prefix_hash + wk))
            {
                // PIPE-OPT-1, step 5: when every node is already rendered
                // nothing writes to this picture again (it is only fitted
                // and packed), so it is read where it lies; otherwise the
                // nodes still to run change it in place and need a copy.
                frame.pixels = i == nodes.size() ? hit->pixels : hit->pixels.clone();
                frame.base_to_canvas = hit->base_to_canvas;
                frame.domain = hit->domain;
                start = i;
                last_cache_hits_ = static_cast<int>(i);
                break;
            }
        }
        if (start == 0)
        {
            frame.pixels = scaled.pixels.clone();
            frame.base_to_canvas = scaled.base_to_canvas;
            frame.domain = scaled.domain;
        }
        timings->add("resume@" + std::to_string(start) + "/" + std::to_string(nodes.size()),
                     std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - resume_from).count());

        // CHAIN-5: a preview never waits for a detector; a lane whose mask
        // is still computing renders as a no-op and is reported, and nothing
        // from that node on is cached (the mask's arrival changes it).
        RenderPlan::RenderOptions opts = options;
        opts.file_path = file_path_;
        opts.inline_masks = false;
        opts.pending_lanes = std::make_shared<std::vector<std::string>>();
        opts.timings = timings;
        // PIPE-OPT-1: lanes are kept in the session's own cache, under the
        // same byte limit as the node outputs.
        struct SessionLaneCache final : LaneCache
        {
            PreviewSession &session;
            // Step 5: set while a node from the changed one onward runs.
            bool passing = false;
            explicit SessionLaneCache(PreviewSession &s) : session(s) {}
            // A lane's rendered steps are a whole picture each, and a
            // split has several: they are kept as half floats (half the
            // memory; the values are in [0, 1] or near it, where a half
            // float resolves far finer than the 8 bits a preview is
            // encoded to). Coverage is one channel and stays as it is.
            bool get(const std::string &key, cv::Mat &out) override
            {
                const Frame *hit = session.get(key);
                if (!hit)
                    return false;
                if (hit->pixels.depth() == CV_16F)
                    hit->pixels.convertTo(out, CV_32F);
                else
                    out = hit->pixels;
                return true;
            }
            void put(const std::string &key, const cv::Mat &pixels) override
            {
                Frame f;
                if (pixels.channels() == 3)
                    pixels.convertTo(f.pixels, CV_16F);
                else
                    f.pixels = pixels;
                // A split is keyed by the picture that enters it, so under
                // the changed node everything it keeps (its lanes' steps
                // and their coverage) is made again by the next change.
                // What is read again (a lane untouched by a change inside
                // the split) stays as long as it is read.
                session.put(key, f, /*share=*/true, passing);
            }
        } lane_cache(*this);
        opts.lane_cache = &lane_cache;
        opts.cache_scope = "lane" + wk;
        {
            // Which node is being changed: the first whose hash differs
            // from the last plan's. The same plan again changes nothing.
            std::vector<std::string> hashes;
            hashes.reserve(nodes.size());
            for (const auto &n : nodes)
                hashes.push_back(n.prefix_hash);
            if (!hashes.empty() && hashes != last_hashes_)
            {
                size_t d = 0;
                while (d < hashes.size() && d < last_hashes_.size() && hashes[d] == last_hashes_[d])
                    ++d;
                // The first chain a session sees is not a change to one:
                // all of it is kept, for the change that comes next.
                if (last_hashes_.empty())
                    d = static_cast<size_t>(-1);
                changing_node_ = d;
                last_hashes_ = std::move(hashes);
            }
            opts.fuse_break_before = changing_node_;
        }
        // Step 5: what the node being changed and the ones after it make
        // is made again by the next change, so of those only the finished
        // picture is kept (it costs no copy, and the same plan asked for
        // again reads it), marked as passing. Everything in front of the
        // changed node is kept as before: the next change resumes there.
        // Before, every tick of a drag stored each of them, and a run of
        // ticks pushed the rest-size pictures out of the cache, so the
        // frame after a drag started from the first node.
        lane_cache.passing = start >= changing_node_;
        double store_ms = 0;
        plan.render(frame, start, [&](size_t index, const Frame &after)
                    {
                        const bool last = index + 1 == nodes.size();
                        const bool passing = index >= changing_node_;
                        lane_cache.passing = index + 1 >= changing_node_;
                        if (!opts.pending_lanes->empty())
                            return;
                        if (passing && !last)
                            return;
                        const auto t = std::chrono::steady_clock::now();
                        // The last node's picture is not written to again
                        // (fitting makes a new one, packing only reads), so
                        // the cache keeps it without a copy.
                        put(nodes[index].prefix_hash + wk, after, /*share=*/last, passing, nodes[index].prefix_hash);
                        store_ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t).count();
                    }, opts);
        sweep();
        out.pending_lanes = *opts.pending_lanes;
        timings->add("store", store_ms);

        {
            StageTimer timer(timings.get(), "fit");
            ChainEngine::fitFrame(frame, max_side);
        }
        out.base_to_canvas = frame.base_to_canvas;
        out.jpeg.clear();
        out.bgrx8 = cv::Mat();
        if (raw_pixels)
        {
            // Four bytes a pixel: what the client's screen takes as it is.
            StageTimer timer(timings.get(), "pack");
            out.bgrx8 = ChainEngine::toBgrx8(frame);
        }
        else
        {
            StageTimer timer(timings.get(), "encode");
            out.jpeg = ChainEngine::encodeJpeg(frame, quality);
        }
        out.timings = *timings;
        // PIPE-OPT-1, step 1: every preview's stages, for whoever turns
        // debug logging on.
        if (log().debug())
            log().debug("preview of %s at %d took %d ms: %s; compiled to: %s", file_path_, max_side,
                        static_cast<int>(std::lround(timings->total())), timings->summary(), timings->plan);
        if (out.jpeg.empty() && out.bgrx8.empty())
        {
            error = "preview frame could not be encoded";
            return false;
        }
        out.width = frame.width();
        out.height = frame.height();
        out.base_full = base_full_;
        out.display_full = plan.displaySize(base_full_);
        out.render_ms = static_cast<int>(
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count());
        return true;
    }

    bool PreviewSession::sample(const RenderPlan &plan, int max_side, double nx, double ny,
                                AdjustmentTool::PickedColour &out, std::string &error)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        touch();
        if (base_.empty())
        {
            error = "preview session has no base image";
            return false;
        }
        double scale = ChainEngine::workingScale(plan, base_.size(), max_side);
        Frame frame;
        frame.pixels = base_.pixels;
        frame.domain = base_.domain;
        frame.base_to_canvas = base_.base_to_canvas;
        ChainEngine::scaleFrame(frame, scale);
        if (frame.pixels.data == base_.pixels.data)
            frame.pixels = base_.pixels.clone(); // the nodes write in place
        frame.base_to_canvas = base_.base_to_canvas;
        if (std::fabs(scale - 1.0) > 1e-9)
            frame.composeAffine(cv::Matx23d(static_cast<double>(frame.width()) / base_.width(), 0, 0, 0,
                                            static_cast<double>(frame.height()) / base_.height(), 0));

        // Like a preview frame: a lane whose detected mask is still
        // computing is a no-op rather than a wait.
        RenderPlan::RenderOptions opts;
        opts.file_path = file_path_;
        opts.inline_masks = false;
        opts.pending_lanes = std::make_shared<std::vector<std::string>>();
        plan.render(frame, 0, nullptr, opts);

        cv::Point2d p = frame.project(nx, ny);
        int cx = static_cast<int>(std::floor(p.x)), cy = static_cast<int>(std::floor(p.y));
        if (frame.empty() || cx < 0 || cy < 0 || cx >= frame.width() || cy >= frame.height())
        {
            error = "That point is outside the picture at this step of the chain";
            return false;
        }
        // About half a percent of the shorter side each way: big enough to
        // average out noise and JPEG grain, small enough to stay on the
        // thing that was clicked.
        int radius = std::max(2, static_cast<int>(std::lround(frame.pixelScale() * 0.005)));
        cv::Rect patch(cx - radius, cy - radius, 2 * radius + 1, 2 * radius + 1);
        patch &= cv::Rect(0, 0, frame.width(), frame.height());
        // PIPE-COMPILE-1 §4: a pick is an encoded colour. The patch is
        // copied, so a picture shared with the cache is left as it is.
        Frame picked;
        picked.pixels = frame.pixels(patch).clone();
        picked.domain = frame.domain;
        ChainEngine::ensure(picked, Frame::Domain::Encoded);
        cv::Scalar mean = cv::mean(picked.pixels);
        out.b = mean[0];
        out.g = mean[1];
        out.r = mean[2];
        return true;
    }

    size_t PreviewSession::cachedFrames() const
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return cache_.size();
    }

    size_t PreviewSession::cachedBytes() const
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return cache_bytes_;
    }

    // ------------------------------------------------------------ manager

    PreviewSessionManager &PreviewSessionManager::instance()
    {
        static PreviewSessionManager m;
        return m;
    }

    cv::Mat PreviewSessionManager::loadBase(const std::string &file_path, int max_side, Size &base_full) const
    {
        BaseLoader loader;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            loader = loader_;
        }
        base_full = {};
        if (!loader)
            return {};
        return loader(file_path, max_side, base_full);
    }

    void PreviewSessionManager::configure(int max_sessions, size_t cache_bytes_per_session, int idle_seconds,
                                          int session_side, BaseLoader loader, DocumentLookup documents)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        max_sessions_ = std::max(1, max_sessions);
        cache_bytes_ = cache_bytes_per_session;
        idle_seconds_ = std::max(1, idle_seconds);
        session_side_ = std::max(256, session_side);
        loader_ = std::move(loader);
        documents_ = std::move(documents);
        sessions_.clear();
    }

    void PreviewSessionManager::setSessionPrepare(SessionPrepare prepare)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        prepare_ = std::move(prepare);
    }

    void PreviewSessionManager::reset()
    {
        std::lock_guard<std::mutex> lock(mutex_);
        sessions_.clear();
        prepare_ = nullptr;
        loader_ = nullptr;
        documents_ = nullptr;
    }

    size_t PreviewSessionManager::sessionCount() const
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return sessions_.size();
    }

    std::shared_ptr<PreviewSession> PreviewSessionManager::sessionFor(const std::string &file_path, std::string &error)
    {
        BaseLoader loader;
        SessionPrepare prepare;
        int side;
        size_t cache_bytes;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            auto it = sessions_.find(file_path);
            if (it != sessions_.end())
            {
                it->second->touch();
                return it->second;
            }
            loader = loader_;
            prepare = prepare_;
            side = session_side_;
            cache_bytes = cache_bytes_;
        }
        if (!loader)
        {
            error = "preview sessions are not configured";
            return nullptr;
        }
        if (prepare)
            prepare(file_path);
        Size base_full;
        cv::Mat base = loader(file_path, side, base_full);
        if (base.empty())
        {
            error = "the image could not be decoded for preview: " + file_path;
            return nullptr;
        }
        // Sessions hold the base at the preview size at most.
        if (std::max(base.cols, base.rows) > side)
        {
            double s = static_cast<double>(side) / std::max(base.cols, base.rows);
            cv::Mat small;
            cv::resize(base, small, cv::Size(std::max(1, static_cast<int>(std::lround(base.cols * s))),
                                             std::max(1, static_cast<int>(std::lround(base.rows * s)))),
                       0, 0, cv::INTER_AREA);
            base = small;
        }
        auto session = std::make_shared<PreviewSession>(file_path, base, base_full, cache_bytes);
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = sessions_.find(file_path);
        if (it != sessions_.end())
            return it->second; // raced: keep the first
        while (static_cast<int>(sessions_.size()) >= max_sessions_)
        {
            auto oldest = std::min_element(sessions_.begin(), sessions_.end(), [](const auto &a, const auto &b)
                                           { return a.second->lastUsed() < b.second->lastUsed(); });
            if (oldest == sessions_.end())
                break;
            sessions_.erase(oldest);
        }
        sessions_[file_path] = session;
        log().debug("Preview session opened for %s (%dx%d)", file_path, base.cols, base.rows);
        return session;
    }

    PreviewSessionManager::Response PreviewSessionManager::render(const std::string &file_path,
                                                                  const PreviewRequest &request)
    {
        Response response;
        expire();
        std::string error;
        auto session = sessionFor(file_path, error);
        if (!session)
        {
            response.outcome = Outcome::NotFound;
            response.error = error;
            return response;
        }

        RenderPlan plan;
        if (!request.before)
        {
            std::string text = request.document_json;
            if (text.empty())
            {
                DocumentLookup documents;
                {
                    std::lock_guard<std::mutex> lock(mutex_);
                    documents = documents_;
                }
                if (documents)
                    text = documents(file_path);
            }
            if (!text.empty())
            {
                AdjustmentDocument doc;
                std::set<std::string> viewed;
                if (!request.solo_lane_id.empty())
                    viewed.insert(request.solo_lane_id);
                if (!request.overlay_lane_id.empty())
                    viewed.insert(request.overlay_lane_id);
                if (!request.focus_lane_id.empty())
                    viewed.insert(request.focus_lane_id);
                if (!AdjustmentDocument::parse(text, doc, error) ||
                    !doc.compile(ToolRegistry::instance(), plan, error, viewed))
                {
                    response.outcome = Outcome::Invalid;
                    response.error = error;
                    return response;
                }
                // Validation needs the full base; a plan that fails it is
                // still rendered (the client previews candidates before it
                // commits them) unless it cannot be rendered at all.
                if (!request.truncate_at_node_id.empty())
                {
                    // Nodes before the named one, by document position: the
                    // node itself may be identity or disabled and so absent
                    // from the plan.
                    size_t doc_index = doc.chain.size();
                    for (size_t i = 0; i < doc.chain.size(); ++i)
                        if (doc.chain[i].is_object() && doc.chain[i].value("id", std::string()) == request.truncate_at_node_id)
                        {
                            doc_index = i;
                            break;
                        }
                    size_t count = 0;
                    for (const auto &n : plan.nodes())
                        if (n.doc_index < doc_index)
                            ++count;
                    plan = plan.prefix(count);
                }
            }
        }

        RenderPlan::RenderOptions options;
        options.solo_lane_id = request.solo_lane_id;
        options.overlay_lane_id = request.overlay_lane_id;
        options.focus_lane_id = request.focus_lane_id;
        if (!session->render(plan, request.max_side > 0 ? request.max_side : 2560,
                             request.quality > 0 ? request.quality : 85, response.result, error, options,
                             request.raw_pixels))
        {
            response.outcome = Outcome::Internal;
            response.error = error;
            return response;
        }
        response.outcome = Outcome::Ok;
        return response;
    }

    namespace
    {
        // The plan whose output is the input of document node `id`: the
        // nodes before it in its own chain, preceded — for a lane step — by
        // everything before its split. `plan` is `chain` compiled (identity
        // and disabled nodes are absent from it, hence the doc_index match).
        bool inputPlan(const nlohmann::json &chain, const RenderPlan &plan, const std::string &id,
                       RenderPlan &out, std::string &tool_id)
        {
            if (!chain.is_array())
                return false;
            auto before = [&plan](size_t doc_index)
            {
                size_t count = 0;
                for (const auto &n : plan.nodes())
                    if (n.doc_index < doc_index)
                        ++count;
                return plan.prefix(count);
            };
            for (size_t i = 0; i < chain.size(); ++i)
            {
                const auto &node = chain[i];
                if (!node.is_object())
                    continue;
                if (node.value("id", std::string()) == id)
                {
                    out = before(i);
                    tool_id = node.value("tool", std::string());
                    return true;
                }
                if (!node.contains("lanes") || !node["lanes"].is_array())
                    continue;
                for (const auto &lane : node["lanes"])
                {
                    if (!lane.is_object())
                        continue;
                    // The lane's compiled steps, when the lane made it into
                    // the plan (one that does nothing is dropped).
                    static const RenderPlan empty;
                    const RenderPlan *steps = &empty;
                    for (const auto &n : plan.nodes())
                        if (n.doc_index == i)
                            for (const auto &l : n.lanes)
                                if (l.id == lane.value("id", std::string()) && l.steps)
                                    steps = l.steps.get();
                    RenderPlan inner;
                    if (inputPlan(lane.value("steps", nlohmann::json::array()), *steps, id, inner, tool_id))
                    {
                        out = before(i);
                        out.append(inner);
                        return true;
                    }
                }
            }
            return false;
        }
    }

    PreviewSessionManager::PickResponse PreviewSessionManager::pick(const std::string &file_path,
                                                                    const std::string &document_json,
                                                                    const std::string &node_id, double nx, double ny)
    {
        PickResponse response;
        expire();
        std::string error;
        AdjustmentDocument doc;
        RenderPlan plan;
        if (!AdjustmentDocument::parse(document_json, doc, error) ||
            !doc.compile(ToolRegistry::instance(), plan, error))
        {
            response.outcome = Outcome::Invalid;
            response.error = error;
            return response;
        }
        RenderPlan input;
        std::string tool_id;
        if (!inputPlan(doc.chain, plan, node_id, input, tool_id))
        {
            response.outcome = Outcome::Invalid;
            response.error = "no node " + node_id + " in the chain";
            return response;
        }
        const AdjustmentTool *tool = ToolRegistry::instance().find(tool_id);
        if (!tool || tool->descriptor().pick_hint.empty())
        {
            response.outcome = Outcome::Invalid;
            response.error = "this tool has no eyedropper";
            return response;
        }
        auto session = sessionFor(file_path, error);
        if (!session)
        {
            response.outcome = Outcome::NotFound;
            response.error = error;
            return response;
        }
        AdjustmentTool::PickedColour colour;
        // The patch is a few pixels wide either way; the dragging size is
        // plenty and keeps a long prefix quick.
        if (!session->sample(input, 1280, nx, ny, colour, error) ||
            !tool->pick(colour, response.values, response.note, error))
        {
            response.outcome = Outcome::Invalid;
            response.error = error;
            return response;
        }
        response.outcome = Outcome::Ok;
        return response;
    }

    void PreviewSessionManager::release(const std::string &file_path)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        sessions_.erase(file_path);
    }

    void PreviewSessionManager::expire()
    {
        std::lock_guard<std::mutex> lock(mutex_);
        auto now = std::chrono::steady_clock::now();
        for (auto it = sessions_.begin(); it != sessions_.end();)
        {
            if (now - it->second->lastUsed() > std::chrono::seconds(idle_seconds_))
                it = sessions_.erase(it);
            else
                ++it;
        }
    }
}
