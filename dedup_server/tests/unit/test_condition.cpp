// SPEC-1: pipeline conditions (CEL) and the published conformance cases.

#include "adjustments/condition.hpp"
#include "adjustments/picture_facts.hpp"

#include <fstream>
#include <gtest/gtest.h>
#include <nlohmann/json.hpp>
#include <sstream>

using MediaDedup::Adjustments::ConditionEngine;
using nlohmann::json;

namespace
{
    json conformance()
    {
        std::ifstream in(std::string(VURIO_SPEC_DIR) + "/pipeline/v1/conformance.json");
        std::stringstream text;
        text << in.rdbuf();
        return json::parse(text.str(), nullptr, false);
    }
}

TEST(ConditionTest, TheEnvironmentLoads)
{
    std::string error;
    EXPECT_TRUE(ConditionEngine::instance().ready(&error)) << error;
    EXPECT_NE(ConditionEngine::environmentYaml().find(ConditionEngine::kEnvironmentName), std::string::npos);
}

// The cases every implementation of the specification must agree on.
TEST(ConditionTest, EveryConformanceCaseGivesThePublishedAnswer)
{
    const json file = conformance();
    ASSERT_TRUE(file.is_object()) << "conformance.json is missing or not JSON";
    EXPECT_EQ(file.value("environment", ""), ConditionEngine::kEnvironmentName);
    const json &cases = file["cases"];
    ASSERT_GE(cases.size(), 20u);

    const auto &engine = ConditionEngine::instance();
    for (const auto &c : cases)
    {
        const std::string name = c.value("name", "");
        const std::string when = c.value("when", "");
        SCOPED_TRACE(name + ": " + when);
        std::string error;
        bool answer = false;
        const bool ran = engine.evaluate(when, c.value("bindings", json::object()), answer, error);
        if (c["expect"].is_boolean())
        {
            ASSERT_TRUE(ran) << error;
            EXPECT_EQ(answer, c["expect"].get<bool>());
            EXPECT_TRUE(engine.check(when, error)) << error;
        }
        else
        {
            ASSERT_EQ(c["expect"], "rejected");
            EXPECT_FALSE(engine.check(when, error));
            EXPECT_FALSE(error.empty());
            EXPECT_FALSE(ran);
        }
    }
}

TEST(ConditionTest, ACheckerErrorSaysWhereItIs)
{
    std::string error;
    EXPECT_FALSE(ConditionEngine::instance().check("source.isoo > 100.0", error));
    EXPECT_NE(error.find("isoo"), std::string::npos) << error;
}

TEST(ConditionTest, ABindingMustNameADeclaredVariableAndField)
{
    const auto &engine = ConditionEngine::instance();
    std::string error;
    bool answer = false;
    EXPECT_FALSE(engine.evaluate("true", json{{"layers", json::object()}}, answer, error));
    EXPECT_NE(error.find("layers"), std::string::npos) << error;
    EXPECT_FALSE(engine.evaluate("true", json{{"source", {{"isoo", 100}}}}, answer, error));
    EXPECT_FALSE(error.empty());
    EXPECT_FALSE(engine.evaluate("true", json::array(), answer, error));
}

TEST(ConditionTest, AFailureWhileRunningIsAnErrorNotAnAnswer)
{
    std::string error;
    bool answer = true;
    EXPECT_FALSE(ConditionEngine::instance().evaluate("1 / int(source.iso) > 0", json::object(), answer, error));
    EXPECT_FALSE(error.empty());
}

