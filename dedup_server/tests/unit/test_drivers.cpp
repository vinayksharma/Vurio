// LOOK-4/5 (docs/todo_film_looks.md): scene signals measured from a picture
// and its exposure, and drivers that write a chain's numbers from them.
// Pure: no files, no database.

#include <gtest/gtest.h>
#include <cmath>
#include <opencv2/imgproc.hpp>
#include <string>

#include "adjustments/adjustment_document.hpp"
#include "adjustments/drivers.hpp"
#include "adjustments/render_plan.hpp"
#include "adjustments/scene_signals.hpp"
#include "adjustments/tool_registry.hpp"

using namespace MediaDedup::Adjustments;
using nlohmann::json;

namespace
{
    cv::Mat flat(int b, int g, int r) { return cv::Mat(300, 400, CV_8UC3, cv::Scalar(b, g, r)); }

    SceneSignals::Exposure exposure(double iso, double shutter, double aperture)
    {
        SceneSignals::Exposure e;
        e.iso = iso;
        e.shutter_seconds = shutter;
        e.aperture = aperture;
        return e;
    }

    SceneSignals signals(std::initializer_list<std::pair<const std::string, double>> v)
    {
        SceneSignals s;
        s.values = std::map<std::string, double>(v);
        return s;
    }

    const ToolRegistry &reg() { return ToolRegistry::instance(); }
}

TEST(SceneSignalsTest, CatalogueHasFourPlainAndFourCameraSignals)
{
    int plain = 0, advanced = 0;
    for (const SignalSpec &s : SceneSignals::catalogue())
    {
        EXPECT_FALSE(s.label.empty());
        EXPECT_LT(s.min, s.max);
        (s.advanced ? advanced : plain)++;
    }
    EXPECT_EQ(plain, 4);
    EXPECT_EQ(advanced, 4);
    EXPECT_NE(SceneSignals::find("scene_brightness"), nullptr);
    EXPECT_EQ(SceneSignals::find("mood"), nullptr);
}

TEST(SceneSignalsTest, ExposureGivesSceneBrightnessAndNoise)
{
    // Mid-grey (118 is 0.18 linear) so the picture adds no offset.
    const cv::Mat grey = flat(118, 118, 118);
    // Sunny 16: f/16, 1/100 s, ISO 100 -> EV 14.64.
    SceneSignals sun = SceneSignals::measure(grey, exposure(100, 1.0 / 100, 16));
    EXPECT_NEAR(sun.value("exposure_value"), 14.64, 0.01);
    EXPECT_NEAR(sun.value("scene_brightness"), 1.0, 1e-9) << "clamped at the top";
    EXPECT_NEAR(sun.value("noise"), 0.0, 1e-9);
    EXPECT_DOUBLE_EQ(sun.value("iso"), 100);
    // A street at night: f/1.8, 1/30 s, ISO 3200 -> EV 1.60.
    SceneSignals night = SceneSignals::measure(grey, exposure(3200, 1.0 / 30, 1.8));
    EXPECT_NEAR(night.value("exposure_value"), 1.60, 0.01);
    EXPECT_NEAR(night.value("scene_brightness"), (1.60 + 2) / 16, 0.01);
    EXPECT_NEAR(night.value("noise"), 5.0 / 7.0, 1e-6);
    // The same exposure on a picture two stops under mid-grey reads darker.
    SceneSignals under = SceneSignals::measure(flat(61, 61, 61), exposure(3200, 1.0 / 30, 1.8));
    EXPECT_NEAR(night.value("scene_brightness") - under.value("scene_brightness"), 2.0 / 16, 0.01);
}

