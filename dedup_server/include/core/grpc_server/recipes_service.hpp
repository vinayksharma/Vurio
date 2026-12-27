#pragma once

// CHAIN-3 (docs/todo_tool_chain.md §7.4): the gRPC face of the recipe
// store. Marshalling only. Action tier (AR-7): the transport status is OK
// when the request was processed and the outcome travels in `success`,
// except where the client branches on a code: INVALID_ARGUMENT for a
// refused chain, ALREADY_EXISTS for a taken name, NOT_FOUND for a missing
// recipe or photo.

#include "core/grpc_server/grpc_service_common.hpp"
#include "adjustments/lut3d.hpp"
#include "adjustments/drivers.hpp"
#include "adjustments/auto_enhance.hpp"
#include "adjustments/condition.hpp"
#include "adjustments/conditions.hpp"
#include "adjustments/pipeline_requirements.hpp"
#include <cstdio>
#include "adjustments/recipe_store.hpp"
#include "adjustments/scene_signals.hpp"

namespace MediaDedup {
namespace Core {

class RecipesServiceImpl final : public vurio::dedup::RecipesService::Service {
public:
    RecipesServiceImpl() = default;

    grpc::Status ListRecipes(grpc::ServerContext*, const vurio::dedup::Empty*,
                             vurio::dedup::RecipeList* reply) override {
        for (const auto& row : MediaDedup::Adjustments::RecipeStore::instance().list())
            fill(row, reply->add_recipes());
        return grpc::Status::OK;
    }

    // AUDIT-1: a recipe saved, changed, archived, deleted or imported, in
    // the trail of the catalogue that holds it. file_path is empty: a
    // recipe is not a file; it is named in the detail.
    static void audit(grpc::ServerContext* context, const char* event, const MediaDedup::RecipeRow& recipe,
                      nlohmann::json detail = nlohmann::json::object()) {
        auto db = MediaDedup::Adjustments::AdjustmentStore::instance().database();
        if (!db) return;
        detail["id"] = recipe.id;
        detail["name"] = recipe.name;
        MediaDedup::Audit::ActorScope who(actorOf(context));
        MediaDedup::AuditOps::record(*db, event, "", detail.dump());
    }
    static bool ok(const MediaDedup::Adjustments::RecipeStore::Result& r) {
        return r.outcome == MediaDedup::Adjustments::RecipeStore::Outcome::Ok && r.recipe.has_value();
    }

    grpc::Status SaveRecipe(grpc::ServerContext* context, const vurio::dedup::SaveRecipeRequest* request,
                            vurio::dedup::RecipeResponse* reply) override {
        auto r = MediaDedup::Adjustments::RecipeStore::instance().save(
            request->name(), request->description(), request->chain_json(), request->from_file_path(),
            request->include_geometry());
        if (ok(r)) audit(context, MediaDedup::Audit::kRecipeSave, *r.recipe, {{"from", request->from_file_path()}});
        return finish(r, reply);
    }

    grpc::Status UpdateRecipe(grpc::ServerContext* context, const vurio::dedup::UpdateRecipeRequest* request,
                              vurio::dedup::RecipeResponse* reply) override {
        auto before = MediaDedup::Adjustments::RecipeStore::instance().get(request->id());
        auto r = MediaDedup::Adjustments::RecipeStore::instance().update(
            request->id(), request->name(), request->description(), request->set_chain(), request->chain_json());
        if (ok(r))
            audit(context, MediaDedup::Audit::kRecipeUpdate, *r.recipe,
                  {{"was_name", before ? before->name : std::string()}, {"chain", request->set_chain()}});
        return finish(r, reply);
    }

    grpc::Status DeleteRecipe(grpc::ServerContext* context, const vurio::dedup::RecipeIdRequest* request,
                              vurio::dedup::Empty*) override {
        auto recipe = MediaDedup::Adjustments::RecipeStore::instance().get(request->id());
        if (!recipe)
            return grpc::Status(grpc::StatusCode::NOT_FOUND, "no recipe with id " + request->id());
        if (MediaDedup::Adjustments::RecipeStore::instance().remove(request->id()))
            audit(context, MediaDedup::Audit::kRecipeDelete, *recipe, {{"source", recipe->source}});
        return grpc::Status::OK;
    }

