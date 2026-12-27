#include "adjustments/conditions.hpp"

#include "adjustments/condition.hpp"
#include "adjustments/drivers.hpp"
#include "adjustments/pipeline_requirements.hpp"
#include <algorithm>
#include <cstdio>
#include <map>
#include <mutex>

namespace MediaDedup::Adjustments::Conditions
{
    namespace
    {
        std::mutex g_mutex;
        SourceLookup g_lookup;

        std::string labelOf(const nlohmann::json &item, const char *what)
        {
            std::string id = item.value("id", std::string());
            std::string name = item.contains("tool") && item["tool"].is_string() ? item["tool"].get<std::string>()
                                                                               : item.value("name", std::string());
            std::string label = what;
            if (!name.empty())
                label += " '" + name + "'";
            if (!id.empty())
                label += " (" + id + ")";
            return label;
        }

        int daysIn(int year, int month)
        {
            static const int days[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
            const bool leap = (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
            return month == 2 && leap ? 29 : days[month - 1];
        }

        // Calls `visit(item, what)` for every node and lane, depth first, in
        // chain order. `visit` returns false to stop.
        template <typename Json, typename Visit>
        bool walk(Json &chain, Visit &&visit);

        template <typename Json, typename Visit>
        bool walkNode(Json &node, Visit &&visit)
        {
            if (!node.is_object())
                return true;
            if (!visit(node, "step"))
                return false;
            if (!node.contains("lanes") || !node["lanes"].is_array())
                return true;
            for (auto &lane : node["lanes"])
            {
                if (!lane.is_object())
                    continue;
                if (!visit(lane, "branch"))
                    return false;
                if (lane.contains("steps") && !walk(lane["steps"], visit))
                    return false;
            }
            return true;
        }

        template <typename Json, typename Visit>
        bool walk(Json &chain, Visit &&visit)
        {
            if (!chain.is_array())
                return true;
            for (auto &node : chain)
                if (!walkNode(node, visit))
                    return false;
            return true;
        }

        std::string groupOf(const nlohmann::json &node)
        {
            if (node.is_object() && node.contains("group") && node["group"].is_object())
                return node["group"].value("id", std::string());
            return {};
        }

        // CAP-1b: calls `visit(node, values)` for each top-level node, where
        // `values` is `bindings` with `params` set to the knobs of the
        // node's applied recipe. `only`: the nodes of that group alone.
        template <typename Visit>
        void eachScope(nlohmann::json &chain, const nlohmann::json &bindings, const std::string *only, Visit &&visit)
        {
            if (!chain.is_array())
                return;
            std::map<std::string, nlohmann::json> scopes;
            for (auto &node : chain)
            {
                if (!node.is_object())
                    continue;
                const std::string group = groupOf(node);
                if (only && group != *only)
                    continue;
                auto it = scopes.find(group);
                if (it == scopes.end())
                {
                    nlohmann::json values = bindings.is_object() ? bindings : nlohmann::json::object();
                    nlohmann::json params = nlohmann::json::object();
                    for (const auto &p : Drivers::parameters(chain, &group))
                        params[p.value("id", std::string())] = p.value("value", 0.0);
                    values[ConditionEngine::kParams] = std::move(params);
                    it = scopes.emplace(group, std::move(values)).first;
                }
                visit(node, it->second);
            }
        }
    }

    bool validate(const nlohmann::json &chain, std::string &error)
    {
        return walk(chain, [&](const nlohmann::json &item, const char *what) {
            if (!item.contains(kKey))
                return true;
            if (!item[kKey].is_string())
            {
                error = labelOf(item, what) + ": 'when' must be text";
                return false;
            }
            std::string reason;
            if (!ConditionEngine::instance().check(item[kKey].get<std::string>(), reason))
            {
                error = labelOf(item, what) + ": condition refused: " + reason;
                return false;
            }
            return true;
        });
    }

    bool validateParameters(const nlohmann::json &chain, std::string &error)
    {
        std::vector<std::string> have;
        for (const auto &p : Drivers::parameters(chain))
            have.push_back(p.value("id", std::string()));
        return walk(chain, [&](const nlohmann::json &item, const char *what) {
            if (!item.contains(kKey) || !item[kKey].is_string())
                return true;
            for (const auto &id : PipelineRequirements::parametersRead(item[kKey].get<std::string>()))
                if (std::find(have.begin(), have.end(), id) == have.end())
                {
                    error = labelOf(item, what) + ": the condition reads the parameter '" + id +
                            "', which the recipe does not have (a parameter is one that a value follows)";
                    return false;
                }
            return true;
        });
    }

    bool hasAny(const nlohmann::json &chain)
    {
        bool found = false;
        walk(chain, [&](const nlohmann::json &item, const char *) {
            found = item.contains(kKey);
            return !found;
        });
        return found;
    }

    nlohmann::json sourceFacts(const std::string &resolution, const std::string &exif_datetime)
    {
        nlohmann::json facts = nlohmann::json::object();
        int w = 0, h = 0;
        if (std::sscanf(resolution.c_str(), "%dx%d", &w, &h) == 2 && w > 0 && h > 0)
        {
            facts["width"] = static_cast<double>(w);
            facts["height"] = static_cast<double>(h);
            facts["orientation"] = w > h ? "landscape" : (h > w ? "portrait" : "square");
        }
        // EXIF writes "2024:08:22 17:27:30", sometimes with fractions or an
        // offset after it; only the clock's reading is taken.
        int year = 0, month = 0, day = 0, hour = 0, minute = 0, second = 0;
        if (std::sscanf(exif_datetime.c_str(), "%4d%*1[:-]%2d%*1[:-]%2d%*1[ T]%2d:%2d:%2d", &year, &month, &day, &hour,
                        &minute, &second) == 6 &&
            year >= 1900 && year <= 2999 && month >= 1 && month <= 12 && day >= 1 && day <= daysIn(year, month) &&
            hour >= 0 && hour <= 23 && minute >= 0 && minute <= 59 && second >= 0 && second <= 60)
        {
            char text[32];
            std::snprintf(text, sizeof(text), "%04d-%02d-%02dT%02d:%02d:%02dZ", year, month, day, hour, minute,
                          std::min(second, 59));
            facts["capture_time"] = text;
        }
        return facts;
    }

    void configure(SourceLookup lookup)
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        g_lookup = std::move(lookup);
    }

