// AUTO-1: what Auto plans for a picture, checked on pictures built to have
// one known fault each.

#include "adjustments/auto_enhance.hpp"
#include "adjustments/adjustment_document.hpp"
#include "adjustments/chain_engine.hpp"
#include "adjustments/drivers.hpp"
#include "adjustments/render_plan.hpp"
#include "adjustments/tool_registry.hpp"
#include <cstdlib>
#include <fstream>
#include <functional>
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
    // Blue up, red down: a cold cast on a picture of greys with a few
    // coloured things in it (without them it would be a toned
    // black-and-white picture, which is left alone).
    cv::Mat picture = scene(0.2, 0.8);
    cv::rectangle(picture, cv::Rect(20, 20, 50, 30), cv::Scalar(40, 60, 200), cv::FILLED);
    cv::rectangle(picture, cv::Rect(200, 150, 60, 40), cv::Scalar(60, 170, 70), cv::FILLED);
    cv::rectangle(picture, cv::Rect(120, 90, 40, 40), cv::Scalar(190, 120, 50), cv::FILLED);
    cv::multiply(picture, cv::Scalar(1.15, 1.0, 0.87), picture);
    const cv::Rect greys(0, 130, 190, 110);
    nlohmann::json chain = AutoEnhance::plan(picture, -1);
    ASSERT_NE(nodeOf(chain, "white_balance"), nullptr) << chain.dump();
    auto ratio = [&](const cv::Mat &m) { cv::Scalar s = cv::mean(m(greys)); return s[2] / s[0]; }; // R / B
    const double before = ratio(picture), after = ratio(rendered(picture, chain));
    EXPECT_LT(before, 0.8);
    EXPECT_GT(after, 0.93) << "red and blue are close to level again";
    EXPECT_LT(after, 1.05) << "and not pushed past neutral";
}

TEST(AutoEnhanceTest, ATonedBlackAndWhitePictureKeepsItsTone)
{
    // Sepia: one warm hue all over. Neither a cast nor weak colour.
    cv::Mat picture = scene(0.1, 0.9, 0.75, 0.92, 1.0);
    nlohmann::json chain = AutoEnhance::plan(picture, -1);
    EXPECT_EQ(nodeOf(chain, "white_balance"), nullptr) << chain.dump();
    EXPECT_EQ(nodeOf(chain, "saturation"), nullptr) << chain.dump();
}

TEST(AutoEnhanceTest, GreenThingsAreNotTakenForGreenLight)
{
    // Found on the owner's photographs: a lawn is dull green, and the
    // first version read it as grey under green light and turned it brown.
    // Grass in two tones, a grey rock and a little sky.
    cv::Mat picture(240, 320, CV_8UC3);
    std::mt19937 rng(11);
    std::uniform_int_distribution<int> jitter(-12, 12);
    for (int y = 0; y < picture.rows; ++y)
        for (int x = 0; x < picture.cols; ++x)
        {
            const int j = jitter(rng);
            cv::Vec3b v = y < 40 ? cv::Vec3b(215, 200, 190)                                  // sky
                                 : (x > 250 && y > 180 ? cv::Vec3b(128, 130, 132)           // rock
                                                       : ((x / 40 + y / 40) % 2 ? cv::Vec3b(70, 125, 100) : cv::Vec3b(50, 95, 80)));
            for (int k = 0; k < 3; ++k)
                v[k] = cv::saturate_cast<uchar>(v[k] + j);
            picture.at<cv::Vec3b>(y, x) = v;
        }
    nlohmann::json chain = AutoEnhance::plan(picture, -1);
    if (const nlohmann::json *wb = nodeOf(chain, "white_balance"))
        EXPECT_LE((*wb)["params"]["tint"].get<double>(), 0.0) << "no magenta is added: " << wb->dump();
    const cv::Rect grass(60, 80, 150, 80);
    const cv::Scalar before = cv::mean(picture(grass)), after = cv::mean(rendered(picture, chain)(grass));
    EXPECT_GT(after[1], after[2]) << "the grass is still green";
    EXPECT_GT(after[1], after[0]);
    EXPECT_NEAR((after[1] - after[2]) / after[1], (before[1] - before[2]) / before[1], 0.08);
}

TEST(AutoEnhanceTest, ABlackFrameIsLeftAlone)
{
    // A lens cap: a little sensor noise and nothing else.
    cv::Mat picture(240, 320, CV_8UC3);
    cv::randu(picture, cv::Scalar::all(0), cv::Scalar::all(9));
    EXPECT_TRUE(AutoEnhance::plan(picture, 0.9).empty());
}

TEST(AutoEnhanceTest, ABlackBorderDoesNotPassForShadow)
{
    // The same well-exposed picture, alone and as the top third of a
    // frame that is otherwise pure black (an unfilled panorama, a scan's
    // border): the midtone is not lifted to make up for the black.
    cv::Mat picture = scene(0.0, 1.0, 1, 1, 1, 0.5);
    cv::Mat framed(picture.rows * 3, picture.cols, CV_8UC3, cv::Scalar::all(0));
    picture.copyTo(framed(cv::Rect(0, 0, picture.cols, picture.rows)));
    const nlohmann::json planned_alone = AutoEnhance::plan(picture, -1);
    const nlohmann::json *alone = nodeOf(planned_alone, "levels");
    nlohmann::json planned = AutoEnhance::plan(framed, -1);
    const nlohmann::json *with_border = nodeOf(planned, "levels");
    const double gamma_alone = alone ? (*alone)["params"]["gamma"].get<double>() : 1.0;
    const double gamma_border = with_border ? (*with_border)["params"]["gamma"].get<double>() : 1.0;
    EXPECT_NEAR(gamma_border, gamma_alone, 0.05) << planned.dump();
}

TEST(AutoEnhanceTest, AnOrdinaryPictureKeepsItsBrightness)
{
    // Hazy (nothing darker than 0.12) but neither dark nor bright: the
    // haze is cut and the middle of the picture stays where it was. The
    // first version darkened every such picture.
    cv::Mat picture = scene(0.12, 0.95, 1, 1, 1, 0.4);
    nlohmann::json chain = AutoEnhance::plan(picture, -1);
    const nlohmann::json *levels = nodeOf(chain, "levels");
    ASSERT_NE(levels, nullptr) << chain.dump();
    EXPECT_GT((*levels)["params"]["in_black"].get<double>(), 0.03);
    cv::Mat grey_before, grey_after;
    cv::cvtColor(picture, grey_before, cv::COLOR_BGR2GRAY);
    cv::cvtColor(rendered(picture, chain), grey_after, cv::COLOR_BGR2GRAY);
    auto median = [](const cv::Mat &g) {
        std::vector<uchar> v(g.begin<uchar>(), g.end<uchar>());
        std::nth_element(v.begin(), v.begin() + v.size() / 2, v.end());
        return v[v.size() / 2] / 255.0;
    };
    EXPECT_NEAR(median(grey_after), median(grey_before), 0.04);
}

