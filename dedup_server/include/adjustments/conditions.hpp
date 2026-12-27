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

    // CAP-1b: choose-one branches. A lane may carry "choose": "first".
    // Among the lanes of one split that carry it, only the first whose
    // condition holds is on; one with no condition always holds, so placed
    // last it is the "otherwise". Lanes without the key are as before:
    // every one that holds. Answered where `when` is, by the functions
    // below; the engine never reads it.
    constexpr const char *kChoose = "choose";
    constexpr const char *kChooseFirst = "first";

    // Every `when` in the chain (nodes, lanes, lane steps, nested) is text
    // that checks against the pipeline environment, and every `choose` is
    // "first" on a lane. `error` names the node.
    bool validate(const nlohmann::json &chain, std::string &error);

    // A `when` or a `choose` anywhere.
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
    // CAP-1a: some values cost a large decode or a detector run
    // (PictureFacts::paths(): scene.sharpness, content.sky, content.people,
    // content.subject), so a photograph is measured for them only when a
    // condition reads them.
    //
    // `bindingsFor` is what `resolve`, `answer` and `answerParameters`
    // take: the cheap values, and under kFile the photograph, from which
    // those functions measure the costly values the chain's conditions
    // read. It is not for the engine (kFile is not a variable; the engine
    // refuses it).
    //
    // `valuesFor` is for the engine: the cheap values and the costly ones
    // named (all of them by default: the condition editor shows every
    // value of the photograph in view).
    constexpr const char *kFile = "_file";
    nlohmann::json bindingsFor(const std::string &file_path);
    nlohmann::json valuesFor(const std::string &file_path);
    nlohmann::json valuesFor(const std::string &file_path, const std::vector<std::string> &costly);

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

    // CAP-1b, a called recipe (recipe_calls.hpp): its knobs end where it
    // is called, so every condition that reads a parameter, and every fork
    // that chooses by one, is answered here once and for all: a no
    // switches off, and the `when` and `choose` are removed. Conditions
    // that read only the photograph are left to `resolve`. Returns how
    // many were settled.
    int settleParameters(nlohmann::json &chain, const nlohmann::json &bindings, std::vector<std::string> *errors = nullptr);

    // The conditions alone, in chain order: "" when there are none. Part of
    // a recipe's identity, so two recipes that differ only in when they act
    // are different recipes.
    std::string canonical(const nlohmann::json &chain);
}
