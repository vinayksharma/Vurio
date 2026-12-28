// CHAIN-1 (docs/todo_tool_chain.md §5.4, §12): the live-preview session —
// a decoded base plus a node-output cache keyed by chain prefix — and the
// manager that owns sessions per file. Synthetic base, no files, no gRPC.

#include <gtest/gtest.h>
#include <chrono>
#include <thread>
#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>
#include <set>
#include <string>

#include "adjustments/lut3d.hpp"
#include "adjustments/adjustment_document.hpp"
#include "adjustments/chain_engine.hpp"
#include "adjustments/preview_session.hpp"
#include "adjustments/tool_registry.hpp"

using namespace MediaDedup::Adjustments;
using nlohmann::json;

namespace
{
    cv::Mat base(int w = 2000, int h = 1500)
    {
        cv::Mat img(h, w, CV_8UC3, cv::Scalar(40, 90, 200));
        cv::rectangle(img, cv::Rect(w / 10, h / 10, w / 3, h / 4), cv::Scalar(220, 30, 30), cv::FILLED);
        return img;
    }

    std::string docText(const json &chain)
    {
        json j = {{"format", "vurio-adjustments"}, {"version", 2}, {"chain", chain}};
        return j.dump();
    }

    json rotate(int turns, double angle = 0, const char *id = "rotate01")
    {
        return {{"id", id}, {"tool", "rotate"}, {"params", {{"version", 1}, {"quarter_turns", turns}, {"angle", angle}}}};
    }

    json crop(double l, double t, double w, double h, const char *id = "cropnode")
    {
        return {{"id", id}, {"tool", "crop"}, {"params", {{"version", 1}, {"left", l}, {"top", t}, {"width", w}, {"height", h}}}};
    }

    RenderPlan compile(const json &chain)
    {
        AdjustmentDocument doc;
        std::string error;
        EXPECT_TRUE(AdjustmentDocument::parse(docText(chain), doc, error)) << error;
        RenderPlan plan;
        EXPECT_TRUE(doc.compile(ToolRegistry::instance(), plan, error)) << error;
        return plan;
    }
}

TEST(PreviewSessionTest, RendersFramesAndReusesCachedPrefixes)
{
    PreviewSession session("/x/a.jpg", base(), Size{6000, 4500}, 256ull * 1024 * 1024);
    PreviewResult out;
    std::string error;

    // Identity: the base at the requested size.
    ASSERT_TRUE(session.render(RenderPlan::identity(), 1280, 85, out, error)) << error;
    EXPECT_EQ(out.width, 1280);
    EXPECT_EQ(out.height, 960);
    EXPECT_FALSE(out.jpeg.empty());
    EXPECT_DOUBLE_EQ(out.base_full.width, 6000);
    EXPECT_DOUBLE_EQ(out.display_full.width, 6000);

    // Two nodes: both get cached.
    RenderPlan plan = compile(json::array({rotate(1), crop(0.1, 0.1, 0.5, 0.5)}));
    ASSERT_TRUE(session.render(plan, 1280, 85, out, error)) << error;
    EXPECT_EQ(session.lastCacheHits(), 0);
    size_t frames_after_first = session.cachedFrames();
    EXPECT_GE(frames_after_first, 3u) << "base + two node outputs";
    Size predicted = plan.displaySize({6000, 4500});
    EXPECT_DOUBLE_EQ(out.display_full.width, predicted.width);
    EXPECT_NEAR(static_cast<double>(out.width) / out.height, predicted.width / predicted.height, 0.01);

    // Same chain again: the whole prefix is a hit.
    ASSERT_TRUE(session.render(plan, 1280, 85, out, error)) << error;
    EXPECT_EQ(session.lastCacheHits(), 2);

    // Change the last node: the first node's output is reused.
    RenderPlan changed = compile(json::array({rotate(1), crop(0.2, 0.2, 0.5, 0.5)}));
    ASSERT_TRUE(session.render(changed, 1280, 85, out, error)) << error;
    EXPECT_EQ(session.lastCacheHits(), 1);

    // Reorder: nothing shared.
    RenderPlan reordered = compile(json::array({crop(0.2, 0.2, 0.5, 0.5), rotate(1)}));
    ASSERT_TRUE(session.render(reordered, 1280, 85, out, error)) << error;
    EXPECT_EQ(session.lastCacheHits(), 0);

    // Another working size is another cache line, not a wrong hit.
    ASSERT_TRUE(session.render(plan, 640, 85, out, error)) << error;
    EXPECT_EQ(std::max(out.width, out.height), 640) << "the turned crop is portrait";
    EXPECT_EQ(session.lastCacheHits(), 0);
    EXPECT_GT(out.render_ms, -1);
}

// PIPE-OPT-1, step 5: a drag at the drag size must not push the rest
// size's pictures out, or the frame after the drag starts from nothing.
TEST(PreviewSessionTest, TheFrameAfterADragResumesInFrontOfTheChangedNode)
{
    // Room for the rest size's five 2000x1500 float pictures (36 MB each)
    // and little else: 60 ticks of three 8 MB pictures would not fit.
    PreviewSession session("/x/a.jpg", base(), Size{2000, 1500}, 230ull * 1024 * 1024);
    PreviewResult out;
    std::string error;
    auto chain = [](double angle) {
        auto sharpen = [](const char *id, double amount) {
            return json{{"id", id}, {"tool", "sharpen"}, {"params", {{"version", 1}, {"amount", amount}}}};
        };
        return compile(json::array({sharpen("node_a", 0.2), sharpen("node_b", 0.3), sharpen("node_c", angle / 10.0),
                                    sharpen("node_d", 0.4)}));
    };
    // At rest: every node's picture is kept.
    ASSERT_TRUE(session.render(chain(3.0), 2000, 85, out, error)) << error;
    // A long drag of the third node at the drag size.
    for (int tick = 0; tick < 60; ++tick)
    {
        ASSERT_TRUE(session.render(chain(3.0 + 0.01 * (tick + 1)), 960, 85, out, error)) << error;
        if (tick > 0)
            EXPECT_EQ(session.lastCacheHits(), 2) << "tick " << tick << " resumes in front of the node being dragged";
    }
    size_t during = session.cachedFrames();
    EXPECT_LE(during, 12u) << "a tick leaves its finished picture, not one per node, and old ticks are dropped";
    // Letting go: the same chain at the rest size resumes where the drag did.
    ASSERT_TRUE(session.render(chain(3.0 + 0.01 * 60), 2000, 85, out, error)) << error;
    EXPECT_EQ(session.lastCacheHits(), 2) << "the rest size's pictures in front of the dragged node were kept";
    // The same plan again reads its finished picture.
    ASSERT_TRUE(session.render(chain(3.0 + 0.01 * 60), 2000, 85, out, error)) << error;
    EXPECT_EQ(session.lastCacheHits(), 4);
    // Before and back: the finished picture outlives one other render of its view.
    ASSERT_TRUE(session.render(RenderPlan::identity(), 2000, 85, out, error)) << error;
    ASSERT_TRUE(session.render(chain(3.0 + 0.01 * 60), 2000, 85, out, error)) << error;
    EXPECT_EQ(session.lastCacheHits(), 4);
    EXPECT_LE(session.cachedBytes(), 230ull * 1024 * 1024);
}

TEST(PreviewSessionTest, CacheStaysWithinItsByteLimit)
{
    // A limit that holds roughly one 1280x960 float frame (~14.7 MB).
    PreviewSession session("/x/a.jpg", base(), Size{2000, 1500}, 20ull * 1024 * 1024);
    PreviewResult out;
    std::string error;
    RenderPlan plan = compile(json::array({rotate(1), crop(0.1, 0.1, 0.5, 0.5)}));
    ASSERT_TRUE(session.render(plan, 1280, 85, out, error)) << error;
    EXPECT_LE(session.cachedBytes(), 20ull * 1024 * 1024);
}

// FULLRES-1: a session's base is made ready first (a RAW's developed
// original), and a session standing on a stand-in gives way when the real
// base lands (release): the next frame decodes again.
TEST(PreviewSessionTest, SessionBaseIsPreparedFirstAndReplacedOnRelease)
{
    auto &mgr = PreviewSessionManager::instance();
    std::vector<std::string> order;
    mgr.configure(2, 64ull * 1024 * 1024, 60, 1280,
                  [&](const std::string &path, int, Size &full) -> cv::Mat
                  {
                      order.push_back("load " + path);
                      full = {4000, 3000};
                      return base();
                  },
                  [](const std::string &) { return std::string(); });
    mgr.setSessionPrepare([&](const std::string &path) { order.push_back("prepare " + path); });

    PreviewRequest req;
    req.document_json = docText(json::array({rotate(1)}));
    req.max_side = 640;
    ASSERT_EQ(mgr.render("/a.raf", req).outcome, PreviewSessionManager::Outcome::Ok);
    ASSERT_EQ(order.size(), 2u);
    EXPECT_EQ(order[0], "prepare /a.raf");
    EXPECT_EQ(order[1], "load /a.raf");

    // Frames of a live session prepare and decode nothing.
    ASSERT_EQ(mgr.render("/a.raf", req).outcome, PreviewSessionManager::Outcome::Ok);
    EXPECT_EQ(order.size(), 2u);

    // The mask and signal services' own decode does not prepare (no develop
    // for a strip's worth of scene signals).
    Size full;
    mgr.loadBase("/b.raf", 512, full);
    ASSERT_EQ(order.size(), 3u);
    EXPECT_EQ(order[2], "load /b.raf");

    // The developed original landed: the session is dropped, the next frame
    // stands on the new base.
    mgr.release("/a.raf");
    ASSERT_EQ(mgr.render("/a.raf", req).outcome, PreviewSessionManager::Outcome::Ok);
    ASSERT_EQ(order.size(), 5u);
    EXPECT_EQ(order[3], "prepare /a.raf");
    EXPECT_EQ(order[4], "load /a.raf");

    mgr.reset();
}

TEST(PreviewSessionTest, ManagerCreatesTruncatesExpiresAndRefuses)
{
    auto &mgr = PreviewSessionManager::instance();
    int loads = 0;
    mgr.configure(2, 64ull * 1024 * 1024, 1, 1280,
                  [&](const std::string &path, int, Size &full) -> cv::Mat
                  {
                      ++loads;
                      if (path == "/missing.jpg")
                          return {};
                      full = {4000, 3000};
                      return base();
                  },
                  [](const std::string &) { return std::string(); });

    PreviewRequest req;
    req.document_json = docText(json::array({rotate(1), crop(0.1, 0.1, 0.5, 0.5)}));
    req.max_side = 640;
    auto r = mgr.render("/a.jpg", req);
    ASSERT_EQ(r.outcome, PreviewSessionManager::Outcome::Ok) << r.error;
    EXPECT_EQ(loads, 1);
    EXPECT_EQ(std::max(r.result.width, r.result.height), 640);
    EXPECT_DOUBLE_EQ(r.result.base_full.width, 4000);

    // The base is decoded once per session.
    r = mgr.render("/a.jpg", req);
    EXPECT_EQ(loads, 1);

    // Crop editing: the frame is the canvas the crop receives (turned base).
    PreviewRequest truncated = req;
    truncated.truncate_at_node_id = "cropnode";
    r = mgr.render("/a.jpg", truncated);
    ASSERT_EQ(r.outcome, PreviewSessionManager::Outcome::Ok) << r.error;
    EXPECT_LT(r.result.width, r.result.height) << "a turned 4:3 is portrait";
    EXPECT_DOUBLE_EQ(r.result.display_full.width, 3000);

    // Before/after: the base.
    PreviewRequest before = req;
    before.before = true;
    r = mgr.render("/a.jpg", before);
    ASSERT_EQ(r.outcome, PreviewSessionManager::Outcome::Ok);
    EXPECT_GT(r.result.width, r.result.height);

    // A document the engine refuses.
    PreviewRequest bad = req;
    bad.document_json = docText(json::array({{{"tool", "exposure"}, {"params", {{"version", 1}, {"ev", 99}}}}}));
    r = mgr.render("/a.jpg", bad);
    EXPECT_EQ(r.outcome, PreviewSessionManager::Outcome::Invalid);

    // A file that cannot be decoded.
    r = mgr.render("/missing.jpg", req);
    EXPECT_EQ(r.outcome, PreviewSessionManager::Outcome::NotFound);

    // Session cap: the least recently used goes.
    ASSERT_EQ(mgr.render("/b.jpg", req).outcome, PreviewSessionManager::Outcome::Ok);
    ASSERT_EQ(mgr.render("/c.jpg", req).outcome, PreviewSessionManager::Outcome::Ok);
    EXPECT_EQ(mgr.sessionCount(), 2u);
    int loads_before = loads;
    ASSERT_EQ(mgr.render("/a.jpg", req).outcome, PreviewSessionManager::Outcome::Ok);
    EXPECT_EQ(loads, loads_before + 1) << "/a.jpg was evicted and decoded again";

    mgr.release("/a.jpg");
    EXPECT_EQ(mgr.sessionCount(), 1u);

    // The eyedropper reads the colour ENTERING the picked node. The base
    // is BGR (40, 90, 200) with a (220, 30, 30) rectangle at 10–43 % × 10–35 %.
    {
        auto wb = [](const char *id) { return json{{"id", id}, {"tool", "white_balance"}, {"params", {{"version", 2}}}}; };
        auto value = [](const PreviewSessionManager::PickResponse &p, const char *id)
        {
            for (const auto &v : p.values)
                if (v.first == id)
                    return v.second;
            return 99.0;
        };
        // On the trunk, after a quarter turn: the base point still lands on
        // the same part of the picture (red-orange background → cooled).
        std::string trunk = docText(json::array({rotate(1), wb("wbtrunk1")}));
        auto p = mgr.pick("/a.jpg", trunk, "wbtrunk1", 0.8, 0.8);
        ASSERT_EQ(p.outcome, PreviewSessionManager::Outcome::Ok) << p.error;
        EXPECT_LT(value(p, "temperature"), 0);
        // …and inside the blue rectangle it warms instead.
        p = mgr.pick("/a.jpg", trunk, "wbtrunk1", 0.2, 0.2);
        ASSERT_EQ(p.outcome, PreviewSessionManager::Outcome::Ok) << p.error;
        EXPECT_GT(value(p, "temperature"), 0);

        // What comes AFTER the node does not count; what comes before does:
        // a monochrome ahead of it leaves nothing to correct.
        json mono = {{"id", "mononode"}, {"tool", "monochrome"}, {"params", {{"version", 1}}}};
        p = mgr.pick("/a.jpg", docText(json::array({wb("wbfirst1"), mono})), "wbfirst1", 0.8, 0.8);
        ASSERT_EQ(p.outcome, PreviewSessionManager::Outcome::Ok) << p.error;
        EXPECT_LT(value(p, "temperature"), 0);
        p = mgr.pick("/a.jpg", docText(json::array({mono, wb("wblast01")})), "wblast01", 0.8, 0.8);
        ASSERT_EQ(p.outcome, PreviewSessionManager::Outcome::Ok) << p.error;
        EXPECT_NEAR(value(p, "temperature"), 0, 0.011);
        EXPECT_NEAR(value(p, "tint"), 0, 0.011);

        // A lane step sees the lane steps before it.
        json lane = {{"id", "lane0001"}, {"name", "Lane 1"}, {"mask", {{"components", json::array({{{"source", "full"}}})}}},
                     {"merge", {{"blend", "normal"}, {"strength", 1}}}, {"steps", json::array({mono, wb("wblane01")})}};
        json split = {{"id", "splitnod"}, {"tool", "split"}, {"params", json::object()}, {"lanes", json::array({lane})}};
        p = mgr.pick("/a.jpg", docText(json::array({split})), "wblane01", 0.8, 0.8);
        ASSERT_EQ(p.outcome, PreviewSessionManager::Outcome::Ok) << p.error;
        EXPECT_NEAR(value(p, "temperature"), 0, 0.011);

        // Refusals: no such node, a tool without an eyedropper.
        EXPECT_EQ(mgr.pick("/a.jpg", trunk, "nosuchid", 0.5, 0.5).outcome, PreviewSessionManager::Outcome::Invalid);
        EXPECT_EQ(mgr.pick("/a.jpg", trunk, "rotate01", 0.5, 0.5).outcome, PreviewSessionManager::Outcome::Invalid);
        mgr.release("/a.jpg");
    }

    // Idle expiry (1 s configured).
    std::this_thread::sleep_for(std::chrono::milliseconds(1100));
    mgr.expire();
    EXPECT_EQ(mgr.sessionCount(), 0u);
    mgr.reset();
}

