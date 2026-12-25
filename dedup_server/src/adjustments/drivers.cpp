#include "adjustments/drivers.hpp"
#include "adjustments/adjustment_document.hpp"
#include <algorithm>
#include <cmath>
#include <functional>
#include <set>

namespace MediaDedup::Adjustments::Drivers
{
    namespace
    {
        using json = nlohmann::json;

        struct Target
        {
            double min = 0, max = 1;
            bool integer = false;
        };

        // The limits of `target` on a tool node; false when it cannot be driven.
        bool toolTarget(const AdjustmentTool &tool, const std::string &target, Target &out, std::string &error)
        {
            if (target == kStrength)
            {
                if (tool.category() == ToolCategory::Geometry)
                {
                    error = "a geometry tool has no strength to drive";
                    return false;
                }
                out = Target{0, 1, false};
                return true;
            }
            for (const ParamSpec &p : tool.descriptor().params)
            {
                if (p.id != target)
                    continue;
                if (p.kind != ParamSpec::Kind::Number && p.kind != ParamSpec::Kind::Integer)
                {
                    error = "'" + target + "' is not a number and cannot be driven";
                    return false;
                }
                out = Target{p.min, p.max, p.kind == ParamSpec::Kind::Integer};
                return true;
            }
            error = "the tool has no parameter '" + target + "'";
            return false;
        }

        // CAP-1b: a parameter id is a short lower-case name.
        bool validParameterId(const std::string &id)
        {
            if (id.empty() || id.size() > 32 || !(id[0] >= 'a' && id[0] <= 'z'))
                return false;
            return std::all_of(id.begin(), id.end(), [](unsigned char c) {
                return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
            });
        }

        bool isParameterDriver(const json &d) { return d.is_object() && d.contains(kParam); }

        // {"label"?, "min", "max", "default", "description"?}
        bool validDeclaration(const json &decl, const std::string &id, std::string &error)
        {
            const std::string what = "parameter '" + id + "'";
            if (!decl.is_object() || !decl.contains("min") || !decl["min"].is_number() || !decl.contains("max") ||
                !decl["max"].is_number() || !decl.contains("default") || !decl["default"].is_number())
            {
                error = what + " needs min, max and default";
                return false;
            }
            const double lo = decl["min"].get<double>(), hi = decl["max"].get<double>(), def = decl["default"].get<double>();
            if (!std::isfinite(lo) || !std::isfinite(hi) || !std::isfinite(def) || !(lo < hi))
            {
                error = what + ": min must be below max";
                return false;
            }
            if (def < lo - 1e-9 || def > hi + 1e-9)
            {
                error = what + ": the default is outside min and max";
                return false;
            }
            for (const char *text : {"label", "description"})
                if (decl.contains(text) && !decl[text].is_string())
                {
                    error = what + ": " + text + " is not text";
                    return false;
                }
            return true;
        }

        // Where the knob is: the driver's own value, else the default.
        bool parameterValue(const json &d, double &out)
        {
            if (!d.contains(kDeclaration) || !d[kDeclaration].is_object())
                return false;
            const json &decl = d[kDeclaration];
            if (!decl.contains("min") || !decl["min"].is_number() || !decl.contains("max") || !decl["max"].is_number() ||
                !decl.contains("default") || !decl["default"].is_number())
                return false;
            double v = d.contains(kValue) && d[kValue].is_number() ? d[kValue].get<double>() : decl["default"].get<double>();
            out = std::min(decl["max"].get<double>(), std::max(decl["min"].get<double>(), v));
            return true;
        }

