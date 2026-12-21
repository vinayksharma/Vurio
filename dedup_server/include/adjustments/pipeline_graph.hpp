#pragma once

// SPEC-1 (docs/todo_pipeline_spec.md §5): the pipeline as a flat node
// graph, the form it has in a file, and its conversion to and from the
// chain the engine and the store work on.
//
//   nodes:  tool node   {"id", "tool", "params", …}            one input
//           merge node  {"id", "merge": {blend, strength}, "mask", …}
//                        two inputs: the default port (the base) and "layer"
//   edges:  {"from": id | "in", "to": id | "out", "port"?: "layer"}
//
// A branch is the line of steps from the node it forks at to a merge's
// "layer" port. The graph can describe more than the engine renders
// (todo_tool_chain.md §3.3: lanes fork from one image and merge back in
// order), so `toChain` refuses a graph it cannot convert, naming the node
// and the rule. Under those rules chain → graph → chain is lossless: a
// split with lanes is a fork followed by one merge per lane, in order.
//
// Tool limits, geometry in a branch and nesting depth are not checked
// here; the chain validation that follows does that.

#include <nlohmann/json.hpp>
#include <string>

namespace MediaDedup::Adjustments::PipelineGraph
{
    constexpr const char *kIn = "in";
    constexpr const char *kOut = "out";
    constexpr const char *kLayerPort = "layer";

    // {"nodes": [...], "edges": [...]} for a chain. Nodes without an id get
    // one; a split node itself does not appear (its lanes become merges; a
    // switched-off split switches its merges off).
    nlohmann::json fromChain(const nlohmann::json &chain);

    // The chain for `graph` (an object with `nodes` and `edges`). False
    // with `error` when the graph is malformed or not one the engine runs.
    bool toChain(const nlohmann::json &graph, nlohmann::json &chain, std::string &error);
}
