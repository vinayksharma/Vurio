// SPEC-1: pipeline conditions (CEL) and the published conformance cases.

#include "adjustments/condition.hpp"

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
    ASSERT_EQ(fields.size(), 20u);
    EXPECT_EQ(fields[0].path, "source.iso");
    EXPECT_EQ(fields[0].kind, "number");
    EXPECT_TRUE(fields[0].optional);
    bool model = false, noise = false, time = false, raw = false, faces = false;
    for (const auto &f : fields)
    {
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