// SPEC-1e: what the app lists as available to a condition.
TEST(ConditionTest, TheFieldsAreTheEnvironmentsDeclarations)
{
    const auto fields = ConditionEngine::instance().fields();
    ASSERT_EQ(fields.size(), 39u);
    EXPECT_EQ(fields[0].path, "source.iso");
    EXPECT_EQ(fields[0].kind, "number");
    EXPECT_TRUE(fields[0].optional);
    bool model = false, noise = false, time = false, raw = false, faces = false;
    int measured_on_demand = 0;
    for (const auto &f : fields)
    {
        // CAP-1a: the values that cost a look at the picture.
        if (MediaDedup::Adjustments::PictureFacts::isCostly(f.path))
        {
            ++measured_on_demand;
            // (AUTO-2: a scene kind is a bool.)
            const char *kind = MediaDedup::Adjustments::PictureFacts::isBool(f.path) ? "bool" : "number";
            EXPECT_TRUE(f.kind == kind && f.optional) << f.path;
        }
        if (f.path == "source.camera_model")
            model = f.kind == "text" && f.optional;
        if (f.path == "scene.noise")
            noise = f.kind == "number" && !f.optional;
        // CAP-1a.
        if (f.path == "source.capture_time")
            time = f.kind == "time" && f.optional;
        if (f.path == "source.is_raw")
            raw = f.kind == "bool" && f.optional;
        if (f.path == "content.faces")
            faces = f.kind == "number" && f.optional;
        // Every field listed is one a condition may use.
        std::string error;
        EXPECT_TRUE(ConditionEngine::instance().check("has(" + f.path + ") || true", error) || !f.optional) << f.path;
    }
    EXPECT_TRUE(model);
    EXPECT_TRUE(noise);
    EXPECT_TRUE(time);
    EXPECT_TRUE(raw);
    EXPECT_TRUE(faces);
    EXPECT_EQ(measured_on_demand, 18) << "scene.sharpness, content.sky, content.people, content.subject, "
                                         "and AUTO-2's nine readings and five scene kinds";
}

// CAP-1b: a condition reads a recipe parameter as params.<id>.
TEST(ConditionTest, AParameterIsReadByItsId)
{
    const auto &engine = ConditionEngine::instance();
    std::string error;
    bool answer = false;
    ASSERT_TRUE(engine.check("params.warmth > 0", error)) << error;
    ASSERT_TRUE(engine.evaluate("params.warmth > 0", json{{"params", {{"warmth", 0.25}}}}, answer, error)) << error;
    EXPECT_TRUE(answer);
    ASSERT_TRUE(engine.evaluate("params.warmth > 0", json{{"params", {{"warmth", -0.5}}}}, answer, error)) << error;
    EXPECT_FALSE(answer);
    // One that is not bound has no answer: an error, as any failure while running.
    EXPECT_FALSE(engine.evaluate("params.warmth > 0", json{{"params", json::object()}}, answer, error));
    EXPECT_FALSE(error.empty());
    EXPECT_FALSE(engine.evaluate("params.warmth > 0", json::object(), answer, error));
    // Its values are numbers and nothing else.
    EXPECT_FALSE(engine.evaluate("true", json{{"params", {{"warmth", "warm"}}}}, answer, error));
    EXPECT_NE(error.find("warmth"), std::string::npos) << error;
    EXPECT_FALSE(engine.evaluate("true", json{{"params", 3}}, answer, error));
    // The fields list is the environment's fixed values: no parameter in it.
    for (const auto &f : engine.fields())
        EXPECT_NE(f.path.rfind("params.", 0), 0u) << f.path;
}

// ---------------------------------------------------------------------------
// CAP-1a: the values that cost a large decode or a detector run.
// ---------------------------------------------------------------------------
#include "adjustments/conditions.hpp"
#include <cmath>
#include <opencv2/imgproc.hpp>

namespace
{
    using MediaDedup::Adjustments::FactService;
    using MediaDedup::Adjustments::PictureFacts;
    namespace Conditions = MediaDedup::Adjustments::Conditions;

    // A picture with sharp edges all over: grey blocks of random tone.
    cv::Mat blocks(int width, int height, int block = 24, uint64_t seed = 7)
    {
        cv::RNG rng(seed);
        cv::Mat img(height, width, CV_8UC3);
        for (int y = 0; y < height; y += block)
            for (int x = 0; x < width; x += block)
            {
                const int v = rng.uniform(40, 216);
                cv::rectangle(img, cv::Rect(x, y, block, block), cv::Scalar(v, v, v), cv::FILLED);
            }
        return img;
    }

    cv::Mat blurred(const cv::Mat &img, double sigma)
    {
        cv::Mat out;
        cv::GaussianBlur(img, out, cv::Size(0, 0), sigma, sigma, cv::BORDER_REPLICATE);
        return out;
    }