    grpc::Status SetRecipeArchived(grpc::ServerContext* context, const vurio::dedup::SetRecipeArchivedRequest* request,
                                   vurio::dedup::RecipeResponse* reply) override {
        auto r = MediaDedup::Adjustments::RecipeStore::instance().setArchived(request->id(), request->archived());
        if (ok(r)) audit(context, MediaDedup::Audit::kRecipeArchive, *r.recipe, {{"archived", request->archived()}});
        return finish(r, reply);
    }

    grpc::Status ValidateChain(grpc::ServerContext*, const vurio::dedup::ValidateChainRequest* request,
                               vurio::dedup::ValidateChainResponse* reply) override {
        auto v = MediaDedup::Adjustments::RecipeStore::instance().validate(request->chain_json(), request->file_path());
        reply->set_ok(v.ok);
        reply->set_error_message(v.error);
        reply->set_node_count(v.node_count);
        return grpc::Status::OK;
    }

    grpc::Status GetSceneSignals(grpc::ServerContext*, const vurio::dedup::SceneSignalsRequest* request,
                                 vurio::dedup::SceneSignalsResponse* reply) override {
        using MediaDedup::Adjustments::SceneSignals;
        SceneSignals signals;
        if (!request->file_path().empty())
            signals = MediaDedup::Adjustments::SignalService::instance().forFile(request->file_path());
        for (const auto& spec : SceneSignals::catalogue()) {
            auto* s = reply->add_signals();
            s->set_id(spec.id);
            s->set_label(spec.label);
            s->set_low_label(spec.low_label);
            s->set_high_label(spec.high_label);
            s->set_min(spec.min);
            s->set_max(spec.max);
            s->set_advanced(spec.advanced);
            s->set_available(signals.has(spec.id));
            s->set_value(signals.value(spec.id));
        }
        return grpc::Status::OK;
    }

    grpc::Status ResolveDrivers(grpc::ServerContext*, const vurio::dedup::ResolveDriversRequest* request,
                                vurio::dedup::ResolveDriversResponse* reply) override {
        using namespace MediaDedup::Adjustments;
        nlohmann::json chain;
        std::string error;
        if (!RecipeStore::parseChain(request->chain_json(), chain, error) ||
            !Drivers::validate(chain, ToolRegistry::instance(), error) ||
            !Conditions::validate(chain, error)) {
            reply->set_ok(false);
            reply->set_error_message(error);
            return grpc::Status::OK;
        }
        // SPEC-1: the chain comes from another photograph, so its
        // conditions are answered again for this one, before the drivers
        // (as on recipe apply).
        if (Conditions::hasAny(chain)) {
            std::vector<std::string> failures;
            reply->set_conditions_changed(
                Conditions::answer(chain, Conditions::bindingsFor(request->file_path()), &failures));
            for (const auto& failure : failures) reply->add_condition_errors(failure);
        }
        int n = Drivers::resolve(chain, SignalService::instance().forFile(request->file_path()), ToolRegistry::instance());
        reply->set_ok(true);
        reply->set_chain_json(chain.dump());
        reply->set_resolved(n);
        return grpc::Status::OK;
    }

