// CHAIN-2 (docs/todo_tool_chain.md §6, §12): the layer and raster tools and
// the blend modes, pinned on probe pixels computed from the formulas in the
// tool headers. Pure engine: no files, no database.

#include <gtest/gtest.h>
#include <cmath>
#include <opencv2/imgproc.hpp>
#include <map>
#include <set>
#include <string>

#include "adjustments/chain_engine.hpp"
#include "adjustments/lut3d.hpp"
#include "adjustments/compiled_ops.hpp"
#include "adjustments/adjustment_document.hpp"
#include "adjustments/blend.hpp"
#include "adjustments/render_plan.hpp"
#include "adjustments/tool_registry.hpp"
#include "adjustments/tool_help.hpp"
#include "adjustments/masks.hpp"
#include "adjustments/scene_signals.hpp"
#include "adjustments/tools/detail_tools.hpp"
#include "adjustments/tools/layer_tools.hpp"
#include "adjustments/tools/look_tools.hpp"
#include "adjustments/tools/tone_tools.hpp"

using namespace MediaDedup::Adjustments;
using nlohmann::json;

namespace
{
    Frame solid(float b, float g, float r, int w = 64, int h = 48)
    {
        Frame f;
        f.pixels = cv::Mat(h, w, CV_32FC3, cv::Scalar(b, g, r));
        return f;
    }

    cv::Vec3f centre(const Frame &f) { return f.pixels.at<cv::Vec3f>(f.height() / 2, f.width() / 2); }

    // The sRGB transfer functions, as the engine has them.
    float enc(double linear) { return static_cast<float>(ChainEngine::encodeValue(linear)); }
    float lin(double encoded) { return static_cast<float>(ChainEngine::linearValue(encoded)); }

    // Apply one tool with the given params to a solid frame; returns the
    // centre pixel. The numbers going in and coming out are in the TOOL'S
    // OWN DOMAIN (PIPE-COMPILE-1 §4): linear light for a tool that lowers
    // to a matrix (exposure, white balance, saturation, hue, monochrome,
    // colour filter, channel mixer), encoded values for every other. With
    // `encoded`, encoded values in and out whatever the tool.
    cv::Vec3f run(const char *tool_id, json params, cv::Vec3f bgr, int w = 64, int h = 48, bool encoded = false)
    {
        const AdjustmentTool *tool = ToolRegistry::instance().find(tool_id);
        EXPECT_NE(tool, nullptr) << tool_id;
        std::string error;
        auto state = tool->parse(params, error);
        EXPECT_NE(state, nullptr) << error;
        Frame f = solid(bgr[0], bgr[1], bgr[2], w, h);
        std::vector<Op> ops;
        if (!encoded && tool->lower(*state, ops) && !ops.empty())
            f.domain = ops[0].domain();
        const Frame::Domain domain = f.domain;
        RenderContext ctx;
        ctx.pixel_scale = f.pixelScale();
        tool->apply(*state, f, ctx);
        ChainEngine::ensure(f, domain);
        return centre(f);
    }
    cv::Vec3f runEncoded(const char *tool_id, json params, cv::Vec3f bgr) { return run(tool_id, params, bgr, 64, 48, true); }

    AdjustmentDocument chainDoc(const json &chain)
    {
        AdjustmentDocument d;
        d.chain = chain;
        d.ensureNodeIds();
        return d;
    }
}

// ------------------------------------------------------------- blend modes

TEST(BlendModeTest, EighteenModesAreServedAndKnown)
{
    EXPECT_EQ(Blend::modes().size(), 18u);
    EXPECT_TRUE(Blend::isMode("add"));
    EXPECT_TRUE(Blend::isMode("linear_add"));
    for (const char *m : {"normal", "multiply", "screen", "overlay", "soft_light", "hard_light", "darken", "lighten",
                          "difference", "exclusion", "color_burn", "color_dodge", "hue", "saturation", "color", "luminosity"})
        EXPECT_TRUE(Blend::isMode(m)) << m;
    EXPECT_FALSE(Blend::isMode("plus"));
    EXPECT_EQ(RenderPlan::blendModes().size(), 18u);
}

TEST(BlendModeTest, SeparableFormulasOnProbeValues)
{
    const cv::Vec3f b(0.25f, 0.25f, 0.25f), t(0.75f, 0.75f, 0.75f);
    auto v = [&](const char *m) { return Blend::blendPixel(m, b, t)[0]; };
    EXPECT_FLOAT_EQ(v("normal"), 0.75f);
    EXPECT_FLOAT_EQ(v("multiply"), 0.1875f);
    EXPECT_FLOAT_EQ(v("screen"), 0.8125f);
    EXPECT_FLOAT_EQ(v("overlay"), 0.375f);     // b <= 0.5: 2·b·t
    EXPECT_FLOAT_EQ(v("hard_light"), 0.625f);  // t > 0.5: 1 − 2(1−t)(1−b)
    EXPECT_FLOAT_EQ(v("soft_light"), 0.375f);  // t > 0.5, D(0.25) = 0.5
    EXPECT_FLOAT_EQ(v("darken"), 0.25f);
    EXPECT_FLOAT_EQ(v("lighten"), 0.75f);
    EXPECT_FLOAT_EQ(v("difference"), 0.5f);
    EXPECT_FLOAT_EQ(v("exclusion"), 0.625f);
    EXPECT_FLOAT_EQ(v("color_burn"), 0.0f);    // 1 − min(1, 0.75/0.75)
    EXPECT_FLOAT_EQ(v("color_dodge"), 1.0f);   // min(1, 0.25/0.25)
}

TEST(BlendModeTest, NonSeparableModesMoveTheRightComponent)
{
    const cv::Vec3f grey(0.5f, 0.5f, 0.5f);
    const cv::Vec3f red(0.1f, 0.1f, 0.9f); // BGR
    auto lum = [](const cv::Vec3f &c) { return 0.3f * c[2] + 0.59f * c[1] + 0.11f * c[0]; };
    cv::Vec3f l = Blend::blendPixel("luminosity", red, grey);
    EXPECT_NEAR(lum(l), 0.5f, 1e-4) << "luminosity takes the top's luma";
    EXPECT_GT(l[2], l[0]) << "and keeps the base's hue";
    cv::Vec3f c = Blend::blendPixel("color", grey, red);
    EXPECT_NEAR(lum(c), lum(grey), 1e-4) << "color keeps the base's luma";
    EXPECT_GT(c[2], c[0]) << "and takes the top's hue";
    cv::Vec3f s = Blend::blendPixel("saturation", red, grey);
    EXPECT_NEAR(s[0], s[1], 1e-4);
    EXPECT_NEAR(s[1], s[2], 1e-4) << "a grey top drains the saturation";
    cv::Vec3f h = Blend::blendPixel("hue", grey, red);
    EXPECT_NEAR(h[0], h[2], 1e-4) << "a grey base has no saturation for the hue to show in";
}

TEST(BlendModeTest, MatApplyMatchesPixelFormula)
{
    Frame base = solid(0.2f, 0.4f, 0.6f);
    Frame top = solid(0.7f, 0.3f, 0.5f);
    for (const auto &mode : Blend::modes())
    {
        cv::Mat out;
        Blend::apply(mode, base.pixels, top.pixels, out);
        cv::Vec3f expected = Blend::blendPixel(mode, cv::Vec3f(0.2f, 0.4f, 0.6f), cv::Vec3f(0.7f, 0.3f, 0.5f));
        cv::Vec3f got = out.at<cv::Vec3f>(10, 10);
        for (int i = 0; i < 3; ++i)
            EXPECT_NEAR(got[i], expected[i], 1e-5) << mode;
    }
}

// ------------------------------------------------------------------- tools

// API-FIX-1: every tool, mask source, parameter, blend mode and signal
// says what it is for. A title and a range are not enough for someone,
// or some agent, writing a recipe from the published schema.
TEST(ToolHelpTest, EverythingPublishedHasItsWords)
{
    std::vector<std::string> missing;
    for (const auto &d : ToolRegistry::instance().descriptors())
    {
        if (ToolHelp::tool(d.id).empty())
            missing.push_back("tool " + d.id);
        for (const auto &p : d.params)
            if (ToolHelp::param(d.id, p.id).empty())
                missing.push_back("tool " + d.id + "." + p.id);
    }
    for (const MaskSource *source : MaskRegistry::instance().sources())
    {
        const ToolDescriptor &d = source->descriptor();
        if (ToolHelp::mask(d.id).empty())
            missing.push_back("mask " + d.id);
        for (const auto &p : d.params)
            if (ToolHelp::maskParam(d.id, p.id).empty())
                missing.push_back("mask " + d.id + "." + p.id);
    }
    for (const std::string &mode : Blend::modes())
        if (ToolHelp::blendMode(mode).empty())
            missing.push_back("blend " + mode);
    for (const SignalSpec &spec : SceneSignals::catalogue())
        if (ToolHelp::signal(spec.id).empty())
            missing.push_back("signal " + spec.id);
    for (const char *field : {"invert", "feather", "op"})
        if (ToolHelp::maskField(field).empty())
            missing.push_back(std::string("mask field ") + field);
    if (ToolHelp::mergeStrength().empty())
        missing.push_back("merge strength");
    std::string all;
    for (const auto &m : missing)
        all += m + "\n";
    EXPECT_TRUE(missing.empty()) << "assets/tool_help.json says nothing about:\n" << all;
}

TEST(LayerToolTest, RegistryServesTheCatalogueWithCategories)
{
    const auto &tools = ToolRegistry::instance().tools();
    ASSERT_EQ(tools.size(), 28u);
    EXPECT_EQ(tools[0]->id(), "rotate");
    EXPECT_EQ(tools[2]->id(), "perspective");
    EXPECT_EQ(tools[3]->id(), "exposure");
    int layers = 0, rasters = 0;
    for (const AdjustmentTool *t : tools)
    {
        const ToolDescriptor &d = t->descriptor();
        EXPECT_FALSE(d.icon.empty()) << d.id;
        EXPECT_FALSE(d.summary.empty()) << d.id;
        if (d.category == ToolCategory::Layer) ++layers;
        if (d.category == ToolCategory::Raster) ++rasters;
        // Defaults are identity (unless the tool declares its defaults
        // active — Monochrome converts as soon as it is added) and
        // round-trip.
        auto def = t->defaultState();
        EXPECT_EQ(t->isIdentity(*def), !d.active_at_defaults) << d.id;
        std::string error;
        auto back = t->parse(t->serialize(*def), error);
        ASSERT_NE(back, nullptr) << d.id << ": " << error;
        EXPECT_EQ(t->isIdentity(*back), !d.active_at_defaults) << d.id;
    }
    EXPECT_EQ(layers, 18); // CATCHUP-7 added the 3D LUT
    EXPECT_EQ(rasters, 6); // sharpen, denoise, clarity, dehaze, local_tone, texture
    // Monochrome is active at its defaults and identity only when switched off.
    const AdjustmentTool *mono = ToolRegistry::instance().find("monochrome");
    ASSERT_NE(mono, nullptr);
    EXPECT_TRUE(mono->descriptor().active_at_defaults);
    std::string err;
    auto off = mono->parse(json{{"version", 1}, {"enabled_mono", false}}, err);
    ASSERT_NE(off, nullptr) << err;
    EXPECT_TRUE(mono->isIdentity(*off));
}

TEST(LayerToolTest, ParamToolRefusesOutOfRangeAndUnknownChoices)
{
    const AdjustmentTool *exposure = ToolRegistry::instance().find("exposure");
    std::string error;
    EXPECT_EQ(exposure->parse(json{{"ev", 9}}, error), nullptr);
    EXPECT_NE(error.find("within"), std::string::npos);
    EXPECT_EQ(exposure->parse(json{{"version", 9}}, error), nullptr);
    const AdjustmentTool *mono = ToolRegistry::instance().find("monochrome");
    EXPECT_EQ(mono->parse(json{{"preset", "sepia"}}, error), nullptr);
    EXPECT_NE(error.find("unknown preset"), std::string::npos);
    EXPECT_EQ(mono->parse(json{{"enabled_mono", 1}}, error), nullptr) << "a bool must be a boolean";
    auto ok = mono->parse(json{{"preset", "red_filter"}, {"enabled_mono", true}}, error);
    ASSERT_NE(ok, nullptr) << error;
    EXPECT_FALSE(mono->isIdentity(*ok));
    EXPECT_EQ(mono->serialize(*ok)["preset"], "red_filter");
    EXPECT_EQ(mono->serialize(*ok)["enabled_mono"], true);
}

