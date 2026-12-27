#pragma once

// ADJ-1 (docs/todo_image_adjustments.md §5.8): the gRPC face of the
// adjustment store. Marshalling only; every rule lives in
// Adjustments::AdjustmentStore. Status-code convention (AR-7): this is an
// action surface, but the media-style codes are used where the client
// branches on them — INVALID_ARGUMENT for a refused document (the tool's
// error text), NOT_FOUND for an unregistered file.

#include "core/grpc_server/grpc_service_common.hpp"
#include "adjustments/condition.hpp"
#include "adjustments/engine_epoch.hpp"
#include "adjustments/pipeline_requirements.hpp"
#include "adjustments/tool_help.hpp"
#include "adjustments/adjustment_document.hpp"
#include "adjustments/adjustment_store.hpp"
#include "adjustments/export_models.hpp"
#include "adjustments/export_renderer.hpp"
#include "adjustments/mask_service.hpp"
#include "adjustments/preview_session.hpp"
#include "adjustments/masks.hpp"
#include "adjustments/tool_registry.hpp"
#include "adjustments/lens_profiles.hpp"
#include "adjustments/tools/lens_tool.hpp"
#include <cmath>
#include <cstdio>
#include <cstring>

namespace MediaDedup {
namespace Core {

class AdjustmentsServiceImpl final : public vurio::dedup::AdjustmentsService::Service {
public:
    AdjustmentsServiceImpl() = default;

    grpc::Status DescribeTools(grpc::ServerContext*, const vurio::dedup::Empty*,
                               vurio::dedup::ToolDescriptors* reply) override {
        for (const auto& d : MediaDedup::Adjustments::ToolRegistry::instance().descriptors())
            fillDescriptor(d, reply->add_tools());
        // CHAIN-4: the split itself is a tool in the catalogue; its lanes'
        // mask sources are described alongside.
        {
            MediaDedup::Adjustments::ToolDescriptor split;
            split.id = MediaDedup::Adjustments::AdjustmentDocument::kSplitTool;
            split.label = "Split";
            split.category = MediaDedup::Adjustments::ToolCategory::Split;
            split.icon = "arrow.triangle.branch";
            split.summary = "{lanes} lanes";
            fillDescriptor(split, reply->add_tools());
        }
        // CHAIN-5: a detected source whose backend cannot run here (no
        // model, masks disabled) is hidden from the catalogue; a document
        // that names it still parses and renders that lane as a no-op.
        for (const auto& d : MediaDedup::Adjustments::MaskRegistry::instance().descriptors())
            if (MediaDedup::Adjustments::MaskService::instance().available(d.id))
                fillDescriptor(d, reply->add_mask_sources());
        reply->set_document_version(MediaDedup::Adjustments::AdjustmentDocument::kVersion);
        for (const auto& mode : MediaDedup::Adjustments::RenderPlan::blendModes()) reply->add_blend_modes(mode);
        // CHAIN-6: the export sheet's defaults ride along with the catalogue.
        auto defaults = MediaDedup::Adjustments::Exporter::instance().defaults();
        reply->set_pipeline_environment(MediaDedup::Adjustments::ConditionEngine::kEnvironmentName);
        reply->set_pipeline_minor(MediaDedup::Adjustments::PipelineRequirements::kMinor);
        reply->set_working_space(MediaDedup::Adjustments::ChainEngine::kWorkingSpace);
        reply->set_engine_epoch(MediaDedup::Adjustments::ChainEngine::kEngineEpoch);
        for (const auto& f : MediaDedup::Adjustments::PipelineRequirements::features()) reply->add_features(f);
        reply->set_export_default_format(defaults.format);
        reply->set_export_default_quality(defaults.quality);
        for (const auto& f : MediaDedup::Adjustments::Exporter::formats()) reply->add_export_formats(f);
        // CHAIN-7h: the sheet shows the AI finishing controls only when
        // their models are installed.
        reply->set_export_denoise_available(MediaDedup::Adjustments::ExportModels::denoiseAvailable());
        reply->set_export_upscale_available(MediaDedup::Adjustments::ExportModels::upscaleAvailable());
        return grpc::Status::OK;
    }