    cv::Mat noisy(const cv::Mat &img, double sigma, uint64_t seed = 3)
    {
        cv::RNG rng(seed);
        cv::Mat noise(img.size(), CV_16SC3), wide, out;
        rng.fill(noise, cv::RNG::NORMAL, cv::Scalar::all(0), cv::Scalar::all(sigma)); // a value per channel
        img.convertTo(wide, CV_16SC3);
        wide += noise;
        wide.convertTo(out, CV_8UC3);
        return out;
    }

    // The fact service on pictures held in memory, by name.
    struct Facts
    {
        std::map<std::string, cv::Mat> pictures;
        std::map<std::string, int> decodes; // by "name@side"
        bool stand_in = false;

        explicit Facts(std::map<std::string, FactService::Source> more = {})
        {
            more[PictureFacts::kSharpness] = {PictureFacts::kSharpnessSide,
                                             [](const cv::Mat &base) { return PictureFacts::sharpness(base); }};
            FactService::instance().configure(
                [this](const std::string &file, int max_side, MediaDedup::Adjustments::Size &) {
                    ++decodes[file + "@" + std::to_string(max_side)];
                    auto it = pictures.find(file);
                    return it == pictures.end() ? cv::Mat() : it->second.clone();
                },
                std::move(more), [this](const std::string &) { return stand_in; });
        }
        ~Facts()
        {
            FactService::instance().reset();
            Conditions::configure(nullptr);
        }
    };
}

TEST(ConditionTest, SharpnessIsTheWidthOfThePicturesSharpestEdges)
{
    const cv::Mat sharp = blocks(2048, 1366);
    const auto w0 = PictureFacts::edgeWidth(sharp);
    ASSERT_TRUE(w0.has_value());
    EXPECT_LT(*w0, 1.1) << "ideal steps: about a pixel, which is what the measuring itself adds";
    EXPECT_NEAR(*PictureFacts::sharpness(sharp), 1.0, 1e-9);

    // A blur of sigma s reads as s on top of the pixel the measuring adds
    // (the two as a root of squares), and the sharpness falls with it.
    double before = *w0, sharpness_before = 1.0;
    for (double sigma : {1.0, 2.0, 3.0, 4.0})
    {
        const cv::Mat soft = blurred(sharp, sigma);
        const auto w = PictureFacts::edgeWidth(soft);
        ASSERT_TRUE(w.has_value());
        EXPECT_NEAR(*w, std::sqrt(sigma * sigma + 1.0), 0.25) << "sigma " << sigma;
        EXPECT_GT(*w, before);
        const double s = *PictureFacts::sharpness(soft);
        EXPECT_LE(s, sharpness_before);
        EXPECT_NEAR(s, PictureFacts::sharpnessOf(*w), 1e-12);
        before = *w;
        sharpness_before = s;
    }
    EXPECT_NEAR(PictureFacts::sharpnessOf(1.0), 1.0, 1e-12);
    EXPECT_NEAR(PictureFacts::sharpnessOf(2.5), 0.5, 1e-12);
    EXPECT_NEAR(PictureFacts::sharpnessOf(4.0), 0.0, 1e-12);
    EXPECT_NEAR(PictureFacts::sharpnessOf(9.0), 0.0, 1e-12);

    // Noise does not make a soft picture read as sharp: the edges are
    // looked for where the coarse gradient is, and noise has none.
    const cv::Mat soft = blurred(sharp, 2.0);
    EXPECT_NEAR(*PictureFacts::edgeWidth(noisy(soft, 5.0)), *PictureFacts::edgeWidth(soft), 0.2);

    // What is in focus counts, not how much of the picture is: one sharp
    // quarter in a picture blurred everywhere else reads as sharp.
    cv::Mat mixed = blurred(sharp, 4.0);
    sharp(cv::Rect(0, 0, 1024, 683)).copyTo(mixed(cv::Rect(0, 0, 1024, 683)));
    EXPECT_LT(*PictureFacts::edgeWidth(mixed), 1.2);

    // A larger picture is measured at 2048; a smaller one in its own
    // pixels, counted as if it were 2048 wide.
    cv::Mat large;
    cv::resize(sharp, large, cv::Size(4096, 2732), 0, 0, cv::INTER_NEAREST);
    EXPECT_LT(*PictureFacts::edgeWidth(large), 1.2);
    const cv::Mat half = blurred(blocks(1024, 683), 1.0);
    EXPECT_NEAR(*PictureFacts::edgeWidth(half), 2.0 * std::sqrt(2.0), 0.5) << "one pixel of 1024 is two of 2048";

    // Nothing to measure: no answer, not "blurred".
    EXPECT_FALSE(PictureFacts::edgeWidth(cv::Mat(600, 900, CV_8UC3, cv::Scalar(0, 0, 0))).has_value());
    EXPECT_FALSE(PictureFacts::sharpness(cv::Mat(600, 900, CV_8UC3, cv::Scalar(128, 128, 128))).has_value());
    EXPECT_FALSE(PictureFacts::edgeWidth(cv::Mat()).has_value());

    // The share of a coverage at or above a threshold.
    cv::Mat coverage(100, 100, CV_32FC1, cv::Scalar(0.2f));
    coverage(cv::Rect(0, 0, 100, 25)).setTo(0.9f);
    EXPECT_NEAR(PictureFacts::share(coverage, 0.5), 0.25, 1e-9);
    EXPECT_NEAR(PictureFacts::share(coverage, 0.1), 1.0, 1e-9);
    EXPECT_NEAR(PictureFacts::share(cv::Mat(), 0.5), 0.0, 1e-9);
}