TEST(AutoEnhanceTest, ABrightAiryPictureIsNotPulledToMidGrey)
{
    // Sky, snow, fog: bright is what the picture is.
    cv::Mat picture = scene(0.45, 0.95, 1, 1, 1, 0.3);
    cv::Mat after = rendered(picture, AutoEnhance::plan(picture, -1));
    EXPECT_GT(meanLuma(after), meanLuma(picture) - 0.08);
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
    // (Pale: under the least coloured tenth of real photographs.)
    cv::Mat picture = scene(0.1, 0.9, 1, 1, 1, 0.07);
    nlohmann::json chain = AutoEnhance::plan(picture, -1);
    const nlohmann::json *sat = nodeOf(chain, "saturation");
    ASSERT_NE(sat, nullptr) << chain.dump();
    EXPECT_GT((*sat)["params"]["amount"].get<double>(), 0.0);
}

TEST(AutoEnhanceTest, WhatTheChainSetsOnPurposeIsNotCorrected)
{
    // A dark, flat, noisy picture with a cast: Auto has something to say
    // about everything. Each kind the chain already set is left alone,
    // and only that kind.
    cv::Mat picture = scene(0.05, 0.4);
    cv::rectangle(picture, cv::Rect(20, 20, 50, 30), cv::Scalar(20, 30, 90), cv::FILLED);
    cv::rectangle(picture, cv::Rect(200, 150, 60, 40), cv::Scalar(25, 80, 30), cv::FILLED);
    cv::multiply(picture, cv::Scalar(1.15, 1.0, 0.87), picture);
    const nlohmann::json all = AutoEnhance::plan(picture, 0.3);
    for (const char *tool : {"denoise", "white_balance", "levels", "sharpen"})
        ASSERT_NE(nodeOf(all, tool), nullptr) << tool << " " << all.dump();

    AutoEnhance::Already colour;
    colour.colour = true;
    const nlohmann::json no_colour = AutoEnhance::plan(picture, 0.3, colour);
    EXPECT_EQ(nodeOf(no_colour, "white_balance"), nullptr);
    EXPECT_NE(nodeOf(no_colour, "levels"), nullptr);

    AutoEnhance::Already tone;
    tone.tone = true;
    const nlohmann::json no_tone = AutoEnhance::plan(picture, 0.3, tone);
    EXPECT_EQ(nodeOf(no_tone, "levels"), nullptr);
    EXPECT_EQ(nodeOf(no_tone, "bright_contrast"), nullptr);
    EXPECT_NE(nodeOf(no_tone, "white_balance"), nullptr);

    AutoEnhance::Already detail;
    detail.noise = detail.sharpness = true;
    const nlohmann::json no_detail = AutoEnhance::plan(picture, 0.3, detail);
    EXPECT_EQ(nodeOf(no_detail, "denoise"), nullptr);
    EXPECT_EQ(nodeOf(no_detail, "sharpen"), nullptr);
    EXPECT_NE(nodeOf(no_detail, "levels"), nullptr);

    AutoEnhance::Already everything;
    everything.colour = everything.tone = everything.saturation = everything.noise = everything.sharpness = true;
    EXPECT_TRUE(AutoEnhance::plan(picture, 0.3, everything).empty());
}

TEST(AutoEnhanceTest, WhatAChainSetsIsReadFromItsTopLevelSteps)
{
    const nlohmann::json chain = nlohmann::json::parse(R"([
        {"tool": "crop", "params": {}},
        {"tool": "white_balance", "params": {"temperature": 0.2}},
        {"tool": "curves", "params": {}, "enabled": false},
        {"tool": "split", "lanes": [{"steps": [{"tool": "exposure", "params": {"ev": 1}}]}]},
        {"tool": "grain", "params": {"amount": 0.2}}
    ])");
    const AutoEnhance::Already set = AutoEnhance::alreadySetBy(chain);
    EXPECT_TRUE(set.colour);
    EXPECT_FALSE(set.tone) << "a step that is switched off, and one inside a lane, do not count";
    EXPECT_FALSE(set.saturation);
    EXPECT_TRUE(set.noise) << "grain is there on purpose";
    EXPECT_TRUE(set.sharpness) << "and is not sharpened";
    EXPECT_FALSE(AutoEnhance::alreadySetBy(nlohmann::json::parse(R"([{"tool": "denoise", "params": {}}])")).sharpness);
    const AutoEnhance::Already none = AutoEnhance::alreadySetBy(nlohmann::json::array());
    EXPECT_FALSE(none.colour || none.tone || none.saturation || none.noise || none.sharpness);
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

// ---- AUTO-1 on real photographs ---------------------------------------
//
// Not a test of right and wrong: a report for tuning the thresholds. It
// runs only when VURIO_AUTO_CORPUS names a folder of small pictures (the
// photographs as Auto would see them, 512 on the long side) and writes,
// into VURIO_AUTO_REPORT (a folder), one line per picture with what was
// measured before and after and what was planned, and the picture after.
// A file `noise.tsv` in the corpus folder (name, tab, noise 0..1) gives
// each picture's noise signal; without it the noise is unknown.
//
//   VURIO_AUTO_CORPUS=/tmp/before VURIO_AUTO_REPORT=/tmp/after \
//     build/bin/all_unit_tests --gtest_filter='AutoEnhanceCorpus.*'
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <opencv2/imgcodecs.hpp>

namespace
{
    struct Measured
    {
        double p_low, median, p_high, mean, spread, saturation, crushed, clipped, red_blue;
    };
    Measured measure(const cv::Mat &bgr8)
    {
        cv::Mat f;
        bgr8.convertTo(f, CV_32FC3, 1.0 / 255.0);
        std::vector<cv::Mat> c;
        cv::split(f, c);
        cv::Mat luma = 0.0722f * c[0] + 0.7152f * c[1] + 0.2126f * c[2], high, low, sat;
        cv::max(c[0], c[1], high);
        cv::max(high, c[2], high);
        cv::min(c[0], c[1], low);
        cv::min(low, c[2], low);
        cv::divide(high - low, cv::max(high, 1e-3f), sat);
        std::vector<float> v(luma.begin<float>(), luma.end<float>());
        std::sort(v.begin(), v.end());
        auto at = [&](double q) { return static_cast<double>(v[static_cast<size_t>(q * (v.size() - 1))]); };
        cv::Scalar mean, deviation;
        cv::meanStdDev(luma, mean, deviation);
        const double total = static_cast<double>(luma.total());
        const cv::Scalar channels = cv::mean(f);
        return {at(0.005), at(0.5), at(0.995), mean[0], deviation[0], cv::mean(sat, (luma > 0.1f) & (luma < 0.9f))[0],
                cv::countNonZero(low <= 0.004f) / total, cv::countNonZero(high >= 0.996f) / total,
                channels[2] / std::max(channels[0], 1e-4)};
    }
}

