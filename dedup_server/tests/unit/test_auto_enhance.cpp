// AUTO-1: what Auto plans for a picture, checked on pictures built to have
// one known fault each.

#include "adjustments/auto_enhance.hpp"
#include "adjustments/chain_engine.hpp"
#include "adjustments/tool_registry.hpp"
#include <gtest/gtest.h>
#include <opencv2/imgproc.hpp>
#include <random>

using namespace MediaDedup::Adjustments;

namespace
{
    // A picture of soft grey shapes spanning [lo, hi], with mild texture,
    // each channel multiplied by its gain (a cast).
    cv::Mat scene(double lo, double hi, double gain_b = 1, double gain_g = 1, double gain_r = 1, double colour = 0)
    {
        cv::Mat img(240, 320, CV_8UC3);
        std::mt19937 rng(7);
        std::uniform_real_distribution<double> jitter(-0.01, 0.01);
        for (int y = 0; y < img.rows; ++y)
            for (int x = 0; x < img.cols; ++x)
            {
                // A ramp across, broken into bands down the picture.
                double t = (static_cast<double>(x) / (img.cols - 1) + static_cast<double>((y / 40) % 3) / 3.0) / 1.67;
                double v = lo + (hi - lo) * std::clamp(t, 0.0, 1.0) + jitter(rng);
                // `colour`: how far the bands lean to their own hue.
                double b = v * (1 - colour * ((y / 40) % 2 ? 0.8 : 0.0));
                double r = v * (1 - colour * ((y / 40) % 2 ? 0.0 : 0.8));
                auto to8 = [](double c) { return cv::saturate_cast<uchar>(std::clamp(c, 0.0, 1.0) * 255.0); };
                img.at<cv::Vec3b>(y, x) = {to8(b * gain_b), to8(v * gain_g), to8(r * gain_r)};
            }
        return img;
    }

    const nlohmann::json *nodeOf(const nlohmann::json &chain, const std::string &tool)
    {
        for (const auto &n : chain)
            if (n.value("tool", "") == tool)
                return &n;
        return nullptr;
    }

    // The picture after the planned chain (denoise and sharpen left out:
    // they do not move what these tests measure).
    cv::Mat rendered(const cv::Mat &picture, const nlohmann::json &chain)
    {
        // Tools are applied one by one here, on the encoded values they take.
        Frame frame = ChainEngine::fromBgr8(picture, Frame::Domain::Encoded);
        for (const auto &n : chain)
        {
            const std::string id = n.value("tool", "");
            if (id == "denoise" || id == "sharpen")
                continue;
            const AdjustmentTool *tool = ToolRegistry::instance().find(id);
            EXPECT_NE(tool, nullptr) << id;
            std::string error;
            auto state = tool->parse(n["params"], error);
            EXPECT_TRUE(state) << id << ": " << error;
            RenderContext ctx;
            ctx.pixel_scale = frame.pixelScale();
            tool->apply(*state, frame, ctx);
        }
        return ChainEngine::toBgr8(frame);
    }

    double meanLuma(const cv::Mat &bgr8)
    {
        cv::Mat grey;
        cv::cvtColor(bgr8, grey, cv::COLOR_BGR2GRAY);
        return cv::mean(grey)[0] / 255.0;
    }
}

TEST(AutoEnhanceTest, EveryPlannedNodeIsOneTheToolAccepts)
{
    for (const cv::Mat &picture : {scene(0.05, 0.4), scene(0.3, 0.7, 1.4, 1.0, 0.7), scene(0.0, 1.0, 1, 1, 1, 0.5)})
    {
        nlohmann::json chain = AutoEnhance::plan(picture, 0.6);
        ASSERT_FALSE(chain.empty());
        for (const auto &n : chain)
        {
            const AdjustmentTool *tool = ToolRegistry::instance().find(n.value("tool", ""));
            ASSERT_NE(tool, nullptr) << n.dump();
            std::string error;
            auto state = tool->parse(n["params"], error);
            ASSERT_TRUE(state) << n.dump() << ": " << error;
            EXPECT_FALSE(tool->isIdentity(*state)) << "a step that does nothing is left out: " << n.dump();
        }
    }
}

TEST(AutoEnhanceTest, ADarkFlatPictureGetsItsRangeAndMidtonesBack)
{
    cv::Mat picture = scene(0.05, 0.4);
    nlohmann::json chain = AutoEnhance::plan(picture, -1);
    const nlohmann::json *levels = nodeOf(chain, "levels");
    ASSERT_NE(levels, nullptr) << chain.dump();
    EXPECT_LT((*levels)["params"]["in_white"].get<double>(), 0.95);
    cv::Mat after = rendered(picture, chain);
    EXPECT_GT(meanLuma(after), meanLuma(picture) + 0.15);
    double lo, hi;
    cv::Mat grey;
    cv::cvtColor(after, grey, cv::COLOR_BGR2GRAY);
    cv::minMaxLoc(grey, &lo, &hi);
    EXPECT_GT(hi, 240) << "the brightest part reaches white";
}

TEST(AutoEnhanceTest, ACastOnGreysIsMostlyRemoved)
{
    // Blue up, red down: a cold cast on a picture of greys.
    cv::Mat picture = scene(0.2, 0.8, 1.15, 1.0, 0.87);
    nlohmann::json chain = AutoEnhance::plan(picture, -1);
    ASSERT_NE(nodeOf(chain, "white_balance"), nullptr) << chain.dump();
    auto ratio = [](const cv::Mat &m) { cv::Scalar s = cv::mean(m); return s[2] / s[0]; }; // R / B
    const double before = ratio(picture), after = ratio(rendered(picture, chain));
    EXPECT_LT(before, 0.8);
    EXPECT_GT(after, 0.93) << "red and blue are close to level again";
    EXPECT_LT(after, 1.05) << "and not pushed past neutral";
}