    nlohmann::json bindings(const SceneSignals &signals, const nlohmann::json &source_facts)
    {
        nlohmann::json source = source_facts.is_object() ? source_facts : nlohmann::json::object();
        if (signals.has(SceneSignals::kIso))
            source["iso"] = signals.value(SceneSignals::kIso);
        if (signals.has(SceneSignals::kShutter))
            source["shutter_seconds"] = signals.value(SceneSignals::kShutter);
        if (signals.has(SceneSignals::kAperture))
            source["aperture"] = signals.value(SceneSignals::kAperture);
        nlohmann::json scene = nlohmann::json::object();
        if (signals.has(SceneSignals::kSceneBrightness))
            scene["brightness"] = signals.value(SceneSignals::kSceneBrightness);
        if (signals.has(SceneSignals::kLightColour))
            scene["light_colour"] = signals.value(SceneSignals::kLightColour);
        if (signals.has(SceneSignals::kNoise))
            scene["noise"] = signals.value(SceneSignals::kNoise);
        if (signals.has(SceneSignals::kHighlights))
            scene["highlights"] = signals.value(SceneSignals::kHighlights);
        if (signals.has(SceneSignals::kShadows))
            scene["shadows"] = signals.value(SceneSignals::kShadows);
        if (signals.has(SceneSignals::kContrast))
            scene["contrast"] = signals.value(SceneSignals::kContrast);
        if (signals.has(SceneSignals::kColourfulness))
            scene["colourfulness"] = signals.value(SceneSignals::kColourfulness);
        // CAP-1a: the lookup may carry what is in the picture beside the
        // file's own facts; it is a variable of its own to a condition.
        nlohmann::json content = nlohmann::json::object();
        if (source.contains("content"))
        {
            if (source["content"].is_object())
                content = source["content"];
            source.erase("content");
        }
        return nlohmann::json{{"source", source}, {"scene", scene}, {"content", content}};
    }