// PIPE-OPT-1, step 1: where a preview's time goes. Not a test of
// behaviour: it prints a table, so it is disabled and run by hand:
//
//   ./bin/all_unit_tests --gtest_also_run_disabled_tests --gtest_filter='PipelineBench.*'
//
// It runs on a synthetic picture, and on real ones when VURIO_BENCH_DIR
// names a folder of images (they are only read). VURIO_BENCH_PHOTOS caps
// how many are used (3), VURIO_BENCH_SIDE is the preview's long side
// (2560, the server's default).
#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <map>
#include <opencv2/core.hpp>

namespace
{
    json tool(const char *id, const char *name, json params)
    {
        params["version"] = std::string(name) == "white_balance" ? 2 : 1;
        return {{"id", id}, {"tool", name}, {"params", params}};
    }

    json lane(const char *id, const char *source, json mask_params, json steps)
    {
        return {{"id", id}, {"name", id},
                {"mask", {{"components", json::array({{{"source", source}, {"params", mask_params}}})}, {"feather", 0.05}}},
                {"steps", steps},
                {"merge", {{"blend", "normal"}, {"strength", 1.0}}}};
    }

    struct BenchChain
    {
        std::string name;
        // The chain with `ev` as the value of the step being dragged.
        std::function<json(double ev)> build;
        std::string dragged; // what `ev` moves, for the table
    };

    std::vector<BenchChain> benchChains()
    {
        auto colour = [](double first, double last)
        {
            return json::array({tool("c1", "exposure", {{"ev", first}}),
                                tool("c2", "bright_contrast", {{"brightness", 0.05}, {"contrast", 0.2}}),
                                tool("c3", "white_balance", {{"temperature", 0.1}, {"tint", 0.02}}),
                                tool("c4", "saturation", {{"amount", 0.2}}),
                                tool("c5", "hue", {{"degrees", 8}}),
                                tool("c6", "gamma", {{"gamma", 1.0 + last}})});
        };
        auto split = [](double ev)
        {
            return json::array(
                {tool("s0", "exposure", {{"ev", 0.2}}),
                 {{"id", "split1"}, {"tool", "split"}, {"lanes", json::array({
                      lane("sky", "linear", {{"x0", 0.5}, {"y0", 0.1}, {"x1", 0.5}, {"y1", 0.5}},
                           json::array({tool("l1a", "exposure", {{"ev", ev}}), tool("l1b", "saturation", {{"amount", 0.3}})})),
                      lane("centre", "radial", {{"cx", 0.5}, {"cy", 0.5}, {"rx", 0.3}, {"ry", 0.3}},
                           json::array({tool("l2a", "bright_contrast", {{"brightness", 0.03}, {"contrast", 0.25}})})),
                      lane("ground", "linear", {{"x0", 0.5}, {"y0", 0.9}, {"x1", 0.5}, {"y1", 0.5}},
                           json::array({tool("l3a", "clarity", {{"amount", 0.4}})}))})}},
                 tool("s9", "vignette", {{"amount", -0.3}})});
        };
        auto nested = [](double ev)
        {
            return json::array(
                {{{"id", "outer"}, {"tool", "split"}, {"lanes", json::array({
                      lane("sky", "linear", {{"x0", 0.5}, {"y0", 0.1}, {"x1", 0.5}, {"y1", 0.5}},
                           json::array({tool("n1", "exposure", {{"ev", -0.3}}),
                                        {{"id", "inner"}, {"tool", "split"}, {"lanes", json::array({
                                             lane("grad", "radial", {{"cx", 0.3}, {"cy", 0.3}, {"rx", 0.3}, {"ry", 0.2}},
                                                  json::array({tool("n2", "saturation", {{"amount", ev}})}))})}}})),
                      lane("rest", "radial", {{"cx", 0.5}, {"cy", 0.7}, {"rx", 0.4}, {"ry", 0.3}},
                           json::array({tool("n3", "clarity", {{"amount", 0.3}})}))})}}});
        };
        return {
            {"colour x6", [colour](double ev) { return colour(0.2, ev); }, "last step"},
            {"colour x6", [colour](double ev) { return colour(ev, 0.1); }, "first step"},
            {"detail", [](double ev) { return json::array({tool("d1", "exposure", {{"ev", 0.1}}), tool("d2", "clarity", {{"amount", 0.4}}),
                                                           tool("d3", "sharpen", {{"amount", 0.8 + ev}})}); }, "last step"},
            {"denoise", [](double ev) { return json::array({tool("e1", "denoise", {{"luminance", 0.3}, {"color", 0.4}}),
                                                            tool("e2", "exposure", {{"ev", ev}})}); }, "last step"},
            {"split, 3 lanes", split, "a step in lane 1"},
            {"nested split", nested, "a step in the inner lane"},
            // PIPE-FIX-1: lanes that reach a small part of the picture.
            {"small lanes", [](double ev) {
                 auto small = [&](const char *id, double cx, json steps) {
                     return json{{"id", id}, {"name", id},
                                 {"mask", {{"components", json::array({{{"source", "radial"}, {"params", {{"cx", cx}, {"cy", 0.5}, {"rx", 0.12}, {"ry", 0.15}}}}})}, {"feather", 0.0}}},
                                 {"steps", steps}, {"merge", {{"blend", "normal"}, {"strength", 1.0}}}};
                 };
                 return json::array({{{"id", "smsplit"}, {"tool", "split"}, {"lanes", json::array({
                     small("sm1", 0.25, json::array({tool("g1", "exposure", {{"ev", ev}}), tool("g2", "saturation", {{"amount", 0.3}})})),
                     small("sm2", 0.55, json::array({tool("g3", "sharpen", {{"amount", 0.8}})})),
                     small("sm3", 0.80, json::array({tool("g4", "gamma", {{"gamma", 1.2}})}))})}}});
             }, "a step in lane 1"},
        };
    }

    // The server's default cache size (media.adjustments.preview.cacheBytes),
    // or VURIO_BENCH_CACHE_MB.
    size_t cacheBytes()
    {
        const char *mb = std::getenv("VURIO_BENCH_CACHE_MB");
        return mb ? static_cast<size_t>(std::max(1, std::atoi(mb))) * 1024 * 1024 : 402653184ull;
    }

    double median(std::vector<double> v)
    {
        std::sort(v.begin(), v.end());
        return v.empty() ? 0 : v[v.size() / 2];
    }

    // Stage name -> time, summed over one render. Parts of a split (depth
    // above 0) are kept apart under "  in split: ..." and do not add to
    // the total, which the trunk stages already cover.
    std::map<std::string, double> byStage(const RenderTimings &t)
    {
        std::map<std::string, double> out;
        for (const auto &s : t.stages)
        {
            std::string name = s.name.rfind("resume@", 0) == 0 ? "resume" : s.name;
            out[s.depth == 0 ? name : "  in split: " + name] += s.ms;
        }
        return out;
    }

    void benchOne(const std::string &label, const cv::Mat &picture, int side)
    {
        std::printf("\n== %s  (%dx%d, preview long side %d)\n", label.c_str(), picture.cols, picture.rows, side);
        for (const BenchChain &chain : benchChains())
        {
            PreviewSession session("/bench/" + label, picture, Size{double(picture.cols) * 2, double(picture.rows) * 2},
                                   cacheBytes());
            PreviewResult out;
            std::string error;
            ASSERT_TRUE(session.render(compile(chain.build(0.10)), side, 85, out, error)) << chain.name << ": " << error;
            const double cold = out.timings.total();

            std::vector<double> totals;
            std::map<std::string, std::vector<double>> stages;
            for (int i = 1; i <= 9; ++i)
            {
                // VURIO_BENCH_RAW=1: the frame as raw pixels, published to
                // shared memory as the server does for a local client.
                const bool raw = std::getenv("VURIO_BENCH_RAW") != nullptr;
                // VURIO_BENCH_NOFUSE=1: point-wise nodes one by one, as
                // before step 3.
                RenderPlan::RenderOptions bench_options;
                bench_options.fuse_pointwise = std::getenv("VURIO_BENCH_NOFUSE") == nullptr;
                bench_options.lane_regions = std::getenv("VURIO_BENCH_NOREGIONS") == nullptr;
                ASSERT_TRUE(session.render(compile(chain.build(0.10 + 0.01 * i)), side, 85, out, error,
                                           bench_options, raw))
                    << error;
                if (raw)
                {
                    StageTimer timer(&out.timings, "share");
                    std::string name;
                    ASSERT_TRUE(SharedFrames::instance().publish(out.bgrx8, name));
                }
                totals.push_back(out.timings.total());
                for (const auto &[name, ms] : byStage(out.timings))
                    stages[name].push_back(ms);
            }
            const double tick = median(totals);
            std::printf("  %-15s drag %-26s cold %7.1f ms   tick %7.1f ms\n", chain.name.c_str(), chain.dragged.c_str(), cold, tick);
            std::printf("      a tick was compiled to: %s\n", out.timings.plan.c_str());
            std::vector<std::pair<double, std::string>> ranked;
            for (const auto &[name, v] : stages)
                ranked.push_back({median(v), name});
            std::sort(ranked.rbegin(), ranked.rend());
            for (const auto &[ms, name] : ranked)
                if (ms >= 0.5)
                    std::printf("      %-28s %7.1f ms  %3.0f%%\n", name.c_str(), ms, tick > 0 ? 100.0 * ms / tick : 0.0);
        }
    }
}

TEST(PipelineBench, DISABLED_Report)
{
    const char *side_env = std::getenv("VURIO_BENCH_SIDE");
    const int side = side_env ? std::max(256, std::atoi(side_env)) : 2560;
    std::printf("PIPE-OPT-1 preview benchmark: OpenCV %s, %d threads\n", CV_VERSION, cv::getNumThreads());

    // Synthetic: a gradient with noise, so blurs and JPEG have work to do.
    cv::Mat synthetic(1707, 2560, CV_8UC3);
    cv::randn(synthetic, cv::Scalar(110, 120, 130), cv::Scalar(18, 18, 18));
    for (int y = 0; y < synthetic.rows; ++y)
        synthetic.row(y) += cv::Scalar::all(60.0 * y / synthetic.rows);
    cv::rectangle(synthetic, cv::Rect(300, 200, 900, 600), cv::Scalar(220, 60, 40), cv::FILLED);
    benchOne("synthetic", synthetic, side);

    const char *dir = std::getenv("VURIO_BENCH_DIR");
    if (!dir)
        return;
    const char *cap_env = std::getenv("VURIO_BENCH_PHOTOS");
    const int cap = cap_env ? std::max(1, std::atoi(cap_env)) : 3;
    std::vector<std::filesystem::path> files;
    for (const auto &entry : std::filesystem::directory_iterator(dir))
        if (entry.is_regular_file())
            files.push_back(entry.path());
    std::sort(files.begin(), files.end());
    int used = 0;
    // Spread the picks over the folder instead of taking its first few.
    const size_t stride = std::max<size_t>(1, files.size() / static_cast<size_t>(cap));
    for (size_t i = 0; i < files.size() && used < cap; i += stride)
    {
        cv::Mat img = cv::imread(files[i].string(), cv::IMREAD_COLOR);
        if (img.empty())
            continue;
        // The session holds the base at the preview size, as the server's does.
        const double k = 2560.0 / std::max(img.cols, img.rows);
        if (k < 1.0)
            cv::resize(img, img, cv::Size(), k, k, cv::INTER_AREA);
        benchOne(files[i].filename().string(), img, side);
        ++used;
    }
}

// PIPE-OPT-1, step 2: a split keeps each lane's coverage and rendered
// steps between previews. Whatever was changed, the picture must be the
// one a session that has cached nothing renders.
namespace
{
    cv::Mat decode(const PreviewResult &r)
    {
        return cv::imdecode(r.jpeg, cv::IMREAD_COLOR);
    }

    double maxDiff(const cv::Mat &a, const cv::Mat &b)
    {
        if (a.size() != b.size() || a.type() != b.type())
            return 1e9;
        cv::Mat d;
        cv::absdiff(a, b, d);
        double hi = 0;
        cv::minMaxLoc(d.reshape(1), nullptr, &hi);
        return hi;
    }

    double meanDiff(const cv::Mat &a, const cv::Mat &b)
    {
        if (a.size() != b.size() || a.type() != b.type())
            return 1e9;
        cv::Mat d;
        cv::absdiff(a, b, d);
        cv::Scalar m = cv::mean(d);
        return (m[0] + m[1] + m[2]) / 3.0;
    }

    json splitChain(double lane1_ev, double lane2_contrast, double mask_y, double inner_sat)
    {
        return json::array(
            {tool("t0", "exposure", {{"ev", 0.2}}),
             {{"id", "sp"}, {"tool", "split"}, {"lanes", json::array({
                  lane("a", "linear", {{"x0", 0.5}, {"y0", mask_y}, {"x1", 0.5}, {"y1", 0.6}},
                       json::array({tool("a1", "exposure", {{"ev", lane1_ev}}),
                                    {{"id", "in"}, {"tool", "split"}, {"lanes", json::array({
                                         lane("aa", "radial", {{"cx", 0.3}, {"cy", 0.3}, {"rx", 0.3}, {"ry", 0.2}},
                                              json::array({tool("aa1", "saturation", {{"amount", inner_sat}})}))})}}})),
                  lane("b", "radial", {{"cx", 0.6}, {"cy", 0.6}, {"rx", 0.3}, {"ry", 0.3}},
                       json::array({tool("b1", "bright_contrast", {{"brightness", 0.02}, {"contrast", lane2_contrast}})}))})}},
             tool("t9", "vignette", {{"amount", -0.3}})});
    }
}

TEST(PreviewSessionTest, CachedLanesRenderWhatAFreshSessionRenders)
{
    const size_t limit = 1024ull * 1024 * 1024;
    PreviewSession warm("/x/lanes.jpg", base(), Size{2000, 1500}, limit);
    PreviewResult out, fresh_out;
    std::string error;
    // Each row changes one thing from the row before it: a lane's step,
    // the other lane's step, a mask, the split inside a lane, and back to
    // an earlier state (every part then comes from the cache).
    const double rows[][4] = {
        {0.30, 0.20, 0.10, 0.30},
        {0.45, 0.20, 0.10, 0.30},
        {0.45, 0.35, 0.10, 0.30},
        {0.45, 0.35, 0.25, 0.30},
        {0.45, 0.35, 0.25, -0.40},
        {0.30, 0.20, 0.10, 0.30},
    };
    cv::Mat previous;
    for (const auto &r : rows)
    {
        RenderPlan plan = compile(splitChain(r[0], r[1], r[2], r[3]));
        ASSERT_TRUE(warm.render(plan, 800, 100, out, error)) << error;
        PreviewSession fresh("/x/lanes.jpg", base(), Size{2000, 1500}, limit);
        ASSERT_TRUE(fresh.render(plan, 800, 100, fresh_out, error)) << error;
        cv::Mat got = decode(out), want = decode(fresh_out);
        // Lane pictures are cached as half floats: an eighth of an 8-bit
        // level at most, which can tip a rounding and, through JPEG's
        // colour conversion, move a few pixels by a few levels. Measured:
        // 0.03 of a level on average, 4 at the worst pixel.
        EXPECT_LE(meanDiff(got, want), 0.05) << "row " << r[0] << " " << r[1] << " " << r[2] << " " << r[3];
        EXPECT_LE(maxDiff(got, want), 8.0);
        if (!previous.empty())
        {
            EXPECT_GT(meanDiff(got, previous), 0.2) << "the change must show";
        }
        previous = got;
    }

    // Dragging one lane's step leaves the other lane and both masks alone.
    ASSERT_TRUE(warm.render(compile(splitChain(0.31, 0.20, 0.10, 0.30)), 800, 95, out, error)) << error;
    // Depth 1 is the outer split's own lanes; the split inside lane "a"
    // sits deeper and is redone with the lane it is in.
    int masks = 0, steps = 0;
    for (const auto &s : out.timings.stages)
    {
        masks += s.depth == 1 && s.name == "lane mask";
        steps += s.depth == 1 && s.name == "lane steps";
    }
    EXPECT_EQ(masks, 0) << out.timings.summary();
    EXPECT_EQ(steps, 1) << out.timings.summary();
}