TEST(LayerToolTest, PerPixelFormulas)
{
    const cv::Vec3f mid(0.25f, 0.25f, 0.25f);
    EXPECT_NEAR(run("exposure", json{{"ev", 1}}, mid)[0], 0.5f, 1e-5) << "+1 EV doubles";
    EXPECT_NEAR(run("exposure", json{{"ev", 3}}, cv::Vec3f(0.5f, 0.5f, 0.5f))[0], 4.0f, 1e-5)
        << "not clipped: the chain clips once, at its end (PIPE-COMPILE-1)";
    EXPECT_NEAR(run("bright_contrast", json{{"brightness", 0.1}, {"contrast", 0.5}}, mid)[0],
                (0.25f - 0.5f) * 1.5f + 0.5f + 0.1f, 1e-5);
    EXPECT_NEAR(run("gamma", json{{"gamma", 2}}, mid)[0], 0.5f, 1e-5) << "0.25^(1/2)";

    // Saturation −1 is the luma; +1 pushes away from it.
    cv::Vec3f colour(0.2f, 0.4f, 0.8f); // BGR
    float luma = 0.0722f * 0.2f + 0.7152f * 0.4f + 0.2126f * 0.8f;
    cv::Vec3f grey = run("saturation", json{{"amount", -1}}, colour);
    for (int i = 0; i < 3; ++i)
        EXPECT_NEAR(grey[i], luma, 1e-4);
    cv::Vec3f more = run("saturation", json{{"amount", 0.5}}, colour);
    EXPECT_GT(more[2] - more[0], colour[2] - colour[0]);

    // White balance keeps mid-grey's luma.
    cv::Vec3f wb = run("white_balance", json{{"temperature", 0.8}, {"tint", -0.5}}, cv::Vec3f(0.5f, 0.5f, 0.5f));
    EXPECT_NEAR(0.0722f * wb[0] + 0.7152f * wb[1] + 0.2126f * wb[2], 0.5f, 1e-4);
    EXPECT_GT(wb[2], wb[0]) << "warm: red up, blue down";
    // Gains are multiplicative: ±1 temperature is a 16:1 red/blue ratio.
    cv::Vec3f full = run("white_balance", json{{"version", 2}, {"temperature", 1.0}}, cv::Vec3f(0.1f, 0.1f, 0.1f));
    EXPECT_NEAR(full[2] / full[0], 16.0, 1e-3);
    // A stored document is converted wherever the old params sit: the
    // chain, a lane, a history step.
    {
        json node = {{"id", "wbold00001"}, {"tool", "white_balance"}, {"params", {{"version", 1}, {"temperature", 1.0}, {"tint", 0.0}}}};
        json text = {{"format", "vurio.adjustments"}, {"version", 2}, {"chain", json::array({node})},
                     {"history", {{"index", 0}, {"steps", json::array({{{"label", "x"}, {"at", ""}, {"chain", json::array({node})}}})}}}};
        text["format"] = AdjustmentDocument::kFormat;
        AdjustmentDocument doc;
        std::string error;
        ASSERT_TRUE(AdjustmentDocument::parse(text.dump(), doc, error)) << error;
        EXPECT_TRUE(doc.params_upgraded);
        EXPECT_EQ(doc.chain[0]["params"]["version"], 2);
        // 1.3 : 0.7 red to blue is 2^(4t).
        EXPECT_NEAR(doc.chain[0]["params"]["temperature"].get<double>(), std::log2(1.3 / 0.7) / 4.0, 1e-9);
        EXPECT_EQ(doc.history["steps"][0]["chain"][0]["params"]["version"], 2);
        AdjustmentDocument again;
        ASSERT_TRUE(AdjustmentDocument::parse(doc.serialize(), again, error)) << error;
        EXPECT_FALSE(again.params_upgraded);
    }
    // Params of version 1 (linear gains 1±0.3t, 1−0.2·tint) are converted
    // to the pair that renders the same.
    {
        const AdjustmentTool *tool = ToolRegistry::instance().find("white_balance");
        json old = {{"version", 1}, {"temperature", 0.8}, {"tint", -0.5}};
        ASSERT_TRUE(tool->upgradeParams(old));
        EXPECT_EQ(old["version"], 2);
        EXPECT_FALSE(tool->upgradeParams(old)) << "already current";
        cv::Vec3f same = run("white_balance", old, cv::Vec3f(0.5f, 0.5f, 0.5f));
        const double sum = 0.0722 * 0.76 + 0.7152 * 1.1 + 0.2126 * 1.24;
        EXPECT_NEAR(same[0], 0.5 * 0.76 / sum, 1e-4);
        EXPECT_NEAR(same[1], 0.5 * 1.1 / sum, 1e-4);
        EXPECT_NEAR(same[2], 0.5 * 1.24 / sum, 1e-4);
    }

    // The eyedropper: the picked params neutralise the picked colour.
    {
        const AdjustmentTool *tool = ToolRegistry::instance().find("white_balance");
        ASSERT_NE(tool, nullptr);
        EXPECT_FALSE(tool->descriptor().pick_hint.empty());
        std::vector<std::pair<std::string, double>> values;
        std::string note, error;
        // A warm, slightly green cast on a grey card (r, g, b).
        ASSERT_TRUE(tool->pick({0.55, 0.52, 0.42}, values, note, error)) << error;
        EXPECT_TRUE(note.empty());
        json params = json{{"version", 2}};
        for (const auto &v : values)
            params[v.first] = v.second;
        EXPECT_LT(params["temperature"].get<double>(), 0) << "a warm cast is cooled";
        cv::Vec3f fixed = runEncoded("white_balance", params, cv::Vec3f(0.42f, 0.52f, 0.55f));
        EXPECT_NEAR(fixed[0], fixed[2], 0.01) << "blue = red (to the 0.01 slider step)";
        EXPECT_NEAR(fixed[1], (fixed[0] + fixed[2]) / 2, 0.01) << "green = their mean";

        // Tungsten on a daylight balance (16:1 red to blue, in light) is
        // within reach. The pick is given the encoded colour.
        const float tr = enc(0.48), tg = enc(0.12), tb = enc(0.03);
        ASSERT_TRUE(tool->pick({tr, tg, tb}, values, note, error)) << error;
        EXPECT_TRUE(note.empty());
        params = json{{"version", 2}};
        for (const auto &v : values)
            params[v.first] = v.second;
        fixed = runEncoded("white_balance", params, cv::Vec3f(tb, tg, tr));
        EXPECT_NEAR(fixed[0], fixed[2], 0.01);
        EXPECT_NEAR(fixed[1], fixed[2], 0.01);

        // Beyond the sliders: corrected as far as they go, and said so.
        ASSERT_TRUE(tool->pick({0.9, 0.3, 0.01}, values, note, error)) << error;
        EXPECT_FALSE(note.empty());
        for (const auto &v : values)
            EXPECT_LE(std::fabs(v.second), 1.0) << v.first;

        // Nothing to read from black or from a clipped patch.
        EXPECT_FALSE(tool->pick({0.02, 0.01, 0.0}, values, note, error));
        // One empty channel is a deep cast, not black: still corrected.
        ASSERT_TRUE(tool->pick({0.45, 0.12, 0.0}, values, note, error)) << error;
        EXPECT_FALSE(note.empty());
        EXPECT_DOUBLE_EQ(values[0].second, -1.0);
        EXPECT_FALSE(tool->pick({0.99, 0.9, 0.9}, values, note, error));
        // A tool without an eyedropper refuses.
        EXPECT_FALSE(ToolRegistry::instance().find("exposure")->pick({0.5, 0.5, 0.5}, values, note, error));
    }

    // Hue 180° turns red toward cyan.
    cv::Vec3f shifted = run("hue", json{{"degrees", 180}}, cv::Vec3f(0.0f, 0.0f, 1.0f));
    EXPECT_GT(shifted[0] + shifted[1], shifted[2]);

    // Neutral monochrome is the luma on every channel; a tint colours it.
    cv::Vec3f mono = run("monochrome", json{{"preset", "neutral"}}, colour);
    for (int i = 0; i < 3; ++i)
        EXPECT_NEAR(mono[i], luma, 1e-4);
    cv::Vec3f tinted = run("monochrome", json{{"preset", "neutral"}, {"tint_amount", 1}, {"tint_hue", 40}}, colour);
    EXPECT_GT(tinted[2], tinted[0]) << "a 40° tint is warm";
    cv::Vec3f red_filter = run("monochrome", json{{"preset", "red_filter"}}, cv::Vec3f(0.0f, 0.0f, 1.0f));
    EXPECT_NEAR(red_filter[1], 0.7f, 1e-4) << "red filter weights red 0.7";
    // Custom weights act on the picture (normalised to sum 1).
    cv::Vec3f custom = run("monochrome", json{{"preset", "custom"}, {"red", 0.5}, {"green", 0.0}, {"blue", 1.0}}, cv::Vec3f(1.0f, 0.0f, 0.0f));
    EXPECT_NEAR(custom[1], 2.0f / 3.0f, 1e-4) << "blue weighs 1.0 of 1.5";
    // Every named filter publishes its weights as a preset, and editing a
    // weight selects "custom" — the client keeps the sliders live with these.
    for (const auto &p : ToolRegistry::instance().find("monochrome")->descriptor().params)
    {
        if (p.id != "preset")
            continue;
        EXPECT_EQ(p.custom_option, "custom");
        EXPECT_EQ(p.presets.size(), p.options.size() - 1);
        for (const auto &preset : p.presets)
            EXPECT_EQ(preset.second.size(), 3u) << preset.first;
    }

    // Colour filter at density 0 is identity; at density 1 it is the luma-preserving tint.
    cv::Vec3f none = run("color_filter", json{{"density", 0}, {"hue", 200}}, colour);
    for (int i = 0; i < 3; ++i)
        EXPECT_NEAR(none[i], colour[i], 1e-5);
    cv::Vec3f cool = run("color_filter", json{{"density", 1}, {"hue", 220}, {"saturation", 0.8}}, cv::Vec3f(0.5f, 0.5f, 0.5f));
    EXPECT_GT(cool[0], cool[2]) << "a 220° filter is blue";
}

TEST(LayerToolTest, VignetteDarkensTheCornerNotTheCentre)
{
    const AdjustmentTool *tool = ToolRegistry::instance().find("vignette");
    std::string error;
    auto state = tool->parse(json{{"amount", 0.8}, {"midpoint", 0.3}, {"feather", 0.4}}, error);
    ASSERT_NE(state, nullptr) << error;
    Frame f = solid(0.8f, 0.8f, 0.8f, 200, 150);
    RenderContext ctx;
    tool->apply(*state, f, ctx);
    EXPECT_NEAR(f.pixels.at<cv::Vec3f>(75, 100)[0], 0.8f, 1e-3) << "centre untouched";
    EXPECT_LT(f.pixels.at<cv::Vec3f>(0, 0)[0], 0.4f) << "corner darkened";
    EXPECT_FLOAT_EQ(VignetteTool::falloff(0, 0, 200, 150, 0.5, 0, 0.5), 0.0f);
    EXPECT_FLOAT_EQ(VignetteTool::falloff(1, 1, 200, 150, 0.3, 0, 0.1), 1.0f);
    // Negative amount brightens (clamped at 1).
    auto bright = tool->parse(json{{"amount", -0.5}}, error);
    Frame g = solid(0.5f, 0.5f, 0.5f, 200, 150);
    tool->apply(*bright, g, ctx);
    EXPECT_GT(g.pixels.at<cv::Vec3f>(0, 0)[0], 0.5f);
}