    // CHAIN-6 (docs §8): a new file in the user's folder, nothing else.
    grpc::Status ExportRendered(grpc::ServerContext* context, const vurio::dedup::ExportRequest* request,
                                vurio::dedup::ExportResponse* reply) override {
        using MediaDedup::Adjustments::ExportResult;
        if (request->file_path().empty())
            return grpc::Status(grpc::StatusCode::INVALID_ARGUMENT, "file_path is required");
        if (!db() || !MediaDedup::ScannedFilesOps::getByPath(*db(), request->file_path()))
            return grpc::Status(grpc::StatusCode::NOT_FOUND, "not a registered file");
        MediaDedup::Adjustments::ExportRequest r;
        r.file_path = request->file_path();
        r.folder = request->folder();
        r.format = request->format();
        r.quality = request->quality();
        r.max_side = request->max_side();
        r.name_suffix = request->name_suffix().empty() ? defaultExportSuffix(request->file_path()) : request->name_suffix();
        r.denoise = request->denoise();
        r.upscale = request->upscale() == 0 ? 1 : request->upscale();
        r.dpi = request->dpi();
        r.original = request->original();
        r.overwrite = request->overwrite();
        // A photograph of the catalogue is never what an export replaces.
        r.keep = [this](const std::string& path) {
            return db() && MediaDedup::ScannedFilesOps::getByPath(*db(), path).has_value();
        };
        auto plan = MediaDedup::Adjustments::AdjustmentStore::instance().planFor(request->file_path());
        // EXPORT-1: a photograph with no edits is not an "edit".
        r.plain_name = request->name_suffix().empty() && plan.isIdentity();
        ExportResult result = MediaDedup::Adjustments::Exporter::instance().run(r, plan);
        reply->set_written_path(result.written_path);
        reply->set_width(result.width);
        reply->set_height(result.height);
        reply->set_exif_copied(result.exif_copied);
        reply->set_warning(result.warning);
        reply->set_replaced(result.replaced);
        if (result.outcome == ExportResult::Outcome::Ok) {
            // AUDIT-1: what was written and where. The source is not touched.
            MediaDedup::Audit::ActorScope who(actorOf(context));
            MediaDedup::AuditOps::record(
                *db(), MediaDedup::Audit::kExport, request->file_path(),
                nlohmann::json{{"to", result.written_path}, {"width", result.width}, {"height", result.height},
                               {"source_file", r.original}, {"replaced", result.replaced}}.dump());
        }
        switch (result.outcome) {
            case ExportResult::Outcome::Ok: return grpc::Status::OK;
            case ExportResult::Outcome::Invalid: return grpc::Status(grpc::StatusCode::INVALID_ARGUMENT, result.error);
            case ExportResult::Outcome::NotFound: return grpc::Status(grpc::StatusCode::NOT_FOUND, result.error);
            case ExportResult::Outcome::Denied: return grpc::Status(grpc::StatusCode::PERMISSION_DENIED, result.error);
            case ExportResult::Outcome::Internal: break;
        }
        return grpc::Status(grpc::StatusCode::INTERNAL, result.error);
    }

    // EXPORT-1: the user's export settings, one JSON value in the
    // catalogue's user_settings table.
    static constexpr const char* kExportSettingsKey = "export.settings";

    grpc::Status GetExportSettings(grpc::ServerContext*, const vurio::dedup::ExportSettingsRequest* request,
                                   vurio::dedup::ExportSettingsResponse* reply) override {
        if (!db())
            return grpc::Status(grpc::StatusCode::UNAVAILABLE, "no catalogue is open");
        fillExportSettings(request->default_folder(), reply);
        return grpc::Status::OK;
    }

