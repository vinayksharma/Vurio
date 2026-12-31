#include "database/thumbnail_cache_ops.hpp"
#include "database/database_manager.hpp"
#include "database/db_retry.hpp"
#include "database/sql_constants.hpp"
#include "database/user_settings_ops.hpp"
#include "filesmanager/disk_cache.hpp"
#include <cctype>
#include <chrono>
#include <filesystem>
#include <unordered_map>
#include <Poco/Logger.h>
#include <Poco/Data/Session.h>
#include <Poco/Data/Statement.h>
#include <Poco/Data/RecordSet.h>
#include <functional>
#include <algorithm>

using Poco::Data::Session;
using Poco::Data::Statement;
using Poco::Data::Keywords::into;
using Poco::Data::Keywords::now;
using Poco::Data::Keywords::use;

namespace MediaDedup
{
    bool ThumbnailCacheOps::ensureTable(DatabaseManager &db)
    {
        try
        {
            auto lease = db.acquireSessionLease();
            Session &sess = lease.get();

            // THUMB-1 migration: a table from before render_revision existed
            // cannot be widened in place (the UNIQUE constraint needs a
            // rebuild), and for a CACHE table "schema changed" legitimately
            // means "cache invalidated" — so drop and recreate. The rows it
            // discards point at files the user removes with Advanced -> Clear
            // image caches (docs/todo_aspect_ratio_thumbnails.md §9.1). One-time:
            // the guard is the old shape itself.
            {
                int table_exists = 0;
                sess << "SELECT COUNT(*) FROM sqlite_master WHERE type='table' AND name='thumbnail_cache'",
                    into(table_exists), now;
                if (table_exists > 0)
                {
                    int has_revision = 0;
                    sess << std::string(SQL::kThumbnailCacheHasRenderRevision), into(has_revision), now;
                    if (has_revision == 0)
                    {
                        int old_rows = 0;
                        sess << "SELECT COUNT(*) FROM thumbnail_cache", into(old_rows), now;
                        Poco::Logger::get("ThumbnailCacheOps").information(
                            "thumbnail_cache predates render_revision; dropping and recreating it (%d cached rows invalidated)",
                            old_rows);
                        sess << std::string(SQL::kDropThumbnailCacheTable), now;
                    }
                }
            }

            // Create table
            sess << std::string(SQL::kCreateThumbnailCacheTable), now;

            // Create indices
            sess << std::string(SQL::kCreateThumbnailCacheIndexSourcePath), now;
            sess << std::string(SQL::kCreateThumbnailCacheIndexSourceModified), now;
            sess << std::string(SQL::kCreateThumbnailCacheIndexLastAccessed), now;

            // ADJ-1: VURIO_BEST_THUMB_SUBQUERY correlates on image_adjustments
            // for the file's current revision, so the table must exist
            // wherever thumbnail_cache is queried (ScannedFilesOps::ensureTable
            // creates it too; both are idempotent).
            sess << std::string(SQL::kCreateImageAdjustmentsTable), now;
            sess << std::string(SQL::kCreateImageAdjustmentsIndexLocation), now;

            Poco::Logger::get("ThumbnailCacheOps").debug("Thumbnail cache table and indices ensured");
            return true;
        }
        catch (const std::exception &e)
        {
            Poco::Logger::get("ThumbnailCacheOps").error("Failed to ensure thumbnail_cache table: %s", std::string(e.what()));
            return false;
        }
    }

    std::string ThumbnailCacheOps::cacheFileName(const std::string &source_path, int size, int render_revision)
    {
        // "<hash>_<size>_r<revision>.jpg" — two revisions of one file must
        // never collide on disk (THUMB-1 §4.2(b)).
        return std::to_string(std::hash<std::string>{}(source_path)) + "_" + std::to_string(size) +
               "_r" + std::to_string(render_revision) + ".jpg";
    }

    std::optional<ThumbnailCacheRecord> ThumbnailCacheOps::getThumbnail(DatabaseManager &db,
                                                                        const std::string &source_path,
                                                                        int size,
                                                                        int render_revision)
    {
        try
        {
            auto lease = db.acquireSessionLease();
            Session &sess = lease.get();
            Statement stmt(sess);

            ThumbnailCacheRecord record;
            std::string src = source_path;
            int sz = size;
            int rev = render_revision;

            stmt << std::string(SQL::kSelectThumbnailByPath),
                into(record.id),
                into(record.source_path),
                into(record.cached_path),
                into(record.thumbnail_size),
                into(record.render_revision),
                into(record.file_size_bytes),
                into(record.source_modified_at),
                into(record.created_at),
                into(record.last_accessed_at),
                use(src),
                use(sz),
                use(rev);

            if (stmt.execute() > 0)
            {
                Poco::Logger::get("ThumbnailCacheOps").debug("Found cached thumbnail for: %s (size: %d)", source_path, size);
                return record;
            }

            return std::nullopt;
        }
        catch (const std::exception &e)
        {
            Poco::Logger::get("ThumbnailCacheOps").error("Exception in getThumbnail: %s", std::string(e.what()));
            return std::nullopt;
        }
    }

