#pragma once

// LOOK-5 (docs/todo_film_looks.md): a driver ties one number in a chain to
// a scene signal, so a recipe adapts to the photo it is applied to.
//
//   tool node:  "drivers": {"<numeric param id>" | "strength": DRIVER}
//   lane:       "drivers": {"strength": DRIVER}          (the merge strength)
//   DRIVER:     {"signal": "<signal id>", "points": [[signal, value], …]}
//
// 1–8 points, signal values strictly increasing; the value is interpolated
// linearly between points and held outside them.
//
// Drivers are RESOLVED, not rendered: `resolve` writes each driven value
// into the chain for one photo's signals (when a recipe is applied, or when
// the client asks). The engine, the canonical chain and the revision only
// ever see plain numbers, so a driven chain renders, caches and hashes like
// any other, and a value changed by hand simply stays as it was set. A
// driven lane strength of 0 makes the lane a no-op the compiler drops —
// the conditional lane.
//
// CAP-1b (docs/todo_pipeline_spec.md §5d): a driver may follow a recipe
// PARAMETER instead of a scene signal, which makes the recipe a function
// of a few named knobs:
//
//   DRIVER:  {"param": "<parameter id>", "points": [[parameter, value], …],
//             "declaration": {"label", "min", "max", "default", "description"?},
//             "value"?: n}
//
// The driver carries the parameter's declaration and, on a photograph,
// the value the knob is at (the default when absent), so a chain is
// complete in itself wherever it travels: the recipes table, a paste, the
// undo history. A pipeline FILE lists the declarations once, under
// "parameters", and its drivers only name them; `inlineParameters` and
// `hoistParameters` convert between the two. A parameter belongs to one
// application of a recipe: the top-level nodes that share a `group` id.

#include "adjustments/scene_signals.hpp"
#include "adjustments/tool_registry.hpp"
#include <map>
#include <nlohmann/json.hpp>
#include <string>

namespace MediaDedup::Adjustments::Drivers
{
    constexpr const char *kKey = "drivers";
    constexpr const char *kStrength = "strength";
    constexpr int kMaxPoints = 8;
    constexpr const char *kParam = "param";
    constexpr const char *kDeclaration = "declaration";
    constexpr const char *kValue = "value";
    constexpr const char *kParameters = "parameters"; // a pipeline file's list
    constexpr int kMaxParameters = 8;

    // Every driver in the chain (nodes, lanes, lane steps) is well formed,
    // names a known signal (or declares its parameter) and a numeric
    // target of its tool, and keeps its values within the target's limits.
    // Unknown tools are skipped.
    bool validate(const nlohmann::json &chain, const ToolRegistry &registry, std::string &error);

    // One driver's value for these signals; false when the photo does not
    // have the signal (the target then keeps the value it has). A driver
    // that follows a parameter reads its own value, or the default.
    bool evaluate(const nlohmann::json &driver, const SceneSignals &signals, double &out);

    // Write every driven value into `chain`. Returns how many were set.
    int resolve(nlohmann::json &chain, const SceneSignals &signals, const ToolRegistry &registry);

    bool hasAny(const nlohmann::json &chain);

    // ---- CAP-1b: recipe parameters ------------------------------------

    // The parameters the chain's drivers follow, each once, in chain
    // order: [{"id", "label", "min", "max", "default", "value",
    // "description"?}]. `group`: only the top-level nodes of that recipe
    // application ("" = the nodes in none); null = the whole chain.
    nlohmann::json parameters(const nlohmann::json &chain, const std::string *group = nullptr);

    // As a recipe: one id means one parameter (same limits and default
    // wherever it is declared), at most kMaxParameters of them.
    bool validateParameters(const nlohmann::json &chain, std::string &error);

    // Move the knobs: write `values` (clamped to each parameter's limits)
    // into the drivers that follow them, within `group` as above, and
    // write the values those drivers give. Nothing else is resolved.
    // False with `error` when a name is not a parameter there. `changed`
    // counts the driven values written.
    bool setParameters(nlohmann::json &chain, const std::map<std::string, double> &values,
                       const ToolRegistry &registry, const std::string *group, std::string &error,
                       int *changed = nullptr);

    // What a saved recipe keeps of a photograph's chain: the value a knob
    // was left at becomes the parameter's default.
    void valuesToDefaults(nlohmann::json &chain);

    // A pipeline file → the chain: every driver that names a parameter
    // gets its declaration from `declared` (the file's "parameters"; null
    // when it has none). False when the list is malformed, a driver names
    // a parameter that is not declared, or a declared one is never used.
    bool inlineParameters(nlohmann::json &chain, const nlohmann::json &declared, std::string &error);
    // The chain → a pipeline file: the declarations, each once, taken out
    // of the drivers (which keep only the name). An empty array when the
    // chain has no parameters.
    nlohmann::json hoistParameters(nlohmann::json &chain);

    // The drivers alone, in chain order, numbers rounded: "" when there are
    // none. Appended to a recipe's identity so two recipes that differ only
    // in what they follow are different recipes.
    std::string canonical(const nlohmann::json &chain);
}