TEST(SceneSignalsTest, WithoutExposureThePictureAloneAnswers)
{
    SceneSignals grey = SceneSignals::measure(flat(118, 118, 118), {});
    EXPECT_FALSE(grey.has("iso"));
    EXPECT_FALSE(grey.has("exposure_value"));
    EXPECT_NEAR(grey.value("scene_brightness"), 0.5, 0.01);
    EXPECT_NEAR(grey.value("light_colour"), 0.5, 1e-6);
    EXPECT_NEAR(grey.value("highlights"), 0.0, 1e-9);
    EXPECT_NEAR(grey.value("noise"), 0.0, 1e-6) << "a flat field has no noise";
    EXPECT_LT(SceneSignals::measure(flat(20, 20, 20), {}).value("scene_brightness"), 0.15);

    EXPECT_GT(SceneSignals::measure(flat(60, 110, 200), {}).value("light_colour"), 0.8) << "tungsten";
    EXPECT_LT(SceneSignals::measure(flat(200, 110, 60), {}).value("light_colour"), 0.2) << "shade";

    cv::Mat lamps = flat(10, 10, 10);
    cv::rectangle(lamps, cv::Rect(0, 0, 200, 18), cv::Scalar(255, 255, 255), cv::FILLED); // 3 % of the frame
    EXPECT_NEAR(SceneSignals::measure(lamps, {}).value("highlights"), 0.6, 0.05);

    cv::Mat noisy(300, 400, CV_8UC3);
    cv::RNG rng(3);
    rng.fill(noisy, cv::RNG::NORMAL, cv::Scalar(118, 118, 118), cv::Scalar(30, 30, 30));
    EXPECT_GT(SceneSignals::measure(noisy, {}).value("noise"), 0.3);

    // The measurement does not depend on the size it is given.
    cv::Mat big;
    cv::resize(lamps, big, cv::Size(1600, 1200), 0, 0, cv::INTER_NEAREST);
    EXPECT_NEAR(SceneSignals::measure(big, {}).value("scene_brightness"),
                SceneSignals::measure(lamps, {}).value("scene_brightness"), 0.01);

    // CAP-1a: what conditions read beside the signals.
    EXPECT_NEAR(grey.value("shadows"), 0.0, 1e-9);
    EXPECT_NEAR(grey.value("contrast"), 0.0, 1e-9) << "one tone";
    EXPECT_NEAR(grey.value("colourfulness"), 0.0, 1e-6);
    const SceneSignals lit = SceneSignals::measure(lamps, {});
    EXPECT_NEAR(lit.value("shadows"), 0.0, 1e-9) << "10 is dark, not crushed";
    cv::Mat crushed = flat(118, 118, 118);
    cv::rectangle(crushed, cv::Rect(0, 0, 200, 18), cv::Scalar(2, 3, 1), cv::FILLED); // 3 % of the frame
    EXPECT_NEAR(SceneSignals::measure(crushed, {}).value("shadows"), 0.6, 0.05);
    cv::Mat halves = flat(20, 20, 20);
    cv::rectangle(halves, cv::Rect(0, 0, 200, 300), cv::Scalar(230, 230, 230), cv::FILLED);
    EXPECT_NEAR(SceneSignals::measure(halves, {}).value("contrast"), 210.0 / 255.0, 0.02);
    EXPECT_NEAR(SceneSignals::measure(halves, {}).value("colourfulness"), 0.0, 1e-6);
    cv::Mat vivid = flat(30, 30, 220); // red
    cv::rectangle(vivid, cv::Rect(0, 0, 200, 300), cv::Scalar(220, 60, 30), cv::FILLED); // blue
    EXPECT_GT(SceneSignals::measure(vivid, {}).value("colourfulness"), 0.9);
    EXPECT_LT(SceneSignals::measure(flat(110, 118, 126), {}).value("colourfulness"), 0.1) << "a faint cast";

    // Black and white, plain or toned, against colour however muted.
    EXPECT_EQ(grey.value("monochrome", -1), 1.0);
    EXPECT_EQ(SceneSignals::measure(halves, {}).value("monochrome", -1), 1.0);
    EXPECT_EQ(SceneSignals::measure(vivid, {}).value("monochrome", -1), 0.0);
    cv::Mat sepia(300, 400, CV_8UC3), split_toned(300, 400, CV_8UC3), muted(300, 400, CV_8UC3);
    for (int y = 0; y < 300; ++y)
        for (int x = 0; x < 400; ++x)
        {
            const double v = x / 399.0; // a ramp of tones, black to white
            sepia.at<cv::Vec3b>(y, x) = cv::Vec3b(cv::saturate_cast<uchar>(255 * v * 0.72), cv::saturate_cast<uchar>(255 * v * 0.9),
                                                  cv::saturate_cast<uchar>(255 * v));
            // Blue shadows, yellow highlights.
            split_toned.at<cv::Vec3b>(y, x) = cv::Vec3b(cv::saturate_cast<uchar>(255 * (v + 0.10 * (1 - v) - 0.08 * v)),
                                                        cv::saturate_cast<uchar>(255 * v),
                                                        cv::saturate_cast<uchar>(255 * (v - 0.06 * (1 - v) + 0.08 * v)));
            // The same tones, faintly green above and faintly red below.
            const double g = y < 150 ? 1.06 : 0.94, r = y < 150 ? 0.94 : 1.06;
            muted.at<cv::Vec3b>(y, x) = cv::Vec3b(cv::saturate_cast<uchar>(255 * v * 0.95), cv::saturate_cast<uchar>(255 * v * 0.95 * g),
                                                  cv::saturate_cast<uchar>(255 * v * 0.95 * r));
        }
    EXPECT_EQ(SceneSignals::measure(sepia, {}).value("monochrome", -1), 1.0) << "one tint that follows the tones";
    EXPECT_EQ(SceneSignals::measure(split_toned, {}).value("monochrome", -1), 1.0) << "two tints that follow the tones";
    EXPECT_EQ(SceneSignals::measure(muted, {}).value("monochrome", -1), 0.0) << "two colours at the same tone";

    SceneSignals none = SceneSignals::measure(cv::Mat(), {});
    EXPECT_TRUE(none.values.empty());
    EXPECT_TRUE(SceneSignals::measure(cv::Mat(), exposure(100, 0.01, 8)).has("scene_brightness"));
}