    std::vector<ThumbnailCacheRecord> ThumbnailCacheOps::listForPath(DatabaseManager &db, const std::string &source_path)
    {
        std::vector<ThumbnailCacheRecord> out;
        try
        {
            auto lease = db.acquireSessionLease();
            Session &sess = lease.get();
            Statement stmt(sess);
            std::string src = source_path;
            stmt << std::string(SQL::kSelectThumbnailsForPath), use(src);
            stmt.execute();
            Poco::Data::RecordSet rs(stmt);
            bool more = rs.moveFirst();
            while (more)
            {
                ThumbnailCacheRecord r;
                r.id = rs[0].convert<int>();
                r.source_path = rs[1].convert<std::string>();
                r.cached_path = rs[2].convert<std::string>();
                r.thumbnail_size = rs[3].convert<int>();
                r.render_revision = rs[4].convert<int>();
                r.file_size_bytes = rs[5].convert<int64_t>();
                r.source_modified_at = rs[6].convert<int64_t>();
                r.created_at = rs[7].convert<int64_t>();
                r.last_accessed_at = rs[8].convert<int64_t>();
                out.push_back(std::move(r));
                more = rs.moveNext();
            }
        }
        catch (const std::exception &e)
        {
            Poco::Logger::get("ThumbnailCacheOps").error("Exception in listForPath: %s", std::string(e.what()));
        }
        return out;
    }

    std::optional<ThumbnailCacheRecord> ThumbnailCacheOps::getBestFitThumbnail(DatabaseManager &db,
                                                                        const std::string &source_path,
                                                                        int min_size,
                                                                        bool *lookup_failed,
                                                                        int render_revision)
    {
        if (lookup_failed)
            *lookup_failed = false;
        try
        {
            auto lease = db.acquireSessionLease();
            Session &sess = lease.get();
            Statement stmt(sess);

            ThumbnailCacheRecord record;
            std::string src = source_path;
            int sz = min_size;
            int rev = render_revision;

            stmt << std::string(SQL::kSelectBestFitThumbnail),
                into(record.id),
                into(record.source_path),
                into(record.cached_path),
                into(record.thumbnail_size),
                into(record.render_revision),
                into(record.file_size_bytes),
                into(record.source_modified_at),
                into(record.created_at),
                into(record.last_accessed_at),
                use(src),
                use(sz),
                use(rev);

            if (stmt.execute() > 0)
            {
                Poco::Logger::get("ThumbnailCacheOps").debug("Found best fit thumbnail for: %s (requested min_size: %d, actual: %d)", source_path, min_size, record.thumbnail_size);
                return record;
            }

            return std::nullopt;
        }
        catch (const std::exception &e)
        {
            Poco::Logger::get("ThumbnailCacheOps").error("Exception in getBestFitThumbnail: %s", std::string(e.what()));
            if (lookup_failed)
                *lookup_failed = true;
            return std::nullopt;
        }
    }

    bool ThumbnailCacheOps::upsertThumbnail(DatabaseManager &db, const ThumbnailCacheRecord &record)
    {
        // Losing this write means the generated thumbnail exists on disk with
        // no row pointing at it, so the next request misses the cache and
        // regenerates it — forever. Ride out the contention instead.
        return DbRetry::withBusyRetry("ThumbnailCacheOps", "upsertThumbnail", [&]() {
            auto lease = db.acquireSessionLease();
            Session &sess = lease.get();
            Statement stmt(sess);

            std::string src = record.source_path;
            std::string cached = record.cached_path;
            int sz = record.thumbnail_size;
            int rev = record.render_revision;
            int64_t fsize = record.file_size_bytes;
            int64_t mod = record.source_modified_at;
            int64_t created = record.created_at;
            int64_t accessed = record.last_accessed_at;

            stmt << std::string(SQL::kUpsertThumbnailCache),
                use(src),
                use(cached),
                use(sz),
                use(rev),
                use(fsize),
                use(mod),
                use(created),
                use(accessed),
                now;

            Poco::Logger::get("ThumbnailCacheOps").debug("Upserted thumbnail cache entry: %s (size: %d)", record.source_path, sz);
        });
    }

