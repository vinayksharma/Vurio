#pragma once

// SPEC-1 (docs/todo_pipeline_spec.md §5): `when` on a chain. A tool node or
// a lane may carry "when": "<CEL condition>". Like drivers (LOOK-5),
// conditions are RESOLVED, not rendered: when a pipeline is applied to a
// photo each condition is answered once for that photo, and a node or lane
// whose answer is no is switched off (`enabled: false`), its condition
// kept. The engine, the canonical chain and the revision never read `when`.

#include "adjustments/scene_signals.hpp"
#include <functional>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

namespace MediaDedup::Adjustments::Conditions
{
    constexpr const char *kKey = "when";

    // Every `when` in the chain (nodes, lanes, lane steps, nested) is text
    // that checks against the pipeline environment. `error` names the node.
    bool validate(const nlohmann::json &chain, std::string &error);

    bool hasAny(const nlohmann::json &chain);

    // CAP-1b: a condition may read a recipe parameter, `params.<id>`. As a
    // recipe (the whole chain one scope) every id read must be a parameter
    // the recipe has, that is, one some value of it follows. `error` names
    // the step and the parameter.
    bool validateParameters(const nlohmann::json &chain, std::string &error);

    // The values a condition reads for one photograph: {"source", "scene",
    // "content"}. `source` comes from the lookup the server configures (the
    // library's columns) and the camera values among the signals; `scene`
    // from the measured signals; `content` is the lookup's "content" key
    // (CAP-1a: the face scan's count).
    //
    // `sourceFacts` turns what the library holds into the lookup's answer:
    // `resolution` is "WxH" as shown (upright), `exif_datetime` is
    // "YYYY:MM:DD HH:MM:SS" by the camera's clock; "" for either leaves its
    // values out.
    nlohmann::json sourceFacts(const std::string &resolution, const std::string &exif_datetime);
    using SourceLookup = std::function<nlohmann::json(const std::string &file_path)>;
    void configure(SourceLookup lookup);
    nlohmann::json bindings(const SceneSignals &signals, const nlohmann::json &source_facts = nlohmann::json::object());
    nlohmann::json bindingsFor(const std::string &file_path);

    // In `resolve`, `answer` and `answerParameters` a condition's `params`
    // are the knobs of the applied recipe its step belongs to (the
    // top-level steps that share a `group` id; the steps in none are one
    // scope), each at the value it stands at. `bindings` need not carry
    // them.

    // Switch off every node and lane whose condition answers no. A
    // condition that fails while running counts as no and is reported in
    // `errors`. Returns how many were switched off.
    int resolve(nlohmann::json &chain, const nlohmann::json &bindings, std::vector<std::string> *errors = nullptr);

    // For a chain that comes from another photograph (a paste, a test
    // strip): every node and lane with a condition is switched to the
    // condition's answer for this one, on as well as off, because the
    // on/off it arrives with is the other photograph's answer. One whose
    // condition fails while running is left as it is and reported. Returns
    // how many changed.
    int answer(nlohmann::json &chain, const nlohmann::json &bindings, std::vector<std::string> *errors = nullptr);

    // CAP-1b: a knob was moved. The conditions that read a parameter are
    // answered again, on as well as off, in the steps of `group` (null =
    // the whole chain); the others are left as they are, since the knob
    // cannot have changed their answer and their step may have been
    // switched by hand. `bindings` null: there is no photograph, and a
    // condition that also reads the photograph is left alone. Returns how
    // many changed.
    int answerParameters(nlohmann::json &chain, const nlohmann::json *bindings, const std::string *group,
                         std::vector<std::string> *errors = nullptr);

    // The conditions alone, in chain order: "" when there are none. Part of
    // a recipe's identity, so two recipes that differ only in when they act
    // are different recipes.
    std::string canonical(const nlohmann::json &chain);
}
