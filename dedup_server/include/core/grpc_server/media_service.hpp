#pragma once

// AR-5: thumbnail / preview / full-resolution media service.
// Moved verbatim out of the former grpc_server_core.cpp god file so the class
// is constructible from tests (which previously documented being unable to
// instantiate the TU-private impls).

#include "core/grpc_server/grpc_service_common.hpp"
#include "core/grpc_server/full_res_cache_registry.hpp"
#include "adjustments/adjustment_store.hpp"
#include "utils/subprocess_runner.hpp"

namespace MediaDedup {
namespace Core {

class MediaServiceImpl final : public vurio::dedup::MediaService::Service {
    std::shared_ptr<UnifiedObservableConfigManager> config_;
    std::shared_ptr<DatabaseManager> db_owner_; // CC-5
    DatabaseManager* db_;
    std::shared_ptr<DiskCache> thumbnail_cache_;
    std::shared_ptr<DiskCache> transcoding_cache_;
    std::shared_ptr<ThreadPoolManager> tpm_;

public:
    // CC-5: owns a real share of the DB so the fire-and-forget generation
    // lambdas below can capture genuine ownership instead of laundering a
    // raw pointer through a no-op-deleter shared_ptr.
    MediaServiceImpl(std::shared_ptr<UnifiedObservableConfigManager> config,
                     std::shared_ptr<DatabaseManager> db,
                     std::shared_ptr<DiskCache> thumb_cache, 
                     std::shared_ptr<DiskCache> trans_cache, 
                     std::shared_ptr<ThreadPoolManager> tpm)
        : config_(config), db_owner_(std::move(db)), db_(db_owner_.get()), thumbnail_cache_(thumb_cache), transcoding_cache_(trans_cache), tpm_(tpm) {}

    // mtime of the source file, or 0 when unreadable (e.g. its volume is
    // disconnected — cached assets are still served in that case).
    static int64_t sourceModifiedTime(const std::string& path) {
        try {
            auto ftime = std::filesystem::last_write_time(path);
            auto sctp = std::chrono::time_point_cast<std::chrono::system_clock::duration>(
                ftime - std::filesystem::file_time_type::clock::now() + std::chrono::system_clock::now());
            return std::chrono::system_clock::to_time_t(sctp);
        } catch (...) {
            return 0;
        }
    }

    // Threshold-crossing bookkeeping shared by the thumbnail and preview
    // generation lambdas: count the failure, persist one processing_errors row
    // the moment the file becomes negative-cached, and push the failure event.
    static void recordGenerationFailure(DatabaseManager* db, const std::string& path,
                                        const std::string& media_type, const std::string& message,
                                        int size = 0) {
        int count = MediaDedup::MediaGenerationFailures::instance().recordFailure(path, media_type, message);
        if (count == MediaDedup::MediaGenerationFailures::FAILURE_THRESHOLD && db) {
            MediaDedup::ProcessingErrorsOps::insertError(*db, path, MediaDedup::ServerMode::EMBEDDING, -6,
                                                         message, "MediaGeneration");
        }
        MediaDedup::MediaReadyBus::instance().publish({path, media_type, false, message, size});
    }

    // FULLRES-1: full-size renders that may wait for a slot (the running
    // ones are bounded by the pool's media cap).
    static constexpr std::size_t kMaxQueuedFullRes = 4;
    static constexpr int kDefaultFullResLimitMB = 2048;

    // STRIP-2: thumbnail generations are queued per (path, bucket). The pool
    // dedupes submits by key, so with a path-only key a 512 request arriving
    // while the 256 pre-warm of the same file was queued was silently dropped
    // and the client only recovered after the 256 finished and it re-asked.
    // The size suffix keeps the buckets independent; CancelMediaGeneration
    // builds the same key from its size field.
    static std::string thumbnailTaskKey(const std::string& path, int size) {
        return size > 0 ? path + "#" + std::to_string(size) : path;
    }