    bool ThumbnailCacheOps::updateAccessTime(DatabaseManager &db,
                                             const std::string &source_path,
                                             int size,
                                             int64_t timestamp,
                                             int render_revision)
    {
        try
        {
            auto lease = db.acquireSessionLease();
            Session &sess = lease.get();
            Statement stmt(sess);

            int64_t ts = timestamp;
            std::string src = source_path;
            int sz = size;
            int rev = render_revision;

            stmt << std::string(SQL::kUpdateThumbnailAccessTime),
                use(ts),
                use(src),
                use(sz),
                use(rev),
                now;

            return true;
        }
        catch (const std::exception &e)
        {
            Poco::Logger::get("ThumbnailCacheOps").error("Exception in updateAccessTime: %s", std::string(e.what()));
            return false;
        }
    }

    bool ThumbnailCacheOps::deleteThumbnail(DatabaseManager &db,
                                            const std::string &source_path,
                                            int size,
                                            int render_revision)
    {
        try
        {
            auto lease = db.acquireSessionLease();
            Session &sess = lease.get();
            Statement stmt(sess);

            std::string src = source_path;

            if (size == 0)
            {
                // Delete all sizes for this path
                stmt << std::string(SQL::kDeleteThumbnailByPath), use(src), now;
                Poco::Logger::get("ThumbnailCacheOps").debug("Deleted all thumbnail entries for: %s", source_path);
            }
            else
            {
                // Delete specific size
                int sz = size;
                int rev = render_revision;
                stmt << std::string(SQL::kDeleteThumbnailByPathAndSize), use(src), use(sz), use(rev), now;
                Poco::Logger::get("ThumbnailCacheOps").debug("Deleted thumbnail entry for: %s (size: %d)", source_path, size);
            }

            return true;
        }
        catch (const std::exception &e)
        {
            Poco::Logger::get("ThumbnailCacheOps").error("Exception in deleteThumbnail: %s", std::string(e.what()));
            return false;
        }
    }

    int ThumbnailCacheOps::deleteStaleEntries(DatabaseManager &db, int64_t before_timestamp)
    {
        try
        {
            auto lease = db.acquireSessionLease();
            Session &sess = lease.get();
            int64_t ts = before_timestamp;

            // Count, then delete. (This used to run the SELECT twice and
            // delete nothing, always reporting 0.)
            int count = 0;
            sess << "SELECT COUNT(*) FROM thumbnail_cache WHERE source_modified_at < ?", into(count), use(ts), now;
            if (count > 0)
                sess << "DELETE FROM thumbnail_cache WHERE source_modified_at < ?", use(ts), now;

            Poco::Logger::get("ThumbnailCacheOps").information("Deleted %d stale thumbnail entries", count);
            return count;
        }
        catch (const std::exception &e)
        {
            Poco::Logger::get("ThumbnailCacheOps").error("Exception in deleteStaleEntries: %s", std::string(e.what()));
            return 0;
        }
    }

    int ThumbnailCacheOps::getCount(DatabaseManager &db)
    {
        try
        {
            auto lease = db.acquireSessionLease();
            Session &sess = lease.get();

            int count = 0;
            sess << std::string(SQL::kCountThumbnailCache), into(count), now;

            return count;
        }
        catch (const std::exception &e)
        {
            Poco::Logger::get("ThumbnailCacheOps").error("Exception in getCount: %s", std::string(e.what()));
            return 0;
        }
    }

    bool ThumbnailCacheOps::clearCache(DatabaseManager &db)
    {
        try
        {
            auto lease = db.acquireSessionLease();
            Session &sess = lease.get();

            sess << "DELETE FROM thumbnail_cache", now;
            
            Poco::Logger::get("ThumbnailCacheOps").information("Cleared all entries from thumbnail cache");
            return true;
        }
        catch (const std::exception &e)
        {
            Poco::Logger::get("ThumbnailCacheOps").error("Exception in clearCache: %s", std::string(e.what()));
            return false;
        }
    }

    bool ThumbnailCacheOps::updateCacheLocation(DatabaseManager &db, const std::string &old_base_path, const std::string &new_base_path)
    {
        try
        {
            auto lease = db.acquireSessionLease();
            Session &sess = lease.get();
            Statement stmt(sess);

            std::string old_path = old_base_path;
            std::string new_path = new_base_path;
            
            // Ensure paths end with a separator so we don't accidentally match partial paths
            // e.g. /data/cache vs /data/cache_old
            if (!old_path.empty() && old_path.back() != '/' && old_path.back() != '\\') old_path += '/';
            if (!new_path.empty() && new_path.back() != '/' && new_path.back() != '\\') new_path += '/';

            stmt << std::string(SQL::kUpdateThumbnailCacheLocation), 
                Poco::Data::Keywords::use(old_path), 
                Poco::Data::Keywords::use(new_path), 
                Poco::Data::Keywords::use(old_path),
                Poco::Data::Keywords::now;

            Poco::Logger::get("ThumbnailCacheOps").information("Updated thumbnail cache locations from %s to %s", old_base_path, new_base_path);
            return true;
        }
        catch (const std::exception &e)
        {
            Poco::Logger::get("ThumbnailCacheOps").error("Exception in updateCacheLocation: %s", std::string(e.what()));
            return false;
        }
    }