// PIPE-OPT-1, step 4: a frame as raw pixels in shared memory, for a
// client on the server's machine.
#if defined(__APPLE__) || defined(__linux__)
#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>

TEST(PreviewSessionTest, ARawFrameIsThePictureTheJpegShowsAndTravelsInSharedMemory)
{
    PreviewSession session("/x/raw.jpg", base(), Size{2000, 1500}, 256ull * 1024 * 1024);
    PreviewResult jpeg_out, raw_out;
    std::string error;
    RenderPlan plan = compile(json::array({tool("r1", "exposure", {{"ev", 0.4}})}));
    ASSERT_TRUE(session.render(plan, 800, 100, jpeg_out, error)) << error;
    ASSERT_TRUE(session.render(plan, 800, 100, raw_out, error, RenderPlan::RenderOptions(), true)) << error;
    EXPECT_TRUE(raw_out.jpeg.empty());
    ASSERT_EQ(raw_out.bgrx8.type(), CV_8UC4);
    EXPECT_EQ(raw_out.bgrx8.cols, jpeg_out.width);
    EXPECT_EQ(raw_out.bgrx8.rows, jpeg_out.height);
    cv::Mat bgr;
    cv::cvtColor(raw_out.bgrx8, bgr, cv::COLOR_BGRA2BGR);
    EXPECT_LE(meanDiff(bgr, decode(jpeg_out)), 0.5) << "the same picture, without JPEG's loss";

    auto &frames = SharedFrames::instance();
    std::string name;
    ASSERT_TRUE(frames.publish(raw_out.bgrx8, name));
    EXPECT_LE(name.size(), 31u) << "macOS allows no longer a name";
    const size_t bytes = raw_out.bgrx8.total() * 4;
    int fd = ::shm_open(name.c_str(), O_RDONLY, 0);
    ASSERT_GE(fd, 0);
    void *memory = ::mmap(nullptr, bytes, PROT_READ, MAP_SHARED, fd, 0);
    ::close(fd);
    ASSERT_NE(memory, MAP_FAILED);
    // What the client does: the name goes, the memory stays until unmapped.
    EXPECT_EQ(::shm_unlink(name.c_str()), 0);
    cv::Mat seen(raw_out.bgrx8.rows, raw_out.bgrx8.cols, CV_8UC4, memory);
    EXPECT_EQ(maxDiff(seen, raw_out.bgrx8), 0.0);
    ::munmap(memory, bytes);

    // Frames nobody collects do not pile up: the oldest names are unlinked.
    std::string first, last;
    ASSERT_TRUE(frames.publish(raw_out.bgrx8, first));
    for (size_t i = 0; i < SharedFrames::kKeep + 2; ++i)
        ASSERT_TRUE(frames.publish(raw_out.bgrx8, last));
    EXPECT_LE(frames.pending(), SharedFrames::kKeep);
    EXPECT_LT(::shm_open(first.c_str(), O_RDONLY, 0), 0) << "the uncollected frame was unlinked";
    fd = ::shm_open(last.c_str(), O_RDONLY, 0);
    EXPECT_GE(fd, 0);
    if (fd >= 0)
        ::close(fd);
}
#endif

// PIPE-OPT-1, step 3: a row of point-wise nodes run as one pass in strips
// is the picture the nodes give one after another.
TEST(RenderPlanFuse, ARunOfColourStepsInOnePassIsThePictureTheyGiveOneByOne)
{
    json curve = json::array({json::array({0.0, 0.0}), json::array({0.3, 0.22}), json::array({0.7, 0.8}), json::array({1.0, 1.0})});
    json chain = json::array({
        tool("f1", "exposure", {{"ev", 0.35}}),
        tool("f2", "white_balance", {{"temperature", 0.2}, {"tint", -0.1}}),
        tool("f3", "bright_contrast", {{"brightness", 0.03}, {"contrast", 0.2}}),
        tool("f4", "levels", {{"in_black", 0.04}, {"in_white", 0.93}, {"gamma", 1.15}}),
        tool("f5", "curves", {{"rgb", curve}}),
        tool("f6", "saturation", {{"amount", 0.25}}),
        tool("f7", "hue", {{"degrees", 12}}),
        tool("f8", "color_filter", {{"density", 0.3}}),
        tool("f9", "channel_mixer", {{"red_g", 0.1}}),
        tool("f10", "color_grade", {{"shadows_amount", 0.4}, {"highlights_amount", 0.3}, {"midtones_lum", 0.1}}),
        tool("f11", "gamma", {{"gamma", 1.2}}),
        // Not point-wise: the run ends before it and a new one starts after.
        tool("f12", "sharpen", {{"amount", 0.6}}),
        tool("f13", "monochrome", {{"tint_amount", 0.2}}),
    });
    // One with a blend and a strength: composition is point-wise too.
    chain[5]["blend"] = "multiply";
    chain[5]["strength"] = 0.6;
    RenderPlan plan = compile(chain);
    ASSERT_EQ(plan.nodes().size(), 13u);

    // An odd size, so the last strip is short.
    cv::Mat base8;
    cv::resize(base(), base8, cv::Size(1237, 911), 0, 0, cv::INTER_AREA);
    Frame fused = ChainEngine::fromBgr8(base8), single = ChainEngine::fromBgr8(base8);
    fused.resetAffine();
    single.resetAffine();

    std::vector<size_t> fused_seen, single_seen;
    RenderPlan::RenderOptions on, off;
    off.fuse_pointwise = false;
    plan.render(fused, 0, [&](size_t i, const Frame &) { fused_seen.push_back(i); }, on);
    plan.render(single, 0, [&](size_t i, const Frame &) { single_seen.push_back(i); }, off);

    EXPECT_EQ(single_seen.size(), 13u);
    EXPECT_EQ(fused_seen, (std::vector<size_t>{10, 11, 12})) << "the run's result, the sharpen, the run after it";
    ASSERT_EQ(fused.pixels.size(), single.pixels.size());
    double worst = cv::norm(fused.pixels, single.pixels, cv::NORM_INF);
    EXPECT_LE(worst, 1e-5) << "the same arithmetic on the same pixels";
    // And the chain did something.
    EXPECT_GT(cv::norm(fused.pixels, ChainEngine::fromBgr8(base8).pixels, cv::NORM_INF), 0.05);
}

// Every tool that says it is point-wise is: its output for a pixel does
// not depend on where the pixel is or on what surrounds it.
TEST(RenderPlanFuse, EveryToolMarkedPointwiseGivesAPixelTheSameAnswerAnywhere)
{
    int checked = 0;
    for (const auto &tool_ptr : ToolRegistry::instance().tools())
    {
        const ToolDescriptor &d = tool_ptr->descriptor();
        if (!d.pointwise)
            continue;
        ++checked;
        // Non-default params where the defaults do nothing.
        json params = json::object();
        for (const auto &p : d.params)
        {
            if (p.kind == ParamSpec::Kind::Number && p.max > p.min)
                params[p.id] = p.def + (p.max - p.def) * 0.4;
            else if (p.kind == ParamSpec::Kind::Curve)
                params[p.id] = json::array({json::array({0.0, 0.05}), json::array({0.4, 0.3}), json::array({1.0, 0.95})});
            else if (p.kind == ParamSpec::Kind::Text && p.id == "lut")
            {
                // CATCHUP-7: a table that changes every colour (a negative
                // with the channels turned round).
                auto table = std::make_shared<Lut3D>(Lut3D::identity(5));
                for (size_t i = 0; i + 2 < table->table.size(); i += 3)
                {
                    const float r = table->table[i], g = table->table[i + 1], b = table->table[i + 2];
                    table->table[i] = 1.0f - g;
                    table->table[i + 1] = 1.0f - b * b;
                    table->table[i + 2] = 0.2f + 0.6f * r;
                }
                params[p.id] = LutLibrary::instance().put(table);
            }
        }
        json node = {{"id", "p1"}, {"tool", d.id}, {"params", params}};
        node["params"]["version"] = d.version;
        RenderPlan plan = compile(json::array({node}));
        ASSERT_EQ(plan.nodes().size(), 1u) << d.id << " did not compile to a node that changes pixels";

        // The same 64 colours laid out in two different arrangements and
        // sizes: each colour must come out the same in both.
        cv::Mat a(8, 8, CV_32FC3), b(4, 16, CV_32FC3);
        for (int k = 0; k < 64; ++k)
        {
            cv::Vec3f c(((k * 37) % 64) / 63.0f, ((k * 11 + 5) % 64) / 63.0f, ((k * 53 + 17) % 64) / 63.0f);
            a.at<cv::Vec3f>(k / 8, k % 8) = c;
            const int r = 63 - k; // reversed, in another shape
            b.at<cv::Vec3f>(r / 16, r % 16) = c;
        }
        Frame fa, fb;
        fa.pixels = a;
        fb.pixels = b;
        fa.resetAffine();
        fb.resetAffine();
        RenderPlan::RenderOptions off;
        off.fuse_pointwise = false;
        plan.render(fa, 0, nullptr, off);
        plan.render(fb, 0, nullptr, off);
        double worst = 0;
        for (int k = 0; k < 64; ++k)
        {
            const int r = 63 - k;
            worst = std::max(worst, cv::norm(fa.pixels.at<cv::Vec3f>(k / 8, k % 8) - fb.pixels.at<cv::Vec3f>(r / 16, r % 16), cv::NORM_INF));
        }
        EXPECT_LE(worst, 1e-5) << d.id << " is marked point-wise but a pixel's result depends on where it is";
    }
    EXPECT_EQ(checked, 13) << "a tool was marked or unmarked point-wise: check it and update this count";
}

// A fused run stops in front of the node being changed, so the ticks that
// follow resume right before it and redo that node alone.
TEST(RenderPlanFuse, TheNodeBeingDraggedIsRedoneAloneWithinAFusedRun)
{
    PreviewSession session("/x/fuse.jpg", base(), Size{2000, 1500}, 256ull * 1024 * 1024);
    auto chain = [](double last)
    {
        return compile(json::array({tool("d1", "exposure", {{"ev", 0.3}}), tool("d2", "saturation", {{"amount", 0.2}}),
                                    tool("d3", "hue", {{"degrees", 8}}), tool("d4", "gamma", {{"gamma", last}})}));
    };
    auto names = [](const PreviewResult &r)
    {
        std::vector<std::string> out;
        for (const auto &s : r.timings.stages)
            if (s.depth == 0)
                out.push_back(s.name);
        return out;
    };
    auto has = [](const std::vector<std::string> &v, const std::string &name) { return std::find(v.begin(), v.end(), name) != v.end(); };
    PreviewResult out;
    std::string error;
    // The first render knows of no change: all four as one run.
    ASSERT_TRUE(session.render(chain(1.10), 800, 85, out, error)) << error;
    EXPECT_TRUE(has(names(out), "colour run x4"));
    // The last node changes: this tick finds no picture in front of it
    // yet, and leaves one.
    ASSERT_TRUE(session.render(chain(1.15), 800, 85, out, error)) << error;
    EXPECT_TRUE(has(names(out), "colour run x3"));
    EXPECT_TRUE(has(names(out), "gamma"));
    // From here on: resume in front of it, redo it alone.
    ASSERT_TRUE(session.render(chain(1.20), 800, 85, out, error)) << error;
    EXPECT_TRUE(has(names(out), "resume@3/4"));
    EXPECT_TRUE(has(names(out), "gamma"));
    EXPECT_FALSE(has(names(out), "colour run x3"));
    // And the picture is the one a fresh session renders.
    PreviewSession fresh("/x/fuse2.jpg", base(), Size{2000, 1500}, 256ull * 1024 * 1024);
    PreviewResult expect;
    ASSERT_TRUE(fresh.render(chain(1.20), 800, 100, expect, error)) << error;
    ASSERT_TRUE(session.render(chain(1.20), 800, 100, out, error)) << error;
    EXPECT_EQ(maxDiff(decode(out), decode(expect)), 0.0);
}

// PIPE-FIX-1: a lane of a split inside a lane reaches no further than the
// lane that holds it. The outer lane covers an ellipse on the left; the
// inner lane's own mask (a gradient across the whole width) also covers
// the right, where the outer lane does not reach.
namespace
{
    // Hard-edged, no feather, so "outside" is exactly 0.
    json hardLane(const char *id, const char *source, json mask_params, json steps)
    {
        json l = lane(id, source, std::move(mask_params), std::move(steps));
        l["mask"]["feather"] = 0.0;
        return l;
    }

    json nestedChain(int levels)
    {
        // Innermost: a gradient from 1 at the left edge to 0 at the right.
        json inner = hardLane("innerln", "linear", {{"x0", 0.0}, {"y0", 0.5}, {"x1", 1.0}, {"y1", 0.5}},
                              json::array({tool("n1", "exposure", {{"ev", 1.0}})}));
        json steps = json::array({{{"id", "insplit"}, {"tool", "split"}, {"lanes", json::array({inner})}}});
        if (levels == 3)
        {
            // A middle lane: the top half of the picture.
            json middle = hardLane("middleln", "linear", {{"x0", 0.5}, {"y0", 0.49}, {"x1", 0.5}, {"y1", 0.51}}, steps);
            steps = json::array({{{"id", "midsplit"}, {"tool", "split"}, {"lanes", json::array({middle})}}});
        }
        json outer = hardLane("outerln", "radial", {{"cx", 0.25}, {"cy", 0.5}, {"rx", 0.2}, {"ry", 0.4}, {"softness", 0.0}}, steps);
        return json::array({{{"id", "outsplit"}, {"tool", "split"}, {"lanes", json::array({outer})}}});
    }

    // A picture with something everywhere: a diagonal ramp in three colours.
    cv::Mat rampBase(int w = 400, int h = 300)
    {
        cv::Mat img(h, w, CV_8UC3);
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x)
                img.at<cv::Vec3b>(y, x) = cv::Vec3b(static_cast<uchar>(40 + 100 * x / w), static_cast<uchar>(60 + 100 * y / h),
                                                    static_cast<uchar>(50 + 60 * (x + y) / (w + h)));
        return img;
    }

    struct Regions
    {
        double outside_change; // largest change where the outer lane does not reach (the right third)
        double inside_change;  // largest change inside the outer lane
    };

    Regions changeAgainst(const cv::Mat &rendered, const cv::Mat &reference)
    {
        cv::Mat diff;
        cv::absdiff(rendered, reference, diff);
        const int w = diff.cols, h = diff.rows;
        Regions r;
        r.outside_change = cv::norm(diff(cv::Rect(2 * w / 3, 0, w - 2 * w / 3, h)), cv::NORM_INF);
        r.inside_change = cv::norm(diff(cv::Rect(w / 8, h / 3, w / 4, h / 3)), cv::NORM_INF);
        return r;
    }

    // These tests are about which pixels a lane reaches. A split works in
    // linear light and hands on a linear frame, so they start linear and
    // compare linear values; a view aid (solo, overlay, the thumbnail's
    // dimming) is drawn on encoded values and hands on an encoded frame
    // (PIPE-COMPILE-1 §4).
    cv::Mat encodedOf(const Frame &f)
    {
        Frame copy;
        copy.pixels = f.pixels.clone();
        copy.domain = f.domain;
        ChainEngine::ensure(copy, Frame::Domain::Encoded);
        return copy.pixels;
    }

    Frame renderNested(int levels, const RenderPlan::RenderOptions &options, const std::set<std::string> &viewed = {})
    {
        AdjustmentDocument doc;
        std::string error;
        EXPECT_TRUE(AdjustmentDocument::parse(docText(nestedChain(levels)), doc, error)) << error;
        RenderPlan plan;
        EXPECT_TRUE(doc.compile(ToolRegistry::instance(), plan, error, viewed)) << error;
        Frame f = ChainEngine::fromBgr8(rampBase());
        f.resetAffine();
        plan.render(f, 0, nullptr, options);
        return f;
    }
}

