// SPEC-1 (docs/todo_pipeline_spec.md §5): the flat pipeline graph and its
// conversion to and from the chain, the wiring rules it is held to, and
// conditions on a chain.

#include "adjustments/adjustment_document.hpp"
#include "adjustments/condition.hpp"
#include "adjustments/conditions.hpp"
#include "adjustments/drivers.hpp"
#include "adjustments/pipeline_graph.hpp"
#include "adjustments/pipeline_requirements.hpp"
#include "adjustments/pipeline_schema.hpp"
#include "adjustments/recipe_store.hpp"

#include <cstdlib>
#include <fstream>
#include <gtest/gtest.h>
#include <sstream>
#include <nlohmann/json.hpp>
#include <vector>

using namespace MediaDedup::Adjustments;
using nlohmann::json;

namespace
{
    // A trunk step, a split with two lanes (the second nesting a split of
    // its own), and a trunk step after it.
    const char *kNested = R"([
        {"id":"a","tool":"exposure","params":{"version":1,"ev":0.3}},
        {"id":"s","tool":"split","lanes":[
            {"id":"l1","name":"Glow","mask":{"components":[{"source":"luminance","params":{"lo":0.0,"hi":0.35,"knee":0.3}}]},
             "steps":[{"id":"b","tool":"blur","params":{"version":1,"radius":0.01,"linear":true}},
                      {"id":"c","tool":"exposure","params":{"version":1,"ev":1.0}}],
             "merge":{"blend":"linear_add","strength":0.5}},
            {"id":"l2","name":"Shade","mask":{"components":[{"source":"luminance","params":{"lo":0.5,"hi":1.0,"knee":0.2}}]},
             "steps":[{"id":"d","tool":"saturation","params":{"version":1,"amount":-0.2}},
                      {"id":"s2","tool":"split","lanes":[
                          {"id":"l3","name":"Inner","mask":{"components":[{"source":"luminance","params":{"lo":0.0,"hi":0.2,"knee":0.1}}]},
                           "steps":[{"id":"e","tool":"gamma","params":{"version":1,"gamma":1.2}}],
                           "merge":{"blend":"normal","strength":1.0}}]}],
             "merge":{"blend":"multiply","strength":0.6}},
            {"id":"l4","name":"Empty","mask":{"components":[{"source":"luminance","params":{"lo":0.0,"hi":1.0,"knee":0.1}}]},
             "steps":[],"merge":{"blend":"normal","strength":0.2}}]},
        {"id":"f","tool":"grain","params":{"version":1,"amount":0.2}}])";

    // Vectors, not json: a one-element brace list would become the element itself.
    json graphOf(const std::vector<json> &nodes, const std::vector<json> &edges)
    {
        return json{{"nodes", nodes}, {"edges", edges}};
    }
    json tool(const std::string &id) { return json{{"id", id}, {"tool", "exposure"}, {"params", {{"version", 1}, {"ev", 0.1}}}}; }
    json merge(const std::string &id) { return json{{"id", id}, {"merge", {{"blend", "normal"}, {"strength", 1.0}}}}; }
    json edge(const std::string &from, const std::string &to, const std::string &port = "")
    {
        json e{{"from", from}, {"to", to}};
        if (!port.empty())
            e["port"] = port;
        return e;
    }

    std::string refusal(const json &graph)
    {
        json chain;
        std::string error;
        EXPECT_FALSE(PipelineGraph::toChain(graph, chain, error));
        return error;
    }
}

TEST(PipelineTest, AChainBecomesAFlatGraphAndComesBackTheSame)
{
    const json chain = json::parse(kNested);
    const json graph = PipelineGraph::fromChain(chain);
    // Six tool steps and four merges; the split nodes themselves are gone.
    EXPECT_EQ(graph["nodes"].size(), 10u);
    for (const auto &node : graph["nodes"])
    {
        EXPECT_FALSE(node.contains("lanes"));
        EXPECT_FALSE(node.contains("steps"));
        EXPECT_NE(node.contains("tool"), node.contains("merge"));
    }
    // Each tool step has one input, each merge two, and one edge reaches "out".
    EXPECT_EQ(graph["edges"].size(), 6u + 2u * 4u + 1u);

    json back;
    std::string error;
    ASSERT_TRUE(PipelineGraph::toChain(graph, back, error)) << error;
    EXPECT_EQ(AdjustmentDocument::canonicalOf(back), AdjustmentDocument::canonicalOf(chain));
    ASSERT_EQ(back.size(), 3u);
    ASSERT_EQ(back[1]["lanes"].size(), 3u);
    EXPECT_EQ(back[1]["lanes"][0]["name"], "Glow");
    EXPECT_EQ(back[1]["lanes"][1]["steps"][1]["lanes"][0]["name"], "Inner");
    EXPECT_TRUE(back[1]["lanes"][2]["steps"].empty());
    // And the graph of what came back is the graph it came from.
    EXPECT_EQ(PipelineGraph::fromChain(back)["edges"], graph["edges"]);
}