TEST(AutoEnhanceCorpus, Report)
{
    const char *corpus = std::getenv("VURIO_AUTO_CORPUS");
    const char *report = std::getenv("VURIO_AUTO_REPORT");
    if (!corpus || !report)
        GTEST_SKIP() << "set VURIO_AUTO_CORPUS and VURIO_AUTO_REPORT to run";
    namespace fs = std::filesystem;
    fs::create_directories(report);
    std::map<std::string, double> noise;
    {
        std::ifstream in(fs::path(corpus) / "noise.tsv");
        std::string line;
        while (std::getline(in, line))
        {
            const size_t tab = line.rfind('\t');
            if (tab != std::string::npos)
                noise[line.substr(0, tab)] = std::atof(line.c_str() + tab + 1);
        }
    }
    std::vector<fs::path> files;
    for (const auto &e : fs::directory_iterator(corpus))
        if (e.path().extension() == ".jpg" || e.path().extension() == ".png")
            files.push_back(e.path());
    std::sort(files.begin(), files.end());
    std::ofstream out(fs::path(report) / "report.tsv");
    out << "name\tnoise\ttools\ttemperature\ttint\tin_black\tin_white\tgamma\tcontrast\tsaturation\tdenoise\tsharpen"
        << "\tb_low\tb_median\tb_high\tb_mean\tb_spread\tb_sat\tb_crushed\tb_clipped\tb_rb"
        << "\ta_low\ta_median\ta_high\ta_mean\ta_spread\ta_sat\ta_crushed\ta_clipped\ta_rb\n";
    for (const fs::path &file : files)
    {
        cv::Mat picture = cv::imread(file.string(), cv::IMREAD_COLOR);
        if (picture.empty())
            continue;
        const std::string name = file.filename().string();
        const double n = noise.count(name) ? noise[name] : -1.0;
        const nlohmann::json chain = AutoEnhance::plan(picture, n);
        const cv::Mat after = rendered(picture, chain);
        cv::imwrite((fs::path(report) / name).string(), after, {cv::IMWRITE_JPEG_QUALITY, 92});
        auto value = [&](const char *tool, const char *param) -> std::string {
            const nlohmann::json *node = nodeOf(chain, tool);
            if (!node)
                return "";
            return std::to_string((*node)["params"].value(param, 0.0)).substr(0, 6);
        };
        std::string tools;
        for (const auto &node : chain)
            tools += (tools.empty() ? "" : ",") + node.value("tool", "");
        out << name << '\t' << n << '\t' << tools << '\t' << value("white_balance", "temperature") << '\t'
            << value("white_balance", "tint") << '\t' << value("levels", "in_black") << '\t' << value("levels", "in_white")
            << '\t' << value("levels", "gamma") << '\t' << value("bright_contrast", "contrast") << '\t'
            << value("saturation", "amount") << '\t' << value("denoise", "luminance") << '\t' << value("sharpen", "amount");
        for (const Measured &m : {measure(picture), measure(after)})
            out << '\t' << m.p_low << '\t' << m.median << '\t' << m.p_high << '\t' << m.mean << '\t' << m.spread << '\t'
                << m.saturation << '\t' << m.crushed << '\t' << m.clipped << '\t' << m.red_blue;
        out << '\n';
    }
    SUCCEED();
}

// ---- AUTO-2: an Auto that looks at the photograph --------------------------

namespace
{
    // A landscape: a sky over the top `horizon` of the picture and textured
    // ground under it, each with its own brightness; the horizon turned by
    // `tilt` degrees clockwise about the middle. `sky` gets the sky's coverage.
    // (A tilted camera tilts the ground's pattern with the horizon;
    // `ground_tilts` false leaves the pattern level under a sloping skyline.)
    cv::Mat landscape(double sky_light, double ground_light, cv::Mat &sky, double tilt = 0, double lift = 0, double horizon = 0.45,
                      bool ground_tilts = true)
    {
        const int w = 480, h = 360;
        cv::Mat img(h, w, CV_8UC3);
        sky = cv::Mat(h, w, CV_32FC1);
        std::mt19937 rng(11);
        std::uniform_real_distribution<double> jitter(-0.03, 0.03);
        const double slope = std::tan(tilt * CV_PI / 180.0);
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x)
            {
                const double edge = h * horizon + (x - w / 2.0) * slope;
                const bool above = y < edge;
                const double turn = ground_tilts ? tilt * CV_PI / 180.0 : 0.0;
                const int gx = static_cast<int>(std::floor((x * std::cos(turn) + y * std::sin(turn)) / 12.0 + 100));
                const int gy = static_cast<int>(std::floor((-x * std::sin(turn) + y * std::cos(turn)) / 12.0 + 100));
                sky.at<float>(y, x) = above ? 1.0f : 0.0f;
                double v = above ? sky_light + 0.02 * std::sin(x / 40.0)
                                 : ground_light * (0.12 + 0.88 * ((gx + gy) % 2)) + jitter(rng);
                v = lift + (1.0 - lift) * std::clamp(v, 0.0, 1.0);
                auto to8 = [](double c) { return cv::saturate_cast<uchar>(std::clamp(c, 0.0, 1.0) * 255.0); };
                // A blue sky and a green-brown ground: not a grey picture.
                img.at<cv::Vec3b>(y, x) = above ? cv::Vec3b{to8(v), to8(v * 0.93), to8(v * 0.86)}
                                                : cv::Vec3b{to8(v * 0.7), to8(v), to8(v * 0.85)};
            }
        return img;
    }

    const nlohmann::json *laneOf(const nlohmann::json &chain, const std::string &source)
    {
        if (const nlohmann::json *split = nodeOf(chain, "split"))
            for (const auto &lane : (*split)["lanes"])
                if (lane["mask"]["components"][0].value("source", "") == source)
                    return &lane;
        return nullptr;
    }

    bool compiles(const nlohmann::json &chain, std::string &error)
    {
        nlohmann::json doc = {{"format", "vurio-adjustments"}, {"version", 2}, {"chain", chain}};
        AdjustmentDocument parsed;
        RenderPlan plan;
        return AdjustmentDocument::parse(doc.dump(), parsed, error) && parsed.compile(ToolRegistry::instance(), plan, error);
    }
}

TEST(AutoPaletteTest, ABrightSkyGetsALaneOfItsOwnAndTheReasonIsSaid)
{
    AutoEnhance::Regions regions;
    const cv::Mat picture = landscape(0.93, 0.35, regions.sky);
    AutoEnhance::Insight insight;
    const nlohmann::json chain = AutoEnhance::planFor(picture, -1, regions, {}, &insight);
    const nlohmann::json *lane = laneOf(chain, "sky");
    ASSERT_NE(lane, nullptr) << chain.dump();
    EXPECT_FALSE(lane->value("note", std::string()).empty());
    ASSERT_FALSE((*lane)["steps"].empty());
    for (const auto &step : (*lane)["steps"])
    {
        const std::string tool = step.value("tool", "");
        EXPECT_TRUE(tool == "exposure" || tool == "local_tone") << tool;
        if (tool == "exposure")
            EXPECT_LT(step["params"]["ev"].get<double>(), 0);
    }
    EXPECT_EQ(laneOf(chain, "subject"), nullptr);
    bool said = false;
    for (const auto &line : insight.saw)
        said = said || line.rfind("Sky ", 0) == 0;
    EXPECT_TRUE(said) << "what Auto saw names the sky";
    std::string error;
    EXPECT_TRUE(compiles(chain, error)) << error;
}