TEST(LayerToolTest, SharpenAndDenoiseLeaveAFlatFrameAlone)
{
    cv::Vec3f flat = run("sharpen", json{{"amount", 1.5}, {"radius", 0.01}}, cv::Vec3f(0.3f, 0.5f, 0.7f), 300, 200);
    EXPECT_NEAR(flat[1], 0.5f, 1e-3);
    cv::Vec3f dn = run("denoise", json{{"luminance", 0.5}, {"color", 0.5}}, cv::Vec3f(0.3f, 0.5f, 0.7f), 120, 90);
    EXPECT_NEAR(dn[1], 0.5f, 2.0f / 255);

    // An edge gets steeper under sharpening.
    const AdjustmentTool *tool = ToolRegistry::instance().find("sharpen");
    std::string error;
    auto state = tool->parse(json{{"amount", 1.0}, {"radius", 0.01}}, error);
    Frame f = solid(0.2f, 0.2f, 0.2f, 200, 100);
    f.pixels(cv::Rect(100, 0, 100, 100)).setTo(cv::Scalar(0.8f, 0.8f, 0.8f));
    RenderContext ctx;
    ctx.pixel_scale = f.pixelScale();
    tool->apply(*state, f, ctx);
    EXPECT_LT(f.pixels.at<cv::Vec3f>(50, 98)[0], 0.2f) << "dark side of the edge overshoots down";
    EXPECT_GT(f.pixels.at<cv::Vec3f>(50, 102)[0], 0.8f) << "bright side overshoots up";
    EXPECT_NEAR(f.pixels.at<cv::Vec3f>(50, 10)[0], 0.2f, 1e-3) << "far from the edge nothing changes";
}

// Denoise with "detail": a noisy picture, flat on the left and a fine
// texture on the right. Both halves lose their colour noise; the flat half
// is smoothed, the textured half keeps its texture.
TEST(LayerToolTest, DenoiseKeepsTextureAndSmoothsWhatIsFlat)
{
    const int w = 240, h = 160;
    cv::Mat clean(h, w, CV_32FC3);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x)
        {
            // Right half: stripes three pixels wide, a strong texture.
            const float v = x < w / 2 ? 0.5f : (((x / 3 + y / 3) % 2) ? 0.62f : 0.38f);
            clean.at<cv::Vec3f>(y, x) = {v, v, v};
        }
    cv::Mat noise(h, w, CV_32FC3);
    cv::RNG rng(5);
    rng.fill(noise, cv::RNG::NORMAL, 0.0, 0.03);
    Frame noisy;
    noisy.domain = Frame::Domain::Encoded;
    noisy.pixels = cv::min(cv::max(clean + noise, 0.0f), 1.0f);

    const AdjustmentTool *tool = ToolRegistry::instance().find("denoise");
    ASSERT_NE(tool, nullptr);
    auto apply = [&](const json &params) {
        std::string error;
        auto state = tool->parse(params, error);
        EXPECT_TRUE(state) << error;
        Frame f;
        f.domain = noisy.domain;
        f.pixels = noisy.pixels.clone();
        RenderContext ctx;
        ctx.pixel_scale = f.pixelScale();
        tool->apply(*state, f, ctx);
        return f.pixels;
    };
    // How far a result is from the clean picture, and how much contrast its
    // texture has, in one half (inset from the seam).
    auto error = [&](const cv::Mat &m, bool right) {
        const cv::Rect half(right ? w / 2 + 12 : 12, 12, w / 2 - 24, h - 24);
        cv::Mat d = m(half) - clean(half);
        return std::sqrt(cv::mean(d.mul(d))[1]);
    };
    auto contrast = [&](const cv::Mat &m) {
        const cv::Rect half(w / 2 + 12, 12, w / 2 - 24, h - 24);
        cv::Scalar mean, dev;
        cv::meanStdDev(m(half), mean, dev);
        return dev[1];
    };
    const cv::Mat plain = apply(json{{"luminance", 0.6}, {"color", 0.5}});
    const cv::Mat kept = apply(json{{"luminance", 0.6}, {"color", 0.5}, {"detail", 1.0}});

    // Flat half: smoothed either way, well under the noise that went in.
    EXPECT_LT(error(kept, false), 0.03 * 0.6);
    EXPECT_NEAR(error(kept, false), error(plain, false), 0.004);
    // Textured half: with detail the stripes stand as they did.
    EXPECT_GT(contrast(kept), contrast(noisy.pixels) * 0.95);
    EXPECT_GE(contrast(kept), contrast(plain));
    // And the colour noise is gone from it: the channels agree again.
    auto colour = [&](const cv::Mat &m) {
        const cv::Rect half(w / 2 + 12, 12, w / 2 - 24, h - 24);
        std::vector<cv::Mat> c;
        cv::split(m(half), c);
        cv::Mat d = c[2] - c[0];
        return std::sqrt(cv::mean(d.mul(d))[0]);
    };
    EXPECT_LT(colour(kept), colour(noisy.pixels) * 0.6);
    // "detail" at 0 is the tool as it was.
    EXPECT_EQ(cv::norm(apply(json{{"luminance", 0.6}, {"color", 0.5}, {"detail", 0.0}}), plain, cv::NORM_INF), 0.0);
}

TEST(LayerToolTest, PlanComposesBlendAndStrengthAndRefusesBlendOnRaster)
{
    // exposure +1 EV at multiply, strength 0.5 on encoded 0.25 grey. The
    // stop is taken on linear light, the blend and its mix on encoded
    // values: derived E(2·L(0.25)), multiplied by 0.25, half of that mixed in.
    AdjustmentDocument d = chainDoc(json::array({
        {{"tool", "exposure"}, {"params", {{"version", 1}, {"ev", 1}}}, {"blend", "multiply"}, {"strength", 0.5}}}));
    RenderPlan plan;
    std::string error;
    ASSERT_TRUE(d.compile(ToolRegistry::instance(), plan, error)) << error;
    ASSERT_TRUE(plan.validate({64, 48}, error)) << error;
    Frame f = solid(0.25f, 0.25f, 0.25f);
    plan.render(f);
    const float derived = enc(2.0 * lin(0.25));
    EXPECT_NEAR(centre(f)[0], 0.25f + (0.25f * derived - 0.25f) * 0.5f, 2e-5);
    EXPECT_NE(plan.revision(), 0);

    AdjustmentDocument raster = chainDoc(json::array({
        {{"tool", "sharpen"}, {"params", {{"version", 1}, {"amount", 1}}}, {"blend", "screen"}}}));
    ASSERT_TRUE(raster.compile(ToolRegistry::instance(), plan, error)) << error;
    EXPECT_FALSE(plan.validate({64, 48}, error));
    EXPECT_NE(error.find("no blend mode"), std::string::npos);

    AdjustmentDocument bad = chainDoc(json::array({
        {{"tool", "exposure"}, {"params", {{"version", 1}, {"ev", 1}}}, {"blend", "plus"}}}));
    ASSERT_TRUE(bad.compile(ToolRegistry::instance(), plan, error)) << error;
    EXPECT_FALSE(plan.validate({64, 48}, error));
    EXPECT_NE(error.find("unknown blend"), std::string::npos);

    // The geometry pairing rule still applies with layers in between.
    AdjustmentDocument mixed = chainDoc(json::array({
        {{"tool", "rotate"}, {"params", {{"version", 1}, {"quarter_turns", 1}}}},
        {{"tool", "exposure"}, {"params", {{"version", 1}, {"ev", 0.5}}}},
        {{"tool", "crop"}, {"params", {{"version", 1}, {"left", 0.1}, {"top", 0.1}, {"width", 0.5}, {"height", 0.5}}}}}));
    ASSERT_TRUE(mixed.compile(ToolRegistry::instance(), plan, error)) << error;
    EXPECT_TRUE(plan.validate({1000, 800}, error)) << error;
    EXPECT_EQ(plan.displayDims(1000, 800).width, 400);
}

// ------------------------------------------------------------ CHAIN-7a tools

TEST(LayerToolTest, LevelsMapsTheInputRangeAndRefusesCrossedPoints)
{
    // in_black 0.2, in_white 0.8: 0.2 → 0, 0.8 → 1, 0.5 → 0.5; gamma 2 lifts the midtone to sqrt.
    cv::Vec3f lo = run("levels", json{{"in_black", 0.2}, {"in_white", 0.8}}, cv::Vec3f(0.2f, 0.5f, 0.8f));
    EXPECT_NEAR(lo[0], 0.0f, 1e-3);
    EXPECT_NEAR(lo[1], 0.5f, 1e-3);
    EXPECT_NEAR(lo[2], 1.0f, 1e-3);
    cv::Vec3f g = run("levels", json{{"gamma", 2.0}}, cv::Vec3f(0.25f, 0.25f, 0.25f));
    EXPECT_NEAR(g[0], 0.5f, 1e-3);
    cv::Vec3f out = run("levels", json{{"out_black", 0.1}, {"out_white", 0.6}}, cv::Vec3f(0.0f, 0.5f, 1.0f));
    EXPECT_NEAR(out[0], 0.1f, 1e-3);
    EXPECT_NEAR(out[1], 0.35f, 1e-3);
    EXPECT_NEAR(out[2], 0.6f, 1e-3);
    EXPECT_NEAR(LevelsTool::map(0.5, 0, 1, 1, 0, 1), 0.5, 1e-9);

    const AdjustmentTool *tool = ToolRegistry::instance().find("levels");
    std::string error;
    auto crossed = tool->parse(json{{"in_black", 0.7}, {"in_white", 0.7}}, error);
    ASSERT_NE(crossed, nullptr) << error;
    EXPECT_FALSE(tool->validate(*crossed, Size{100, 100}, error));
    EXPECT_NE(error.find("in_black"), std::string::npos);
}