// One masked change after another: the second branch reads the picture
// the first merge made. It is a split of its own, not a second lane, and
// what a recipe with two splits in a row is exported as is read back.
TEST(PipelineTest, ABranchMayForkFromTheMergeBeforeIt)
{
    const json chain = json::parse(R"([
        {"tool":"exposure","params":{"version":1,"ev":0.2}},
        {"tool":"split","lanes":[{"name":"Top","merge":{},"steps":[{"tool":"exposure","params":{"version":1,"ev":-1.0}}]},
                                 {"name":"Also top","merge":{},"steps":[]}]},
        {"tool":"split","lanes":[{"name":"Face","merge":{},"steps":[{"tool":"exposure","params":{"version":1,"ev":0.5}}]}]},
        {"tool":"split","lanes":[{"name":"Nothing","merge":{},"steps":[]}]}
    ])");
    const json graph = PipelineGraph::fromChain(chain);
    json back;
    std::string error;
    ASSERT_TRUE(PipelineGraph::toChain(graph, back, error)) << error;
    EXPECT_EQ(AdjustmentDocument::canonicalOf(back), AdjustmentDocument::canonicalOf(chain));
    ASSERT_EQ(back.size(), 4u);
    EXPECT_EQ(back[1]["lanes"].size(), 2u) << "two branches of one fork stay one split";
    EXPECT_EQ(back[2]["lanes"][0]["name"], "Face");
    EXPECT_EQ(back[3]["lanes"][0]["name"], "Nothing");
    EXPECT_EQ(PipelineGraph::fromChain(back)["edges"], graph["edges"]);

    // Written by hand, straight from "in".
    const json by_hand = json::parse(R"({"nodes":[
        {"id":"dark","tool":"exposure","params":{"version":1,"ev":-1.0}},{"id":"top","merge":{}},
        {"id":"lift","tool":"exposure","params":{"version":1,"ev":0.5}},{"id":"face","merge":{}}],
      "edges":[{"from":"in","to":"dark"},{"from":"dark","to":"top","port":"layer"},{"from":"in","to":"top"},
               {"from":"top","to":"lift"},{"from":"lift","to":"face","port":"layer"},{"from":"top","to":"face"},
               {"from":"face","to":"out"}]})");
    ASSERT_TRUE(PipelineGraph::toChain(by_hand, back, error)) << error;
    ASSERT_EQ(back.size(), 2u);
    EXPECT_EQ(back[0]["lanes"][0]["steps"][0]["id"], "dark");
    EXPECT_EQ(back[1]["lanes"][0]["steps"][0]["id"], "lift");
}

TEST(PipelineTest, AnEmptyChainIsInStraightToOut)
{
    const json graph = PipelineGraph::fromChain(json::array());
    EXPECT_TRUE(graph["nodes"].empty());
    ASSERT_EQ(graph["edges"].size(), 1u);
    EXPECT_EQ(graph["edges"][0], edge("in", "out"));
    json chain;
    std::string error;
    ASSERT_TRUE(PipelineGraph::toChain(graph, chain, error)) << error;
    EXPECT_TRUE(chain.empty());
}

TEST(PipelineTest, ASwitchedOffSplitSwitchesItsMergesOff)
{
    json chain = json::parse(kNested);
    chain[1]["enabled"] = false;
    const json graph = PipelineGraph::fromChain(chain);
    int off = 0;
    for (const auto &node : graph["nodes"])
        if (node.contains("merge") && !node.value("enabled", true))
            ++off;
    EXPECT_EQ(off, 3) << "the three lanes of the outer split";
}

TEST(PipelineTest, ABranchForksFromTheInputToo)
{
    json chain;
    std::string error;
    ASSERT_TRUE(PipelineGraph::toChain(
        graphOf({tool("a"), merge("m")}, {edge("in", "a"), edge("a", "m", "layer"), edge("in", "m"), edge("m", "out")}),
        chain, error))
        << error;
    ASSERT_EQ(chain.size(), 1u);
    EXPECT_EQ(chain[0]["tool"], "split");
    EXPECT_EQ(chain[0]["lanes"][0]["steps"][0]["id"], "a");
}

TEST(PipelineTest, MalformedGraphsAreRefusedWithTheReason)
{
    EXPECT_NE(refusal(json::object()).find("nodes"), std::string::npos);
    EXPECT_NE(refusal(graphOf({tool("a")}, {edge("in", "a")})).find("out"), std::string::npos);
    EXPECT_NE(refusal(graphOf({tool("a"), tool("a")}, {edge("in", "a"), edge("a", "out")})).find("share"), std::string::npos);
    EXPECT_NE(refusal(graphOf({tool("in")}, {edge("in", "out")})).find("reserved"), std::string::npos);
    EXPECT_NE(refusal(graphOf({json{{"id", "x"}}}, {edge("in", "out")})).find("either"), std::string::npos);
    EXPECT_NE(refusal(graphOf({tool("a")}, {edge("in", "a"), edge("a", "nope"), edge("a", "out")})).find("nope"), std::string::npos);
    EXPECT_NE(refusal(graphOf({tool("a"), tool("b")}, {edge("in", "a"), edge("b", "a"), edge("a", "out")})).find("more than one input"),
              std::string::npos);
    EXPECT_NE(refusal(graphOf({tool("a")}, {edge("in", "a", "layer"), edge("a", "out")})).find("layer"), std::string::npos);
    EXPECT_NE(refusal(graphOf({tool("a")}, {edge("in", "a", "side"), edge("a", "out")})).find("port"), std::string::npos);
    // A step nothing leads on from.
    EXPECT_NE(refusal(graphOf({tool("a"), tool("b")}, {edge("in", "a"), edge("a", "b"), edge("a", "out")})).find("'b'"), std::string::npos);
    // A merge with no branch.
    EXPECT_NE(refusal(graphOf({merge("m")}, {edge("in", "m"), edge("m", "out")})).find("layer"), std::string::npos);
    // A loop.
    EXPECT_FALSE(refusal(graphOf({tool("a"), tool("b")}, {edge("b", "a"), edge("a", "b"), edge("b", "out")})).empty());
    // A nested chain smuggled into a node.
    json smuggled = tool("a");
    smuggled["lanes"] = json::array();
    EXPECT_NE(refusal(graphOf({smuggled}, {edge("in", "a"), edge("a", "out")})).find("edges"), std::string::npos);
}