    grpc::Status SetExportSettings(grpc::ServerContext*, const vurio::dedup::SetExportSettingsRequest* request,
                                   vurio::dedup::ExportSettingsResponse* reply) override {
        if (!db())
            return grpc::Status(grpc::StatusCode::UNAVAILABLE, "no catalogue is open");
        const auto& s = request->settings();
        if (s.quality() < 0 || s.quality() > 100)
            return grpc::Status(grpc::StatusCode::INVALID_ARGUMENT, "quality must be between 0 and 100");
        if (s.max_side() < 0)
            return grpc::Status(grpc::StatusCode::INVALID_ARGUMENT, "the long-side limit cannot be negative");
        if (s.dpi() < 0 || s.dpi() > MediaDedup::Adjustments::kMaxDpi)
            return grpc::Status(grpc::StatusCode::INVALID_ARGUMENT, "the resolution is out of range");
        if (!(s.denoise() >= 0 && s.denoise() <= 1))
            return grpc::Status(grpc::StatusCode::INVALID_ARGUMENT, "the denoise strength must be within [0, 1]");
        if (!s.scope().empty() && s.scope() != "distinct" && s.scope() != "representatives" && s.scope() != "all")
            return grpc::Status(grpc::StatusCode::INVALID_ARGUMENT, "unknown export scope");
        nlohmann::json j = {
            {"folder", s.folder()}, {"format", s.format()}, {"quality", s.quality()},
            {"limit_long_side", s.limit_long_side()}, {"max_side", s.max_side()},
            {"denoise", s.denoise()}, {"upscale", s.upscale()}, {"dpi", s.dpi()},
            {"original", s.original()}, {"allow_quality_and_dpi", s.allow_quality_and_dpi()},
            {"allow_source_files", s.allow_source_files()}, {"overwrite", s.overwrite()},
            {"scope", s.scope().empty() ? std::string("distinct") : s.scope()}};
        MediaDedup::UserSettingsOps::ensureTable(*db());
        if (!MediaDedup::UserSettingsOps::upsert(*db(), kExportSettingsKey, j.dump()))
            return grpc::Status(grpc::StatusCode::INTERNAL, "the export settings could not be saved");
        fillExportSettings(request->default_folder(), reply);
        return grpc::Status::OK;
    }

    // The stored settings, or the defaults: everything off or "the
    // default" except allow_quality_and_dpi, which is on.
    void fillExportSettings(const std::string& default_folder, vurio::dedup::ExportSettingsResponse* reply) {
        auto* s = reply->mutable_settings();
        s->set_allow_quality_and_dpi(true);
        s->set_scope("distinct");
        std::string stored;
        MediaDedup::UserSettingsOps::ensureTable(*db());
        if (MediaDedup::UserSettingsOps::get(*db(), kExportSettingsKey, stored) && !stored.empty()) {
            const nlohmann::json j = nlohmann::json::parse(stored, nullptr, false);
            if (j.is_object()) {
                reply->set_stored(true);
                s->set_folder(j.value("folder", std::string()));
                s->set_format(j.value("format", std::string()));
                s->set_quality(j.value("quality", 0));
                s->set_limit_long_side(j.value("limit_long_side", false));
                s->set_max_side(j.value("max_side", 0));
                s->set_denoise(j.value("denoise", 0.0));
                s->set_upscale(j.value("upscale", false));
                s->set_dpi(j.value("dpi", 0));
                s->set_original(j.value("original", false));
                s->set_allow_quality_and_dpi(j.value("allow_quality_and_dpi", true));
                s->set_allow_source_files(j.value("allow_source_files", false));
                s->set_overwrite(j.value("overwrite", false));
                s->set_scope(j.value("scope", std::string("distinct")));
            }
        }
        reply->set_watched_location(watchedLocation(s->folder().empty() ? default_folder : s->folder()));
    }

    // The media location `folder` is, or is inside; "" when none.
    std::string watchedLocation(const std::string& folder) {
        if (folder.empty())
            return "";
        namespace fs = std::filesystem;
        std::error_code ec;
        // No trailing separator: "/a/b/" and "/a/b" are one folder.
        const auto clean = [&ec](const std::string& p) {
            fs::path c = fs::weakly_canonical(p, ec);
            return c.has_filename() || c == c.root_path() ? c : c.parent_path();
        };
        const fs::path target = clean(folder);
        if (ec)
            return "";
        for (const auto& kv : MediaDedup::UserSettingsOps::list(*db())) {
            if (kv.first.rfind("mediaLocation:", 0) != 0 || kv.second.empty())
                continue;
            const fs::path root = clean(kv.second);
            if (ec)
                continue;
            const auto mismatch = std::mismatch(root.begin(), root.end(), target.begin(), target.end());
            if (mismatch.first == root.end())
                return kv.second;
        }
        return "";
    }