TEST(NestedLanes, TheFinalPictureChangesOnlyInsideTheParentLane)
{
    Frame original = ChainEngine::fromBgr8(rampBase());
    for (int levels : {2, 3})
    {
        Frame out = renderNested(levels, RenderPlan::RenderOptions());
        Regions r = changeAgainst(out.pixels, original.pixels);
        EXPECT_EQ(r.outside_change, 0.0) << levels << " levels: the inner lane changed pixels its parent does not cover";
        EXPECT_GT(r.inside_change, 0.02) << levels << " levels: the inner lane did nothing inside its parent";
    }
}

TEST(NestedLanes, ThreeLevelsReachOnlyWhereEveryParentDoes)
{
    // The middle lane is the top half: inside the ellipse but in the
    // bottom half nothing may change.
    Frame original = ChainEngine::fromBgr8(rampBase());
    Frame out = renderNested(3, RenderPlan::RenderOptions());
    cv::Mat diff;
    cv::absdiff(out.pixels, original.pixels, diff);
    const int w = diff.cols, h = diff.rows;
    EXPECT_EQ(cv::norm(diff(cv::Rect(w / 8, 2 * h / 3, w / 4, h / 6)), cv::NORM_INF), 0.0) << "below the middle lane";
    EXPECT_GT(cv::norm(diff(cv::Rect(w / 8, h / 4, w / 4, h / 6)), cv::NORM_INF), 0.02) << "inside all three";
}

TEST(NestedLanes, SoloOfAnInnerLaneShowsGreyWhereItsParentDoesNotReach)
{
    RenderPlan::RenderOptions solo;
    solo.solo_lane_id = "innerln";
    Frame out = renderNested(2, solo, {"innerln"});
    ASSERT_EQ(out.domain, Frame::Domain::Encoded) << "grey is encoded 0.5";
    const int w = out.pixels.cols, h = out.pixels.rows;
    cv::Mat right = out.pixels(cv::Rect(2 * w / 3, 0, w - 2 * w / 3, h));
    cv::Mat grey(right.size(), CV_32FC3, cv::Scalar(0.5f, 0.5f, 0.5f));
    EXPECT_LE(cv::norm(right, grey, cv::NORM_INF), 1e-5) << "solo shows the lane alone over grey: outside its parent there is no lane";
    // Inside the parent the lane's own picture shows through.
    cv::Mat left = out.pixels(cv::Rect(w / 8, h / 3, w / 4, h / 3));
    cv::Mat grey_left(left.size(), CV_32FC3, cv::Scalar(0.5f, 0.5f, 0.5f));
    EXPECT_GT(cv::norm(left, grey_left, cv::NORM_INF), 0.02);
}

TEST(NestedLanes, OverlayOfAnInnerLaneTintsOnlyInsideItsParent)
{
    RenderPlan::RenderOptions plain, overlay;
    overlay.overlay_lane_id = "innerln";
    Frame without = renderNested(2, plain);
    Frame with = renderNested(2, overlay, {"innerln"});
    // (Drawn by the inner split, the tint is merged with its lane through
    // the parent's mask, so the frame comes back linear.)
    Regions r = changeAgainst(encodedOf(with), encodedOf(without));
    EXPECT_EQ(r.outside_change, 0.0) << "the tint marks where the lane acts; it does not act outside its parent";
    EXPECT_GT(r.inside_change, 0.02);
}

TEST(NestedLanes, TheThumbnailOfAnInnerLaneDimsWhatItsParentDoesNotCover)
{
    Frame original = ChainEngine::fromBgr8(rampBase(), Frame::Domain::Encoded);
    RenderPlan::RenderOptions focus;
    focus.focus_lane_id = "innerln";
    Frame out = renderNested(2, focus, {"innerln"});
    ASSERT_EQ(out.domain, Frame::Domain::Encoded);
    const int w = out.pixels.cols, h = out.pixels.rows;
    cv::Rect right(2 * w / 3, 0, w - 2 * w / 3, h);
    // Outside the lane's reach the thumbnail shows a dark grey version:
    // every pixel there is grey and much darker than the picture.
    std::vector<cv::Mat> ch;
    cv::split(out.pixels(right), ch);
    EXPECT_LE(cv::norm(ch[0], ch[1], cv::NORM_INF), 1e-5) << "not grey outside the parent";
    EXPECT_LE(cv::norm(ch[1], ch[2], cv::NORM_INF), 1e-5) << "not grey outside the parent";
    EXPECT_LT(cv::mean(out.pixels(right))[1], 0.6 * cv::mean(original.pixels(right))[1]) << "not dimmed outside the parent";
}

// PIPE-FIX-1, the optimisation: a lane rendered and merged only inside
// the box it reaches gives the picture the whole-frame path gives.
namespace
{
    Frame renderChain(const json &chain, bool regions)
    {
        RenderPlan plan = compile(chain);
        Frame f = ChainEngine::fromBgr8(rampBase(640, 480));
        f.resetAffine();
        RenderPlan::RenderOptions o;
        o.lane_regions = regions;
        plan.render(f, 0, nullptr, o);
        return f;
    }

    json smallEllipse(const char *id, json steps, double softness = 0.3)
    {
        return hardLane(id, "radial", {{"cx", 0.3}, {"cy", 0.4}, {"rx", 0.15}, {"ry", 0.2}, {"softness", softness}}, std::move(steps));
    }
}

TEST(NestedLanes, ALaneRenderedOnlyInItsBoxIsThePictureOfTheWholeFramePath)
{
    json pointwise = json::array({tool("b1", "exposure", {{"ev", 0.8}}), tool("b2", "saturation", {{"amount", 0.4}})});
    json spatial = json::array({tool("b3", "exposure", {{"ev", 0.5}}), tool("b4", "blur", {{"radius", 0.01}})});
    json blended = smallEllipse("blendln", pointwise);
    blended["merge"] = {{"blend", "multiply"}, {"strength", 0.7}};
    std::vector<std::pair<std::string, json>> cases = {
        {"point-wise steps", json::array({{{"id", "s1"}, {"tool", "split"}, {"lanes", json::array({smallEllipse("l1", pointwise)})}}})},
        {"a spatial step", json::array({{{"id", "s2"}, {"tool", "split"}, {"lanes", json::array({smallEllipse("l2", spatial)})}}})},
        {"a blend and a strength", json::array({{{"id", "s3"}, {"tool", "split"}, {"lanes", json::array({blended})}}})},
        {"two lanes, the second over the first",
         json::array({{{"id", "s4"}, {"tool", "split"}, {"lanes", json::array({smallEllipse("l4a", pointwise), smallEllipse("l4b", spatial, 0.0)})}}})},
        {"a split inside a lane", nestedChain(2)},
        {"three levels", nestedChain(3)},
    };
    Frame original = ChainEngine::fromBgr8(rampBase(640, 480));
    for (const auto &[name, chain] : cases)
    {
        Frame boxed = renderChain(chain, true), whole = renderChain(chain, false);
        EXPECT_LE(cv::norm(boxed.pixels, whole.pixels, cv::NORM_INF), 1e-6) << name;
        if (name != "a split inside a lane" && name != "three levels") // those use rampBase's default size above
            EXPECT_GT(cv::norm(whole.pixels, original.pixels, cv::NORM_INF), 0.02) << name << ": the chain did nothing";
    }
}

TEST(NestedLanes, ALaneThatReachesNothingIsSkipped)
{
    // The inner lane's mask is the right edge; its parent is an ellipse on
    // the left: together they reach nothing.
    json inner = hardLane("nowhere", "radial", {{"cx", 0.95}, {"cy", 0.5}, {"rx", 0.04}, {"ry", 0.04}, {"softness", 0.0}},
                          json::array({tool("z1", "blur", {{"radius", 0.02}})}));
    json outer = smallEllipse("outer2", json::array({{{"id", "zs"}, {"tool", "split"}, {"lanes", json::array({inner})}}}), 0.0);
    json chain = json::array({{{"id", "zo"}, {"tool", "split"}, {"lanes", json::array({outer})}}});
    RenderPlan plan = compile(chain);
    Frame f = ChainEngine::fromBgr8(rampBase(640, 480));
    f.resetAffine();
    RenderPlan::RenderOptions o;
    o.timings = std::make_shared<RenderTimings>();
    plan.render(f, 0, nullptr, o);
    int blurs = 0;
    for (const auto &s : o.timings->stages)
        blurs += s.name == "blur" ? 1 : 0;
    EXPECT_EQ(blurs, 0) << "the lane's steps were rendered though it reaches nothing";
    EXPECT_EQ(cv::norm(f.pixels, ChainEngine::fromBgr8(rampBase(640, 480)).pixels, cv::NORM_INF), 0.0);
}

TEST(NestedLanes, MovingAParentsMaskRedoesTheLanesInsideIt)
{
    // The kept picture of a lane with a split inside belongs to its mask:
    // after the parent's mask moves, the session renders what a fresh one
    // renders.
    auto chain = [](double cx)
    {
        json inner = hardLane("mv_in", "linear", {{"x0", 0.0}, {"y0", 0.5}, {"x1", 1.0}, {"y1", 0.5}},
                              json::array({tool("m1", "exposure", {{"ev", 1.0}})}));
        json outer = hardLane("mv_out", "radial", {{"cx", cx}, {"cy", 0.5}, {"rx", 0.15}, {"ry", 0.3}, {"softness", 0.0}},
                              json::array({{{"id", "mv_s"}, {"tool", "split"}, {"lanes", json::array({inner})}}}));
        return compile(json::array({{{"id", "mv_o"}, {"tool", "split"}, {"lanes", json::array({outer})}}}));
    };
    PreviewSession session("/x/move.jpg", rampBase(800, 600), Size{800, 600}, 256ull * 1024 * 1024);
    PreviewSession fresh("/x/move2.jpg", rampBase(800, 600), Size{800, 600}, 256ull * 1024 * 1024);
    PreviewResult a, b, expect;
    std::string error;
    ASSERT_TRUE(session.render(chain(0.25), 800, 100, a, error)) << error;
    ASSERT_TRUE(session.render(chain(0.70), 800, 100, b, error)) << error;
    ASSERT_TRUE(fresh.render(chain(0.70), 800, 100, expect, error)) << error;
    EXPECT_LE(maxDiff(decode(b), decode(expect)), 2.0);
    EXPECT_GT(maxDiff(decode(b), decode(a)), 20.0) << "the move must show";
}

// ---- PIPE-COMPILE-1, step 1: linear in and out, every tool still encoded

TEST(LinearLight, TheTransferFunctionsAreExactOddAndInverse)
{
    cv::Mat x(1, 9001, CV_32FC1);
    for (int i = 0; i <= 9000; ++i)
        x.at<float>(0, i) = -0.5f + static_cast<float>(i) * 0.0005f; // -0.5 .. 4
    cv::Mat e = x.clone();
    ChainEngine::toEncoded(e);
    double worst = 0;
    for (int i = 0; i <= 9000; ++i)
        worst = std::max(worst, std::fabs(e.at<float>(0, i) - ChainEngine::encodeValue(x.at<float>(0, i))));
    EXPECT_LT(worst, 1e-5) << "E against the exact function, encoded units";
    cv::Mat back = e.clone();
    ChainEngine::toLinear(back);
    cv::Mat back_e = back.clone(), x_e = x.clone();
    ChainEngine::toEncoded(back_e);
    ChainEngine::toEncoded(x_e);
    EXPECT_LT(cv::norm(back_e, x_e, cv::NORM_INF), 2e-5) << "L(E(x)) against x, in encoded units";
    // Odd, and defined far outside the tables and for a value that is not a number.
    EXPECT_DOUBLE_EQ(ChainEngine::encodeValue(-0.25), -ChainEngine::encodeValue(0.25));
    cv::Mat far(1, 4, CV_32FC1);
    far.at<float>(0, 0) = 50.0f;
    far.at<float>(0, 1) = -50.0f;
    far.at<float>(0, 2) = std::numeric_limits<float>::quiet_NaN();
    far.at<float>(0, 3) = 0.0f;
    cv::Mat far_e = far.clone();
    ChainEngine::toEncoded(far_e);
    EXPECT_NEAR(far_e.at<float>(0, 0), ChainEngine::encodeValue(50.0), 1e-4);
    EXPECT_NEAR(far_e.at<float>(0, 1), -ChainEngine::encodeValue(50.0), 1e-4);
    EXPECT_EQ(far_e.at<float>(0, 2), 0.0f);
    EXPECT_EQ(far_e.at<float>(0, 3), 0.0f);
    // Known points.
    EXPECT_NEAR(ChainEngine::linearValue(0.5), 0.21404, 1e-5);
    EXPECT_NEAR(ChainEngine::encodeValue(0.18), 0.46135, 1e-5);
}

TEST(LinearLight, AnEightBitPictureComesBackAsItWentIn)
{
    cv::Mat all(16, 16, CV_8UC3);
    for (int i = 0; i < 256; ++i)
        all.at<cv::Vec3b>(i / 16, i % 16) = cv::Vec3b(static_cast<uchar>(i), static_cast<uchar>(255 - i), static_cast<uchar>((i * 7) % 256));
    Frame f = ChainEngine::fromBgr8(all);
    EXPECT_EQ(f.domain, Frame::Domain::Linear);
    EXPECT_NEAR(f.pixels.at<cv::Vec3f>(8, 0)[0], ChainEngine::linearValue(128 / 255.0), 1e-6);
    EXPECT_EQ(cv::norm(ChainEngine::toBgr8(f), all, cv::NORM_INF), 0.0);
    // Sixteen bits too, within half a level of eight.
    cv::Mat wide;
    all.convertTo(wide, CV_16UC3, 257.0);
    EXPECT_EQ(cv::norm(ChainEngine::toBgr8(ChainEngine::fromBgr8(wide)), all, cv::NORM_INF), 0.0);
}