// todo_tool_chain.md §3.3: a lane forks from the split's input and cannot
// read the trunk after the fork, or another lane.
TEST(PipelineTest, AGraphTheEngineCannotRunIsRefused)
{
    // The branch forks from `a`, but its merge sits after `b`.
    const std::string late = refusal(graphOf(
        {tool("a"), tool("b"), tool("x"), merge("m")},
        {edge("in", "a"), edge("a", "b"), edge("a", "x"), edge("x", "m", "layer"), edge("b", "m"), edge("m", "out")}));
    EXPECT_NE(late.find("'m'"), std::string::npos) << late;
    EXPECT_NE(late.find("fork"), std::string::npos) << late;

    // (A second branch that reads the first merge's result is a split of
    // its own, which the engine runs: ABranchMayForkFromTheMergeBeforeIt.)

    // One step feeding two branches' worth of merges through the same step.
    const std::string shared = refusal(graphOf(
        {tool("a"), tool("x"), merge("m1"), merge("m2")},
        {edge("in", "a"), edge("a", "x"), edge("x", "m1", "layer"), edge("a", "m1"), edge("x", "m2", "layer"),
         edge("m1", "m2"), edge("m2", "out")}));
    EXPECT_NE(shared.find("'x'"), std::string::npos) << shared;
}

TEST(PipelineTest, ConditionsOnAChainAreCheckedAndAnswered)
{
    json chain = json::parse(kNested);
    EXPECT_FALSE(Conditions::hasAny(chain));
    EXPECT_EQ(Conditions::canonical(chain), "");
    chain[0]["when"] = "scene.brightness < 0.5";
    chain[1]["lanes"][0]["when"] = "source.iso >= 1600";
    chain[1]["lanes"][1]["steps"][0]["when"] = "scene.noise > 0.5";
    EXPECT_TRUE(Conditions::hasAny(chain));
    std::string error;
    EXPECT_TRUE(Conditions::validate(chain, error)) << error;
    EXPECT_NE(Conditions::canonical(chain).find("source.iso >= 1600"), std::string::npos);

    SceneSignals signals;
    signals.values[SceneSignals::kSceneBrightness] = 0.8;
    signals.values[SceneSignals::kNoise] = 0.9;
    signals.values[SceneSignals::kIso] = 6400;
    const json values = Conditions::bindings(signals, json{{"camera_model", "X-T5"}});
    EXPECT_EQ(values["source"]["iso"], 6400);
    EXPECT_EQ(values["source"]["camera_model"], "X-T5");
    EXPECT_DOUBLE_EQ(values["scene"]["noise"].get<double>(), 0.9);

    std::vector<std::string> failures;
    EXPECT_EQ(Conditions::resolve(chain, values, &failures), 1);
    EXPECT_TRUE(failures.empty());
    EXPECT_FALSE(chain[0].value("enabled", true)) << "a bright scene";
    EXPECT_TRUE(chain[1]["lanes"][0].value("enabled", true));
    EXPECT_TRUE(chain[1]["lanes"][1]["steps"][0].value("enabled", true));
    EXPECT_EQ(chain[0]["when"], "scene.brightness < 0.5") << "the condition stays on the step";

    // A condition that fails while running counts as no, and is reported.
    json failing = json::parse(R"([{"id":"a","tool":"grain","params":{"version":1,"amount":0.2},"when":"1 / int(source.iso) > 0"}])");
    EXPECT_EQ(Conditions::resolve(failing, json::object(), &failures), 1);
    ASSERT_EQ(failures.size(), 1u);
    EXPECT_NE(failures[0].find("grain"), std::string::npos) << failures[0];

    // One that does not check is refused, with the step it is on.
    chain[2]["when"] = "scene.brightnes < 0.5";
    EXPECT_FALSE(Conditions::validate(chain, error));
    EXPECT_NE(error.find("grain"), std::string::npos) << error;
    chain[2]["when"] = 5;
    EXPECT_FALSE(Conditions::validate(chain, error));
}