TEST(SceneSignalsTest, AStandInBaseIsMeasuredButNotRemembered)
{
    // A RAW without its preview decodes to a stand-in that is stops away
    // from the real base: the reading must follow the base once it exists.
    bool stand_in = true;
    int loads = 0;
    auto &service = SignalService::instance();
    service.configure(
        [&](const std::string &, int, Size &) {
            ++loads;
            return cv::Mat(32, 32, CV_8UC3, stand_in ? cv::Scalar(20, 20, 20) : cv::Scalar(120, 120, 120));
        },
        [](const std::string &) { return SceneSignals::Exposure(); },
        [&](const std::string &) { return stand_in; });
    const double dark = service.forFile("/raw.dng").value(SceneSignals::kSceneBrightness);
    EXPECT_EQ(service.forFile("/raw.dng").value(SceneSignals::kSceneBrightness), dark);
    EXPECT_EQ(loads, 2) << "the stand-in is measured each time";
    stand_in = false;
    const double real = service.forFile("/raw.dng").value(SceneSignals::kSceneBrightness);
    EXPECT_GT(real, dark + 0.2) << "the reading follows the real base";
    EXPECT_EQ(service.forFile("/raw.dng").value(SceneSignals::kSceneBrightness), real);
    EXPECT_EQ(loads, 3) << "and is remembered from then on";
    service.reset();
}

TEST(DriversTest, EvaluateInterpolatesAndHoldsTheEnds)
{
    json d = {{"signal", "scene_brightness"}, {"points", {{0.2, 0.6}, {0.6, 0.2}, {0.8, 0.1}}}};
    double v = 0;
    ASSERT_TRUE(Drivers::evaluate(d, signals({{"scene_brightness", 0.4}}), v));
    EXPECT_NEAR(v, 0.4, 1e-9);
    ASSERT_TRUE(Drivers::evaluate(d, signals({{"scene_brightness", 0.7}}), v));
    EXPECT_NEAR(v, 0.15, 1e-9);
    ASSERT_TRUE(Drivers::evaluate(d, signals({{"scene_brightness", 0.0}}), v));
    EXPECT_NEAR(v, 0.6, 1e-9);
    ASSERT_TRUE(Drivers::evaluate(d, signals({{"scene_brightness", 1.0}}), v));
    EXPECT_NEAR(v, 0.1, 1e-9);
    EXPECT_FALSE(Drivers::evaluate(d, signals({{"noise", 0.5}}), v)) << "the photo lacks the signal";
    json one = {{"signal", "noise"}, {"points", {{0.5, 0.3}}}};
    ASSERT_TRUE(Drivers::evaluate(one, signals({{"noise", 0.9}}), v));
    EXPECT_NEAR(v, 0.3, 1e-9) << "one point is a constant";
}

