#include "adjustments/pipeline_graph.hpp"

#include "adjustments/adjustment_document.hpp"
#include <map>
#include <set>
#include <vector>

namespace MediaDedup::Adjustments::PipelineGraph
{
    namespace
    {
        nlohmann::json edge(const std::string &from, const std::string &to, bool layer = false)
        {
            nlohmann::json e{{"from", from}, {"to", to}};
            if (layer)
                e["port"] = kLayerPort;
            return e;
        }

        struct Writer
        {
            nlohmann::json nodes = nlohmann::json::array();
            nlohmann::json edges = nlohmann::json::array();
            std::set<std::string> used{kIn, kOut};

            std::string idFor(const nlohmann::json &item)
            {
                std::string id = item.value("id", std::string());
                while (id.empty() || used.count(id))
                    id = AdjustmentDocument::newNodeId();
                used.insert(id);
                return id;
            }

            // Emits `chain` starting from the picture at `from`; returns the
            // id of the node whose output the chain ends with.
            std::string emit(const nlohmann::json &chain, std::string from, bool parent_enabled)
            {
                if (!chain.is_array())
                    return from;
                for (const auto &node : chain)
                {
                    if (!node.is_object())
                        continue;
                    const bool is_split = node.contains("lanes");
                    if (!is_split)
                    {
                        nlohmann::json out = node;
                        const std::string id = idFor(node);
                        out["id"] = id;
                        if (!parent_enabled)
                            out["enabled"] = false;
                        nodes.push_back(out);
                        edges.push_back(edge(from, id));
                        from = id;
                        continue;
                    }
                    const bool split_enabled = parent_enabled && node.value("enabled", true);
                    const std::string fork = from;
                    for (const auto &lane : node["lanes"])
                    {
                        if (!lane.is_object())
                            continue;
                        const std::string lane_end =
                            emit(lane.value("steps", nlohmann::json::array()), fork, true);
                        nlohmann::json merge = lane;
                        merge.erase("steps");
                        if (!merge.contains("merge"))
                            merge["merge"] = nlohmann::json::object();
                        const std::string id = idFor(lane);
                        merge["id"] = id;
                        if (!split_enabled)
                            merge["enabled"] = false;
                        nodes.push_back(merge);
                        edges.push_back(edge(lane_end, id, true));
                        edges.push_back(edge(from, id));
                        from = id;
                    }
                }
                return from;
            }
        };

        struct Reader
        {
            std::map<std::string, nlohmann::json> nodes;
            std::map<std::string, std::string> base_input;  // node → where its default input comes from
            std::map<std::string, std::string> layer_input; // merge → where its layer comes from
            std::set<std::string> placed;
            std::string error;

            bool isMerge(const std::string &id) const
            {
                auto it = nodes.find(id);
                return it != nodes.end() && it->second.contains("merge");
            }

            bool fail(const std::string &message)
            {
                if (error.empty())
                    error = message;
                return false;
            }

            // The nodes on the default-port path from `start` (exclusive) to
            // `end` (inclusive), in order. False when walking back from
            // `end` does not arrive at `start`.
            bool line(const std::string &start, const std::string &end, std::vector<std::string> &out,
                      const std::string &what)
            {
                std::vector<std::string> reversed;
                std::string at = end;
                size_t guard = nodes.size() + 2;
                while (at != start)
                {
                    if (at == kIn || guard-- == 0)
                        return fail(what);
                    auto it = base_input.find(at);
                    if (it == base_input.end())
                        return fail("'" + at + "' has no input");
                    reversed.push_back(at);
                    at = it->second;
                }
                out.assign(reversed.rbegin(), reversed.rend());
                return true;
            }

            // Whether walking back from `end` along default inputs arrives
            // at `start`.
            bool reaches(const std::string &start, const std::string &end) const
            {
                std::string at = end;
                size_t guard = nodes.size() + 2;
                while (at != start)
                {
                    if (at == kIn || guard-- == 0)
                        return false;
                    auto it = base_input.find(at);
                    if (it == base_input.end())
                        return false;
                    at = it->second;
                }
                return true;
            }