// CAP-1b: a condition reads a knob of its own recipe, `params.<id>`.
TEST(PipelineTest, AConditionReadsAKnobOfItsOwnRecipe)
{
    const auto knob = [](const char *id, double value) {
        return json{{"param", id}, {"points", json::array({json::array({0, 0}), json::array({1, 0.6})})},
                    {"value", value}, {"declaration", {{"min", 0}, {"max", 1}, {"default", 0.5}}}};
    };
    // A recipe: grain follows `strength`, and a denoise step acts only when the knob is high.
    json recipe = json::array({
        {{"id", "a"}, {"tool", "grain"}, {"params", {{"version", 1}, {"amount", 0.3}}},
         {"drivers", {{"amount", knob("strength", 0.5)}}}},
        {{"id", "b"}, {"tool", "denoise"}, {"params", {{"version", 1}, {"luminance", 0.2}}},
         {"when", "params.strength > 0.7"}},
    });
    std::string error;
    ASSERT_TRUE(Conditions::validate(recipe, error)) << error;
    EXPECT_TRUE(Conditions::validateParameters(recipe, error)) << error;
    const auto needs = PipelineRequirements::of(recipe);
    EXPECT_NE(std::find(needs.begin(), needs.end(), "spec.parameters.conditions"), needs.end());
    EXPECT_NE(std::find(needs.begin(), needs.end(), "spec.parameters"), needs.end());
    EXPECT_TRUE(PipelineRequirements::missing(needs).empty());
    EXPECT_EQ(PipelineRequirements::parametersRead("params.strength > 0.7 && source.iso > params.floor || params.strength < 0.1"),
              (std::vector<std::string>{"strength", "floor"}));
    EXPECT_TRUE(PipelineRequirements::parametersRead("source.camera_model == 'params.x'").empty());
    EXPECT_TRUE(PipelineRequirements::usesParameters("'strength' in params"));
    EXPECT_FALSE(PipelineRequirements::usesParameters("source.iso > 100"));

    // The knob at 0.5: the step is switched off; nothing else is needed to answer.
    json low = recipe;
    EXPECT_EQ(Conditions::resolve(low, json::object()), 1);
    EXPECT_FALSE(low[1].value("enabled", true));

    // A parameter the recipe does not have is refused, naming the step and the parameter.
    json typo = recipe;
    typo[1]["when"] = "params.strenght > 0.7";
    EXPECT_TRUE(Conditions::validate(typo, error)) << "the text checks: any name may be a parameter";
    EXPECT_FALSE(Conditions::validateParameters(typo, error));
    EXPECT_NE(error.find("strenght"), std::string::npos) << error;
    EXPECT_NE(error.find("denoise"), std::string::npos) << error;

    // On a photograph two recipes stand side by side, each with its own `strength`.
    json chain = json::array();
    for (const auto &[group, value] : std::vector<std::pair<std::string, double>>{{"g1", 0.9}, {"g2", 0.2}})
        for (json node : recipe)
        {
            node["id"] = group + node["id"].get<std::string>();
            node["group"] = {{"id", group}, {"name", group}};
            if (node.contains("drivers"))
                node["drivers"]["amount"]["value"] = value;
            chain.push_back(node);
        }
    json applied = chain;
    EXPECT_EQ(Conditions::resolve(applied, json::object()), 1);
    EXPECT_TRUE(applied[1].value("enabled", true)) << "g1 stands at 0.9";
    EXPECT_FALSE(applied[3].value("enabled", true)) << "g2 stands at 0.2";

    // A knob moved: only that recipe's conditions on parameters are answered again.
    applied[2]["drivers"]["amount"]["value"] = 0.8;
    applied[0]["drivers"]["amount"]["value"] = 0.1; // not asked about
    const std::string g2 = "g2";
    EXPECT_EQ(Conditions::answerParameters(applied, nullptr, &g2), 1);
    EXPECT_TRUE(applied[3].value("enabled", true)) << "back on";
    EXPECT_TRUE(applied[1].value("enabled", true)) << "g1 was not asked";
    EXPECT_EQ(Conditions::answerParameters(applied, nullptr, nullptr), 1);
    EXPECT_FALSE(applied[1].value("enabled", true));

    // A condition that reads no parameter is left as it stands (it may have been switched by hand),
    // and one that also reads the photograph waits for a photograph.
    json mixed = chain;
    mixed[1]["when"] = "source.iso >= 1600";
    mixed[1]["enabled"] = false;
    mixed[3]["when"] = "params.strength > 0.1 && source.iso >= 1600";
    mixed[3]["enabled"] = false;
    EXPECT_EQ(Conditions::answerParameters(mixed, nullptr, nullptr), 0);
    const json photo = {{"source", {{"iso", 3200}}}};
    EXPECT_EQ(Conditions::answerParameters(mixed, &photo, nullptr), 1);
    EXPECT_FALSE(mixed[1].value("enabled", true));
    EXPECT_TRUE(mixed[3].value("enabled", true));
}

