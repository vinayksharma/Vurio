#pragma once

// SPEC-1 (docs/todo_pipeline_spec.md): a pipeline's conditions. A condition
// is a CEL expression that answers yes or no about one photograph, written
// against the published environment in spec/pipeline/v1 (environment.yaml
// names the variables, environment.proto gives their types). CEL is
// evaluated by cel-cpp, the reference implementation.
//
// Nothing here knows about chains or recipes: text in, bool out.

#include <nlohmann/json.hpp>
#include <string>
#include <vector>

namespace MediaDedup::Adjustments
{
    class ConditionEngine
    {
    public:
        // Built on first use from the environment compiled into this binary.
        // `ready()` is false, with the reason, if that environment does not load.
        static const ConditionEngine &instance();
        bool ready(std::string *error = nullptr) const;

        // The environment file this build evaluates against, as published.
        static const std::string &environmentYaml();
        static constexpr const char *kEnvironmentName = "vurio.pipeline.v1";

        // What a condition can read, in declaration order: "source.iso"
        // and its kind ("number", "text", "bool" or "time"); `optional`
        // when a photograph may not have it.
        struct Field
        {
            std::string path;
            std::string kind;
            bool optional = false;
        };
        std::vector<Field> fields() const;

        // The condition parses, uses only declared variables and fields with
        // matching types, and returns a bool. `error` is the checker's
        // message, with the position in the expression.
        bool check(const std::string &expression, std::string &error) const;

        // The answer for one photograph. `bindings` is an object keyed by
        // variable name ({"source": {...}, "scene": {...}}); a variable or
        // field left out is absent. False with `error` when the condition
        // does not check, a binding names something undeclared, or the
        // evaluation itself fails (division by zero).
        bool evaluate(const std::string &expression, const nlohmann::json &bindings, bool &answer,
                      std::string &error) const;

    private:
        ConditionEngine();
        struct Impl;
        Impl *impl_; // lives for the process
    };
}
