#include "adjustments/recipe_calls.hpp"

#include "adjustments/adjustment_document.hpp"
#include "adjustments/conditions.hpp"
#include "adjustments/drivers.hpp"
#include "adjustments/tool_registry.hpp"
#include <algorithm>
#include <cstdio>
#include <map>

namespace MediaDedup::Adjustments::RecipeCalls
{
    using nlohmann::json;

    namespace
    {
        std::string nameOf(const json &call)
        {
            if (call.contains("params") && call["params"].is_object() && call["params"].contains("name") &&
                call["params"]["name"].is_string())
                return call["params"]["name"].get<std::string>();
            return {};
        }

        // Calls `visit(node)` for every node, depth first, in chain order;
        // false from `visit` stops.
        template <typename Json, typename Visit>
        bool walk(Json &chain, Visit &&visit)
        {
            if (!chain.is_array())
                return true;
            for (auto &node : chain)
            {
                if (!node.is_object())
                    continue;
                if (!visit(node))
                    return false;
                if (node.contains("lanes") && node["lanes"].is_array())
                    for (auto &lane : node["lanes"])
                        if (lane.is_object() && lane.contains("steps") && !walk(lane["steps"], visit))
                            return false;
            }
            return true;
        }

        bool isGeometry(const json &node)
        {
            const AdjustmentTool *tool = ToolRegistry::instance().find(node.value("tool", std::string()));
            return tool && tool->category() == ToolCategory::Geometry;
        }

        // The drivers that follow a parameter, removed: the values they
        // gave stay.
        void dropParameterDrivers(json &holder)
        {
            if (!holder.is_object() || !holder.contains(Drivers::kKey) || !holder[Drivers::kKey].is_object())
                return;
            json &drivers = holder[Drivers::kKey];
            for (auto it = drivers.begin(); it != drivers.end();)
                it = (it.value().is_object() && it.value().contains(Drivers::kParam)) ? drivers.erase(it) : std::next(it);
            if (drivers.empty())
                holder.erase(Drivers::kKey);
        }

        void dropParameterDriversIn(json &chain)
        {
            if (!chain.is_array())
                return;
            for (auto &node : chain)
            {
                dropParameterDrivers(node);
                if (node.is_object() && node.contains("lanes") && node["lanes"].is_array())
                    for (auto &lane : node["lanes"])
                    {
                        dropParameterDrivers(lane);
                        if (lane.is_object() && lane.contains("steps"))
                            dropParameterDriversIn(lane["steps"]);
                    }
            }
        }

        // `item` acts only where the call does.
        void alsoWhen(json &item, const std::string &call_when)
        {
            if (item.contains(Conditions::kKey) && item[Conditions::kKey].is_string())
                item[Conditions::kKey] = "(" + call_when + ") && (" + item[Conditions::kKey].get<std::string>() + ")";
            else
                item[Conditions::kKey] = call_when;
        }

        struct Run
        {
            const Lookup &lookup;
            const json &bindings;
            std::vector<std::string> *warnings;
            int calls = 0;
        };

        bool expandIn(json &chain, std::vector<std::string> &path, Run &run, std::string &error);

        // The steps one call stands for.
        bool stepsOf(const json &call, std::vector<std::string> &path, Run &run, json &steps, std::string &error)
        {
            const std::string name = nameOf(call);
            const std::string from = "the recipe '" + path.back() + "'";
            if (std::find(path.begin(), path.end(), name) != path.end())
            {
                error = from + " runs the recipe '" + name + "', which runs it in turn: a recipe cannot run itself";
                return false;
            }
            if (static_cast<int>(path.size()) > kMaxDepth)
            {
                error = from + " runs the recipe '" + name + "' more than " + std::to_string(kMaxDepth) +
                        " recipes deep";
                return false;
            }
            if (++run.calls > kMaxCalls)
            {
                error = "one recipe may run at most " + std::to_string(kMaxCalls) + " others in all";
                return false;
            }
            json stored;
            if (!run.lookup(name, stored) || !stored.is_array())
            {
                error = from + " runs the recipe '" + name + "', which is not in the library";
                return false;
            }
            // The called recipe as it would be applied alone: no group, no
            // knob positions of some photograph, and never its geometry (a
            // call adds a look, not a crop).
            steps = json::array();
            for (auto &node : stored)
            {
                if (!node.is_object() || isGeometry(node))
                    continue;
                node.erase("group");
                steps.push_back(node);
            }
            Drivers::valuesToDefaults(steps);

            // Its own calls first, so what follows sees plain steps.
            path.push_back(name);
            const bool inner = expandIn(steps, path, run, error);
            path.pop_back();
            if (!inner)
                return false;

            // Its knobs, where the call puts them; the rest at their defaults.
            std::map<std::string, double> values;
            if (call["params"].contains("values") && call["params"]["values"].is_object())
                for (const auto &[id, value] : call["params"]["values"].items())
                    if (value.is_number())
                        values[id] = value.get<double>();
            std::map<std::string, double> all;
            for (const auto &p : Drivers::parameters(steps))
                all[p.value("id", std::string())] = p.value("value", 0.0);
            for (const auto &[id, value] : values)
            {
                if (!all.count(id))
                {
                    error = from + " sets '" + id + "' of the recipe '" + name + "', which has no such parameter";
                    return false;
                }
                all[id] = value;
            }
            if (!all.empty() && !Drivers::setParameters(steps, all, ToolRegistry::instance(), nullptr, error))
                return false;
            // The knobs end here: the photograph's chain shows the calling
            // recipe's knobs, not these. So what read them is settled now.
            std::vector<std::string> failures;
            Conditions::settleParameters(steps, run.bindings, &failures);
            if (run.warnings)
                for (const auto &failure : failures)
                    run.warnings->push_back("recipe '" + name + "': " + failure);
            dropParameterDriversIn(steps);

            // The call's own switch and condition, carried by each step it became.
            const bool off = !call.value("enabled", true);
            const std::string when = call.contains(Conditions::kKey) && call[Conditions::kKey].is_string()
                                         ? call[Conditions::kKey].get<std::string>()
                                         : std::string();
            for (auto &node : steps)
            {
                node["id"] = AdjustmentDocument::newNodeId();
                if (off)
                    node["enabled"] = false;
                if (when.empty())
                    continue;
                if (node.contains("lanes") && node["lanes"].is_array())
                {
                    // A split has no condition of its own: each branch takes it.
                    for (auto &lane : node["lanes"])
                        if (lane.is_object())
                            alsoWhen(lane, when);
                }
                else
                    alsoWhen(node, when);
            }
            return true;
        }