// CAP-1b: of the branches of a fork that say "choose": "first", only the
// first whose condition holds is on.
TEST(PipelineTest, AForkChoosesTheFirstBranchThatHolds)
{
    const auto lane = [](const char *id, const char *when, bool choose) {
        json l = {{"id", id}, {"name", id}, {"merge", {{"blend", "normal"}, {"strength", 1.0}}},
                  {"steps", json::array({{{"id", std::string(id) + "s"}, {"tool", "exposure"},
                                          {"params", {{"version", 1}, {"ev", 0.3}}}}})}};
        if (when)
            l["when"] = when;
        if (choose)
            l["choose"] = "first";
        return l;
    };
    // Dark, else noisy, else the rest; beside them a branch that does not choose.
    const json chain = json::array({{{"id", "s"}, {"tool", "split"},
        {"lanes", json::array({lane("dark", "scene.brightness < 0.3", true), lane("noisy", "scene.noise > 0.5", true),
                               lane("always", "scene.noise > 0.5", false), lane("rest", nullptr, true)})}}});
    std::string error;
    ASSERT_TRUE(Conditions::validate(chain, error)) << error;
    EXPECT_TRUE(Conditions::hasAny(json::array({{{"id", "s"}, {"tool", "split"}, {"lanes", json::array({lane("rest", nullptr, true)})}}})));
    const auto needs = PipelineRequirements::of(chain);
    EXPECT_NE(std::find(needs.begin(), needs.end(), "spec.choose"), needs.end());
    EXPECT_TRUE(PipelineRequirements::missing(needs).empty());

    const auto on = [](const json &c) {
        std::string out;
        for (const auto &l : c[0]["lanes"])
            if (l.value("enabled", true))
                out += l["id"].get<std::string>() + " ";
        return out;
    };
    const auto resolved = [&](double brightness, double noise) {
        json c = chain;
        Conditions::resolve(c, json{{"scene", {{"brightness", brightness}, {"noise", noise}}}});
        return on(c);
    };
    EXPECT_EQ(resolved(0.1, 0.9), "dark always ") << "both hold: the first is chosen; the branch that does not choose is its own";
    EXPECT_EQ(resolved(0.6, 0.9), "noisy always ");
    EXPECT_EQ(resolved(0.6, 0.1), "rest ") << "none holds: the one with no condition";
    EXPECT_EQ(resolved(0.1, 0.1), "dark ");

    // Carried to another photograph: switched on as well as off.
    json carried = chain;
    Conditions::resolve(carried, json{{"scene", {{"brightness", 0.1}, {"noise", 0.9}}}});
    EXPECT_EQ(Conditions::answer(carried, json{{"scene", {{"brightness", 0.6}, {"noise", 0.1}}}}), 3);
    EXPECT_EQ(on(carried), "rest ");

    // Part of what the recipe is; a chain without the key hashes as before.
    json plain = chain;
    for (auto &l : plain[0]["lanes"])
        l.erase("choose");
    EXPECT_NE(Conditions::canonical(chain), Conditions::canonical(plain));
    EXPECT_EQ(Conditions::canonical(plain), "1:scene.brightness < 0.3\n3:scene.noise > 0.5\n5:scene.noise > 0.5\n");

    // A file keeps it: the key is on each merge of the fork, and comes back on each branch.
    const json graph = PipelineGraph::fromChain(chain);
    int marked = 0;
    for (const auto &node : graph["nodes"])
        marked += node.contains("merge") && node.value("choose", std::string()) == "first";
    EXPECT_EQ(marked, 3);
    json back;
    ASSERT_TRUE(PipelineGraph::toChain(graph, back, error)) << error;
    EXPECT_EQ(Conditions::canonical(back), Conditions::canonical(chain));
    EXPECT_EQ(resolved(0.6, 0.9), [&] {
        Conditions::resolve(back, json{{"scene", {{"brightness", 0.6}, {"noise", 0.9}}}});
        return on(back);
    }());

    // Refused: on a step, and a value other than "first".
    json wrong = chain;
    wrong[0]["lanes"][0]["steps"][0]["choose"] = "first";
    EXPECT_FALSE(Conditions::validate(wrong, error));
    EXPECT_NE(error.find("branch"), std::string::npos) << error;
    wrong = chain;
    wrong[0]["lanes"][0]["choose"] = "last";
    EXPECT_FALSE(Conditions::validate(wrong, error));
    wrong[0]["lanes"][0]["choose"] = true;
    EXPECT_FALSE(Conditions::validate(wrong, error));

    // A knob in one condition: moving it answers the whole set again.
    json knobbed = json::array({
        {{"id", "g"}, {"tool", "grain"}, {"params", {{"version", 1}, {"amount", 0.3}}},
         {"drivers", {{"amount", {{"param", "mode"}, {"points", json::array({json::array({0, 0}), json::array({1, 0.6})})},
                                  {"value", 0.9}, {"declaration", {{"min", 0}, {"max", 1}, {"default", 0.5}}}}}}}},
        {{"id", "s"}, {"tool", "split"},
         {"lanes", json::array({lane("high", "params.mode > 0.5", true), lane("low", nullptr, true)})}}});
    Conditions::resolve(knobbed, json::object());
    EXPECT_TRUE(knobbed[1]["lanes"][0].value("enabled", true));
    EXPECT_FALSE(knobbed[1]["lanes"][1].value("enabled", true));
    knobbed[0]["drivers"]["amount"]["value"] = 0.2;
    EXPECT_EQ(Conditions::answerParameters(knobbed, nullptr, nullptr), 2);
    EXPECT_FALSE(knobbed[1]["lanes"][0].value("enabled", true));
    EXPECT_TRUE(knobbed[1]["lanes"][1].value("enabled", true));
}