TEST(LayerToolTest, CurvesAreMonotoneCubicsThroughTheirPointsPerChannel)
{
    const AdjustmentTool *tool = ToolRegistry::instance().find("curves");
    ASSERT_NE(tool, nullptr);
    const ToolDescriptor &d = tool->descriptor();
    ASSERT_EQ(d.params.size(), 4u);
    for (const auto &p : d.params)
    {
        EXPECT_EQ(p.kind, ParamSpec::Kind::Curve) << p.id;
        EXPECT_EQ(p.default_json, "[[0.0,0.0],[1.0,1.0]]") << p.id;
        EXPECT_FALSE(p.group.empty()) << p.id;
    }
    // Identity curves change nothing; a sagging master curve darkens the midtone to its control point.
    cv::Vec3f same = run("curves", json{{"rgb", json::array({{0, 0}, {1, 1}})}}, cv::Vec3f(0.3f, 0.5f, 0.7f));
    EXPECT_NEAR(same[1], 0.5f, 1e-3);
    cv::Vec3f sag = run("curves", json{{"rgb", json::array({{0, 0}, {0.5, 0.25}, {1, 1}})}}, cv::Vec3f(0.5f, 0.5f, 0.5f));
    EXPECT_NEAR(sag[0], 0.25f, 2e-3);
    // The red curve touches only red (BGR order: index 2).
    cv::Vec3f red = run("curves", json{{"red", json::array({{0, 0}, {0.5, 0.75}, {1, 1}})}}, cv::Vec3f(0.5f, 0.5f, 0.5f));
    EXPECT_NEAR(red[0], 0.5f, 1e-3);
    EXPECT_NEAR(red[1], 0.5f, 1e-3);
    EXPECT_NEAR(red[2], 0.75f, 2e-3);
    // Channel after master: master lifts 0.5 → 0.75, then red maps 0.75 → 0.5 at that point.
    cv::Vec3f both = run("curves", json{{"rgb", json::array({{0, 0}, {0.5, 0.75}, {1, 1}})},
                                        {"red", json::array({{0, 0}, {0.75, 0.5}, {1, 1}})}}, cv::Vec3f(0.5f, 0.5f, 0.5f));
    EXPECT_NEAR(both[1], 0.75f, 2e-3);
    EXPECT_NEAR(both[2], 0.5f, 2e-3);

    // Monotone: a steep step never overshoots its neighbours; end values hold outside the points.
    CurvePoints c = CurvePoints::fromJson(json::array({{0.2, 0.1}, {0.4, 0.1}, {0.5, 0.9}, {0.8, 0.9}}));
    EXPECT_NEAR(c.evaluate(0.0), 0.1, 1e-9);
    EXPECT_NEAR(c.evaluate(1.0), 0.9, 1e-9);
    for (double x = 0.2; x <= 0.8; x += 0.01)
    {
        double y = c.evaluate(x);
        EXPECT_GE(y, 0.1 - 1e-9) << x;
        EXPECT_LE(y, 0.9 + 1e-9) << x;
    }
    EXPECT_TRUE(CurvePoints::fromJson(CurvePoints::identityJson()).isIdentity());
    EXPECT_FALSE(c.isIdentity());

    // Parse refuses unsorted, out-of-range and oversize point lists.
    std::string error;
    EXPECT_EQ(tool->parse(json{{"rgb", json::array({{0.5, 0.5}, {0.2, 0.2}})}}, error), nullptr);
    EXPECT_NE(error.find("increasing"), std::string::npos);
    EXPECT_EQ(tool->parse(json{{"rgb", json::array({{0, 0}, {1, 1.5}})}}, error), nullptr);
    json many = json::array();
    for (int i = 0; i <= 17; ++i)
        many.push_back(json::array({i / 17.0, i / 17.0}));
    EXPECT_EQ(tool->parse(json{{"rgb", many}}, error), nullptr);
    EXPECT_EQ(tool->parse(json{{"rgb", "nope"}}, error), nullptr);
    // Round trip keeps the points and identity detection follows the values.
    auto st = tool->parse(json{{"green", json::array({{0, 0}, {0.3, 0.4}, {1, 1}})}}, error);
    ASSERT_NE(st, nullptr) << error;
    EXPECT_FALSE(tool->isIdentity(*st));
    json back = tool->serialize(*st);
    EXPECT_EQ(back["green"].size(), 3u);
    EXPECT_EQ(back["rgb"], CurvePoints::identityJson());
}

// A pale, noisy blue sky above green trees with a soft edge between them,
// and the sky's bands pulled fully dark: the sky must not turn blotchy and
// the blended edge pixels must not be left behind as a light rim.
TEST(LayerToolTest, HslFarLuminanceMoveLeavesNoRimAndNoBlotches)
{
    const int w = 240, h = 200;
    Frame f;
    f.pixels = cv::Mat(h, w, CV_32FC3);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x)
            f.pixels.at<cv::Vec3f>(y, x) = y < h / 2 ? cv::Vec3f(0.66f, 0.63f, 0.56f) : cv::Vec3f(0.15f, 0.40f, 0.30f);
    cv::GaussianBlur(f.pixels, f.pixels, cv::Size(0, 0), 2.0);
    cv::Mat noise(h, w, CV_32FC3);
    cv::RNG rng(7);
    rng.fill(noise, cv::RNG::NORMAL, 0.0, 0.015);
    f.pixels += noise;
    cv::min(f.pixels, 1.0f, f.pixels);
    cv::max(f.pixels, 0.0f, f.pixels);

    auto luma = [](const cv::Mat &bgr) {
        cv::Mat l;
        cv::transform(bgr, l, cv::Matx13f(0.0722f, 0.7152f, 0.2126f));
        return l;
    };
    const cv::Rect sky(20, 20, w - 40, 50), trees(20, h - 70, w - 40, 50), edge(20, h / 2 - 15, w - 40, 30);
    cv::Scalar mean, before_dev, after_dev;
    cv::meanStdDev(luma(f.pixels)(sky), mean, before_dev);

    const AdjustmentTool *tool = ToolRegistry::instance().find("hsl");
    ASSERT_NE(tool, nullptr);
    std::string error;
    auto state = tool->parse(json{{"aqua_lum", -1.0}, {"blue_lum", -1.0}}, error);
    ASSERT_NE(state, nullptr) << error;
    RenderContext ctx;
    ctx.pixel_scale = f.pixelScale();
    tool->apply(*state, f, ctx);

    cv::Mat out = luma(f.pixels);
    cv::Scalar sky_mean, trees_mean;
    cv::meanStdDev(out(sky), sky_mean, after_dev);
    trees_mean = cv::mean(out(trees));
    EXPECT_LT(sky_mean[0], mean[0] - 0.1); // the sky did darken
    EXPECT_LT(after_dev[0], before_dev[0] * 1.2) << "the sky turned blotchy";
    // Row means across the edge stay between the two sides.
    cv::Mat rows;
    cv::reduce(out(edge), rows, 1, cv::REDUCE_AVG);
    double lo, hi;
    cv::minMaxLoc(rows, &lo, &hi);
    EXPECT_LT(hi, std::max(sky_mean[0], trees_mean[0]) + 0.02) << "a light rim along the edge";
    EXPECT_GT(lo, std::min(sky_mean[0], trees_mean[0]) - 0.02) << "a dark rim along the edge";
}

TEST(LayerToolTest, HslTouchesOnlyTheTargetedBandAndLeavesGreysAlone)
{
    const AdjustmentTool *tool = ToolRegistry::instance().find("hsl");
    ASSERT_NE(tool, nullptr);
    ASSERT_EQ(tool->descriptor().params.size(), 24u);
    std::set<std::string> groups;
    for (const auto &p : tool->descriptor().params)
        groups.insert(p.group);
    EXPECT_EQ(groups.size(), 3u);
    EXPECT_EQ(tool->descriptor().params[0].group, "Hue");

    // Presented as the Color Mixer: Hue / Saturation / Luminance groups,
    // eight colour sliders each, every one with a gradient track.
    EXPECT_EQ(tool->descriptor().label, "Color Mixer");
    ASSERT_EQ(tool->descriptor().params.size(), 24u);
    EXPECT_EQ(tool->descriptor().params[0].group, "Hue");
    EXPECT_EQ(tool->descriptor().params[0].label, "Red");
    EXPECT_EQ(tool->descriptor().params[8].id, "red_sat");
    EXPECT_EQ(tool->descriptor().params[23].group, "Luminance");
    for (const auto &p : tool->descriptor().params)
        EXPECT_GE(p.track_colors.size(), 2u) << p.id;
    // The targeted adjustment: a colour's band shares, per property.
    {
        EXPECT_TRUE(tool->descriptor().pick_drag);
        std::vector<std::pair<std::string, double>> values;
        std::string note, error;
        // Hue 225° sits between aqua (180) and blue (240): 1/4 and 3/4.
        ASSERT_TRUE(tool->pick({0.0, 0.25, 1.0}, values, note, error)) << error;
        std::map<std::string, double> share(values.begin(), values.end());
        EXPECT_EQ(share.size(), 6u);
        EXPECT_NEAR(share["blue_sat"], 0.75, 1e-6);
        EXPECT_NEAR(share["aqua_sat"], 0.25, 1e-6);
        EXPECT_NEAR(share["blue_hue"], 0.75, 1e-6);
        // Pure red is one band alone; a grey is refused.
        ASSERT_TRUE(tool->pick({0.8, 0.1, 0.1}, values, note, error)) << error;
        EXPECT_EQ(values.size(), 3u);
        EXPECT_FALSE(tool->pick({0.5, 0.5, 0.48}, values, note, error));
        EXPECT_FALSE(error.empty());
    }
    EXPECT_EQ(HslTool::hexOfHsv(0, 1, 1), "#FF0000");
    EXPECT_EQ(HslTool::hexOfHsv(-120, 1, 1), "#0000FF");
    double w[HslTool::kBands];
    HslTool::weights(0, w);
    EXPECT_NEAR(w[0], 1.0, 1e-9);
    HslTool::weights(15, w);
    EXPECT_NEAR(w[0], 0.5, 1e-9);
    EXPECT_NEAR(w[1], 0.5, 1e-9);
    HslTool::weights(340, w); // halfway between magenta (320) and red (360)
    EXPECT_NEAR(w[7], 0.5, 1e-9);
    EXPECT_NEAR(w[0], 0.5, 1e-9);

    // Pure red (BGR 0,0,1): red_sat −1 desaturates it to white-ish, blue is untouched.
    cv::Vec3f desat = run("hsl", json{{"red_sat", -1.0}}, cv::Vec3f(0.0f, 0.0f, 1.0f));
    EXPECT_NEAR(desat[0], 1.0f, 1e-3);
    EXPECT_NEAR(desat[1], 1.0f, 1e-3);
    EXPECT_NEAR(desat[2], 1.0f, 1e-3);
    cv::Vec3f blue = run("hsl", json{{"red_sat", -1.0}}, cv::Vec3f(1.0f, 0.0f, 0.0f));
    EXPECT_NEAR(blue[0], 1.0f, 1e-3);
    EXPECT_NEAR(blue[2], 0.0f, 1e-3);
    // Red hue +45° moves red toward yellow (green channel rises).
    cv::Vec3f shifted = run("hsl", json{{"red_hue", 45.0}}, cv::Vec3f(0.0f, 0.0f, 1.0f));
    EXPECT_GT(shifted[1], 0.6f);
    EXPECT_NEAR(shifted[2], 1.0f, 1e-3);
    // Luminance −1 halves the value; +1 lifts halfway to white (value only).
    cv::Vec3f darker = run("hsl", json{{"red_lum", -1.0}}, cv::Vec3f(0.0f, 0.0f, 1.0f));
    EXPECT_NEAR(darker[2], 0.5f, 1e-3);
    // A grey pixel never moves, whatever the bands say.
    cv::Vec3f grey = run("hsl", json{{"red_sat", 1.0}, {"blue_hue", 45.0}, {"green_lum", -1.0}}, cv::Vec3f(0.4f, 0.4f, 0.4f));
    EXPECT_NEAR(grey[0], 0.4f, 1e-4);
    EXPECT_NEAR(grey[2], 0.4f, 1e-4);
}

