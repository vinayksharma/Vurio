#pragma once

// AR-5: media locations + day/timeline service.
// Moved verbatim out of the former grpc_server_core.cpp god file so the class
// is constructible from tests (which previously documented being unable to
// instantiate the TU-private impls).

#include "database/faces_ops.hpp"
#include "adjustments/adjustment_store.hpp"
#include "core/grpc_server/catalogue_service.hpp"
#include "core/grpc_server/grpc_service_common.hpp"
// repairProgress() is called inline below, so the full type is needed.
#include "orchestration/duplicate_finder.hpp"

namespace MediaDedup {
namespace Core {

class MediaLocationsServiceImpl final : public vurio::dedup::MediaLocationsService::Service {
    std::shared_ptr<FilesService> files_;
    std::shared_ptr<ThreadPoolManager> tpm_;
    std::shared_ptr<DatabaseManager> db_owner_; // CC-5
    DatabaseManager* db_;
    std::shared_ptr<MediaDedup::Orchestration::SchedulerService> scheduler_;
    // Read only for repairProgress() — in-memory atomics, no DB work on
    // the 2 s status poll. Optional: null in tests and if the finder is disabled.
    std::shared_ptr<MediaDedup::Orchestration::DuplicateFinder> duplicate_finder_;
    bool face_scan_enabled_ = false;

    bool locationIsRegistered(const std::string& folder) const {
        std::error_code ec;
        const auto target = std::filesystem::weakly_canonical(folder, ec);
        for (const auto& kv : files_->listMediaLocations())
            if (std::filesystem::weakly_canonical(kv.second, ec) == target)
                return true;
        return false;
    }
public:
    explicit MediaLocationsServiceImpl(std::shared_ptr<FilesService> f, std::shared_ptr<ThreadPoolManager> tpm, DatabaseManager* db, std::shared_ptr<MediaDedup::Orchestration::SchedulerService> scheduler,
                                       std::shared_ptr<MediaDedup::Orchestration::DuplicateFinder> duplicate_finder = nullptr,
                                       bool face_scan_enabled = false)
        : files_(std::move(f)), tpm_(std::move(tpm)), db_(db), scheduler_(std::move(scheduler)),
          duplicate_finder_(std::move(duplicate_finder)), face_scan_enabled_(face_scan_enabled) {}

    grpc::Status GetStatus(grpc::ServerContext* context, const vurio::dedup::GetStatusRequest* request,
                           vurio::dedup::GetStatusResponse* reply) override {
        auto locations = files_->listMediaLocations();
        for (const auto& pair : locations) {
            reply->add_registered_dirs(pair.second);
            // ADJ-1: the explicit edits folder, "" when the location's own.
            reply->add_edits_roots(MediaDedup::Adjustments::AdjustmentStore::instance().explicitEditsRoot(pair.second));
        }
        
        if (db_) {
            // DB-7: one aggregated query + one lease for all five
            // scanned_files counts (this poll runs every 2 s). DISC-1: the
            // discovery fraction comes from the per-file flag, so no checkpoint
            // read is needed here any more.
            MediaDedup::ScannedFilesOps::ScanStatusCounts counts;
            MediaDedup::ScannedFilesOps::getStatusCounts(*db_, counts);
            reply->set_scanned_files_count(counts.total);
            reply->set_processed_files_count(counts.processed);
            reply->set_error_files_count(counts.errors);
            reply->set_duplicate_finding_total(counts.processed_success);
            reply->set_duplicate_finding_completed(counts.processed_up_to);

            auto stats = MediaDedup::DuplicateGroupsOps::getStats(*db_, "EMBEDDING");
            reply->set_duplicate_groups_count(stats.total_groups);
            reply->set_duplicate_files_count(stats.total_duplicates);
            
            auto user_settings = MediaDedup::UserSettingsOps::list(*db_);
            for (const auto& kv : user_settings) {
                if (kv.first.rfind("ejectionPath:", 0) == 0 ||
                    kv.first.rfind("ejectionPathErrored:", 0) == 0 ||
                    kv.first.rfind("ejectionPathIgnored:", 0) == 0) {
                    reply->add_ejected_dirs(kv.second);
                }
            }
        }
        if (tpm_) {
            auto tpm_status = tpm_->getStatus();
            reply->set_thread_count(tpm_status.runningTotal);
            reply->set_max_threads(tpm_status.effectiveMax);
        }
        if (scheduler_) {
            reply->set_is_paused(scheduler_->isPaused());
        }
        if (duplicate_finder_) {
            auto repair = duplicate_finder_->repairProgress();
            reply->set_repair_total(repair.total);
            reply->set_repair_completed(repair.completed);
        }
        // FACE-1: sweep progress for the status bar's thin overlay. Only
        // reported while the feature is on — a disabled sweep must not
        // render as a permanently stuck indicator.
        if (face_scan_enabled_ && db_) {
            int face_total = 0, face_done = 0;
            if (MediaDedup::FacesOps::scanProgress(*db_, face_total, face_done)) {
                reply->set_face_scan_total(face_total);
                reply->set_face_scan_completed(face_done);
            }
        }

        return grpc::Status::OK;
    }