TEST(ConditionTest, CostlyValuesAreMeasuredOnlyWhenAConditionReadsThem)
{
    int sky_runs = 0;
    Facts facts({{PictureFacts::kSky, {PictureFacts::kContentSide, [&sky_runs](const cv::Mat &base) -> std::optional<double> {
                                           ++sky_runs;
                                           return base.cols > base.rows ? 0.4 : 0.0;
                                       }}}});
    facts.pictures["/p/sharp.jpg"] = blocks(1200, 800);
    facts.pictures["/p/soft.jpg"] = blurred(blocks(1200, 800), 6.0);
    facts.pictures["/p/black.jpg"] = cv::Mat(800, 1200, CV_8UC3, cv::Scalar(0, 0, 0));
    auto &service = FactService::instance();

    // The handle the answering functions take names the photograph and
    // has none of the costly values; the engine refuses it as it is.
    const json handle = Conditions::bindingsFor("/p/sharp.jpg");
    EXPECT_EQ(handle.value(Conditions::kFile, ""), "/p/sharp.jpg");
    EXPECT_FALSE(handle["scene"].contains("sharpness"));
    EXPECT_EQ(service.measured(), 0);
    {
        bool answer = false;
        std::string error;
        EXPECT_FALSE(ConditionEngine::instance().evaluate("true", handle, answer, error));
    }

    // A chain that reads nothing costly measures nothing.
    json plain = json::parse(R"([{"tool":"exposure","when":"scene.brightness >= 0.0"},{"tool":"sharpen"}])");
    EXPECT_EQ(Conditions::resolve(plain, handle), 0);
    EXPECT_EQ(service.measured(), 0);
    EXPECT_TRUE(facts.decodes.empty());

    // One that reads the sharpness measures it, once, on the large decode,
    // and not the sky.
    const char *recipe = R"([
        {"tool":"sharpen","when":"has(scene.sharpness) && scene.sharpness < 0.5"},
        {"tool":"split","lanes":[{"name":"a","when":"scene.sharpness >= 0.5","steps":[{"tool":"clarity"}]}]}
    ])";
    json on_sharp = json::parse(recipe);
    EXPECT_EQ(Conditions::resolve(on_sharp, handle), 1);
    EXPECT_FALSE(on_sharp[0].value("enabled", true)) << "a sharp picture is not sharpened";
    EXPECT_TRUE(on_sharp[1]["lanes"][0].value("enabled", true));
    EXPECT_EQ(service.measured(), 1);
    EXPECT_EQ(facts.decodes["/p/sharp.jpg@2048"], 1);
    EXPECT_EQ(sky_runs, 0);

    json on_soft = json::parse(recipe);
    EXPECT_EQ(Conditions::resolve(on_soft, Conditions::bindingsFor("/p/soft.jpg")), 1);
    EXPECT_TRUE(on_soft[0].value("enabled", true));
    EXPECT_FALSE(on_soft[1]["lanes"][0].value("enabled", true));

    // Again: from memory.
    json again = json::parse(recipe);
    Conditions::resolve(again, handle);
    Conditions::answer(again, handle);
    EXPECT_EQ(service.measured(), 2);
    EXPECT_EQ(facts.decodes["/p/sharp.jpg@2048"], 1);

    // A black frame has no sharpness: has() says so, and that answer is
    // remembered too.
    json on_black = json::parse(recipe);
    EXPECT_EQ(Conditions::resolve(on_black, Conditions::bindingsFor("/p/black.jpg")), 2);
    Conditions::resolve(on_black, Conditions::bindingsFor("/p/black.jpg"));
    EXPECT_EQ(facts.decodes["/p/black.jpg@2048"], 1);

    // The editor's values: everything the photograph has, ready for the
    // engine. The sky is measured now, on the small decode.
    const json values = Conditions::valuesFor("/p/sharp.jpg");
    EXPECT_FALSE(values.contains(Conditions::kFile));
    EXPECT_GT(values["scene"]["sharpness"].get<double>(), 0.7) << "sharp, for a picture 1200 pixels wide";
    EXPECT_NEAR(values["content"]["sky"].get<double>(), 0.4, 1e-9);
    EXPECT_FALSE(values["content"].contains("people")) << "nothing here can measure it";
    EXPECT_EQ(sky_runs, 1);
    EXPECT_EQ(facts.decodes["/p/sharp.jpg@512"], 1);
    bool answer = false;
    std::string error;
    ASSERT_TRUE(ConditionEngine::instance().evaluate("content.sky > 0.1 && scene.sharpness > 0.7", values, answer, error)) << error;
    EXPECT_TRUE(answer);
    EXPECT_FALSE(Conditions::valuesFor("/p/black.jpg")["scene"].contains("sharpness"));

    // Measured on a stand-in (a RAW not yet developed): answered, not kept.
    facts.pictures["/p/raw.arw"] = blocks(1200, 800);
    facts.stand_in = true;
    EXPECT_TRUE(Conditions::valuesFor("/p/raw.arw", {PictureFacts::kSharpness})["scene"].contains("sharpness"));
    facts.stand_in = false;
    Conditions::valuesFor("/p/raw.arw", {PictureFacts::kSharpness});
    Conditions::valuesFor("/p/raw.arw", {PictureFacts::kSharpness});
    EXPECT_EQ(facts.decodes["/p/raw.arw@2048"], 2);

    // A file that cannot be read has no costly values, and is tried again.
    EXPECT_FALSE(Conditions::valuesFor("/p/missing.jpg")["scene"].contains("sharpness"));
    facts.pictures["/p/missing.jpg"] = blocks(900, 600);
    EXPECT_TRUE(Conditions::valuesFor("/p/missing.jpg")["scene"].contains("sharpness"));

    service.forget("/p/sharp.jpg");
    Conditions::valuesFor("/p/sharp.jpg", {PictureFacts::kSharpness});
    EXPECT_EQ(facts.decodes["/p/sharp.jpg@2048"], 2);
}

