// CHAIN-4 (docs/todo_tool_chain.md §3.3, §5.6, §12): splits, lanes,
// procedural masks and merge. Evaluation order (the second lane sees the
// first's merge on the trunk, not in its input), lane rules, mask formulas,
// mask transport through geometry above the split, solo and overlay views.

#include <gtest/gtest.h>
#include <cmath>
#include <opencv2/imgproc.hpp>
#include <string>

#include "adjustments/adjustment_document.hpp"
#include "adjustments/blend.hpp"
#include "adjustments/chain_engine.hpp"
#include "adjustments/masks.hpp"
#include "adjustments/render_plan.hpp"
#include "adjustments/tool_registry.hpp"
#include "adjustments/tools/perspective_tool.hpp"

using namespace MediaDedup::Adjustments;
using nlohmann::json;

namespace
{
    Frame solid(float b, float g, float r, int w = 200, int h = 100)
    {
        Frame f;
        f.pixels = cv::Mat(h, w, CV_32FC3, cv::Scalar(b, g, r));
        f.resetAffine();
        return f;
    }

    json node(const char *tool, json params) { return {{"tool", tool}, {"params", std::move(params)}}; }

    json lane(json mask, json steps, const char *blend = "normal", double strength = 1.0, const char *name = "L")
    {
        return {{"name", name}, {"mask", std::move(mask)}, {"steps", std::move(steps)},
                {"merge", {{"blend", blend}, {"strength", strength}}}};
    }

    json split(json lanes) { return {{"tool", "split"}, {"lanes", std::move(lanes)}}; }

    json fullMask() { return {{"components", json::array({{{"source", "full"}}})}}; }

    RenderPlan compile(const json &chain, std::string *doc_json = nullptr)
    {
        AdjustmentDocument d;
        d.chain = chain;
        d.ensureNodeIds();
        RenderPlan plan;
        std::string error;
        EXPECT_TRUE(d.compile(ToolRegistry::instance(), plan, error)) << error;
        if (doc_json)
            *doc_json = d.serialize();
        return plan;
    }

    cv::Vec3f at(const Frame &f, int x, int y) { return f.pixels.at<cv::Vec3f>(y, x); }
}

// ------------------------------------------------------------ mask sources

TEST(MaskSourceTest, RegistryServesFiveProceduralSourcesFirst)
{
    const auto &sources = MaskRegistry::instance().sources();
    ASSERT_EQ(sources.size(), 12u) << "six procedural (brush since CHAIN-7c), six detected (CHAIN-5, sky, skin)";
    EXPECT_EQ(sources[0]->id(), "full");
    EXPECT_NE(MaskRegistry::instance().find("radial"), nullptr);
    for (size_t i = 0; i < 5; ++i)
        EXPECT_FALSE(sources[i]->detected()) << sources[i]->id();
    EXPECT_NE(MaskRegistry::instance().find("subject"), nullptr) << "CHAIN-5";
    for (const MaskSource *m : sources)
        EXPECT_EQ(m->descriptor().category, ToolCategory::Mask) << m->id();
}

TEST(MaskSourceTest, LinearRadialLuminanceAndColourFormulas)
{
    Frame f = solid(0.2f, 0.2f, 0.2f, 200, 100);
    // Brighten the right half and paint a blue square top-left.
    f.pixels(cv::Rect(100, 0, 100, 100)).setTo(cv::Scalar(0.8f, 0.8f, 0.8f));
    f.pixels(cv::Rect(10, 10, 30, 30)).setTo(cv::Scalar(0.9f, 0.2f, 0.1f));

    LaneMask linear;
    std::string error;
    ASSERT_TRUE(LaneMask::parse(json{{"components", json::array({{{"source", "linear"}, {"params", {{"x0", 0.25}, {"y0", 0.5}, {"x1", 0.75}, {"y1", 0.5}}}}})}}, linear, error)) << error;
    cv::Mat cov;
    linear.coverage(f, cov);
    EXPECT_FLOAT_EQ(cov.at<float>(50, 10), 1.0f) << "before the start point";
    EXPECT_FLOAT_EQ(cov.at<float>(50, 190), 0.0f) << "past the end point";
    EXPECT_NEAR(cov.at<float>(50, 100), 0.5f, 0.02f) << "half way";

    LaneMask radial;
    ASSERT_TRUE(LaneMask::parse(json{{"components", json::array({{{"source", "radial"}, {"params", {{"cx", 0.5}, {"cy", 0.5}, {"rx", 0.3}, {"ry", 0.3}, {"softness", 0.0}}}}})}}, radial, error)) << error;
    radial.coverage(f, cov);
    EXPECT_FLOAT_EQ(cov.at<float>(50, 100), 1.0f) << "centre";
    EXPECT_FLOAT_EQ(cov.at<float>(5, 5), 0.0f) << "corner";

    LaneMask lum;
    ASSERT_TRUE(LaneMask::parse(json{{"components", json::array({{{"source", "luminance"}, {"params", {{"lo", 0.5}, {"hi", 1.0}, {"knee", 0.05}}}}})}}, lum, error)) << error;
    lum.coverage(f, cov);
    EXPECT_FLOAT_EQ(cov.at<float>(50, 150), 1.0f) << "bright half";
    EXPECT_FLOAT_EQ(cov.at<float>(50, 60), 0.0f) << "dark half";

    LaneMask colour;
    ASSERT_TRUE(LaneMask::parse(json{{"components", json::array({{{"source", "color_range"}, {"params", {{"hue", 220}, {"range", 30}, {"sat_min", 0.3}}}}})}}, colour, error)) << error;
    colour.coverage(f, cov);
    EXPECT_GT(cov.at<float>(20, 20), 0.9f) << "the blue square";
    EXPECT_FLOAT_EQ(cov.at<float>(50, 150), 0.0f) << "grey has no hue";

    // Invert, subtract, intersect, feather.
    LaneMask inverted;
    ASSERT_TRUE(LaneMask::parse(json{{"invert", true}, {"components", json::array({{{"source", "luminance"}, {"params", {{"lo", 0.5}, {"hi", 1.0}, {"knee", 0.05}}}}})}}, inverted, error));
    inverted.coverage(f, cov);
    EXPECT_FLOAT_EQ(cov.at<float>(50, 150), 0.0f);
    EXPECT_FLOAT_EQ(cov.at<float>(50, 60), 1.0f);
    LaneMask combined;
    ASSERT_TRUE(LaneMask::parse(json{{"components", json::array({
        {{"source", "full"}},
        {{"source", "luminance"}, {"op", "subtract"}, {"params", {{"lo", 0.5}, {"hi", 1.0}, {"knee", 0.05}}}}})}}, combined, error));
    combined.coverage(f, cov);
    EXPECT_FLOAT_EQ(cov.at<float>(50, 150), 0.0f) << "full minus the bright half";
    EXPECT_FLOAT_EQ(cov.at<float>(50, 60), 1.0f);
    LaneMask feathered;
    ASSERT_TRUE(LaneMask::parse(json{{"feather", 0.1}, {"components", json::array({{{"source", "luminance"}, {"params", {{"lo", 0.5}, {"hi", 1.0}, {"knee", 0.0}}}}})}}, feathered, error));
    feathered.coverage(f, cov);
    EXPECT_GT(cov.at<float>(50, 97), 0.05f) << "feather bleeds across the edge";
    EXPECT_LT(cov.at<float>(50, 97), 0.95f);

    EXPECT_FALSE(LaneMask::parse(json{{"components", json::array({{{"source", "moon"}}})}}, linear, error));
    EXPECT_NE(error.find("unknown mask source"), std::string::npos);
    EXPECT_FALSE(LaneMask::parse(json{{"components", json::array({{{"source", "radial"}, {"params", {{"rx", 99}}}}})}}, linear, error));
    EXPECT_FALSE(LaneMask::parse(json{{"feather", 2}}, linear, error));
    EXPECT_TRUE(LaneMask::parse(json(), linear, error)) << "no mask = the whole image";
}