TEST(AutoEnhanceTest, AColouredPictureWithoutGreysIsBarelyRebalanced)
{
    // Strongly warm everywhere, nothing near neutral: a sunset, not a cast
    // to remove. Only a small part of it may go.
    cv::Mat picture = scene(0.2, 0.8, 0.45, 0.8, 1.0);
    nlohmann::json chain = AutoEnhance::plan(picture, -1);
    if (const nlohmann::json *wb = nodeOf(chain, "white_balance"))
        EXPECT_LE(std::abs((*wb)["params"]["temperature"].get<double>()), 0.26) /* 0.12 when the gains were on encoded values */ << wb->dump();
}

TEST(AutoEnhanceTest, AGoodPictureIsLeftAloneApartFromALightSharpen)
{
    cv::Mat picture = scene(0.0, 1.0, 1, 1, 1, 0.5);
    nlohmann::json chain = AutoEnhance::plan(picture, 0.1);
    EXPECT_EQ(nodeOf(chain, "white_balance"), nullptr) << chain.dump();
    EXPECT_EQ(nodeOf(chain, "bright_contrast"), nullptr) << chain.dump();
    EXPECT_EQ(nodeOf(chain, "denoise"), nullptr);
    EXPECT_NE(nodeOf(chain, "sharpen"), nullptr);
    EXPECT_NEAR(meanLuma(rendered(picture, chain)), meanLuma(picture), 0.06);
}

TEST(AutoEnhanceTest, NoiseIsTakenOutFirstAndAVeryNoisyPictureIsNotSharpened)
{
    cv::Mat picture = scene(0.1, 0.9);
    nlohmann::json noisy = AutoEnhance::plan(picture, 0.6);
    ASSERT_FALSE(noisy.empty());
    EXPECT_EQ(noisy.front().value("tool", ""), "denoise");
    const nlohmann::json *sharpen = nodeOf(noisy, "sharpen");
    ASSERT_NE(sharpen, nullptr);
    EXPECT_LT((*sharpen)["params"]["amount"].get<double>(), 0.3);

    nlohmann::json very = AutoEnhance::plan(picture, 0.9);
    EXPECT_NE(nodeOf(very, "denoise"), nullptr);
    EXPECT_EQ(nodeOf(very, "sharpen"), nullptr);
    EXPECT_GT((*nodeOf(very, "denoise"))["params"]["luminance"].get<double>(),
              (*nodeOf(noisy, "denoise"))["params"]["luminance"].get<double>());
}

TEST(AutoEnhanceTest, GrainThatBrighteningWouldBringUpIsRemoved)
{
    // Mild noise: left alone on a well-exposed picture, removed (and the
    // sharpen held back) on one that has to be stretched a lot.
    EXPECT_EQ(nodeOf(AutoEnhance::plan(scene(0.0, 1.0), 0.3), "denoise"), nullptr);
    nlohmann::json dark = AutoEnhance::plan(scene(0.02, 0.35), 0.3);
    ASSERT_FALSE(dark.empty());
    EXPECT_EQ(dark.front().value("tool", ""), "denoise") << dark.dump();
    const nlohmann::json *sharpen = nodeOf(dark, "sharpen");
    if (sharpen)
        EXPECT_LT((*sharpen)["params"]["amount"].get<double>(), 0.3);
}

TEST(AutoEnhanceTest, DarkColoursKeepTheirWeakChannel)
{
    // A dark, strongly coloured picture: the black point may not push more
    // than a few percent of any channel to zero.
    // The second one is flat as well, which asks for contrast: that may not
    // crush them either.
    for (const cv::Mat &picture : {scene(0.12, 0.7, 1, 1, 1, 0.9), scene(0.2, 0.42, 1, 1, 1, 0.9)})
    {
        cv::Mat after = rendered(picture, AutoEnhance::plan(picture, -1));
        std::vector<cv::Mat> channels;
        cv::split(after, channels);
        for (const cv::Mat &c : channels)
            EXPECT_LT(cv::countNonZero(c == 0), 0.04 * static_cast<double>(c.total()));
    }
}

TEST(AutoEnhanceTest, ABlackAndWhitePictureGetsNoColour)
{
    nlohmann::json chain = AutoEnhance::plan(scene(0.1, 0.9), -1);
    EXPECT_EQ(nodeOf(chain, "saturation"), nullptr) << chain.dump();
    EXPECT_EQ(nodeOf(chain, "white_balance"), nullptr) << chain.dump();
}

TEST(AutoEnhanceTest, PaleColourIsLifted)
{
    cv::Mat picture = scene(0.1, 0.9, 1, 1, 1, 0.12);
    nlohmann::json chain = AutoEnhance::plan(picture, -1);
    const nlohmann::json *sat = nodeOf(chain, "saturation");
    ASSERT_NE(sat, nullptr) << chain.dump();
    EXPECT_GT((*sat)["params"]["amount"].get<double>(), 0.0);
}

TEST(AutoEnhanceTest, ItsOwnNodesAreKnownByTheirGroup)
{
    EXPECT_TRUE(AutoEnhance::isAutoNode({{"tool", "levels"}, {"group", {{"id", "auto-ab12cd34"}, {"name", "Auto"}}}}));
    EXPECT_FALSE(AutoEnhance::isAutoNode({{"tool", "levels"}, {"group", {{"id", "ab12cd34"}, {"name", "Auto"}}}}));
    EXPECT_FALSE(AutoEnhance::isAutoNode({{"tool", "levels"}}));
}

TEST(AutoEnhanceTest, AnEmptyPicturePlansNothing)
{
    EXPECT_TRUE(AutoEnhance::plan(cv::Mat(), 0.5).empty());
}