    // STRIP-2: the state of a cache row's on-disk asset.
    //  - Intact: present with the byte size recorded at write time.
    //  - Damaged: present but empty or a different size. The cache may live
    //    on a network volume and writes are not fsynced, so a truncated
    //    asset after a crash would otherwise be served (and fail to decode)
    //    forever — the freshness check only looks at the SOURCE mtime.
    //  - Unreadable: the stat itself failed (file gone, or the whole cache
    //    volume unmounted). NOT a reason to drop the row: on a dropped mount
    //    every request would delete its row while the file delete fails,
    //    orphaning the assets and desyncing the DiskCache index for what is
    //    a transient condition. Generation runs and its upsert repairs the
    //    row if the file really is gone — the pre-STRIP-2 behaviour.
    enum class AssetState { Intact, Damaged, Unreadable };
    static AssetState cachedAssetState(const MediaDedup::ThumbnailCacheRecord& rec) {
        std::error_code ec;
        auto bytes = std::filesystem::file_size(rec.cached_path, ec);
        if (ec) return AssetState::Unreadable;
        if (bytes == 0) return AssetState::Damaged;
        if (rec.file_size_bytes > 0 && static_cast<int64_t>(bytes) != rec.file_size_bytes) return AssetState::Damaged;
        return AssetState::Intact;
    }

    void dropCachedThumbnail(const MediaDedup::ThumbnailCacheRecord& rec) {
        MediaDedup::ThumbnailCacheOps::deleteThumbnail(*db_, rec.source_path, rec.thumbnail_size, rec.render_revision);
        // Through the cache so its byte accounting and index stay right; it
        // declines files it does not track (or when not initialised), and a
        // damaged file must go either way.
        bool removed = thumbnail_cache_ && thumbnail_cache_->deleteFromCache(rec.cached_path);
        if (!removed) {
            std::error_code ec;
            std::filesystem::remove(rec.cached_path, ec);
        }
    }

    grpc::Status GetThumbnail(grpc::ServerContext* context, const vurio::dedup::GetMediaRequest* request,
                              vurio::dedup::MediaPathResponse* response) override {
        std::string file_path = request->file_path();
        int size = 80;
        try { size = std::stoi(request->size()); } catch (...) {}

        int normalized_size = ThumbnailGenerator::getClosestValidSize(size);

        // Negative cache: a file that failed generation repeatedly gets a
        // distinct, terminal answer instead of an endless UNAVAILABLE loop.
        if (auto reason = MediaDedup::MediaGenerationFailures::instance().permanentFailureReason(file_path, "thumbnail")) {
            return grpc::Status(grpc::StatusCode::FAILED_PRECONDITION, *reason);
        }

        // ADJ-1: the revision is resolved HERE (single source of truth) and
        // echoed back, so a client holding a stale list can never key a
        // cache entry under the wrong revision (THUMB-1 §4.3).
        const int revision = MediaDedup::Adjustments::AdjustmentStore::instance().revisionFor(file_path);
        response->set_render_revision(revision);

        bool lookup_failed = false;
        auto cached = MediaDedup::ThumbnailCacheOps::getBestFitThumbnail(*db_, file_path, normalized_size, &lookup_failed, revision);
        if (lookup_failed) {
            // DB session pool starved — the asset may well be cached. Let the
            // client retry the lookup; do NOT submit a fresh generation.
            return grpc::Status(grpc::StatusCode::UNAVAILABLE, "Thumbnail cache lookup busy");
        }

        // STRIP-2: a damaged asset, or one the client asked us to redo
        // because it could not decode it, is dropped before the freshness
        // check so the generation below replaces it instead of the same bad
        // file being served on every retry. An unreadable one is only
        // skipped (see cachedAssetState).
        if (cached) {
            AssetState state = cachedAssetState(*cached);
            if (request->regenerate() || state == AssetState::Damaged) {
                dropCachedThumbnail(*cached);
                cached.reset();
            } else if (state == AssetState::Unreadable) {
                cached.reset();
            }
        }

        // Serve the cache when it is fresh. mtime 0 (source unreadable, e.g.
        // disconnected volume) still serves the cached asset.
        int64_t source_mtime = sourceModifiedTime(file_path);
        if (cached &&
            (source_mtime == 0 || cached->source_modified_at == 0 || cached->source_modified_at == source_mtime)) {
            response->set_file_path(cached->cached_path);
            return grpc::Status::OK;
        } else {
            if (tpm_) {
                auto config_copy = config_;
                auto db_copy = db_owner_; // CC-5: owning share
                auto tcache_copy = thumbnail_cache_;
                auto xcache_copy = transcoding_cache_;
                auto tpm_copy = tpm_;
                std::string path_copy = file_path;
                int size_copy = normalized_size;

                tpm_->submit("thumbnail_generator", [config_copy, db_copy, tcache_copy, path_copy, size_copy]() {
                    MediaDedup::ThumbnailService service(config_copy, db_copy, tcache_copy);
                    std::string cached_path;
                    MediaDedup::ThumbnailService::GenerationFailure kind;
                    if (service.generateAndCacheThumbnail(path_copy, size_copy, cached_path, &kind)) {
                        MediaDedup::MediaGenerationFailures::instance().recordSuccess(path_copy, "thumbnail");
                        MediaDedup::MediaReadyBus::instance().publish({path_copy, "thumbnail", true, "", size_copy});
                    } else if (kind == MediaDedup::ThumbnailService::GenerationFailure::Decode) {
                        recordGenerationFailure(db_copy.get(), path_copy, "thumbnail",
                                                "Thumbnail generation failed (unsupported or corrupted file)", size_copy);
                    } else {
                        // Infrastructure trouble (offline volume, cache write
                        // error): wake waiters so the client can retry later,
                        // but never count it toward the negative cache.
                        MediaDedup::MediaReadyBus::instance().publish(
                            {path_copy, "thumbnail", false, "Thumbnail generation failed (transient server error)", size_copy});
                    }
                }, thumbnailTaskKey(file_path, normalized_size), /*urgent=*/true);
            }
            return grpc::Status(grpc::StatusCode::UNAVAILABLE, "Thumbnail generating");
        }
    }