namespace
{
    // Chains that between them use every tool, a blend, strengths, a
    // geometry step and a two-level split with pixel-reading masks.
    std::vector<std::pair<std::string, json>> stepOneChains()
    {
        auto lane = [](const char *id, const char *source, json params, json steps, const char *blend, double strength) {
            return json{{"id", id}, {"name", id},
                        {"mask", {{"components", json::array({{{"source", source}, {"params", std::move(params)}}})}, {"feather", 0.01}}},
                        {"steps", std::move(steps)}, {"merge", {{"blend", blend}, {"strength", strength}}}};
        };
        json blended = tool("c9", "exposure", {{"ev", 0.7}});
        blended["blend"] = "soft_light";
        blended["strength"] = 0.6;
        json colour = json::array({tool("c1", "exposure", {{"ev", 0.6}}), tool("c2", "white_balance", {{"temperature", 0.3}, {"tint", -0.1}}),
                                   tool("c3", "bright_contrast", {{"brightness", 0.05}, {"contrast", 0.3}}),
                                   tool("c4", "saturation", {{"amount", 0.35}}), tool("c5", "hue", {{"degrees", 25}}),
                                   tool("c6", "gamma", {{"gamma", 1.3}}),
                                   tool("c7", "levels", {{"in_black", 0.05}, {"in_white", 0.9}, {"gamma", 1.2}}),
                                   tool("c8", "color_filter", {{"density", 0.3}}), blended});
        json detail = json::array({tool("d1", "sharpen", {{"amount", 0.9}}), tool("d2", "clarity", {{"amount", 0.5}}),
                                   tool("d3", "blur", {{"radius", 0.004}}), tool("d4", "vignette", {{"amount", -0.5}}),
                                   tool("d5", "grain", {{"amount", 0.3}}), tool("d6", "dehaze", {{"amount", 0.4}})});
        json mono = json::array({tool("m1", "exposure", {{"ev", -0.4}}), tool("m2", "monochrome", {{"preset", "red_filter"}, {"tint_amount", 0.2}})});
        json geometry = json::array({tool("g1", "exposure", {{"ev", 0.3}}), crop(0.1, 0.1, 0.7, 0.8), tool("g2", "saturation", {{"amount", -0.3}})});
        json inner = json::array({{{"id", "is"}, {"tool", "split"}, {"lanes", json::array({
            lane("in1", "linear", {{"x0", 0.0}, {"y0", 0.0}, {"x1", 0.0}, {"y1", 1.0}}, json::array({tool("i1", "exposure", {{"ev", 0.8}})}), "normal", 1.0)})}}});
        json split = json::array({tool("s0", "exposure", {{"ev", 0.2}}),
                                  {{"id", "os"}, {"tool", "split"}, {"lanes", json::array({
                                      lane("o1", "luminance", {{"low", 0.5}, {"high", 1.0}, {"softness", 0.1}}, inner, "normal", 0.8),
                                      lane("o2", "radial", {{"cx", 0.3}, {"cy", 0.6}, {"rx", 0.25}, {"ry", 0.3}},
                                           json::array({tool("o3", "saturation", {{"amount", 0.5}}), tool("o4", "sharpen", {{"amount", 0.6}})}), "screen", 0.7)})}},
                                  tool("s9", "gamma", {{"gamma", 0.9}})});
        return {{"no step", json::array()}, {"colour", colour}, {"detail", detail}, {"mono", mono}, {"geometry", geometry}, {"split", split}};
    }

    // The preview a session makes of a chain, as 8-bit pixels.
    cv::Mat previewOf(const cv::Mat &bgr8, const json &chain, int side, bool linear_input)
    {
        ChainEngine::setLinearInputForTests(linear_input);
        PreviewSession session("/x/step1.jpg", bgr8, Size{static_cast<double>(bgr8.cols), static_cast<double>(bgr8.rows)}, 512ull * 1024 * 1024);
        PreviewResult out, again;
        std::string error;
        RenderPlan plan = compile(chain);
        EXPECT_TRUE(session.render(plan, side, 100, out, error, RenderPlan::RenderOptions(), true)) << error;
        // And once more from the session's caches: the same picture.
        EXPECT_TRUE(session.render(plan, side, 100, again, error, RenderPlan::RenderOptions(), true)) << error;
        ChainEngine::setLinearInputForTests(true);
        EXPECT_EQ(cv::norm(out.bgrx8, again.bgrx8, cv::NORM_INF), 0.0) << "a cached render differs from a fresh one";
        return out.bgrx8;
    }
}

TEST(LinearLight, LinearInputDoesNotChangeAnyPictureYet)
{
    // Step 1 of PIPE-COMPILE-1: frames enter linear and are encoded at the
    // first node, so every render must match the engine as it was (encoded
    // from the start) within 1 of an 8-bit level.
    for (const auto &[name, chain] : stepOneChains())
        for (int side : {640, 400})
        {
            cv::Mat now = previewOf(rampBase(640, 480), chain, side, true);
            cv::Mat before = previewOf(rampBase(640, 480), chain, side, false);
            ASSERT_EQ(now.size(), before.size()) << name;
            EXPECT_LE(cv::norm(now, before, cv::NORM_INF), 1.0) << name << " at " << side;
        }
}

TEST(LinearLight, DISABLED_LinearInputDoesNotChangeRealPhotographs)
{
    // The same on the owner's photographs (read only): VURIO_BENCH_DIR.
    const char *dir = std::getenv("VURIO_BENCH_DIR");
    if (!dir)
        GTEST_SKIP() << "VURIO_BENCH_DIR is not set";
    std::vector<std::filesystem::path> files;
    for (const auto &entry : std::filesystem::directory_iterator(dir))
        if (entry.path().extension() == ".jpg" || entry.path().extension() == ".JPG")
            files.push_back(entry.path());
    std::sort(files.begin(), files.end());
    const size_t cap = std::getenv("VURIO_BENCH_PHOTOS") ? static_cast<size_t>(std::atoi(std::getenv("VURIO_BENCH_PHOTOS"))) : 12;
    const size_t stride = std::max<size_t>(1, files.size() / std::max<size_t>(1, cap));
    double worst = 0;
    int renders = 0;
    for (size_t i = 0; i < files.size(); i += stride)
    {
        cv::Mat img = cv::imread(files[i].string(), cv::IMREAD_COLOR);
        if (img.empty())
            continue;
        for (const auto &[name, chain] : stepOneChains())
        {
            cv::Mat now = previewOf(img, chain, 1280, true), before = previewOf(img, chain, 1280, false);
            const double d = cv::norm(now, before, cv::NORM_INF);
            worst = std::max(worst, d);
            ++renders;
            EXPECT_LE(d, 1.0) << files[i].filename().string() << ", " << name;
        }
    }
    std::printf("LinearLight: %d renders of real photographs, largest difference %.0f of an 8-bit level\n", renders, worst);
}

// ---- PIPE-COMPILE-1, step 2: one clip, at the end

namespace
{
    cv::Mat renderedBgr8(const cv::Mat &bgr8, const json &chain)
    {
        Frame f = ChainEngine::fromBgr8(bgr8);
        f.resetAffine();
        compile(chain).render(f, 0, nullptr, RenderPlan::RenderOptions());
        return ChainEngine::toBgr8(f);
    }
}

TEST(SingleClip, WhatOneStepPushesOutALaterStepBringsBack)
{
    // Two stops up puts most of a ramp above white; two stops down brings
    // every value back, because nothing was clipped in between.
    const cv::Mat picture = rampBase(320, 240);
    const cv::Mat round_trip = renderedBgr8(picture, json::array({tool("u", "exposure", {{"ev", 2.0}}), tool("d", "exposure", {{"ev", -2.0}})}));
    EXPECT_LE(cv::norm(round_trip, picture, cv::NORM_INF), 1.0);
    // Below black too: contrast pushes the shadows under 0, the opposite brings them back.
    const cv::Mat dark = renderedBgr8(picture, json::array({tool("a", "bright_contrast", {{"brightness", -0.4}}), tool("b", "bright_contrast", {{"brightness", 0.4}})}));
    EXPECT_LE(cv::norm(dark, picture, cv::NORM_INF), 1.0);
}

TEST(SingleClip, TheChainClipsAtItsEnd)
{
    const cv::Mat picture = rampBase(320, 240);
    const cv::Mat up = renderedBgr8(picture, json::array({tool("u", "exposure", {{"ev", 3.0}})}));
    double lo, hi;
    cv::minMaxLoc(up.reshape(1), &lo, &hi);
    EXPECT_EQ(hi, 255.0);
    EXPECT_GT(cv::countNonZero(up.reshape(1) == 255), up.rows * up.cols) << "most of the ramp is clipped white";
    // Inside the engine the values are still there.
    Frame f = ChainEngine::fromBgr8(picture);
    f.resetAffine();
    compile(json::array({tool("u", "exposure", {{"ev", 3.0}})})).render(f, 0, nullptr, RenderPlan::RenderOptions());
    cv::minMaxLoc(f.pixels.reshape(1), &lo, &hi);
    EXPECT_GT(hi, 2.0) << "the frame keeps what lies above white";
}

TEST(SingleClip, AToolThatNeedsZeroToOneClipsItsOwnInput)
{
    // Gamma, levels and curves read 0..1: what an earlier step pushed
    // above white is white to them, and is not brought back afterwards.
    const cv::Mat picture = rampBase(320, 240);
    const cv::Mat with_gamma = renderedBgr8(picture, json::array({tool("u", "exposure", {{"ev", 2.0}}), tool("g", "gamma", {{"gamma", 1.01}}),
                                                                  tool("d", "exposure", {{"ev", -2.0}})}));
    // White, two stops down in light: E(1/4), 137 of 255.
    const double white_two_down = std::round(255.0 * ChainEngine::encodeValue(0.25));
    double lo, hi;
    cv::minMaxLoc(with_gamma.reshape(1), &lo, &hi);
    EXPECT_NEAR(hi, white_two_down, 2.0) << "what was pushed above white is white to gamma, and stays so";
    cv::minMaxLoc(picture.reshape(1), &lo, &hi);
    ASSERT_GT(hi, white_two_down + 15) << "the ramp has highlights above that";
    EXPECT_GT(cv::norm(with_gamma, picture, cv::NORM_INF), 15.0) << "the highlights were clipped by gamma's input";
}

TEST(SingleClip, TheGuardHoldsRunawayValuesAndLeavesOrdinaryOnesAlone)
{
    Frame f;
    f.pixels = cv::Mat(2, 2, CV_32FC3, cv::Scalar(0.5, 1.7, -0.3));
    f.domain = Frame::Domain::Linear;
    EXPECT_EQ(ChainEngine::guard(f, true), 0u) << "values a little outside 0..1 are not the guard's business";
    f.pixels.at<cv::Vec3f>(0, 0) = cv::Vec3f(std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity(), -1e9f);
    EXPECT_EQ(ChainEngine::guard(f, true), 3u);
    EXPECT_EQ(f.pixels.at<cv::Vec3f>(0, 0), cv::Vec3f(0.0f, ChainEngine::kGuardHigh, ChainEngine::kGuardLow));
    // An encoded frame is held to the same light, through E.
    Frame e;
    e.pixels = cv::Mat(1, 1, CV_32FC3, cv::Scalar(100.0, -100.0, 0.25));
    EXPECT_EQ(ChainEngine::guard(e, true), 2u);
    EXPECT_NEAR(e.pixels.at<cv::Vec3f>(0, 0)[0], ChainEngine::encodeValue(64.0), 1e-4);
    EXPECT_NEAR(e.pixels.at<cv::Vec3f>(0, 0)[1], ChainEngine::encodeValue(-16.0), 1e-4);
}

// ---- PIPE-COMPILE-1, step 4: what is done on light and what on its encoding

namespace
{
    // A grey frame given as encoded values, in linear light as the engine
    // hands frames on.
    Frame greyLight(float encoded, int w = 64, int h = 64)
    {
        Frame f;
        f.pixels = cv::Mat(h, w, CV_32FC3, cv::Scalar::all(ChainEngine::linearValue(encoded)));
        f.domain = Frame::Domain::Linear;
        f.resetAffine();
        return f;
    }

    float encodedAt(const Frame &f, int x, int y)
    {
        return static_cast<float>(ChainEngine::encodeValue(f.domain == Frame::Domain::Linear ? f.pixels.at<cv::Vec3f>(y, x)[1]
                                                                                           : ChainEngine::linearValue(f.pixels.at<cv::Vec3f>(y, x)[1])));
    }

    json fullLane(const char *id, json steps, const char *blend, double strength)
    {
        json l = lane(id, "full", json::object(), std::move(steps));
        l["mask"]["feather"] = 0.0;
        l["merge"] = {{"blend", blend}, {"strength", strength}};
        return l;
    }

    json splitOf(json l) { return json::array({{{"id", "ll_split"}, {"tool", "split"}, {"lanes", json::array({std::move(l)})}}}); }
}

TEST(LinearLight, ALaneIsMergedOnLight)
{
    // Trunk: encoded 0.2. Lane: two stops up, merged at half strength:
    // half way between the two amounts of light, not between their codes.
    const double trunk = ChainEngine::linearValue(0.2), lane_light = 4.0 * trunk;
    Frame f = greyLight(0.2f);
    compile(splitOf(fullLane("ll_a", json::array({tool("ll_e", "exposure", {{"ev", 2.0}})}), "normal", 0.5))).render(f);
    EXPECT_EQ(f.domain, Frame::Domain::Linear) << "a split hands on light";
    EXPECT_NEAR(f.pixels.at<cv::Vec3f>(10, 10)[1], 0.5 * (trunk + lane_light), 1e-6);
    const double on_codes = 0.5 * (0.2 + ChainEngine::encodeValue(lane_light));
    EXPECT_GT(std::fabs(encodedAt(f, 10, 10) - on_codes), 0.01) << "this is not the mix of the encoded values";
}

TEST(LinearLight, LinearAddAddsLightAndClipsNothing)
{
    // A lane of the picture itself added to the trunk: twice the light,
    // above white here, and still there for a later step to bring back.
    Frame f = greyLight(0.9f);
    const double light = ChainEngine::linearValue(0.9);
    compile(splitOf(fullLane("ll_b", json::array(), "linear_add", 1.0))).render(f);
    EXPECT_NEAR(f.pixels.at<cv::Vec3f>(5, 5)[1], 2.0 * light, 1e-6);
    EXPECT_GT(f.pixels.at<cv::Vec3f>(5, 5)[1], 1.0f);

    // The same on one node: in + s·f(in), f two stops down.
    Frame g = greyLight(0.9f);
    json node = tool("ll_n", "exposure", {{"ev", -2.0}});
    node["blend"] = "linear_add";
    node["strength"] = 0.5;
    compile(json::array({node})).render(g);
    ChainEngine::ensure(g, Frame::Domain::Linear);
    EXPECT_NEAR(g.pixels.at<cv::Vec3f>(5, 5)[1], light + 0.5 * 0.25 * light, 1e-5);
}

TEST(LinearLight, AnyOtherBlendIsTakenOnEncodedValuesAndMergedOnLight)
{
    // Multiply of encoded 0.5 with itself is encoded 0.25, whatever the
    // light behind the codes; at full strength that is the result.
    Frame f = greyLight(0.5f);
    compile(splitOf(fullLane("ll_c", json::array(), "multiply", 1.0))).render(f);
    EXPECT_NEAR(encodedAt(f, 5, 5), 0.25f, 2e-4);
}

TEST(LinearLight, ATonalMaskReadsTheEncodedPicture)
{
    // Encoded mid-grey is 0.214 of the light. A luminance mask from 0.45
    // up covers it: it reads what is seen, not the light.
    Frame f = greyLight(0.5f);
    json l = lane("ll_d", "luminance", {{"lo", 0.45}, {"hi", 1.0}, {"knee", 0.0}}, json::array({tool("ll_x", "exposure", {{"ev", 1.0}})}));
    l["mask"]["feather"] = 0.0;
    compile(splitOf(l)).render(f);
    EXPECT_NEAR(f.pixels.at<cv::Vec3f>(5, 5)[1], 2.0 * ChainEngine::linearValue(0.5), 1e-6) << "the lane did not reach mid-grey";

    // A colour-range mask finds a hue by its encoded saturation likewise.
    Frame g;
    g.pixels = cv::Mat(32, 32, CV_32FC3, cv::Scalar(ChainEngine::linearValue(0.8), ChainEngine::linearValue(0.5), ChainEngine::linearValue(0.5)));
    g.domain = Frame::Domain::Linear;
    g.resetAffine();
    LaneMask blue;
    std::string error;
    ASSERT_TRUE(LaneMask::parse(json{{"components", json::array({{{"source", "color_range"},
                                                                    {"params", {{"hue", 240}, {"range", 20}, {"sat_min", 0.3}, {"softness", 0.0}}}}})}},
                                blue, error))
        << error;
    cv::Mat coverage;
    blue.coverage(g, coverage);
    // Encoded (0.5, 0.5, 0.8): saturation 0.375, above the 0.3 asked for.
    // Read as light it would be 0.65 and pass too; the hue is what both
    // agree on, so the test is the saturation edge from the other side:
    EXPECT_FLOAT_EQ(coverage.at<float>(4, 4), 1.0f);
    LaneMask strict;
    ASSERT_TRUE(LaneMask::parse(json{{"components", json::array({{{"source", "color_range"},
                                                                    {"params", {{"hue", 240}, {"range", 20}, {"sat_min", 0.5}, {"softness", 0.0}}}}})}},
                                strict, error))
        << error;
    strict.coverage(g, coverage);
    EXPECT_FLOAT_EQ(coverage.at<float>(4, 4), 0.0f) << "saturation was read from the light (0.65), not from the picture (0.375)";
}