TEST(LayerToolTest, GrainIsSeededMidtoneWeightedAndIdentityAtZero)
{
    const AdjustmentTool *tool = ToolRegistry::instance().find("grain");
    ASSERT_NE(tool, nullptr);
    std::string error;
    auto off = tool->parse(json{{"amount", 0.0}, {"seed", 77}}, error);
    ASSERT_NE(off, nullptr) << error;
    EXPECT_TRUE(tool->isIdentity(*off)) << "the seed alone never changes pixels";
    auto a = tool->parse(json{{"amount", 1.0}, {"seed", 3}}, error);
    auto b = tool->parse(json{{"amount", 1.0}, {"seed", 4}}, error);
    ASSERT_NE(a, nullptr);
    ASSERT_NE(b, nullptr);
    Frame f1 = solid(0.5f, 0.5f, 0.5f, 200, 150), f2 = solid(0.5f, 0.5f, 0.5f, 200, 150), f3 = solid(0.5f, 0.5f, 0.5f, 200, 150);
    RenderContext ctx;
    ctx.pixel_scale = f1.pixelScale();
    tool->apply(*a, f1, ctx);
    tool->apply(*a, f2, ctx);
    tool->apply(*b, f3, ctx);
    cv::Mat d12 = cv::abs(f1.pixels - f2.pixels), d13 = cv::abs(f1.pixels - f3.pixels);
    EXPECT_EQ(cv::countNonZero(d12.reshape(1) > 1e-6), 0) << "same seed, same grain";
    EXPECT_GT(cv::countNonZero(d13.reshape(1) > 1e-3), 1000) << "another seed, another grain";
    cv::Scalar mean = cv::mean(f1.pixels);
    EXPECT_NEAR(mean[1], 0.5, 0.01) << "grain is zero-mean";
    cv::Scalar sd;
    cv::meanStdDev(f1.pixels, mean, sd);
    EXPECT_GT(sd[1], 0.02) << "and visible at amount 1";
    // Monochrome grain is identical across channels; colour grain is not.
    cv::Vec3f px = f1.pixels.at<cv::Vec3f>(10, 10);
    EXPECT_NEAR(px[0], px[1], 1e-6);
    auto col = tool->parse(json{{"amount", 1.0}, {"seed", 3}, {"color", 1.0}}, error);
    Frame f4 = solid(0.5f, 0.5f, 0.5f, 200, 150);
    tool->apply(*col, f4, ctx);
    cv::Vec3f cpx = f4.pixels.at<cv::Vec3f>(10, 10);
    EXPECT_GT(std::fabs(cpx[0] - cpx[1]) + std::fabs(cpx[1] - cpx[2]), 1e-4);
    // The field depends on the cell size in normalised units, not on the pixel size.
    cv::Mat m1, c1, m2, c2;
    GrainTool::fields(200, 150, 4.0, 9, m1, c1);
    GrainTool::fields(400, 300, 8.0, 9, m2, c2);
    EXPECT_NEAR(m1.at<float>(75, 100), m2.at<float>(150, 200), 0.15) << "same pattern at twice the size";
    cv::Scalar mean_f, dev_f;
    cv::meanStdDev(m2, mean_f, dev_f);
    EXPECT_NEAR(mean_f[0], 0.0, 0.05);
    EXPECT_GT(dev_f[0], 0.5) << "two octaves, still about unit strength";
    // Grain finer than a pixel is weaker, as it is when a full render is viewed small.
    auto spread = [&](double short_side)
    {
        Frame f = solid(0.5f, 0.5f, 0.5f, 200, 150);
        RenderContext c;
        c.pixel_scale = short_side;
        tool->apply(*tool->parse(json{{"amount", 1.0}, {"size", 0.001}}, error), f, c);
        cv::Scalar m, d;
        cv::meanStdDev(f.pixels, m, d);
        return d[1];
    };
    EXPECT_NEAR(spread(250) / spread(1000), 0.25, 0.05) << "a quarter-pixel cell, a quarter of the grain";
    EXPECT_NEAR(spread(4000) / spread(1000), 1.0, 0.35) << "at a pixel and above the strength holds";
    EXPECT_NE(tool->parse(json{{"amount", 0.5}, {"size", 0.0005}}, error), nullptr) << "35 mm grain sizes are within the limits";
}

TEST(LayerToolTest, ClarityAndDehazeLeaveAFlatFrameAloneAndRaiseContrast)
{
    cv::Vec3f flat = run("clarity", json{{"amount", 1.0}}, cv::Vec3f(0.3f, 0.5f, 0.7f), 300, 200);
    EXPECT_NEAR(flat[1], 0.5f, 1e-3);
    // An edge gets steeper under clarity and softer under negative clarity.
    const AdjustmentTool *clarity = ToolRegistry::instance().find("clarity");
    std::string error;
    auto up = clarity->parse(json{{"amount", 1.0}, {"radius", 0.05}}, error);
    auto down = clarity->parse(json{{"amount", -1.0}, {"radius", 0.05}}, error);
    Frame f = solid(0.3f, 0.3f, 0.3f, 200, 100);
    f.pixels(cv::Rect(100, 0, 100, 100)).setTo(cv::Scalar(0.7f, 0.7f, 0.7f));
    Frame g = f;
    g.pixels = f.pixels.clone();
    RenderContext ctx;
    ctx.pixel_scale = f.pixelScale();
    clarity->apply(*up, f, ctx);
    clarity->apply(*down, g, ctx);
    EXPECT_LT(f.pixels.at<cv::Vec3f>(50, 97)[0], 0.3f);
    EXPECT_GT(f.pixels.at<cv::Vec3f>(50, 103)[0], 0.7f);
    EXPECT_GT(g.pixels.at<cv::Vec3f>(50, 97)[0], 0.3f);
    EXPECT_LT(g.pixels.at<cv::Vec3f>(50, 103)[0], 0.7f);

    // Dehaze: a scene veiled by white haze regains contrast between its halves.
    const AdjustmentTool *dehaze = ToolRegistry::instance().find("dehaze");
    auto on = dehaze->parse(json{{"amount", 1.0}}, error);
    Frame h = solid(0.55f, 0.6f, 0.65f, 240, 160); // dark half under haze
    h.pixels(cv::Rect(120, 0, 120, 160)).setTo(cv::Scalar(0.8f, 0.82f, 0.85f)); // bright half under haze
    Frame before = h;
    before.pixels = h.pixels.clone();
    ctx.pixel_scale = h.pixelScale();
    dehaze->apply(*on, h, ctx);
    float contrast_before = before.pixels.at<cv::Vec3f>(80, 200)[1] - before.pixels.at<cv::Vec3f>(80, 40)[1];
    float contrast_after = h.pixels.at<cv::Vec3f>(80, 200)[1] - h.pixels.at<cv::Vec3f>(80, 40)[1];
    EXPECT_GT(contrast_after, contrast_before * 1.3f);
    EXPECT_LT(h.pixels.at<cv::Vec3f>(80, 40)[1], 0.6f) << "the dark half darkens";
    // The atmospheric light is read from the brightest dark-channel pixels: the hazy bright half.
    std::vector<cv::Mat> chs;
    cv::split(before.pixels, chs);
    cv::Mat dark;
    cv::min(chs[0], chs[1], dark);
    cv::min(dark, chs[2], dark);
    cv::Vec3f A = DehazeTool::atmosphericLight(before.pixels, dark);
    EXPECT_NEAR(A[0], 0.8f, 1e-3);
    EXPECT_NEAR(A[2], 0.85f, 1e-3);
    // Negative amount adds haze: the dark half brightens toward the light.
    auto neg = dehaze->parse(json{{"amount", -1.0}}, error);
    Frame k = solid(0.2f, 0.2f, 0.2f, 240, 160);
    k.pixels(cv::Rect(120, 0, 120, 160)).setTo(cv::Scalar(0.9f, 0.9f, 0.9f));
    dehaze->apply(*neg, k, ctx);
    EXPECT_GT(k.pixels.at<cv::Vec3f>(80, 40)[1], 0.2f);
    // Flat frames are left alone by both.
    cv::Vec3f flat2 = run("dehaze", json{{"amount", 0.5}}, cv::Vec3f(0.5f, 0.5f, 0.5f), 120, 90);
    EXPECT_NEAR(flat2[1], 0.5f, 0.02);
}

// ------------------------------------------------------ LOOK-1/2 look tools

TEST(LookToolTest, AddAndLinearAddBlends)
{
    const cv::Vec3f b(0.5f, 0.5f, 0.5f), t(0.25f, 0.25f, 0.25f);
    EXPECT_FLOAT_EQ(Blend::blendPixel("add", b, t)[0], 0.75f);
    EXPECT_FLOAT_EQ(Blend::blendPixel("add", cv::Vec3f(0.8f, 0.8f, 0.8f), b)[0], 1.3f) << "the result is not clipped";
    EXPECT_FLOAT_EQ(Blend::blendPixel("add", cv::Vec3f(1.8f, 1.8f, 1.8f), b)[0], 1.5f) << "the inputs are: 1.8 is read as 1";
    // Linear light: 0.5 -> 0.2140, 0.25 -> 0.0508; the sum 0.2648 -> 0.5510.
    EXPECT_NEAR(Blend::blendPixel("linear_add", b, t)[0], 0.5510f, 2e-3);
    EXPECT_NEAR(Blend::blendPixel("linear_add", cv::Vec3f(0, 0, 0), t)[0], 0.25f, 1e-3) << "over black it is the light itself";
    EXPECT_NEAR(Blend::toLinear(0.5f), 0.21404f, 1e-4);
    EXPECT_NEAR(Blend::toGamma(Blend::toLinear(0.73f)), 0.73f, 1e-3);
    EXPECT_FLOAT_EQ(Blend::toGamma(2.0f), 1.0f);
}

TEST(LookToolTest, LumaKeyKeepsOneEndAndBlacksOutTheRest)
{
    json p = {{"threshold", 0.6}, {"softness", 0.1}};
    EXPECT_FLOAT_EQ(run("luma_key", p, cv::Vec3f(0.9f, 0.9f, 0.9f))[1], 0.9f);
    EXPECT_FLOAT_EQ(run("luma_key", p, cv::Vec3f(0.3f, 0.3f, 0.3f))[1], 0.0f);
    EXPECT_NEAR(run("luma_key", p, cv::Vec3f(0.6f, 0.6f, 0.6f))[1], 0.3f, 1e-5) << "half way through the knee";
    // A saturated red light is bright by its brightest channel, not by luma.
    EXPECT_FLOAT_EQ(run("luma_key", p, cv::Vec3f(0.0f, 0.0f, 1.0f))[2], 1.0f);
    p["key"] = "luminance";
    EXPECT_FLOAT_EQ(run("luma_key", p, cv::Vec3f(0.0f, 0.0f, 1.0f))[2], 0.0f);
    p["keep"] = "shadows";
    EXPECT_FLOAT_EQ(run("luma_key", p, cv::Vec3f(0.3f, 0.3f, 0.3f))[1], 0.3f);
    EXPECT_FLOAT_EQ(run("luma_key", p, cv::Vec3f(0.9f, 0.9f, 0.9f))[1], 0.0f);

    const AdjustmentTool *tool = ToolRegistry::instance().find("luma_key");
    // With a size limit a point of light is kept and a large bright area is
    // let go: all of its inside, most of its edge.
    {
        Frame f = solid(0, 0, 0, 400, 400);
        cv::circle(f.pixels, cv::Point(60, 60), 4, cv::Scalar(1, 1, 1), cv::FILLED);
        cv::rectangle(f.pixels, cv::Rect(200, 0, 200, 400), cv::Scalar(1, 1, 1), cv::FILLED);
        std::string error;
        RenderContext ctx;
        ctx.pixel_scale = 400;
        tool->apply(*tool->parse({{"threshold", 0.9}, {"softness", 0.05}, {"size_limit", 0.05}}, error), f, ctx);
        EXPECT_GT(f.pixels.at<cv::Vec3f>(60, 60)[1], 0.85f) << "the point of light";
        EXPECT_LT(f.pixels.at<cv::Vec3f>(200, 330)[1], 0.01f) << "inside the area";
        EXPECT_NEAR(f.pixels.at<cv::Vec3f>(200, 200)[1], 0.25f, 0.06f) << "its edge";
    }
    EXPECT_FALSE(tool->isIdentity(*tool->defaultState())) << "the defaults already key";
    EXPECT_TRUE(tool->descriptor().active_at_defaults);
}

TEST(LookToolTest, BlurSpreadsLightAndKeepsItsSum)
{
    const AdjustmentTool *tool = ToolRegistry::instance().find("blur");
    ASSERT_NE(tool, nullptr);
    EXPECT_TRUE(tool->isIdentity(*tool->defaultState()));
    std::string error;
    auto dot = []
    {
        Frame f = solid(0, 0, 0, 200, 200);
        cv::rectangle(f.pixels, cv::Rect(96, 96, 8, 8), cv::Scalar(1, 1, 1), cv::FILLED);
        return f;
    };
    RenderContext ctx;
    ctx.pixel_scale = 200;
    Frame lin = dot(), gam = dot();
    tool->apply(*tool->parse({{"radius", 0.03}}, error), lin, ctx);
    tool->apply(*tool->parse({{"radius", 0.03}, {"linear", false}}, error), gam, ctx);
    // Sigma 6 px: the centre drops, light reaches 12 px out, none 60 px out.
    EXPECT_LT(centre(gam)[0], 0.5f);
    EXPECT_GT(gam.pixels.at<cv::Vec3f>(100, 112)[0], 0.01f);
    EXPECT_LT(gam.pixels.at<cv::Vec3f>(100, 160)[0], 1e-4f);
    EXPECT_NEAR(cv::sum(gam.pixels)[0], 64.0, 0.7) << "a blur moves light, it does not make any";
    // The same light spread in linear light reads brighter once encoded.
    EXPECT_GT(lin.pixels.at<cv::Vec3f>(100, 112)[0], gam.pixels.at<cv::Vec3f>(100, 112)[0] + 0.05f);
    Frame flat = solid(0.4f, 0.5f, 0.6f);
    tool->apply(*tool->parse({{"radius", 0.05}}, error), flat, ctx);
    EXPECT_NEAR(centre(flat)[1], 0.5f, 2e-3) << "a flat field is unchanged";
}