    grpc::Status GetPreview(grpc::ServerContext* context, const vurio::dedup::GetMediaRequest* request,
                            vurio::dedup::MediaPathResponse* response) override {
        std::string file_path = request->file_path();

        // Full-resolution request (viewer zoomed in). The native client asks
        // this only for RAW files (it decodes standard formats locally); the
        // handler is format-agnostic anyway. Same generation call as the web
        // endpoint's size=full (native res, quality 95), but async + pushed
        // via MediaReady like every other gRPC media generation.
        if (request->size() == "full") {
            if (auto reason = MediaDedup::MediaGenerationFailures::instance().permanentFailureReason(file_path, "preview_full")) {
                return grpc::Status(grpc::StatusCode::FAILED_PRECONDITION, *reason);
            }

            // CHAIN-1 (docs/todo_tool_chain.md §5.5): the full-size render
            // IS the edited image, produced by the engine at scale 1 and
            // keyed by the file's revision.
            //
            // FULLRES-1: the revision asked for is the one rendered. 0 is the
            // original (what a muted or cleared chain shows), even on an
            // edited file. Any other is the file's current revision (the
            // hash of its chain) or one already asked for this run: a render
            // once started is finished and served even after the chain moved
            // on (muted, undone, edited) while it was generating. Only a
            // revision never seen is refused, rather than answered with a
            // different look the client would file under the one it asked for.
            const int revision = request->render_revision();
            response->set_render_revision(revision);

            // One entry per revision: the original and each look coexist, so
            // muting and unmuting find their render instead of evicting the
            // other's file while the client is about to read it.
            // `cache_key` names the generation task (and its plan);
            // `store_key` names the render in the on-disk store.
            const std::string cache_key = MediaDedup::FullResLruCache::revisionKey(file_path, revision);
            const std::string store_key = MediaDedup::FullResLruCache::storeKey(file_path, revision);
            if (config_)
                setFullResLimitMB(static_cast<std::size_t>(std::max(1, config_->getPropertyValue<int>("cache.fullres.size_limit_mb", kDefaultFullResLimitMB))));
            int64_t full_mtime = sourceModifiedTime(file_path);
            if (auto hit = fullResCache().getFresh(store_key, full_mtime, revision)) {
                response->set_file_path(hit->temp_path);
                response->set_is_full_resolution(true);
                response->set_develop_fallback(hit->develop_fallback);
                return grpc::Status::OK;
            }

            MediaDedup::Adjustments::RenderPlan plan = MediaDedup::Adjustments::RenderPlan::identity();
            if (revision != 0) {
                auto current = MediaDedup::Adjustments::AdjustmentStore::instance().planFor(file_path);
                if (current.revision() == revision) {
                    plan = current;
                    requestedRenderPlans().remember(cache_key, plan);
                } else if (auto earlier = requestedRenderPlans().find(cache_key)) {
                    plan = *earlier;
                } else {
                    response->set_render_revision(current.revision());
                    return grpc::Status(grpc::StatusCode::ABORTED, "Revision superseded");
                }
            }

            if (tpm_) {
                auto db_copy = db_owner_; // CC-5: owning share
                auto config_copy = config_;
                std::string path_copy = file_path;
                // FULLRES-1: a photo nobody is looking at any more queues
                // behind the ones a user is waiting on (and does not hold the
                // media slot reserved for urgent work).
                const bool urgent = !request->background();
                tpm_->submit("fullres_generator", [db_copy, config_copy, path_copy, plan = plan, revision]() {
                    int timeout_ms = config_copy
                        ? config_copy->getPropertyValue<int>("media.image.transcoding.timeoutMs", ThumbnailGenerator::DEFAULT_TIMEOUT_MS)
                        : ThumbnailGenerator::DEFAULT_TIMEOUT_MS;
                    // FULLRES-1: the one door to a full-size render (the
                    // strip's thumbnails of edited files come through it
                    // too): the store, the developed original, the gate.
                    ThumbnailGenerator::FullSizeRender full;
                    if (ThumbnailGenerator::renderFullSize(path_copy, plan, timeout_ms, full) && !full.temporary) {
                        MediaDedup::MediaGenerationFailures::instance().recordSuccess(path_copy, "preview_full");
                        MediaDedup::MediaReadyBus::instance().publish({path_copy, "preview_full", true, ""});
                        return;
                    }
                    recordGenerationFailure(db_copy.get(), path_copy, "preview_full",
                                            "Full-resolution generation failed (unsupported or corrupted file)");
                }, cache_key, urgent); // per revision: the original queues beside a look
                // Bounded backlog: a user paging through edited photos leaves
                // a render waiting behind each. The one a user is waiting on
                // is at the front, so what goes is what was asked for least
                // recently (background first); its client asks again if it
                // still wants it. Running renders are never dropped: they
                // finish and are cached.
                tpm_->trimQueue("fullres_generator", kMaxQueuedFullRes);
            }
            return grpc::Status(grpc::StatusCode::UNAVAILABLE, "Full resolution generating");
        }

        // ADJ-1: the QHD preview is BASE pixels — the viewer applies the
        // chain itself (docs §6.2) — so it is served at revision 0, and a
        // materialized native render (edited pixels) is not substituted for
        // it any more. The revision is still echoed for the client's keys.
        response->set_render_revision(MediaDedup::Adjustments::AdjustmentStore::instance().revisionFor(file_path));

        if (!TranscodingPipeline::NeedsQhdPreviewCache(file_path, config_)) {
            // File does not need transcoding (e.g., standard JPEG/PNG) — the
            // original path IS the full-resolution image.
            response->set_file_path(file_path);
            response->set_is_full_resolution(true);
            return grpc::Status::OK;
        }

        if (auto reason = MediaDedup::MediaGenerationFailures::instance().permanentFailureReason(file_path, "preview")) {
            return grpc::Status(grpc::StatusCode::FAILED_PRECONDITION, *reason);
        }

        bool lookup_failed = false;
        auto cached = MediaDedup::PreviewCacheOps::getPreview(*db_, file_path, &lookup_failed);
        if (lookup_failed) {
            return grpc::Status(grpc::StatusCode::UNAVAILABLE, "Preview cache lookup busy");
        }

        int64_t source_mtime = sourceModifiedTime(file_path);
        if (cached && std::filesystem::exists(cached->cached_path) &&
            (source_mtime == 0 || cached->source_modified_at == 0 || cached->source_modified_at == source_mtime)) {
            response->set_file_path(cached->cached_path);
            return grpc::Status::OK;
        } else {
            if (tpm_) {
                auto config_copy = config_;
                auto db_copy = db_owner_; // CC-5: owning share
                auto xcache_copy = transcoding_cache_;
                std::string path_copy = file_path;
                
                tpm_->submit("preview_generator", [config_copy, db_copy, xcache_copy, path_copy]() {
                    TranscodingConfig transcode_config = TranscodingPipeline::GetConfigFromManager(config_copy);
                    if (transcode_config.enabled) {
                        std::string temp_dir = std::filesystem::temp_directory_path().string();
                        std::string temp_path;
                        // The viewer moved to another photo: CancelMediaGeneration
                        // stops this transcode and frees its slot.
                        MediaDedup::SubprocessCancelScope abandon(previewCancelKey(path_copy));
                        const bool transcoded = TranscodingPipeline::TranscodeToFile(path_copy, temp_path, transcode_config, temp_dir);
                        if (abandon.cancelled()) {
                            // Not a failure of the file, and nobody is waiting:
                            // no failure recorded, nothing announced. A client
                            // that wants it after all asks again.
                            if (transcoded && !temp_path.empty()) {
                                std::error_code ec;
                                std::filesystem::remove(temp_path, ec);
                            }
                            return;
                        }
                        if (transcoded) {
                            std::string final_path;
                            if (xcache_copy && xcache_copy->moveToCache(temp_path, final_path)) {
                                if (!PreviewCacheOps::upsertPreview(
                                        *db_copy, PreviewCacheOps::makeRecord(path_copy, final_path))) {
                                    // Without the row nothing can ever find this
                                    // preview, and announcing it ready would send
                                    // the client straight back for another full
                                    // transcode. Discard and report transient.
                                    xcache_copy->deleteFromCacheImmediately(final_path);
                                    MediaDedup::MediaReadyBus::instance().publish(
                                        {path_copy, "preview", false, "Preview generation failed (transient server error)"});
                                    return;
                                }

                                // AR-1: the dead WebSocket broadcast is gone —
                                // MediaReadyBus serves the live (gRPC) client.
                                MediaDedup::MediaGenerationFailures::instance().recordSuccess(path_copy, "preview");
                                MediaDedup::MediaReadyBus::instance().publish({path_copy, "preview", true, ""});
                            } else {
                                std::filesystem::remove(temp_path);
                                recordGenerationFailure(db_copy.get(), path_copy, "preview",
                                                        "Failed to cache transcoded preview");
                            }
                        } else {
                            recordGenerationFailure(db_copy.get(), path_copy, "preview",
                                                    "Preview generation failed (unsupported or corrupted file)");
                        }
                    }
                }, file_path, /*urgent=*/true);
            }
            return grpc::Status(grpc::StatusCode::UNAVAILABLE, "Preview generating");
        }
    }