TEST(MaskSourceTest, GeometryAboveTheSplitCarriesTheMaskWithThePicture)
{
    // A radial mask centred on a feature (base 0.25, 0.5). Crop the left
    // half and turn: the mask must still sit on that feature.
    Frame f = solid(0.2f, 0.2f, 0.2f, 400, 200);
    f.pixels(cv::Rect(90, 90, 20, 20)).setTo(cv::Scalar(1.0f, 1.0f, 1.0f)); // the feature at (100, 100)
    RenderPlan geometry = compile(json::array({
        node("crop", {{"version", 1}, {"left", 0}, {"top", 0}, {"width", 0.5}, {"height", 1}}),
        node("rotate", {{"version", 1}, {"quarter_turns", 1}})}));
    geometry.render(f);
    ChainEngine::ensure(f, Frame::Domain::Encoded); // read below as encoded values
    ASSERT_EQ(f.width(), 200);
    ASSERT_EQ(f.height(), 200);
    // The feature after crop (100,100) and a clockwise quarter turn of a
    // 200x200: (x,y) → (h − y, x) = (100, 100).
    EXPECT_FLOAT_EQ(at(f, 100, 100)[0], 1.0f);
    cv::Point2d p = f.project(0.25, 0.5);
    EXPECT_NEAR(p.x, 100, 1.0);
    EXPECT_NEAR(p.y, 100, 1.0);

    LaneMask radial;
    std::string error;
    ASSERT_TRUE(LaneMask::parse(json{{"components", json::array({{{"source", "radial"}, {"params", {{"cx", 0.25}, {"cy", 0.5}, {"rx", 0.1}, {"ry", 0.1}, {"softness", 0.0}}}}})}}, radial, error));
    cv::Mat cov;
    radial.coverage(f, cov);
    EXPECT_FLOAT_EQ(cov.at<float>(100, 100), 1.0f) << "on the feature";
    EXPECT_FLOAT_EQ(cov.at<float>(10, 190), 0.0f) << "away from it";
    // Radius: 0.1 of the base's shorter side (200 px) = 20 px.
    EXPECT_FLOAT_EQ(cov.at<float>(100, 115), 1.0f);
    EXPECT_FLOAT_EQ(cov.at<float>(100, 125), 0.0f);
}

TEST(MaskSourceTest, BrushStrokesFollowThePictureAndEraseInOrder)
{
    // CHAIN-7c. A horizontal stroke through the feature at base (0.25, 0.5),
    // radius 0.05 of the short side; then an erase dab on its right end.
    Frame f = solid(0.2f, 0.2f, 0.2f, 400, 200);
    json strokes = json::array({
        {{"r", 0.05}, {"p", json::array({{0.15, 0.5}, {0.35, 0.5}})}},
        {{"r", 0.05}, {"e", true}, {"p", json::array({{0.35, 0.5}})}}});
    LaneMask brush;
    std::string error;
    ASSERT_TRUE(LaneMask::parse(json{{"components", json::array({{{"source", "brush"}, {"params", {{"strokes", strokes}, {"softness", 0.0}}}}})}}, brush, error)) << error;
    cv::Mat cov;
    brush.coverage(f, cov);
    EXPECT_FLOAT_EQ(cov.at<float>(100, 100), 1.0f) << "on the stroke (base 0.25,0.5 = px 100,100)";
    EXPECT_FLOAT_EQ(cov.at<float>(100, 80), 1.0f) << "stroke start (base 0.15 → 60 px) is inside";
    EXPECT_FLOAT_EQ(cov.at<float>(100, 140), 0.0f) << "the erase dab removed the right end";
    EXPECT_FLOAT_EQ(cov.at<float>(150, 100), 0.0f) << "radius 0.05 × 200 = 10 px: 50 px below is clear";
    EXPECT_FLOAT_EQ(cov.at<float>(104, 100), 1.0f);
    EXPECT_FLOAT_EQ(cov.at<float>(120, 100), 0.0f);

    // Through geometry above the split (crop the left half, quarter turn)
    // the stroke lands where the feature went: base (0.25, 0.5) → (100, 100).
    RenderPlan geometry = compile(json::array({
        node("crop", {{"version", 1}, {"left", 0}, {"top", 0}, {"width", 0.5}, {"height", 1}}),
        node("rotate", {{"version", 1}, {"quarter_turns", 1}})}));
    geometry.render(f);
    ChainEngine::ensure(f, Frame::Domain::Encoded); // read below as encoded values
    brush.coverage(f, cov);
    EXPECT_FLOAT_EQ(cov.at<float>(100, 100), 1.0f) << "still on the feature after crop + turn";
    EXPECT_FLOAT_EQ(cov.at<float>(60, 100), 1.0f) << "the stroke now runs vertically (row 60, col 100)";
    EXPECT_FLOAT_EQ(cov.at<float>(180, 100), 0.0f);
    EXPECT_FLOAT_EQ(cov.at<float>(140, 100), 0.0f) << "the erase dab went with it";

    // Softness blurs the edge; the strokes param is validated.
    LaneMask soft;
    ASSERT_TRUE(LaneMask::parse(json{{"components", json::array({{{"source", "brush"}, {"params", {{"strokes", strokes}, {"softness", 1.0}}}}})}}, soft, error));
    Frame g = solid(0.2f, 0.2f, 0.2f, 400, 200);
    soft.coverage(g, cov);
    EXPECT_GT(cov.at<float>(112, 100), 0.05f);
    EXPECT_LT(cov.at<float>(112, 100), 0.95f);
    EXPECT_FALSE(LaneMask::parse(json{{"components", json::array({{{"source", "brush"}, {"params", {{"strokes", json::array({{{"r", 5.0}, {"p", json::array({{0.5, 0.5}})}}})}}}}})}}, soft, error));
    EXPECT_NE(error.find("radius"), std::string::npos);
    // An empty brush is identity (no strokes) and covers nothing.
    LaneMask empty;
    ASSERT_TRUE(LaneMask::parse(json{{"components", json::array({{{"source", "brush"}}})}}, empty, error));
    empty.coverage(g, cov);
    EXPECT_FLOAT_EQ(cov.at<float>(100, 100), 0.0f);
}

