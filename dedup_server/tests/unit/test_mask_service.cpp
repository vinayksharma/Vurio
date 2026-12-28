// CHAIN-5 (docs/todo_tool_chain.md §5.6, §12): detected masks. Cache keys
// that survive unrelated edits, inline vs pending behaviour, the disk
// cache, transport of a base-space detected mask through geometry above
// the split, face ellipses, the guided upsample, and a CLIPSeg smoke test
// behind the model gate.

#include <gtest/gtest.h>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <opencv2/imgproc.hpp>
#include <string>
#include <thread>

#include "adjustments/adjustment_document.hpp"
#include "adjustments/chain_engine.hpp"
#include "adjustments/mask_detectors.hpp"
#include "adjustments/mask_service.hpp"
#include "adjustments/masks.hpp"
#include "adjustments/render_plan.hpp"
#include "adjustments/tool_registry.hpp"

using namespace MediaDedup::Adjustments;
using nlohmann::json;

namespace
{
    std::filesystem::path tempDir(const char *name)
    {
        auto dir = std::filesystem::temp_directory_path() /
                   ("vurio_masks_" + std::string(name) + "_" + std::to_string(::getpid()));
        std::filesystem::remove_all(dir);
        std::filesystem::create_directories(dir);
        return dir;
    }

    // A 400×200 base with a bright square at (100,100): the "feature".
    cv::Mat base()
    {
        cv::Mat b(200, 400, CV_8UC3, cv::Scalar(40, 40, 40));
        b(cv::Rect(90, 90, 20, 20)).setTo(cv::Scalar(255, 255, 255));
        return b;
    }

    // The fake detector: coverage 1 inside the bright square, 0 elsewhere.
    MaskService::Detector squareDetector(std::atomic<int> *calls)
    {
        return [calls](const std::string &, const json &, const cv::Mat &base_bgr8, cv::Mat &out, std::string &) {
            if (calls)
                ++*calls;
            cv::Mat grey;
            cv::cvtColor(base_bgr8, grey, cv::COLOR_BGR2GRAY);
            cv::Mat m;
            cv::threshold(grey, m, 128, 255, cv::THRESH_BINARY);
            m.convertTo(out, CV_32F, 1.0 / 255.0);
            return true;
        };
    }

    struct ServiceFixture : ::testing::Test
    {
        std::filesystem::path dir;
        std::atomic<int> calls{0};
        std::vector<std::string> notified;
        std::mutex notified_mutex;

        void configure(bool with_notifier = true)
        {
            dir = tempDir("svc");
            MaskService::Config c;
            c.enabled = true;
            c.size = 400;
            c.cache_dir = dir.string();
            MaskService::instance().configure(
                c,
                [](const std::string &path, int, Size &full) {
                    full = {400, 200};
                    return path.empty() ? cv::Mat() : base();
                },
                [](const std::string &) {
                    std::vector<MaskDetectors::FaceBox> boxes;
                    boxes.push_back({0.2, 0.4, 0.1, 0.2, 7, 3});
                    boxes.push_back({0.7, 0.4, 0.1, 0.2, 9, 4});
                    return boxes;
                },
                with_notifier ? MaskService::Notifier([this](const std::string &path) {
                    std::lock_guard<std::mutex> lock(notified_mutex);
                    notified.push_back(path);
                })
                              : MaskService::Notifier());
            MaskService::instance().setDetectorForTest(squareDetector(&calls));
        }

        void TearDown() override
        {
            MaskService::instance().setDetectorForTest(nullptr);
            MaskService::instance().reset();
            std::filesystem::remove_all(dir);
        }