        bool expandIn(json &chain, std::vector<std::string> &path, Run &run, std::string &error)
        {
            if (!chain.is_array())
                return true;
            json out = json::array();
            for (auto &node : chain)
            {
                if (isCall(node))
                {
                    json steps;
                    if (!stepsOf(node, path, run, steps, error))
                        return false;
                    for (auto &step : steps)
                        out.push_back(std::move(step));
                    continue;
                }
                if (node.is_object() && node.contains("lanes") && node["lanes"].is_array())
                    for (auto &lane : node["lanes"])
                        if (lane.is_object() && lane.contains("steps") && !expandIn(lane["steps"], path, run, error))
                            return false;
                out.push_back(std::move(node));
            }
            chain = std::move(out);
            return true;
        }
    }

    bool isCall(const json &node)
    {
        return node.is_object() && node.contains("tool") && node["tool"].is_string() &&
               node["tool"].get<std::string>() == kTool;
    }

    bool hasAny(const json &chain)
    {
        bool found = false;
        walk(chain, [&](const json &node) {
            found = isCall(node);
            return !found;
        });
        return found;
    }

    bool validate(const json &chain, const std::string &own_name, std::string &error)
    {
        return walk(chain, [&](const json &node) {
            if (!isCall(node))
                return true;
            const std::string name = nameOf(node);
            const std::string tag = name.empty() ? std::string("a step that runs a recipe")
                                                 : "the step that runs the recipe '" + name + "'";
            if (!node.contains("params") || !node["params"].is_object())
            {
                error = tag + ": it has no params";
                return false;
            }
            const json &params = node["params"];
            if (params.contains("version") &&
                (!params["version"].is_number_integer() || params["version"].get<int>() < 1 ||
                 params["version"].get<int>() > kVersion))
            {
                error = tag + ": its params are of a version this build does not have";
                return false;
            }
            if (name.empty() || name.size() > 200)
            {
                error = tag + ": 'name' must be the name of a recipe";
                return false;
            }
            if (!own_name.empty() && name == own_name)
            {
                error = "a recipe cannot run itself";
                return false;
            }
            for (const auto &[key, value] : params.items())
            {
                if (key == "version" || key == "name")
                    continue;
                if (key != "values")
                {
                    error = tag + ": it has no setting '" + key + "'";
                    return false;
                }
                if (!value.is_object())
                {
                    error = tag + ": 'values' must be an object of parameter id to number";
                    return false;
                }
                for (const auto &[id, v] : value.items())
                    if (!v.is_number())
                    {
                        error = tag + ": the value for '" + id + "' is not a number";
                        return false;
                    }
            }
            for (const char *key : {"blend", "strength", "drivers", "mask", "lanes"})
                if (node.contains(key))
                {
                    error = tag + ": a step that runs a recipe cannot have '" + std::string(key) + "'";
                    return false;
                }
            return true;
        });
    }

    std::vector<std::string> names(const json &chain)
    {
        std::vector<std::string> out;
        walk(chain, [&](const json &node) {
            if (isCall(node))
            {
                const std::string name = nameOf(node);
                if (!name.empty() && std::find(out.begin(), out.end(), name) == out.end())
                    out.push_back(name);
            }
            return true;
        });
        return out;
    }

    std::string canonical(const json &chain)
    {
        std::string out;
        int position = 0;
        walk(chain, [&](const json &node) {
            if (isCall(node))
            {
                out += std::to_string(position) + ">" + nameOf(node);
                if (node.contains("params") && node["params"].is_object() && node["params"].contains("values") &&
                    node["params"]["values"].is_object())
                    for (const auto &[id, value] : node["params"]["values"].items()) // sorted by key
                    {
                        char number[40];
                        std::snprintf(number, sizeof(number), "%.6g", value.is_number() ? value.get<double>() : 0.0);
                        out += "," + id + "=" + number;
                    }
                out += "\n";
            }
            ++position;
            return true;
        });
        return out;
    }

    bool expand(json &chain, const std::string &caller, const Lookup &lookup, const json &bindings, std::string &error,
                std::vector<std::string> *warnings)
    {
        Run run{lookup, bindings, warnings};
        std::vector<std::string> path{caller};
        return expandIn(chain, path, run, error);
    }
}