// AUTO-2: what Auto reads of a photograph comes from one look at it, however
// many of the values a pipeline's conditions read; a scene kind is a bool.
TEST(ConditionTest, ReadingsThatComeTogetherAreMeasuredOnce)
{
    int looks = 0, kind_looks = 0;
    bool embedded = false;
    FactService::instance().configure(
        nullptr, {}, nullptr,
        {FactService::Bundle{PictureFacts::readingPaths(),
                             [&looks](const std::string &file) -> std::optional<std::map<std::string, double>> {
                                 ++looks;
                                 if (file == "/p/unreadable.jpg")
                                     return std::nullopt;
                                 // A picture with a sky and no skin: what it does not have is left out.
                                 return std::map<std::string, double>{{PictureFacts::kHaze, 0.6},
                                                                      {PictureFacts::kRange, 0.5},
                                                                      {PictureFacts::kSkyBrightness, 0.9},
                                                                      {PictureFacts::kGroundBrightness, 0.3}};
                             }},
         FactService::Bundle{PictureFacts::kindPaths(),
                             [&kind_looks, &embedded](const std::string &) -> std::optional<std::map<std::string, double>> {
                                 ++kind_looks;
                                 if (!embedded)
                                     return std::nullopt; // the library has not looked at it yet
                                 return std::map<std::string, double>{{"scene.sunset", 1.0}, {"scene.night", 0.0},
                                                                      {"scene.fog", 0.0},    {"scene.snow", 0.0},
                                                                      {"scene.indoor", 0.0}};
                             }}});
    struct Reset
    {
        ~Reset()
        {
            FactService::instance().reset();
            Conditions::configure(nullptr);
        }
    } reset;

    const char *recipe = R"J([
        {"tool":"dehaze","when":"scene.haze >= 0.35 && scene.range < 0.9 && !scene.fog"},
        {"tool":"exposure","when":"content.sky_brightness - content.ground_brightness > 0.3"},
        {"tool":"white_balance","when":"!scene.sunset"},
        {"tool":"sharpen","when":"has(content.skin) && content.skin_brightness < 0.35"},
        {"tool":"rotate","when":"has(scene.tilt)"}
    ])J";
    // Before the library has an embedding: the kinds are absent (false to
    // a condition), asked for again the next time.
    json first = json::parse(recipe);
    EXPECT_EQ(Conditions::resolve(first, Conditions::bindingsFor("/p/hazy.jpg")), 2) << first.dump();
    EXPECT_TRUE(first[0].value("enabled", true));
    EXPECT_TRUE(first[1].value("enabled", true));
    EXPECT_TRUE(first[2].value("enabled", true)) << "not known to be a sunset";
    EXPECT_FALSE(first[3].value("enabled", true)) << "no skin: no value";
    EXPECT_FALSE(first[4].value("enabled", true)) << "no horizon found";
    EXPECT_EQ(looks, 1) << "five readings, one look";
    EXPECT_EQ(kind_looks, 1);

    embedded = true;
    json second = json::parse(recipe);
    EXPECT_EQ(Conditions::resolve(second, Conditions::bindingsFor("/p/hazy.jpg")), 3);
    EXPECT_FALSE(second[2].value("enabled", true)) << "a sunset keeps its warmth";
    EXPECT_EQ(looks, 1) << "the readings are remembered";
    EXPECT_EQ(kind_looks, 2);
    json third = json::parse(recipe);
    Conditions::resolve(third, Conditions::bindingsFor("/p/hazy.jpg"));
    EXPECT_EQ(kind_looks, 2) << "and now the kinds are";

    // The editor's values: a kind is a bool, an absent reading is absent.
    const json values = Conditions::valuesFor("/p/hazy.jpg");
    EXPECT_TRUE(values["scene"]["sunset"].is_boolean());
    EXPECT_TRUE(values["scene"]["sunset"].get<bool>());
    EXPECT_FALSE(values["scene"]["night"].get<bool>());
    EXPECT_NEAR(values["scene"]["haze"].get<double>(), 0.6, 1e-12);
    EXPECT_FALSE(values["scene"].contains("tilt"));
    EXPECT_FALSE(values.contains("content") && values["content"].contains("skin"));
    bool answer = false;
    std::string error;
    ASSERT_TRUE(ConditionEngine::instance().evaluate("scene.sunset && scene.haze > 0.5 && !has(scene.tilt)", values, answer, error)) << error;
    EXPECT_TRUE(answer);

    // A photograph that cannot be read: no values, and it is tried again.
    Conditions::valuesFor("/p/unreadable.jpg", {PictureFacts::kHaze});
    Conditions::valuesFor("/p/unreadable.jpg", {PictureFacts::kHaze});
    EXPECT_EQ(looks, 3);
}