// CAP-1a: the file's facts and the face count, from what the library holds.
TEST(PipelineTest, TheLibrarysColumnsBecomeConditionValues)
{
    json facts = Conditions::sourceFacts("4160x6240", "2024:08:22 21:27:30");
    EXPECT_EQ(facts["width"], 4160);
    EXPECT_EQ(facts["height"], 6240);
    EXPECT_EQ(facts["orientation"], "portrait");
    EXPECT_EQ(facts["capture_time"], "2024-08-22T21:27:30Z");
    EXPECT_EQ(Conditions::sourceFacts("3000x3000", "")["orientation"], "square");
    EXPECT_EQ(Conditions::sourceFacts("6240x4160", "")["orientation"], "landscape");
    // Fractions of a second and an offset after the clock's reading are dropped.
    EXPECT_EQ(Conditions::sourceFacts("", "2024:08:22 21:27:30.123+08:00")["capture_time"], "2024-08-22T21:27:30Z");
    // Nothing usable gives nothing, never a value that would fail to bind.
    EXPECT_TRUE(Conditions::sourceFacts("", "").empty());
    EXPECT_TRUE(Conditions::sourceFacts("x", "0000:00:00 00:00:00").empty());
    EXPECT_TRUE(Conditions::sourceFacts("0x0", "2023:02:30 10:00:00").empty()) << "30 February";
    EXPECT_FALSE(Conditions::sourceFacts("", "2024:02:29 10:00:00").empty()) << "a leap day";

    facts["is_raw"] = true;
    facts["content"] = json{{"faces", 2.0}};
    SceneSignals signals;
    signals.values[SceneSignals::kShadows] = 0.7;
    const json values = Conditions::bindings(signals, facts);
    EXPECT_FALSE(values["source"].contains("content"));
    EXPECT_EQ(values["content"]["faces"], 2.0);
    EXPECT_DOUBLE_EQ(values["scene"]["shadows"].get<double>(), 0.7);

    const auto &engine = ConditionEngine::instance();
    const auto yes = [&](const std::string &when) {
        bool answer = false;
        std::string error;
        EXPECT_TRUE(engine.evaluate(when, values, answer, error)) << when << ": " << error;
        return answer;
    };
    EXPECT_TRUE(yes("source.is_raw && source.orientation == 'portrait'"));
    EXPECT_TRUE(yes("source.capture_time.getHours() >= 20"));
    EXPECT_TRUE(yes("content.faces >= 1 && scene.shadows > 0.5"));
    EXPECT_FALSE(yes("source.width > source.height"));
    // A photograph the library does not know has none of them.
    bool answer = true;
    std::string error;
    EXPECT_TRUE(engine.evaluate("has(source.width) || has(source.capture_time) || has(content.faces)",
                                Conditions::bindings(SceneSignals()), answer, error)) << error;
    EXPECT_FALSE(answer);
}

// A chain carried to another photo: its on/off is the first photo's answer.
TEST(PipelineTest, ConditionsAreAnsweredAgainForAnotherPhoto)
{
    json chain = json::parse(R"([
        {"id":"a","tool":"grain","params":{"version":1,"amount":0.2},"when":"scene.brightness < 0.5","enabled":false},
        {"id":"b","tool":"grain","params":{"version":1,"amount":0.2},"when":"scene.brightness < 0.5"},
        {"id":"c","tool":"grain","params":{"version":1,"amount":0.2},"enabled":false},
        {"id":"s","split":true,"lanes":[
            {"id":"l","name":"Glow","mask":{"components":[]},"merge":{"blend":"normal","strength":1},
             "when":"scene.brightness >= 0.5","steps":[]}]},
        {"id":"d","tool":"grain","params":{"version":1,"amount":0.2},"when":"1 / int(source.iso) > 0","enabled":false}
    ])");
    SceneSignals dark;
    dark.values[SceneSignals::kSceneBrightness] = 0.2;
    std::vector<std::string> failures;
    EXPECT_EQ(Conditions::answer(chain, Conditions::bindings(dark), &failures), 2);
    EXPECT_TRUE(chain[0].value("enabled", true)) << "off on the bright photo it came from, on here";
    EXPECT_FALSE(chain[0].contains("enabled"));
    EXPECT_TRUE(chain[1].value("enabled", true));
    EXPECT_FALSE(chain[2].value("enabled", true)) << "no condition: a mute is left alone";
    EXPECT_FALSE(chain[3]["lanes"][0].value("enabled", true)) << "a branch is switched too";
    ASSERT_EQ(failures.size(), 1u) << "no answer: reported";
    EXPECT_FALSE(chain[4].value("enabled", true)) << "and left as it came";

    SceneSignals bright;
    bright.values[SceneSignals::kSceneBrightness] = 0.8;
    EXPECT_EQ(Conditions::answer(chain, Conditions::bindings(bright)), 3);
    EXPECT_FALSE(chain[0].value("enabled", true));
    EXPECT_FALSE(chain[1].value("enabled", true));
    EXPECT_TRUE(chain[3]["lanes"][0].value("enabled", true));
}