TEST(DriversTest, ValidationNamesWhatIsWrong)
{
    auto check = [](json chain)
    {
        std::string error;
        return Drivers::validate(chain, reg(), error) ? std::string() : error;
    };
    auto grain = [](json drivers) { return json::array({{{"id", "g"}, {"tool", "grain"}, {"drivers", drivers}}}); };
    json ok = {{"signal", "scene_brightness"}, {"points", {{0.2, 0.5}, {0.8, 0.1}}}};
    EXPECT_EQ(check(grain({{"amount", ok}, {"strength", ok}})), "");
    EXPECT_NE(check(grain({{"sparkle", ok}})).find("no parameter 'sparkle'"), std::string::npos);
    EXPECT_NE(check(grain({{"amount", {{"signal", "mood"}, {"points", {{0, 0}}}}}})).find("unknown signal"), std::string::npos);
    EXPECT_NE(check(grain({{"amount", {{"signal", "noise"}, {"points", json::array()}}}})).find("1 to 8 points"), std::string::npos);
    EXPECT_NE(check(grain({{"amount", {{"signal", "noise"}, {"points", {{0.5, 0.1}, {0.5, 0.2}}}}}})).find("increasing"), std::string::npos);
    EXPECT_NE(check(grain({{"amount", {{"signal", "noise"}, {"points", {{0.5, 7}}}}}})).find("limits"), std::string::npos);
    EXPECT_NE(check(json::array({{{"tool", "luma_key"}, {"drivers", {{"keep", ok}}}}})).find("not a number"), std::string::npos);
    EXPECT_NE(check(json::array({{{"tool", "rotate"}, {"drivers", {{"strength", ok}}}}})).find("geometry"), std::string::npos);
    EXPECT_EQ(check(json::array({{{"tool", "from_the_future"}, {"drivers", {{"x", 1}}}}})), "") << "unknown tools are kept as they are";
    json lane = {{"id", "l"}, {"steps", json::array()}, {"drivers", {{"strength", ok}}}};
    EXPECT_EQ(check(json::array({{{"tool", "split"}, {"lanes", json::array({lane})}}})), "");
    lane["drivers"] = {{"blend", ok}};
    EXPECT_NE(check(json::array({{{"tool", "split"}, {"lanes", json::array({lane})}}})).find("only drive its strength"), std::string::npos);

    // A document carrying a bad driver does not compile.
    AdjustmentDocument d;
    d.chain = grain({{"sparkle", ok}});
    RenderPlan plan;
    std::string error;
    EXPECT_FALSE(d.compile(reg(), plan, error));
    EXPECT_NE(error.find("sparkle"), std::string::npos);
}

TEST(DriversTest, ResolveWritesValuesAndLeavesTheRevisionToThem)
{
    json chain = json::parse(R"([
        {"tool":"grain","params":{"version":1,"amount":0.25,"seed":1},
         "drivers":{"amount":{"signal":"scene_brightness","points":[[0.2,0.5],[0.8,0.1]]},
                    "seed":{"signal":"scene_brightness","points":[[0,10],[1,20]]},
                    "strength":{"signal":"noise","points":[[0,1],[1,0.5]]}}},
        {"tool":"split","lanes":[
          {"name":"Night only","steps":[{"tool":"exposure","params":{"version":1,"ev":0.5},
              "drivers":{"ev":{"signal":"iso","points":[[100,0],[6400,1]]}}}],
           "drivers":{"strength":{"signal":"scene_brightness","points":[[0.3,1],[0.5,0]]}}}]}])");
    EXPECT_TRUE(Drivers::hasAny(chain));
    EXPECT_FALSE(Drivers::hasAny(json::parse(R"([{"tool":"grain","params":{"amount":0.2}}])")));

    json night = chain;
    EXPECT_EQ(Drivers::resolve(night, signals({{"scene_brightness", 0.2}, {"noise", 0.5}}), reg()), 4)
        << "iso is missing, so the lane step keeps its value";
    EXPECT_NEAR(night[0]["params"]["amount"].get<double>(), 0.5, 1e-9);
    EXPECT_EQ(night[0]["params"]["seed"].get<int>(), 12) << "integers are rounded";
    EXPECT_NEAR(night[0]["strength"].get<double>(), 0.75, 1e-9);
    EXPECT_NEAR(night[1]["lanes"][0]["merge"]["strength"].get<double>(), 1.0, 1e-9);
    EXPECT_NEAR(night[1]["lanes"][0]["steps"][0]["params"]["ev"].get<double>(), 0.5, 1e-9);
    EXPECT_TRUE(night[0].contains("drivers")) << "the driver stays with the node";

    json day = chain;
    Drivers::resolve(day, signals({{"scene_brightness", 0.9}, {"noise", 0.0}, {"iso", 100}}), reg());
    EXPECT_NEAR(day[0]["params"]["amount"].get<double>(), 0.1, 1e-9);
    EXPECT_NEAR(day[1]["lanes"][0]["merge"]["strength"].get<double>(), 0.0, 1e-9);

    auto compiled = [](const json &c, RenderPlan &plan)
    {
        AdjustmentDocument d;
        d.chain = c;
        d.ensureNodeIds();
        std::string error;
        EXPECT_TRUE(d.compile(reg(), plan, error)) << error;
        return d.revision();
    };
    RenderPlan night_plan, day_plan;
    int night_rev = compiled(night, night_plan), day_rev = compiled(day, day_plan);
    EXPECT_NE(night_rev, day_rev) << "different values, different renders";
    EXPECT_EQ(night_plan.nodes().size(), 2u);
    EXPECT_EQ(day_plan.nodes().size(), 1u) << "the lane at strength 0 is dropped: the conditional lane";

    // The drivers themselves are not part of what renders.
    json bare = night;
    bare[0].erase("drivers");
    bare[1]["lanes"][0].erase("drivers");
    bare[1]["lanes"][0]["steps"][0].erase("drivers");
    EXPECT_EQ(AdjustmentDocument::canonicalOf(bare), AdjustmentDocument::canonicalOf(night));
    EXPECT_EQ(Drivers::canonical(bare), "");
    EXPECT_NE(Drivers::canonical(night), "");
    EXPECT_EQ(Drivers::canonical(night), Drivers::canonical(day)) << "the same drivers whatever they resolved to";
}