    grpc::Status CheckCondition(grpc::ServerContext*, const vurio::dedup::CheckConditionRequest* request,
                                vurio::dedup::CheckConditionResponse* reply) override {
        using namespace MediaDedup::Adjustments;
        const auto& engine = ConditionEngine::instance();
        const bool has_file = !request->file_path().empty();
        // CAP-1a: the editor shows every value of the photograph in view,
        // the costly ones too (measured once, then remembered).
        nlohmann::json values = has_file ? Conditions::valuesFor(request->file_path()) : nlohmann::json::object();
        // CAP-1b: what `params.<id>` reads, from the caller (the knobs of
        // the recipe the condition belongs to).
        {
            nlohmann::json params = nlohmann::json::object();
            for (const auto& [id, value] : request->parameters()) params[id] = value;
            values[ConditionEngine::kParams] = std::move(params);
        }
        for (const auto& field : engine.fields()) {
            auto* f = reply->add_fields();
            f->set_path(field.path);
            f->set_kind(field.kind);
            f->set_optional(field.optional);
            const auto dot = field.path.find('.');
            const std::string variable = field.path.substr(0, dot), name = field.path.substr(dot + 1);
            if (!values.contains(variable) || !values[variable].contains(name)) continue;
            const auto& value = values[variable][name];
            f->set_has_value(true);
            if (value.is_string()) f->set_value_text(value.get<std::string>());
            else if (value.is_boolean()) f->set_value_text(value.get<bool>() ? "true" : "false");
            else if (value.is_number()) {
                char text[32];
                std::snprintf(text, sizeof(text), "%.4g", value.get<double>());
                f->set_value_text(text);
            }
        }
        if (request->expression().empty()) return grpc::Status::OK;
        std::string error;
        if (!engine.check(request->expression(), error)) {
            reply->set_error_message(error);
            return grpc::Status::OK;
        }
        for (const auto& id : PipelineRequirements::parametersRead(request->expression())) {
            if (request->parameters().count(id)) continue;
            reply->set_error_message("the condition reads the parameter '" + id + "', which the recipe does not have");
            return grpc::Status::OK;
        }
        reply->set_ok(true);
        if (!has_file) return grpc::Status::OK;
        bool answer = false;
        if (engine.evaluate(request->expression(), values, answer, error)) {
            reply->set_answered(true);
            reply->set_answer(answer);
        } else {
            reply->set_error_message(error);
        }
        return grpc::Status::OK;
    }

    grpc::Status ApplyRecipe(grpc::ServerContext* context, const vurio::dedup::ApplyRecipeRequest* request,
                             vurio::dedup::SetAdjustmentsResponse* reply) override {
        MediaDedup::Audit::ActorScope who(actorOf(context)); // AUDIT-1: the commit below is an edit
        using Mode = MediaDedup::Adjustments::RecipeStore::ApplyMode;
        using Outcome = MediaDedup::Adjustments::AdjustmentStore::Outcome;
        Mode mode = request->mode() == "append" ? Mode::Append : request->mode() == "insert" ? Mode::Insert : Mode::Replace;
        const std::map<std::string, double> parameters(request->parameters().begin(), request->parameters().end());
        auto result = MediaDedup::Adjustments::RecipeStore::instance().apply(request->file_path(), request->recipe_id(),
                                                                             mode, request->index(), parameters);
        return finishCommit(result, reply);
    }

    // CAP-1b: move the knobs of one applied recipe. Nothing is saved.
    grpc::Status SetChainParameters(grpc::ServerContext*, const vurio::dedup::SetChainParametersRequest* request,
                                    vurio::dedup::SetChainParametersResponse* reply) override {
        using namespace MediaDedup::Adjustments;
        nlohmann::json chain;
        std::string error;
        if (!RecipeStore::parseChain(request->chain_json(), chain, error) ||
            !Drivers::validate(chain, ToolRegistry::instance(), error) ||
            !Conditions::validate(chain, error)) {
            reply->set_ok(false);
            reply->set_error_message(error);
            return grpc::Status::OK;
        }
        const std::string group = request->group_id();
        const std::string* scope = request->whole_chain() ? nullptr : &group;
        const std::map<std::string, double> values(request->values().begin(), request->values().end());
        int changed = 0;
        if (!Drivers::setParameters(chain, values, ToolRegistry::instance(), scope, error, &changed)) {
            reply->set_ok(false);
            reply->set_error_message(error);
            return grpc::Status::OK;
        }
        // A condition that reads a knob is answered again where the knob now stands.
        if (!values.empty() && Conditions::hasAny(chain)) {
            std::vector<std::string> failures;
            if (request->file_path().empty()) {
                reply->set_conditions_changed(Conditions::answerParameters(chain, nullptr, scope, &failures));
            } else {
                const nlohmann::json bindings = Conditions::bindingsFor(request->file_path());
                reply->set_conditions_changed(Conditions::answerParameters(chain, &bindings, scope, &failures));
            }
            for (const auto& failure : failures) reply->add_condition_errors(failure);
        }
        reply->set_ok(true);
        reply->set_chain_json(chain.dump());
        reply->set_resolved(changed);
        for (const auto& p : Drivers::parameters(chain, scope)) {
            auto* out = reply->add_parameters();
            out->set_id(p.value("id", std::string()));
            out->set_label(p.value("label", std::string()));
            out->set_min(p.value("min", 0.0));
            out->set_max(p.value("max", 1.0));
            out->set_default_value(p.value("default", 0.0));
            out->set_value(p.value("value", 0.0));
            out->set_description(p.value("description", std::string()));
        }
        return grpc::Status::OK;
    }