    grpc::Status RegisterLocation(grpc::ServerContext* context, const vurio::dedup::RegisterLocationRequest* request,
                                  vurio::dedup::RegisterLocationResponse* reply) override {
        auto& store = MediaDedup::Adjustments::AdjustmentStore::instance();
        // ADJ-1: refuse up front rather than register and then fail the
        // edits folder — the user asked for both or neither.
        if (!request->edits_root().empty() && store.isInitialized()) {
            std::string conflict = store.editsRootConflict(request->path(), request->edits_root());
            if (!conflict.empty()) {
                reply->set_success(false);
                reply->set_error_message("The edits folder is already used by the location " + conflict + ".");
                return grpc::Status::OK;
            }
        }
        MediaDedup::Audit::ActorScope who(actorOf(context));
        const bool known = locationIsRegistered(request->path());
        bool success = files_->registerMediaLocation(request->path());
        reply->set_success(success);
        if (!success) {
            reply->set_error_message("Failed to register location.");
            return grpc::Status::OK;
        }
        // AUDIT-1: registering a location that is there already only scans it again.
        if (!known && db_)
            MediaDedup::AuditOps::record(*db_, MediaDedup::Audit::kLocationAdd, request->path(),
                                         nlohmann::json{{"edits_root", request->edits_root()}}.dump());
        if (!request->edits_root().empty() && store.isInitialized()) {
            auto result = store.setEditsRoot(request->path(), request->edits_root());
            if (!result.ok) {
                // Registered, but the folder could not be applied: say so.
                reply->set_error_message("Registered; edits folder not applied: " + result.error);
            }
        }
        return grpc::Status::OK;
    }

    grpc::Status DeregisterLocation(grpc::ServerContext* context, const vurio::dedup::DeregisterLocationRequest* request,
                                    vurio::dedup::DeregisterLocationResponse* reply) override {
        // CAT-4: imported and linked photos are the catalogue's own.
        if (CatalogueServiceImpl::isBuiltInLocation(request->path())) {
            reply->set_success(false);
            reply->set_error_message("This location belongs to the catalogue and cannot be removed.");
            return grpc::Status::OK;
        }
        if (tpm_) {
            Poco::Logger::get("DedupServiceImpl").information("Clearing thread pool queues prior to deregistering a path.");
            tpm_->clearQueues();
        }
        // ADJ-1: the user's keep/delete choice for the sidecar files, applied
        // while the location's rows (and so its sidecar paths) still exist.
        auto& store = MediaDedup::Adjustments::AdjustmentStore::instance();
        if (store.isInitialized()) {
            int deleted = store.forgetLocation(request->path(), request->delete_adjustment_files());
            reply->set_adjustment_files_deleted(deleted);
        }
        bool success = files_->deregisterMediaLocation(request->path());
        reply->set_success(success);
        if (!success) {
            reply->set_error_message("Failed to deregister location.");
        } else if (db_) {
            // AUDIT-1: the photographs stay on disk; the catalogue forgets them.
            MediaDedup::Audit::ActorScope who(actorOf(context));
            MediaDedup::AuditOps::record(
                *db_, MediaDedup::Audit::kLocationRemove, request->path(),
                nlohmann::json{{"edit_files_deleted", reply->adjustment_files_deleted()},
                               {"delete_edit_files", request->delete_adjustment_files()}}.dump());
        }
        return grpc::Status::OK;
    }

    grpc::Status ChangePath(grpc::ServerContext* context, const vurio::dedup::ChangePathRequest* request,
                            vurio::dedup::ChangePathResponse* reply) override {
        auto result = files_->changeMediaLocationPath(request->old_path(), request->new_path());
        reply->set_success(result.success);
        reply->set_error_message(result.error_message);
        reply->set_files_updated(result.files_updated);
        if (result.success && db_) {
            MediaDedup::Audit::ActorScope who(actorOf(context));
            MediaDedup::AuditOps::record(*db_, MediaDedup::Audit::kLocationMove, request->old_path(),
                                         nlohmann::json{{"to", request->new_path()}, {"files", result.files_updated}}.dump());
        }
        return grpc::Status::OK;
    }

    grpc::Status LocateMissingFile(grpc::ServerContext* context, const vurio::dedup::LocateMissingFileRequest* request,
                                   vurio::dedup::LocateMissingFileResponse* reply) override {
        auto result = files_->locateMissingFile(request->member_path(), request->located_path());
        reply->set_success(result.success);
        reply->set_error_message(result.error_message);
        reply->set_files_updated(result.files_updated);
        reply->set_old_path(result.old_path);
        reply->set_new_path(result.new_path);
        if (result.success && db_) {
            MediaDedup::Audit::ActorScope who(actorOf(context));
            MediaDedup::AuditOps::record(
                *db_, MediaDedup::Audit::kFileRelink, request->member_path(),
                nlohmann::json{{"to", request->located_path()}, {"location", result.old_path},
                               {"location_to", result.new_path}, {"files", result.files_updated}}.dump());
        }
        return grpc::Status::OK;
    }
};

} // namespace Core
} // namespace MediaDedup
