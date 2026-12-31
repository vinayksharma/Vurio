#include "media_processors/image/backends/raw_file_detector.hpp"
#include "database/scanned_files_ops.hpp"
#include <nlohmann/json.hpp>
#include "core/media_ready_bus.hpp"
#include "filesmanager/media_availability.hpp"
#include "core/server_initializer.hpp"
#include "core/grpc_server/full_res_cache_registry.hpp"
#include "adjustments/lut3d.hpp"
#include "adjustments/adjustment_store.hpp"
#include "adjustments/recipe_store.hpp"
#include "adjustments/sidecar_store.hpp"
#include "config/unified_observable_config.hpp"
#include "utils/tool_paths.hpp"
#include "core/media_backfill.hpp"
#include "database/database_manager.hpp"
#include "database/image_artifacts_ops.hpp"
#include "database/database_service.hpp"
#include "database/user_settings_ops.hpp"
#include "database/user_settings_service.hpp"
#include "database/scanned_files_service.hpp"
#include "database/thumbnail_cache_ops.hpp"
#include "database/preview_cache_ops.hpp"
#include "database/ejected_files_ops.hpp"
#include "database/faces_ops.hpp"
#include "database/places_ops.hpp"
#include "core/place_resolver.hpp"
#include "media_processors/face/face_clusterer.hpp"
#include "media_processors/face/face_scan_service.hpp"
#include "media_processors/face/vision_face_detector.hpp"
#include "filesmanager/files_service.hpp"
#include "filesmanager/disk_cache.hpp"
#include "orchestration/thread_pool_manager.hpp"
#include "orchestration/scheduler_service.hpp"
#include "orchestration/files_manager.hpp"
#include "orchestration/duplicate_finder.hpp"
#include "media_processors/media_processor.hpp"
#include "media_processors/image/backends/onnx_adapter.hpp"
#include "generated/version_info.hpp"
#include "catalogue/catalogue_manager.hpp"
#include <Poco/Logger.h>
#include <filesystem>
#include <thread>
#include <chrono>

namespace MediaDedup
{
    ServerInitializer::ServerInitializer(std::shared_ptr<UnifiedObservableConfigManager> config_manager)
        : config_manager_(std::move(config_manager))
    {
    }

    bool ServerInitializer::initializeConfiguration()
    {
        Poco::Logger &logger = Poco::Logger::get("ServerInitializer");

        // VER-1: stamp every log with the build identity (version on main
        // builds, branch name elsewhere, '*' when built from a dirty tree).
        logger.information("Vurio dedup server %s starting",
                           std::string(VersionInfo::kDisplay));

        try
        {
            // Initialize the configuration manager
            if (!config_manager_->initialize())
            {
                logger.error("Failed to initialize configuration manager");
                return false;
            }

            // Note: Thread stack size optimization is configured in ThreadPoolManager
            // HTTP server threads will use system default (8MB) - this is acceptable for HTTP processing
            // TPM threads will use optimized stack size (1MB) via tpm.thread.stackSizeKB setting

            // Publish the external ImageMagick binary location to the static
            // utilities (ThumbnailGenerator/transcoder) that have no config access.
            ToolPaths::setMagickPath(
                config_manager_->getPropertyValue<std::string>("tools.imagemagick.path", "/opt/homebrew/bin/magick"));

            // (MP-2: the thumbnail/preview backfill hook is now registered in
            // initializeMediaProcessing, where the real DiskCache instances
            // exist to be captured.)

            logger.information("Configuration initialized successfully");
            return true;
        }
        catch (const std::exception &e)
        {
            logger.error("Failed to load configuration: %s", e.what());
            return false;
        }
    }