TEST(MaskSourceTest, SnapToEdgesMovesAnOffsetBoundaryOntoTheHorizon)
{
    // Bright blue sky over dark green land with a wavy horizon; the
    // "detected" mask ends 10 px short of it and is blurred, as a model's is.
    const int W = 900, H = 600;
    cv::Mat img(H, W, CV_32FC3), mask(H, W, CV_32FC1);
    cv::RNG rng(7);
    auto horizon = [](int x) { return 300 + static_cast<int>(20 * std::sin(x / 40.0)); };
    for (int y = 0; y < H; ++y)
        for (int x = 0; x < W; ++x)
        {
            bool sky = y < horizon(x);
            float n = static_cast<float>(rng.gaussian(0.02));
            img.at<cv::Vec3f>(y, x) = sky ? cv::Vec3f(0.85f + n, 0.7f + n, 0.6f + n)
                                          : cv::Vec3f(0.08f + n, 0.2f + 3 * n, 0.1f + n);
            mask.at<float>(y, x) = y < horizon(x) - 10 ? 1.0f : 0.0f;
        }
    cv::GaussianBlur(mask, mask, cv::Size(0, 0), 3);
    cv::Mat before = mask.clone();
    MaskMath::snapToEdges(img, mask);

    double worst_sky = 1, worst_land = 0, far_change = 0;
    for (int x = 20; x < W - 20; x += 7)
    {
        int h = horizon(x);
        for (int y = h - 9; y <= h - 3; ++y) // the gap the mask left uncovered
            worst_sky = std::min<double>(worst_sky, mask.at<float>(y, x));
        for (int y = h + 3; y <= h + 9; ++y)
            worst_land = std::max<double>(worst_land, mask.at<float>(y, x));
        for (int y : {50, 150, 450, 550})
            far_change = std::max<double>(far_change, std::abs(mask.at<float>(y, x) - before.at<float>(y, x)));
    }
    EXPECT_LT(before.at<float>(horizon(450) - 5, 450), 0.3) << "the gap was there to begin with";
    EXPECT_GT(worst_sky, 0.9) << "sky right above the horizon is covered";
    EXPECT_LT(worst_land, 0.1) << "land right below it is not";
    EXPECT_LT(far_change, 1e-4) << "away from the boundary the mask is untouched";

    // A mask with no boundary, and a picture with nothing to tell the
    // sides apart, both come through sane.
    cv::Mat full(H, W, CV_32FC1, cv::Scalar(1.0f));
    MaskMath::snapToEdges(img, full);
    EXPECT_EQ(cv::countNonZero(full != 1.0f), 0);
    cv::Mat flat(H, W, CV_32FC3, cv::Scalar(0.5f, 0.5f, 0.5f)), soft = before.clone();
    MaskMath::snapToEdges(flat, soft);
    double mn, mx;
    cv::minMaxLoc(soft, &mn, &mx);
    EXPECT_GE(mn, 0.0);
    EXPECT_LE(mx, 1.0);
    EXPECT_GT(soft.at<float>(100, 450), 0.99);
    EXPECT_LT(soft.at<float>(500, 450), 0.01);
}

TEST(MaskSourceTest, PerspectiveKeystonesAndCarriesMasksThroughTheHomography)
{
    // CHAIN-7f. A feature at base (0.25, 0.5); a vertical keystone (top
    // narrowed) without the fill. Where the engine put the feature is where
    // project() says it is, and a radial mask centred there covers it.
    Frame f = solid(0.2f, 0.2f, 0.2f, 400, 200);
    f.pixels(cv::Rect(96, 96, 8, 8)).setTo(cv::Scalar(1.0f, 1.0f, 1.0f));
    RenderPlan plan = compile(json::array({node("perspective", {{"version", 1}, {"vertical", 0.6}, {"auto_fill", false}})}));
    plan.render(f);
    ChainEngine::ensure(f, Frame::Domain::Encoded); // read below as encoded values
    ASSERT_EQ(f.width(), 400);
    ASSERT_EQ(f.height(), 200);
    EXPECT_FALSE(f.isAffine());
    cv::Point2d p = f.project(0.25, 0.5);
    EXPECT_GT(p.x, 100.0) << "the left half moved inward toward the centre";
    EXPECT_GT(at(f, static_cast<int>(std::lround(p.x)), static_cast<int>(std::lround(p.y)))[0], 0.6f) << "the feature is there";
    // The inverse mapping returns the base point.
    cv::Point2d back = f.unproject(p.x, p.y);
    EXPECT_NEAR(back.x, 0.25, 1e-6);
    EXPECT_NEAR(back.y, 0.5, 1e-6);
    EXPECT_FLOAT_EQ(at(f, 2, 2)[0], 0.0f) << "no fill: the corner is empty";

    LaneMask radial;
    std::string error;
    ASSERT_TRUE(LaneMask::parse(json{{"components", json::array({{{"source", "radial"}, {"params", {{"cx", 0.25}, {"cy", 0.5}, {"rx", 0.08}, {"ry", 0.08}, {"softness", 0.0}}}}})}}, radial, error));
    cv::Mat cov;
    radial.coverage(f, cov);
    EXPECT_FLOAT_EQ(cov.at<float>(static_cast<int>(std::lround(p.y)), static_cast<int>(std::lround(p.x))), 1.0f);
    EXPECT_FLOAT_EQ(cov.at<float>(10, 380), 0.0f);
    // A brush stroke through the feature follows it too.
    LaneMask brush;
    ASSERT_TRUE(LaneMask::parse(json{{"components", json::array({{{"source", "brush"}, {"params", {{"strokes", json::array({{{"r", 0.05}, {"p", json::array({{0.25, 0.5}})}}})}, {"softness", 0.0}}}}})}}, brush, error));
    brush.coverage(f, cov);
    EXPECT_FLOAT_EQ(cov.at<float>(static_cast<int>(std::lround(p.y)), static_cast<int>(std::lround(p.x))), 1.0f);

    // With the fill, no corner is empty and the canvas keeps its size.
    Frame g = solid(0.2f, 0.2f, 0.2f, 400, 200);
    RenderPlan filled = compile(json::array({node("perspective", {{"version", 1}, {"vertical", 0.6}})}));
    filled.render(g);
    ChainEngine::ensure(g, Frame::Domain::Encoded); // read below as encoded values
    ASSERT_EQ(g.width(), 400);
    EXPECT_GT(at(g, 1, 1)[0], 0.15f);
    EXPECT_GT(at(g, 398, 198)[0], 0.15f);
    EXPECT_GT(PerspectiveTool::fillScale(400, 200, PerspectiveTool::keystone(400, 200, 0.6, 0)), 0.5);
    EXPECT_DOUBLE_EQ(PerspectiveTool::fillScale(400, 200, PerspectiveTool::keystone(400, 200, 0, 0)), 1.0);
    // Geometry: trunk only, no blend, canvas unchanged.
    const AdjustmentTool *tool = ToolRegistry::instance().find("perspective");
    ASSERT_NE(tool, nullptr);
    EXPECT_EQ(tool->category(), ToolCategory::Geometry);
    EXPECT_FALSE(tool->descriptor().lane_allowed);
    auto st = tool->parse(json{{"horizontal", -0.3}}, error);
    ASSERT_NE(st, nullptr) << error;
    EXPECT_EQ(tool->transformSize(*st, Size{400, 200}).width, 400);
}