        bool validateDriver(const json &d, const Target &t, std::string &error)
        {
            if (!d.is_object())
            {
                error = "a driver needs a signal";
                return false;
            }
            if (isParameterDriver(d))
            {
                if (d.contains("signal"))
                {
                    error = "a driver follows a signal or a parameter, not both";
                    return false;
                }
                if (!d[kParam].is_string() || !validParameterId(d[kParam].get<std::string>()))
                {
                    error = "a parameter name is lower-case letters, digits and '_', starting with a letter";
                    return false;
                }
                const std::string id = d[kParam].get<std::string>();
                if (!d.contains(kDeclaration))
                {
                    error = "parameter '" + id + "' is not declared";
                    return false;
                }
                if (!validDeclaration(d[kDeclaration], id, error))
                    return false;
                if (d.contains(kValue))
                {
                    const json &decl = d[kDeclaration];
                    if (!d[kValue].is_number() || d[kValue].get<double>() < decl["min"].get<double>() - 1e-9 ||
                        d[kValue].get<double>() > decl["max"].get<double>() + 1e-9)
                    {
                        error = "the value of parameter '" + id + "' is outside its limits";
                        return false;
                    }
                }
            }
            else if (!d.contains("signal") || !d["signal"].is_string())
            {
                error = "a driver needs a signal";
                return false;
            }
            else if (!SceneSignals::find(d["signal"].get<std::string>()))
            {
                error = "unknown signal '" + d["signal"].get<std::string>() + "'";
                return false;
            }
            if (!d.contains("points") || !d["points"].is_array() || d["points"].empty() ||
                d["points"].size() > static_cast<size_t>(kMaxPoints))
            {
                error = "a driver needs 1 to " + std::to_string(kMaxPoints) + " points";
                return false;
            }
            double last = 0;
            bool first = true;
            for (const auto &pt : d["points"])
            {
                if (!pt.is_array() || pt.size() != 2 || !pt[0].is_number() || !pt[1].is_number())
                {
                    error = isParameterDriver(d) ? "a driver point is [parameter value, value]"
                                                 : "a driver point is [signal value, value]";
                    return false;
                }
                double x = pt[0].get<double>(), y = pt[1].get<double>();
                if (!std::isfinite(x) || !std::isfinite(y) || (!first && x <= last))
                {
                    error = isParameterDriver(d) ? "driver points must have increasing parameter values"
                                                 : "driver points must have increasing signal values";
                    return false;
                }
                if (y < t.min - 1e-9 || y > t.max + 1e-9)
                {
                    error = "a driver value is outside the limits of what it drives";
                    return false;
                }
                last = x;
                first = false;
            }
            return true;
        }

        // Visits every (owner, tool-or-null) that may carry drivers: tool
        // nodes with their tool, lanes with null. Stops on false.
        using Visitor = std::function<bool(json &owner, const AdjustmentTool *tool, bool is_lane)>;
        bool walk(json &chain, const ToolRegistry &registry, const Visitor &visit);
        bool walkNode(json &node, const ToolRegistry &registry, const Visitor &visit)
        {
            if (!node.is_object())
                return true;
            std::string tool_id = node.value("tool", std::string());
            if (tool_id == AdjustmentDocument::kSplitTool)
            {
                if (!node.contains("lanes") || !node["lanes"].is_array())
                    return true;
                for (auto &lane : node["lanes"])
                {
                    if (!lane.is_object())
                        continue;
                    if (!visit(lane, nullptr, true))
                        return false;
                    if (lane.contains("steps") && !walk(lane["steps"], registry, visit))
                        return false;
                }
                return true;
            }
            return visit(node, registry.find(tool_id), false);
        }
        bool walk(json &chain, const ToolRegistry &registry, const Visitor &visit)
        {
            if (!chain.is_array())
                return true;
            for (auto &node : chain)
                if (!walkNode(node, registry, visit))
                    return false;
            return true;
        }

        // CAP-1b: the top-level nodes of one recipe application (`group`:
        // null = every node, "" = the nodes that belong to none).
        bool inGroup(const json &node, const std::string *group)
        {
            if (!group)
                return true;
            const std::string id = node.is_object() && node.contains("group") && node["group"].is_object()
                                       ? node["group"].value("id", std::string())
                                       : std::string();
            return id == *group;
        }
        bool walkGroup(json &chain, const std::string *group, const ToolRegistry &registry, const Visitor &visit)
        {
            if (!chain.is_array())
                return true;
            for (auto &node : chain)
                if (inGroup(node, group) && !walkNode(node, registry, visit))
                    return false;
            return true;
        }

        // Write one driver's value into its owner. False when it has none
        // for this photograph, or its target cannot be driven.
        bool write(json &owner, const AdjustmentTool *tool, bool is_lane, const std::string &target, double v)
        {
            if (is_lane)
            {
                if (target != kStrength)
                    return false;
                if (!owner.contains("merge") || !owner["merge"].is_object())
                    owner["merge"] = json::object();
                owner["merge"]["strength"] = std::round(std::min(1.0, std::max(0.0, v)) * 1e6) / 1e6;
                return true;
            }
            Target t;
            std::string why;
            if (!tool || !toolTarget(*tool, target, t, why))
                return false;
            v = std::min(t.max, std::max(t.min, v));
            if (target == kStrength)
            {
                owner["strength"] = std::round(v * 1e6) / 1e6;
                return true;
            }
            if (!owner.contains("params") || !owner["params"].is_object())
                owner["params"] = json::object();
            if (t.integer)
                owner["params"][target] = static_cast<int>(std::lround(v));
            else
                owner["params"][target] = std::round(v * 1e6) / 1e6;
            return true;
        }

