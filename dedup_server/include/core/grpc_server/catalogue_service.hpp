#pragma once

// CAT-2 (docs/todo_catalogue.md §4): the gRPC face of the catalogue
// manager. Marshalling only; outcomes travel in `success` (AR-7 action tier).

#include "core/grpc_server/grpc_service_common.hpp"
#include "adjustments/adjustment_store.hpp"
#include "catalogue/catalogue_manager.hpp"
#include "catalogue/importer.hpp"
#include "database/user_settings_ops.hpp"
#include "filesmanager/files_service.hpp"
#include "media_processors/image/backends/exif_reader.hpp"
#include "media_processors/media_processor.hpp"
#include "core/process_restart.hpp"
#include <chrono>
#include <thread>

namespace MediaDedup {
namespace Core {

class CatalogueServiceImpl final : public vurio::dedup::CatalogueService::Service {
    using Manager = MediaDedup::Catalogue::Manager;
    using ActionResult = MediaDedup::Catalogue::ActionResult;

    static void fill(const MediaDedup::CatalogueRow& row, bool current, bool available, vurio::dedup::Catalogue* out) {
        out->set_id(row.id);
        out->set_name(row.name);
        out->set_path(row.path);
        out->set_created_at(row.created_at);
        out->set_last_opened_at(row.last_opened_at);
        out->set_current(current);
        out->set_available(available);
        out->set_is_default(!row.id.empty() && row.id == Manager::instance().defaultId());
    }

    // The answer first, then the restart: the client has to hear
    // `restarting` before the stream it is listening on goes away.
    static grpc::Status finish(const ActionResult& r, vurio::dedup::CatalogueActionResponse* reply) {
        reply->set_success(r.ok);
        reply->set_error_message(r.error);
        if (!r.catalogue.id.empty())
            fill(r.catalogue, false, r.ok, reply->mutable_catalogue());
        reply->set_restarting(r.ok && r.restart);
        reply->set_kept_folder(r.kept_folder);
        reply->set_kept_files(r.kept_files);
        if (r.ok && r.restart) {
            ProcessRestart::arm();
            std::thread([] {
                std::this_thread::sleep_for(std::chrono::milliseconds(400));
                ProcessRestart::request();
            }).detach();
        }
        return grpc::Status::OK;
    }

    std::shared_ptr<MediaDedup::FilesService> files_;
    std::shared_ptr<MediaDedup::MediaProcessor> media_processor_;

    static bool sameFolder(const std::string& a, const std::string& b) {
        std::error_code ec;
        return std::filesystem::weakly_canonical(a, ec) == std::filesystem::weakly_canonical(b, ec);
    }

    bool isLocation(const std::string& folder) const {
        for (const auto& kv : files_->listMediaLocations())
            if (sameFolder(kv.second, folder))
                return true;
        return false;
    }

    // The linked photos' location exists from the first link on. Their
    // edit files sit beside the links, inside the catalogue.
    void ensureLinkedLocation(const MediaDedup::Catalogue::Paths& paths) {
        if (!isLocation(paths.linked().string()))
            files_->registerMediaLocation(paths.linked().string());
    }

    // A catalogue that was moved or renamed took its imported and linked
    // photos along: their locations are re-pointed to where they are now.
    void followMovedCatalogue(MediaDedup::DatabaseManager& db, const MediaDedup::Catalogue::Paths& paths) {
        std::string was;
        if (!MediaDedup::UserSettingsOps::get(db, Manager::kPreviousRootKey, was) || was.empty())
            return;
        const std::string from = was + "/", to = paths.root.string() + "/";
        for (const auto& kv : files_->listMediaLocations()) {
            const std::string& old_path = kv.second;
            if (old_path.compare(0, from.size(), from) != 0)
                continue;
            const std::string new_path = to + old_path.substr(from.size());
            auto result = files_->changeMediaLocationPath(old_path, new_path);
            Poco::Logger::get("Catalogue").information(
                "Location %s now at %s: %s", old_path, new_path,
                result.success ? std::to_string(result.files_updated) + " files follow" : result.error_message);
        }
        MediaDedup::UserSettingsOps::remove(db, Manager::kPreviousRootKey);
    }

public:
    CatalogueServiceImpl() = default;