TEST(AutoPaletteTest, AnOrdinarySkyAndAPictureWithoutRegionsGetNoLane)
{
    AutoEnhance::Regions regions;
    const cv::Mat picture = landscape(0.6, 0.45, regions.sky);
    EXPECT_EQ(nodeOf(AutoEnhance::planFor(picture, -1, regions, {}), "split"), nullptr);
    cv::Mat unused;
    EXPECT_EQ(nodeOf(AutoEnhance::planFor(landscape(0.93, 0.35, unused), -1, AutoEnhance::Regions(), {}), "split"), nullptr)
        << "no detector, no lane";
}

TEST(AutoPaletteTest, ASubjectDarkerThanItsSurroundingsIsLifted)
{
    cv::Mat picture(360, 480, CV_8UC3, cv::Scalar(170, 175, 180));
    std::mt19937 rng(3);
    std::uniform_int_distribution<int> jitter(-6, 6);
    AutoEnhance::Regions regions;
    regions.subject = cv::Mat::zeros(picture.size(), CV_32FC1);
    const cv::Rect body(170, 90, 140, 220);
    for (int y = 0; y < picture.rows; ++y)
        for (int x = 0; x < picture.cols; ++x)
        {
            const bool in = body.contains(cv::Point(x, y));
            const int v = (in ? 45 + ((x / 10 + y / 10) % 2) * 25 : 170 + ((x / 16 + y / 16) % 2) * 20) + jitter(rng);
            picture.at<cv::Vec3b>(y, x) = {cv::saturate_cast<uchar>(v), cv::saturate_cast<uchar>(v + 4), cv::saturate_cast<uchar>(v + 8)};
            if (in)
                regions.subject.at<float>(y, x) = 1.0f;
        }
    const nlohmann::json chain = AutoEnhance::planFor(picture, -1, regions, {});
    const nlohmann::json *lane = laneOf(chain, "subject");
    ASSERT_NE(lane, nullptr) << chain.dump();
    EXPECT_GT((*lane)["steps"][0]["params"]["ev"].get<double>(), 0);
    // Night: the dark is the picture.
    EXPECT_EQ(laneOf(AutoEnhance::planFor(picture, -1, regions, {"night"}), "subject"), nullptr);
}

TEST(AutoPaletteTest, HazeIsCutOutdoorsAndFogKeepsIts)
{
    AutoEnhance::Regions regions;
    const cv::Mat hazy = landscape(0.75, 0.5, regions.sky, 0, 0.3);
    const nlohmann::json chain = AutoEnhance::planFor(hazy, -1, regions, {});
    const nlohmann::json *dehaze = nodeOf(chain, "dehaze");
    ASSERT_NE(dehaze, nullptr) << chain.dump();
    EXPECT_GT((*dehaze)["params"]["amount"].get<double>(), 0);
    EXPECT_FALSE(dehaze->value("note", std::string()).empty());
    EXPECT_EQ(nodeOf(AutoEnhance::planFor(hazy, -1, regions, {"fog"}), "dehaze"), nullptr);
    EXPECT_EQ(nodeOf(AutoEnhance::planFor(hazy, -1, AutoEnhance::Regions(), {}), "dehaze"), nullptr) << "not known to be outdoors";
    cv::Mat unused;
    regions.sky = cv::Mat();
    const cv::Mat clear = landscape(0.75, 0.5, regions.sky);
    EXPECT_EQ(nodeOf(AutoEnhance::planFor(clear, -1, regions, {}), "dehaze"), nullptr);
}

TEST(AutoPaletteTest, ASunsetKeepsItsWarmth)
{
    // Greys under warm light, with coloured things among them.
    cv::Mat warm = scene(0.2, 0.8);
    cv::rectangle(warm, cv::Rect(20, 20, 50, 30), cv::Scalar(40, 60, 200), cv::FILLED);
    cv::rectangle(warm, cv::Rect(200, 150, 60, 40), cv::Scalar(60, 170, 70), cv::FILLED);
    cv::rectangle(warm, cv::Rect(120, 90, 40, 40), cv::Scalar(190, 120, 50), cv::FILLED);
    cv::multiply(warm, cv::Scalar(0.85, 1.0, 1.15), warm);
    ASSERT_NE(nodeOf(AutoEnhance::planFor(warm, -1, AutoEnhance::Regions(), {}), "white_balance"), nullptr);
    EXPECT_EQ(nodeOf(AutoEnhance::planFor(warm, -1, AutoEnhance::Regions(), {"sunset"}), "white_balance"), nullptr);
    // A room under lamps keeps half of it.
    const nlohmann::json plain = AutoEnhance::planFor(warm, -1, AutoEnhance::Regions(), {});
    const nlohmann::json room = AutoEnhance::planFor(warm, -1, AutoEnhance::Regions(), {"indoor"});
    ASSERT_NE(nodeOf(room, "white_balance"), nullptr) << room.dump();
    EXPECT_NEAR((*nodeOf(room, "white_balance"))["params"]["temperature"].get<double>(),
                (*nodeOf(plain, "white_balance"))["params"]["temperature"].get<double>() / 2, 0.011);
}

TEST(AutoPaletteTest, EveryValueFollowsTheOneAutoParameter)
{
    AutoEnhance::Regions regions;
    nlohmann::json chain = AutoEnhance::planFor(landscape(0.93, 0.3, regions.sky, 0, 0.2), 0.7, regions, {});
    ASSERT_GE(chain.size(), 3u) << chain.dump();
    const nlohmann::json solved = chain;
    AutoEnhance::addParameter(chain);
    for (auto &n : chain)
        n["group"] = {{"id", "auto-test"}, {"name", "Auto"}};
    std::string error;
    ASSERT_TRUE(Drivers::validate(chain, ToolRegistry::instance(), error)) << error;
    ASSERT_TRUE(Drivers::validateParameters(chain, error)) << error;
    const nlohmann::json parameters = Drivers::parameters(chain);
    ASSERT_EQ(parameters.size(), 1u) << parameters.dump();
    EXPECT_EQ(parameters[0].value("id", ""), "auto");
    EXPECT_DOUBLE_EQ(parameters[0].value("max", 0.0), 1.5);
    EXPECT_DOUBLE_EQ(parameters[0].value("value", 0.0), 1.0);
    ASSERT_TRUE(compiles(chain, error)) << error;

    // At 0 every step is at its tool's default: the photograph as it was.
    nlohmann::json none = chain;
    const std::string group = "auto-test";
    ASSERT_TRUE(Drivers::setParameters(none, {{"auto", 0.0}}, ToolRegistry::instance(), &group, error)) << error;
    std::function<void(const nlohmann::json &)> identity = [&](const nlohmann::json &node) {
        if (node.contains("lanes"))
        {
            for (const auto &lane : node["lanes"])
                for (const auto &step : lane["steps"])
                    identity(step);
            return;
        }
        const AdjustmentTool *tool = ToolRegistry::instance().find(node.value("tool", ""));
        ASSERT_NE(tool, nullptr);
        auto state = tool->parse(node["params"], error);
        ASSERT_TRUE(state) << error;
        EXPECT_TRUE(tool->isIdentity(*state)) << node.dump();
    };
    for (const auto &n : none)
        identity(n);

    // At 1 it is what Auto solved; at 1.5 further the same way, within limits.
    nlohmann::json back = none, more = chain;
    ASSERT_TRUE(Drivers::setParameters(back, {{"auto", 1.0}}, ToolRegistry::instance(), &group, error)) << error;
    ASSERT_TRUE(Drivers::setParameters(more, {{"auto", 1.5}}, ToolRegistry::instance(), &group, error)) << error;
    for (size_t i = 0; i < solved.size(); ++i)
    {
        if (solved[i].contains("lanes"))
            continue;
        for (auto it = solved[i]["params"].begin(); it != solved[i]["params"].end(); ++it)
        {
            if (!it.value().is_number() || it.key() == "version")
                continue;
            EXPECT_NEAR(back[i]["params"][it.key()].get<double>(), it.value().get<double>(), 1e-9) << solved[i].dump();
        }
    }
    const nlohmann::json *sharpen = nodeOf(solved, "sharpen"), *sharper = nodeOf(more, "sharpen");
    ASSERT_NE(sharpen, nullptr);
    ASSERT_NE(sharper, nullptr);
    EXPECT_NEAR((*sharper)["params"]["amount"].get<double>(), 1.5 * (*sharpen)["params"]["amount"].get<double>(), 1e-6);
    ASSERT_TRUE(compiles(more, error)) << error;
}

