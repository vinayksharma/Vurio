#include "adjustments/pipeline_requirements.hpp"
#include "adjustments/recipe_calls.hpp"
#include "adjustments/condition.hpp"
#include "adjustments/masks.hpp"
#include "adjustments/render_plan.hpp"
#include "adjustments/scene_signals.hpp"
#include "adjustments/tool_registry.hpp"
#include <algorithm>
#include <cctype>
#include <set>

namespace MediaDedup::Adjustments::PipelineRequirements
{
    using json = nlohmann::json;

    namespace
    {
        // "tool.grain@2" → kind "tool", name "grain", version 2 (0 = none given).
        struct Parsed
        {
            std::string kind, name;
            int version = 0;
        };

        Parsed parse(const std::string &requirement)
        {
            Parsed p;
            const size_t dot = requirement.find('.');
            if (dot == std::string::npos)
            {
                p.name = requirement;
                return p;
            }
            p.kind = requirement.substr(0, dot);
            p.name = requirement.substr(dot + 1);
            const size_t at = p.name.rfind('@');
            if (at != std::string::npos && (p.kind == "tool" || p.kind == "mask"))
            {
                const std::string digits = p.name.substr(at + 1);
                if (!digits.empty() && std::all_of(digits.begin(), digits.end(), [](unsigned char c) { return std::isdigit(c); }) &&
                    digits.size() < 9)
                    p.version = std::stoi(digits);
                else
                    p.version = -1; // not a number: never satisfied
                p.name = p.name.substr(0, at);
            }
            return p;
        }

        std::string versioned(const char *kind, const std::string &id, int version)
        {
            return std::string(kind) + "." + id + "@" + std::to_string(version);
        }

        // The roots a condition's values hang from: "source", "scene".
        const std::set<std::string> &roots()
        {
            static const std::set<std::string> r = [] {
                std::set<std::string> out;
                for (const auto &f : ConditionEngine::instance().fields())
                    out.insert(f.path.substr(0, f.path.find('.')));
                return out;
            }();
            return r;
        }

        bool hasField(const std::string &path)
        {
            for (const auto &f : ConditionEngine::instance().fields())
                if (f.path == path)
                    return true;
            return false;
        }

        int paramsVersion(const json &holder, int current)
        {
            if (holder.is_object() && holder.contains("params") && holder["params"].is_object() &&
                holder["params"].contains("version") && holder["params"]["version"].is_number_integer())
                return holder["params"]["version"].get<int>();
            return current;
        }

        void condition(const json &holder, std::set<std::string> &out)
        {
            if (!holder.contains("when") || !holder["when"].is_string())
                return;
            const std::string when = holder["when"].get<std::string>();
            for (const auto &path : fieldsRead(when))
                out.insert("field." + path);
            if (usesParameters(when))
                out.insert(kParameterConditionsFeature);
        }

        void drivers(const json &holder, std::set<std::string> &out)
        {
            if (!holder.contains("drivers") || !holder["drivers"].is_object())
                return;
            for (const auto &[param, driver] : holder["drivers"].items())
            {
                if (driver.is_object() && driver.contains("signal") && driver["signal"].is_string())
                    out.insert("signal." + driver["signal"].get<std::string>());
                // CAP-1b: a value that follows a recipe parameter.
                if (driver.is_object() && driver.contains("param"))
                    out.insert(kParametersFeature);
            }
        }

        void collect(const json &chain, std::set<std::string> &out)
        {
            if (!chain.is_array())
                return;
            for (const auto &node : chain)
            {
                if (!node.is_object())
                    continue;
                if (node.contains("lanes") && node["lanes"].is_array())
                {
                    for (const auto &lane : node["lanes"])
                    {
                        if (!lane.is_object())
                            continue;
                        condition(lane, out);
                        if (lane.contains("choose"))
                            out.insert(kChooseFeature);
                        drivers(lane, out);
                        if (lane.contains("merge") && lane["merge"].is_object() && lane["merge"].contains("blend") &&
                            lane["merge"]["blend"].is_string())
                            out.insert("blend." + lane["merge"]["blend"].get<std::string>());
                        if (lane.contains("mask") && lane["mask"].is_object() && lane["mask"].contains("components") &&
                            lane["mask"]["components"].is_array())
                            for (const auto &component : lane["mask"]["components"])
                            {
                                if (!component.is_object() || !component.contains("source") || !component["source"].is_string())
                                    continue;
                                const std::string id = component["source"].get<std::string>();
                                const MaskSource *source = MaskRegistry::instance().find(id);
                                out.insert(versioned("mask", id, paramsVersion(component, source ? source->descriptor().version : 1)));
                            }
                        if (lane.contains("steps"))
                            collect(lane["steps"], out);
                    }
                    continue;
                }
                if (!node.contains("tool") || !node["tool"].is_string())
                    continue;
                const std::string id = node["tool"].get<std::string>();
                const AdjustmentTool *tool = ToolRegistry::instance().find(id);
                out.insert(versioned("tool", id, paramsVersion(node, tool ? tool->descriptor().version : 1)));
                if (node.contains("blend") && node["blend"].is_string())
                    out.insert("blend." + node["blend"].get<std::string>());
                condition(node, out);
                drivers(node, out);
            }
        }