    bool ServerInitializer::initializeDatabase()
    {
        Poco::Logger &logger = Poco::Logger::get("ServerInitializer");

        try
        {
            // CAT-1: the app database (catalogue list, recipes, app-wide
            // settings), then the catalogue this server runs on. Its folder
            // holds the library database and every cache.
            std::filesystem::create_directories(Catalogue::AppHome::dir());
            auto app_db = std::make_shared<DatabaseManager>(Catalogue::AppHome::databasePath().string());
            if (!app_db->initialize())
            {
                logger.error("Failed to open the app database at %s", Catalogue::AppHome::databasePath().string());
                return false;
            }
            Catalogue::Status catalogue = Catalogue::Manager::instance().start(app_db, requested_catalogue_);
            if (!catalogue.open)
                logger.warning("Catalogue not opened: %s", catalogue.detail);
            std::string db_path = Catalogue::Manager::instance().paths().database().string();
            logger.information("Database path: " + db_path);

            // Create database directory if it doesn't exist
            std::filesystem::path db_dir = std::filesystem::path(db_path).parent_path();
            if (!db_dir.empty() && !std::filesystem::exists(db_dir))
            {
                std::filesystem::create_directories(db_dir);
            }

            // Initialize database manager with config manager for reactive pool sizing
            database_manager_ = std::make_shared<DatabaseManager>(db_path, config_manager_);
            if (!database_manager_->initialize())
            {
                logger.error("Failed to initialize database manager");
                return false;
            }

            // Initialize UserSettingsService
            user_settings_service_ = std::make_shared<UserSettingsService>(*database_manager_);
            if (!user_settings_service_->initialize())
            {
                logger.error("Failed to initialize user settings service");
                return false;
            }

            logger.information("Database initialized successfully");
            return true;
        }
        catch (const std::exception &e)
        {
            logger.error("Failed to initialize database: %s", e.what());
            return false;
        }
    }

    // AR-3: initializeWebServer() deleted with the legacy HTTP surface.

    bool ServerInitializer::initializeTPM()
    {
        Poco::Logger &logger = Poco::Logger::get("ServerInitializer");

        try
        {
            // Initialize TPM
            tpm_ = std::make_shared<ThreadPoolManager>(config_manager_);
            tpm_->initialize();

            logger.information("Thread Pool Manager initialized successfully");
            return true;
        }
        catch (const std::exception &e)
        {
            logger.error("Failed to initialize TPM: %s", e.what());
            return false;
        }
    }