TEST(LookToolTest, ChannelMixerIsAMatrixInRgbTerms)
{
    const AdjustmentTool *tool = ToolRegistry::instance().find("channel_mixer");
    ASSERT_NE(tool, nullptr);
    EXPECT_TRUE(tool->isIdentity(*tool->defaultState()));
    ASSERT_EQ(tool->descriptor().params.size(), 9u);
    EXPECT_EQ(tool->descriptor().params[0].group, "Red out");
    // in (r, g, b) = (0.2, 0.4, 0.8), frame order b, g, r
    const cv::Vec3f in(0.8f, 0.4f, 0.2f);
    cv::Vec3f out = run("channel_mixer", {{"red_r", 0.5}, {"red_g", 0.5}, {"blue_b", 0.0}, {"blue_r", 1.0}}, in);
    EXPECT_NEAR(out[2], 0.3f, 1e-6) << "red = 0.5 r + 0.5 g";
    EXPECT_NEAR(out[1], 0.4f, 1e-6) << "green untouched";
    EXPECT_NEAR(out[0], 0.2f, 1e-6) << "blue = r";
    EXPECT_NEAR(run("channel_mixer", {{"red_g", -2.0}}, in)[2], -0.6f, 1e-6)
        << "0.2 - 2 x 0.4: below black is kept until the chain's end (PIPE-COMPILE-1)";
}

TEST(LookToolTest, ColourGradeTintsEachRangeAndLeavesLumaAlone)
{
    const AdjustmentTool *tool = ToolRegistry::instance().find("color_grade");
    ASSERT_NE(tool, nullptr);
    EXPECT_TRUE(tool->isIdentity(*tool->defaultState()));
    auto luma = [](const cv::Vec3f &p) { return 0.0722f * p[0] + 0.7152f * p[1] + 0.2126f * p[2]; };
    json teal_shadows = {{"shadows_hue", 180}, {"shadows_amount", 0.5}};
    cv::Vec3f dark = run("color_grade", teal_shadows, cv::Vec3f(0.2f, 0.2f, 0.2f));
    EXPECT_GT(dark[0], dark[2] + 0.1f) << "shadows lean blue-green";
    EXPECT_NEAR(luma(dark), 0.2f, 1e-4) << "the tint carries no luma";
    cv::Vec3f white = run("color_grade", teal_shadows, cv::Vec3f(1, 1, 1));
    EXPECT_FLOAT_EQ(white[2], 1.0f) << "the shadow range does not reach white";
    // hue 180 at amount 0.5, L = 0.2: w = 0.64, red moves by 0.64 x 0.25 x (0 - 0.7874)
    EXPECT_NEAR(dark[2], 0.2f - 0.64f * 0.25f * 0.7874f, 1e-4);
    // Balance toward the highlights shrinks the shadow range.
    teal_shadows["balance"] = 1.0;
    cv::Vec3f less = run("color_grade", teal_shadows, cv::Vec3f(0.2f, 0.2f, 0.2f));
    EXPECT_GT(less[2], dark[2] + 0.02f);
    EXPECT_NEAR(run("color_grade", {{"highlights_lum", 1.0}}, cv::Vec3f(0.5f, 0.5f, 0.5f))[1], 0.5f + 0.25f * 0.25f, 1e-5);
}

TEST(LookToolTest, AHalationLaneRingsALightAtNightAndVanishesByDay)
{
    // The lane from the CineStill 800T recipe on a white lamp: over black the
    // rim turns red; over a bright sky the same lane barely shows.
    auto render = [](float sky)
    {
        json chain = json::array({{{"tool", "split"}, {"lanes", json::array({{
            {"name", "Halation"},
            {"mask", {{"components", json::array({{{"source", "full"}}})}}},
            {"steps", json::array({
                {{"tool", "luma_key"}, {"params", {{"threshold", 0.85}, {"softness", 0.1}}}},
                {{"tool", "blur"}, {"params", {{"radius", 0.02}}}},
                {{"tool", "exposure"}, {"params", {{"ev", 1.0}}}},
                {{"tool", "color_filter"}, {"params", {{"hue", 12}, {"saturation", 0.9}, {"density", 1.0}}}}})},
            {"merge", {{"blend", "linear_add"}, {"strength", 1.0}}}}})}}});
        RenderPlan plan;
        std::string error;
        EXPECT_TRUE(chainDoc(chain).compile(ToolRegistry::instance(), plan, error)) << error;
        Frame f = solid(sky, sky, sky, 400, 400);
        cv::circle(f.pixels, cv::Point(200, 200), 30, cv::Scalar(1, 1, 1), cv::FILLED);
        plan.render(f);
        ChainEngine::ensure(f, Frame::Domain::Encoded); // read below as encoded values
        return f;
    };
    Frame night = render(0.02f), day = render(0.7f);
    cv::Vec3f rim = night.pixels.at<cv::Vec3f>(200, 200 + 38); // 8 px outside the lamp
    EXPECT_GT(rim[2], 0.3f) << "a visible ring";
    EXPECT_GT(rim[2], 2.0f * rim[0]) << "and it is red";
    EXPECT_GE(centre(night)[1], 1.0f - 1e-3) << "the lamp's core stays white (light added to white is above it until the one clip at the end)";
    EXPECT_NEAR(night.pixels.at<cv::Vec3f>(20, 20)[2], 0.02f, 5e-3) << "far from the lamp nothing changes";
    cv::Vec3f day_rim = day.pixels.at<cv::Vec3f>(200, 200 + 38);
    EXPECT_LT(day_rim[2] - 0.7f, (rim[2] - 0.02f) * 0.5f) << "the same light over a bright sky shows far less";
}

TEST(LookToolTest, HalationShowsOnlyOnTheDarkSideOfAnEdgeAndOnlyFromRedLight)
{
    // The lane as the CineStill 800T recipe builds it: the source is keyed
    // by its red light, and the lane's mask lets the glow land on dark
    // surroundings only.
    json chain = json::array({{{"tool", "split"}, {"lanes", json::array({{
        {"name", "Halation"},
        {"mask", {{"components", json::array({{{"source", "luminance"}, {"params", {{"lo", 0.0}, {"hi", 0.35}, {"knee", 0.3}}}}})}}},
        {"steps", json::array({
            {{"tool", "luma_key"}, {"params", {{"key", "red"}, {"threshold", 0.95}, {"softness", 0.04}}}},
            {{"tool", "blur"}, {"params", {{"radius", 0.02}}}},
            {{"tool", "exposure"}, {"params", {{"ev", 1.0}}}},
            {{"tool", "color_filter"}, {"params", {{"hue", 22}, {"saturation", 1.0}, {"density", 1.0}}}}})},
        {"merge", {{"blend", "linear_add"}, {"strength", 0.8}}}}})}}});
    RenderPlan plan;
    std::string error;
    ASSERT_TRUE(chainDoc(chain).compile(ToolRegistry::instance(), plan, error)) << error;
    // Left half dark, right half a bright wall; a big white pillow across
    // the middle, a white lamp and a blue LED on the dark side.
    Frame f = solid(0.05f, 0.05f, 0.05f, 600, 400);
    cv::rectangle(f.pixels, cv::Rect(300, 0, 300, 400), cv::Scalar(0.7, 0.7, 0.7), cv::FILLED);
    cv::rectangle(f.pixels, cv::Rect(200, 150, 200, 100), cv::Scalar(1, 1, 1), cv::FILLED);
    cv::circle(f.pixels, cv::Point(80, 60), 10, cv::Scalar(1, 1, 1), cv::FILLED);
    cv::circle(f.pixels, cv::Point(80, 340), 10, cv::Scalar(1, 0.3, 0.1), cv::FILLED);
    const cv::Mat before = f.pixels.clone();
    plan.render(f);
    ChainEngine::ensure(f, Frame::Domain::Encoded); // read below as encoded values
    auto moved = [&](int y, int x) { return cv::norm(f.pixels.at<cv::Vec3f>(y, x) - before.at<cv::Vec3f>(y, x)); };
    EXPECT_LT(moved(200, 300), 1e-3) << "the inside of a large white area is not washed";
    EXPECT_GT(moved(200, 194), 0.1) << "its edge glows onto the dark side";
    EXPECT_LT(moved(200, 406), 0.02) << "and not onto the bright wall";
    EXPECT_GT(moved(60, 94), 0.1) << "a lamp in the dark has its ring";
    EXPECT_LT(moved(340, 94), 1e-3) << "a blue light has no red to give";
    cv::Vec3f ring = f.pixels.at<cv::Vec3f>(60, 94);
    EXPECT_GT(ring[2], 2.0f * ring[0] + 0.1f) << "the ring is red-orange";
    EXPECT_NEAR(moved(60, 80), 0.0, 1e-3) << "the lamp's core stays white";
}

// ---- CATCHUP-1: Shadows & Highlights, Texture ------------------------------

namespace
{
    // One tool applied to a whole frame of encoded values, in place.
    void applyTo(Frame &f, const char *tool_id, const json &params)
    {
        const AdjustmentTool *tool = ToolRegistry::instance().find(tool_id);
        ASSERT_NE(tool, nullptr) << tool_id;
        std::string error;
        auto state = tool->parse(params, error);
        ASSERT_NE(state, nullptr) << error;
        RenderContext ctx;
        ctx.pixel_scale = f.pixelScale();
        tool->apply(*state, f, ctx);
    }

    double spreadOf(const cv::Mat &pixels, cv::Rect where)
    {
        cv::Scalar m, d;
        cv::meanStdDev(pixels(where), m, d);
        return d[1];
    }
}

TEST(LocalToneTest, AFlatPictureIsMovedByTheFormula)
{
    const auto grey = [](const json &params, float v) { return run("local_tone", params, cv::Vec3f(v, v, v), 200, 120)[1]; };
    // Shadows: a gain where the surroundings are dark, none where they are bright.
    EXPECT_NEAR(grey({{"shadows", 1.0}}, 0.1f), 0.1 * std::exp2(1.25 * (1.0 - 0.0740741)), 1e-4);
    EXPECT_NEAR(grey({{"shadows", 1.0}}, 0.9f), 0.9f, 1e-5);
    EXPECT_NEAR(grey({{"shadows", 1.0}}, 0.0f), 0.0f, 1e-6) << "black stays black";
    EXPECT_LT(grey({{"shadows", -1.0}}, 0.1f), 0.05f);
    // Highlights: the other end.
    EXPECT_NEAR(grey({{"highlights", -1.0}}, 0.9f), 0.9 * std::exp2(-0.75 * 0.9259259), 1e-4);
    EXPECT_NEAR(grey({{"highlights", -1.0}}, 0.1f), 0.1f, 1e-5);
    EXPECT_NEAR(grey({{"highlights", -1.0}}, 1.3f), 1.3 * std::exp2(-0.75), 1e-4) << "above white comes back under it";
    EXPECT_LT(grey({{"highlights", -1.0}}, 1.3f), 1.0f);
    // Whites and blacks move the ends, by the pixel's own brightness.
    EXPECT_NEAR(grey({{"whites", -1.0}}, 1.0f), 0.75f, 1e-5);
    EXPECT_NEAR(grey({{"whites", 1.0}}, 0.5f), 0.5 * (1 + 0.25 * 0.25), 1e-5);
    EXPECT_NEAR(grey({{"whites", 1.0}}, 0.0f), 0.0f, 1e-6);
    EXPECT_NEAR(grey({{"blacks", 1.0}}, 0.0f), 0.12f, 1e-5);
    EXPECT_NEAR(grey({{"blacks", -1.0}}, 0.0f), -0.12f, 1e-5) << "nothing is clipped";
    EXPECT_NEAR(grey({{"blacks", 1.0}}, 0.5f), 0.5 + 0.12 * 0.125, 1e-5);
    EXPECT_NEAR(grey({{"blacks", 1.0}}, 1.0f), 1.0f, 1e-6);
    // A colour keeps its channel ratios under the local gain.
    const cv::Vec3f c = run("local_tone", json{{"shadows", 0.8}}, cv::Vec3f(0.05f, 0.1f, 0.2f), 200, 120);
    EXPECT_NEAR(c[0] / c[1], 0.5f, 1e-4);
    EXPECT_NEAR(c[2] / c[1], 2.0f, 1e-4);
    EXPECT_GT(c[1], 0.15f);

    const AdjustmentTool *tool = ToolRegistry::instance().find("local_tone");
    std::string error;
    EXPECT_TRUE(tool->isIdentity(*tool->parse(json{{"radius", 0.1}}, error))) << "the radius alone changes nothing";
    EXPECT_FALSE(tool->isIdentity(*tool->parse(json{{"blacks", 0.1}}, error)));
    EXPECT_EQ(tool->descriptor().domain, ToolDomain::Encoded);
    EXPECT_FALSE(tool->descriptor().clips_input);
}