        bool has(const std::string &requirement)
        {
            const Parsed p = parse(requirement);
            if (p.kind == "tool")
            {
                if (p.name == RecipeCalls::kTool)
                    return p.version >= 0 && p.version <= RecipeCalls::kVersion;
                const AdjustmentTool *tool = ToolRegistry::instance().find(p.name);
                return tool && p.version >= 0 && p.version <= tool->descriptor().version;
            }
            if (p.kind == "mask")
            {
                const MaskSource *source = MaskRegistry::instance().find(p.name);
                return source && p.version >= 0 && p.version <= source->descriptor().version;
            }
            if (p.kind == "blend")
            {
                const auto &modes = RenderPlan::blendModes();
                return std::find(modes.begin(), modes.end(), p.name) != modes.end();
            }
            if (p.kind == "signal")
                return SceneSignals::find(p.name) != nullptr;
            if (p.kind == "field")
                return hasField(p.name);
            if (requirement == kParametersFeature || requirement == kParameterConditionsFeature ||
                requirement == kChooseFeature)
                return true;
            return false;
        }

        // "the Grain tool at version 2 (this version has 1)", "the tool 'halation'"
        std::string phrase(const std::string &requirement)
        {
            const Parsed p = parse(requirement);
            if (p.kind == "tool" || p.kind == "mask")
            {
                const bool is_tool = p.kind == "tool";
                const char *what = is_tool ? "tool" : "mask source";
                int have = 0;
                std::string label;
                if (is_tool)
                {
                    if (const AdjustmentTool *tool = ToolRegistry::instance().find(p.name))
                    {
                        have = tool->descriptor().version;
                        label = tool->descriptor().label;
                    }
                }
                else if (const MaskSource *source = MaskRegistry::instance().find(p.name))
                {
                    have = source->descriptor().version;
                    label = source->descriptor().label;
                }
                if (have > 0 && p.version > have)
                    return "version " + std::to_string(p.version) + " of the " + label + " " + what + " (this version has " +
                           std::to_string(have) + ")";
                return std::string("the ") + what + " '" + p.name + "'";
            }
            if (p.kind == "blend")
                return "the blend mode '" + p.name + "'";
            if (p.kind == "signal")
                return "the scene signal '" + p.name + "'";
            if (p.kind == "field")
                return "the condition value '" + p.name + "'";
            if (requirement == kParametersFeature)
                return "recipe parameters";
            if (requirement == kParameterConditionsFeature)
                return "conditions that read a recipe parameter";
            if (requirement == kChooseFeature)
                return "branches of which one is chosen";
            return "'" + requirement + "'";
        }
    }

    std::vector<std::string> features()
    {
        std::set<std::string> out;
        for (const AdjustmentTool *tool : ToolRegistry::instance().tools())
            if (tool->descriptor().category != ToolCategory::Split)
                out.insert(versioned("tool", tool->descriptor().id, tool->descriptor().version));
        for (const MaskSource *source : MaskRegistry::instance().sources())
            out.insert(versioned("mask", source->descriptor().id, source->descriptor().version));
        for (const auto &mode : RenderPlan::blendModes())
            out.insert("blend." + mode);
        for (const auto &signal : SceneSignals::catalogue())
            out.insert("signal." + signal.id);
        for (const auto &field : ConditionEngine::instance().fields())
            out.insert("field." + field.path);
        out.insert(kParametersFeature);
        out.insert(kParameterConditionsFeature);
        out.insert(kChooseFeature);
        out.insert(versioned("tool", RecipeCalls::kTool, RecipeCalls::kVersion));
        return {out.begin(), out.end()};
    }