TEST(AutoPaletteTest, ATiltedHorizonIsMeasuredAndALevelOneIsLeft)
{
    cv::Mat sky;
    double sure = 0;
    const cv::Mat level = landscape(0.8, 0.4, sky);
    EXPECT_NEAR(AutoEnhance::tiltOf(level, sky, &sure), 0.0, 0.3);
    for (double tilt : {2.0, -3.0})
    {
        const cv::Mat tilted = landscape(0.8, 0.4, sky, tilt);
        const double angle = AutoEnhance::tiltOf(tilted, sky, &sure);
        EXPECT_GE(sure, 0.5) << tilt;
        // The picture's horizon runs `tilt` clockwise; levelling it turns the other way.
        EXPECT_NEAR(angle, -tilt, 0.4) << tilt;
    }
    // A sloping skyline over level lines (a far shore over the water): not
    // known which is level, so nothing is proposed.
    const cv::Mat shore = landscape(0.8, 0.4, sky, 3.0, 0, 0.45, false);
    AutoEnhance::tiltOf(shore, sky, &sure);
    EXPECT_LT(sure, 0.5);
    sky = cv::Mat();
    landscape(0.8, 0.4, sky);
    // No sky, no horizon.
    EXPECT_EQ(AutoEnhance::tiltOf(level, cv::Mat(), &sure), 0.0);
    EXPECT_EQ(sure, 0.0);
    // A straighten is proposed with what was seen.
    AutoEnhance::Regions regions;
    const cv::Mat tilted = landscape(0.8, 0.4, regions.sky, 2.0);
    AutoEnhance::Insight insight;
    AutoEnhance::planFor(tilted, -1, regions, {}, &insight);
    EXPECT_NEAR(insight.straighten, -2.0, 0.4);
    EXPECT_FALSE(insight.straighten_note.empty());
}

// AUTO-2 §3: a step that does what it was added for but makes something
// else worse is halved, and dropped when the half does too.
TEST(AutoPaletteTest, AStepThatMakesSomethingElseWorseIsDropped)
{
    // `specks`: the 8-bit level of highlights on the subject (0 = none).
    auto scene = [](int specks, AutoEnhance::Regions &regions) {
        cv::Mat picture(360, 480, CV_8UC3);
        std::mt19937 rng(3);
        std::uniform_int_distribution<int> jitter(-6, 6);
        regions.subject = cv::Mat::zeros(picture.size(), CV_32FC1);
        const cv::Rect body(170, 90, 140, 220);
        for (int y = 0; y < picture.rows; ++y)
            for (int x = 0; x < picture.cols; ++x)
            {
                const bool in = body.contains(cv::Point(x, y));
                int v = (in ? 45 + ((x / 10 + y / 10) % 2) * 25 : 170 + ((x / 16 + y / 16) % 2) * 20) + jitter(rng);
                if (in && specks && (x / 10) % 3 == 0 && (y / 10) % 2 == 0)
                    v = specks;
                // (White is already in the picture: the tone step leaves it be.)
                if (x < 60 && y < 40)
                    v = 253;
                picture.at<cv::Vec3b>(y, x) = {cv::saturate_cast<uchar>(v), cv::saturate_cast<uchar>(v), cv::saturate_cast<uchar>(v)};
                if (in)
                    regions.subject.at<float>(y, x) = 1.0f;
            }
        return picture;
    };
    AutoEnhance::Regions regions;
    const nlohmann::json whole = AutoEnhance::planFor(scene(0, regions), -1, regions, {});
    const nlohmann::json *lane = laneOf(whole, "subject");
    ASSERT_NE(lane, nullptr) << whole.dump();
    EXPECT_GT((*lane)["steps"][0]["params"]["ev"].get<double>(), 0);
    // Highlights the lift leaves under white: it stays.
    EXPECT_NE(laneOf(AutoEnhance::planFor(scene(200, regions), -1, regions, {}), "subject"), nullptr);
    // Highlights the lift would clip. Half the lift would spare them, but
    // moves the subject too little to count as lifting it: no lane.
    const nlohmann::json chain = AutoEnhance::planFor(scene(243, regions), -1, regions, {});
    EXPECT_EQ(laneOf(chain, "subject"), nullptr) << "lifting it would clip its highlights: " << chain.dump();
}

