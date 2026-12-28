#include "core/media_ready_bus.hpp"
#include "catalogue/catalogue_manager.hpp"
#include "database/faces_ops.hpp"
#include "adjustments/scene_signals.hpp"
#include "adjustments/conditions.hpp"
#include "database/image_artifacts_ops.hpp"
#include "adjustments/picture_facts.hpp"
#include "adjustments/mask_detectors.hpp"
#include "adjustments/mask_service.hpp"
#include "adjustments/export_models.hpp"
#include "adjustments/export_renderer.hpp"
/*
 * AR-5: grpc_server_core.cpp is now ONLY server lifecycle (start/stop) —
 * pairing-secret publication, builder wiring, auth processor registration,
 * socket permissions, shutdown. The six service implementations live in
 * include/core/grpc_server/{security,config,media_locations,duplicates,
 * advanced_settings,media}_service.hpp as constructible, testable classes.
 */
#include "core/grpc_server/grpc_server_core.hpp"

#include "core/grpc_server/grpc_auth.hpp"
#include "core/grpc_server/security_service.hpp"
#include "core/grpc_server/config_service.hpp"
#include "core/grpc_server/media_locations_service.hpp"
#include "core/grpc_server/duplicates_service.hpp"
#include "core/grpc_server/advanced_settings_service.hpp"
#include "core/grpc_server/media_service.hpp"
#include "core/grpc_server/adjustments_service.hpp"
#include "core/grpc_server/preview_service.hpp"
#include "core/grpc_server/recipes_service.hpp"
#include "core/grpc_server/catalogue_service.hpp"
#include "adjustments/adjustment_store.hpp"
#include "adjustments/chain_engine.hpp"
#include "database/preview_cache_ops.hpp"
#include "media_processors/image/backends/transcoding_pipeline.hpp"
#include "utils/thumbnail_generator.hpp"
#include "core/grpc_server/full_res_cache_registry.hpp"
#include "media_processors/image/backends/raw_file_detector.hpp"
#include "search/text_search_engine.hpp"

#include <grpcpp/grpcpp.h>
#include <Poco/Logger.h>
#include <filesystem>
#include <fstream>
#include <cstdlib>