    static std::string previewCancelKey(const std::string &file_path) { return "preview|" + file_path; }

    grpc::Status CancelMediaGeneration(grpc::ServerContext* context, const vurio::dedup::CancelMediaRequest* request,
                                       vurio::dedup::Empty* response) override {
        if (tpm_) {
            // STRIP-2: thumbnail tasks are keyed per bucket; a size-less
            // cancel (older client) targets the legacy path-only key.
            int size = request->size() > 0 ? ThumbnailGenerator::getClosestValidSize(request->size()) : 0;
            std::string key = request->type() == "thumbnail_generator"
                ? thumbnailTaskKey(request->file_path(), size)
                : request->file_path();
            // FULLRES-1: full-size renders are queued per (path, revision);
            // `size` carries the revision. Only a queued render is dropped:
            // one already running finishes and is cached.
            if (request->type() == "fullres_generator")
                key = MediaDedup::FullResLruCache::revisionKey(request->file_path(), request->size());
            tpm_->cancelTask(request->type(), key);
            // A preview already being transcoded is stopped too; a queued
            // one was dropped above. (A full-size render runs to its end
            // and is cached, FULLRES-1.)
            if (request->type() == "preview_generator")
                MediaDedup::SubprocessCancelScope::cancel(previewCancelKey(request->file_path()));
        }
        return grpc::Status::OK;
    }