// AUTO-2 §2: the rows of the palette not covered above, firing and not.
TEST(AutoPaletteTest, DeepShadowsAreOpenedAndDarkSkinIsLifted)
{
    // The foot of the picture down in the dark under a well exposed rest.
    cv::Mat contrasty(360, 480, CV_8UC3);
    std::mt19937 rng(5);
    std::uniform_int_distribution<int> jitter(-8, 8);
    for (int y = 0; y < contrasty.rows; ++y)
        for (int x = 0; x < contrasty.cols; ++x)
        {
            const int v = (y < 260 ? 120 + ((x / 12 + y / 12) % 2) * 120 : 12 + ((x / 12 + y / 12) % 2) * 10) + jitter(rng);
            contrasty.at<cv::Vec3b>(y, x) = {cv::saturate_cast<uchar>(v), cv::saturate_cast<uchar>(v + 3), cv::saturate_cast<uchar>(v + 6)};
        }
    const nlohmann::json opened = AutoEnhance::planFor(contrasty, -1, AutoEnhance::Regions(), {});
    const nlohmann::json *tone = nodeOf(opened, "local_tone");
    ASSERT_NE(tone, nullptr) << opened.dump();
    EXPECT_GT((*tone)["params"]["shadows"].get<double>(), 0);
    EXPECT_FALSE(tone->value("note", std::string()).empty());
    EXPECT_EQ(nodeOf(AutoEnhance::planFor(contrasty, -1, AutoEnhance::Regions(), {"night"}), "local_tone"), nullptr)
        << "at night the dark is the picture";

    // A face in shade in front of a bright wall.
    auto portrait = [&](int skin_level, AutoEnhance::Regions &regions) {
        cv::Mat picture(360, 480, CV_8UC3);
        regions.people = cv::Mat::zeros(picture.size(), CV_32FC1);
        for (int y = 0; y < picture.rows; ++y)
            for (int x = 0; x < picture.cols; ++x)
            {
                const double dx = (x - 240) / 90.0, dy = (y - 180) / 120.0;
                const bool in = dx * dx + dy * dy < 1.0;
                const int j = jitter(rng);
                if (in)
                {
                    // Skin: red over green over blue.
                    picture.at<cv::Vec3b>(y, x) = {cv::saturate_cast<uchar>(skin_level * 0.55 + j), cv::saturate_cast<uchar>(skin_level * 0.75 + j),
                                                   cv::saturate_cast<uchar>(skin_level + j)};
                    regions.people.at<float>(y, x) = 1.0f;
                }
                else
                {
                    const int v = 150 + ((x / 16 + y / 16) % 2) * 60 + j;
                    picture.at<cv::Vec3b>(y, x) = {cv::saturate_cast<uchar>(v), cv::saturate_cast<uchar>(v), cv::saturate_cast<uchar>(v)};
                }
            }
        return picture;
    };
    AutoEnhance::Regions dark_regions, lit_regions;
    const cv::Mat dark = portrait(70, dark_regions), lit = portrait(190, lit_regions);
    AutoEnhance::Insight insight;
    const nlohmann::json lifted = AutoEnhance::planFor(dark, -1, dark_regions, {}, &insight);
    const nlohmann::json *lane = laneOf(lifted, "skin");
    ASSERT_NE(lane, nullptr) << lifted.dump();
    EXPECT_GT((*lane)["steps"][0]["params"]["ev"].get<double>(), 0);
    bool said = false;
    for (const auto &line : insight.saw)
        said = said || line.rfind("Skin ", 0) == 0;
    EXPECT_TRUE(said);
    EXPECT_EQ(laneOf(AutoEnhance::planFor(lit, -1, lit_regions, {}), "skin"), nullptr);
    EXPECT_EQ(laneOf(AutoEnhance::planFor(dark, -1, AutoEnhance::Regions(), {}), "skin"), nullptr) << "no people found: no skin";
}

// AUTO-2 §1: the readings alone are the ones the plan was made from, and a
// lane follows the one Auto parameter with its strength.
TEST(AutoPaletteTest, TheReadingsCanBeTakenWithoutAPlan)
{
    AutoEnhance::Regions regions;
    const cv::Mat picture = landscape(0.93, 0.35, regions.sky);
    AutoEnhance::Insight planned, alone;
    nlohmann::json chain = AutoEnhance::planFor(picture, -1, regions, {"snow"}, &planned);
    AutoEnhance::diagnose(picture, -1, regions, {"snow"}, alone);
    EXPECT_EQ(alone.readings, planned.readings);
    EXPECT_EQ(alone.saw, planned.saw);
    std::map<std::string, double> by_id(alone.readings.begin(), alone.readings.end());
    for (const char *id : {"range", "haze", "sky.share", "sky.brightness", "sky.clipped", "ground.brightness"})
        EXPECT_TRUE(by_id.count(id)) << id;
    EXPECT_GT(by_id["sky.brightness"], by_id["ground.brightness"] + 0.3);
    EXPECT_FALSE(by_id.count("subject.brightness"));
    // No sky found: haze is not judged.
    AutoEnhance::Insight skyless;
    AutoEnhance::diagnose(picture, -1, AutoEnhance::Regions(), {}, skyless);
    for (const auto &reading : skyless.readings)
        EXPECT_NE(reading.first, "haze");

    chain = AutoEnhance::planFor(picture, -1, regions, {});
    AutoEnhance::addParameter(chain);
    const nlohmann::json *lane = laneOf(chain, "sky");
    ASSERT_NE(lane, nullptr);
    ASSERT_TRUE(lane->contains("drivers") && (*lane)["drivers"].contains("strength")) << lane->dump();
    std::string error;
    ASSERT_TRUE(Drivers::validate(chain, ToolRegistry::instance(), error)) << error;
    nlohmann::json none = chain;
    ASSERT_TRUE(Drivers::setParameters(none, {{AutoEnhance::kParameter, 0.0}}, ToolRegistry::instance(), nullptr, error)) << error;
    EXPECT_NEAR((*laneOf(none, "sky"))["merge"]["strength"].get<double>(), 0.0, 1e-9);
    nlohmann::json more = chain;
    ASSERT_TRUE(Drivers::setParameters(more, {{AutoEnhance::kParameter, 1.5}}, ToolRegistry::instance(), nullptr, error)) << error;
    EXPECT_NEAR((*laneOf(more, "sky"))["merge"]["strength"].get<double>(), 1.0, 1e-9);
}

// AUTO-2 §5: a lens or straighten step Auto wrote is Auto's until the user
// changes it.
TEST(AutoPaletteTest, AutosOwnGeometryIsKnownUntilItIsChanged)
{
    nlohmann::json rotate = {{"tool", "rotate"},
                             {"params", {{"angle", 1.4}, {"version", 1}}},
                             {AutoEnhance::kGeometryMark, {{"params", {{"angle", 1.4}}}}}};
    EXPECT_TRUE(AutoEnhance::isAutoGeometry(rotate));
    rotate["params"]["angle"] = 2.0;
    EXPECT_FALSE(AutoEnhance::isAutoGeometry(rotate)) << "the user's now";
    EXPECT_FALSE(AutoEnhance::isAutoGeometry({{"tool", "rotate"}, {"params", {{"angle", 1.4}}}}));
    nlohmann::json lens = {{"tool", "lens"},
                           {"params", {{"profile", "A lens"}, {"distortion", 0.02}}},
                           {AutoEnhance::kGeometryMark, {{"params", {{"profile", "A lens"}, {"distortion", 0.02}}}}}};
    EXPECT_TRUE(AutoEnhance::isAutoGeometry(lens));
    lens["params"]["profile"] = "Another";
    EXPECT_FALSE(AutoEnhance::isAutoGeometry(lens));
}

// ---------------------------------------------------------------------------
// AUTO-2: the published vectors (spec/pipeline/v1/auto_conformance.json).
// Each is a small picture, the regions and scene kinds it is given, the
// readings Auto must take of it and the steps it must plan.
// ---------------------------------------------------------------------------
#ifdef VURIO_SPEC_DIR
namespace
{
    using json = nlohmann::json;
    const int kVectorWidth = 64, kVectorHeight = 48;
    const double kReadingTolerance = 0.01, kValueTolerance = 0.02;
    std::string autoVectorsPath() { return std::string(VURIO_SPEC_DIR) + "/pipeline/v1/auto_conformance.json"; }