TEST(PipelineTest, AChainWithABadConditionDoesNotCompile)
{
    AdjustmentDocument doc;
    doc.chain = json::parse(R"([{"id":"a","tool":"grain","params":{"version":1,"amount":0.2},"when":"scene.noise >"}])");
    RenderPlan plan;
    std::string error;
    EXPECT_FALSE(doc.compile(ToolRegistry::instance(), plan, error));
    EXPECT_NE(error.find("condition"), std::string::npos) << error;
    doc.chain[0]["when"] = "scene.noise > 0.2";
    EXPECT_TRUE(doc.compile(ToolRegistry::instance(), plan, error)) << error;
    // A condition changes neither what renders nor its revision.
    AdjustmentDocument plain;
    plain.chain = json::parse(R"([{"id":"a","tool":"grain","params":{"version":1,"amount":0.2}}])");
    EXPECT_EQ(doc.revision(), plain.revision());
}

// Both file formats give the same recipes.
TEST(PipelineTest, AFileInEitherFormatGivesTheSameChains)
{
    const json chain = json::parse(kNested);
    const json graph = PipelineGraph::fromChain(chain);
    json pipeline_file = {{"format", "vurio-pipeline"}, {"version", 1}};
    pipeline_file["pipelines"] = json::array({{{"name", "N"}, {"description", "d"}, {"nodes", graph["nodes"]}, {"edges", graph["edges"]}},
                                              {{"name", "Broken"}, {"nodes", json::array()}, {"edges", json::array()}}});
    json recipes_file = {{"format", "vurio-recipes"}, {"version", 1}};
    recipes_file["recipes"] = json::array({{{"name", "N"}, {"description", "d"}, {"chain", chain}}});

    std::vector<RecipeStore::FileEntry> from_pipeline, from_recipes;
    std::string error;
    ASSERT_TRUE(RecipeStore::fileEntries(pipeline_file, from_pipeline, error)) << error;
    ASSERT_TRUE(RecipeStore::fileEntries(recipes_file, from_recipes, error)) << error;
    ASSERT_EQ(from_pipeline.size(), 2u);
    EXPECT_EQ(from_pipeline[0].name, "N");
    EXPECT_EQ(from_pipeline[0].description, "d");
    EXPECT_EQ(RecipeStore::contentHash(from_pipeline[0].chain), RecipeStore::contentHash(from_recipes[0].chain));
    EXPECT_FALSE(from_pipeline[0].chain[0].contains("id")) << "a file's ids are wiring only";
    EXPECT_FALSE(from_pipeline[1].error.empty()) << "nothing reaches out";

    pipeline_file["version"] = 2;
    EXPECT_FALSE(RecipeStore::fileEntries(pipeline_file, from_pipeline, error));
    EXPECT_NE(error.find("newer"), std::string::npos);
    EXPECT_FALSE(RecipeStore::fileEntries(json{{"format", "xmp"}}, from_pipeline, error));
    EXPECT_FALSE(RecipeStore::fileEntries(json{{"format", "vurio-pipeline"}, {"version", 1}}, from_pipeline, error));
}

// SPEC-1c: the committed schema is what this build's registry generates.
// After adding a tool or changing a parameter, run this test once with
// VURIO_UPDATE_SPEC=1 to rewrite spec/pipeline/v1/pipeline.schema.json.
TEST(PipelineTest, TheCommittedSchemaIsWhatTheRegistryGenerates)
{
    const std::string path = std::string(VURIO_SPEC_DIR) + "/pipeline/v1/pipeline.schema.json";
    const nlohmann::ordered_json generated = PipelineSchema::generate();
    if (std::getenv("VURIO_UPDATE_SPEC"))
        std::ofstream(path) << generated.dump(2) << "\n";
    std::ifstream in(path);
    std::stringstream text;
    text << in.rdbuf();
    const json committed = json::parse(text.str(), nullptr, false);
    ASSERT_TRUE(committed.is_object()) << path << " is missing or not JSON";
    EXPECT_EQ(committed, json::parse(generated.dump()))
        << "the tools changed: rerun this test with VURIO_UPDATE_SPEC=1 and commit the schema";

    // What the schema names is what the server accepts.
    const auto &defs = generated["$defs"];
    EXPECT_TRUE(defs.contains("tool_grain"));
    EXPECT_FALSE(defs.contains("tool_split")) << "a split is written as edges";
    EXPECT_EQ(defs["tool_grain"]["properties"]["params"]["properties"]["amount"]["type"], "number");
    EXPECT_FALSE(defs["tool_crop"]["properties"].contains("blend")) << "geometry has no blend";
    EXPECT_TRUE(defs["tool_grain"]["properties"]["drivers"]["properties"].contains("amount"));
}

