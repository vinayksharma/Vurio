#pragma once

// A JSON Schema validator for the keywords the Vurio specifications use,
// so the tests can check that what the server writes conforms to the
// schemas it publishes (spec/pipeline/v1/pipeline.schema.json) without a
// dependency. Draft 2020-12 semantics for: $ref (within the document),
// type, const, enum, required, properties, additionalProperties: false,
// items, allOf, oneOf, not, minimum, maximum, minItems, maxItems,
// minLength, pattern. Any other keyword is ignored, as an annotation would be;
// unsupportedKeywords() lists the ones a schema uses, so a test can fail
// when the generator starts using one this file does not check.

#include <nlohmann/json.hpp>
#include <regex>
#include <set>
#include <string>
#include <vector>

namespace MiniJsonSchema
{
    using json = nlohmann::ordered_json;

    inline const std::set<std::string> &checked()
    {
        static const std::set<std::string> k = {"$ref", "type", "const", "enum", "required", "properties",
                                                "additionalProperties", "items", "allOf", "oneOf", "not",
                                                "minimum", "maximum", "minItems", "maxItems", "minLength", "pattern"};
        return k;
    }

    inline const std::set<std::string> &annotations()
    {
        static const std::set<std::string> k = {"$schema", "$id", "$defs", "title", "description", "default"};
        return k;
    }

    // Keywords used anywhere in `schema` that are neither checked nor annotations.
    inline void unsupportedKeywords(const json &schema, std::set<std::string> &out, bool in_properties = false)
    {
        if (schema.is_array())
        {
            for (const auto &item : schema)
                unsupportedKeywords(item, out);
            return;
        }
        if (!schema.is_object())
            return;
        for (const auto &[key, value] : schema.items())
        {
            // The keys of `properties` and `$defs` are names, not keywords.
            if (!in_properties && !checked().count(key) && !annotations().count(key))
                out.insert(key);
            if (key == "const" || key == "enum" || key == "default")
                continue;
            unsupportedKeywords(value, out, !in_properties && (key == "properties" || key == "$defs"));
        }
    }

    inline const json *resolve(const json &root, const std::string &ref)
    {
        if (ref == "#")
            return &root;
        const std::string prefix = "#/$defs/";
        if (ref.rfind(prefix, 0) != 0 || !root.contains("$defs"))
            return nullptr;
        const std::string name = ref.substr(prefix.size());
        return root["$defs"].contains(name) ? &root["$defs"][name] : nullptr;
    }

    inline bool isType(const json &value, const std::string &type)
    {
        if (type == "object")
            return value.is_object();
        if (type == "array")
            return value.is_array();
        if (type == "string")
            return value.is_string();
        if (type == "boolean")
            return value.is_boolean();
        if (type == "null")
            return value.is_null();
        if (type == "number")
            return value.is_number();
        if (type == "integer")
            return value.is_number_integer() ||
                   (value.is_number_float() && value.get<double>() == static_cast<double>(static_cast<long long>(value.get<double>())));
        return false;
    }