    grpc::Status AutoEnhance(grpc::ServerContext* context, const vurio::dedup::AdjustmentsFileRequest* request,
                             vurio::dedup::SetAdjustmentsResponse* reply) override {
        MediaDedup::Audit::ActorScope who(actorOf(context));
        return finishCommit(MediaDedup::Adjustments::AutoEnhance::apply(request->file_path()), reply);
    }

    static grpc::Status finishCommit(const MediaDedup::Adjustments::AdjustmentStore::CommitResult& result,
                                     vurio::dedup::SetAdjustmentsResponse* reply) {
        using Outcome = MediaDedup::Adjustments::AdjustmentStore::Outcome;
        reply->set_success(result.outcome == Outcome::Ok);
        reply->set_error_message(result.error);
        reply->set_render_revision(result.render_revision);
        reply->set_display_width(result.display_dims.width);
        reply->set_display_height(result.display_dims.height);
        reply->set_sidecar_spooled(result.sidecar_spooled);
        reply->set_sidecar_path(result.sidecar_path);
        reply->set_history_index(result.history_index);
        for (const auto& step : result.history_steps) {
            auto* h = reply->add_history_steps();
            h->set_label(step.first);
            h->set_at(step.second);
        }
        for (const auto& s : result.snapshots) {
            auto* p = reply->add_snapshots();
            p->set_id(s.id);
            p->set_name(s.name);
            p->set_at(s.at);
            p->set_node_count(s.node_count);
        }
        switch (result.outcome) {
            case Outcome::Ok: return grpc::Status::OK;
            case Outcome::Invalid: return grpc::Status(grpc::StatusCode::INVALID_ARGUMENT, result.error);
            case Outcome::NotFound: return grpc::Status(grpc::StatusCode::NOT_FOUND, result.error);
            case Outcome::OutOfRange: return grpc::Status(grpc::StatusCode::OUT_OF_RANGE, result.error);
            case Outcome::Disabled: return grpc::Status(grpc::StatusCode::FAILED_PRECONDITION, result.error);
            case Outcome::Internal: break;
        }
        return grpc::Status(grpc::StatusCode::INTERNAL, result.error);
    }

    grpc::Status ExportRecipes(grpc::ServerContext*, const vurio::dedup::RecipeIdsRequest* request,
                               vurio::dedup::RecipesFile* reply) override {
        std::vector<std::string> ids(request->ids().begin(), request->ids().end());
        reply->set_json(MediaDedup::Adjustments::RecipeStore::instance().exportJson(ids));
        return grpc::Status::OK;
    }

    // CATCHUP-7: the LUT library.
    static void fill(vurio::dedup::LutRecord* out, const MediaDedup::Adjustments::LutInfo& info) {
        out->set_id(info.id);
        out->set_name(info.name);
        out->set_size(info.size);
        out->set_created_at(info.created_at);
    }

    grpc::Status ListLuts(grpc::ServerContext*, const vurio::dedup::Empty*, vurio::dedup::LutList* reply) override {
        for (const auto& info : MediaDedup::Adjustments::LutStore::instance().list()) fill(reply->add_luts(), info);
        return grpc::Status::OK;
    }

    grpc::Status AddLut(grpc::ServerContext*, const vurio::dedup::AddLutRequest* request,
                        vurio::dedup::LutResponse* reply) override {
        using MediaDedup::Adjustments::LutStore;
        MediaDedup::Adjustments::LutInfo info;
        std::string error;
        const LutStore::Outcome outcome = LutStore::instance().addCube(request->cube_text(), request->name(), info, error);
        if (outcome == LutStore::Outcome::Internal) return grpc::Status(grpc::StatusCode::INTERNAL, error);
        reply->set_success(outcome == LutStore::Outcome::Ok);
        reply->set_error_message(outcome == LutStore::Outcome::Ok ? "" : error);
        if (outcome == LutStore::Outcome::Ok) fill(reply->mutable_lut(), info);
        return grpc::Status::OK;
    }

