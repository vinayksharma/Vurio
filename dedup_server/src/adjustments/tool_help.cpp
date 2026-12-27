#include "adjustments/tool_help.hpp"

#include <map>
#include <nlohmann/json.hpp>

namespace MediaDedup::Adjustments::ToolHelp
{
    namespace
    {
        const char *kEmbedded =
#include "tool_help.inc"
            ;

        struct Entry
        {
            std::string about;
            std::map<std::string, std::string> params;
        };
        struct Table
        {
            std::map<std::string, Entry> tools, masks;
            std::map<std::string, std::string> mask_fields, blend_modes, signals;
            std::string merge_strength;
        };

        std::map<std::string, std::string> texts(const nlohmann::json &j)
        {
            std::map<std::string, std::string> out;
            if (j.is_object())
                for (auto it = j.begin(); it != j.end(); ++it)
                    if (it.value().is_string())
                        out[it.key()] = it.value().get<std::string>();
            return out;
        }

        std::map<std::string, Entry> entries(const nlohmann::json &j)
        {
            std::map<std::string, Entry> out;
            if (j.is_object())
                for (auto it = j.begin(); it != j.end(); ++it)
                {
                    Entry e;
                    e.about = it.value().value("about", std::string());
                    e.params = texts(it.value().value("params", nlohmann::json::object()));
                    out[it.key()] = std::move(e);
                }
            return out;
        }

        const Table &table()
        {
            static const Table t = [] {
                Table out;
                const nlohmann::json j = nlohmann::json::parse(kEmbedded, nullptr, false);
                if (j.is_discarded())
                    return out;
                out.tools = entries(j.value("tools", nlohmann::json::object()));
                out.masks = entries(j.value("masks", nlohmann::json::object()));
                out.mask_fields = texts(j.value("mask_fields", nlohmann::json::object()));
                out.blend_modes = texts(j.value("blend_modes", nlohmann::json::object()));
                out.signals = texts(j.value("signals", nlohmann::json::object()));
                out.merge_strength = j.value("merge_strength", std::string());
                return out;
            }();
            return t;
        }

        const std::string kNone;

        const std::string &lookup(const std::map<std::string, std::string> &m, const std::string &key)
        {
            const auto it = m.find(key);
            return it == m.end() ? kNone : it->second;
        }

        const std::string &paramOf(const std::map<std::string, Entry> &m, const std::string &id, const std::string &param_id)
        {
            const auto it = m.find(id);
            if (it == m.end())
                return kNone;
            const auto p = it->second.params.find(param_id);
            if (p != it->second.params.end())
                return p->second;
            for (const auto &[key, text] : it->second.params)
                if (key.size() > 1 && key[0] == '*' && param_id.size() >= key.size() - 1 &&
                    param_id.compare(param_id.size() - (key.size() - 1), key.size() - 1, key, 1, key.size() - 1) == 0)
                    return text;
            return kNone;
        }
    }

    const std::string &tool(const std::string &tool_id)
    {
        const auto it = table().tools.find(tool_id);
        return it == table().tools.end() ? kNone : it->second.about;
    }
    const std::string &param(const std::string &tool_id, const std::string &param_id)
    {
        return paramOf(table().tools, tool_id, param_id);
    }
    const std::string &mask(const std::string &source_id)
    {
        const auto it = table().masks.find(source_id);
        return it == table().masks.end() ? kNone : it->second.about;
    }
    const std::string &maskParam(const std::string &source_id, const std::string &param_id)
    {
        return paramOf(table().masks, source_id, param_id);
    }
    const std::string &maskField(const std::string &field) { return lookup(table().mask_fields, field); }
    const std::string &blendMode(const std::string &mode) { return lookup(table().blend_modes, mode); }
    const std::string &mergeStrength() { return table().merge_strength; }
    const std::string &signal(const std::string &signal_id) { return lookup(table().signals, signal_id); }
}