        double rounded(double v) { return std::round(v * 1e6) / 1e6; }
    }

    bool validate(const nlohmann::json &chain_in, const ToolRegistry &registry, std::string &error)
    {
        json chain = chain_in; // walk wants a mutable tree; nothing is changed
        return walk(chain, registry, [&](json &owner, const AdjustmentTool *tool, bool is_lane)
        {
            if (!owner.contains(kKey))
                return true;
            const json &drivers = owner[kKey];
            std::string where = (is_lane ? "lane " : "node=") + owner.value("id", std::string()) + " ";
            if (!drivers.is_object())
            {
                error = where + "drivers is not an object";
                return false;
            }
            for (auto it = drivers.begin(); it != drivers.end(); ++it)
            {
                Target t;
                std::string why;
                if (is_lane)
                {
                    if (it.key() != kStrength)
                    {
                        error = where + "a lane can only drive its strength";
                        return false;
                    }
                    t = Target{0, 1, false};
                }
                else if (!tool)
                    continue; // unknown tool: kept, never resolved
                else if (!toolTarget(*tool, it.key(), t, why))
                {
                    error = where + why;
                    return false;
                }
                if (!validateDriver(it.value(), t, why))
                {
                    error = where + "driver '" + it.key() + "': " + why;
                    return false;
                }
            }
            return true;
        });
    }

    bool evaluate(const nlohmann::json &driver, const SceneSignals &signals, double &out)
    {
        if (!driver.is_object() || !driver.contains("points") || !driver["points"].is_array() || driver["points"].empty())
            return false;
        double x = 0;
        if (isParameterDriver(driver))
        {
            if (!parameterValue(driver, x))
                return false;
        }
        else
        {
            if (!driver.contains("signal") || !driver["signal"].is_string())
                return false;
            const std::string signal = driver["signal"].get<std::string>();
            if (!signals.has(signal))
                return false;
            x = signals.value(signal);
        }
        const json &pts = driver["points"];
        auto px = [&](size_t i) { return pts[i][0].get<double>(); };
        auto py = [&](size_t i) { return pts[i][1].get<double>(); };
        for (const auto &pt : pts)
            if (!pt.is_array() || pt.size() != 2 || !pt[0].is_number() || !pt[1].is_number())
                return false;
        if (x <= px(0))
        {
            out = py(0);
            return true;
        }
        for (size_t i = 1; i < pts.size(); ++i)
            if (x <= px(i))
            {
                double span = px(i) - px(i - 1);
                double f = span > 0 ? (x - px(i - 1)) / span : 1.0;
                out = py(i - 1) + (py(i) - py(i - 1)) * f;
                return true;
            }
        out = py(pts.size() - 1);
        return true;
    }

    int resolve(nlohmann::json &chain, const SceneSignals &signals, const ToolRegistry &registry)
    {
        int count = 0;
        walk(chain, registry, [&](json &owner, const AdjustmentTool *tool, bool is_lane)
        {
            if (!owner.contains(kKey) || !owner[kKey].is_object())
                return true;
            const json drivers = owner[kKey];
            for (auto it = drivers.begin(); it != drivers.end(); ++it)
            {
                double v = 0;
                if (evaluate(it.value(), signals, v) && write(owner, tool, is_lane, it.key(), v))
                    ++count;
            }
            return true;
        });
        return count;
    }

    bool hasAny(const nlohmann::json &chain) { return !canonical(chain).empty(); }