    // Appends "<path>: <what is wrong>" for each violation. Returns whether there were none.
    inline bool validate(const json &root, const json &schema, const json &value, const std::string &path,
                         std::vector<std::string> &errors)
    {
        const size_t before = errors.size();
        const auto fail = [&](const std::string &what) { errors.push_back((path.empty() ? "$" : path) + ": " + what); };
        if (schema.is_boolean())
        {
            if (!schema.get<bool>())
                fail("nothing is allowed here");
            return errors.size() == before;
        }
        if (!schema.is_object())
            return true;
        if (schema.contains("$ref"))
        {
            const json *target = resolve(root, schema["$ref"].get<std::string>());
            if (!target)
                fail("unresolved $ref " + schema["$ref"].get<std::string>());
            else
                validate(root, *target, value, path, errors);
        }
        if (schema.contains("type") && schema["type"].is_string() && !isType(value, schema["type"].get<std::string>()))
            fail("is not of type " + schema["type"].get<std::string>());
        if (schema.contains("const") && json(value) != schema["const"])
            fail("is not " + schema["const"].dump());
        if (schema.contains("enum"))
        {
            bool found = false;
            for (const auto &option : schema["enum"])
                found = found || option == value;
            if (!found)
                fail(value.dump() + " is not one of the allowed values");
        }
        if (value.is_number())
        {
            if (schema.contains("minimum") && value.get<double>() < schema["minimum"].get<double>())
                fail(value.dump() + " is below the minimum " + schema["minimum"].dump());
            if (schema.contains("maximum") && value.get<double>() > schema["maximum"].get<double>())
                fail(value.dump() + " is above the maximum " + schema["maximum"].dump());
        }
        if (value.is_string() && schema.contains("minLength") &&
            value.get<std::string>().size() < schema["minLength"].get<size_t>())
            fail("is shorter than " + schema["minLength"].dump());
        if (value.is_string() && schema.contains("pattern") &&
            !std::regex_search(value.get<std::string>(), std::regex(schema["pattern"].get<std::string>())))
            fail("does not match " + schema["pattern"].dump());
        if (value.is_array())
        {
            if (schema.contains("minItems") && value.size() < schema["minItems"].get<size_t>())
                fail("has fewer than " + schema["minItems"].dump() + " items");
            if (schema.contains("maxItems") && value.size() > schema["maxItems"].get<size_t>())
                fail("has more than " + schema["maxItems"].dump() + " items");
            if (schema.contains("items"))
                for (size_t i = 0; i < value.size(); ++i)
                    validate(root, schema["items"], value[i], path + "[" + std::to_string(i) + "]", errors);
        }
        if (value.is_object())
        {
            if (schema.contains("required"))
                for (const auto &name : schema["required"])
                    if (!value.contains(name.get<std::string>()))
                        fail("has no '" + name.get<std::string>() + "'");
            const bool closed = schema.contains("additionalProperties") && schema["additionalProperties"].is_boolean() &&
                                !schema["additionalProperties"].get<bool>();
            for (const auto &[key, member] : value.items())
            {
                if (schema.contains("properties") && schema["properties"].contains(key))
                    validate(root, schema["properties"][key], member, path + "." + key, errors);
                else if (closed)
                    fail("has no property '" + key + "'");
            }
        }
        if (schema.contains("allOf"))
            for (const auto &part : schema["allOf"])
                validate(root, part, value, path, errors);
        if (schema.contains("oneOf"))
        {
            // For the message, the closest kind is the one with the fewest
            // violations among those whose name matches ("tool", "source").
            int matches = 0;
            std::vector<std::string> closest;
            size_t closest_score = static_cast<size_t>(-1);
            for (const auto &option : schema["oneOf"])
            {
                std::vector<std::string> inner;
                if (validate(root, option, value, path, inner))
                {
                    ++matches;
                    continue;
                }
                size_t score = inner.size();
                for (const auto &e : inner)
                    if (e.find(".tool: is not") != std::string::npos || e.find(".source: is not") != std::string::npos)
                        score += 1000;
                if (score < closest_score)
                {
                    closest = inner;
                    closest_score = score;
                }
            }
            if (matches == 0)
            {
                fail("matches none of the allowed kinds; closest:");
                errors.insert(errors.end(), closest.begin(), closest.end());
            }
            else if (matches > 1)
                fail("matches " + std::to_string(matches) + " kinds where exactly one is allowed");
        }
        if (schema.contains("not"))
        {
            std::vector<std::string> inner;
            if (validate(root, schema["not"], value, path, inner))
                fail("is a value that is not allowed here");
        }
        return errors.size() == before;
    }

    inline std::string joined(const std::vector<std::string> &errors)
    {
        std::string out;
        for (const auto &e : errors)
            out += e + "\n";
        return out;
    }
}