        bool waitNotified(int count, int ms = 5000)
        {
            auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
            while (std::chrono::steady_clock::now() < until)
            {
                {
                    std::lock_guard<std::mutex> lock(notified_mutex);
                    if (static_cast<int>(notified.size()) >= count)
                        return true;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
            return false;
        }
    };

    json node(const char *tool, json params) { return {{"tool", tool}, {"params", std::move(params)}}; }
    json lane(json mask, json steps) { return {{"name", "L"}, {"mask", std::move(mask)}, {"steps", std::move(steps)}, {"merge", {{"blend", "normal"}, {"strength", 1.0}}}}; }
    json split(json lanes) { return {{"tool", "split"}, {"lanes", std::move(lanes)}}; }

    RenderPlan compile(const json &chain)
    {
        AdjustmentDocument d;
        d.chain = chain;
        d.ensureNodeIds();
        RenderPlan plan;
        std::string error;
        EXPECT_TRUE(d.compile(ToolRegistry::instance(), plan, error)) << error;
        return plan;
    }
}

TEST(MaskServiceTest, RegistryServesTheDetectedSourcesBehindTheSameInterface)
{
    const auto &sources = MaskRegistry::instance().sources();
    int detected = 0;
    for (const MaskSource *m : sources)
        if (m->detected())
            ++detected;
    EXPECT_EQ(detected, 6);
    for (const char *id : {"subject", "sky", "people", "skin", "faces", "prompt"})
    {
        const MaskSource *m = MaskRegistry::instance().find(id);
        ASSERT_NE(m, nullptr) << id;
        EXPECT_TRUE(m->detected()) << id;
        EXPECT_FALSE(m->descriptor().icon.empty()) << id;
    }
    // Every detected source carries the view parameters that never re-run
    // a detector.
    const ToolDescriptor &prompt = MaskRegistry::instance().find("prompt")->descriptor();
    bool text = false, threshold = false, softness = false;
    for (const auto &p : prompt.params)
    {
        text |= p.id == "text" && p.kind == ParamSpec::Kind::Text;
        threshold |= p.id == "threshold";
        softness |= p.id == "softness";
    }
    EXPECT_TRUE(text && threshold && softness);
}

TEST(MaskServiceTest, CacheKeyIgnoresViewParamsAndNormalisesPrompts)
{
    // The key is file + source + detector params: threshold/softness and
    // unrelated edits elsewhere in the chain are not in it.
    std::string a = MaskService::cacheKey("/p/a.jpg", "prompt", json{{"text", "the sky"}});
    std::string b = MaskService::cacheKey("/p/a.jpg", "prompt", json{{"text", "the sky"}});
    std::string c = MaskService::cacheKey("/p/a.jpg", "prompt", json{{"text", "sky"}});
    std::string d = MaskService::cacheKey("/p/b.jpg", "prompt", json{{"text", "the sky"}});
    std::string e = MaskService::cacheKey("/p/a.jpg", "subject", json::object());
    EXPECT_EQ(a, b);
    EXPECT_NE(a, c);
    EXPECT_NE(a, d);
    EXPECT_NE(a, e);
    EXPECT_EQ(a.size(), 16u);
}

TEST_F(ServiceFixture, PreviewIsPendingThenReadyAndThumbnailsComputeInline)
{
    configure();
    cv::Mat out;
    // A preview never waits: pending, one detection queued.
    auto status = MaskService::instance().coverage("/p/a.jpg", "prompt", json{{"text", "the square"}}, false, out);
    EXPECT_EQ(status, MaskService::Status::Pending);
    ASSERT_TRUE(waitNotified(1));
    EXPECT_EQ(notified.front(), "/p/a.jpg");
    EXPECT_EQ(calls.load(), 1);
    // Now it is there, from memory.
    status = MaskService::instance().coverage("/p/a.jpg", "prompt", json{{"text", "the square"}}, false, out);
    EXPECT_EQ(status, MaskService::Status::Ready);
    ASSERT_FALSE(out.empty());
    EXPECT_EQ(out.type(), CV_32FC1);
    EXPECT_FLOAT_EQ(out.at<float>(100, 100), 1.0f);
    EXPECT_FLOAT_EQ(out.at<float>(10, 10), 0.0f);
    EXPECT_EQ(calls.load(), 1) << "no second detection";
    // The PNG is on disk under the key.
    std::string key = MaskService::cacheKey("/p/a.jpg", "prompt", json{{"text", "the square"}});
    EXPECT_TRUE(std::filesystem::exists(MaskService::instance().cachePath(key)));
    auto stats = MaskService::instance().cacheStats();
    EXPECT_EQ(stats.files, 1u);
    EXPECT_GT(stats.bytes, 0u);

    // A thumbnail asks inline: computed on the spot for another key.
    cv::Mat inline_out;
    status = MaskService::instance().coverage("/p/a.jpg", "people", json::object(), true, inline_out);
    EXPECT_EQ(status, MaskService::Status::Ready);
    EXPECT_EQ(calls.load(), 2);
    EXPECT_FLOAT_EQ(inline_out.at<float>(100, 100), 1.0f);

    // After the memory is dropped the disk copy serves without a detector.
    MaskService::instance().setDetectorForTest(nullptr);
    MaskService::Config c;
    c.enabled = true;
    c.size = 400;
    c.cache_dir = dir.string();
    MaskService::instance().configure(c, [](const std::string &path, int, Size &full) {
        full = {400, 200};
        return path.empty() ? cv::Mat() : base();
    }, nullptr, nullptr);
    MaskService::instance().setDetectorForTest(squareDetector(&calls));
    cv::Mat from_disk;
    status = MaskService::instance().coverage("/p/a.jpg", "prompt", json{{"text", "the square"}}, false, from_disk);
    EXPECT_EQ(status, MaskService::Status::Ready);
    EXPECT_EQ(calls.load(), 2);
    EXPECT_NEAR(from_disk.at<float>(100, 100), 1.0f, 1e-6);

    // Clearing the cache forgets it: the next ask detects again.
    MaskService::instance().clearCache();
    EXPECT_EQ(MaskService::instance().cacheStats().files, 0u);
    status = MaskService::instance().coverage("/p/a.jpg", "prompt", json{{"text", "the square"}}, true, from_disk);
    EXPECT_EQ(status, MaskService::Status::Ready);
    EXPECT_EQ(calls.load(), 3);
}

TEST_F(ServiceFixture, AMaskIsTheSameBeforeAndAfterItIsReadBack)
{
    configure();
    // A soft mask whose values do not sit on 8-bit steps.
    MaskService::instance().setDetectorForTest(
        [](const std::string &, const json &, const cv::Mat &base_bgr8, cv::Mat &out, std::string &) {
            out = cv::Mat(base_bgr8.rows, base_bgr8.cols, CV_32FC1);
            for (int y = 0; y < out.rows; ++y)
                for (int x = 0; x < out.cols; ++x)
                    out.at<float>(y, x) = static_cast<float>(x) / static_cast<float>(out.cols) * 0.9973f + 0.0011f;
            return true;
        });
    cv::Mat fresh;
    ASSERT_EQ(MaskService::instance().coverage("/p/a.jpg", "sky", json::object(), true, fresh), MaskService::Status::Ready);
    fresh = fresh.clone();

    // A restart: the memory is gone and no detector answers.
    MaskService::Config c;
    c.enabled = true;
    c.size = 400;
    c.cache_dir = dir.string();
    MaskService::instance().configure(c, [](const std::string &path, int, Size &full) {
        full = {400, 200};
        return path.empty() ? cv::Mat() : base();
    }, nullptr, nullptr);
    MaskService::instance().setDetectorForTest(
        [](const std::string &, const json &, const cv::Mat &, cv::Mat &, std::string &) { return false; });
    cv::Mat back;
    ASSERT_EQ(MaskService::instance().coverage("/p/a.jpg", "sky", json::object(), true, back), MaskService::Status::Ready);
    ASSERT_EQ(back.size(), fresh.size());
    EXPECT_EQ(cv::norm(fresh, back, cv::NORM_INF), 0.0) << "the mask a render used before the restart is the one it uses after";
}

TEST_F(ServiceFixture, AFailedDetectionIsNotRetriedUntilTheCacheClears)
{
    configure();
    std::atomic<int> failures{0};
    MaskService::instance().setDetectorForTest(
        [&](const std::string &, const json &, const cv::Mat &, cv::Mat &, std::string &error) {
            ++failures;
            error = "no";
            return false;
        });
    cv::Mat out;
    EXPECT_EQ(MaskService::instance().coverage("/p/a.jpg", "subject", json::object(), true, out), MaskService::Status::Unavailable);
    EXPECT_EQ(MaskService::instance().coverage("/p/a.jpg", "subject", json::object(), true, out), MaskService::Status::Unavailable);
    EXPECT_EQ(failures.load(), 1);
    MaskService::instance().clearCache();
    EXPECT_EQ(MaskService::instance().coverage("/p/a.jpg", "subject", json::object(), true, out), MaskService::Status::Unavailable);
    EXPECT_EQ(failures.load(), 2);
}

TEST_F(ServiceFixture, UnavailableSourcesAndDisabledMasksRenderLanesAsNoOps)
{
    configure();
    MaskService::instance().setDetectorForTest(nullptr); // real detectors: no models in tests
    EXPECT_TRUE(MaskService::instance().available("full"));
    EXPECT_TRUE(MaskService::instance().available("faces")) << "boxes come from the library";
    // Whether prompt/people/subject are available depends on model files;
    // either way a document naming them compiles and renders.
    RenderPlan plan = compile(json::array({split(json::array({lane(json{{"components", json::array({{{"source", "prompt"}, {"params", {{"text", "the square"}}}}})}},
                                                                    json::array({node("exposure", {{"version", 1}, {"ev", 2.0}})}))}))}));
    Frame f = ChainEngine::fromBgr8(base());
    RenderPlan::RenderOptions options;
    options.file_path = ""; // no file: nothing to look up
    plan.render(f, 0, nullptr, options);
    ChainEngine::ensure(f, Frame::Domain::Encoded); // read below as encoded values
    EXPECT_NEAR(f.pixels.at<cv::Vec3f>(100, 100)[0], 1.0f, 1e-3) << "unchanged";
    EXPECT_NEAR(f.pixels.at<cv::Vec3f>(10, 10)[0], 40 / 255.0f, 1e-3) << "unchanged";
}

TEST_F(ServiceFixture, DetectedMaskFollowsThePictureThroughGeometryAboveTheSplit)
{
    configure();
    // Prime the mask inline so the render finds it, under the detector
    // params the registry serialises (CHAIN-5b added `refine` to them).
    cv::Mat prime;
    ASSERT_EQ(MaskService::instance().coverage("/p/a.jpg", "subject", json{{"refine", true}}, true, prime), MaskService::Status::Ready);

    // Crop the left half, turn clockwise, then a split whose lane blacks
    // out the subject. The feature at base (100,100) lands at (100,100)
    // of the 200×200 result (see the CHAIN-4 transport test).
    RenderPlan plan = compile(json::array({
        node("crop", {{"version", 1}, {"left", 0}, {"top", 0}, {"width", 0.5}, {"height", 1}}),
        node("rotate", {{"version", 1}, {"quarter_turns", 1}}),
        split(json::array({lane(json{{"components", json::array({{{"source", "subject"}, {"params", {{"threshold", 0.5}, {"softness", 0.0}}}}})}},
                                json::array({node("exposure", {{"version", 1}, {"ev", -3.0}})}))}))}));
    Frame f = ChainEngine::fromBgr8(base());
    RenderPlan::RenderOptions options;
    options.file_path = "/p/a.jpg";
    options.inline_masks = true;
    options.pending_lanes = std::make_shared<std::vector<std::string>>();
    plan.render(f, 0, nullptr, options);
    ChainEngine::ensure(f, Frame::Domain::Encoded); // read below as encoded values
    ASSERT_EQ(f.width(), 200);
    ASSERT_EQ(f.height(), 200);
    EXPECT_TRUE(options.pending_lanes->empty());
    ChainEngine::ensure(f, Frame::Domain::Encoded); // the numbers below are encoded values
    const float three_down = static_cast<float>(ChainEngine::encodeValue(1.0 / 8.0)); // white, three stops of light down
    EXPECT_NEAR(f.pixels.at<cv::Vec3f>(100, 100)[0], three_down, 0.01f) << "the subject went dark (−3 EV)";
    EXPECT_NEAR(f.pixels.at<cv::Vec3f>(10, 190)[0], 40 / 255.0f, 1e-3) << "outside the subject untouched";
    EXPECT_NEAR(f.pixels.at<cv::Vec3f>(100, 130)[0], 40 / 255.0f, 1e-3) << "just outside the square untouched";
    EXPECT_EQ(calls.load(), 1) << "geometry edits never re-run the detector";

    // Threshold and softness reshape without re-detection.
    RenderPlan soft = compile(json::array({
        split(json::array({lane(json{{"components", json::array({{{"source", "subject"}, {"params", {{"threshold", 0.9}, {"softness", 0.05}}}}})}},
                                json::array({node("exposure", {{"version", 1}, {"ev", -3.0}})}))}))}));
    Frame g = ChainEngine::fromBgr8(base());
    soft.render(g, 0, nullptr, options);
    ChainEngine::ensure(g, Frame::Domain::Encoded); // read below as encoded values
    EXPECT_NEAR(g.pixels.at<cv::Vec3f>(100, 100)[0], three_down, 0.01f);
    EXPECT_EQ(calls.load(), 1);
}

// Skin is the people the detector found, kept where the picture is skin
// coloured: pale and dark skin inside the person are taken, their blue
// shirt is not, and nothing skin coloured outside the person is.
TEST_F(ServiceFixture, SkinIsThePeopleMaskWhereThePictureIsSkinColoured)
{
    configure();
    EXPECT_TRUE(MaskService::instance().available("skin")) << "there when people is";
    // The detector covers the square at (90..110, 90..110). Rows of the
    // picture: pale skin, dark skin, a blue shirt; all of them run across
    // the whole width, so each is inside the person and outside it.
    cv::Mat picture(200, 400, CV_8UC3, cv::Scalar(140, 170, 220)); // pale skin (B, G, R)
    picture(cv::Rect(0, 97, 400, 6)).setTo(cv::Scalar(60, 80, 120));  // dark skin
    picture(cv::Rect(0, 103, 400, 97)).setTo(cv::Scalar(200, 90, 40)); // blue
    RenderPlan plan = compile(json::array({split(json::array(
        {lane(json{{"components", json::array({{{"source", "skin"}, {"params", {{"softness", 0.0}, {"snap", false}}}}})}},
              json::array({node("exposure", {{"version", 1}, {"ev", -3.0}})}))}))}));
    Frame f = ChainEngine::fromBgr8(picture);
    RenderPlan::RenderOptions options;
    options.file_path = "/p/a.jpg";
    options.inline_masks = true;
    plan.render(f, 0, nullptr, options);
    ChainEngine::ensure(f, Frame::Domain::Encoded);
    auto red = [&](int x, int y) { return f.pixels.at<cv::Vec3f>(y, x)[2]; };
    EXPECT_LT(red(100, 93), 0.45f) << "pale skin inside the person went dark";
    EXPECT_LT(red(100, 100), 0.25f) << "dark skin inside the person went dark";
    EXPECT_NEAR(red(100, 107), 40 / 255.0f, 2e-3) << "the shirt is not skin";
    EXPECT_NEAR(red(300, 93), 220 / 255.0f, 2e-3) << "skin colour outside the person is left";
    EXPECT_NEAR(red(300, 100), 120 / 255.0f, 2e-3);
    EXPECT_EQ(calls.load(), 1) << "one detection, the people one";
    cv::Mat people;
    ASSERT_EQ(MaskService::instance().coverage("/p/a.jpg", "people", json{{"refine", true}}, false, people), MaskService::Status::Ready)
        << "skin and people share the detection";
    EXPECT_EQ(calls.load(), 1);
}

TEST_F(ServiceFixture, PreviewRenderReportsPendingLanesAndSkipsThem)
{
    configure();
    RenderPlan plan = compile(json::array({
        split(json::array({lane(json{{"components", json::array({{{"source", "people"}}})}},
                                json::array({node("exposure", {{"version", 1}, {"ev", -3.0}})}))})),
        node("exposure", {{"version", 1}, {"ev", 1.0}})}));
    Frame f = ChainEngine::fromBgr8(base());
    RenderPlan::RenderOptions options;
    options.file_path = "/p/a.jpg";
    options.inline_masks = false;
    options.pending_lanes = std::make_shared<std::vector<std::string>>();
    plan.render(f, 0, nullptr, options);
    ChainEngine::ensure(f, Frame::Domain::Encoded); // read below as encoded values
    ASSERT_EQ(options.pending_lanes->size(), 1u);
    EXPECT_EQ(options.pending_lanes->front(), plan.nodes()[0].lanes[0].id);
    EXPECT_GT(f.pixels.at<cv::Vec3f>(100, 100)[0], 0.9f) << "lane skipped, trunk exposure applied";
    ASSERT_TRUE(waitNotified(1));
    // Second pass: ready, lane applied.
    options.pending_lanes->clear();
    Frame g = ChainEngine::fromBgr8(base());
    plan.render(g, 0, nullptr, options);
    ChainEngine::ensure(g, Frame::Domain::Encoded); // read below as encoded values
    EXPECT_TRUE(options.pending_lanes->empty());
    EXPECT_NEAR(g.pixels.at<cv::Vec3f>(100, 100)[0], ChainEngine::encodeValue(0.25), 0.02)
        << "lane −3 EV then trunk +1 EV: a quarter of the light";
}

TEST_F(ServiceFixture, FacesBecomeFeatheredEllipsesFilteredByPerson)
{
    configure();
    MaskService::instance().setDetectorForTest(nullptr); // faces need no detector
    cv::Mat all;
    ASSERT_EQ(MaskService::instance().coverage("/p/a.jpg", "faces", json{{"person_ids", ""}, {"grow", 1.0}}, false, all),
              MaskService::Status::Ready);
    ASSERT_EQ(all.cols, 400);
    ASSERT_EQ(all.rows, 200);
    // Box 1 centre (0.25, 0.5) → (100, 100); box 2 centre (0.75, 0.5) → (300, 100).
    EXPECT_GT(all.at<float>(100, 100), 0.9f);
    EXPECT_GT(all.at<float>(100, 300), 0.9f);
    EXPECT_LT(all.at<float>(100, 200), 0.05f) << "between the faces";
    cv::Mat only7;
    ASSERT_EQ(MaskService::instance().coverage("/p/a.jpg", "faces", json{{"person_ids", "7"}, {"grow", 1.0}}, false, only7),
              MaskService::Status::Ready);
    EXPECT_GT(only7.at<float>(100, 100), 0.9f);
    EXPECT_LT(only7.at<float>(100, 300), 0.05f);
    cv::Mat grown;
    ASSERT_EQ(MaskService::instance().coverage("/p/a.jpg", "faces", json{{"person_ids", "7"}, {"grow", 2.0}}, false, grown),
              MaskService::Status::Ready);
    // Half-height 20 px at grow 1 → 40 px at grow 2: (100, 130) is inside now.
    EXPECT_LT(only7.at<float>(130, 100), 0.5f);
    EXPECT_GT(grown.at<float>(130, 100), 0.5f);
}

TEST(MaskDetectorsTest, GuidedUpsampleSnapsACoarseMaskToTheEdges)
{
    // A 4× coarse mask whose edge sits between the bright square and the
    // dark field; the guided result follows the square, not the blur.
    cv::Mat b = base();
    cv::Mat coarse(50, 100, CV_32FC1, cv::Scalar(0.0f));
    coarse(cv::Rect(21, 21, 8, 8)).setTo(cv::Scalar(1.0f)); // ≈ (84..116) at 4×: wider than the square
    cv::Mat up = MaskDetectors::guidedUpsample(coarse, b, 0.02, 1e-4);
    ASSERT_EQ(up.size(), b.size());
    EXPECT_GT(up.at<float>(100, 100), 0.6f) << "inside the square";
    EXPECT_LT(up.at<float>(100, 86), up.at<float>(100, 100)) << "the dark rim is pulled down";
    EXPECT_LT(up.at<float>(10, 10), 0.05f);
    double mn, mx;
    cv::minMaxLoc(up, &mn, &mx);
    EXPECT_GE(mn, 0.0);
    EXPECT_LE(mx, 1.0);
}

TEST(MaskDetectorsTest, ClipSegFindsAColouredSquareWhenTheModelIsPresent)
{
    MaskDetectors::Models m;
    m.prompt_model = "models/clipseg-rd64-refined-q8.onnx";
    m.vocab_json = "models/vocab.json";
    m.merges_txt = "models/merges.txt";
    if (!std::filesystem::exists(m.prompt_model) || !std::filesystem::exists(m.vocab_json))
        GTEST_SKIP() << "CLIPSeg model not present (dedup_server/scripts/ensure_models.sh)";
    MaskDetectors::configure(m);
    EXPECT_TRUE(MaskDetectors::promptStatus().available);
    // A red square on green grass.
    cv::Mat img(512, 768, CV_8UC3, cv::Scalar(40, 140, 40));
    img(cv::Rect(500, 150, 200, 200)).setTo(cv::Scalar(30, 30, 220));
    cv::Mat out;
    std::string error;
    ASSERT_TRUE(MaskDetectors::prompt(img, "a red square", out, &error)) << error;
    ASSERT_EQ(out.size(), img.size());
    double inside = cv::mean(out(cv::Rect(520, 170, 160, 160)))[0];
    double outside = cv::mean(out(cv::Rect(20, 20, 300, 300)))[0];
    EXPECT_GT(inside, outside + 0.2) << "inside " << inside << " outside " << outside;
    EXPECT_TRUE(MaskDetectors::promptStatus().loaded);
    MaskDetectors::unload();
    EXPECT_FALSE(MaskDetectors::promptStatus().loaded);
}

// The "sky" source is the prompt model asked for the sky.
TEST(MaskDetectorsTest, SkyPromptFindsTheSkyOfALandscapeWhenTheModelIsPresent)
{
    MaskDetectors::Models m;
    m.prompt_model = "models/clipseg-rd64-refined-q8.onnx";
    m.vocab_json = "models/vocab.json";
    m.merges_txt = "models/merges.txt";
    if (!std::filesystem::exists(m.prompt_model) || !std::filesystem::exists(m.vocab_json))
        GTEST_SKIP() << "CLIPSeg model not present (dedup_server/scripts/ensure_models.sh)";
    MaskDetectors::configure(m);
    // A blue sky paling toward the horizon with two clouds, over green
    // hills with a ragged tree line.
    cv::Mat img(512, 768, CV_8UC3);
    for (int y = 0; y < img.rows; ++y)
    {
        double t = std::min(1.0, y / 300.0);
        img.row(y).setTo(cv::Scalar(235 - 20 * t, 150 + 60 * t, 90 + 110 * t));
    }
    cv::ellipse(img, cv::Point(200, 90), cv::Size(90, 30), 0, 0, 360, cv::Scalar(245, 245, 245), cv::FILLED);
    cv::ellipse(img, cv::Point(560, 140), cv::Size(70, 24), 0, 0, 360, cv::Scalar(240, 240, 240), cv::FILLED);
    cv::RNG rng(3);
    for (int x = 0; x < img.cols; ++x)
    {
        int top = 300 + static_cast<int>(25 * std::sin(x / 60.0)) + rng.uniform(-6, 6);
        for (int y = top; y < img.rows; ++y)
            img.at<cv::Vec3b>(y, x) = cv::Vec3b(static_cast<uchar>(30 + rng.uniform(0, 20)), static_cast<uchar>(90 + rng.uniform(0, 50)),
                                                static_cast<uchar>(40 + rng.uniform(0, 20)));
    }
    cv::GaussianBlur(img, img, cv::Size(0, 0), 1.2);
    cv::Mat out;
    std::string error;
    ASSERT_TRUE(MaskDetectors::prompt(img, MaskService::kSkyPrompt, out, &error)) << error;
    double sky = cv::mean(out(cv::Rect(40, 20, 688, 220)))[0];
    double ground = cv::mean(out(cv::Rect(40, 360, 688, 130)))[0];
    EXPECT_GT(sky, 0.5) << "sky " << sky;
    EXPECT_LT(ground, 0.2) << "ground " << ground;
    MaskDetectors::unload();
}

// ---- CHAIN-5b: SAM refinement -------------------------------------------

TEST(MaskDetectorsTest, RefinePromptsComeFromTheCoarseMasksRegions)
{
    // Two things and a speck: a soft disc, a smaller square, a 3×3 dot.
    cv::Mat coarse(300, 500, CV_32FC1, cv::Scalar(0.0f));
    cv::circle(coarse, cv::Point(150, 150), 80, cv::Scalar(1.0f), cv::FILLED);
    cv::GaussianBlur(coarse, coarse, cv::Size(0, 0), 12);
    coarse(cv::Rect(380, 60, 60, 60)).setTo(0.9f);
    coarse(cv::Rect(470, 280, 3, 3)).setTo(1.0f);
    auto prompts = MaskDetectors::refinePrompts(coarse);
    ASSERT_EQ(prompts.size(), 2u) << "the speck is below the area floor";
    EXPECT_GT(prompts[0].area, prompts[1].area) << "largest first";
    EXPECT_TRUE(prompts[0].box.contains(cv::Point(150, 150)));
    EXPECT_TRUE(prompts[0].box.contains(cv::Point(150 - 70, 150)));
    EXPECT_FALSE(prompts[0].box.contains(cv::Point(400, 90)));
    EXPECT_TRUE(prompts[1].box.contains(cv::Point(410, 90)));
    ASSERT_FALSE(prompts[0].positives.empty());
    EXPECT_LT(cv::norm(prompts[0].positives[0] - cv::Point(150, 150)), 12.0) << "the deepest interior point is the centre";
    EXPECT_EQ(prompts[0].region.type(), CV_8UC1);
    EXPECT_NE(prompts[0].region.at<uint8_t>(150, 150), 0);
    EXPECT_EQ(prompts[0].region.at<uint8_t>(90, 410), 0);
    for (const auto &p : prompts)
        for (const cv::Point &q : p.positives)
            EXPECT_NE(p.region.at<uint8_t>(q), 0) << "positives lie inside their region";
    // Faint everywhere: noise, nothing to refine.
    cv::Mat faint(300, 500, CV_32FC1, cv::Scalar(0.0f));
    faint(cv::Rect(100, 100, 100, 100)).setTo(0.2f);
    EXPECT_TRUE(MaskDetectors::refinePrompts(faint).empty());
    // Many blobs: capped.
    cv::Mat many(300, 500, CV_32FC1, cv::Scalar(0.0f));
    for (int i = 0; i < 10; ++i)
        many(cv::Rect(10 + i * 48, 100, 30, 30)).setTo(1.0f);
    EXPECT_EQ(MaskDetectors::refinePrompts(many, 4).size(), 4u);
}

TEST(MaskDetectorsTest, EffectiveParamsCarryTheRefineMarkerOnlyWhenSamCanRun)
{
    MaskDetectors::Models none;
    MaskDetectors::configure(none);
    auto &svc = MaskService::instance();
    svc.setDetectorForTest(nullptr);
    json p{{"text", "the sky"}, {"refine", true}};
    EXPECT_EQ(svc.effectiveParams("prompt", p), p) << "no model: the key is the component's params";
    EXPECT_EQ(svc.effectiveParams("faces", p), p);
    MaskDetectors::Models m;
    m.refine_encoder = "models/slimsam-encoder.onnx";
    m.refine_decoder = "models/slimsam-decoder.onnx";
    if (!std::filesystem::exists(m.refine_encoder) || !std::filesystem::exists(m.refine_decoder))
        GTEST_SKIP() << "SlimSAM model not present (dedup_server/scripts/ensure_models.sh)";
    MaskDetectors::configure(m);
    EXPECT_TRUE(MaskDetectors::refineAvailable());
    json with = svc.effectiveParams("prompt", p);
    EXPECT_NE(with, p);
    EXPECT_EQ(with.value("_refine", ""), "slimsam");
    EXPECT_NE(MaskService::cacheKey("/p/a.jpg", "prompt", with), MaskService::cacheKey("/p/a.jpg", "prompt", p))
        << "a mask cached before the model arrived is not mistaken for a refined one";
    json off{{"text", "the sky"}, {"refine", false}};
    EXPECT_EQ(svc.effectiveParams("prompt", off), off) << "the lane's toggle wins";
    EXPECT_EQ(svc.effectiveParams("faces", p), p) << "faces are never refined";
    MaskDetectors::configure(none);
    EXPECT_FALSE(MaskDetectors::refineAvailable());
}

TEST(MaskDetectorsTest, SlimSamSharpensABlurryMaskWhenTheModelIsPresent)
{
    MaskDetectors::Models m;
    m.refine_encoder = "models/slimsam-encoder.onnx";
    m.refine_decoder = "models/slimsam-decoder.onnx";
    if (!std::filesystem::exists(m.refine_encoder) || !std::filesystem::exists(m.refine_decoder))
        GTEST_SKIP() << "SlimSAM model not present (dedup_server/scripts/ensure_models.sh)";
    MaskDetectors::configure(m);
    EXPECT_TRUE(MaskDetectors::refineStatus().available);
    // A red rectangle on green grass, and the kind of coarse mask CLIPSeg
    // gives: the right place, soft and overflowing.
    cv::Mat img(512, 768, CV_8UC3, cv::Scalar(40, 140, 40));
    cv::Rect truth_rect(420, 150, 220, 200);
    img(truth_rect).setTo(cv::Scalar(30, 30, 220));
    cv::Mat truth(img.size(), CV_8UC1, cv::Scalar(0));
    truth(truth_rect).setTo(255);
    cv::Mat coarse(img.size(), CV_32FC1, cv::Scalar(0.0f));
    coarse(cv::Rect(380, 120, 300, 260)).setTo(0.9f);
    cv::GaussianBlur(coarse, coarse, cv::Size(0, 0), 25);
    cv::Mat refined;
    std::string error;
    MaskDetectors::RefineReport report;
    ASSERT_TRUE(MaskDetectors::refine(img, coarse, refined, &error, &report)) << error;
    ASSERT_EQ(refined.size(), img.size());
    EXPECT_EQ(refined.type(), CV_32FC1);
    EXPECT_EQ(report.components, 1);
    EXPECT_EQ(report.refined, 1);
    EXPECT_EQ(report.kept_coarse, 0);
    auto iou = [&](const cv::Mat &cov) {
        cv::Mat b = cov > 0.5f;
        return static_cast<double>(cv::countNonZero(b & truth)) / cv::countNonZero(b | truth);
    };
    double before = iou(coarse), after = iou(refined);
    EXPECT_GT(after, before) << "coarse " << before << " refined " << after;
    EXPECT_GT(after, 0.9) << "SAM finds the rectangle's real edges";
    EXPECT_LT(refined.at<float>(100, 100), 0.05f) << "nothing invented elsewhere";
    EXPECT_GT(refined.at<float>(250, 530), 0.95f);
    EXPECT_TRUE(MaskDetectors::refineStatus().loaded);
    // Nothing found: the coarse mask comes back untouched.
    cv::Mat faint(img.size(), CV_32FC1, cv::Scalar(0.1f));
    cv::Mat same;
    ASSERT_TRUE(MaskDetectors::refine(img, faint, same, &error, &report)) << error;
    EXPECT_EQ(report.components, 0);
    EXPECT_FLOAT_EQ(same.at<float>(10, 10), 0.1f);
    MaskDetectors::unload();
    EXPECT_FALSE(MaskDetectors::refineStatus().loaded);
    MaskDetectors::configure(MaskDetectors::Models{});
}