// ------------------------------------------------------------------ lanes

TEST(LaneTest, LanesForkFromTheSplitInputAndMergeInOrder)
{
    // Trunk 0.2 grey (encoded). Lane A: +1 EV at full strength: `up`, a
    // stop of light more, E(2·L(0.2)). Lane B: +1 EV again — from the FORK
    // (0.2 → up), not from the trunk after A (two stops). B merges at
    // strength 0.5: up + (up − up)·0.5 = up.
    const float up = static_cast<float>(ChainEngine::encodeValue(2.0 * ChainEngine::linearValue(0.2)));
    RenderPlan plan = compile(json::array({split(json::array({
        lane(fullMask(), json::array({node("exposure", {{"version", 1}, {"ev", 1}})})),
        lane(fullMask(), json::array({node("exposure", {{"version", 1}, {"ev", 1}})}), "normal", 0.5)}))}));
    std::string error;
    ASSERT_TRUE(plan.validate({200, 100}, error)) << error;
    ASSERT_EQ(plan.size(), 1u);
    EXPECT_TRUE(plan.nodes()[0].isSplit());
    Frame f = solid(0.2f, 0.2f, 0.2f);
    plan.render(f);
    ChainEngine::ensure(f, Frame::Domain::Encoded); // read below as encoded values
    EXPECT_NEAR(at(f, 50, 50)[0], up, 2e-5);

    // Had B read the trunk it would be half way to two stops up; and the
    // canvas is unchanged by a split.
    EXPECT_EQ(f.width(), 200);
    EXPECT_EQ(plan.displayDims(200, 100).width, 200);
    EXPECT_NE(plan.revision(), 0);
}

TEST(LaneTest, MergeBlendStrengthAndMaskCombine)
{
    // Lane brightens to 0.8 under a luminance mask that covers only the
    // bright half of a two-tone frame, merged with multiply at 0.5.
    Frame f = solid(0.2f, 0.2f, 0.2f);
    f.pixels(cv::Rect(100, 0, 100, 100)).setTo(cv::Scalar(0.6f, 0.6f, 0.6f));
    json mask = {{"components", json::array({{{"source", "luminance"}, {"params", {{"lo", 0.4}, {"hi", 1.0}, {"knee", 0.05}}}}})}};
    RenderPlan plan = compile(json::array({split(json::array({
        lane(mask, json::array({node("exposure", {{"version", 1}, {"ev", 2}})}), "multiply", 0.5)}))}));
    plan.render(f);
    ChainEngine::ensure(f, Frame::Domain::Encoded); // read below as encoded values
    // Bright half: derived min(1, 0.6·4)=1.0; multiply 0.6·1.0 = 0.6; mix 0.6 + (0.6 − 0.6)·0.5 = 0.6.
    EXPECT_NEAR(at(f, 150, 50)[0], 0.6f, 1e-4);
    // Dark half: mask 0 → untouched.
    EXPECT_NEAR(at(f, 50, 50)[0], 0.2f, 1e-5);

    // Screen on the bright half: 0.6 + 1 − 0.6 = 1.0 (taken on encoded
    // values); the merge at strength 0.5 is on light: half way from
    // L(0.6) to 1.
    RenderPlan screen = compile(json::array({split(json::array({
        lane(mask, json::array({node("exposure", {{"version", 1}, {"ev", 2}})}), "screen", 0.5)}))}));
    Frame g = solid(0.2f, 0.2f, 0.2f);
    g.pixels(cv::Rect(100, 0, 100, 100)).setTo(cv::Scalar(0.6f, 0.6f, 0.6f));
    screen.render(g);
    ChainEngine::ensure(g, Frame::Domain::Encoded); // read below as encoded values
    EXPECT_NEAR(at(g, 150, 50)[0], ChainEngine::encodeValue(0.5 * (ChainEngine::linearValue(0.6) + 1.0)), 1e-4);
}

TEST(LaneTest, ValidationRefusesGeometryInLanesDeepNestingAndBadMerges)
{
    std::string error;
    RenderPlan plan = compile(json::array({split(json::array({
        lane(fullMask(), json::array({node("rotate", {{"version", 1}, {"quarter_turns", 1}})}))}))}));
    EXPECT_FALSE(plan.validate({200, 100}, error));
    EXPECT_NE(error.find("cannot live in a lane"), std::string::npos);

    json level3 = split(json::array({lane(fullMask(), json::array({node("gamma", {{"version", 1}, {"gamma", 1.2}})}))}));
    json level2 = split(json::array({lane(fullMask(), json::array({level3}))}));
    json level1 = split(json::array({lane(fullMask(), json::array({level2}))}));
    RenderPlan deep = compile(json::array({level1}));
    EXPECT_TRUE(deep.validate({200, 100}, error)) << error << " (three deep is allowed)";
    json level0 = split(json::array({lane(fullMask(), json::array({level1}))}));
    RenderPlan too_deep = compile(json::array({level0}));
    EXPECT_FALSE(too_deep.validate({200, 100}, error));
    EXPECT_NE(error.find("nest at most"), std::string::npos);

    RenderPlan bad_blend = compile(json::array({split(json::array({
        lane(fullMask(), json::array({node("gamma", {{"version", 1}, {"gamma", 1.2}})}), "plus")}))}));
    EXPECT_FALSE(bad_blend.validate({200, 100}, error));
    EXPECT_NE(error.find("unknown merge blend"), std::string::npos);

    // A lane's geometry rule applies, and the trunk's straighten rule still
    // reads past a split.
    RenderPlan through = compile(json::array({
        node("rotate", {{"version", 1}, {"angle", 3}}),
        split(json::array({lane(fullMask(), json::array({node("gamma", {{"version", 1}, {"gamma", 1.2}})}))})),
        node("crop", {{"version", 1}, {"left", 0.1}, {"top", 0.1}, {"width", 0.7}, {"height", 0.7}})}));
    EXPECT_TRUE(through.validate({1000, 800}, error)) << error;
}