    nlohmann::json bindingsFor(const std::string &file_path)
    {
        SourceLookup lookup;
        {
            std::lock_guard<std::mutex> lock(g_mutex);
            lookup = g_lookup;
        }
        nlohmann::json facts = lookup ? lookup(file_path) : nlohmann::json::object();
        return bindings(SignalService::instance().forFile(file_path), facts);
    }

    int resolve(nlohmann::json &chain, const nlohmann::json &bindings, std::vector<std::string> *errors)
    {
        int switched_off = 0;
        eachScope(chain, bindings, nullptr, [&](nlohmann::json &top, const nlohmann::json &values) {
            walkNode(top, [&](nlohmann::json &item, const char *what) {
                if (!item.contains(kKey) || !item[kKey].is_string())
                    return true;
                bool answer = false;
                std::string reason;
                if (!ConditionEngine::instance().evaluate(item[kKey].get<std::string>(), values, answer, reason))
                {
                    answer = false;
                    if (errors)
                        errors->push_back(labelOf(item, what) + ": " + reason);
                }
                if (!answer && item.value("enabled", true))
                {
                    item["enabled"] = false;
                    ++switched_off;
                }
                return true;
            });
        });
        return switched_off;
    }

    namespace
    {
        // Switch `item` to its condition's answer, on as well as off.
        // False when the condition has no answer (reported).
        bool switchTo(nlohmann::json &item, const char *what, const nlohmann::json &values, int &changed,
                      std::vector<std::string> *errors)
        {
            bool yes = false;
            std::string reason;
            if (!ConditionEngine::instance().evaluate(item[kKey].get<std::string>(), values, yes, reason))
            {
                if (errors)
                    errors->push_back(labelOf(item, what) + ": " + reason);
                return false;
            }
            if (item.value("enabled", true) != yes)
            {
                // The document writes `enabled` only when it is false.
                if (yes)
                    item.erase("enabled");
                else
                    item["enabled"] = false;
                ++changed;
            }
            return true;
        }
    }

    int answer(nlohmann::json &chain, const nlohmann::json &bindings, std::vector<std::string> *errors)
    {
        int changed = 0;
        eachScope(chain, bindings, nullptr, [&](nlohmann::json &top, const nlohmann::json &values) {
            walkNode(top, [&](nlohmann::json &item, const char *what) {
                if (item.contains(kKey) && item[kKey].is_string())
                    switchTo(item, what, values, changed, errors);
                return true;
            });
        });
        return changed;
    }

    int answerParameters(nlohmann::json &chain, const nlohmann::json *bindings, const std::string *group,
                         std::vector<std::string> *errors)
    {
        int changed = 0;
        eachScope(chain, bindings ? *bindings : nlohmann::json::object(), group,
                  [&](nlohmann::json &top, const nlohmann::json &values) {
                      walkNode(top, [&](nlohmann::json &item, const char *what) {
                          if (!item.contains(kKey) || !item[kKey].is_string())
                              return true;
                          const std::string when = item[kKey].get<std::string>();
                          if (!PipelineRequirements::usesParameters(when))
                              return true;
                          if (!bindings && !PipelineRequirements::fieldsRead(when).empty())
                              return true;
                          switchTo(item, what, values, changed, errors);
                          return true;
                      });
                  });
        return changed;
    }

    std::string canonical(const nlohmann::json &chain)
    {
        std::string out;
        int position = 0;
        walk(chain, [&](const nlohmann::json &item, const char *) {
            if (item.contains(kKey) && item[kKey].is_string())
                out += std::to_string(position) + ":" + item[kKey].get<std::string>() + "\n";
            ++position;
            return true;
        });
        return out;
    }
}