// AUTO-2: a scene kind holds when the photograph's embedding is nearer what
// the kind is than what it is told from, by the kind's margin.
TEST(ConditionTest, ASceneKindIsTheNearerOfTwoTexts)
{
    using MediaDedup::Adjustments::SceneKinds;
    using MediaDedup::Adjustments::SceneKindService;
    const auto &kinds = SceneKinds::catalogue();
    ASSERT_GE(kinds.size(), 4u);
    // Texts on axes of their own: kind k is axis 2k, what it is not 2k+1.
    const size_t dim = kinds.size() * 2;
    std::vector<std::vector<float>> texts(dim, std::vector<float>(dim, 0.0f));
    for (size_t i = 0; i < dim; ++i)
        texts[i][i] = 1.0f;
    std::vector<float> image(dim, 0.0f);
    image[0] = 0.30f;                                              // the first kind, plainly
    image[1] = 0.10f;
    image[2] = 0.20f;                                              // the second: nearer, but not by its margin
    image[3] = static_cast<float>(0.20 - kinds[1].margin * 0.5);
    image[5] = 0.40f;                                              // the third: the other way
    const auto scores = SceneKinds::scores(image, texts);
    ASSERT_EQ(scores.size(), kinds.size());
    EXPECT_NEAR(scores.at(kinds[0].id), 0.20 - kinds[0].margin, 1e-6);
    EXPECT_LT(scores.at(kinds[1].id), 0);
    EXPECT_LT(scores.at(kinds[2].id), 0);
    EXPECT_EQ(SceneKinds::holding(scores), std::vector<std::string>{kinds[0].id});
    EXPECT_TRUE(SceneKinds::scores(image, {}).empty()) << "no texts: nothing is said";
    EXPECT_TRUE(SceneKinds::scores({}, texts).empty());
    for (const auto &kind : kinds)
        EXPECT_TRUE(PictureFacts::isBool(SceneKinds::pathOf(kind.id))) << kind.id;

    // The service embeds the texts once and remembers a photograph's
    // kinds; one with no embedding is asked about again.
    int text_calls = 0, image_calls = 0;
    bool have = false;
    auto &service = SceneKindService::instance();
    service.configure(
        [&](const std::string &, std::vector<float> &out) {
            ++image_calls;
            if (!have)
                return false;
            out = image;
            return true;
        },
        [&](const std::string &text, std::vector<float> &out) {
            for (size_t k = 0; k < kinds.size(); ++k)
            {
                if (text == kinds[k].is)
                    out = texts[2 * k];
                if (text == kinds[k].is_not)
                    out = texts[2 * k + 1];
            }
            ++text_calls;
            return !out.empty();
        });
    EXPECT_TRUE(service.kindsFor("/p/a.jpg").empty());
    have = true;
    EXPECT_EQ(service.kindsFor("/p/a.jpg"), std::vector<std::string>{kinds[0].id});
    service.kindsFor("/p/a.jpg");
    service.kindsFor("/p/b.jpg");
    EXPECT_EQ(image_calls, 3);
    EXPECT_EQ(text_calls, static_cast<int>(dim));
    service.reset();
    EXPECT_TRUE(service.kindsFor("/p/a.jpg").empty()) << "nothing to ask";
}

