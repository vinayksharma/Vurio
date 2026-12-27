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