    grpc::Status RemoveLut(grpc::ServerContext*, const vurio::dedup::LutIdRequest* request,
                           vurio::dedup::LutResponse* reply) override {
        using MediaDedup::Adjustments::LutStore;
        MediaDedup::Adjustments::LutInfo info;
        const bool known = LutStore::instance().info(request->id(), info);
        const LutStore::Outcome outcome = LutStore::instance().remove(request->id());
        if (outcome == LutStore::Outcome::Internal) return grpc::Status(grpc::StatusCode::INTERNAL, "the table could not be removed");
        reply->set_success(outcome == LutStore::Outcome::Ok);
        if (outcome == LutStore::Outcome::NotFound) reply->set_error_message("there is no such table");
        if (known && outcome == LutStore::Outcome::Ok) fill(reply->mutable_lut(), info);
        return grpc::Status::OK;
    }

    grpc::Status ImportRecipes(grpc::ServerContext* context, const vurio::dedup::ImportRecipesRequest* request,
                               vurio::dedup::ImportRecipesResult* reply) override {
        auto& store = MediaDedup::Adjustments::RecipeStore::instance();
        auto r = store.importJson(request->json(), MediaDedup::Adjustments::RecipeStore::policyFromString(request->conflict_policy()),
                                  request->check_only());
        if (r.ok && (r.imported > 0 || r.replaced > 0)) {
            nlohmann::json names = nlohmann::json::array();
            for (const auto& o : r.outcomes)
                if (o.outcome != "skipped" && o.outcome != "error" && names.size() < 50) names.push_back(o.name);
            audit(context, MediaDedup::Audit::kRecipeImport, MediaDedup::RecipeRow{},
                  {{"imported", r.imported}, {"replaced", r.replaced}, {"skipped", r.skipped}, {"names", names}});
        }
        reply->set_success(r.ok);
        reply->set_error_message(r.error);
        reply->set_imported(r.imported);
        reply->set_replaced(r.replaced);
        reply->set_skipped(r.skipped);
        for (const auto& o : r.outcomes) {
            auto* po = reply->add_outcomes();
            po->set_name(o.name);
            po->set_outcome(o.outcome);
            po->set_message(o.message);
            po->set_recipe_id(o.id);
        }
        return grpc::Status::OK;
    }

private:
    static void fill(const MediaDedup::RecipeRow& row, vurio::dedup::Recipe* out) {
        out->set_id(row.id);
        out->set_name(row.name);
        out->set_description(row.description);
        out->set_chain_json(row.chain);
        nlohmann::json chain;
        std::string error;
        out->set_node_count(MediaDedup::Adjustments::RecipeStore::parseChain(row.chain, chain, error) && chain.is_array()
                            ? static_cast<int>(chain.size()) : 0);
        out->set_includes_geometry(row.includes_geometry);
        out->set_source(row.source);
        out->set_archived(row.archived);
        out->set_created_at(row.created_at);
        out->set_updated_at(row.updated_at);
    }

    static grpc::Status finish(const MediaDedup::Adjustments::RecipeStore::Result& r, vurio::dedup::RecipeResponse* reply) {
        using Outcome = MediaDedup::Adjustments::RecipeStore::Outcome;
        reply->set_success(r.outcome == Outcome::Ok);
        reply->set_error_message(r.error);
        if (r.recipe) fill(*r.recipe, reply->mutable_recipe());
        switch (r.outcome) {
            case Outcome::Ok: return grpc::Status::OK;
            case Outcome::Invalid: return grpc::Status(grpc::StatusCode::INVALID_ARGUMENT, r.error);
            case Outcome::NotFound: return grpc::Status(grpc::StatusCode::NOT_FOUND, r.error);
            case Outcome::AlreadyExists: return grpc::Status(grpc::StatusCode::ALREADY_EXISTS, r.error);
            case Outcome::Internal: break;
        }
        return grpc::Status(grpc::StatusCode::INTERNAL, r.error);
    }
};

} // namespace Core
} // namespace MediaDedup