// ---- CAP-1b: a driver that follows a recipe parameter -------------------

namespace
{
    // A value of `tool` that follows parameter `id`, declared 0..1.
    json follows(const std::string &id, double def, json points, json extra = json::object())
    {
        json d = {{"param", id}, {"points", points}, {"declaration", {{"label", "Knob"}, {"min", 0}, {"max", 1}, {"default", def}}}};
        d.update(extra);
        return d;
    }
    json grain(json driver, const std::string &group = "")
    {
        json n = {{"id", "g" + group}, {"tool", "grain"}, {"params", {{"version", 1}, {"amount", 0.1}}}, {"drivers", {{"amount", driver}}}};
        if (!group.empty())
            n["group"] = {{"id", group}, {"name", "Recipe"}};
        return n;
    }
}

TEST(RecipeParametersTest, ADriverFollowsItsParameterAtTheDefaultOrTheValue)
{
    const SceneSignals none;
    double v = -1;
    // The default until a value is set; linear between the points.
    ASSERT_TRUE(Drivers::evaluate(follows("strength", 0.5, {{0, 0.0}, {1, 0.6}}), none, v));
    EXPECT_NEAR(v, 0.3, 1e-9);
    ASSERT_TRUE(Drivers::evaluate(follows("strength", 0.5, {{0, 0.0}, {1, 0.6}}, {{"value", 1.0}}), none, v));
    EXPECT_NEAR(v, 0.6, 1e-9);
    // Without its declaration it has nothing to read.
    EXPECT_FALSE(Drivers::evaluate(json{{"param", "strength"}, {"points", {{0, 0.0}, {1, 0.6}}}}, none, v));

    json chain = json::array({grain(follows("strength", 0.5, {{0, 0.0}, {1, 0.6}}))});
    std::string error;
    ASSERT_TRUE(Drivers::validate(chain, reg(), error)) << error;
    EXPECT_EQ(Drivers::resolve(chain, none, reg()), 1);
    EXPECT_NEAR(chain[0]["params"]["amount"].get<double>(), 0.3, 1e-9);
}