TEST(LocalToneTest, ShadowsAreLiftedByTheirSurroundingsSoDetailKeepsItsContrast)
{
    // Left half: a dark wall with a fine pattern. Right half: a bright sky.
    Frame f = solid(0.8f, 0.8f, 0.8f, 400, 300);
    for (int y = 0; y < 300; ++y)
        for (int x = 0; x < 200; ++x)
        {
            const float v = ((x / 2 + y / 2) % 2) ? 0.12f : 0.08f;
            f.pixels.at<cv::Vec3f>(y, x) = cv::Vec3f(v, v, v);
        }
    Frame before = f;
    before.pixels = f.pixels.clone();
    applyTo(f, "local_tone", json{{"shadows", 1.0}});
    // Well inside the wall both tones are lifted by the same gain.
    const float lo = f.pixels.at<cv::Vec3f>(150, 62)[1], hi = f.pixels.at<cv::Vec3f>(150, 60)[1];
    ASSERT_NEAR(before.pixels.at<cv::Vec3f>(150, 62)[1], 0.08f, 1e-6);
    ASSERT_NEAR(before.pixels.at<cv::Vec3f>(150, 60)[1], 0.12f, 1e-6);
    EXPECT_GT(lo, 0.16f) << "lifted";
    EXPECT_NEAR(hi / lo, 1.5f, 0.03f) << "the pattern keeps its ratio";
    // A curve that lifted each pixel by its own brightness would have brought the two closer.
    const auto own = [](float v) {
        const float t = v / 0.6f;
        return v * std::exp2(1.25f * (1.0f - t * t * (3.0f - 2.0f * t)));
    };
    EXPECT_GT(hi / lo, own(0.12f) / own(0.08f) + 0.02f);
    // The sky is left alone, right up to the wall: no halo.
    EXPECT_NEAR(f.pixels.at<cv::Vec3f>(150, 320)[1], 0.8f, 0.005f);
    EXPECT_NEAR(f.pixels.at<cv::Vec3f>(150, 215)[1], 0.8f, 0.03f);

    // Highlights held back: the sky comes down, the wall stays.
    Frame g = before;
    g.pixels = before.pixels.clone();
    applyTo(g, "local_tone", json{{"highlights", -1.0}});
    EXPECT_LT(g.pixels.at<cv::Vec3f>(150, 320)[1], 0.6f);
    EXPECT_NEAR(g.pixels.at<cv::Vec3f>(150, 62)[1], 0.08f, 0.004f);
}

TEST(LocalToneTest, TheResultIsTheSameAtEveryWorkingSize)
{
    const auto picture = [](int w, int h) {
        Frame f = solid(0, 0, 0, w, h);
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x)
            {
                const float u = (x + 0.5f) / w, v = (y + 0.5f) / h;
                float l = 0.05f + 0.9f * u * u;      // a ramp
                if (v > 0.5f && u > 0.3f && u < 0.6f) // a dark block in it
                    l = 0.06f;
                f.pixels.at<cv::Vec3f>(y, x) = cv::Vec3f(l * 0.8f, l, l * 0.9f);
            }
        return f;
    };
    const json params = {{"shadows", 0.7}, {"highlights", -0.6}, {"whites", 0.2}, {"blacks", -0.2}};
    Frame small = picture(300, 200), large = picture(1200, 800);
    applyTo(small, "local_tone", params);
    applyTo(large, "local_tone", params);
    cv::Mat reduced;
    cv::resize(large.pixels, reduced, small.pixels.size(), 0, 0, cv::INTER_AREA);
    cv::Mat diff;
    cv::absdiff(reduced, small.pixels, diff);
    // Away from the block's edge (where the two sizes sample it differently).
    double worst = 0;
    for (int y = 0; y < 200; ++y)
        for (int x = 0; x < 300; ++x)
        {
            const float u = (x + 0.5f) / 300, v = (y + 0.5f) / 200;
            if (std::fabs(u - 0.3f) < 0.02f || std::fabs(u - 0.6f) < 0.02f || std::fabs(v - 0.5f) < 0.03f)
                continue;
            for (int c = 0; c < 3; ++c)
                worst = std::max(worst, static_cast<double>(diff.at<cv::Vec3f>(y, x)[c]));
        }
    EXPECT_LT(worst, 0.02) << "a quarter-size preview shows what the full size will";
}

TEST(TextureTest, ABandOfDetailIsRaisedOrSmoothedAndEdgesAreSpared)
{
    cv::Vec3f flat = run("texture", json{{"amount", 1.0}}, cv::Vec3f(0.3f, 0.5f, 0.7f), 300, 200);
    EXPECT_NEAR(flat[1], 0.5f, 1e-4);

    // Left: a fine weave of low contrast. Right: one hard edge.
    const auto picture = []() {
        Frame f = solid(0.5f, 0.5f, 0.5f, 400, 300);
        for (int y = 0; y < 300; ++y)
            for (int x = 0; x < 200; ++x)
            {
                const float v = 0.5f + 0.03f * std::sin(x * 1.05f) * std::sin(y * 1.05f);
                f.pixels.at<cv::Vec3f>(y, x) = cv::Vec3f(v, v, v);
            }
        f.pixels(cv::Rect(300, 0, 100, 300)).setTo(cv::Scalar(0.9f, 0.9f, 0.9f));
        f.pixels(cv::Rect(200, 0, 100, 300)).setTo(cv::Scalar(0.1f, 0.1f, 0.1f));
        return f;
    };
    const cv::Rect weave(40, 40, 120, 220);
    Frame original = picture(), up = picture(), down = picture();
    applyTo(up, "texture", json{{"amount", 1.0}});
    applyTo(down, "texture", json{{"amount", -1.0}});
    const double before = spreadOf(original.pixels, weave);
    EXPECT_GT(spreadOf(up.pixels, weave), before * 1.4) << "the weave stands out";
    EXPECT_LT(spreadOf(down.pixels, weave), before * 0.6) << "the weave is smoothed";
    // The hard edge: what is added is bounded, so it does not ring.
    cv::Mat diff;
    cv::absdiff(up.pixels, original.pixels, diff);
    double worst = 0;
    cv::minMaxLoc(diff.reshape(1), nullptr, &worst);
    EXPECT_LT(worst, 0.15 + 1e-4) << "g·d' is below 1.5 × 0.1";
    // Beside the hard edge (0.1 against 0.9) no halo: an unsharp mask
    // would add about 0.1 on each side of it.
    cv::minMaxLoc(diff(cv::Rect(270, 20, 60, 260)).clone().reshape(1), nullptr, &worst);
    EXPECT_LT(worst, 0.02) << "no halo beside a hard edge";
    EXPECT_LT(std::fabs(up.pixels.at<cv::Vec3f>(150, 299)[1] - 0.1f), 0.12f);
    // Away from any detail nothing moves.
    EXPECT_NEAR(up.pixels.at<cv::Vec3f>(150, 380)[1], 0.9f, 1e-3);
    EXPECT_NEAR(down.pixels.at<cv::Vec3f>(150, 250)[1], 0.1f, 1e-3);

    const AdjustmentTool *tool = ToolRegistry::instance().find("texture");
    std::string error;
    EXPECT_TRUE(tool->isIdentity(*tool->parse(json{{"radius", 0.01}}, error)));
    EXPECT_EQ(tool->descriptor().domain, ToolDomain::Encoded);
}

// ---------------------------------------------------------------- 3D LUT
// CATCHUP-7: the `.cube` reader, the lookup and the tool.

namespace
{
    // A table made from a function of the grid point.
    std::shared_ptr<Lut3D> tableOf(int n, const std::function<void(float r, float g, float b, float *out)> &f)
    {
        auto lut = std::make_shared<Lut3D>(Lut3D::identity(n));
        for (size_t i = 0; i + 2 < lut->table.size(); i += 3)
        {
            float out[3];
            f(lut->table[i], lut->table[i + 1], lut->table[i + 2], out);
            std::copy(out, out + 3, lut->table.begin() + static_cast<std::ptrdiff_t>(i));
        }
        return lut;
    }

    struct CleanLibrary
    {
        CleanLibrary() { LutLibrary::instance().reset(); }
        ~CleanLibrary() { LutLibrary::instance().reset(); }
    };
}

TEST(LutTest, ACubeFileIsReadAsItIsWritten)
{
    const char *text = "# a look\n"
                       "TITLE \"Warm fade\"\r\n"
                       "LUT_3D_SIZE 2\n"
                       "\n"
                       "DOMAIN_MIN 0 0 0\n"
                       "DOMAIN_MAX 1.0 1.0 1.0\n"
                       "SOME_FUTURE_KEYWORD 7\n"
                       "0.1 0.0 0.0\n"
                       "1.0 0.0 0.05   \n"
                       "0.1 1.0 0.0\n"
                       "\t1.0 1.0 0.05\n"
                       "0.1 0.0 0.9\n"
                       "1.0 0.0 .95\n"
                       "0.1 1.0 0.9\n"
                       "1.0 1.0 9.5e-1\n";
    std::string error;
    const auto lut = Lut3D::parseCube(text, error);
    ASSERT_NE(lut, nullptr) << error;
    EXPECT_EQ(lut->size, 2);
    EXPECT_EQ(lut->title, "Warm fade");
    ASSERT_EQ(lut->table.size(), 24u);
    // Red changes fastest: the second entry is red at its maximum.
    EXPECT_FLOAT_EQ(lut->table[3], 1.0f);
    EXPECT_FLOAT_EQ(lut->table[5], 0.05f);
    EXPECT_FLOAT_EQ(lut->table[23], 0.95f);
    EXPECT_FALSE(lut->isIdentity());
    EXPECT_TRUE(Lut3D::identity(17).isIdentity());

    // Written out and read back: the same numbers, so the same id. The
    // title, the comments and the spacing do not count.
    const auto again = Lut3D::parseCube(lut->toCube(), error);
    ASSERT_NE(again, nullptr) << error;
    EXPECT_EQ(again->table, lut->table);
    EXPECT_EQ(again->id(), lut->id());
    EXPECT_EQ(lut->id().size(), 64u);
    EXPECT_NE(lut->id(), Lut3D::identity(2).id());
    // A table with awkward numbers survives the text exactly.
    const auto awkward = tableOf(5, [](float r, float g, float b, float *o) {
        o[0] = r / 3.0f;
        o[1] = std::sqrt(g) * 1.1f - 0.05f;
        o[2] = b * b * b + 1e-7f;
    });
    const auto awkward_back = Lut3D::parseCube(awkward->toCube(), error);
    ASSERT_NE(awkward_back, nullptr) << error;
    EXPECT_EQ(awkward_back->table, awkward->table);
    EXPECT_EQ(awkward_back->id(), awkward->id());
    // A domain is part of the table.
    Lut3D shifted = *lut;
    shifted.domain_max[0] = 2.0f;
    EXPECT_NE(shifted.id(), lut->id());
    const auto shifted_back = Lut3D::parseCube(shifted.toCube(), error);
    ASSERT_NE(shifted_back, nullptr) << error;
    EXPECT_FLOAT_EQ(shifted_back->domain_max[0], 2.0f);
    EXPECT_EQ(shifted_back->id(), shifted.id());
    const auto ranged = Lut3D::parseCube("LUT_3D_SIZE 2\nLUT_3D_INPUT_RANGE 0.1 0.9\n" + Lut3D::identity(2).toCube().substr(14), error);
    ASSERT_NE(ranged, nullptr) << error;
    EXPECT_FLOAT_EQ(ranged->domain_min[2], 0.1f);
    EXPECT_FLOAT_EQ(ranged->domain_max[1], 0.9f);
}

