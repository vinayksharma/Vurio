#include "adjustments/condition.hpp"

#include "checker/validation_result.h"
#include "common/ast.h"
#include "common/value.h"
#include "compiler/compiler.h"
#include "env/config.h"
#include "env/env.h"
#include "env/env_runtime.h"
#include "env/env_yaml.h"
#include "runtime/activation.h"
#include "runtime/runtime.h"

#include "pipeline/v1/environment.pb.h"

#include <google/protobuf/arena.h>
#include <google/protobuf/descriptor.h>
#include <google/protobuf/message.h>
#include <google/protobuf/util/json_util.h>
#include <memory>
#include <vector>

namespace MediaDedup::Adjustments
{
    namespace
    {
        const char kEnvironmentYaml[] =
#include "pipeline_environment.inc"
            ;

        // The generated pool belongs to protobuf; cel only borrows it.
        std::shared_ptr<const google::protobuf::DescriptorPool> generatedPool()
        {
            return std::shared_ptr<const google::protobuf::DescriptorPool>(
                google::protobuf::DescriptorPool::generated_pool(), [](const google::protobuf::DescriptorPool *) {});
        }

        std::string text(const absl::Status &status) { return std::string(status.message()); }
    }

    struct ConditionEngine::Impl
    {
        std::unique_ptr<cel::Compiler> compiler;
        std::unique_ptr<cel::Runtime> runtime;
        // Declared variable name → the message type bound to it; null for
        // a map from text to number (CAP-1b: `params`).
        std::vector<std::pair<std::string, const google::protobuf::Descriptor *>> variables;
        std::string load_error;

        void load()
        {
            // The messages must be linked in for the generated pool to hold them.
            google::protobuf::LinkMessageReflection<vurio::pipeline::v1::Source>();
            google::protobuf::LinkMessageReflection<vurio::pipeline::v1::Scene>();
            google::protobuf::LinkMessageReflection<vurio::pipeline::v1::Content>();

            cel::EnvConfigFromYamlOptions yaml_options;
            yaml_options.strict = true; // a field cel-cpp would ignore is an error, not a surprise
            auto config = cel::EnvConfigFromYaml(kEnvironmentYaml, yaml_options);
            if (!config.ok())
            {
                load_error = "pipeline environment: " + text(config.status());
                return;
            }
            const auto pool = generatedPool();
            for (const auto &variable : config->GetVariableConfigs())
            {
                if (variable.type_info.name == "map")
                {
                    const auto &of = variable.type_info.params;
                    if (of.size() != 2 || of[0].name != "string" || of[1].name != "double")
                    {
                        load_error = "pipeline environment: variable '" + variable.name +
                                     "' is a map this build does not bind (only text to number)";
                        return;
                    }
                    variables.emplace_back(variable.name, nullptr);
                    continue;
                }
                const auto *descriptor = pool->FindMessageTypeByName(variable.type_info.name);
                if (!descriptor)
                {
                    load_error = "pipeline environment: variable '" + variable.name + "' has the unknown type '" +
                                 variable.type_info.name + "'";
                    return;
                }
                variables.emplace_back(variable.name, descriptor);
            }

            cel::Env env;
            env.SetDescriptorPool(pool);
            env.SetConfig(*config);
            // The specification's one checker setting: a number may be
            // compared (< <= > >=) with a literal of the other numeric
            // kind, so `source.iso >= 3200` needs no `.0`.
            env.GetCompilerOptions().checker_options.enable_cross_numeric_comparisons = true;
            auto built_compiler = env.NewCompiler();
            if (!built_compiler.ok())
            {
                load_error = "pipeline environment: " + text(built_compiler.status());
                return;
            }
            cel::EnvRuntime env_runtime;
            env_runtime.SetDescriptorPool(pool);
            env_runtime.SetConfig(*config);
            auto built_runtime = env_runtime.NewRuntime();
            if (!built_runtime.ok())
            {
                load_error = "pipeline environment: " + text(built_runtime.status());
                return;
            }
            compiler = std::move(*built_compiler);
            runtime = std::move(*built_runtime);
        }

        // The checked expression, or null with the reason.
        std::unique_ptr<cel::Ast> compile(const std::string &expression, std::string &error) const
        {
            if (!load_error.empty())
            {
                error = load_error;
                return nullptr;
            }
            auto result = compiler->Compile(expression);
            if (!result.ok())
            {
                error = text(result.status());
                return nullptr;
            }
            if (!result->IsValid())
            {
                error = result->FormatError();
                return nullptr;
            }
            auto ast = result->ReleaseAst();
            if (!ast.ok())
            {
                error = text(ast.status());
                return nullptr;
            }
            const auto &type = (*ast)->GetReturnType();
            if (!type.has_primitive() || type.primitive() != cel::PrimitiveType::kBool)
            {
                error = "a condition must answer true or false; this expression does not";
                return nullptr;
            }
            return std::move(*ast);
        }
    };