    // `<stem>-<recipe>` when the photo's current state came from a recipe
    // (the latest "Apply recipe"/"Add recipe" step at or before the current
    // history index), `<stem>-edit` otherwise.
    static std::string defaultExportSuffix(const std::string& file_path) {
        auto row = MediaDedup::Adjustments::AdjustmentStore::instance().rowFor(file_path);
        if (!row || row->history.empty()) return "edit";
        MediaDedup::Adjustments::AdjustmentDocument doc;
        try {
            nlohmann::json h = nlohmann::json::parse(row->history);
            if (h.is_object()) doc.history = h;
        } catch (...) { return "edit"; }
        auto steps = doc.historySteps();
        int index = doc.historyIndex();
        if (index < 0 || index >= static_cast<int>(steps.size())) index = static_cast<int>(steps.size()) - 1;
        for (int i = index; i >= 0; --i) {
            const std::string& label = steps[static_cast<size_t>(i)].first;
            for (const char* prefix : {"Apply recipe ", "Add recipe "}) {
                const size_t n = std::strlen(prefix);
                if (label.compare(0, n, prefix) == 0 && label.size() > n) return label.substr(n);
            }
        }
        return "edit";
    }

    static void fillDescriptor(const MediaDedup::Adjustments::ToolDescriptor& d, vurio::dedup::ToolDescriptor* t) {
        using MediaDedup::Adjustments::ParamSpec;
        {
            t->set_id(d.id);
            t->set_label(d.label);
            t->set_version(d.version);
            t->set_category(MediaDedup::Adjustments::categoryName(d.category));
            t->set_icon(d.icon);
            t->set_lane_allowed(d.lane_allowed);
            t->set_resolution_dependent(d.resolution_dependent);
            t->set_summary(d.summary);
            t->set_active_at_defaults(d.active_at_defaults);
            t->set_pick_hint(d.pick_hint);
            const bool is_mask = d.category == MediaDedup::Adjustments::ToolCategory::Mask;
            namespace Help = MediaDedup::Adjustments::ToolHelp;
            t->set_description(is_mask ? Help::mask(d.id) : Help::tool(d.id));
            t->set_pick_drag(d.pick_drag);
            for (const auto& p : d.params) {
                auto* ps = t->add_params();
                ps->set_id(p.id);
                ps->set_label(p.label);
                ps->set_kind(ParamSpec::kindName(p.kind));
                ps->set_min(p.min);
                ps->set_max(p.max);
                ps->set_step(p.step);
                ps->set_default_value(p.def);
                ps->set_default_option(p.default_option);
                for (const auto& o : p.options) ps->add_options(o);
                ps->set_default_json(p.default_json);
                ps->set_group(p.group);
                for (const auto& preset : p.presets) {
                    auto* pp = ps->add_presets();
                    pp->set_option(preset.first);
                    for (const auto& v : preset.second) (*pp->mutable_values())[v.first] = v.second;
                }
                ps->set_custom_option(p.custom_option);
                for (const auto& c : p.track_colors) ps->add_track_colors(c);
                ps->set_description(is_mask ? Help::maskParam(d.id, p.id) : Help::param(d.id, p.id));
            }
        }
    }

    grpc::Status GetAdjustments(grpc::ServerContext*, const vurio::dedup::AdjustmentsFileRequest* request,
                                vurio::dedup::AdjustmentDocumentResponse* reply) override {
        auto& store = MediaDedup::Adjustments::AdjustmentStore::instance();
        auto row = store.rowFor(request->file_path());
        if (!row) {
            reply->set_has_adjustments(false);
            return grpc::Status::OK;
        }
        reply->set_has_adjustments(true);
        reply->set_document_json(row->document);
        reply->set_render_revision(row->render_revision);
        reply->set_sidecar_spooled(row->sidecar_mtime == 0);
        reply->set_sidecar_path(row->sidecar_path);
        // Geometry needs the base dims; a direct row read is fine on this
        // one-per-selection call.
        MediaDedup::DisplayDims dims;
        if (auto scanned = MediaDedup::ScannedFilesOps::getByPath(*db(), request->file_path());
            scanned && scanned->exif_resolution) {
            auto base = MediaDedup::displayDimensionsFromExifResolution(*scanned->exif_resolution);
            dims = store.displayDimsFor(request->file_path(), base.width, base.height);
        }
        reply->set_display_width(dims.width);
        reply->set_display_height(dims.height);
        fillHistory(row->history, reply);
        return grpc::Status::OK;
    }