    std::vector<std::string> ThumbnailCacheOps::purgeSizeZeroThumbnails(DatabaseManager &db)
    {
        std::vector<std::string> paths;
        try
        {
            auto lease = db.acquireSessionLease();
            Session &sess = lease.get();
            {
                Statement sel(sess);
                sel << "SELECT cached_path FROM thumbnail_cache WHERE thumbnail_size = 0", into(paths), now;
            }
            if (!paths.empty())
            {
                Statement del(sess);
                del << "DELETE FROM thumbnail_cache WHERE thumbnail_size = 0", now;
            }
        }
        catch (const std::exception &e)
        {
            Poco::Logger::get("ThumbnailCacheOps").error("purgeSizeZeroThumbnails failed: %s", std::string(e.what()));
        }
        return paths;
    }

    std::vector<std::string> ThumbnailCacheOps::lruCachedPaths(DatabaseManager &db, int limit)
    {
        std::vector<std::string> paths;
        try
        {
            auto lease = db.acquireSessionLease();
            Session &sess = lease.get();
            Statement stmt(sess);
            stmt << "SELECT cached_path FROM thumbnail_cache ORDER BY last_accessed_at ASC LIMIT ?",
                into(paths), use(limit), now;
        }
        catch (const std::exception &e)
        {
            Poco::Logger::get("ThumbnailCacheOps").error("lruCachedPaths failed: %s", std::string(e.what()));
        }
        return paths;
    }

    bool ThumbnailCacheOps::deleteByCachedPaths(DatabaseManager &db, const std::vector<std::string> &cached_paths)
    {
        if (cached_paths.empty())
            return true;
        try
        {
            auto lease = db.acquireSessionLease();
            Session &sess = lease.get();
            constexpr std::size_t kChunk = 500;
            for (std::size_t start = 0; start < cached_paths.size(); start += kChunk)
            {
                std::vector<std::string> chunk(cached_paths.begin() + start,
                                               cached_paths.begin() + std::min(cached_paths.size(), start + kChunk));
                std::string placeholders;
                for (std::size_t i = 0; i < chunk.size(); ++i)
                    placeholders += i ? ",?" : "?";
                Statement stmt(sess);
                stmt << "DELETE FROM thumbnail_cache WHERE cached_path IN (" + placeholders + ")";
                for (auto &p : chunk)
                    stmt, use(p);
                stmt.execute();
            }
            return true;
        }
        catch (const std::exception &e)
        {
            Poco::Logger::get("ThumbnailCacheOps").error("deleteByCachedPaths failed: %s", std::string(e.what()));
            return false;
        }
    }

    std::vector<CachedThumbnailRef> ThumbnailCacheOps::parseCachedThumbnailList(const std::string &encoded)
    {
        std::vector<CachedThumbnailRef> refs;
        if (encoded.empty())
            return refs;
        std::size_t start = 0;
        while (start <= encoded.size())
        {
            std::size_t end = encoded.find('\x1f', start);
            if (end == std::string::npos)
                end = encoded.size();
            std::string entry = encoded.substr(start, end - start);
            std::size_t colon = entry.find(':');
            if (colon != std::string::npos && colon > 0 && colon + 1 < entry.size())
            {
                try
                {
                    int size = std::stoi(entry.substr(0, colon));
                    if (size > 0)
                        refs.push_back({entry.substr(colon + 1), size});
                }
                catch (...)
                {
                    // Not an int prefix — skip the entry.
                }
            }
            if (end == encoded.size())
                break;
            start = end + 1;
        }
        std::sort(refs.begin(), refs.end(),
                  [](const CachedThumbnailRef &a, const CachedThumbnailRef &b) { return a.size < b.size; });
        return refs;
    }

    std::string ThumbnailCacheOps::bestFitPath(const std::vector<CachedThumbnailRef> &refs, int target)
    {
        // refs are size-ascending: the first >= target is the smallest cover;
        // otherwise the last (largest) one is the best smaller fallback.
        for (const auto &ref : refs)
            if (ref.size >= target)
                return ref.path;
        return refs.empty() ? std::string() : refs.back().path;
    }