    // CAT-4. The folder imports go to is a location from the start.
    void setFiles(std::shared_ptr<MediaDedup::FilesService> files,
                  std::shared_ptr<MediaDedup::MediaProcessor> media_processor,
                  std::shared_ptr<MediaDedup::DatabaseManager> db) {
        files_ = std::move(files);
        media_processor_ = std::move(media_processor);
        if (!files_ || !Manager::instance().status().open)
            return;
        if (db)
            followMovedCatalogue(*db, Manager::instance().paths());
        const auto imports = Manager::instance().paths().imports().string();
        if (!isLocation(imports))
            files_->registerMediaLocation(imports);
    }

    // The catalogue's own locations cannot be taken out of it.
    static bool isBuiltInLocation(const std::string& folder) {
        if (!Manager::instance().status().open)
            return false;
        const auto paths = Manager::instance().paths();
        return sameFolder(folder, paths.imports().string()) || sameFolder(folder, paths.linked().string());
    }

    grpc::Status AddToCatalogue(grpc::ServerContext* context, const vurio::dedup::AddToCatalogueRequest* request,
                                vurio::dedup::AddToCatalogueResponse* reply) override {
        namespace Cat = MediaDedup::Catalogue;
        if (!Manager::instance().status().open || !files_ || !media_processor_) {
            reply->set_success(false);
            reply->set_error_message("No catalogue is open.");
            return grpc::Status::OK;
        }
        const Cat::Paths paths = Manager::instance().paths();
        Cat::AddOptions options;
        options.extensions = media_processor_->getAllSupportedMediaExtensions();
        options.capture_day = [](const std::string& file) {
            auto info = MediaDedup::ExifReader::read(file);
            return info ? Cat::Importer::dayFromExif(info->datetime) : std::string();
        };
        const std::vector<std::string> dropped(request->paths().begin(), request->paths().end());
        MediaDedup::Audit::ActorScope who(actorOf(context));
        Cat::AddResult r;
        int folders = 0;
        if (request->link()) {
            r = Cat::Importer::link(paths, dropped, options);
            for (const auto& folder : r.folders) {
                if (isLocation(folder))
                    ++r.already;
                else if (files_->registerMediaLocation(folder))
                    ++folders;
                else
                    r.failed.push_back(folder + ": could not be added as a location");
            }
            if (r.linked > 0) {
                ensureLinkedLocation(paths);
                files_->registerMediaLocation(paths.linked().string()); // scan it now
            }
        } else {
            r = Cat::Importer::import(paths, dropped, options);
            if (r.imported > 0)
                files_->registerMediaLocation(paths.imports().string()); // scan it now
            reply->set_destination(paths.imports().string());
        }
        reply->set_success(true);
        reply->set_imported(r.imported);
        reply->set_linked(r.linked);
        reply->set_folders_linked(folders);
        reply->set_already_present(r.already);
        for (const auto& s : r.skipped) reply->add_skipped(s);
        for (const auto& s : r.failed) reply->add_failed(s);
        // AUDIT-1: one row for the drop, in the catalogue's own trail; what
        // was dropped is in the detail (a long drop is cut short there).
        if (auto db = MediaDedup::Adjustments::AdjustmentStore::instance().database();
            db && (r.imported > 0 || r.linked > 0 || folders > 0)) {
            nlohmann::json detail = {{"how", request->link() ? "link" : "import"}, {"imported", r.imported},
                                     {"linked", r.linked}, {"folders", folders}, {"already", r.already},
                                     {"skipped", r.skipped.size()}, {"failed", r.failed.size()},
                                     {"dropped", dropped.size()}};
            nlohmann::json first = nlohmann::json::array();
            for (size_t i = 0; i < dropped.size() && i < 20; ++i) first.push_back(dropped[i]);
            detail["paths"] = first;
            MediaDedup::AuditOps::record(*db, MediaDedup::Audit::kAdd,
                                         request->link() ? paths.linked().string() : paths.imports().string(), detail.dump());
        }
        Poco::Logger::get("Catalogue").information(
            "Drop (%s): %d imported, %d linked, %d folders, %d already there, %d skipped, %d failed",
            std::string(request->link() ? "link" : "import"), r.imported, r.linked, folders, r.already,
            static_cast<int>(r.skipped.size()), static_cast<int>(r.failed.size()));
        return grpc::Status::OK;
    }