// The example files published with the spec import, compile, and decide
// differently for different photographs.
TEST(PipelineTest, TheAdaptiveDevelopExampleImportsAndAdaptsToThePhoto)
{
    const std::string path = std::string(VURIO_SPEC_DIR) + "/pipeline/v1/examples/adaptive_develop.vurio-pipeline.json";
    std::ifstream in(path);
    ASSERT_TRUE(in.good()) << path;
    const json file = json::parse(in);
    std::vector<RecipeStore::FileEntry> entries;
    std::string error;
    ASSERT_TRUE(RecipeStore::fileEntries(file, entries, error)) << error;
    ASSERT_EQ(entries.size(), 1u);
    ASSERT_TRUE(entries[0].error.empty()) << entries[0].error;
    const json &chain = entries[0].chain;
    // SPEC-3: the example lists what it needs, as export would.
    EXPECT_EQ(json(PipelineRequirements::of(chain)).dump(), file["pipelines"][0].value("requires", json::array()).dump());
    // What import then does with it: the chain compiles (tools, limits,
    // conditions) and its drivers are sound.
    AdjustmentDocument doc;
    doc.chain = chain;
    RenderPlan plan;
    ASSERT_TRUE(doc.compile(ToolRegistry::instance(), plan, error)) << error;
    ASSERT_TRUE(Drivers::validate(chain, ToolRegistry::instance(), error)) << error;

    // denoise, balance, expose, split(2), contrast, split(2), grade, grain, sharpen, vignette
    ASSERT_EQ(chain.size(), 10u);
    ASSERT_EQ(chain[3]["lanes"].size(), 2u);
    ASSERT_EQ(chain[5]["lanes"].size(), 2u);
    const auto on = [](const json &item) { return item.value("enabled", true); };

    // A night street on a Sony at ISO 6400, 35 mm f/1.8, tungsten light.
    SceneSignals night;
    night.values[SceneSignals::kSceneBrightness] = 0.2;
    night.values[SceneSignals::kLightColour] = 0.8;
    night.values[SceneSignals::kNoise] = 0.7;
    night.values[SceneSignals::kHighlights] = 0.1;
    night.values[SceneSignals::kIso] = 6400;
    night.values[SceneSignals::kAperture] = 1.8;
    night.values[SceneSignals::kShutter] = 1.0 / 60;
    json a = chain;
    std::vector<std::string> failures;
    Conditions::resolve(a, Conditions::bindings(night, json{{"camera_make", "SONY"}, {"focal_length_mm", 35.0}}), &failures);
    EXPECT_TRUE(failures.empty()) << (failures.empty() ? "" : failures[0]);
    EXPECT_TRUE(on(a[0])) << "denoise at ISO 6400";
    EXPECT_TRUE(on(a[1])) << "amber light is balanced";
    EXPECT_TRUE(on(a[3]["lanes"][0])) << "night glow";
    EXPECT_TRUE(on(a[3]["lanes"][1])) << "shadow lift";
    EXPECT_FALSE(on(a[5]["lanes"][0])) << "no daylight sky at night";
    EXPECT_FALSE(on(a[5]["lanes"][1])) << "35 mm is not a portrait lens";
    EXPECT_TRUE(on(a[6])) << "grade on a Sony";
    EXPECT_FALSE(on(a[7])) << "no added grain at ISO 6400";
    EXPECT_FALSE(on(a[8])) << "no sharpening of a noisy picture";

    // A daylight portrait on a Fujifilm at ISO 200, 90 mm f/2.
    SceneSignals day;
    day.values[SceneSignals::kSceneBrightness] = 0.65;
    day.values[SceneSignals::kLightColour] = 0.5;
    day.values[SceneSignals::kNoise] = 0.1;
    day.values[SceneSignals::kHighlights] = 0.0;
    day.values[SceneSignals::kIso] = 200;
    day.values[SceneSignals::kAperture] = 2.0;
    json b = chain;
    Conditions::resolve(b, Conditions::bindings(day, json{{"camera_make", "FUJIFILM"}, {"camera_model", "X-T5"}, {"focal_length_mm", 90.0}}));
    EXPECT_FALSE(on(b[0])) << "no denoise at ISO 200";
    EXPECT_FALSE(on(b[1])) << "neutral light is left alone";
    EXPECT_FALSE(on(b[3]["lanes"][0]));
    EXPECT_FALSE(on(b[3]["lanes"][1]));
    EXPECT_FALSE(on(b[5]["lanes"][0])) << "a 90 mm frame is not treated as a landscape";
    EXPECT_TRUE(on(b[5]["lanes"][1])) << "portrait soften at 90 mm f/2";
    EXPECT_FALSE(on(b[6])) << "a Fujifilm file keeps its own colour";
    EXPECT_TRUE(on(b[7]));
    EXPECT_TRUE(on(b[8]));
    EXPECT_TRUE(on(b[9]));

    // A scan: no camera data at all.
    SceneSignals scan;
    scan.values[SceneSignals::kSceneBrightness] = 0.6;
    scan.values[SceneSignals::kLightColour] = 0.5;
    scan.values[SceneSignals::kNoise] = 0.45;
    scan.values[SceneSignals::kHighlights] = 0.0;
    json c = chain;
    failures.clear();
    Conditions::resolve(c, Conditions::bindings(scan), &failures);
    EXPECT_TRUE(failures.empty());
    EXPECT_TRUE(on(c[0])) << "without an ISO, measured noise decides";
    EXPECT_TRUE(on(c[5]["lanes"][0])) << "no focal length: the sky branch runs";
    EXPECT_FALSE(on(c[5]["lanes"][1]));
    EXPECT_TRUE(on(c[7])) << "no ISO: grain is added";
}