TEST(LaneTest, DocumentShapeIdsIdentityAndCanonicalCoverLanes)
{
    AdjustmentDocument d;
    std::string error;
    ASSERT_TRUE(AdjustmentDocument::parse(R"({"format":"vurio-adjustments","version":2,"chain":[
        {"tool":"split","lanes":[{"name":"Sky","mask":{"components":[{"source":"full"}]},
          "steps":[{"tool":"exposure","params":{"version":1,"ev":0.5}}],"merge":{"blend":"multiply","strength":0.6}}]}]})", d, error)) << error;
    const auto &split_node = d.chain[0];
    EXPECT_EQ(split_node["id"].get<std::string>().size(), 8u);
    EXPECT_EQ(split_node["lanes"][0]["id"].get<std::string>().size(), 8u) << "lanes get ids";
    EXPECT_EQ(split_node["lanes"][0]["steps"][0]["id"].get<std::string>().size(), 8u) << "lane steps get ids";
    EXPECT_FALSE(d.isIdentity(ToolRegistry::instance()));
    std::string canonical = d.canonicalChain();
    EXPECT_NE(canonical.find("\"lanes\""), std::string::npos);
    EXPECT_EQ(canonical.find("\"name\""), std::string::npos) << "lane names are not in the hash";
    EXPECT_EQ(canonical.find("\"id\""), std::string::npos);

    AdjustmentDocument identity;
    ASSERT_TRUE(AdjustmentDocument::parse(R"({"format":"vurio-adjustments","version":2,"chain":[
        {"tool":"split","lanes":[{"steps":[{"tool":"exposure","params":{"version":1,"ev":0}}]}]}]})", identity, error)) << error;
    EXPECT_TRUE(identity.isIdentity(ToolRegistry::instance())) << "a lane of identity steps renders nothing";
    RenderPlan plan;
    ASSERT_TRUE(identity.compile(ToolRegistry::instance(), plan, error));
    EXPECT_TRUE(plan.isIdentity());

    EXPECT_FALSE(AdjustmentDocument::parse(R"({"format":"vurio-adjustments","version":2,"chain":[
        {"tool":"split","lanes":[{"id":"x","steps":[{"id":"x","tool":"gamma"}]}]}]})", d, error));
    EXPECT_NE(error.find("duplicate"), std::string::npos);
}

// A recipe's mask leaves the params version out; the client writes it when
// it commits the same chain again (mute, then unmute). Both are one look and
// must be one revision, or the full-size render runs twice.
TEST(LaneTest, MaskParamsVersionDoesNotChangeTheRevision)
{
    auto doc = [](const std::string &mask_params) {
        AdjustmentDocument d;
        std::string error;
        EXPECT_TRUE(AdjustmentDocument::parse(R"({"format":"vurio-adjustments","version":2,"chain":[
            {"tool":"split","lanes":[{"mask":{"components":[{"source":"luminance")" + mask_params + R"(}]},
              "steps":[{"tool":"exposure","params":{"version":1,"ev":0.5}}]}]}]})", d, error)) << error;
        return d;
    };
    const uint32_t from_recipe = doc(R"(,"params":{"lo":0.0,"hi":0.35,"knee":0.3})").revision();
    const uint32_t from_client = doc(R"(,"params":{"lo":0,"hi":0.35,"knee":0.3,"version":1})").revision();
    EXPECT_EQ(from_recipe, from_client);
    EXPECT_NE(from_recipe, doc(R"(,"params":{"lo":0,"hi":0.5,"knee":0.3,"version":1})").revision())
        << "a different mask is still a different look";
    EXPECT_EQ(doc("").canonicalChain(), doc(R"(,"params":{"version":1})").canonicalChain())
        << "a component with no params is the one the client writes with only a version";

    // The client also writes an empty params object on the split itself.
    AdjustmentDocument bare, with_params;
    std::string error;
    ASSERT_TRUE(AdjustmentDocument::parse(R"({"format":"vurio-adjustments","version":2,"chain":[
        {"tool":"split","lanes":[{"steps":[{"tool":"exposure","params":{"version":1,"ev":0.5}}]}]}]})", bare, error)) << error;
    ASSERT_TRUE(AdjustmentDocument::parse(R"({"format":"vurio-adjustments","version":2,"chain":[
        {"tool":"split","params":{},"lanes":[{"steps":[{"tool":"exposure","params":{"version":1,"ev":0.5}}]}]}]})", with_params, error)) << error;
    EXPECT_EQ(bare.revision(), with_params.revision());
}

TEST(LaneTest, SoloAndOverlayViews)
{
    json mask = {{"components", json::array({{{"source", "luminance"}, {"params", {{"lo", 0.4}, {"hi", 1.0}, {"knee", 0.05}}}}})}};
    std::string text;
    RenderPlan plan = compile(json::array({split(json::array({
        lane(mask, json::array({node("exposure", {{"version", 1}, {"ev", 1}})}))}))}), &text);
    std::string lane_id = json::parse(text)["chain"][0]["lanes"][0]["id"];
    ASSERT_TRUE(plan.hasLane(lane_id));
    EXPECT_FALSE(plan.hasLane("nope"));

    RenderPlan::RenderOptions solo;
    solo.solo_lane_id = lane_id;
    Frame f = solid(0.2f, 0.2f, 0.2f);
    f.pixels(cv::Rect(100, 0, 100, 100)).setTo(cv::Scalar(0.6f, 0.6f, 0.6f));
    plan.render(f, 0, nullptr, solo);
    ChainEngine::ensure(f, Frame::Domain::Encoded); // read below as encoded values
    EXPECT_NEAR(at(f, 50, 50)[0], 0.5f, 1e-5) << "outside the mask: mid-grey";
    EXPECT_NEAR(at(f, 150, 50)[0], static_cast<float>(ChainEngine::encodeValue(2.0 * ChainEngine::linearValue(0.6))), 1e-4)
        << "inside: the lane's output (0.6, a stop of light more)";

    RenderPlan::RenderOptions overlay;
    overlay.overlay_lane_id = lane_id;
    Frame g = solid(0.2f, 0.2f, 0.2f);
    g.pixels(cv::Rect(100, 0, 100, 100)).setTo(cv::Scalar(0.6f, 0.6f, 0.6f));
    plan.render(g, 0, nullptr, overlay);
    ChainEngine::ensure(g, Frame::Domain::Encoded); // read below as encoded values
    cv::Vec3f inside = at(g, 150, 50);
    EXPECT_GT(inside[2], inside[0] + 0.3f) << "red tint where the mask covers";
    cv::Vec3f outside = at(g, 50, 50);
    EXPECT_NEAR(outside[2], outside[0], 1e-5) << "no tint elsewhere";
}

