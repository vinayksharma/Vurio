#pragma once

// CAP-1b (docs/todo_pipeline_spec.md §5f): a recipe runs another recipe.
// A call is a node whose tool is "recipe":
//
//   {"id": "base", "tool": "recipe",
//    "params": {"version": 1, "name": "Soft contrast", "values": {"contrast": 0.7}},
//    "when": "content.faces > 0"}
//
// It is not a pixel tool and is not in the registry. A call lives only in
// a recipe: when the recipe is applied to a photograph every call is
// EXPANDED into the steps of the recipe it names, so a photograph's chain
// holds plain steps and the engine never meets a call. One that reaches a
// photograph's chain some other way is kept and does nothing, as any tool
// this build does not know.

#include <functional>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

namespace MediaDedup::Adjustments::RecipeCalls
{
    constexpr const char *kTool = "recipe";
    constexpr int kVersion = 1;
    // A recipe that calls one that calls one … : how deep, and how many
    // calls one application may expand in all.
    constexpr int kMaxDepth = 4;
    constexpr int kMaxCalls = 32;

    bool isCall(const nlohmann::json &node);
    bool hasAny(const nlohmann::json &chain);

    // Every call in the chain is well formed: a name, values that are
    // numbers, nothing a call cannot carry (a blend, a strength, driven
    // values). `own_name`: the recipe being saved, which may not call
    // itself. Whether the named recipe exists is not checked here: it is
    // looked up when the recipe is applied.
    bool validate(const nlohmann::json &chain, const std::string &own_name, std::string &error);

    // The names called, each once, in chain order.
    std::vector<std::string> names(const nlohmann::json &chain);

    // The calls alone, in chain order: "" when there are none. Part of a
    // recipe's identity.
    std::string canonical(const nlohmann::json &chain);

    // The stored chain of the recipe of that name; false when there is none.
    using Lookup = std::function<bool(const std::string &name, nlohmann::json &chain)>;

    // Replace every call in `chain` by the steps of the recipe it names
    // (§5f says exactly how). `caller` is the name of the recipe `chain`
    // belongs to, for the messages and to refuse a circle. `bindings` are
    // the photograph's values (Conditions::bindingsFor). False with
    // `error` when a recipe is not found, calls itself through others,
    // has no parameter a call sets, or the limits above are passed.
    // `warnings` receives conditions that failed while running.
    bool expand(nlohmann::json &chain, const std::string &caller, const Lookup &lookup, const nlohmann::json &bindings,
                std::string &error, std::vector<std::string> *warnings = nullptr);
}