TEST(LinearLight, ResamplingAndBlurAverageLight)
{
    // One-pixel black and white stripes shrunk to half: half the light,
    // which is encoded 0.735, not the 0.5 an average of the codes gives.
    Frame stripes;
    stripes.pixels = cv::Mat(64, 64, CV_32FC3, cv::Scalar::all(0));
    for (int x = 0; x < 64; x += 2)
        stripes.pixels.col(x).setTo(cv::Scalar::all(1));
    stripes.domain = Frame::Domain::Encoded;
    stripes.resetAffine();
    Frame half = stripes;
    half.pixels = stripes.pixels.clone();
    ChainEngine::scaleFrame(half, 0.5);
    EXPECT_EQ(half.domain, Frame::Domain::Linear);
    EXPECT_NEAR(half.pixels.at<cv::Vec3f>(10, 10)[1], 0.5f, 1e-4);
    EXPECT_NEAR(encodedAt(half, 10, 10), ChainEngine::encodeValue(0.5), 1e-4);

    // A wide blur over the stripes: the same half of the light. With the
    // tool's flag off the codes are averaged instead.
    auto blurred = [&](bool as_light)
    {
        Frame f = stripes;
        f.pixels = stripes.pixels.clone();
        compile(json::array({tool("ll_bl", "blur", {{"radius", 0.1}, {"linear", as_light}})})).render(f);
        return encodedAt(f, 32, 32);
    };
    EXPECT_NEAR(blurred(true), ChainEngine::encodeValue(0.5), 5e-3);
    EXPECT_NEAR(blurred(false), 0.5, 5e-3);
}

TEST(LinearLight, AVignetteTakesLightAway)
{
    // The corner keeps (1 − amount·falloff) of its light; the centre all.
    Frame f = greyLight(0.8f, 200, 200), plain = greyLight(0.8f, 200, 200);
    compile(json::array({tool("ll_v", "vignette", {{"amount", 0.5}})})).render(f);
    EXPECT_EQ(f.domain, Frame::Domain::Linear);
    EXPECT_NEAR(f.pixels.at<cv::Vec3f>(100, 100)[1], plain.pixels.at<cv::Vec3f>(100, 100)[1], 1e-4);
    const float kept = f.pixels.at<cv::Vec3f>(1, 1)[1] / plain.pixels.at<cv::Vec3f>(1, 1)[1];
    EXPECT_GT(kept, 0.45f);
    EXPECT_LT(kept, 0.75f);
    // The same share of the light whatever the tone: a multiply.
    Frame dark = greyLight(0.3f, 200, 200), dark_plain = greyLight(0.3f, 200, 200);
    compile(json::array({tool("ll_v", "vignette", {{"amount", 0.5}})})).render(dark);
    EXPECT_NEAR(dark.pixels.at<cv::Vec3f>(1, 1)[1] / dark_plain.pixels.at<cv::Vec3f>(1, 1)[1], kept, 1e-4);
}

TEST(SingleClip, TheToolsThatReadZeroToOneSaySo)
{
    std::set<std::string> clipping;
    for (const AdjustmentTool *t : ToolRegistry::instance().tools())
        if (t->descriptor().clips_input)
            clipping.insert(t->descriptor().id);
    EXPECT_EQ(clipping, (std::set<std::string>{"gamma", "levels", "curves", "hsl", "lut"}));
    // A crop only takes a view; whatever resamples does it on light, and
    // light is what a blur spreads and a vignette takes away (§4).
    EXPECT_EQ(ToolRegistry::instance().find("crop")->descriptor().domain, ToolDomain::Either);
    for (const char *id : {"rotate", "perspective", "blur", "vignette"})
        EXPECT_EQ(ToolRegistry::instance().find(id)->descriptor().domain, ToolDomain::Linear) << id;
    for (const char *id : {"sharpen", "clarity", "dehaze", "denoise", "grain", "luma_key", "hsl"})
        EXPECT_EQ(ToolRegistry::instance().find(id)->descriptor().domain, ToolDomain::Encoded) << id;
}

// ---- PIPE-COMPILE-1, step 3: a run of colour steps is compiled

namespace
{
    std::vector<Op> opsOf(const RenderPlan &plan)
    {
        std::vector<Op> ops;
        for (const auto &n : plan.nodes())
            EXPECT_TRUE(Compiled::lowerNode(*n.tool, *n.state, n.blend, n.strength, ops)) << n.tool->id();
        return ops;
    }
    std::string kinds(const std::vector<Op> &ops)
    {
        std::string out;
        for (const Op &op : ops)
            out += op.kind == Op::Kind::Matrix ? 'M' : op.kind == Op::Kind::EncAffine ? 'A' : op.kind == Op::Kind::EncCurve ? 'C' : 'K';
        return out;
    }
    // The chain rendered on a real-shaped picture, as encoded floats.
    cv::Mat encodedRender(const json &chain)
    {
        Frame f = ChainEngine::fromBgr8(rampBase(640, 480));
        f.resetAffine();
        compile(chain).render(f, 0, nullptr, RenderPlan::RenderOptions());
        ChainEngine::ensure(f, Frame::Domain::Encoded);
        return f.pixels;
    }
    json eightColourSteps()
    {
        return json::array({tool("c1", "exposure", {{"ev", 0.6}}), tool("c2", "white_balance", {{"temperature", 0.3}, {"tint", -0.1}}),
                            tool("c3", "bright_contrast", {{"brightness", 0.05}, {"contrast", 0.3}}),
                            tool("c4", "saturation", {{"amount", 0.35}}), tool("c5", "hue", {{"degrees", 25}}),
                            tool("c6", "gamma", {{"gamma", 1.3}}),
                            tool("c7", "levels", {{"in_black", 0.05}, {"in_white", 0.9}, {"gamma", 1.2}}),
                            tool("c8", "color_filter", {{"density", 0.3}})});
    }
    struct PassesGuard
    {
        Compiled::Passes saved = Compiled::passesForTests();
        ~PassesGuard() { Compiled::passesForTests() = saved; }
    };
}

TEST(CompiledOps, NeighboursMergeAndNothingIsDropped)
{
    std::vector<Op> ops = opsOf(compile(eightColourSteps()));
    EXPECT_EQ(kinds(ops), "MMAMMCCM") << "one op a node";
    Compiled::optimise(ops);
    // exposure·white balance | contrast | saturation·hue | gamma·levels | filter
    EXPECT_EQ(kinds(ops), "MAMCM");

    // A stop up and a stop down is nothing at all.
    ops = opsOf(compile(json::array({tool("u", "exposure", {{"ev", 1.0}}), tool("d", "exposure", {{"ev", -1.0}})})));
    Compiled::optimise(ops);
    EXPECT_TRUE(ops.empty());

    // Contrast next to a curve is one curve; around a matrix it is not.
    ops = opsOf(compile(json::array({tool("a", "bright_contrast", {{"contrast", 0.2}}), tool("g", "gamma", {{"gamma", 0.8}}),
                                     tool("b", "bright_contrast", {{"brightness", 0.1}})})));
    Compiled::optimise(ops);
    EXPECT_EQ(kinds(ops), "C");

    // A grade is a kernel and merges with nothing.
    ops = opsOf(compile(json::array({tool("e", "exposure", {{"ev", 0.5}}), tool("k", "color_grade", {{"shadows_amount", 0.4}}),
                                     tool("f", "exposure", {{"ev", 0.5}})})));
    Compiled::optimise(ops);
    EXPECT_EQ(kinds(ops), "MKM");
}

TEST(CompiledOps, EachPassLeavesThePictureAsItWas)
{
    // §5: the same picture with a pass on and off, within 1e-4 encoded.
    PassesGuard guard;
    const std::vector<std::pair<std::string, json>> chains = {
        {"eight colour steps", eightColourSteps()},
        {"contrast, curve, contrast", json::array({tool("a", "bright_contrast", {{"contrast", 0.2}}), tool("g", "gamma", {{"gamma", 0.8}}),
                                                   tool("b", "bright_contrast", {{"brightness", 0.1}})})},
        {"a stop up, a grade, half a stop down", json::array({tool("e", "exposure", {{"ev", 1.0}}), tool("k", "color_grade", {{"midtones_amount", 0.4}}),
                                                             tool("f", "exposure", {{"ev", -0.5}}), tool("n", "saturation", {{"amount", 1e-12}})})}};
    for (const auto &[name, chain] : chains)
    {
        Compiled::passesForTests() = Compiled::Passes();
        const cv::Mat all_on = encodedRender(chain);
        for (int pass = 0; pass < 4; ++pass)
        {
            Compiled::Passes p;
            (pass == 0 ? p.identity : pass == 1 ? p.merge : pass == 2 ? p.group : p.fuse) = false;
            Compiled::passesForTests() = p;
            EXPECT_LE(cv::norm(encodedRender(chain), all_on, cv::NORM_INF), 1e-4)
                << name << ", without "
                << (pass == 0 ? "identity removal" : pass == 1 ? "merging" : pass == 2 ? "domain grouping" : "the per-channel tables");
        }
    }
}

TEST(CompiledOps, AProgramFoldsConversionsIntoOneTableAChannel)
{
    // "To encoded, contrast, back to linear" between two matrices is one
    // function of one channel's value. The program reads it from one
    // table; the result is what the three passes give, on values inside
    // the tables, outside them (above 4, below 0) and on what is not a
    // number.
    PassesGuard guard;
    std::vector<Op> ops = opsOf(compile(json::array({
        tool("f1", "white_balance", {{"temperature", 0.3}, {"tint", -0.2}}), // a gain a channel: its own table each
        tool("f2", "bright_contrast", {{"contrast", 0.3}, {"brightness", 0.05}}),
        tool("f3", "saturation", {{"amount", 0.4}}),
        tool("f4", "curves", {{"red", json::array({json::array({0, 0.1}), json::array({0.5, 0.6}), json::array({1, 0.95})})}}),
        tool("f5", "exposure", {{"ev", -0.3}})})));
    Compiled::optimise(ops);
    ASSERT_EQ(kinds(ops), "MAMCM");

    const int w = 203, h = 7; // not a multiple of four values a row
    cv::Mat picture(h, w, CV_32FC3);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x)
        {
            const float t = static_cast<float>(x) / (w - 1);
            picture.at<cv::Vec3f>(y, x) = cv::Vec3f(t, 1.0f - t, 0.5f * t + 0.1f * y);
        }
    picture.at<cv::Vec3f>(1, 10) = cv::Vec3f(-0.2f, 0.5f, 6.0f);     // below black, above the tables
    picture.at<cv::Vec3f>(2, 100) = cv::Vec3f(40.0f, -3.0f, 0.0f);
    picture.at<cv::Vec3f>(3, 57)[1] = std::numeric_limits<float>::quiet_NaN();

    for (Frame::Domain entering : {Frame::Domain::Linear, Frame::Domain::Encoded})
    {
        Compiled::passesForTests() = Compiled::Passes();
        cv::Mat fused = picture.clone();
        Frame::Domain fused_domain = entering;
        Compiled::execute(ops, fused, fused_domain);
        Compiled::Passes off;
        off.fuse = false;
        Compiled::passesForTests() = off;
        cv::Mat plain = picture.clone();
        Frame::Domain plain_domain = entering;
        Compiled::execute(ops, plain, plain_domain);
        ASSERT_EQ(fused_domain, plain_domain);
        // Compared as encoded values, where 1e-4 means what it does to an eye.
        if (fused_domain == Frame::Domain::Linear)
        {
            ChainEngine::toEncoded(fused);
            ChainEngine::toEncoded(plain);
        }
        cv::patchNaNs(fused, -7.0);
        cv::patchNaNs(plain, -7.0);
        EXPECT_LE(cv::norm(fused, plain, cv::NORM_INF), 1e-4) << (entering == Frame::Domain::Linear ? "linear in" : "encoded in");
    }

    // A program asked to end in light does: a lane is merged there.
    Compiled::passesForTests() = Compiled::Passes();
    std::vector<Op> curve = opsOf(compile(json::array({tool("f6", "gamma", {{"gamma", 1.4}})})));
    const auto lane = Compiled::program(curve, Frame::Domain::Linear, Frame::Domain::Linear);
    EXPECT_EQ(Compiled::leaving(*lane), Frame::Domain::Linear);
    cv::Mat grey(4, 9, CV_32FC3, cv::Scalar::all(ChainEngine::linearValue(0.5)));
    Compiled::execute(*lane, grey);
    EXPECT_NEAR(grey.at<cv::Vec3f>(2, 5)[1], ChainEngine::linearValue(std::pow(0.5, 1.0 / 1.4)), 1e-5);

    // Gains alone on a picture that came encoded hand it back encoded.
    std::vector<Op> gain = opsOf(compile(json::array({tool("f7", "exposure", {{"ev", 1.0}})})));
    const auto after_encoded = Compiled::program(gain, Frame::Domain::Encoded);
    EXPECT_EQ(Compiled::leaving(*after_encoded), Frame::Domain::Encoded);
    cv::Mat half(4, 9, CV_32FC3, cv::Scalar::all(0.5));
    Compiled::execute(*after_encoded, half);
    EXPECT_NEAR(half.at<cv::Vec3f>(1, 1)[0], ChainEngine::encodeValue(2.0 * ChainEngine::linearValue(0.5)), 1e-5);
}

