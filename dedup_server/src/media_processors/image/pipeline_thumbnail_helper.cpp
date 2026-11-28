#include "media_processors/image/pipeline_thumbnail_helper.hpp"
#include "database/database_manager.hpp"
#include "database/thumbnail_cache_ops.hpp"
#include "filesmanager/disk_cache.hpp"
#include "config/unified_observable_config.hpp"
#include "utils/thumbnail_generator.hpp"
#include "adjustments/adjustment_store.hpp"
#include <Poco/Logger.h>
#include "core/media_ready_bus.hpp"
#include <Magick++.h>
#include <filesystem>
#include <chrono>
#include <sstream>
#include <iomanip>

namespace MediaDedup
{
    bool PipelineThumbnailHelper::generateThumbnail(const std::string &file_path,
                                                    DatabaseManager &db,
                                                    DiskCache &thumbnail_cache,
                                                    UnifiedObservableConfigManager &config_manager,
                                                    const std::string &transcoded_path)
    {
        Poco::Logger &logger = Poco::Logger::get("PipelineThumbnailHelper");

        try
        {
            // Check if pipeline thumbnail generation is enabled
            bool enabled = config_manager.getPropertyValue<bool>("thumbnail.pipeline.enabled", true);
            if (!enabled)
            {
                logger.debug("Pipeline thumbnail generation disabled, skipping: %s", file_path);
                return true; // Not an error, just disabled
            }

            // Get configuration
            int size = config_manager.getPropertyValue<int>("thumbnail.pipeline.size", 256);
            int quality = config_manager.getPropertyValue<int>("thumbnail.jpeg.quality", 85);
            bool only_if_missing = config_manager.getPropertyValue<bool>("thumbnail.pipeline.onlyIfMissing", true);

            // Validate size
            if (!ThumbnailGenerator::isValidSize(size))
            {
                logger.warning("Invalid pipeline thumbnail size %d, using closest valid size", size);
                size = ThumbnailGenerator::getClosestValidSize(size);
            }

            // Check if source file exists
            if (!std::filesystem::exists(file_path))
            {
                logger.warning("Source file not found for thumbnail generation: %s", file_path);
                return false;
            }

            // Skip thumbnail generation for cache files (transcoded intermediates)
            // These are temporary files and shouldn't have thumbnails generated
            std::filesystem::path file_path_obj(file_path);
            std::string parent_dir = file_path_obj.parent_path().filename().string();
            if (parent_dir == "cache" || file_path.find("/cache/") != std::string::npos)
            {
                logger.debug("Skipping thumbnail generation for cache file: %s", file_path);
                return true; // Not an error, just skip cache files
            }

            // ADJ-1: the file's edits; the pre-warm renders from the base
            // QHD preview when one exists, which is why crops are normalized.
            const Adjustments::RenderPlan plan = Adjustments::AdjustmentStore::instance().planFor(file_path);
            const int revision = plan.revision();

            // Check if thumbnail already exists (if configured to skip existing)
            if (only_if_missing && thumbnailExists(file_path, size, db, revision))
            {
                logger.debug("Thumbnail already exists, skipping generation: %s (size: %d)", file_path, size);
                return true;
            }

            // Unique filename for the thumbnail (THUMB-1: revision-qualified)
            std::string cache_filename = ThumbnailCacheOps::cacheFileName(file_path, size, revision);

            // Get source file modified time
            int64_t source_mtime = getFileModifiedTime(file_path);
            if (source_mtime == 0)
            {
                logger.warning("Failed to get modified time for: %s", file_path);
                return false;
            }

            // Generate thumbnail to blob using ThumbnailGenerator (handles all validation and error handling)
            Magick::Blob blob;
            // FULLRES-1: an edited file is rendered from the file itself
            // (its full-size look, a RAW's developed sensor data), never
            // from the transcoded QHD preview.
            std::string source_for_generation = (transcoded_path.empty() || !plan.isIdentity()) ? file_path : transcoded_path;
            int timeout_ms = config_manager.getPropertyValue<int>("media.image.transcoding.timeoutMs", ThumbnailGenerator::DEFAULT_TIMEOUT_MS);
            if (!ThumbnailGenerator::generateToBlob(source_for_generation, size, blob, quality, timeout_ms, plan))
            {
                logger.warning("Failed to generate thumbnail for: %s", file_path);
                return false;
            }

            // Create stream from blob and save to cache
            // Ensure we use the blob length, not string length (string might truncate at null bytes)
            std::string blob_data(static_cast<const char*>(blob.data()), blob.length());
            std::istringstream thumbnail_stream(blob_data);
            thumbnail_stream.clear(); // Clear any error flags
            thumbnail_stream.seekg(0, std::ios::beg); // Ensure stream is at beginning
            
            std::string final_cached_path;
            if (!thumbnail_cache.saveStreamToCache(thumbnail_stream, cache_filename, final_cached_path))
            {
                logger.error("Failed to save thumbnail stream to cache: %s", file_path);
                return false;
            }

            // Get thumbnail file size for database record (from blob length)
            int64_t thumb_size_bytes = blob.length();
            int64_t current_time = getCurrentTimestamp();

            // Store metadata in database
            ThumbnailCacheRecord record;
            record.source_path = file_path;
            record.cached_path = final_cached_path;
            record.thumbnail_size = size;
            record.render_revision = revision; // ADJ-1
            record.file_size_bytes = thumb_size_bytes;
            record.source_modified_at = source_mtime;
            record.created_at = current_time;
            record.last_accessed_at = current_time;

            bool db_success = ThumbnailCacheOps::upsertThumbnail(db, record);

            if (!db_success)
            {
                logger.warning("Failed to store thumbnail metadata in database for: %s", file_path);
                // Don't remove from cache, thumbnail is still valid
                return false;
            }

            logger.information("Successfully generated pipeline thumbnail: %s (size: %d, %s bytes)",
                               file_path, size, std::to_string(thumb_size_bytes));

            // AR-1: the dead WebSocket broadcast is gone (active_sockets_ is
            // always empty in production) — MediaReadyBus serves the live client.
            MediaReadyBus::instance().publish({file_path, "thumbnail", true, "", size});

            return true;
        }
        catch (const std::exception &e)
        {
            logger.error("Exception in pipeline thumbnail generation for %s: %s", file_path, e.what());
            return false;
        }
        catch (...)
        {
            logger.error("Unknown exception in pipeline thumbnail generation for: %s", file_path);
            return false;
        }
    }