// A lane with no steps yet changes no pixel and is normally left out of the
// plan; asked for as a view (the tint while its mask is being painted) it
// is kept, shows its coverage, and still merges nothing — not even over an
// earlier lane's result.
TEST(LaneTest, OverlayShowsTheMaskOfALaneWithNoStepsYet)
{
    json mask = {{"components", json::array({{{"source", "luminance"}, {"params", {{"lo", 0.4}, {"hi", 1.0}, {"knee", 0.05}}}}})}};
    std::string text;
    compile(json::array({split(json::array({
        lane(json::object(), json::array({node("exposure", {{"version", 1}, {"ev", 1}})})),
        lane(mask, json::array())}))}), &text);
    std::string lane_id = json::parse(text)["chain"][0]["lanes"][1]["id"];
    AdjustmentDocument doc;
    std::string error;
    ASSERT_TRUE(AdjustmentDocument::parse(text, doc, error)) << error;

    RenderPlan plain, viewed;
    ASSERT_TRUE(doc.compile(ToolRegistry::instance(), plain, error)) << error;
    EXPECT_FALSE(plain.hasLane(lane_id));
    ASSERT_TRUE(doc.compile(ToolRegistry::instance(), viewed, error, {lane_id})) << error;
    ASSERT_TRUE(viewed.hasLane(lane_id));

    auto picture = [] {
        Frame f = solid(0.2f, 0.2f, 0.2f);
        f.pixels(cv::Rect(100, 0, 100, 100)).setTo(cv::Scalar(0.3f, 0.3f, 0.3f));
        return f;
    };
    // Without a view the kept lane leaves the first lane's result alone.
    Frame a = picture(), b = picture();
    plain.render(a, 0, nullptr, {});
    ChainEngine::ensure(a, Frame::Domain::Encoded); // read below as encoded values
    viewed.render(b, 0, nullptr, {});
    ChainEngine::ensure(b, Frame::Domain::Encoded); // read below as encoded values
    EXPECT_LT(cv::norm(a.pixels, b.pixels, cv::NORM_INF), 1e-6);

    RenderPlan::RenderOptions overlay;
    overlay.overlay_lane_id = lane_id;
    Frame g = picture();
    g.pixels(cv::Rect(100, 0, 100, 100)).setTo(cv::Scalar(0.6f, 0.6f, 0.6f));
    viewed.render(g, 0, nullptr, overlay);
    ChainEngine::ensure(g, Frame::Domain::Encoded); // read below as encoded values
    cv::Vec3f inside = at(g, 150, 50), outside = at(g, 50, 50);
    EXPECT_GT(inside[2], inside[0] + 0.3f) << "red tint where the mask covers";
    EXPECT_NEAR(outside[2], outside[0], 1e-5) << "no tint elsewhere";

    // The thumbnail view: the picture where the lane reaches, dark grey elsewhere.
    RenderPlan::RenderOptions focus;
    focus.focus_lane_id = lane_id;
    Frame t = solid(0.2f, 0.3f, 0.1f);
    t.pixels(cv::Rect(100, 0, 100, 100)).setTo(cv::Scalar(0.6f, 0.7f, 0.5f));
    viewed.render(t, 0, nullptr, focus);
    ChainEngine::ensure(t, Frame::Domain::Encoded); // read below as encoded values
    cv::Vec3f lit = at(t, 150, 50), dimmed = at(t, 50, 50);
    EXPECT_GT(lit[1], 0.9f) << "covered and exposed by the first lane: unchanged by the view";
    EXPECT_NEAR(dimmed[0], dimmed[1], 1e-5) << "grey outside the lane";
    EXPECT_NEAR(dimmed[1], dimmed[2], 1e-5);
    EXPECT_LT(dimmed[1], 0.25f) << "and dark";
}

TEST(LaneTest, SplitWithinTheEngineEndToEnd)
{
    // A split after a crop and before a gamma: the lane's radial mask is
    // given in base space and lands on the cropped canvas.
    cv::Mat base(200, 400, CV_8UC3, cv::Scalar(51, 51, 51));
    RenderPlan plan = compile(json::array({
        node("crop", {{"version", 1}, {"left", 0.5}, {"top", 0}, {"width", 0.5}, {"height", 1}}),
        split(json::array({lane(json{{"components", json::array({{{"source", "radial"}, {"params", {{"cx", 0.75}, {"cy", 0.5}, {"rx", 0.2}, {"ry", 0.2}, {"softness", 0.0}}}}})}},
                                json::array({node("exposure", {{"version", 1}, {"ev", 2}})}))})),
        node("gamma", {{"version", 1}, {"gamma", 1.0}})}));
    std::vector<uint8_t> jpeg;
    int w = 0, h = 0;
    ASSERT_TRUE(ChainEngine::renderToJpeg(base, plan, 0, 95, jpeg, &w, &h));
    EXPECT_EQ(w, 200);
    EXPECT_EQ(h, 200);
    cv::Mat out = ChainEngine::decodeBgr8(jpeg);
    // 51 of 255, two stops of light up: E(4·L(0.2)), 102.
    EXPECT_GT(out.at<cv::Vec3b>(100, 100)[0], 95) << "the centre of the cropped canvas (base 0.75, 0.5) is brightened";
    EXPECT_LT(out.at<cv::Vec3b>(10, 10)[0], 70) << "the corner is not";
}

// ---------------------------------------------------------------- lens
// CATCHUP-3: the `lens` tool and the profiles that fill it in.

#include "adjustments/lens_profiles.hpp"
#include "adjustments/tools/lens_tool.hpp"

namespace
{
    const LensTool &lensTool() { return *dynamic_cast<const LensTool *>(ToolRegistry::instance().find("lens")); }

    void applyLens(Frame &f, json params)
    {
        params["version"] = 1;
        std::string error;
        auto state = lensTool().parse(params, error);
        ASSERT_TRUE(state) << error;
        f.domain = Frame::Domain::Linear;
        lensTool().apply(*state, f, RenderContext{});
    }

    const char *kTinyProfiles = R"({
      "source": "test",
      "mounts": {"M": ["Old"]},
      "cameras": [["Acme", "Acme One", "M", 1.5, "One"], ["Acme", "Fixed 7", "acmeFixed7", 2.0]],
      "lenses": [
        {"maker": "Acme", "model": "Acme 20-40mm f/4", "mounts": ["M"], "crop": 1.5, "aspect": 1.5, "type": "rectilinear",
         "d": [[20, 0, -0.02, 0], [40, 0.01, 0.0, 0]], "t": [[20, 1.0002, 0.9997, 0.0001, 0]],
         "v": [[20, 4, 10, -0.5, 0.1, -0.05], [20, 8, 10, -0.2, 0, 0]]},
        {"maker": "Elder", "model": "Elder 50mm f/2", "mounts": ["Old"], "crop": 1.0, "aspect": 1.5, "type": "rectilinear",
         "d": [[50, 0, 0.01, 0]]},
        {"maker": "Acme", "model": "Acme 85mm f/2", "mounts": ["M"], "crop": 1.0, "aspect": 1.5, "type": "rectilinear",
         "d": [[85, 0, 0.09, 0]]},
        {"maker": "Acme", "model": "Acme 85mm f/2", "mounts": ["M"], "crop": 1.5, "aspect": 1.5, "type": "rectilinear",
         "d": [[85, 0, 0.03, 0]]},
        {"maker": "Acme", "model": "Acme 85mm f/2", "mounts": ["M"], "crop": 1.2, "aspect": 1.5, "type": "rectilinear",
         "d": [[85, 0, 0.06, 0]], "t": [[85, 1.0001, 1.0, 0, 0]]},
        {"maker": "Acme", "model": "Fixed 7 & compatibles", "mounts": ["acmeFixed7"], "crop": 2.0, "aspect": 1.5, "type": "rectilinear",
         "d": [[10, 0, -0.03, 0]]}
      ]})";
}