    bool ServerInitializer::initializeSchedulerAndFiles()
    {
        Poco::Logger &logger = Poco::Logger::get("ServerInitializer");

        try
        {
            // Initialize SchedulerService
            scheduler_service_ = std::make_shared<Orchestration::SchedulerService>(config_manager_, tpm_);
            scheduler_service_->start();

            // Initialize thumbnail disk cache with separate configuration
            thumbnail_disk_cache_ = std::make_shared<DiskCache>(
                config_manager_, "cache.thumbnail", Catalogue::Manager::instance().paths().thumbnails().string());
            if (!thumbnail_disk_cache_->initialize())
            {
                logger.error("Failed to initialize thumbnail disk cache");
                return false;
            }
            logger.information("Thumbnail disk cache initialized successfully");

            // Initialize transcoding disk cache
            transcoding_disk_cache_ = std::make_shared<DiskCache>(
                config_manager_, "cache.disk", Catalogue::Manager::instance().paths().previews().string());
            if (!transcoding_disk_cache_->initialize())
            {
                logger.error("Failed to initialize transcoding disk cache");
                return false;
            }
            logger.information("Transcoding disk cache initialized successfully");

            // FULLRES-1: the full-size store (the developed originals and
            // the renders of each look). Not fatal: without it full sizes
            // fall back to per-run temp files.
            {
                std::string dir = Catalogue::Manager::instance().paths().fullres().string();
                int limit_mb = config_manager_->getPropertyValue<int>("cache.fullres.size_limit_mb", 2048);
                bool clear = config_manager_->getPropertyValue<bool>("cache.fullres.clearOnStartup", false);
                std::size_t adopted = 0;
                if (Core::configureFullResStore(dir, static_cast<std::size_t>(std::max(1, limit_mb)), clear, &adopted))
                    logger.information("Full-resolution cache initialized at %s (%d MB limit, %lu renders kept from the last run)",
                                       dir, limit_mb, (unsigned long)adopted);
                else
                    logger.warning("Full-resolution cache directory unusable (%s); using temp files for this run", dir);
            }

            // Ensure thumbnail_cache database table exists
            if (!ThumbnailCacheOps::ensureTable(*database_manager_))
            {
                logger.error("Failed to ensure thumbnail_cache table");
                return false;
            }
            logger.information("Thumbnail cache table ensured");

            // Ensure preview_cache database table exists
            if (!PreviewCacheOps::ensureTable(*database_manager_))
            {
                logger.error("Failed to ensure preview_cache table");
                return false;
            }
            logger.information("Preview cache table ensured");

            // PREVIEW-1: thumbnails and previews of RAW files made from the
            // camera's embedded JPEG give way to developed ones. Off the
            // start-up path: the first run on a large catalogue looks for
            // tens of thousands of files, some on network drives.
            std::thread([db = database_manager_, thumbs = thumbnail_disk_cache_, views = transcoding_disk_cache_] {
                ThumbnailCacheOps::retireEmbeddedRawPictures(*db, RawFileDetector::GetSupportedRawExtensions(),
                                                             thumbs.get(), views.get());
            }).detach();

            // A catalogue that has processed nothing yet has no image_artifacts
            // table until its first image; the duplicate finder joins on it
            // every few seconds and would log an SQL error each time.
            if (!ImageArtifactsOps::ensureTable(*database_manager_))
            {
                logger.error("Failed to ensure image_artifacts table");
                return false;
            }

            // CAT-2: a catalogue that was moved, renamed or located since
            // it was last open has its stored paths carried over.
            Catalogue::Manager::instance().rebase(*database_manager_);

            // ADJ-1: per-file adjustments. Loaded before any render path
            // runs (thumbnail pre-warm, gRPC media, list queries) so every
            // revision lookup sees the full map from the first request.
            {
                // CATCHUP-7: the tables LUT steps name, kept beside the
                // recipes. Opened before the adjustment store: a chain's
                // revision says whether its tables are there, so the
                // library has to be known when the saved chains are loaded.
                Adjustments::LutStore::instance().initialize(Catalogue::Manager::instance().appDatabase());
                Adjustments::LutStore::instance().onChange([](const std::string &id) {
                    Adjustments::AdjustmentStore::instance().onLutLibraryChanged(id);
                });
                Adjustments::AdjustmentStore::instance().initialize(
                    database_manager_, config_manager_,
                    Catalogue::Manager::instance().paths().pendingEdits().string(), thumbnail_disk_cache_);
                logger.information("Adjustment store initialized");
                // CHAIN-3: recipes; starter recipes seed an empty table.
                // CAT-1: they belong to the app, not to one catalogue.
                Adjustments::RecipeStore::instance().initialize(Catalogue::Manager::instance().appDatabase(), config_manager_);
                int seeded = Adjustments::RecipeStore::instance().seedBuiltins();
                logger.information("Recipe store initialized (%d starter recipes seeded)", seeded);
            }

            // Clear cache tables if configured to clear physical caches on startup
            if (config_manager_->getPropertyValue<bool>("cache.thumbnail.clearOnStartup", false))
            {
                ThumbnailCacheOps::clearCache(*database_manager_);
            }
            if (config_manager_->getPropertyValue<bool>("cache.disk.clearOnStartup", false))
            {
                PreviewCacheOps::clearCache(*database_manager_);
            }

            // MP-2: DB-driven LRU eviction. Each cache evicts by its table's
            // last_accessed_at (real usage recency, not file mtime) and the
            // rows of evicted files are deleted in the same pass — dangling
            // rows previously caused regeneration storms.
            {
                auto db_for_hooks = database_manager_;
                thumbnail_disk_cache_->setEvictionHooks(
                    [db_for_hooks](std::size_t max_count)
                    { return ThumbnailCacheOps::lruCachedPaths(*db_for_hooks, static_cast<int>(max_count)); },
                    [db_for_hooks](const std::vector<std::string> &paths)
                    { ThumbnailCacheOps::deleteByCachedPaths(*db_for_hooks, paths); });
                transcoding_disk_cache_->setEvictionHooks(
                    [db_for_hooks](std::size_t max_count)
                    { return PreviewCacheOps::lruCachedPaths(*db_for_hooks, static_cast<int>(max_count)); },
                    [db_for_hooks](const std::vector<std::string> &paths)
                    { PreviewCacheOps::deleteByCachedPaths(*db_for_hooks, paths); });
            }

            // MP-3: purge poisoned size=0 rows — full-resolution renders that
            // leaked past validation, were cached forever, and could never be
            // served by the best-fit query. One-time cost proportional to the
            // damage; a clean install pays a single indexed query.
            {
                auto poisoned = ThumbnailCacheOps::purgeSizeZeroThumbnails(*database_manager_);
                for (const auto &p : poisoned)
                    thumbnail_disk_cache_->deleteFromCacheImmediately(p);
                if (!poisoned.empty())
                    logger.information("Purged %z size=0 full-resolution thumbnail(s)", poisoned.size());
            }

            // RAW-EXIF: register the integrity check's metadata sweep.
            MediaBackfill::installHook();

            // PLACE-1: place tables + the offline gazetteer (optional file;
            // absent => place names simply stay unresolved).
            if (!PlacesOps::ensureTable(*database_manager_))
            {
                logger.error("Failed to ensure places tables");
                return false;
            }
            if (PlaceResolver::instance().configure(config_manager_))
                logger.information("Offline place gazetteer ready");
            // The boot sweep for rows an older build left unresolved starts
            // at the END of this stage (see below): it writes scanned_files
            // continuously and every schema migration (FacesOps,
            // ScannedFilesOps via FilesManager) must have run first.

            // Ensure ejected_files_history database table exists
            if (!FacesOps::ensureTable(*database_manager_))
            {
                logger.error("Failed to ensure faces tables");
                return false;
            }
            logger.information("Faces tables ensured");

            // FACE-9 repair: faces used to outlive the photos they were found
            // in, because deleting a scanned_files row left them behind. One
            // sweep clears what earlier builds orphaned; a clean database
            // pays a single indexed count.
            FacesOps::purgeOrphanedFaces(*database_manager_);

            // The same repair for names: deregistering a location deleted its
            // faces and emptied clusters but left the persons behind, still
            // resolvable by face search with nothing to match.
            FacesOps::purgeOrphanedPersons(*database_manager_);

            if (!EjectedFilesOps::ensureTable(*database_manager_))
            {
                logger.error("Failed to ensure ejected_files_history table");
                return false;
            }
            logger.information("Ejected files history table ensured");

            // Initialize ONNX Session Manager (for QUALITY mode memory optimization)
            // Must be initialized before MediaProcessor for session reuse
            OnnxAdapter::initializeSessionManager(config_manager_);

            // Initialize MediaProcessor first (needed by FilesManager)
            auto db_shared = database_manager_; // CC-5: genuine shared ownership
            media_processor_ = std::make_shared<MediaProcessor>(config_manager_, db_shared, tpm_, thumbnail_disk_cache_, transcoding_disk_cache_);
            if (!media_processor_->initialize())
            {
                logger.error("Failed to initialize MediaProcessor");
                return false;
            }
            logger.information("MediaProcessor initialized successfully");

            // Initialize FilesManager with MediaProcessor
            files_service_ = std::make_shared<FilesService>(*db_shared, config_manager_);
            scanned_files_service_ = std::make_shared<ScannedFilesService>(*db_shared);
            files_manager_ = std::make_shared<Orchestration::FilesManager>(config_manager_, db_shared, files_service_, media_processor_);
            files_manager_->initialize();

            // Setup scan abort on path deregistration
            files_service_->setPathDeregisteredCallback([fm = files_manager_]()
                                                        {
                Poco::Logger::get("ServerInitializer").information("Path deregistered, aborting current scan if running");
                fm->abortCurrentScan(); });

            // Register fileScan job
            int intervalMs = config_manager_->getPropertyValue<int>("files.manager.scan.intervalMs", 300000);
            logger.information("Loading fileScan interval from config: %d ms", intervalMs);
            scheduler_service_->registerJob("fileScan", std::chrono::milliseconds(intervalMs), "fileScan",
                                            [fm = files_manager_]()
                                            { fm->runOnce(); });

            // Run an initial scan on startup so scan count reflects current directories without waiting for first interval
            if (scheduler_service_->triggerJob("fileScan"))
            {
                logger.information("Triggered initial file scan on startup");
            }
            else
            {
                logger.debug("Initial file scan trigger skipped (job already running or not ready)");
            }

            // Clear any processing flags from interrupted sessions before starting media processing
            logger.information("Clearing processing flags from any interrupted sessions...");
            int cleared_count = media_processor_->clearProcessingFlags();
            if (cleared_count > 0)
            {
                logger.information("Cleared processing flags for %d files that were left in processing state", cleared_count);
            }
            else if (cleared_count == 0)
            {
                logger.information("No files were left in processing state");
            }
            else
            {
                logger.warning("Failed to clear processing flags - database operation failed");
            }

            // Register mediaProcessor job
            int mediaIntervalMs = config_manager_->getPropertyValue<int>("media.processor.intervalMs", 30000);
            logger.information("Loading mediaProcessor interval from config: %d ms", mediaIntervalMs);
            // CC-6: was "fileScan" (copy-paste) — the media sweep shared the
            // scanner's per-type allowance. "media_processor" matches the
            // share MediaProcessor::initialize configures.
            scheduler_service_->registerJob("mediaProcessor", std::chrono::milliseconds(mediaIntervalMs), "media_processor",
                                            [mp = media_processor_]()
                                            { mp->ProcessMedia(); });

            // Initialize and register duplicate finder job
            duplicate_finder_ = std::shared_ptr<Orchestration::DuplicateFinder>(
                new Orchestration::DuplicateFinder(config_manager_, *database_manager_, tpm_));
            if (!duplicate_finder_->initialize())
            {
                logger.error("Failed to initialize DuplicateFinder");
                return false;
            }
            logger.information("DuplicateFinder initialized successfully");

            int dupIntervalMs = config_manager_->getPropertyValue<int>("duplicates.finder.intervalMs", 3600000);
            logger.information("Loading duplicateFinder interval from config: %d ms (%d hours)",
                               dupIntervalMs, dupIntervalMs / 3600000);
            scheduler_service_->registerJob("duplicateFinder", std::chrono::milliseconds(dupIntervalMs), "duplicate_finder",
                                            [df = duplicate_finder_]()
                                            { df->findDuplicates(); });

            // FACE-1: the trailing face sweep (docs/todo_face_recognition.md).
            // Off by default until the embedder model ships; with the flag on
            // but no model, faces are still detected and counted — embeddings
            // arrive on the next version bump once a model exists.
            if (config_manager_->getPropertyValue<bool>("media.face.enabled", false))
            {
                FaceScanService::Options face_opts;
                face_opts.batch = config_manager_->getPropertyValue<int>("media.face.sweepBatch", 200);
                std::string embed_model = config_manager_->getPropertyValue<std::string>(
                    "media.face.embedModelPath", "models/face-embed.onnx");
                std::filesystem::path embed_p(embed_model);
                if (!embed_p.is_absolute())
                {
                    std::filesystem::path cfg_p = std::filesystem::absolute(
                        std::filesystem::path(config_manager_->getConfigFilePath()));
                    embed_model = (cfg_p.parent_path().parent_path() / embed_p).lexically_normal().string();
                }
                auto embed_fn = [embed_model](const std::vector<float> &nchw, std::vector<float> &out) {
                    if (!std::filesystem::exists(embed_model))
                        return false;
                    return OnnxAdapter::ComputeFaceEmbedding(nchw, embed_model, 512, out);
                };
                FaceClusterer::Options cluster_opts;
                cluster_opts.join_threshold = config_manager_->getPropertyValue<double>("media.face.joinThreshold", 0.58);
                cluster_opts.merge_threshold = config_manager_->getPropertyValue<double>("media.face.mergeThreshold", 0.65);
                cluster_opts.min_quality = config_manager_->getPropertyValue<double>("media.face.minQuality", 0.2);
                auto clusterer = std::make_shared<FaceClusterer>(database_manager_.get(), cluster_opts);
                face_scan_service_ = std::make_shared<FaceScanService>(
                    database_manager_.get(), std::make_unique<VisionFaceDetector>(),
                    embed_fn, face_opts, clusterer);
                int face_interval = config_manager_->getPropertyValue<int>("media.face.sweepIntervalMs", 15000);
                scheduler_service_->registerJob("faceScan", std::chrono::milliseconds(face_interval), "face_scan",
                                                [fs = face_scan_service_]()
                                                { fs->runTick(); });
                logger.information("Face sweep registered: batch=%d, interval=%d ms, model=%s",
                                   face_opts.batch, face_interval, embed_model);

                // FACE-8: the purge cutoff adapts live — when the Settings
                // panel saves media.face.mergePurgeCutoff, latch a one-shot
                // purge sweep onto the face job's next tick (the RPC merge
                // paths read the new value directly; this covers the
                // already-clustered faces, the accepted re-binning).
                config_manager_->subscribeToConfigChanges(
                    [weakFace = std::weak_ptr<FaceScanService>(face_scan_service_),
                     cfg = config_manager_](const ConfigChangeEvent &event)
                    {
                        if (event.key != "media.face.mergePurgeCutoff")
                            return;
                        auto face = weakFace.lock();
                        if (!face)
                            return;
                        const double cutoff = cfg->getPropertyValue<double>(
                            "media.face.mergePurgeCutoff", FacesOps::kSuspectFitBar);
                        Poco::Logger::get("ServerInitializer")
                            .information("Face purge cutoff changed to %.2f — purge sweep queued", cutoff);
                        face->requestPurgeSweep(cutoff);
                    });
            }

            // Ensure in-flight work is aborted when the scheduler is paused
            // (e.g. during integrity checks). ORDERING IS LOAD-BEARING: the
            // lambda captures the shared_ptrs BY VALUE, so this must run after
            // BOTH files_manager_ and duplicate_finder_ are constructed —
            // setting it earlier captures a null duplicate_finder_ and a pause
            // can then never abort a running dedup (QW-3 in
            // docs/backend_optimization_plan.md).
            scheduler_service_->setPauseCallback([fm = files_manager_, df = duplicate_finder_]()
                                                 {
                                                     if (fm) fm->abortCurrentScan();
                                                     if (df) df->abortCurrentFind();
                                                 });

            // Subscribe to duplicate finder interval changes
            config_manager_->subscribeToConfigChanges([weakScheduler = std::weak_ptr<Orchestration::SchedulerService>(scheduler_service_),
                                                       cfg = config_manager_](const ConfigChangeEvent &event)
                                                      {
                if (event.key == "duplicates.finder.intervalMs")
                {
                    auto scheduler = weakScheduler.lock();
                    if (!scheduler)
                    {
                        return;
                    }

                    int newIntervalMs = cfg->getPropertyValue<int>("duplicates.finder.intervalMs", 3600000);
                    Poco::Logger &logger = Poco::Logger::get("ServerInitializer");
                    logger.information("Duplicate finder interval changed to: %d ms (%d hours)",
                                      newIntervalMs, newIntervalMs / 3600000);
                    
                    scheduler->updateJobInterval("duplicateFinder", std::chrono::milliseconds(newIntervalMs));
                } });

            // Set up immediate job triggering callback for FilesService
            files_service_->setPathRegisteredCallback([weakScheduler = std::weak_ptr<Orchestration::SchedulerService>(scheduler_service_),
                                                       cfg = config_manager_, this](const std::string &directory_path)
                                                      {
                Poco::Logger &logger = Poco::Logger::get("ServerInitializer");
                logger.debug("Path registered, triggering immediate scan and process: %s", directory_path);

                // Submit immediate scan task to thread pool instead of creating detached thread
                // This prevents thread accumulation and ensures proper lifecycle management
                if (tpm_)
                {
                    logger.debug("Submitting immediate scan task to thread pool for: %s", directory_path);
                    tpm_->submit("fileScan", [weakScheduler, cfg, directory_path]() {
                        Poco::Logger &threadLogger = Poco::Logger::get("ServerInitializer");
                        threadLogger.debug("Starting immediate scan task for: %s", directory_path);

                        auto scheduler = weakScheduler.lock();
                        if (!scheduler)
                        {
                            threadLogger.debug("Scheduler no longer available, skipping immediate scan and process");
                            return;
                        }

                        // Check if scheduler is still running before attempting to trigger jobs
                        if (!scheduler->isRunning()) {
                            threadLogger.debug("Scheduler is not running, skipping immediate scan and process");
                            return;
                        }

                        // Step 1: Trigger fileScan
                        bool scanTriggered = scheduler->triggerJob("fileScan");
                        if (!scanTriggered) {
                            threadLogger.debug("fileScan queued or already running");
                        }

                        // Step 2: Trigger mediaProcessor natively
                        bool processTriggered = scheduler->triggerJob("mediaProcessor");
                        if (processTriggered) {
                            threadLogger.debug("mediaProcessor job triggered successfully");
                        } else {
                            threadLogger.debug("mediaProcessor job was already running or not found");
                        }

                        threadLogger.debug("Immediate scan task completed for: %s", directory_path);
                    });
                    logger.debug("Immediate scan task submitted to thread pool for: %s", directory_path);
                }
                else
                {
                    logger.warning("ThreadPoolManager not available, skipping immediate scan for: %s", directory_path);
                } });

            logger.information("Scheduler and Files Manager initialized successfully");
            // PLACE-1: name whatever the previous build (or a missing
            // gazetteer) left unresolved, without waiting for a manual
            // integrity check. Owned thread, stopped at shutdown; skipped
            // when the integrity check's own sweep is already running.
            PlaceResolver::instance().startBackgroundBackfill(database_manager_);

            // OFFLINE-1: tell the clients when a volume comes or goes, so
            // tiles change state without waiting for the next fetch.
            VolumeWatcher::instance().start([db = database_manager_](const VolumeWatcher::Change &change) {
                Poco::Logger::get("VolumeWatcher")
                    .information("volume %s %s", change.volume_root, std::string(change.mounted ? "mounted" : "unmounted"));
                MediaReadyBus::Event event;
                event.file_path = change.volume_root;
                event.media_type = "availability";
                event.success = change.mounted;
                MediaReadyBus::instance().publish(event);
                if (!change.mounted)
                    return;
                // Part 2: is this a disconnected location's drive, back
                // under another name? Only locations whose own volume is
                // not mounted are tried, with a small sample each.
                try
                {
                    if (!db)
                        return;
                    const auto mounts = MediaAvailability::mountedFilesystems();
                    for (const auto &kv : UserSettingsOps::list(*db))
                    {
                        if (kv.first.rfind("mediaLocation:", 0) != 0 || MediaAvailability::isPathAvailable(kv.second, mounts))
                            continue;
                        std::vector<MediaAvailability::RelinkSample> samples;
                        for (const auto &row : ScannedFilesOps::getRandomFilesByLocationKey(*db, kv.first, 20))
                        {
                            MediaAvailability::RelinkSample sample;
                            sample.file_path = row.file_path;
                            try
                            {
                                auto metadata = nlohmann::json::parse(row.file_metadata);
                                if (metadata.contains("sizeBytes"))
                                    sample.size = metadata["sizeBytes"].get<uint64_t>();
                            }
                            catch (...)
                            {
                            }
                            samples.push_back(std::move(sample));
                        }
                        const auto probe = MediaAvailability::probeRelink(kv.second, change.volume_root, samples);
                        Poco::Logger::get("VolumeWatcher")
                            .information("relink probe of %s on %s: %d of %d sampled files found", kv.second,
                                         change.volume_root, probe.matched, probe.sampled);
                        if (!probe.offer())
                            continue;
                        MediaReadyBus::Event offer;
                        offer.file_path = kv.second;
                        offer.media_type = "relink_offer";
                        offer.relink_to = probe.new_path;
                        MediaReadyBus::instance().publish(offer);
                    }
                }
                catch (const std::exception &e)
                {
                    Poco::Logger::get("VolumeWatcher").warning("relink probe failed: %s", std::string(e.what()));
                }
            });

            return true;
        }
        catch (const std::exception &e)
        {
            logger.error("Failed to initialize scheduler and files: %s", e.what());
            return false;
        }
    }

    void ServerInitializer::setupConfigChangeCallback(std::function<void(const std::string &)> callback)
    {
        config_manager_->setFileChangeCallback(callback);
    }

}