    // A picture from a rule, with no randomness: 8-bit R, G, B.
    using Pixel = std::function<cv::Vec3d(int x, int y)>; // r, g, b in 0..1
    json pictureOf(const Pixel &pixel)
    {
        json values = json::array();
        for (int y = 0; y < kVectorHeight; ++y)
            for (int x = 0; x < kVectorWidth; ++x)
            {
                const cv::Vec3d c = pixel(x, y);
                for (int k = 0; k < 3; ++k)
                    values.push_back(static_cast<int>(std::lround(std::clamp(c[k], 0.0, 1.0) * 255.0)));
            }
        return values;
    }
    // A texture without randomness: a checker of `cell` pixels (0 or 1) and a small ripple.
    double checker(int x, int y, int cell) { return ((x / cell + y / cell) % 2) ? 1.0 : 0.0; }
    double ripple(int x, int y) { return (((x * 7 + y * 13) % 5) - 2) / 255.0 * 3.0; }

    cv::Mat inputOf(const json &vector)
    {
        const int w = vector.value("width", 0), h = vector.value("height", 0);
        cv::Mat img(h, w, CV_8UC3);
        const json &values = vector["input"];
        size_t i = 0;
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x, i += 3)
                img.at<cv::Vec3b>(y, x) = {static_cast<uchar>(values[i + 2].get<int>()), static_cast<uchar>(values[i + 1].get<int>()),
                                           static_cast<uchar>(values[i].get<int>())};
        return img;
    }
    // A region is the union of rectangles [x, y, width, height], coverage 1 inside.
    cv::Mat regionOf(const json &vector, const char *name)
    {
        if (!vector.contains("regions") || !vector["regions"].contains(name))
            return cv::Mat();
        cv::Mat cover = cv::Mat::zeros(vector.value("height", 0), vector.value("width", 0), CV_32FC1);
        for (const json &r : vector["regions"][name])
            cover(cv::Rect(r[0].get<int>(), r[1].get<int>(), r[2].get<int>(), r[3].get<int>())).setTo(1.0f);
        return cover;
    }
    // What Auto plans, without the words: tool, params, and a split's lanes
    // by the source of their mask.
    json bare(const json &chain)
    {
        json out = json::array();
        for (const json &node : chain)
        {
            if (node.contains("lanes"))
            {
                json lanes = json::array();
                for (const json &lane : node["lanes"])
                    lanes.push_back({{"source", lane["mask"]["components"][0].value("source", "")}, {"steps", bare(lane["steps"])}});
                out.push_back({{"tool", "split"}, {"lanes", lanes}});
                continue;
            }
            json params = node.value("params", json::object());
            params.erase("version");
            out.push_back({{"tool", node.value("tool", "")}, {"params", params}});
        }
        return out;
    }
    void run(const json &vector, json &readings, json &plan)
    {
        AutoEnhance::Regions regions;
        regions.sky = regionOf(vector, "sky");
        regions.people = regionOf(vector, "people");
        regions.subject = regionOf(vector, "subject");
        AutoEnhance::Kinds kinds;
        for (const json &k : vector.value("kinds", json::array()))
            kinds.insert(k.get<std::string>());
        AutoEnhance::Insight insight;
        plan = bare(AutoEnhance::planFor(inputOf(vector), vector.value("noise", -1.0), regions, kinds, &insight));
        readings = json::object();
        for (const auto &[id, value] : insight.readings)
            readings[id] = std::round(value * 1e4) / 1e4;
    }
    // Same shape, same words, numbers within `tolerance`.
    bool near(const json &a, const json &b, double tolerance, std::string &where, const std::string &at = "")
    {
        if (a.is_number() && b.is_number())
        {
            if (std::abs(a.get<double>() - b.get<double>()) <= tolerance)
                return true;
            where = at + ": " + a.dump() + " against " + b.dump();
            return false;
        }
        if (a.type() != b.type() || a.size() != b.size())
        {
            where = at + ": " + a.dump() + " against " + b.dump();
            return false;
        }
        if (a.is_object())
        {
            for (auto it = a.begin(); it != a.end(); ++it)
                if (!b.contains(it.key()) || !near(*it, b[it.key()], tolerance, where, at + "." + it.key()))
                {
                    if (where.empty())
                        where = at + "." + it.key() + " is missing";
                    return false;
                }
            return true;
        }
        if (a.is_array())
        {
            for (size_t i = 0; i < a.size(); ++i)
                if (!near(a[i], b[i], tolerance, where, at + "[" + std::to_string(i) + "]"))
                    return false;
            return true;
        }
        if (a != b)
            where = at + ": " + a.dump() + " against " + b.dump();
        return a == b;
    }

    json buildAutoVectors()
    {
        json vectors = json::array();
        auto add = [&](const std::string &name, const std::string &about, const Pixel &pixel, json regions = json::object(),
                       json kinds = json::array(), double noise = -1.0) {
            json v = {{"name", name}, {"about", about}, {"width", kVectorWidth}, {"height", kVectorHeight}, {"input", pictureOf(pixel)}};
            if (!regions.empty())
                v["regions"] = regions;
            if (!kinds.empty())
                v["kinds"] = kinds;
            if (noise >= 0)
                v["noise"] = noise;
            json readings, plan;
            run(v, readings, plan);
            v["readings"] = readings;
            v["plan"] = plan;
            vectors.push_back(v);
        };
        const int W = kVectorWidth, H = kVectorHeight;
        auto grey = [](double v) { return cv::Vec3d(v, v, v); };
        // Greys from black to white with coloured patches: nothing to correct but softness.
        const Pixel good = [=](int x, int y) {
            if (y >= 36 && x < 21)
                return cv::Vec3d(0.75, 0.25, 0.2);
            if (y >= 36 && x < 42)
                return cv::Vec3d(0.2, 0.6, 0.25);
            if (y >= 36)
                return cv::Vec3d(0.2, 0.3, 0.75);
            return grey(0.02 + 0.96 * (x / 4) / 15.0 + ripple(x, y));
        };
        add("a good picture", "Tones from black to white, greys with no cast, ordinary colour: a light sharpen and nothing else.", good);
        add("a black frame", "Nothing lit: no readings worth acting on and no plan.", [=](int, int) { return grey(0.0); });
        add("dark and flat", "The tones sit between 0.08 and 0.3: Levels sets the ends and lifts the middle.",
            [=](int x, int y) { return grey(0.08 + 0.22 * (x / 4) / 15.0 + ripple(x, y) * 0.3); });
        // The same greys under amber light.
        const Pixel warm = [=](int x, int y) {
            const cv::Vec3d c = good(x, y);
            return cv::Vec3d(c[0] * 1.12, c[1], c[2] * 0.84);
        };
        add("a cast on the greys", "Amber light on grey things: White balance takes most of it out.", warm);
        add("a cast, at sunset", "The same picture known to be a sunset: the warmth stays.", warm, json::object(), {"sunset"});
        add("a cast, indoors", "The same picture known to be a room under lamps: half the warmth stays.", warm, json::object(), {"indoor"});
        add("a cast, at night", "The same picture known to be a night scene: its lights keep their colour.", warm, json::object(), {"night"});
        add("a noisy picture", "The good picture with the noise signal at 0.7: Denoise goes first and the sharpen is lighter.", good,
            json::object(), json::array(), 0.7);
        // A sky over textured ground.
        auto land = [=](double sky_light, double ground_light, double lift) {
            return Pixel([=](int x, int y) {
                if (y < 21)
                {
                    const double v = lift + (1 - lift) * (sky_light + 0.01 * ((x / 8) % 2));
                    return cv::Vec3d(v * 0.86, v * 0.93, v);
                }
                const double v = lift + (1 - lift) * std::clamp(ground_light * (0.12 + 0.88 * checker(x, y, 3)) + ripple(x, y), 0.0, 1.0);
                return cv::Vec3d(v * 0.85, v, v * 0.7);
            });
        };
        const json sky = {{"sky", json::array({json::array({0, 0, W, 21})})}};
        add("a bright sky", "A sky far brighter than the ground under it: a sky lane brings it down.", land(0.93, 0.35, 0.0), sky);
        add("a sky clipped away", "A sky with nothing left in it (white all over): there is nothing to bring back, so no lane.",
            land(1.0, 0.35, 0.0), sky);
        add("an ordinary sky", "A sky no brighter than it should be: no lane.", land(0.6, 0.45, 0.0), sky);
        add("haze", "Everything lifted off black by a veil: Dehaze, in proportion.", land(0.75, 0.5, 0.3), sky);
        add("haze, in fog", "The same picture known to be fog: it keeps its veil.", land(0.75, 0.5, 0.3), sky, {"fog"});
        add("haze, no sky found", "The same picture with no sky detected: not known to be outdoors, no Dehaze and no haze reading.",
            land(0.75, 0.5, 0.3));
        // A dark figure in front of a light wall.
        const cv::Rect body(22, 12, 20, 32);
        const Pixel figure = [=](int x, int y) {
            if (body.contains(cv::Point(x, y)))
                return grey(0.18 + 0.1 * checker(x, y, 2) + ripple(x, y));
            return grey(0.66 + 0.08 * checker(x, y, 4) + ripple(x, y));
        };
        const json subject = {{"subject", json::array({json::array({body.x, body.y, body.width, body.height})})}};
        add("a dark subject", "The subject darker than what is around it: a subject lane lifts it.", figure, subject);
        add("a dark subject, at night", "The same picture known to be a night scene: the dark is the picture.", figure, subject, {"night"});
        add("deep shadows", "A picture that spans black to white with a good part of it in deep shadow: Shadows & Highlights opens the shadows.",
            [=](int x, int y) {
                if (x < 2)
                    return grey(0.016); // (near black is in the picture: Levels leaves the shadows where they are)
                if (y < 22)
                    return grey(0.5 + 0.45 * checker(x, y, 3) + ripple(x, y));
                return grey(0.09 + 0.41 * checker(x, y, 3) + ripple(x, y) * 0.5);
            });
        (void)H;
        return {{"format", "vurio-auto-conformance"},
                {"version", 1},
                {"about", "Vectors of Auto (auto.md). `input` is a picture of `width` x `height` 8-bit sRGB values, R, G, B, row by row. "
                          "`regions` gives the detected regions (sky, people, subject), each as rectangles [x, y, width, height] with "
                          "coverage 1 inside; `kinds` the scene kinds that hold; `noise` the noise signal (absent: unknown). "
                          "`readings` is what Auto must measure and `plan` the steps it must add, in order: a tool and its params, or "
                          "a split with its lanes by the source of their mask. Numbers agree within the tolerances; the tools, their "
                          "order and the lanes agree exactly."},
                {"reading_tolerance", kReadingTolerance},
                {"value_tolerance", kValueTolerance},
                {"vectors", vectors}};
    }

    std::string writeAutoVectors(const json &file)
    {
        // One vector to a line pair: its picture on one line, the rest readable.
        std::ostringstream out;
        out << "{\n";
        for (const char *key : {"format", "version", "about", "reading_tolerance", "value_tolerance"})
            out << "  \"" << key << "\": " << file[key].dump() << ",\n";
        out << "  \"vectors\": [\n";
        const json &vectors = file["vectors"];
        for (size_t i = 0; i < vectors.size(); ++i)
        {
            out << "    {\n";
            bool first = true;
            for (auto it = vectors[i].begin(); it != vectors[i].end(); ++it)
            {
                out << (first ? "" : ",\n") << "      \"" << it.key() << "\": " << it->dump();
                first = false;
            }
            out << "\n    }" << (i + 1 < vectors.size() ? ",\n" : "\n");
        }
        out << "  ]\n}\n";
        return out.str();
    }
}