TEST(RecipeParametersTest, ValidationNamesWhatIsWrongWithAParameter)
{
    std::string error;
    const auto refused = [&](json driver, const std::string &needle) {
        error.clear();
        const json chain = json::array({grain(driver)});
        EXPECT_FALSE(Drivers::validate(chain, reg(), error)) << driver.dump();
        EXPECT_NE(error.find(needle), std::string::npos) << error;
    };
    refused(json{{"param", "strength"}, {"points", {{0, 0.0}}}}, "not declared");
    refused(follows("Strength", 0.5, {{0, 0.0}}), "lower-case");
    refused(follows("strength", 0.5, {{0, 0.0}}, {{"signal", "noise"}}), "not both");
    refused(follows("strength", 2.0, {{0, 0.0}}), "default is outside");
    refused(follows("strength", 0.5, {{0, 0.0}}, {{"value", 3.0}}), "outside its limits");
    refused(follows("strength", 0.5, {{0, 0.0}, {1, 7.0}}), "outside the limits of what it drives");
    json flat = follows("strength", 0.5, {{0, 0.0}});
    flat["declaration"]["max"] = 0;
    flat["declaration"]["default"] = 0;
    refused(flat, "min must be below max");
}

TEST(RecipeParametersTest, MovingAKnobWritesOnlyWhatFollowsItInItsOwnRecipe)
{
    // Two applications of recipes that both have "strength", and a step
    // that follows a signal.
    json chain = json::array({grain(follows("strength", 0.5, {{0, 0.0}, {1, 0.6}}), "aaa"),
                              grain(follows("strength", 0.5, {{0, 0.0}, {1, 0.6}}), "bbb"),
                              {{"id", "s"},
                               {"tool", "grain"},
                               {"params", {{"version", 1}, {"amount", 0.11}}},
                               {"drivers", {{"amount", {{"signal", "noise"}, {"points", {{0, 0.0}, {1, 1.0}}}}}}}}});
    std::string error;
    int changed = 0;
    const std::string a = "aaa";
    ASSERT_TRUE(Drivers::setParameters(chain, {{"strength", 1.0}}, reg(), &a, error, &changed)) << error;
    EXPECT_EQ(changed, 1);
    EXPECT_NEAR(chain[0]["params"]["amount"].get<double>(), 0.6, 1e-9);
    EXPECT_NEAR(chain[0]["drivers"]["amount"]["value"].get<double>(), 1.0, 1e-9);
    EXPECT_NEAR(chain[1]["params"]["amount"].get<double>(), 0.1, 1e-9) << "the other recipe's knob did not move";
    EXPECT_FALSE(chain[1]["drivers"]["amount"].contains("value"));
    EXPECT_NEAR(chain[2]["params"]["amount"].get<double>(), 0.11, 1e-9) << "a signal's value is not touched";

    // Held within the limits; a name that is no knob there is refused.
    ASSERT_TRUE(Drivers::setParameters(chain, {{"strength", 9.0}}, reg(), &a, error, &changed)) << error;
    EXPECT_NEAR(chain[0]["drivers"]["amount"]["value"].get<double>(), 1.0, 1e-9);
    EXPECT_FALSE(Drivers::setParameters(chain, {{"warmth", 0.5}}, reg(), &a, error));
    EXPECT_NE(error.find("warmth"), std::string::npos);
    const std::string ungrouped;
    EXPECT_FALSE(Drivers::setParameters(chain, {{"strength", 0.2}}, reg(), &ungrouped, error))
        << "no step outside a recipe follows it";

    // What each recipe's knobs are, and where they stand.
    const json of_a = Drivers::parameters(chain, &a);
    ASSERT_EQ(of_a.size(), 1u);
    EXPECT_EQ(of_a[0]["id"], "strength");
    EXPECT_EQ(of_a[0]["label"], "Knob");
    EXPECT_NEAR(of_a[0]["value"].get<double>(), 1.0, 1e-9);
    const std::string b = "bbb";
    EXPECT_NEAR(Drivers::parameters(chain, &b)[0]["value"].get<double>(), 0.5, 1e-9);
    EXPECT_EQ(Drivers::parameters(chain, nullptr).size(), 1u) << "one id is listed once";

    // A knob inside a branch belongs to the recipe of the split it is in.
    json split = {{"id", "sp"},
                  {"tool", "split"},
                  {"group", {{"id", "ccc"}, {"name", "R"}}},
                  {"lanes", json::array({json{{"id", "l1"},
                                              {"drivers", {{"strength", follows("mix", 1.0, {{0, 0.0}, {1, 1.0}})}}},
                                              {"steps", json::array({grain(follows("mix", 1.0, {{0, 0.0}, {1, 0.4}}))})}}})}};
    json nested = json::array({split});
    const std::string c = "ccc";
    ASSERT_TRUE(Drivers::setParameters(nested, {{"mix", 0.5}}, reg(), &c, error, &changed)) << error;
    EXPECT_EQ(changed, 2);
    EXPECT_NEAR(nested[0]["lanes"][0]["merge"]["strength"].get<double>(), 0.5, 1e-9);
    EXPECT_NEAR(nested[0]["lanes"][0]["steps"][0]["params"]["amount"].get<double>(), 0.2, 1e-9);
}