    bool PipelineThumbnailHelper::thumbnailExists(const std::string &file_path,
                                                  int size,
                                                  DatabaseManager &db,
                                                  int render_revision)
    {
        try
        {
            auto cached = ThumbnailCacheOps::getThumbnail(db, file_path, size, render_revision);
            if (!cached.has_value())
            {
                return false;
            }

            // Check if source file has been modified
            int64_t source_mtime = getFileModifiedTime(file_path);
            if (source_mtime == 0 || cached->source_modified_at != source_mtime)
            {
                return false;
            }

            // Check if cached file still exists
            if (!std::filesystem::exists(cached->cached_path))
            {
                return false;
            }

            return true;
        }
        catch (...)
        {
            return false;
        }
    }

    int64_t PipelineThumbnailHelper::getFileModifiedTime(const std::string &file_path)
    {
        try
        {
            auto ftime = std::filesystem::last_write_time(file_path);
            auto sctp = std::chrono::time_point_cast<std::chrono::system_clock::duration>(
                ftime - std::filesystem::file_time_type::clock::now() + std::chrono::system_clock::now());
            return std::chrono::system_clock::to_time_t(sctp);
        }
        catch (...)
        {
            return 0;
        }
    }

    int64_t PipelineThumbnailHelper::getCurrentTimestamp()
    {
        return std::chrono::duration_cast<std::chrono::seconds>(
                   std::chrono::system_clock::now().time_since_epoch())
            .count();
    }

} // namespace MediaDedup