TEST(AutoConformance, AutoPlansEveryPublishedVector)
{
    if (std::getenv("VURIO_UPDATE_AUTO_VECTORS"))
        std::ofstream(autoVectorsPath()) << writeAutoVectors(buildAutoVectors());
    std::ifstream in(autoVectorsPath());
    ASSERT_TRUE(in.good()) << autoVectorsPath() << " is missing: run this test once with VURIO_UPDATE_AUTO_VECTORS=1";
    const json file = json::parse(in, nullptr, false);
    ASSERT_TRUE(file.is_object());
    EXPECT_EQ(file.value("format", ""), "vurio-auto-conformance");
    const double reading_tolerance = file.value("reading_tolerance", 0.0), value_tolerance = file.value("value_tolerance", 0.0);
    std::set<std::string> tools, lanes;
    for (const json &v : file["vectors"])
    {
        json readings, plan;
        run(v, readings, plan);
        std::string where;
        EXPECT_TRUE(near(v["readings"], readings, reading_tolerance, where)) << v.value("name", "") << ": readings" << where;
        where.clear();
        EXPECT_TRUE(near(v["plan"], plan, value_tolerance, where)) << v.value("name", "") << ": plan" << where << "\n" << plan.dump();
        for (const json &node : plan)
        {
            tools.insert(node.value("tool", ""));
            if (node.contains("lanes"))
                for (const json &lane : node["lanes"])
                    lanes.insert(lane.value("source", ""));
        }
        // What is planned is a chain the engine takes.
        AutoEnhance::Regions regions;
        regions.sky = regionOf(v, "sky");
        regions.people = regionOf(v, "people");
        regions.subject = regionOf(v, "subject");
        std::string error;
        EXPECT_TRUE(compiles(AutoEnhance::planFor(inputOf(v), v.value("noise", -1.0), regions, {}), error)) << v.value("name", "") << error;
    }
    // Every row of the palette that needs no detector of its own is in a vector.
    for (const char *tool : {"denoise", "white_balance", "dehaze", "levels", "local_tone", "split", "sharpen"})
        EXPECT_TRUE(tools.count(tool)) << tool;
    for (const char *source : {"sky", "subject"})
        EXPECT_TRUE(lanes.count(source)) << source;
}
#endif