    grpc::Status SubscribeToMediaReady(grpc::ServerContext* context, const vurio::dedup::Empty* request,
                                       grpc::ServerWriter<vurio::dedup::MediaReadyEvent>* writer) override {
        auto subscription = MediaDedup::MediaReadyBus::instance().subscribe();

        while (!context->IsCancelled()) {
            MediaDedup::MediaReadyBus::Event event;
            {
                std::unique_lock<std::mutex> lock(subscription->mutex);
                subscription->cv.wait_for(lock, std::chrono::seconds(1), [&subscription, context]{
                    return !subscription->events.empty() || context->IsCancelled();
                });

                if (context->IsCancelled()) {
                    break;
                }
                if (subscription->events.empty()) {
                    continue; // Timeout, loop and check cancelled again
                }

                event = subscription->events.front();
                subscription->events.pop();
            }

            vurio::dedup::MediaReadyEvent proto_event;
            proto_event.set_file_path(event.file_path);
            proto_event.set_media_type(event.media_type);
            proto_event.set_success(event.success);
            proto_event.set_error_message(event.error_message);
            proto_event.set_size(event.size);
            proto_event.set_render_revision(event.render_revision);   // ADJ-1
            proto_event.set_display_width(event.display_width);
            proto_event.set_display_height(event.display_height);
            proto_event.set_relink_to(event.relink_to);

            if (!writer->Write(proto_event)) {
                break; // Connection closed
            }
        }

        MediaDedup::MediaReadyBus::instance().unsubscribe(subscription);
        return grpc::Status::OK;
    }
};

} // namespace Core
} // namespace MediaDedup