TEST(LensProfilesTest, ACalibrationBecomesTheToolsNumbers)
{
    const LensProfiles profiles{std::string(kTinyProfiles)};
    LensQuery q;
    q.make = "ACME";
    q.model = "One";
    q.lens = "20-40mm F4";
    q.focal = 20;
    q.aperture = 4;
    q.distance = 10;
    q.width = 6000;
    q.height = 4000;
    // Same sensor shape and size as the calibration: the scale is 1.
    LensMatch m = profiles.match(q);
    ASSERT_TRUE(m.found) << m.message;
    EXPECT_EQ(m.camera, "Acme One");
    EXPECT_EQ(m.lens, "Acme 20-40mm f/4");
    EXPECT_TRUE(m.message.empty());
    EXPECT_NEAR(m.params["distortion"].get<double>(), -0.02 / 1.02, 1e-6);
    EXPECT_NEAR(m.params["distortion_r3"].get<double>(), 0.0, 1e-9);
    EXPECT_NEAR(m.params["ca_red"].get<double>(), 0.0002, 1e-9);
    EXPECT_NEAR(m.params["ca_blue"].get<double>(), -0.0003, 1e-9);
    EXPECT_NEAR(m.params["ca_red_edge"].get<double>(), 0.0001, 1e-9);
    // A calibration at exactly this focal length, aperture and distance.
    EXPECT_NEAR(m.params["vignetting"].get<double>(), 0.5, 1e-9);
    EXPECT_NEAR(m.params["vignetting_r4"].get<double>(), -0.1, 1e-9);
    EXPECT_NEAR(m.params["vignetting_r6"].get<double>(), 0.05, 1e-9);

    // Halfway between two calibrated focal lengths: halfway between them.
    q.focal = 30;
    m = profiles.match(q);
    ASSERT_TRUE(m.found);
    const double a = 0.005, b = -0.01, d = 1 - a - b;
    EXPECT_NEAR(m.params["distortion"].get<double>(), b / d, 1e-6);
    EXPECT_NEAR(m.params["distortion_r3"].get<double>(), a / d, 1e-6);

    // A 4:3 photograph from the same sensor: a radius of the tool is a
    // different length, s = sqrt(1 + 1.5²)/sqrt(1 + (4/3)²).
    q.focal = 20;
    q.width = 4000;
    q.height = 3000;
    m = profiles.match(q);
    const double s = std::sqrt(1 + 1.5 * 1.5) / std::sqrt(1 + 16.0 / 9.0);
    EXPECT_NEAR(m.params["distortion"].get<double>(), -0.02 * s * s / 1.02, 1e-6);

    // No aperture: no vignetting, and the message says so.
    q.aperture = 0;
    m = profiles.match(q);
    EXPECT_TRUE(m.found);
    EXPECT_FALSE(m.vignetting);
    EXPECT_FALSE(m.params.contains("vignetting"));
    EXPECT_NE(m.message.find("vignetting"), std::string::npos);
}

TEST(LensProfilesTest, TheLensIsFoundByNameByMountOrOffered)
{
    const LensProfiles profiles{std::string(kTinyProfiles)};
    LensQuery q;
    q.make = "Acme";
    q.model = "Acme One";
    q.focal = 50;
    // No lens name: the lenses that fit the mount (its own and the ones
    // it takes with an adapter) and are calibrated at 50 mm are offered.
    LensMatch m = profiles.match(q);
    EXPECT_FALSE(m.found);
    ASSERT_EQ(m.candidates.size(), 1u);
    EXPECT_EQ(m.candidates[0], "Elder 50mm f/2");
    EXPECT_EQ(m.camera, "Acme One");
    // The one chosen is used. Calibrated on a full frame, used on crop
    // 1.5: its radii are 1/1.5 of the tool's.
    m = profiles.match(q, "Elder 50mm f/2");
    ASSERT_TRUE(m.found) << m.message;
    EXPECT_NEAR(m.params["distortion"].get<double>(), 0.01 / (1.5 * 1.5) / 0.99, 1e-6);
    EXPECT_FALSE(profiles.match(q, "No such lens").found);

    // A lens calibrated on three sensors: the one of this camera's size,
    // by name and when chosen. It is offered once.
    LensQuery tele = q;
    tele.focal = 85;
    tele.lens = "85mm F2";
    m = profiles.match(tele);
    ASSERT_TRUE(m.found) << m.message;
    EXPECT_NEAR(m.params["distortion"].get<double>(), 0.03 / 0.97, 1e-6);
    EXPECT_EQ(m.message, "The profile has no vignetting.");
    // What the nearest lacks comes from the next nearest that has it:
    // colour from the crop 1.2 calibration; none has vignetting.
    EXPECT_NEAR(m.params["ca_red"].get<double>(), 0.0001, 1e-9);
    m = profiles.match(tele, "Acme 85mm f/2");
    EXPECT_NEAR(m.params["distortion"].get<double>(), 0.03 / 0.97, 1e-6);
    tele.lens.clear();
    m = profiles.match(tele);
    ASSERT_EQ(m.candidates.size(), 1u);

    // A camera with its lens built in needs no lens name.
    LensQuery fixed;
    fixed.make = "Acme";
    fixed.model = "Fixed 7";
    fixed.focal = 10;
    m = profiles.match(fixed);
    ASSERT_TRUE(m.found) << m.message;
    EXPECT_EQ(m.lens, "Fixed 7 & compatibles");
    // and takes no lens of another mount.
    EXPECT_FALSE(profiles.match(fixed, "Elder 50mm f/2").found);

    LensQuery unknown;
    unknown.make = "Nobody";
    unknown.model = "X";
    m = profiles.match(unknown);
    EXPECT_FALSE(m.found);
    EXPECT_NE(m.message.find("camera"), std::string::npos);
}

TEST(LensProfilesTest, TheShippedProfilesKnowTheTestCameras)
{
    const LensProfiles &profiles = LensProfiles::instance();
    EXPECT_GT(profiles.cameraCount(), 900u);
    EXPECT_GT(profiles.lensCount(), 1200u);
    EXPECT_NE(profiles.source().find("Lensfun"), std::string::npos);

    LensQuery rx;
    rx.make = "SONY";
    rx.model = "DSC-RX100M6";
    rx.focal = 9;
    rx.aperture = 2.8;
    rx.width = 5472;
    rx.height = 3648;
    LensMatch m = profiles.match(rx);
    ASSERT_TRUE(m.found) << m.message;
    EXPECT_TRUE(m.distortion && m.colour && m.vignetting) << m.message;
    EXPECT_LT(m.params["distortion"].get<double>(), 0.0) << "a compact's wide end is barrel distorted";
    EXPECT_GT(m.params["vignetting"].get<double>(), 0.0) << "and dark in the corners";

    LensQuery fuji;
    fuji.make = "FUJIFILM";
    fuji.model = "X-T4";
    fuji.lens = "XF35mmF1.4 R";
    fuji.focal = 35;
    fuji.aperture = 2;
    m = profiles.match(fuji);
    ASSERT_TRUE(m.found) << m.message;
    EXPECT_EQ(m.lens, "XF35mmF1.4 R");

    // The owner's EOS 20D files name no lens.
    LensQuery canon;
    canon.make = "Canon";
    canon.model = "Canon EOS 20D";
    canon.focal = 50;
    m = profiles.match(canon);
    EXPECT_FALSE(m.found);
    EXPECT_GT(m.candidates.size(), 5u);
    EXPECT_TRUE(profiles.match(canon, m.candidates.front()).found);
    canon.model = "EOS 20D"; // as a RAW file's maker notes give it
    EXPECT_EQ(profiles.match(canon).camera, m.camera);
}