TEST(CompiledOps, CompilingAThirtyNodeChainIsCheap)
{
    // §1: compiling is done for every render, so it has to cost next to
    // nothing: lowering thirty nodes, merging them and working out the
    // program (its tables included) in under 0.3 ms.
    json chain = json::array();
    for (int i = 0; i < 30; ++i)
    {
        const std::string id = "t" + std::to_string(i);
        switch (i % 6)
        {
        case 0: chain.push_back(tool(id.c_str(), "exposure", {{"ev", 0.1 + 0.01 * i}})); break;
        case 1: chain.push_back(tool(id.c_str(), "bright_contrast", {{"contrast", 0.05 + 0.01 * i}})); break;
        case 2: chain.push_back(tool(id.c_str(), "saturation", {{"amount", 0.1 + 0.01 * i}})); break;
        case 3: chain.push_back(tool(id.c_str(), "gamma", {{"gamma", 1.1 + 0.01 * i}})); break;
        case 4: chain.push_back(tool(id.c_str(), "white_balance", {{"temperature", 0.05 + 0.01 * i}})); break;
        default: chain.push_back(tool(id.c_str(), "hue", {{"degrees", 5 + i}})); break;
        }
    }
    const RenderPlan plan = compile(chain);
    ASSERT_EQ(plan.size(), 30u);
    double best = 1e9;
    size_t stages = 0;
    for (int round = 0; round < 30; ++round)
    {
        const auto start = std::chrono::steady_clock::now();
        std::vector<Op> ops;
        for (const auto &n : plan.nodes())
            Compiled::lowerNode(*n.tool, *n.state, n.blend, n.strength, ops);
        Compiled::optimise(ops);
        const auto mid = std::chrono::steady_clock::now();
        const auto program = Compiled::program(ops, Frame::Domain::Linear);
        if (round == 29)
            std::printf("of which the program: %.3f ms (%s)\n",
                        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - mid).count(), kinds(ops).c_str());
        best = std::min(best, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
        stages = ops.size();
    }
    EXPECT_GT(stages, 5u) << "the chain merged to almost nothing: not much of a measure";
    // The 0.3 ms is for a machine at full speed. On one that is held back
    // (Low Power Mode, a hot case) the limit grows by as much as a fixed
    // piece of arithmetic is slower than it is at full speed here.
    volatile double sink = 0;
    double reference = 1e9;
    for (int round = 0; round < 7; ++round)
    {
        const auto start = std::chrono::steady_clock::now();
        double sum = 0;
        for (int i = 1; i <= 20000; ++i)
            sum += std::pow(i * 5e-5, 1.0 / 2.4);
        sink = sum;
        reference = std::min(reference, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
    }
    const double kReferenceAtFullSpeed = 0.1; // ms on the development Mac at full speed
    const double limit = 0.3 * std::max(1.0, reference / kReferenceAtFullSpeed);
    std::printf("reference arithmetic: %.3f ms, limit %.3f ms\n", reference, limit);
    EXPECT_LT(best, limit) << "compiling 30 nodes took " << best << " ms at best";
    std::printf("compiling 30 nodes (%zu ops after merging): %.3f ms at best\n", stages, best);
}

TEST(LinearLight, ThePackToEightBitsIsTheClipTheTransferAndTheRounding)
{
    // §2, out, in one pass: against the three steps done one by one, for a
    // linear and an encoded frame, three bytes a pixel and four.
    const int w = 131, h = 5; // not a multiple of four pixels a row
    for (Frame::Domain domain : {Frame::Domain::Linear, Frame::Domain::Encoded})
    {
        Frame f;
        f.pixels = cv::Mat(h, w, CV_32FC3);
        f.domain = domain;
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x)
                f.pixels.at<cv::Vec3f>(y, x) = cv::Vec3f(-0.2f + 1.4f * x / (w - 1), 0.001f * x, 1.0f - static_cast<float>(x) / (w - 1));
        f.pixels.at<cv::Vec3f>(2, 17)[0] = std::numeric_limits<float>::quiet_NaN();
        f.pixels.at<cv::Vec3f>(2, 130)[2] = std::numeric_limits<float>::quiet_NaN(); // in the row's tail
        const cv::Mat three = ChainEngine::toBgr8(f), four = ChainEngine::toBgrx8(f);
        ASSERT_EQ(three.type(), CV_8UC3);
        ASSERT_EQ(four.type(), CV_8UC4);
        int worst = 0;
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x)
            {
                const cv::Vec3f v = f.pixels.at<cv::Vec3f>(y, x);
                for (int c = 0; c < 3; ++c)
                {
                    double e = v[c] != v[c] ? 0.0 : std::min(1.0, std::max(0.0, static_cast<double>(v[c])));
                    if (domain == Frame::Domain::Linear)
                        e = ChainEngine::encodeValue(e);
                    const int expected = static_cast<int>(std::lround(e * 255.0));
                    worst = std::max(worst, std::abs(expected - three.at<cv::Vec3b>(y, x)[c]));
                    EXPECT_EQ(three.at<cv::Vec3b>(y, x)[c], four.at<cv::Vec4b>(y, x)[c]);
                }
                EXPECT_EQ(four.at<cv::Vec4b>(y, x)[3], 255);
            }
        // (A value that sits on the boundary between two codes may round either way.)
        EXPECT_LE(worst, 1) << (domain == Frame::Domain::Linear ? "linear" : "encoded");
    }
    // Every code survives the round trip: in as 8 bits, out as the same 8 bits.
    cv::Mat codes(1, 256, CV_8UC3);
    for (int i = 0; i < 256; ++i)
        codes.at<cv::Vec3b>(0, i) = cv::Vec3b(static_cast<uchar>(i), static_cast<uchar>(255 - i), static_cast<uchar>(i));
    const cv::Mat back = ChainEngine::toBgrx8(ChainEngine::fromBgr8(codes));
    for (int i = 0; i < 256; ++i)
        for (int c = 0; c < 3; ++c)
            ASSERT_EQ(back.at<cv::Vec4b>(0, i)[c], codes.at<cv::Vec3b>(0, i)[c]) << i;
}

TEST(LinearLight, TheTransferFunctionsHandleARowOfAnyLengthAndAnyValue)
{
    // The four-at-a-time path and the plain one, on one row: values in the
    // tables, outside them, negative, and not a number.
    for (int n : {1, 3, 4, 7, 64, 131})
    {
        cv::Mat row(1, n, CV_32FC1);
        for (int i = 0; i < n; ++i)
            row.at<float>(0, i) = -0.5f + 4.6f * i / std::max(1, n - 1); // up to 4.1: past E's table
        if (n > 5)
        {
            row.at<float>(0, 2) = 30.0f;
            row.at<float>(0, 5) = std::numeric_limits<float>::quiet_NaN();
        }
        cv::Mat encoded = row.clone(), linear = row.clone();
        ChainEngine::toEncoded(encoded);
        ChainEngine::toLinear(linear);
        for (int i = 0; i < n; ++i)
        {
            const float v = row.at<float>(0, i);
            if (v != v)
            {
                EXPECT_EQ(encoded.at<float>(0, i), 0.0f);
                EXPECT_EQ(linear.at<float>(0, i), 0.0f);
                continue;
            }
            EXPECT_NEAR(encoded.at<float>(0, i), ChainEngine::encodeValue(v), 1e-5) << n << " at " << i;
            EXPECT_NEAR(linear.at<float>(0, i), ChainEngine::linearValue(v), 1e-5 * std::max(1.0, ChainEngine::linearValue(v))) << n << " at " << i;
        }
    }
}

TEST(CompiledOps, StrengthFoldsIntoTheOp)
{
    // in + s·(f(in) − in), taken in the op's domain: half a +1 EV is ×1.5
    // of the light; half a gamma is half way along the curve.
    std::vector<Op> ops;
    json half_stop = tool("e", "exposure", {{"ev", 1.0}});
    half_stop["strength"] = 0.5;
    ops = opsOf(compile(json::array({half_stop})));
    ASSERT_EQ(kinds(ops), "M");
    EXPECT_NEAR(ops[0].m[0][0], 1.5, 1e-12);
    json half_gamma = tool("g", "gamma", {{"gamma", 2.0}});
    half_gamma["strength"] = 0.5;
    ops = opsOf(compile(json::array({half_gamma})));
    ASSERT_EQ(kinds(ops), "C");
    EXPECT_NEAR((*ops[0].curve[0])[1024], 0.25 + 0.5 * (std::sqrt(0.25) - 0.25), 1e-6);
    // No strength at all is no op; any blend but normal is a kernel.
    json none = tool("z", "exposure", {{"ev", 1.0}});
    none["strength"] = 0.0;
    EXPECT_TRUE(opsOf(compile(json::array({none}))).empty());
    json screened = tool("s", "exposure", {{"ev", 1.0}});
    screened["blend"] = "screen";
    EXPECT_EQ(kinds(opsOf(compile(json::array({screened})))), "K");
}

TEST(CompiledOps, AKeyIsWhatTheNodesDoNotHowTheyAreWritten)
{
    auto keyOf = [](const json &chain) {
        RenderPlan plan = compile(chain);
        return plan.nodes().empty() ? std::string() : plan.nodes().back().prefix_hash;
    };
    const std::string written = keyOf(json::array({tool("a", "white_balance", {{"temperature", 0.3}, {"tint", 0.0}})}));
    EXPECT_EQ(written, keyOf(json::array({tool("b", "white_balance", {{"temperature", 0.3}, {"tint", 0}})}))) << "0.0 and 0";
    EXPECT_EQ(written, keyOf(json::array({tool("c", "white_balance", {{"temperature", 0.3}})}))) << "a default left out";
    json full = tool("d", "white_balance", {{"temperature", 0.3}});
    full["strength"] = 1.0;
    full["blend"] = "normal";
    EXPECT_EQ(written, keyOf(json::array({full}))) << "the composition spelled out";
    EXPECT_NE(written, keyOf(json::array({tool("e", "white_balance", {{"temperature", 0.31}})})));
    EXPECT_EQ(written.rfind("e" + std::to_string(ChainEngine::kEngineEpoch) + ":", 0), 0u) << "the epoch leads every key";

    // A node that changes nothing adds nothing to the key of what follows.
    const json wb = tool("w", "white_balance", {{"temperature", 0.3}});
    const std::string with_nothing =
        keyOf(json::array({wb, tool("n", "saturation", {{"amount", 1e-12}}), tool("x", "exposure", {{"ev", 0.5}})}));
    EXPECT_EQ(with_nothing, keyOf(json::array({wb, tool("x", "exposure", {{"ev", 0.5}})})));
    // Order is part of what a chain does.
    EXPECT_NE(keyOf(json::array({wb, tool("g", "gamma", {{"gamma", 1.2}})})), keyOf(json::array({tool("g", "gamma", {{"gamma", 1.2}}), wb})));
    // Two tools that amount to the same op are the same key: +1 EV, and a mixer doubling each channel.
    EXPECT_EQ(keyOf(json::array({tool("x", "exposure", {{"ev", 1.0}})})),
              keyOf(json::array({tool("m", "channel_mixer", {{"red_r", 2.0}, {"green_g", 2.0}, {"blue_b", 2.0}})})));
}

TEST(CompiledOps, ARunCutAnywhereIsTheSamePicture)
{
    // Dragging cuts the run in front of the node being changed; the cut
    // must not show.
    const json chain = eightColourSteps();
    const cv::Mat whole = encodedRender(chain);
    for (size_t cut = 1; cut < chain.size(); ++cut)
    {
        Frame f = ChainEngine::fromBgr8(rampBase(640, 480));
        f.resetAffine();
        RenderPlan::RenderOptions o;
        o.fuse_break_before = cut;
        compile(chain).render(f, 0, nullptr, o);
        ChainEngine::ensure(f, Frame::Domain::Encoded);
        EXPECT_LE(cv::norm(f.pixels, whole, cv::NORM_INF), 1e-4) << "cut before node " << cut;
    }
    // And not fused at all (each node its own run).
    Frame f = ChainEngine::fromBgr8(rampBase(640, 480));
    f.resetAffine();
    RenderPlan::RenderOptions o;
    o.fuse_pointwise = false;
    compile(chain).render(f, 0, nullptr, o);
    ChainEngine::ensure(f, Frame::Domain::Encoded);
    EXPECT_LE(cv::norm(f.pixels, whole, cv::NORM_INF), 1e-4);
}

// ---- PIPE-COMPILE-1 §7: masked lanes

namespace
{
    struct Rendered
    {
        cv::Mat encoded;
        std::string stages;
    };

    Rendered renderOptimised(const json &chain, bool optimise)
    {
        Frame f = ChainEngine::fromBgr8(rampBase(640, 480));
        f.resetAffine();
        RenderPlan::RenderOptions o;
        o.optimise = optimise;
        o.timings = std::make_shared<RenderTimings>();
        compile(chain).render(f, 0, nullptr, o);
        ChainEngine::ensure(f, Frame::Domain::Encoded);
        return {f.pixels, o.timings->summary()};
    }
}

TEST(MaskedLanes, ASplitOfColourLanesIsThePictureOfTheForkAndMergePath)
{
    // (Node ids are unique in a document, so each lane gets its own.)
    auto colourSteps = [](const std::string &p)
    {
        return json::array({tool((p + "1").c_str(), "exposure", {{"ev", 0.7}}), tool((p + "2").c_str(), "saturation", {{"amount", 0.5}}),
                            tool((p + "3").c_str(), "curves",
                                 {{"rgb", json::array({json::array({0, 0.05}), json::array({0.5, 0.42}), json::array({1, 0.97})})}})});
    };
    json warm = json::array({tool("m4", "white_balance", {{"temperature", 0.3}}), tool("m5", "bright_contrast", {{"contrast", 0.3}})});
    auto withMerge = [](json l, const char *blend, double strength)
    {
        l["merge"] = {{"blend", blend}, {"strength", strength}};
        return l;
    };
    json bright = lane("ml_lum", "luminance", {{"lo", 0.35}, {"hi", 1.0}, {"knee", 0.2}}, warm);
    json left = lane("ml_lin", "linear", {{"x0", 0.2}, {"y0", 0.5}, {"x1", 0.8}, {"y1", 0.5}}, colourSteps("ma"));
    json spot = smallEllipse("ml_spot", colourSteps("mb"));
    json bare = withMerge(lane("ml_bare", "radial", {{"cx", 0.7}, {"cy", 0.6}, {"rx", 0.2}, {"ry", 0.3}, {"softness", 0.4}}, json::array()), "linear_add", 0.5);
    auto split = [](const char *id, json lanes) { return json{{"id", id}, {"tool", "split"}, {"lanes", std::move(lanes)}}; };

    std::vector<std::pair<std::string, json>> cases = {
        {"one lane", json::array({split("ms1", json::array({left}))})},
        {"a lane in a small box", json::array({split("ms2", json::array({spot}))})},
        {"a blend and a strength", json::array({split("ms3", json::array({withMerge(left, "screen", 0.6)}))})},
        {"three lanes: each starts from the split's input, each merges over the one before",
         json::array({split("ms4", json::array({bright, withMerge(left, "multiply", 0.8), spot}))})},
        {"a lane with no steps that adds the picture to itself", json::array({split("ms5", json::array({left, bare}))})},
        {"steps before and after the split",
         json::array({tool("m6", "exposure", {{"ev", -0.4}}), split("ms6", json::array({bright, spot})), tool("m7", "saturation", {{"amount", -0.3}})})},
        {"a split of colour lanes inside a lane", nestedChain(2)},
        {"three levels", nestedChain(3)},
    };
    const Rendered untouched = renderOptimised(json::array(), true);
    for (const auto &[name, chain] : cases)
    {
        const Rendered on = renderOptimised(chain, true), off = renderOptimised(chain, false);
        EXPECT_LE(cv::norm(on.encoded, off.encoded, cv::NORM_INF), 1e-4) << name;
        EXPECT_GT(cv::norm(on.encoded, untouched.encoded, cv::NORM_INF), 0.02) << name << ": the chain did nothing";
        EXPECT_NE(on.stages.find("masked lanes"), std::string::npos) << name << ": " << on.stages;
        EXPECT_EQ(off.stages.find("masked lanes"), std::string::npos) << name << ": " << off.stages;
    }
}

TEST(MaskedLanes, ALaneWithASpatialStepOrAViewKeepsItsFork)
{
    // A blur needs the pixels around a strip; a soloed lane needs the
    // lane's own picture. Neither split is rendered as masked lanes.
    json blurred = json::array({{{"id", "mv1"}, {"tool", "split"}, {"lanes", json::array({smallEllipse("mv_a", json::array({tool("mv2", "blur", {{"radius", 0.01}})}))})}}});
    EXPECT_EQ(renderOptimised(blurred, true).stages.find("masked lanes"), std::string::npos);

    json colour = json::array({{{"id", "mv3"}, {"tool", "split"}, {"lanes", json::array({smallEllipse("mv_b", json::array({tool("mv4", "exposure", {{"ev", 1.0}})}))})}}});
    Frame f = ChainEngine::fromBgr8(rampBase(640, 480));
    f.resetAffine();
    RenderPlan::RenderOptions o;
    o.solo_lane_id = "mv_b";
    o.timings = std::make_shared<RenderTimings>();
    compile(colour).render(f, 0, nullptr, o);
    EXPECT_EQ(o.timings->summary().find("masked lanes"), std::string::npos) << o.timings->summary();
    EXPECT_EQ(f.domain, Frame::Domain::Encoded) << "a solo view is drawn on encoded values";
}

// ---- PIPE-COMPILE-1 §10: seeing what was compiled