TEST(RecipeParametersTest, AFileListsParametersOnceAndTheChainCarriesThem)
{
    const json declared = json::array({json{{"id", "strength"}, {"label", "Strength"}, {"min", 0}, {"max", 1}, {"default", 0.25}}});
    const json named = {{"param", "strength"}, {"points", {{0, 0.0}, {1, 0.6}}}};
    json chain = json::array({grain(named), grain(named)});
    std::string error;
    ASSERT_TRUE(Drivers::inlineParameters(chain, declared, error)) << error;
    ASSERT_TRUE(Drivers::validate(chain, reg(), error)) << error;
    ASSERT_TRUE(Drivers::validateParameters(chain, error)) << error;
    EXPECT_EQ(chain[1]["drivers"]["amount"]["declaration"]["label"], "Strength");

    // And back: the same list, the drivers only naming it.
    json back = chain;
    EXPECT_EQ(Drivers::hoistParameters(back).dump(), declared.dump());
    EXPECT_EQ(back[0]["drivers"]["amount"].dump(), named.dump());
    EXPECT_TRUE(Drivers::hoistParameters(back).empty()) << "nothing left to take out";

    // Refused: a name the list does not have, a parameter nothing follows,
    // one declared twice, a malformed one.
    json undeclared = json::array({grain(json{{"param", "warmth"}, {"points", {{0, 0.0}}}})});
    EXPECT_FALSE(Drivers::inlineParameters(undeclared, declared, error));
    EXPECT_NE(error.find("warmth"), std::string::npos);
    json none = json::array({json{{"tool", "grain"}, {"params", {{"version", 1}}}}});
    EXPECT_FALSE(Drivers::inlineParameters(none, declared, error));
    EXPECT_NE(error.find("not used"), std::string::npos);
    json twice = declared;
    twice.push_back(declared[0]);
    json again = json::array({grain(named)});
    EXPECT_FALSE(Drivers::inlineParameters(again, twice, error));
    EXPECT_NE(error.find("twice"), std::string::npos);
    EXPECT_FALSE(Drivers::inlineParameters(again, json::array({json{{"id", "strength"}, {"min", 0}}}), error));
    // A chain with no parameters and a file with no list: nothing to do.
    EXPECT_TRUE(Drivers::inlineParameters(none, json(), error)) << error;

    // One id is one parameter throughout a recipe.
    json clash = json::array({grain(follows("strength", 0.5, {{0, 0.0}})), grain(follows("strength", 0.7, {{0, 0.0}}))});
    EXPECT_FALSE(Drivers::validateParameters(clash, error));
    EXPECT_NE(error.find("two different default"), std::string::npos);
}

TEST(RecipeParametersTest, ARecipeIsItsKnobsAndTheirDefaultsNotWhereTheyStand)
{
    const json a = json::array({grain(follows("strength", 0.5, {{0, 0.0}, {1, 0.6}}))});
    json moved = a;
    moved[0]["drivers"]["amount"]["value"] = 0.9;
    moved[0]["drivers"]["amount"]["declaration"]["label"] = "Other words";
    EXPECT_EQ(Drivers::canonical(a), Drivers::canonical(moved));
    json other_default = json::array({grain(follows("strength", 0.6, {{0, 0.0}, {1, 0.6}}))});
    EXPECT_NE(Drivers::canonical(a), Drivers::canonical(other_default));
    json other_name = json::array({grain(follows("power", 0.5, {{0, 0.0}, {1, 0.6}}))});
    EXPECT_NE(Drivers::canonical(a), Drivers::canonical(other_name));
    EXPECT_TRUE(Drivers::hasAny(a));

    // Saved as a recipe, the value a knob was left at is its default.
    Drivers::valuesToDefaults(moved);
    EXPECT_FALSE(moved[0]["drivers"]["amount"].contains("value"));
    EXPECT_NEAR(moved[0]["drivers"]["amount"]["declaration"]["default"].get<double>(), 0.9, 1e-9);
}