    ConditionEngine::ConditionEngine() : impl_(new Impl) { impl_->load(); }

    const ConditionEngine &ConditionEngine::instance()
    {
        static const ConditionEngine *engine = new ConditionEngine();
        return *engine;
    }

    bool ConditionEngine::ready(std::string *error) const
    {
        if (error)
            *error = impl_->load_error;
        return impl_->load_error.empty();
    }

    const std::string &ConditionEngine::environmentYaml()
    {
        static const std::string yaml(kEnvironmentYaml);
        return yaml;
    }

    std::vector<ConditionEngine::Field> ConditionEngine::fields() const
    {
        using google::protobuf::FieldDescriptor;
        std::vector<Field> out;
        for (const auto &[name, descriptor] : impl_->variables)
        {
            if (!descriptor)
                continue; // a map: its keys are the recipe's, not the environment's
            for (int i = 0; i < descriptor->field_count(); ++i)
            {
                const FieldDescriptor *field = descriptor->field(i);
                Field f;
                f.path = name + "." + std::string(field->name());
                switch (field->cpp_type())
                {
                case FieldDescriptor::CPPTYPE_STRING: f.kind = "text"; break;
                case FieldDescriptor::CPPTYPE_BOOL: f.kind = "bool"; break;
                case FieldDescriptor::CPPTYPE_MESSAGE: f.kind = "time"; break; // the one message type: Timestamp
                default: f.kind = "number"; break;
                }
                f.optional = field->has_presence();
                out.push_back(std::move(f));
            }
        }
        return out;
    }

    bool ConditionEngine::check(const std::string &expression, std::string &error) const
    {
        error.clear();
        return impl_->compile(expression, error) != nullptr;
    }

    bool ConditionEngine::evaluate(const std::string &expression, const nlohmann::json &bindings, bool &answer,
                                   std::string &error) const
    {
        error.clear();
        auto ast = impl_->compile(expression, error);
        if (!ast)
            return false;
        if (!bindings.is_null() && !bindings.is_object())
        {
            error = "bindings must be an object keyed by variable name";
            return false;
        }

        auto *factory = google::protobuf::MessageFactory::generated_factory();
        const auto *pool = google::protobuf::DescriptorPool::generated_pool();
        google::protobuf::Arena arena;
        cel::Activation activation;
        if (bindings.is_object())
        {
            for (const auto &[name, unused] : bindings.items())
            {
                bool declared = false;
                for (const auto &variable : impl_->variables)
                    declared = declared || variable.first == name;
                if (!declared)
                {
                    error = "'" + name + "' is not a variable of the pipeline environment";
                    return false;
                }
            }
        }
        for (const auto &[name, descriptor] : impl_->variables)
        {
            if (!descriptor)
            {
                auto builder = cel::NewMapValueBuilder(&arena);
                if (bindings.is_object() && bindings.contains(name))
                {
                    const auto &entries = bindings.at(name);
                    if (!entries.is_object())
                    {
                        error = "'" + name + "' must be an object of numbers";
                        return false;
                    }
                    for (const auto &[key, number] : entries.items())
                    {
                        if (!number.is_number())
                        {
                            error = "'" + name + "." + key + "' must be a number";
                            return false;
                        }
                        const auto put = builder->Put(cel::StringValue::From(key, &arena), cel::DoubleValue(number.get<double>()));
                        if (!put.ok())
                        {
                            error = "'" + name + "." + key + "': " + text(put);
                            return false;
                        }
                    }
                }
                activation.InsertOrAssignValue(name, std::move(*builder).Build());
                continue;
            }
            auto *message = factory->GetPrototype(descriptor)->New(&arena);
            if (bindings.is_object() && bindings.contains(name))
            {
                const auto status = google::protobuf::util::JsonStringToMessage(bindings.at(name).dump(), message);
                if (!status.ok())
                {
                    error = "'" + name + "': " + text(status);
                    return false;
                }
            }
            activation.InsertOrAssignValue(name, cel::Value::WrapMessage(message, pool, factory, &arena));
        }

        auto program = impl_->runtime->CreateProgram(std::move(ast));
        if (!program.ok())
        {
            error = text(program.status());
            return false;
        }
        auto value = (*program)->Evaluate(&arena, activation);
        if (!value.ok())
        {
            error = text(value.status());
            return false;
        }
        if (value->IsError())
        {
            error = text(value->GetError().ToStatus());
            return false;
        }
        if (!value->IsBool())
        {
            error = "the condition did not answer true or false";
            return false;
        }
        answer = value->GetBool().NativeValue();
        return true;
    }
}