    // ---- PREVIEW-1: retire pictures made from a RAW's embedded JPEG ------

    ThumbnailCacheOps::RetiredRawPictures ThumbnailCacheOps::retireEmbeddedRawPictures(
        DatabaseManager &db, const std::vector<std::string> &raw_extensions, DiskCache *thumbnails,
        DiskCache *previews, const std::function<bool(const std::string &)> &source_reachable)
    {
        RetiredRawPictures out;
        Poco::Logger &logger = Poco::Logger::get("ThumbnailCacheOps");
        static const char *kSinceKey = "preview.raw_developed_since";
        try
        {
            std::string stored;
            if (!UserSettingsOps::get(db, kSinceKey, stored) || stored.empty())
            {
                const auto now = std::chrono::duration_cast<std::chrono::seconds>(
                                     std::chrono::system_clock::now().time_since_epoch())
                                     .count();
                stored = std::to_string(now);
                if (!UserSettingsOps::upsert(db, kSinceKey, stored))
                    return out; // no mark, nothing can be told apart: try at the next start
            }
            const int64_t since = std::stoll(stored);

            // RAW by extension: the sources are not opened here (many are on
            // drives that should not be woken for a look at their headers).
            std::string is_raw;
            for (const std::string &ext : raw_extensions)
                if (std::all_of(ext.begin(), ext.end(), [](unsigned char c) { return std::isalnum(c); }))
                    is_raw += (is_raw.empty() ? "" : " OR ") + std::string("lower(source_path) LIKE '%.") + ext + "'";
            if (is_raw.empty())
                return out;

            struct Row { std::string source, cached; };
            auto read = [&](const std::string &table, const std::string &extra) {
                std::vector<Row> rows;
                auto lease = db.acquireSessionLease();
                Session &sess = lease.get();
                int64_t before = since;
                Statement stmt(sess);
                stmt << "SELECT source_path, cached_path FROM " + table + " WHERE created_at < ?" + extra +
                            " AND (" + is_raw + ")",
                    use(before);
                stmt.execute();
                Poco::Data::RecordSet rs(stmt);
                for (bool more = rs.moveFirst(); more; more = rs.moveNext())
                    rows.push_back({rs[0].convert<std::string>(), rs[1].convert<std::string>()});
                return rows;
            };

            std::unordered_map<std::string, bool> reachable;
            auto isReachable = [&](const std::string &source) {
                auto it = reachable.find(source);
                if (it != reachable.end())
                    return it->second;
                bool ok = false;
                if (source_reachable)
                    ok = source_reachable(source);
                else
                {
                    std::error_code ec;
                    ok = std::filesystem::exists(source, ec);
                }
                reachable.emplace(source, ok);
                return ok;
            };
            auto retire = [&](const std::vector<Row> &rows, DiskCache *cache) {
                std::vector<std::string> gone;
                for (const Row &row : rows)
                {
                    if (!isReachable(row.source))
                        continue;
                    if (!(cache && cache->deleteFromCache(row.cached)))
                    {
                        std::error_code ec;
                        std::filesystem::remove(row.cached, ec);
                    }
                    gone.push_back(row.cached);
                }
                return gone;
            };

            const auto thumbs = retire(read("thumbnail_cache", " AND render_revision = 0"), thumbnails);
            if (deleteByCachedPaths(db, thumbs))
                out.thumbnails = static_cast<int>(thumbs.size());
            const auto views = retire(read("preview_cache", ""), previews);
            {
                // As PreviewCacheOps::deleteByCachedPaths, kept here so this
                // file needs nothing the smaller test programs do not link.
                auto lease = db.acquireSessionLease();
                Session &sess = lease.get();
                for (const std::string &path : views)
                {
                    std::string cached = path;
                    Statement stmt(sess);
                    stmt << "DELETE FROM preview_cache WHERE cached_path = ?", use(cached), now;
                }
                out.previews = static_cast<int>(views.size());
            }
            for (const auto &entry : reachable)
                if (!entry.second)
                    out.unreachable++;

            if (out.thumbnails > 0 || out.previews > 0 || out.unreachable > 0)
                logger.information("RAW pictures made from embedded previews retired: %d thumbnail(s), %d "
                                   "preview(s); %d file(s) unreachable, kept for a later start",
                                   out.thumbnails, out.previews, out.unreachable);
        }
        catch (const std::exception &e)
        {
            logger.error("retireEmbeddedRawPictures: %s", std::string(e.what()));
        }
        return out;
    }


} // namespace MediaDedup