    grpc::Status SetAdjustments(grpc::ServerContext* context, const vurio::dedup::SetAdjustmentsRequest* request,
                                vurio::dedup::SetAdjustmentsResponse* reply) override {
        using Outcome = MediaDedup::Adjustments::AdjustmentStore::Outcome;
        MediaDedup::Audit::ActorScope who(actorOf(context));
        auto result = MediaDedup::Adjustments::AdjustmentStore::instance().setDocument(
            request->file_path(), request->document_json(), request->step_label());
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
        fillSnapshots(result.snapshots, reply->mutable_snapshots());
        return statusOf(result);
    }

    // CHAIN-5 (docs §9.3): backends, models and the mask cache.
    static void fillMaskStatus(vurio::dedup::MaskStatusResponse* reply) {
        auto& service = MediaDedup::Adjustments::MaskService::instance();
        for (const auto& s : service.status()) {
            auto* m = reply->add_sources();
            m->set_id(s.id);
            m->set_backend(s.backend);
            m->set_model_path(s.model_path);
            m->set_available(s.available);
            m->set_model_present(s.model_present);
            m->set_loaded(s.loaded);
            m->set_note(s.note);
        }
        auto stats = service.cacheStats();
        reply->set_cache_bytes(static_cast<int64_t>(stats.bytes));
        reply->set_cache_files(static_cast<int>(stats.files));
        reply->set_pending(static_cast<int>(stats.pending));
        reply->set_enabled(service.enabled());
    }

    grpc::Status MaskStatus(grpc::ServerContext*, const vurio::dedup::Empty*,
                            vurio::dedup::MaskStatusResponse* reply) override {
        fillMaskStatus(reply);
        return grpc::Status::OK;
    }

    grpc::Status LensProfile(grpc::ServerContext*, const vurio::dedup::LensProfileRequest* request,
                             vurio::dedup::LensProfileResponse* reply) override {
        using namespace MediaDedup::Adjustments;
        LensQuery query;
        if (!AdjustmentStore::instance().lensQueryFor(request->file_path(), query))
            return grpc::Status(grpc::StatusCode::NOT_FOUND, "the file is not in the library: " + request->file_path());
        const LensMatch match = LensProfiles::instance().match(query, request->lens());
        reply->set_found(match.found);
        reply->set_message(match.message);
        reply->set_camera(match.camera);
        reply->set_lens(match.lens);
        reply->set_focal_length(query.focal);
        reply->set_aperture(query.aperture);
        reply->set_distortion(match.distortion);
        reply->set_colour_fringes(match.colour);
        reply->set_vignetting(match.vignetting);
        for (const std::string& name : match.candidates)
            reply->add_candidates(name);
        if (match.found) {
            nlohmann::json params = match.params;
            std::string label = match.lens;
            if (query.focal > 0) {
                char at[64];
                if (query.aperture > 0)
                    std::snprintf(at, sizeof(at), " · %g mm f/%g", std::round(query.focal * 10) / 10, std::round(query.aperture * 10) / 10);
                else
                    std::snprintf(at, sizeof(at), " · %g mm", std::round(query.focal * 10) / 10);
                label += at;
            }
            params["profile"] = label;
            if (const auto* tool = dynamic_cast<const LensTool*>(ToolRegistry::instance().find(LensTool::kId)))
                params = tool->withinLimits(params);
            reply->set_params_json(params.dump());
        }
        return grpc::Status::OK;
    }

    grpc::Status ClearMaskCache(grpc::ServerContext*, const vurio::dedup::Empty*,
                                vurio::dedup::MaskStatusResponse* reply) override {
        MediaDedup::Adjustments::MaskService::instance().clearCache();
        MediaDedup::Adjustments::PreviewSessionManager::instance().reset();
        fillMaskStatus(reply);
        return grpc::Status::OK;
    }

    grpc::Status StepHistory(grpc::ServerContext* context, const vurio::dedup::StepHistoryRequest* request,
                             vurio::dedup::AdjustmentDocumentResponse* reply) override {
        MediaDedup::Audit::ActorScope who(actorOf(context));
        auto result = MediaDedup::Adjustments::AdjustmentStore::instance().stepHistory(
            request->file_path(), request->delta(), request->use_index(), request->index());
        return fillCommit(result, reply);
    }