            // The chain for the line from `start` to `end`.
            bool chainFor(const std::string &start, const std::string &end, nlohmann::json &chain, int depth)
            {
                chain = nlohmann::json::array();
                if (depth > 8)
                    return fail("branches are nested too deeply");
                std::vector<std::string> path;
                if (!line(start, end, path, "'" + end + "' is not reached from '" + start + "'"))
                    return false;
                std::string fork = start; // the nearest node before a run of merges
                std::string before = start; // the node this one's base comes from
                nlohmann::json *split = nullptr;
                for (const std::string &id : path)
                {
                    const std::string base = before;
                    before = id;
                    if (!placed.insert(id).second)
                        return fail("'" + id + "' is used in two places; a step's picture can go on to one step, "
                                               "or fork into branches that are merged back");
                    if (!isMerge(id))
                    {
                        chain.push_back(nodes[id]);
                        fork = id;
                        split = nullptr;
                        continue;
                    }
                    auto layer = layer_input.find(id);
                    if (layer == layer_input.end())
                        return fail("merge '" + id + "' has no \"layer\" input");
                    // A branch that reads the picture after the merge before
                    // it starts a fork of its own there: one split after
                    // another, not one more branch of the same split.
                    if (split && base != fork && reaches(base, layer->second))
                    {
                        fork = base;
                        split = nullptr;
                    }
                    nlohmann::json lane = nodes[id];
                    nlohmann::json steps;
                    std::vector<std::string> probe;
                    if (!line(fork, layer->second, probe,
                              "merge '" + id + "': its branch must fork from '" + fork +
                                  "', the step its base comes from; a branch cannot read the picture after "
                                  "another step or from another branch"))
                        return false;
                    if (!chainFor(fork, layer->second, steps, depth + 1))
                        return false;
                    lane["steps"] = steps;
                    if (!split)
                    {
                        chain.push_back(nlohmann::json{{"tool", AdjustmentDocument::kSplitTool},
                                                       {"lanes", nlohmann::json::array()}});
                        split = &chain.back();
                    }
                    (*split)["lanes"].push_back(lane);
                    // `split` is chain.back(); nothing is pushed onto `chain`
                    // while it is in use (a tool node resets it).
                }
                return true;
            }
        };
    }

    nlohmann::json fromChain(const nlohmann::json &chain)
    {
        Writer writer;
        const std::string last = writer.emit(chain, kIn, true);
        writer.edges.push_back(edge(last, kOut));
        return nlohmann::json{{"nodes", writer.nodes}, {"edges", writer.edges}};
    }

    bool toChain(const nlohmann::json &graph, nlohmann::json &chain, std::string &error)
    {
        Reader reader;
        auto fail = [&](const std::string &message) {
            error = message;
            return false;
        };
        if (!graph.is_object() || !graph.contains("nodes") || !graph["nodes"].is_array() || !graph.contains("edges") ||
            !graph["edges"].is_array())
            return fail("a pipeline needs a \"nodes\" list and an \"edges\" list");

        for (const auto &node : graph["nodes"])
        {
            if (!node.is_object() || !node.contains("id") || !node["id"].is_string() ||
                node["id"].get<std::string>().empty())
                return fail("every node needs an \"id\"");
            const std::string id = node["id"].get<std::string>();
            if (id == kIn || id == kOut)
                return fail("\"" + id + "\" is reserved and cannot be a node's id");
            const bool tool = node.contains("tool"), merge = node.contains("merge");
            if (tool == merge)
                return fail("node '" + id + "' must have either \"tool\" or \"merge\"");
            if (node.contains("lanes") || node.contains("steps"))
                return fail("node '" + id + "': branches are written as edges, not as \"lanes\" or \"steps\"");
            if (!reader.nodes.emplace(id, node).second)
                return fail("two nodes share the id '" + id + "'");
        }

        std::string out_from;
        for (const auto &e : graph["edges"])
        {
            if (!e.is_object() || !e.contains("from") || !e["from"].is_string() || !e.contains("to") ||
                !e["to"].is_string())
                return fail("every edge needs \"from\" and \"to\"");
            const std::string from = e["from"].get<std::string>(), to = e["to"].get<std::string>();
            const std::string port = e.value("port", std::string());
            if (from == kOut || (from != kIn && !reader.nodes.count(from)))
                return fail("an edge starts at '" + from + "', which is not a node");
            if (to == kIn || (to != kOut && !reader.nodes.count(to)))
                return fail("an edge ends at '" + to + "', which is not a node");
            if (!port.empty() && port != kLayerPort && port != "base")
                return fail("edge to '" + to + "': unknown port \"" + port + "\"");
            if (to == kOut)
            {
                if (!port.empty())
                    return fail("the edge to \"out\" takes no port");
                if (!out_from.empty())
                    return fail("\"out\" has more than one input");
                out_from = from;
                continue;
            }
            if (port == kLayerPort)
            {
                if (!reader.isMerge(to))
                    return fail("'" + to + "' is a tool step and has no \"layer\" input");
                if (!reader.layer_input.emplace(to, from).second)
                    return fail("merge '" + to + "' has more than one \"layer\" input");
            }
            else if (!reader.base_input.emplace(to, from).second)
                return fail("'" + to + "' has more than one input");
        }
        if (out_from.empty())
            return fail("nothing is connected to \"out\"");

        if (!reader.chainFor(kIn, out_from, chain, 0))
            return fail(reader.error.empty() ? "the pipeline could not be read" : reader.error);
        for (const auto &[id, unused] : reader.nodes)
            if (!reader.placed.count(id))
                return fail("'" + id + "' does not lead to \"out\"");
        return true;
    }
}