#include "adjustments/mask_detectors.hpp"

// CAP-1a: content.subject is the platform's detector alone, which can say
// "none"; with no such detector there is no value.
TEST(ConditionTest, TheSubjectIsThePlatformsAnswerOrNone)
{
    namespace Detectors = MediaDedup::Adjustments::MaskDetectors;
    const cv::Mat picture(120, 200, CV_8UC3, cv::Scalar(90, 90, 90));
    cv::Mat coverage;
    Detectors::setSubjectBackend(nullptr);
    EXPECT_FALSE(Detectors::platformSubject(picture, coverage)) << "no detector: no answer";

    // A detector that finds a subject: its coverage, at the picture's size.
    Detectors::setSubjectBackend([](const cv::Mat &, cv::Mat &out) {
        out = cv::Mat(60, 100, CV_32FC1, cv::Scalar(0.0f));
        out(cv::Rect(0, 0, 50, 60)).setTo(1.0f);
        return true;
    });
    ASSERT_TRUE(Detectors::platformSubject(picture, coverage));
    EXPECT_EQ(coverage.size(), picture.size());
    EXPECT_NEAR(PictureFacts::share(coverage, PictureFacts::kSubjectCoverage), 0.5, 0.02);

    // One that finds none: an answer, and the answer is zero.
    Detectors::setSubjectBackend([](const cv::Mat &, cv::Mat &) { return false; });
    ASSERT_TRUE(Detectors::platformSubject(picture, coverage));
    EXPECT_EQ(coverage.size(), picture.size());
    EXPECT_NEAR(PictureFacts::share(coverage, PictureFacts::kSubjectCoverage), 0.0, 1e-12);

    Detectors::setSubjectBackend(nullptr);
    EXPECT_FALSE(Detectors::platformSubject(cv::Mat(), coverage));
}