namespace MediaDedup {
namespace Core {

GrpcServerCore::GrpcServerCore() {}

GrpcServerCore::~GrpcServerCore() {
    stop();
}

void GrpcServerCore::start(const std::string& instance_dir,
                           std::shared_ptr<UnifiedObservableConfigManager> config_manager,
                           std::shared_ptr<DatabaseManager> database_manager,
                           std::shared_ptr<Orchestration::FilesManager> files_manager,
                           std::shared_ptr<ThreadPoolManager> thread_pool_manager,
                           std::shared_ptr<DiskCache> thumbnail_cache,
                           std::shared_ptr<DiskCache> transcoding_cache,
                           std::shared_ptr<Orchestration::DuplicateFinder> duplicate_finder,
                           std::shared_ptr<Orchestration::SchedulerService> scheduler_service,
                           std::function<void(bool)> on_pairing_changed,
                           std::function<void()> on_client_gone) {
    instance_dir_ = instance_dir;
    socket_path_ = (std::filesystem::path(instance_dir_) / "grpc.sock").string();
    cookie_path_ = (std::filesystem::path(instance_dir_) / "grpc.cookie").string();
    endpoint_ = "unix:" + socket_path_;
    stopping_ = std::make_shared<bool>(false);

    // BROKER-1: the instance directory is ours alone (it is keyed by pid), so
    // anything in it is a leftover of a previous process with the same pid.
    {
        std::error_code ec;
        std::filesystem::create_directories(instance_dir_, ec);
        std::filesystem::permissions(instance_dir_, std::filesystem::perms::owner_all,
                                     std::filesystem::perm_options::replace, ec);
        std::filesystem::remove(socket_path_, ec);
    }

    // Generate this instance's pairing secrets and publish the cookie to a 0600
    // file only the same OS user can read. Done before BuildAndStart so the
    // token is in place before any call is accepted.
    {
        std::string cookie = GrpcAuth::generateSecretHex();
        std::string token = GrpcAuth::generateSecretHex();
        {
            std::lock_guard<std::mutex> lk(GrpcAuth::authState().mutex);
            GrpcAuth::authState().pairing_cookie = cookie;
            GrpcAuth::authState().session_token = token;
            GrpcAuth::authState().session_held = false;
            GrpcAuth::authState().session_holder.clear();
            GrpcAuth::authState().shutting_down.store(false);
        }
        std::error_code ec;
        { std::ofstream ofs(cookie_path_, std::ios::trunc); ofs << cookie; }
        std::filesystem::permissions(cookie_path_,
            std::filesystem::perms::owner_read | std::filesystem::perms::owner_write,
            std::filesystem::perm_options::replace, ec);
        Poco::Logger::get("GrpcServerCore").information("Wrote gRPC pairing cookie to " + cookie_path_);
    }

    database_manager_ = database_manager; // CC-5 keep-alive for raw db_ members
    // The session hooks run on the gRPC handler thread of the Session stream.
    // A stream cancelled by our own stop() must not look like a departed
    // client, or shutdown would re-enter shutdown.
    std::shared_ptr<bool> stopping = stopping_;
    auto security_service = std::make_unique<SecurityServiceImpl>(
        [] {},
        [on_pairing_changed] {
            if (on_pairing_changed) on_pairing_changed(true);
        },
        [on_pairing_changed, on_client_gone, stopping] {
            if (*stopping) return;
            if (on_pairing_changed) on_pairing_changed(false);
            if (on_client_gone) on_client_gone();
        });
    auto config_service = std::make_unique<ConfigServiceImpl>(config_manager);
    std::shared_ptr<MediaDedup::FilesService> files_service = nullptr;
    if (files_manager) {
        files_service = files_manager->getFilesService();
    }
    auto media_service = std::make_unique<MediaLocationsServiceImpl>(
        files_service, thread_pool_manager, database_manager.get(), scheduler_service, duplicate_finder,
        config_manager && config_manager->getPropertyValue<bool>("media.face.enabled", false));
    text_search_engine_ = std::make_shared<TextSearchEngine>(config_manager, database_manager.get());
    auto duplicates_service = std::make_unique<DuplicatesServiceImpl>(database_manager.get(), text_search_engine_.get(), config_manager);
    auto advanced_settings_impl = std::make_unique<AdvancedSettingsServiceImpl>(database_manager, config_manager, thumbnail_cache, transcoding_cache, scheduler_service, thread_pool_manager);
    advanced_settings_impl->setAppDatabase(MediaDedup::Catalogue::Manager::instance().appDatabase()); // CAT-1: the theme is the app's
    std::unique_ptr<vurio::dedup::AdvancedSettingsService::Service> advanced_settings_service = std::move(advanced_settings_impl);
    auto media_streaming_service = std::make_unique<MediaServiceImpl>(config_manager, database_manager, thumbnail_cache, transcoding_cache, thread_pool_manager);
    auto adjustments_service = std::make_unique<AdjustmentsServiceImpl>(); // ADJ-1
    // CHAIN-1 (docs/todo_tool_chain.md §5.4): live preview sessions. The
    // base loader reuses the existing decode paths: the QHD preview when
    // the format needs one, the original (scaled decode) otherwise.
    auto preview_service = std::make_unique<PreviewServiceImpl>();
    auto recipes_service = std::make_unique<RecipesServiceImpl>(); // CHAIN-3
    auto catalogue_service = std::make_unique<CatalogueServiceImpl>(); // CAT-2
    if (files_manager)
        catalogue_service->setFiles(files_manager->getFilesService(), files_manager->getMediaProcessor(), database_manager); // CAT-4
    {
        auto cfg = config_manager;
        auto db_shared = database_manager;
        // FULLRES-1: a session built on the stand-in preview gives way to
        // the developed original the moment that is stored.
        ThumbnailGenerator::setDevelopedOriginalStoredHook([](const std::string& file_path) {
            MediaDedup::Adjustments::PreviewSessionManager::instance().release(file_path);
        });
        // A RAW's session stands on its developed original. The viewer has
        // it developed before any tool can be used, so normally it is in the
        // store; if it was evicted since, it is developed again here rather
        // than let the live frames run on the camera's embedded JPEG.
        auto prepare_cfg = cfg;
        const std::function<void(const std::string&)> develop_raw = [prepare_cfg](const std::string& file_path) {
            if (!MediaDedup::RawFileDetector::IsRawFile(file_path)) return;
            int timeout_ms = prepare_cfg
                ? prepare_cfg->getPropertyValue<int>("media.image.transcoding.timeoutMs", ThumbnailGenerator::DEFAULT_TIMEOUT_MS)
                : ThumbnailGenerator::DEFAULT_TIMEOUT_MS;
            ThumbnailGenerator::FullSizeRender developed;
            ThumbnailGenerator::renderFullSize(file_path, MediaDedup::Adjustments::RenderPlan::identity(), timeout_ms, developed);
        };
        MediaDedup::Adjustments::PreviewSessionManager::instance().setSessionPrepare(develop_raw);
        MediaDedup::Adjustments::PreviewSessionManager::instance().configure(
            cfg ? cfg->getPropertyValue<int>("media.adjustments.preview.sessions", 3) : 3,
            static_cast<size_t>(cfg ? cfg->getPropertyValue<int>("media.adjustments.preview.cacheBytes", 402653184) : 402653184),
            cfg ? cfg->getPropertyValue<int>("media.adjustments.preview.idleSeconds", 120) : 120,
            cfg ? cfg->getPropertyValue<int>("media.adjustments.preview.sessionSide", 2560) : 2560,
            [cfg, db_shared](const std::string& file_path, int max_side, MediaDedup::Adjustments::Size& base_full) -> cv::Mat {
                base_full = {};
                if (db_shared) {
                    if (auto row = MediaDedup::ScannedFilesOps::getByPath(*db_shared, file_path); row && row->exif_resolution) {
                        auto dims = MediaDedup::displayDimensionsFromExifResolution(*row->exif_resolution);
                        base_full = {static_cast<double>(dims.width), static_cast<double>(dims.height)};
                    }
                }
                // FULLRES-1: a RAW's live frames (and its masks and scene
                // signals) stand on the image developed from its sensor data,
                // the same one the full-size render runs the chain on — not
                // on the QHD preview, which is the camera's embedded JPEG
                // with the camera's own look. The viewer develops it before
                // any tool can be used; until it is in the store the preview
                // below stands in, and the session is dropped when it lands
                // (the hook above).
                if (MediaDedup::RawFileDetector::IsRawFile(file_path)) {
                    using MediaDedup::FullResLruCache;
                    if (auto developed = MediaDedup::Core::fullResCache().getFresh(
                            FullResLruCache::storeKey(file_path, 0), MediaDedup::Core::fullResSourceMtime(file_path), 0);
                        developed && !developed->develop_fallback) {
                        cv::Mat img = MediaDedup::Adjustments::ChainEngine::decodeBgr8(developed->temp_path, max_side);
                        if (!img.empty()) return img;
                    }
                }
                if (!TranscodingPipeline::NeedsQhdPreviewCache(file_path, cfg))
                    return MediaDedup::Adjustments::ChainEngine::decodeBgr8(file_path, max_side);
                if (db_shared) {
                    if (auto cached = MediaDedup::PreviewCacheOps::getPreview(*db_shared, file_path);
                        cached && std::filesystem::exists(cached->cached_path)) {
                        cv::Mat img = MediaDedup::Adjustments::ChainEngine::decodeBgr8(cached->cached_path, max_side);
                        if (!img.empty()) return img;
                    }
                }
                // No QHD preview yet: a 1024 px identity render stands in
                // until the preview exists (the viewer requests it anyway).
                Magick::Blob blob;
                if (!ThumbnailGenerator::generateToBlob(file_path, 1024, blob, 90)) return {};
                std::vector<uint8_t> bytes(static_cast<const uint8_t*>(blob.data()),
                                           static_cast<const uint8_t*>(blob.data()) + blob.length());
                return MediaDedup::Adjustments::ChainEngine::decodeBgr8(bytes);
            },
            [](const std::string& file_path) {
                return MediaDedup::Adjustments::AdjustmentStore::instance().documentJsonFor(file_path);
            });

        // CHAIN-5 (docs §5.6): detected masks — the same base decode, the
        // library's face boxes, a "mask" event when a detection lands.
        {
            using MediaDedup::Adjustments::MaskService;
            MaskService::Config mc;
            mc.enabled = cfg ? cfg->getPropertyValue<bool>("media.adjustments.masks.enabled", true) : true;
            mc.size = cfg ? cfg->getPropertyValue<int>("media.adjustments.masks.size", 1024) : 1024;
            std::string cache_root = MediaDedup::Catalogue::Manager::instance().paths().previews().string();
            mc.cache_dir = (std::filesystem::path(cache_root) / "masks").string();
            mc.models.prompt_model = cfg ? cfg->getPropertyValue<std::string>("media.adjustments.masks.promptModelPath", "models/clipseg-rd64-refined-q8.onnx") : "models/clipseg-rd64-refined-q8.onnx";
            mc.models.people_model = cfg ? cfg->getPropertyValue<std::string>("media.adjustments.masks.peopleModelPath", "models/selfie-segmentation.onnx") : "models/selfie-segmentation.onnx";
            mc.models.refine_encoder = cfg ? cfg->getPropertyValue<std::string>("media.adjustments.masks.refineEncoderPath", "models/slimsam-encoder.onnx") : "models/slimsam-encoder.onnx";
            mc.models.refine_decoder = cfg ? cfg->getPropertyValue<std::string>("media.adjustments.masks.refineDecoderPath", "models/slimsam-decoder.onnx") : "models/slimsam-decoder.onnx";
            mc.models.use_coreml = cfg ? cfg->getPropertyValue<bool>("media.adjustments.masks.useCoreML", false) : false;
            std::filesystem::path model_dir = std::filesystem::path(mc.models.prompt_model).parent_path();
            if (model_dir.empty()) model_dir = "models";
            mc.models.vocab_json = (model_dir / "vocab.json").string();
            mc.models.merges_txt = (model_dir / "merges.txt").string();
            MaskService::FaceLookup faces;
            if (db_shared) {
                faces = [db_shared](const std::string& file_path) {
                    std::vector<MediaDedup::Adjustments::MaskDetectors::FaceBox> boxes;
                    auto row = MediaDedup::ScannedFilesOps::getByPath(*db_shared, file_path);
                    if (!row) return boxes;
                    for (const auto& f : MediaDedup::FacesOps::listFacesForFile(*db_shared, row->id)) {
                        MediaDedup::Adjustments::MaskDetectors::FaceBox b;
                        b.x = f.bbox_x; b.y = f.bbox_y; b.w = f.bbox_w; b.h = f.bbox_h;
                        b.person_id = f.person_id; b.cluster_id = f.cluster_id;
                        boxes.push_back(b);
                    }
                    return boxes;
                };
            }
            MaskService::instance().configure(
                mc,
                [](const std::string& file_path, int max_side, MediaDedup::Adjustments::Size& base_full) {
                    return MediaDedup::Adjustments::PreviewSessionManager::instance().loadBase(file_path, max_side, base_full);
                },
                faces,
                [](const std::string& file_path) {
                    MediaDedup::MediaReadyBus::Event ev;
                    ev.file_path = file_path;
                    ev.media_type = "mask";
                    ev.success = true;
                    MediaDedup::MediaReadyBus::instance().publish(ev);
                });
        }

        // AUTO-1: Auto measures the same base decode. A RAW is developed
        // first: Auto on a photograph that is not open in the viewer (a
        // strip selection) would otherwise measure the camera's embedded
        // JPEG and correct the developed picture by it.
        MediaDedup::Adjustments::AutoEnhance::configure(
            [](const std::string& file_path, int max_side, MediaDedup::Adjustments::Size& base_full) {
                return MediaDedup::Adjustments::PreviewSessionManager::instance().loadBase(file_path, max_side, base_full);
            },
            develop_raw);

        // AUTO-2: the scene kinds, from the embedding the library keeps for
        // every photograph and the search's text model.
        MediaDedup::Adjustments::SceneKindService::instance().configure(
            [db_shared](const std::string& file_path, std::vector<float>& out) {
                return db_shared && MediaDedup::ImageArtifactsOps::embeddingFor(*db_shared, file_path, out);
            },
            [engine = text_search_engine_](const std::string& text, std::vector<float>& out) {
                return engine && engine->embedText(text, out);
            });
        MediaDedup::Adjustments::AutoEnhance::configureKinds([](const std::string& file_path) {
            MediaDedup::Adjustments::AutoEnhance::Kinds kinds;
            for (const auto& k : MediaDedup::Adjustments::SceneKindService::instance().kindsFor(file_path)) kinds.insert(k);
            return kinds;
        });

        // SPEC-1 (docs/todo_pipeline_spec.md): what a pipeline condition
        // reads as `source`, beyond the exposure the signals already carry.
        MediaDedup::Adjustments::Conditions::configure([db_shared](const std::string& file_path) {
            // CAP-1a: RAW or not is the file's own; the rest is the library's.
            nlohmann::json facts = nlohmann::json::object();
            facts["is_raw"] = MediaDedup::RawFileDetector::IsRawFile(file_path);
            if (!db_shared) return facts;
            auto row = MediaDedup::ScannedFilesOps::getByPath(*db_shared, file_path);
            if (!row) return facts;
            facts.update(MediaDedup::Adjustments::Conditions::sourceFacts(row->exif_resolution.value_or(""),
                                                                          row->exif_datetime.value_or("")));
            if (auto faces = MediaDedup::FacesOps::faceCount(*db_shared, row->id))
                facts["content"] = nlohmann::json{{"faces", static_cast<double>(*faces)}};
            if (row->exif_focal_length) facts["focal_length_mm"] = static_cast<double>(*row->exif_focal_length);
            if (row->exif_make) facts["camera_make"] = *row->exif_make;
            if (row->exif_model) facts["camera_model"] = *row->exif_model;
            if (row->exif_lens_model) facts["lens_model"] = *row->exif_lens_model;
            return facts;
        });

        // LOOK-4 (docs/todo_film_looks.md): scene signals — the same base
        // decode, the camera's exposure from the library's EXIF columns.
        MediaDedup::Adjustments::SignalService::instance().configure(
            [](const std::string& file_path, int max_side, MediaDedup::Adjustments::Size& base_full) {
                return MediaDedup::Adjustments::PreviewSessionManager::instance().loadBase(file_path, max_side, base_full);
            },
            [db_shared](const std::string& file_path) {
                MediaDedup::Adjustments::SceneSignals::Exposure e;
                if (!db_shared) return e;
                auto row = MediaDedup::ScannedFilesOps::getByPath(*db_shared, file_path);
                if (!row) return e;
                if (row->exif_iso) e.iso = static_cast<double>(*row->exif_iso);
                if (row->exif_exposure_time) e.shutter_seconds = static_cast<double>(*row->exif_exposure_time);
                if (row->exif_f_number) e.aperture = static_cast<double>(*row->exif_f_number);
                return e;
            },
            // The base loader above serves a quick identity render for a
            // RAW until its QHD preview is cached; that is a different
            // picture, so its reading is not kept.
            [cfg, db_shared](const std::string& file_path) {
                if (!TranscodingPipeline::NeedsQhdPreviewCache(file_path, cfg)) return false;
                if (!db_shared) return true;
                auto cached = MediaDedup::PreviewCacheOps::getPreview(*db_shared, file_path);
                return !(cached && std::filesystem::exists(cached->cached_path));
            });

        // CAP-1a (docs/todo_pipeline_spec.md §4.1): the condition values
        // that are measured only when a condition reads them. The same base
        // loader and the same stand-in rule as the signals. A detector that
        // is not installed gives no value (the condition's has() is false).
        {
            using MediaDedup::Adjustments::FactService;
            using MediaDedup::Adjustments::PictureFacts;
            namespace Detectors = MediaDedup::Adjustments::MaskDetectors;
            std::map<std::string, FactService::Source> sources;
            sources[PictureFacts::kSharpness] = {PictureFacts::kSharpnessSide,
                                                 [](const cv::Mat& base) { return PictureFacts::sharpness(base); }};
            // The prompt model's own response (a sigmoid, not stretched to
            // its peak as a mask is), so a picture with none reads as 0.
            sources[PictureFacts::kSky] = {PictureFacts::kContentSide, [](const cv::Mat& base) -> std::optional<double> {
                                               cv::Mat coverage;
                                               if (!Detectors::prompt(base, PictureFacts::kSkyPrompt, coverage)) return std::nullopt;
                                               return PictureFacts::share(coverage, PictureFacts::kSkyCoverage);
                                           }};
            // Not the people mask's model: it marks whatever stands in
            // front, an animal as readily as a person.
            sources[PictureFacts::kPeople] = {PictureFacts::kContentSide, [](const cv::Mat& base) -> std::optional<double> {
                                                  cv::Mat coverage;
                                                  if (!Detectors::prompt(base, PictureFacts::kPeoplePrompt, coverage)) return std::nullopt;
                                                  return PictureFacts::share(coverage, PictureFacts::kPeopleCoverage);
                                              }};
            // The platform's subject detector alone: it can say "none".
            sources[PictureFacts::kSubject] = {PictureFacts::kContentSide, [](const cv::Mat& base) -> std::optional<double> {
                                                   cv::Mat coverage;
                                                   if (!Detectors::platformSubject(base, coverage)) return std::nullopt;
                                                   return PictureFacts::share(coverage, PictureFacts::kSubjectCoverage);
                                               }};
            FactService::instance().configure(
                [](const std::string& file_path, int max_side, MediaDedup::Adjustments::Size& base_full) {
                    return MediaDedup::Adjustments::PreviewSessionManager::instance().loadBase(file_path, max_side, base_full);
                },
                std::move(sources),
                [cfg, db_shared](const std::string& file_path) {
                    if (!TranscodingPipeline::NeedsQhdPreviewCache(file_path, cfg)) return false;
                    if (!db_shared) return true;
                    auto cached = MediaDedup::PreviewCacheOps::getPreview(*db_shared, file_path);
                    return !(cached && std::filesystem::exists(cached->cached_path));
                },
                // AUTO-2: what Auto reads of the photograph and its regions,
                // from one look at it, and the scene kinds.
                {FactService::Bundle{PictureFacts::readingPaths(),
                                     [](const std::string& file_path) {
                                         return MediaDedup::Adjustments::AutoEnhance::readingsFor(file_path);
                                     }},
                 FactService::Bundle{PictureFacts::kindPaths(),
                                     [](const std::string& file_path) -> std::optional<std::map<std::string, double>> {
                                         const auto scores =
                                             MediaDedup::Adjustments::SceneKindService::instance().scoresFor(file_path);
                                         if (scores.empty()) return std::nullopt; // no embedding yet
                                         std::map<std::string, double> values;
                                         for (const auto& [id, margin] : scores)
                                             values[MediaDedup::Adjustments::SceneKinds::pathOf(id)] = margin >= 0 ? 1.0 : 0.0;
                                         return values;
                                     }}});
        }

        // CHAIN-6 (docs §8): export. Native-resolution base through the
        // existing decode paths; an "export" event closes every attempt.
        {
            using MediaDedup::Adjustments::Exporter;
            Exporter::Defaults defaults;
            defaults.format = cfg ? cfg->getPropertyValue<std::string>("media.adjustments.export.defaultFormat", "jpeg") : "jpeg";
            defaults.quality = cfg ? cfg->getPropertyValue<int>("media.adjustments.export.defaultQuality", 92) : 92;
            // CHAIN-7h: the optional AI finishing models.
            {
                MediaDedup::Adjustments::ExportModels::Models em;
                em.denoise_model = cfg ? cfg->getPropertyValue<std::string>("media.adjustments.export.denoiseModelPath", "models/nafnet-sidd-w32.onnx") : "models/nafnet-sidd-w32.onnx";
                em.upscale_model = cfg ? cfg->getPropertyValue<std::string>("media.adjustments.export.upscaleModelPath", "models/realesrgan-x2.onnx") : "models/realesrgan-x2.onnx";
                em.upscale_coreml = cfg ? cfg->getPropertyValue<bool>("media.adjustments.export.useCoreML", true) : true;
                MediaDedup::Adjustments::ExportModels::configure(em);
            }
            Exporter::instance().configure(
                defaults,
                [](const std::string& file_path) { return ThumbnailGenerator::decodeNativeBase(file_path); },
                [](const std::string& file_path, bool success, const std::string& error) {
                    MediaDedup::MediaReadyBus::Event ev;
                    ev.file_path = file_path;
                    ev.media_type = "export";
                    ev.success = success;
                    ev.error_message = error;
                    MediaDedup::MediaReadyBus::instance().publish(ev);
                });
        }
    }

    duplicate_finder_ = duplicate_finder; // CC-6: for callback teardown in stop()
    if (duplicate_finder) {
        // We use a raw pointer to the service because it's managed by services_ below;
        // stop() clears this callback before services_ teardown (CC-6).
        DuplicatesServiceImpl* dup_svc = duplicates_service.get();
        duplicate_finder->setGroupEventCallback([dup_svc](int group_id, bool is_new) {
            dup_svc->OnDuplicateGroupEvent(group_id, is_new);
        });
        duplicate_finder->setGroupsRebuiltCallback([dup_svc]() {
            dup_svc->OnGroupsRebuilt();
        });
    }

    grpc::ServerBuilder builder;
    // AR-4: the auth processor is attached to the server credentials so the
    // session check runs before ANY handler, for every present and future RPC.
    // Local (UDS) credentials, not insecure ones: identical wire format (no
    // TLS), but they carry a real security context, which is what makes
    // SetAuthMetadataProcessor work — on InsecureServerCredentials gRPC
    // aborts with "Not Supported" (verified empirically on gRPC 1.80).
    auto server_creds = grpc::experimental::LocalServerCredentials(UDS);
    server_creds->SetAuthMetadataProcessor(std::make_shared<GrpcAuth::SessionAuthProcessor>());
    builder.AddListeningPort(endpoint_, server_creds);
    // CATCHUP-7: a pipeline file may carry 3D colour tables (a 65-point one
    // is about 8 MB of text), so a request may be larger than gRPC's 4 MB.
    // The app reads up to this much in a reply already.
    builder.SetMaxReceiveMessageSize(64 * 1024 * 1024);
    // AR-4: bound the sync server's worker threads — previously unbounded,
    // so a thumbnail-scroll burst could spawn threads without limit.
    grpc::ResourceQuota quota("vurio-grpc");
    quota.SetMaxThreads(32);
    builder.SetResourceQuota(quota);
    builder.RegisterService(security_service.get());
    builder.RegisterService(config_service.get());
    builder.RegisterService(media_service.get());
    builder.RegisterService(duplicates_service.get());
    builder.RegisterService(advanced_settings_service.get());
    builder.RegisterService(media_streaming_service.get());
    builder.RegisterService(adjustments_service.get()); // ADJ-1
    builder.RegisterService(preview_service.get()); // CHAIN-1
    builder.RegisterService(recipes_service.get()); // CHAIN-3
    builder.RegisterService(catalogue_service.get()); // CAT-2
    
    services_.push_back(std::move(security_service));
    services_.push_back(std::move(config_service));
    services_.push_back(std::move(media_service));
    services_.push_back(std::move(duplicates_service));
    services_.push_back(std::move(advanced_settings_service));
    services_.push_back(std::move(media_streaming_service));
    services_.push_back(std::move(adjustments_service));
    services_.push_back(std::move(preview_service));
    services_.push_back(std::move(recipes_service));
    services_.push_back(std::move(catalogue_service));

    server_ = builder.BuildAndStart();

    // Restrict the socket to the owner so only the same OS user can connect.
    {
        std::error_code ec;
        std::filesystem::permissions(socket_path_,
            std::filesystem::perms::owner_read | std::filesystem::perms::owner_write,
            std::filesystem::perm_options::replace, ec);
    }

    Poco::Logger::get("GrpcServerCore").information("gRPC Server listening on " + endpoint_);
}

void GrpcServerCore::stop() {
    if (stopping_) *stopping_ = true;
    GrpcAuth::authState().shutting_down.store(true);
    // CC-6: detach the finder's callbacks BEFORE tearing down the service they
    // point at — a still-running dedup task could otherwise call into freed
    // memory during the shutdown drain window.
    if (duplicate_finder_) {
        duplicate_finder_->setGroupEventCallback(nullptr);
        duplicate_finder_->setGroupsRebuiltCallback(nullptr);
        duplicate_finder_.reset();
    }
    if (server_) {
        // CC-6: deadline — an un-deadlined Shutdown blocks until every RPC
        // returns; the 1 s-polling streams alone stall it, and a stuck unary
        // handler hangs shutdown forever. In-flight RPCs get 5 s, then are
        // cancelled.
        server_->Shutdown(std::chrono::system_clock::now() + std::chrono::seconds(5));
        server_.reset();
        services_.clear();
        // CHAIN-1: the preview session manager is process-wide and its base
        // loader captured the database and config handles at start(); drop
        // them with the server, or a later start() (and every test fixture
        // that reopens a database at the same path) finds the old one still
        // held open.
        MediaDedup::Adjustments::PreviewSessionManager::instance().reset();
        MediaDedup::Adjustments::MaskService::instance().reset(); // CHAIN-5: stop the detector worker
        MediaDedup::Adjustments::Exporter::instance().reset(); // CHAIN-6
        MediaDedup::Adjustments::SignalService::instance().reset(); // LOOK-4: lets go of the database
        MediaDedup::Adjustments::Conditions::configure(nullptr);    // SPEC-1: likewise
        MediaDedup::Adjustments::FactService::instance().reset();   // CAP-1a: likewise
        MediaDedup::Adjustments::SceneKindService::instance().reset(); // AUTO-2: likewise (the database, the text model)
        MediaDedup::Adjustments::AutoEnhance::configureKinds(nullptr);
        Poco::Logger::get("GrpcServerCore").information("gRPC Server stopped.");
    }
    if (!instance_dir_.empty()) {
        std::error_code ec;
        std::filesystem::remove_all(instance_dir_, ec);
        instance_dir_.clear();
    }
}
} // namespace Core
} // namespace MediaDedup