    std::vector<std::string> of(const json &chain)
    {
        std::set<std::string> out;
        collect(chain, out);
        return {out.begin(), out.end()};
    }

    std::vector<std::string> missing(const std::vector<std::string> &required)
    {
        std::vector<std::string> out;
        for (const auto &r : required)
            if (!has(r) && std::find(out.begin(), out.end(), r) == out.end())
                out.push_back(r);
        return out;
    }

    std::string describe(const std::vector<std::string> &lacking)
    {
        if (lacking.empty())
            return {};
        std::string list;
        for (size_t i = 0; i < lacking.size(); ++i)
        {
            if (i)
                list += i + 1 == lacking.size() ? " and " : ", ";
            list += phrase(lacking[i]);
        }
        return "this recipe needs a newer version of Vurio: it uses " + list + ", which this version does not have";
    }

    bool satisfied(const json &declared, const json &chain, std::string &error)
    {
        std::vector<std::string> required;
        if (!declared.is_null())
        {
            if (!declared.is_array())
            {
                error = "'requires' must be a list of names";
                return false;
            }
            for (const auto &r : declared)
            {
                if (!r.is_string() || r.get<std::string>().empty())
                {
                    error = "'requires' must be a list of names";
                    return false;
                }
                required.push_back(r.get<std::string>());
            }
        }
        for (const auto &r : of(chain))
            required.push_back(r);
        error = describe(missing(required));
        return error.empty();
    }

    namespace
    {
    // Every `root.segment(.segment)*` in a condition whose root is one of
    // `wanted`, each once, in the order met. A root named alone (no
    // segment after it) is reported as the root itself when `bare` is set.
    std::vector<std::string> pathsRead(const std::string &text, const std::set<std::string> &wanted, bool bare = false)
    {
        std::vector<std::string> out;
        const auto ident_start = [](unsigned char c) { return std::isalpha(c) || c == '_'; };
        const auto ident_char = [](unsigned char c) { return std::isalnum(c) || c == '_'; };
        size_t i = 0;
        const size_t n = text.size();
        while (i < n)
        {
            const char c = text[i];
            if (c == '"' || c == '\'')
            {
                // A string literal: skip to its closing quote.
                for (++i; i < n && text[i] != c; ++i)
                    if (text[i] == '\\')
                        ++i;
                ++i;
                continue;
            }
            if (!ident_start(static_cast<unsigned char>(c)) || (i > 0 && (text[i - 1] == '.' || ident_char(static_cast<unsigned char>(text[i - 1])))))
            {
                ++i;
                continue;
            }
            // root(.segment)*; a segment followed by "(" is a function call.
            std::vector<std::string> segments;
            size_t j = i;
            while (true)
            {
                size_t k = j;
                while (k < n && ident_char(static_cast<unsigned char>(text[k])))
                    ++k;
                size_t after = k;
                while (after < n && std::isspace(static_cast<unsigned char>(text[after])))
                    ++after;
                if (after < n && text[after] == '(')
                {
                    j = k;
                    break;
                }
                segments.push_back(text.substr(j, k - j));
                j = k;
                if (k + 1 < n && text[k] == '.' && ident_start(static_cast<unsigned char>(text[k + 1])))
                    j = k + 1;
                else
                    break;
            }
            if (!segments.empty() && wanted.count(segments[0]) && (segments.size() >= 2 || bare))
            {
                std::string path = segments[0];
                for (size_t s = 1; s < segments.size(); ++s)
                    path += "." + segments[s];
                if (std::find(out.begin(), out.end(), path) == out.end())
                    out.push_back(path);
            }
            i = std::max(j, i + 1);
        }
        return out;
    }
    }

    std::vector<std::string> fieldsRead(const std::string &text)
    {
        return pathsRead(text, roots());
    }

    std::vector<std::string> parametersRead(const std::string &text)
    {
        std::vector<std::string> out;
        const std::string prefix = std::string(ConditionEngine::kParams) + ".";
        for (const auto &path : pathsRead(text, {ConditionEngine::kParams}))
        {
            // params.warmth, never deeper: a parameter is a number.
            const std::string id = path.substr(prefix.size(), path.find('.', prefix.size()) - prefix.size());
            if (std::find(out.begin(), out.end(), id) == out.end())
                out.push_back(id);
        }
        return out;
    }

    bool usesParameters(const std::string &text)
    {
        return !pathsRead(text, {ConditionEngine::kParams}, true).empty();
    }
}