    // CHAIN-7e
    grpc::Status SnapshotHistory(grpc::ServerContext* context, const vurio::dedup::SnapshotRequest* request,
                                 vurio::dedup::AdjustmentDocumentResponse* reply) override {
        MediaDedup::Audit::ActorScope who(actorOf(context));
        auto result = MediaDedup::Adjustments::AdjustmentStore::instance().snapshotHistory(
            request->file_path(), request->action(), request->name(), request->snapshot_id());
        return fillCommit(result, reply);
    }

    static grpc::Status fillCommit(const MediaDedup::Adjustments::AdjustmentStore::CommitResult& result,
                                   vurio::dedup::AdjustmentDocumentResponse* reply) {
        using Outcome = MediaDedup::Adjustments::AdjustmentStore::Outcome;
        if (result.outcome != Outcome::Ok) return statusOf(result);
        reply->set_has_adjustments(!result.document_json.empty());
        reply->set_document_json(result.document_json);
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
        fillSnapshots(result.snapshots, reply->mutable_snapshots());
        return grpc::Status::OK;
    }

    grpc::Status GetEditsRoot(grpc::ServerContext*, const vurio::dedup::EditsRootRequest* request,
                              vurio::dedup::EditsRootResponse* reply) override {
        auto& store = MediaDedup::Adjustments::AdjustmentStore::instance();
        auto layout = store.layoutFor(request->location_path());
        reply->set_edits_root(layout.editsRoot());
        reply->set_is_default(layout.isDefaultRoot());
        auto summary = store.summarize(request->location_path());
        reply->set_sidecar_count(summary.sidecars);
        reply->set_spooled_count(summary.spooled);
        return grpc::Status::OK;
    }

    grpc::Status SetEditsRoot(grpc::ServerContext* context, const vurio::dedup::SetEditsRootRequest* request,
                              vurio::dedup::SetEditsRootResponse* reply) override {
        auto result = MediaDedup::Adjustments::AdjustmentStore::instance().setEditsRoot(
            request->location_path(), request->edits_root());
        if (result.ok && db()) {
            MediaDedup::Audit::ActorScope who(actorOf(context));
            MediaDedup::AuditOps::record(
                *db(), MediaDedup::Audit::kEditsRoot, request->location_path(),
                nlohmann::json{{"to", request->edits_root()}, {"moved", result.moved}, {"failed", result.failed}}.dump());
        }
        reply->set_success(result.ok);
        reply->set_error_message(result.error);
        reply->set_moved(result.moved);
        reply->set_failed(result.failed);
        reply->set_conflicting_location(result.conflicting_location);
        if (!result.ok && !result.conflicting_location.empty())
            return grpc::Status(grpc::StatusCode::ALREADY_EXISTS, result.error);
        return grpc::Status::OK;
    }

private:
    static std::shared_ptr<MediaDedup::DatabaseManager> db() { return MediaDedup::Adjustments::AdjustmentStore::instance().database(); }

    static grpc::Status statusOf(const MediaDedup::Adjustments::AdjustmentStore::CommitResult& result) {
        using Outcome = MediaDedup::Adjustments::AdjustmentStore::Outcome;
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

    // CHAIN-7e: the snapshot list (without the chains) on any reply.
    static void fillSnapshots(const std::vector<MediaDedup::Adjustments::AdjustmentDocument::Snapshot>& snaps,
                              google::protobuf::RepeatedPtrField<vurio::dedup::HistorySnapshot>* out) {
        for (const auto& s : snaps) {
            auto* p = out->Add();
            p->set_id(s.id);
            p->set_name(s.name);
            p->set_at(s.at);
            p->set_node_count(s.node_count);
        }
    }

    // The row's history column → the reply's index and step list.
    static void fillHistory(const std::string& history_json, vurio::dedup::AdjustmentDocumentResponse* reply) {
        if (history_json.empty()) { reply->set_history_index(-1); return; }
        MediaDedup::Adjustments::AdjustmentDocument doc;
        try {
            nlohmann::json h = nlohmann::json::parse(history_json);
            if (h.is_object()) doc.history = h;
        } catch (...) {}
        reply->set_history_index(doc.historyIndex());
        fillSnapshots(doc.snapshots(), reply->mutable_snapshots());
        for (const auto& step : doc.historySteps()) {
            auto* s = reply->add_history_steps();
            s->set_label(step.first);
            s->set_at(step.second);
        }
    }
};

} // namespace Core
} // namespace MediaDedup