TEST(LensToolTest, TheFillScaleEndsAtTheBorder)
{
    EXPECT_DOUBLE_EQ(LensTool::fillScale(1.5, 1.0, 0, 0, 0), 1.0);
    // Pincushion correction reads outward: the picture is drawn in.
    double k = LensTool::fillScale(1.5, 1.0, 0, 0.05, 0);
    EXPECT_LT(k, 1.0);
    cv::Point2d corner = LensTool::distort({1.5 * k, 1.0 * k}, 0, 0.05, 0);
    EXPECT_NEAR(corner.x, 1.5, 1e-6) << "the corner reads the base's corner";
    // Barrel correction reads inward: more of the base fits.
    k = LensTool::fillScale(1.5, 1.0, 0, -0.03, 0);
    EXPECT_GT(k, 1.0);
    cv::Point2d edge = LensTool::distort({0, 1.0 * k}, 0, -0.03, 0);
    EXPECT_NEAR(edge.y, 1.0, 1e-6) << "the middle of the long edge reads the base's edge";
    // A setting that folds the picture over stops where it would fold.
    // 1 − 3·0.2·r² = 0 at r = 1.291, which is k = 0.716 of the corner.
    k = LensTool::fillScale(1.5, 1.0, 0, -0.2, 0);
    EXPECT_NEAR(k, std::sqrt(1 / 0.6) / std::hypot(1.5, 1.0), 1e-6);
}

TEST(LensToolTest, DistortionMovesThePictureAboutItsCentre)
{
    EXPECT_TRUE(lensTool().isIdentity(*lensTool().defaultState()));
    EXPECT_EQ(lensTool().category(), ToolCategory::Geometry);

    Frame f = solid(0.1f, 0.1f, 0.1f, 300, 200);
    f.pixels(cv::Rect(222, 97, 6, 6)).setTo(cv::Scalar(1.0f, 1.0f, 1.0f)); // centred on base (0.75, 0.5)
    applyLens(f, {{"distortion", 0.1}, {"fill", false}});
    ASSERT_EQ(f.width(), 300);
    ASSERT_EQ(f.height(), 200);
    // The point u shows what was at u·(1 + 0.1·|u|²): the feature at
    // u = 0.75 is now where u·(1 + 0.1u²) = 0.75, u = 0.7129.
    double u = 0.75;
    for (int i = 0; i < 40; ++i)
        u = 0.75 / (1 + 0.1 * u * u);
    const int x = static_cast<int>(std::lround(150 + u * 100 - 0.5));
    EXPECT_GT(at(f, x, 100)[1], 0.8f) << "the feature moved toward the centre, to x = " << x;
    EXPECT_LT(at(f, 225, 100)[1], 0.3f) << "and left where it was";
    EXPECT_NEAR(at(f, 150, 100)[1], 0.1f, 1e-4f) << "the centre stays";
    EXPECT_FLOAT_EQ(at(f, 0, 0)[1], 0.0f) << "no fill: the corner reads outside the picture";

    // With the fill no pixel reads outside.
    Frame g = solid(0.1f, 0.1f, 0.1f, 300, 200);
    applyLens(g, {{"distortion", 0.1}});
    EXPECT_NEAR(at(g, 0, 0)[1], 0.1f, 1e-3f);
    EXPECT_NEAR(at(g, 299, 199)[1], 0.1f, 1e-3f);
}

TEST(LensToolTest, FringesMoveRedAndBlueAndLeaveGreen)
{
    Frame f = solid(0.1f, 0.1f, 0.1f, 300, 200);
    f.pixels(cv::Rect(270, 98, 4, 4)).setTo(cv::Scalar(1.0f, 1.0f, 1.0f));
    const cv::Mat before = f.pixels.clone();
    applyLens(f, {{"ca_red", 0.02}, {"ca_blue", -0.02}});
    cv::Mat was[3], now[3];
    cv::split(before, was);
    cv::split(f.pixels, now);
    EXPECT_LT(cv::norm(was[1], now[1], cv::NORM_INF), 1e-5) << "green is read where it was";
    // Red is read 2 % further out: the feature at 122 px from the centre
    // shows 2.4 px nearer the centre. Blue the other way.
    cv::Point red, blue, green;
    cv::minMaxLoc(now[2], nullptr, nullptr, nullptr, &red);
    cv::minMaxLoc(now[0], nullptr, nullptr, nullptr, &blue);
    cv::minMaxLoc(now[1], nullptr, nullptr, nullptr, &green);
    EXPECT_LT(red.x, green.x);
    EXPECT_GT(blue.x, green.x);
}

TEST(LensToolTest, VignettingIsMeasuredOnTheBaseEvenAfterACrop)
{
    // The whole base: the centre is left alone, the corner is lifted by
    // 1/(1 − v·ρ²).
    Frame f = solid(0.25f, 0.25f, 0.25f, 300, 200);
    applyLens(f, {{"vignetting", 0.5}});
    EXPECT_NEAR(at(f, 150, 100)[1], 0.25f, 1e-4f);
    const double ux = 1.5 * (2 * 0.5 / 300 - 1), uy = 2 * 0.5 / 200 - 1; // pixel (0, 0)
    const double p2 = (ux * ux + uy * uy) / (1.5 * 1.5 + 1);
    EXPECT_NEAR(at(f, 0, 0)[1], 0.25 / (1 - 0.5 * p2), 1e-5);
    EXPECT_GT(at(f, 0, 0)[1], 0.45f);

    // The right half of a 200 × 100 base: the lens's centre is this
    // frame's left edge.
    Frame half;
    half.pixels = cv::Mat(100, 100, CV_32FC3, cv::Scalar(0.25f, 0.25f, 0.25f));
    half.base_to_canvas = cv::Matx33d(200, 0, -100, 0, 100, 0, 0, 0, 1);
    applyLens(half, {{"vignetting", 0.5}});
    EXPECT_NEAR(at(half, 0, 50)[1], 0.25f, 1e-3f) << "the base's centre";
    const double edge = 2 * 2.0 * (199.5 / 200 - 0.5), mid = 2 * (50.5 / 100 - 0.5);
    EXPECT_NEAR(at(half, 99, 50)[1], 0.25 / (1 - 0.5 * (edge * edge + mid * mid) / 5.0), 1e-5);
}