TEST(LutTest, AFileThatIsNotATableIsRefusedWithTheReason)
{
    const std::string eight = Lut3D::identity(2).toCube().substr(14); // the entries alone
    const std::vector<std::pair<std::string, std::string>> bad = {
        {"", "no LUT_3D_SIZE"},
        {"hello\nworld\n", "no LUT_3D_SIZE"},
        {"LUT_1D_SIZE 4\n0 0 0\n", "1D table"},
        {"LUT_3D_SIZE 2\n" + eight.substr(0, eight.size() - 6), "7 entries"},
        {"LUT_3D_SIZE 2\n" + eight + "1 1 1\n", "more entries"},
        {"LUT_3D_SIZE 2\n0 0\n", "not three numbers"},
        {"LUT_3D_SIZE 2\n0 0 0 0\n", "not three numbers"},
        {"LUT_3D_SIZE 2\n0 0 1e999\n", "not three numbers"},
        {"0 0 0\nLUT_3D_SIZE 2\n", "before LUT_3D_SIZE"},
        {"LUT_3D_SIZE 1\n0 0 0\n", "size 1 is not read"},
        {"LUT_3D_SIZE 128\n", "size 128 is not read"},
        {"LUT_3D_SIZE 2.5\n", "not a whole number"},
        {"LUT_3D_SIZE 2\nLUT_3D_SIZE 2\n" + eight, "given twice"},
        {"LUT_3D_SIZE 2\nDOMAIN_MAX 0 1 1\n" + eight, "maximum is not above"},
        {"LUT_3D_SIZE 2\nDOMAIN_MIN 0 0\n" + eight, "DOMAIN_MIN is not three numbers"},
    };
    for (const auto &[text, why] : bad)
    {
        std::string error;
        EXPECT_EQ(Lut3D::parseCube(text, error), nullptr) << why;
        EXPECT_NE(error.find(why), std::string::npos) << "'" << error << "' does not say '" << why << "'";
        EXPECT_EQ(error.rfind("line ", 0), 0u) << error;
    }
    // The largest size read.
    std::string error;
    const auto big = Lut3D::parseCube(Lut3D::identity(Lut3D::kMaxSize).toCube(), error);
    ASSERT_NE(big, nullptr) << error;
    EXPECT_TRUE(big->isIdentity());
}

TEST(LutTest, TheLookupIsTrilinearAndClipsItsInputToTheDomain)
{
    // The identity returns what it is given, at any size.
    for (int n : {2, 3, 17, 33})
    {
        const Lut3D id = Lut3D::identity(n);
        for (const cv::Vec3f v : {cv::Vec3f(0, 0, 0), cv::Vec3f(1, 1, 1), cv::Vec3f(0.123f, 0.5f, 0.987f), cv::Vec3f(0.999f, 0.001f, 0.31f)})
        {
            float out[3];
            id.lookup(v.val, out);
            for (int c = 0; c < 3; ++c)
                EXPECT_NEAR(out[c], v[c], 2e-6) << n;
        }
    }
    // A table that is linear in each of r, g, b is reproduced exactly
    // between its points: that is what trilinear means.
    const auto f = [](float r, float g, float b, float *o) {
        o[0] = 0.1f + 0.5f * r + 0.2f * g * b;
        o[1] = g * (1.0f - r);
        o[2] = 0.9f - 0.4f * b + 0.3f * r * g * b;
    };
    const auto lut = tableOf(2, f);
    for (const cv::Vec3f v : {cv::Vec3f(0.25f, 0.5f, 0.75f), cv::Vec3f(0.9f, 0.1f, 0.4f), cv::Vec3f(0, 1, 0.5f)})
    {
        float out[3], want[3];
        lut->lookup(v.val, out);
        f(v[0], v[1], v[2], want);
        for (int c = 0; c < 3; ++c)
            EXPECT_NEAR(out[c], want[c], 1e-6);
    }
    // Between the points of a finer table of a curved function the answer
    // is the straight line between the neighbours.
    const auto square = tableOf(3, [](float r, float g, float b, float *o) {
        o[0] = r * r;
        o[1] = g;
        o[2] = b;
    });
    {
        const float in[3] = {0.25f, 0.3f, 0.6f};
        float out[3];
        square->lookup(in, out);
        EXPECT_NEAR(out[0], 0.125f, 1e-6) << "halfway from 0 to 0.25, not 0.0625";
        EXPECT_NEAR(out[1], 0.3f, 1e-6);
    }
    // Outside the domain reads the nearest edge; the entries themselves
    // may lie outside 0..1 and come out as they are.
    const auto wide = tableOf(2, [](float r, float g, float b, float *o) {
        o[0] = -0.2f + 1.5f * r;
        o[1] = g;
        o[2] = b;
    });
    {
        const float below[3] = {-3.0f, 0.5f, 0.5f}, above[3] = {7.0f, 0.5f, 0.5f};
        float out[3];
        wide->lookup(below, out);
        EXPECT_NEAR(out[0], -0.2f, 1e-6);
        wide->lookup(above, out);
        EXPECT_NEAR(out[0], 1.3f, 1e-6);
    }
    // A domain other than 0..1: its ends read the table's ends.
    Lut3D domain = Lut3D::identity(2);
    for (int c = 0; c < 3; ++c)
    {
        domain.domain_min[c] = 0.2f;
        domain.domain_max[c] = 0.6f;
    }
    {
        const float in[3] = {0.4f, 0.2f, 0.6f};
        float out[3];
        domain.lookup(in, out);
        EXPECT_NEAR(out[0], 0.5f, 1e-6);
        EXPECT_NEAR(out[1], 0.0f, 1e-6);
        EXPECT_NEAR(out[2], 1.0f, 1e-6);
    }
    // On a picture: the frame's B, G, R order is turned round and back.
    cv::Mat px(2, 3, CV_32FC3, cv::Scalar(0.75f, 0.5f, 0.25f)); // b, g, r
    lut->apply(px);
    float want[3];
    f(0.25f, 0.5f, 0.75f, want);
    EXPECT_NEAR(px.at<cv::Vec3f>(1, 2)[2], want[0], 1e-6);
    EXPECT_NEAR(px.at<cv::Vec3f>(1, 2)[1], want[1], 1e-6);
    EXPECT_NEAR(px.at<cv::Vec3f>(1, 2)[0], want[2], 1e-6);
}

TEST(LutTest, TheToolLooksUpEncodedValuesAndDoesNothingWithoutItsTable)
{
    CleanLibrary clean;
    const AdjustmentTool *tool = ToolRegistry::instance().find("lut");
    ASSERT_NE(tool, nullptr);
    EXPECT_TRUE(tool->descriptor().pointwise);
    EXPECT_TRUE(tool->descriptor().clips_input);
    EXPECT_EQ(tool->descriptor().domain, ToolDomain::Encoded);
    std::string error;
    EXPECT_TRUE(tool->isIdentity(*tool->defaultState()));

    // A negative, as a table.
    const std::string id = LutLibrary::instance().put(tableOf(9, [](float r, float g, float b, float *o) {
        o[0] = 1.0f - r;
        o[1] = 1.0f - g;
        o[2] = 1.0f - b;
    }));
    ASSERT_EQ(id.size(), 64u);
    EXPECT_FALSE(tool->isIdentity(*tool->parse(json{{"lut", id}}, error)));
    // Encoded values in, encoded values out.
    const cv::Vec3f out = run("lut", json{{"lut", id}}, cv::Vec3f(0.2f, 0.5f, 0.9f));
    EXPECT_NEAR(out[0], 0.8f, 1e-5);
    EXPECT_NEAR(out[1], 0.5f, 1e-5);
    EXPECT_NEAR(out[2], 0.1f, 1e-5);

    // In a chain the picture is linear light: the table is still read
    // with encoded values. Middle grey (encoded 0.5) stays, and a dark
    // linear value comes out as the negative of its ENCODED value.
    Frame f = solid(0.05f, 0.05f, 0.05f);
    f.domain = Frame::Domain::Linear;
    applyTo(f, "lut", json{{"lut", id}});
    ChainEngine::ensure(f, Frame::Domain::Encoded);
    EXPECT_NEAR(centre(f)[1], 1.0f - enc(0.05), 1e-4);

    // Values an earlier step pushed outside 0..1 read the table's edge.
    const cv::Vec3f edge = run("lut", json{{"lut", id}}, cv::Vec3f(-0.5f, 1.7f, 0.5f));
    EXPECT_NEAR(edge[0], 1.0f, 1e-5);
    EXPECT_NEAR(edge[1], 0.0f, 1e-5);

    // A table that is not in the library: the step changes nothing, and
    // says nothing went wrong (a photograph opened in another library
    // must still open).
    const std::string missing(64, 'a');
    auto state = tool->parse(json{{"lut", missing}}, error);
    ASSERT_NE(state, nullptr) << error;
    std::vector<Op> ops;
    EXPECT_TRUE(tool->lower(*state, ops));
    EXPECT_TRUE(ops.empty());
    const cv::Vec3f same = run("lut", json{{"lut", missing}}, cv::Vec3f(0.2f, 0.5f, 0.9f));
    EXPECT_NEAR(same[2], 0.9f, 1e-6);

    // Two steps with two tables are two different kernels to the compiler.
    const std::string other = LutLibrary::instance().put(std::make_shared<Lut3D>(Lut3D::identity(4)));
    std::vector<Op> a, b;
    tool->lower(*tool->parse(json{{"lut", id}}, error), a);
    tool->lower(*tool->parse(json{{"lut", other}}, error), b);
    ASSERT_EQ(a.size(), 1u);
    ASSERT_EQ(b.size(), 1u);
    EXPECT_NE(a[0].kernel_key, b[0].kernel_key);
}

TEST(LutTest, TheLibraryKeepsWhatItIsGivenAndAsksItsLoaderOnce)
{
    CleanLibrary clean;
    auto &library = LutLibrary::instance();
    EXPECT_EQ(library.find(""), nullptr);
    EXPECT_EQ(library.find(std::string(64, 'b')), nullptr);
    int asked = 0;
    const auto stored = std::make_shared<Lut3D>(Lut3D::identity(3));
    const std::string id = stored->id();
    library.configure([&asked, stored, id](const std::string &wanted) -> std::shared_ptr<const Lut3D> {
        ++asked;
        return wanted == id ? stored : nullptr;
    });
    EXPECT_EQ(library.find(id), stored);
    EXPECT_EQ(library.find(id), stored);
    EXPECT_EQ(asked, 1);
    library.forget(id);
    EXPECT_EQ(library.find(id), stored);
    EXPECT_EQ(asked, 2);
    EXPECT_EQ(library.find(std::string(64, 'c')), nullptr);
    EXPECT_EQ(asked, 3);
}