    std::string canonical(const nlohmann::json &chain_in)
    {
        json chain = chain_in;
        json out = json::array();
        int position = 0;
        bool any = false;
        // Positions count every visited owner, so the same driver on a
        // different node is a different recipe.
        walk(chain, ToolRegistry::instance(), [&](json &owner, const AdjustmentTool *, bool)
        {
            ++position;
            if (!owner.contains(kKey) || !owner[kKey].is_object() || owner[kKey].empty())
                return true;
            json entry = json::object();
            for (auto it = owner[kKey].begin(); it != owner[kKey].end(); ++it)
            {
                json d = json::object();
                if (isParameterDriver(it.value()))
                {
                    // CAP-1b: which knob, and its limits and default. Where
                    // the knob stands on one photograph, and its label, are
                    // not what the recipe is.
                    d[kParam] = it.value()[kParam].is_string() ? it.value()[kParam].get<std::string>() : std::string();
                    if (it.value().contains(kDeclaration) && it.value()[kDeclaration].is_object())
                        for (const char *key : {"min", "max", "default"})
                            if (it.value()[kDeclaration].contains(key) && it.value()[kDeclaration][key].is_number())
                                d[key] = rounded(it.value()[kDeclaration][key].get<double>());
                }
                else
                    d["signal"] = it.value().value("signal", std::string());
                json pts = json::array();
                if (it.value().contains("points") && it.value()["points"].is_array())
                    for (const auto &pt : it.value()["points"])
                        if (pt.is_array() && pt.size() == 2 && pt[0].is_number() && pt[1].is_number())
                            pts.push_back({rounded(pt[0].get<double>()), rounded(pt[1].get<double>())});
                d["points"] = pts;
                entry[it.key()] = d;
            }
            out.push_back({position, entry});
            any = true;
            return true;
        });
        return any ? out.dump() : std::string();
    }

    // ---- CAP-1b: recipe parameters ----------------------------------------

    namespace
    {
        // Every driver that follows a parameter, within `group`.
        void eachParameterDriver(json &chain, const std::string *group,
                                 const std::function<void(json &owner, const AdjustmentTool *, bool is_lane,
                                                          const std::string &target, json &driver)> &visit)
        {
            walkGroup(chain, group, ToolRegistry::instance(), [&](json &owner, const AdjustmentTool *tool, bool is_lane)
            {
                if (!owner.contains(kKey) || !owner[kKey].is_object())
                    return true;
                for (auto it = owner[kKey].begin(); it != owner[kKey].end(); ++it)
                    if (isParameterDriver(it.value()) && it.value()[kParam].is_string())
                    {
                        const std::string target = it.key();
                        visit(owner, tool, is_lane, target, it.value());
                    }
                return true;
            });
        }
    }

    nlohmann::json parameters(const nlohmann::json &chain_in, const std::string *group)
    {
        json chain = chain_in;
        json out = json::array();
        std::set<std::string> seen;
        eachParameterDriver(chain, group, [&](json &, const AdjustmentTool *, bool, const std::string &, json &driver)
        {
            const std::string id = driver[kParam].get<std::string>();
            double value = 0;
            if (!parameterValue(driver, value) || !seen.insert(id).second)
                return;
            const json &decl = driver[kDeclaration];
            json p = {{"id", id},
                      {"label", decl.contains("label") && decl["label"].is_string() && !decl["label"].get<std::string>().empty()
                                    ? decl["label"].get<std::string>()
                                    : id},
                      {"min", decl["min"]},
                      {"max", decl["max"]},
                      {"default", decl["default"]},
                      {"value", rounded(value)}};
            if (decl.contains("description") && decl["description"].is_string())
                p["description"] = decl["description"];
            out.push_back(p);
        });
        return out;
    }

    bool validateParameters(const nlohmann::json &chain_in, std::string &error)
    {
        json chain = chain_in;
        std::map<std::string, json> declared;
        bool ok = true;
        eachParameterDriver(chain, nullptr, [&](json &, const AdjustmentTool *, bool, const std::string &, json &driver)
        {
            if (!ok)
                return;
            const std::string id = driver[kParam].get<std::string>();
            double ignored = 0;
            if (!parameterValue(driver, ignored))
                return; // not declared: the chain validation says so
            const json &decl = driver[kDeclaration];
            auto it = declared.find(id);
            if (it == declared.end())
            {
                declared[id] = decl;
                return;
            }
            for (const char *key : {"min", "max", "default"})
                if (std::abs(it->second[key].get<double>() - decl[key].get<double>()) > 1e-9)
                {
                    error = "parameter '" + id + "' is declared with two different " + key + " values";
                    ok = false;
                    return;
                }
        });
        if (ok && declared.size() > static_cast<size_t>(kMaxParameters))
        {
            error = "a recipe has at most " + std::to_string(kMaxParameters) + " parameters";
            ok = false;
        }
        return ok;
    }