TEST(CompiledPlan, ARenderSaysWhatItWasCompiledTo)
{
    json curve = {{"rgb", json::array({json::array({0, 0.05}), json::array({0.5, 0.42}), json::array({1, 0.97})})}};
    json chain = json::array({
        tool("p1", "exposure", {{"ev", 0.5}}), tool("p2", "saturation", {{"amount", 0.3}}), tool("p3", "curves", curve),
        tool("p4", "sharpen", {{"amount", 1.0}}), tool("p5", "exposure", {{"ev", -0.2}}),
        {{"id", "p6"}, {"tool", "split"}, {"lanes", json::array({smallEllipse("pl_a", json::array({tool("p7", "curves", curve)})),
                                                                smallEllipse("pl_b", json::array({tool("p8", "blur", {{"radius", 0.01}})}))})}},
        {{"id", "p9"}, {"tool", "split"}, {"lanes", json::array({smallEllipse("pl_c", json::array({tool("p10", "curves", curve), tool("p11", "gamma", {{"gamma", 1.2}})})),
                                                                smallEllipse("pl_d", json::array({tool("p12", "hue", {{"degrees", 20}})}))})}},
        tool("p13", "rotate", {{"angle", 5.0}}), crop(0.2, 0.2, 0.6, 0.6, "p14")});
    auto planOf = [&chain](bool optimise)
    {
        Frame f = ChainEngine::fromBgr8(rampBase(640, 480));
        f.resetAffine();
        RenderPlan::RenderOptions o;
        o.optimise = optimise;
        o.timings = std::make_shared<RenderTimings>();
        compile(chain).render(f, 0, nullptr, o);
        return o.timings->plan;
    };
    // Two matrices are one, two curves one; a lane with a blur keeps its
    // fork, a split of colour lanes does not; the straighten and its crop
    // are one resampling.
    EXPECT_EQ(planOf(true), "run[M C] sharpen run[M] split{run[C] | blur} split{run[C] | run[M]} geometry[rotate crop]");
    // Unmerged: every op, every lane with its fork, every geometry node.
    EXPECT_EQ(planOf(false), "run[M M C] sharpen run[M] split{run[C] | blur} split{run[C C] | run[M]} rotate crop");
}

// ---- PIPE-COMPILE-1 §7: geometry merge

namespace
{
    // Fine detail everywhere (two-pixel checks over a ramp), so that a
    // resampling shows.
    cv::Mat detailedBase(int w = 640, int h = 480)
    {
        cv::Mat img = rampBase(w, h);
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x)
                if (((x / 2) + (y / 2)) % 2 == 0)
                    img.at<cv::Vec3b>(y, x) += cv::Vec3b(70, 70, 70);
        return img;
    }

    // `detailed`: with the checks. A check is two pixels, and a warp
    // places its samples to 1/32 of a pixel, so two routes to one picture
    // may differ there by more than they do on the ramp alone.
    // Two routes to one picture agree to this, not to the 1e-4 of the
    // colour passes: a warp reads its samples from a table of 32 positions
    // a pixel, and a map composed differently rounds into it differently.
    // A quarter of an 8-bit level.
    constexpr double kSameWarp = 1e-3;

    Frame renderGeometry(const json &chain, bool optimise, int fit = 0, bool detailed = false, cv::Size size = cv::Size(640, 480))
    {
        Frame f = ChainEngine::fromBgr8(detailed ? detailedBase(size.width, size.height) : rampBase(size.width, size.height));
        f.resetAffine();
        RenderPlan::RenderOptions o;
        o.optimise = optimise;
        o.fit_max_side = fit;
        compile(chain).render(f, 0, nullptr, o);
        ChainEngine::ensure(f, Frame::Domain::Encoded);
        return f;
    }

    json cropOf(const char *id, double left, double top, double width, double height)
    {
        return tool(id, "crop", {{"left", left}, {"top", top}, {"width", width}, {"height", height}});
    }

}

TEST(GeometryMerge, AStraightenAndItsCropAreOneResamplingAndTheSamePicture)
{
    // One of the nodes resamples: merged, the picture is warped straight
    // into the crop, and is the picture of warping and then cutting.
    for (int quarter = 0; quarter <= 3; ++quarter)
    {
        json chain = json::array({tool("g1", "rotate", {{"quarter_turns", quarter}, {"angle", 6.5}}), cropOf("g2", 0.2, 0.2, 0.6, 0.6)});
        Frame on = renderGeometry(chain, true), off = renderGeometry(chain, false);
        ASSERT_EQ(on.pixels.size(), off.pixels.size()) << quarter;
        EXPECT_LE(cv::norm(on.pixels, off.pixels, cv::NORM_INF), kSameWarp) << "quarter turns " << quarter;
        EXPECT_LE(cv::norm(on.base_to_canvas, off.base_to_canvas, cv::NORM_INF), 1e-9) << quarter;
        EXPECT_GT(on.pixels.cols, 100);
    }
}

TEST(GeometryMerge, TwoResamplingsBecomeOne)
{
    json chain = json::array({tool("g3", "rotate", {{"angle", 5.0}}), tool("g4", "perspective", {{"vertical", 0.3}}),
                              cropOf("g5", 0.15, 0.15, 0.7, 0.7)});
    Frame on = renderGeometry(chain, true, 0, true), off = renderGeometry(chain, false, 0, true);
    ASSERT_EQ(on.pixels.size(), off.pixels.size());
    EXPECT_LE(cv::norm(on.base_to_canvas, off.base_to_canvas, cv::NORM_INF), 1e-9);
    // The same picture, to within what a second resampling does to it.
    cv::Mat diff;
    cv::absdiff(on.pixels, off.pixels, diff);
    EXPECT_LT(cv::mean(diff)[1], 0.03);
    EXPECT_GT(cv::norm(on.pixels, off.pixels, cv::NORM_INF), 1e-3) << "nothing was merged";
}

TEST(GeometryMerge, OneResamplingIsCloserToThePictureThanTwo)
{
    // Turned five degrees and turned back: merged, the two are one map
    // that only moves the picture, and what comes out is nearer the
    // source than the picture resampled twice. (A size is looked for at
    // which the move is a whole number of pixels, so the source can be
    // laid over the result.)
    json chain = json::array({tool("g17", "rotate", {{"angle", 5.0}}), tool("g18", "rotate", {{"angle", -5.0}})});
    bool found = false;
    for (int w = 640; w < 660 && !found; ++w)
        for (int h = 480; h < 500 && !found; ++h)
        {
            const cv::Size size(w, h);
            Frame on = renderGeometry(chain, true, 0, true, size);
            const double tx = on.base_to_canvas(0, 2), ty = on.base_to_canvas(1, 2);
            if (std::fabs(tx - std::round(tx)) > 1e-6 || std::fabs(ty - std::round(ty)) > 1e-6)
                continue;
            found = true;
            Frame off = renderGeometry(chain, false, 0, true, size);
            ASSERT_EQ(on.pixels.size(), off.pixels.size());
            Frame source = ChainEngine::fromBgr8(detailedBase(w, h));
            ChainEngine::ensure(source, Frame::Domain::Encoded);
            const cv::Rect middle(w / 4, h / 4, w / 2, h / 2);
            const cv::Rect moved = middle + cv::Point(static_cast<int>(std::lround(tx)), static_cast<int>(std::lround(ty)));
            cv::Mat one, two;
            cv::absdiff(on.pixels(moved), source.pixels(middle), one);
            cv::absdiff(off.pixels(moved), source.pixels(middle), two);
            const double merged = cv::mean(one)[1], twice = cv::mean(two)[1];
            EXPECT_LT(merged, 0.002) << "one map that moves whole pixels leaves the picture as it was";
            EXPECT_GT(twice, merged * 4) << "two resamplings: " << twice << ", one: " << merged;
        }
    EXPECT_TRUE(found) << "no size between 640x480 and 660x500 turns there and back onto whole pixels";
}

TEST(GeometryMerge, CropsAndQuarterTurnsMoveWholePixels)
{
    // Nothing to resample: the pixels are the ones that were there.
    json chain = json::array({tool("g6", "rotate", {{"quarter_turns", 1}}), cropOf("g7", 0.1, 0.2, 0.5, 0.5), cropOf("g8", 0.25, 0.25, 0.5, 0.5)});
    Frame on = renderGeometry(chain, true), off = renderGeometry(chain, false);
    ASSERT_EQ(on.pixels.size(), off.pixels.size());
    EXPECT_EQ(cv::norm(on.pixels, off.pixels, cv::NORM_INF), 0.0);
    // And they are the source's own: a quarter turn of the middle.
    cv::Mat source = ChainEngine::fromBgr8(detailedBase()).pixels;
    ChainEngine::toEncoded(source);
    cv::Mat turned;
    cv::rotate(source, turned, cv::ROTATE_90_CLOCKWISE);
    const cv::Vec3f got = on.pixels.at<cv::Vec3f>(0, 0);
    const int x = static_cast<int>(std::lround(0.1 * 480)) + static_cast<int>(std::lround(0.25 * std::lround(0.5 * 480)));
    const int y = static_cast<int>(std::lround(0.2 * 640)) + static_cast<int>(std::lround(0.25 * std::lround(0.5 * 640)));
    EXPECT_LE(cv::norm(got - turned.at<cv::Vec3f>(y, x)), 1e-6);
}

TEST(GeometryMerge, TheFitIsTakenIntoAChainsClosingGeometry)
{
    json chain = json::array({tool("g9", "exposure", {{"ev", 0.3}}), tool("g10", "rotate", {{"angle", 4.0}}), cropOf("g11", 0.1, 0.1, 0.8, 0.8)});
    // No more than a halving: one resampling for the straighten and the fit.
    Frame on = renderGeometry(chain, true, 400, true), off = renderGeometry(chain, false, 400, true);
    EXPECT_EQ(std::max(on.pixels.cols, on.pixels.rows), 400);
    ASSERT_EQ(on.pixels.size(), off.pixels.size());
    EXPECT_LE(cv::norm(on.base_to_canvas, off.base_to_canvas, cv::NORM_INF), 1e-9);
    cv::Mat diff;
    cv::absdiff(on.pixels, off.pixels, diff);
    EXPECT_LT(cv::mean(diff)[1], 0.03);
    EXPECT_GT(cv::norm(on.pixels, off.pixels, cv::NORM_INF), 1e-3) << "the fit was a resampling of its own";

    // More than a halving wants the area filter: the fit stays a step of
    // its own, and the picture is the unmerged one.
    Frame small_on = renderGeometry(chain, true, 150), small_off = renderGeometry(chain, false, 150);
    EXPECT_EQ(std::max(small_on.pixels.cols, small_on.pixels.rows), 150);
    ASSERT_EQ(small_on.pixels.size(), small_off.pixels.size());
    EXPECT_LE(cv::norm(small_on.pixels, small_off.pixels, cv::NORM_INF), kSameWarp);

    // A chain that ends in colour is fitted after it.
    json colour_last = json::array({tool("g12", "rotate", {{"angle", 4.0}}), cropOf("g13", 0.1, 0.1, 0.8, 0.8), tool("g14", "exposure", {{"ev", 0.3}})});
    Frame a = renderGeometry(colour_last, true, 400), b = renderGeometry(colour_last, false, 400);
    ASSERT_EQ(a.pixels.size(), b.pixels.size());
    EXPECT_LE(cv::norm(a.pixels, b.pixels, cv::NORM_INF), kSameWarp);
}

TEST(GeometryMerge, TheRunIsCutInFrontOfTheNodeBeingChanged)
{
    // Dragging the crop behind a straighten: the rotation is handed to
    // the observer (the preview keeps it) and the crop is cut from it.
    json chain = json::array({tool("g15", "rotate", {{"angle", 6.5}}), cropOf("g16", 0.2, 0.2, 0.6, 0.6)});
    Frame f = ChainEngine::fromBgr8(rampBase(640, 480));
    f.resetAffine();
    RenderPlan::RenderOptions o;
    o.fuse_break_before = 1;
    std::vector<size_t> seen;
    compile(chain).render(f, 0, [&](size_t i, const Frame &) { seen.push_back(i); }, o);
    EXPECT_EQ(seen, (std::vector<size_t>{0, 1}));
    ChainEngine::ensure(f, Frame::Domain::Encoded);
    EXPECT_LE(cv::norm(f.pixels, renderGeometry(chain, true).pixels, cv::NORM_INF), kSameWarp);
}

// ---- PIPE-COMPILE-1 §8: the tool that refits a recipe after the maths changed
//
// Not a test. Renders a chain on a set of photographs and writes the
// pictures, or compares them with pictures written before (by this build or
// by the build before a change). Photographs are only read.
//   VURIO_REFIT_MODE     chain | dump | diff
//   VURIO_REFIT_PIPELINE a vurio-pipeline file            (chain)
//   VURIO_REFIT_CHAIN    the chain as JSON, read or written
//   VURIO_REFIT_PHOTOS   a folder of JPEGs                (dump, diff)
//   VURIO_REFIT_DIR      where the pictures are written or read
//   VURIO_REFIT_COUNT    how many photographs (default 24), spread over the folder
#include "adjustments/pipeline_graph.hpp"
#include <opencv2/imgcodecs.hpp>
#include <fstream>

TEST(RecipeRefit, DISABLED_Run)
{
    auto env = [](const char *name) { const char *v = std::getenv(name); return std::string(v ? v : ""); };
    const std::string mode = env("VURIO_REFIT_MODE");
    ASSERT_FALSE(mode.empty()) << "see the comment above this test";
    auto readJson = [](const std::string &path) { std::ifstream in(path); return json::parse(in); };
    if (mode == "chain")
    {
        json file = readJson(env("VURIO_REFIT_PIPELINE")), chain;
        std::string error;
        ASSERT_TRUE(PipelineGraph::toChain(file["pipelines"][0], chain, error)) << error;
        std::ofstream(env("VURIO_REFIT_CHAIN")) << chain.dump(1);
        return;
    }
    RenderPlan plan = compile(readJson(env("VURIO_REFIT_CHAIN")));
    std::vector<std::string> photos;
    for (const auto &entry : std::filesystem::directory_iterator(env("VURIO_REFIT_PHOTOS")))
        if (entry.path().extension() == ".jpg")
            photos.push_back(entry.path().string());
    std::sort(photos.begin(), photos.end());
    const size_t count = std::min(photos.size(), static_cast<size_t>(env("VURIO_REFIT_COUNT").empty() ? 24 : std::stoi(env("VURIO_REFIT_COUNT"))));
    ASSERT_GT(count, 0u);
    double sum = 0, worst = 0;
    for (size_t i = 0; i < count; ++i)
    {
        const std::string &photo = photos[i * photos.size() / count];
        cv::Mat source = cv::imread(photo, cv::IMREAD_COLOR);
        ASSERT_FALSE(source.empty()) << photo;
        // Shrunk here, the same way on either engine: the comparison is of
        // the recipes, not of how an engine resamples.
        const double shrink = 640.0 / std::max(source.cols, source.rows);
        if (shrink < 1.0)
            cv::resize(source, source, cv::Size(), shrink, shrink, cv::INTER_AREA);
        Frame f = ChainEngine::fromBgr8(source);
        f.resetAffine();
        plan.render(f);
        cv::Mat out = ChainEngine::toBgr8(f);
        const std::string picture = env("VURIO_REFIT_DIR") + "/" + std::to_string(i) + ".png";
        if (mode == "dump")
        {
            ASSERT_TRUE(cv::imwrite(picture, out));
            continue;
        }
        cv::Mat reference = cv::imread(picture, cv::IMREAD_COLOR), diff;
        ASSERT_EQ(reference.size(), out.size()) << picture;
        cv::absdiff(out, reference, diff);
        const cv::Scalar m = cv::mean(diff);
        const double mean = (m[0] + m[1] + m[2]) / 3.0;
        sum += mean;
        worst = std::max(worst, mean);
    }
    if (mode == "diff")
        std::printf("REFIT mean %.4f worst %.4f over %zu, values the finite guard changed: %zu\n", sum / count, worst, count,
                    ChainEngine::guardHits());
}