    grpc::Status ListCatalogues(grpc::ServerContext*, const vurio::dedup::Empty*,
                                vurio::dedup::CatalogueList* reply) override {
        for (const auto& l : Manager::instance().list())
            fill(l.row, l.current, l.available, reply->add_catalogues());
        reply->set_default_parent(MediaDedup::Catalogue::AppHome::defaultCataloguesParent().string());
        return grpc::Status::OK;
    }

    grpc::Status GetCurrentCatalogue(grpc::ServerContext*, const vurio::dedup::Empty*,
                                     vurio::dedup::CurrentCatalogue* reply) override {
        auto st = Manager::instance().status();
        reply->set_open(st.open);
        reply->set_problem(st.open ? "" : MediaDedup::Catalogue::toString(st.problem));
        reply->set_detail(st.detail);
        reply->set_notice(st.notice);
        fill(st.catalogue, st.open, st.open, reply->mutable_catalogue());
        return grpc::Status::OK;
    }

    grpc::Status CreateCatalogue(grpc::ServerContext* context, const vurio::dedup::CreateCatalogueRequest* request,
                                 vurio::dedup::CatalogueActionResponse* reply) override {
        MediaDedup::Audit::ActorScope who(actorOf(context));
        auto made = Manager::instance().create(request->name(), request->parent());
        ActionResult r;
        r.ok = made.ok;
        r.error = made.error;
        r.catalogue = made.catalogue;
        return finish(r, reply);
    }

    grpc::Status OpenCatalogue(grpc::ServerContext* context, const vurio::dedup::CatalogueIdRequest* request,
                               vurio::dedup::CatalogueActionResponse* reply) override {
        MediaDedup::Audit::ActorScope who(actorOf(context));
        return finish(Manager::instance().select(request->id()), reply);
    }

    grpc::Status SetDefaultCatalogue(grpc::ServerContext* context, const vurio::dedup::CatalogueIdRequest* request,
                                     vurio::dedup::CatalogueActionResponse* reply) override {
        MediaDedup::Audit::ActorScope who(actorOf(context));
        return finish(Manager::instance().setDefault(request->id()), reply);
    }

    grpc::Status RenameCatalogue(grpc::ServerContext* context, const vurio::dedup::RenameCatalogueRequest* request,
                                 vurio::dedup::CatalogueActionResponse* reply) override {
        MediaDedup::Audit::ActorScope who(actorOf(context));
        return finish(Manager::instance().rename(request->id(), request->name()), reply);
    }

    grpc::Status MoveCatalogue(grpc::ServerContext* context, const vurio::dedup::MoveCatalogueRequest* request,
                               vurio::dedup::CatalogueActionResponse* reply) override {
        MediaDedup::Audit::ActorScope who(actorOf(context));
        return finish(Manager::instance().move(request->id(), request->parent()), reply);
    }

    grpc::Status DeleteCatalogue(grpc::ServerContext* context, const vurio::dedup::CatalogueIdRequest* request,
                                 vurio::dedup::CatalogueActionResponse* reply) override {
        MediaDedup::Audit::ActorScope who(actorOf(context));
        return finish(Manager::instance().remove(request->id()), reply);
    }

    grpc::Status LocateCatalogue(grpc::ServerContext* context, const vurio::dedup::LocateCatalogueRequest* request,
                                 vurio::dedup::CatalogueActionResponse* reply) override {
        MediaDedup::Audit::ActorScope who(actorOf(context));
        return finish(Manager::instance().locate(request->id(), request->folder()), reply);
    }
};

} // namespace Core
} // namespace MediaDedup