    bool setParameters(nlohmann::json &chain, const std::map<std::string, double> &values, const ToolRegistry &,
                       const std::string *group, std::string &error, int *changed)
    {
        std::set<std::string> found;
        int count = 0;
        const SceneSignals none;
        eachParameterDriver(chain, group, [&](json &owner, const AdjustmentTool *tool, bool is_lane,
                                              const std::string &target, json &driver)
        {
            const std::string id = driver[kParam].get<std::string>();
            auto it = values.find(id);
            double ignored = 0;
            if (it == values.end() || !parameterValue(driver, ignored))
                return;
            const json &decl = driver[kDeclaration];
            driver[kValue] = rounded(std::min(decl["max"].get<double>(), std::max(decl["min"].get<double>(), it->second)));
            found.insert(id);
            double v = 0;
            const json copy = driver; // `write` may rebuild the owner's keys
            if (evaluate(copy, none, v) && write(owner, tool, is_lane, target, v))
                ++count;
        });
        if (changed)
            *changed = count;
        for (const auto &[id, value] : values)
            if (!found.count(id))
            {
                error = "the recipe has no parameter '" + id + "'";
                return false;
            }
        return true;
    }

    void valuesToDefaults(nlohmann::json &chain)
    {
        eachParameterDriver(chain, nullptr, [&](json &, const AdjustmentTool *, bool, const std::string &, json &driver)
        {
            double value = 0;
            if (driver.contains(kValue) && parameterValue(driver, value))
                driver[kDeclaration]["default"] = rounded(value);
            driver.erase(kValue);
        });
    }

    bool inlineParameters(nlohmann::json &chain, const nlohmann::json &declared, std::string &error)
    {
        std::map<std::string, json> list;
        if (!declared.is_null())
        {
            if (!declared.is_array())
            {
                error = "parameters is not a list";
                return false;
            }
            if (declared.size() > static_cast<size_t>(kMaxParameters))
            {
                error = "a recipe has at most " + std::to_string(kMaxParameters) + " parameters";
                return false;
            }
            for (const auto &p : declared)
            {
                if (!p.is_object() || !p.contains("id") || !p["id"].is_string() ||
                    !validParameterId(p["id"].get<std::string>()))
                {
                    error = "a parameter needs an id of lower-case letters, digits and '_', starting with a letter";
                    return false;
                }
                const std::string id = p["id"].get<std::string>();
                if (!validDeclaration(p, id, error))
                    return false;
                if (list.count(id))
                {
                    error = "parameter '" + id + "' is declared twice";
                    return false;
                }
                json decl = {{"min", p["min"]}, {"max", p["max"]}, {"default", p["default"]}};
                for (const char *text : {"label", "description"})
                    if (p.contains(text))
                        decl[text] = p[text];
                list[id] = decl;
            }
        }
        std::set<std::string> used;
        bool ok = true;
        eachParameterDriver(chain, nullptr, [&](json &, const AdjustmentTool *, bool, const std::string &, json &driver)
        {
            if (!ok)
                return;
            const std::string id = driver[kParam].get<std::string>();
            auto it = list.find(id);
            if (it != list.end())
            {
                driver[kDeclaration] = it->second;
                used.insert(id);
            }
            else if (!driver.contains(kDeclaration))
            {
                error = "a step follows parameter '" + id + "', which the recipe does not declare";
                ok = false;
            }
            // The file says what a parameter's default is; where a knob
            // stood on some photograph is not part of a recipe.
            driver.erase(kValue);
        });
        if (!ok)
            return false;
        for (const auto &[id, decl] : list)
            if (!used.count(id))
            {
                error = "parameter '" + id + "' is not used by any step";
                return false;
            }
        return true;
    }

    nlohmann::json hoistParameters(nlohmann::json &chain)
    {
        json out = json::array();
        std::set<std::string> seen;
        eachParameterDriver(chain, nullptr, [&](json &, const AdjustmentTool *, bool, const std::string &, json &driver)
        {
            const std::string id = driver[kParam].get<std::string>();
            double value = 0;
            if (parameterValue(driver, value) && seen.insert(id).second)
            {
                const json &decl = driver[kDeclaration];
                json p = {{"id", id}, {"min", decl["min"]}, {"max", decl["max"]}, {"default", decl["default"]}};
                for (const char *text : {"label", "description"})
                    if (decl.contains(text) && decl[text].is_string())
                        p[text] = decl[text];
                out.push_back(p);
            }
            driver.erase(kDeclaration);
            driver.erase(kValue);
        });
        return out;
    }
}
