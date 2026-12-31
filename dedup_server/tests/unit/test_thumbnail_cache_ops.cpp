// THUMB-1 (docs/todo_aspect_ratio_thumbnails.md §4.2(b), §10): the render
// revision is part of a cached thumbnail's identity. Three guarantees:
//   (a) rows with the same (source_path, thumbnail_size) and different
//       render_revision coexist, and every revision-keyed lookup returns only
//       revision 0 today;
//   (b) upsertThumbnail succeeds and updates in place when called twice with
//       the same key — the ON CONFLICT target must name the UNIQUE constraint
//       exactly, and that only fails at RUNTIME if the two drift apart;
//   (c) ensureTable against a database holding the OLD two-column-unique
//       table drops and recreates it (the migration path).

#include <gtest/gtest.h>
#include <Poco/Data/Session.h>
#include <Poco/Data/Statement.h>
#include <algorithm>
#include <ctime>
#include <filesystem>
#include <string>
#include <vector>

#include "database/database_manager.hpp"
#include "database/sql_constants.hpp"
#include "database/thumbnail_cache_ops.hpp"
#include "database/preview_cache_ops.hpp"
#include "database/user_settings_ops.hpp"
#include "media_processors/image/backends/raw_demosaic_renderer.hpp"
#include <fstream>
#include <set>

using namespace MediaDedup;
using Poco::Data::Keywords::into;
using Poco::Data::Keywords::now;

class ThumbnailCacheOpsTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        db_path_ = (std::filesystem::temp_directory_path() /
                    ("mds_thumbnail_cache_ops_" + std::to_string(std::time(nullptr)) + ".sqlite"))
                       .string();
        std::filesystem::remove(db_path_);
        db_ = std::make_unique<DatabaseManager>(db_path_);
        ASSERT_TRUE(db_->initialize());
    }
    void TearDown() override
    {
        db_.reset();
        std::filesystem::remove(db_path_);
    }

    ThumbnailCacheRecord record(const std::string &src, int size, int revision, const std::string &cached)
    {
        ThumbnailCacheRecord r;
        r.source_path = src;
        r.thumbnail_size = size;
        r.render_revision = revision;
        r.cached_path = cached;
        r.file_size_bytes = 100;
        r.source_modified_at = 1;
        r.created_at = 2;
        r.last_accessed_at = 3;
        return r;
    }

    int rowCount()
    {
        auto lease = db_->acquireSessionLease();
        int n = 0;
        lease.get() << "SELECT COUNT(*) FROM thumbnail_cache", into(n), now;
        return n;
    }

    int hasRenderRevisionColumn()
    {
        auto lease = db_->acquireSessionLease();
        int n = 0;
        lease.get() << std::string(SQL::kThumbnailCacheHasRenderRevision), into(n), now;
        return n;
    }

    std::string db_path_;
    std::unique_ptr<DatabaseManager> db_;
};

TEST_F(ThumbnailCacheOpsTest, RevisionsCoexistAndLookupsReturnRevisionZero)
{
    ASSERT_TRUE(ThumbnailCacheOps::ensureTable(*db_));

    ASSERT_TRUE(ThumbnailCacheOps::upsertThumbnail(*db_, record("/media/a.jpg", 256, 0, "/cache/a_256_r0.jpg")));
    ASSERT_TRUE(ThumbnailCacheOps::upsertThumbnail(*db_, record("/media/a.jpg", 256, 1, "/cache/a_256_r1.jpg")));
    EXPECT_EQ(rowCount(), 2) << "same (path,size), different revision -> two rows";

    auto exact = ThumbnailCacheOps::getThumbnail(*db_, "/media/a.jpg", 256);
    ASSERT_TRUE(exact.has_value());
    EXPECT_EQ(exact->cached_path, "/cache/a_256_r0.jpg");
    EXPECT_EQ(exact->render_revision, 0);

    auto best = ThumbnailCacheOps::getBestFitThumbnail(*db_, "/media/a.jpg", 128);
    ASSERT_TRUE(best.has_value());
    EXPECT_EQ(best->cached_path, "/cache/a_256_r0.jpg");
    EXPECT_EQ(best->render_revision, 0);

    // The VURIO_BEST_THUMB_SUBQUERY used by the list queries filters too.
    {
        auto lease = db_->acquireSessionLease();
        std::string path;
        lease.get() << "SELECT " VURIO_BEST_THUMB_SUBQUERY("'/media/a.jpg'"), into(path), now;
        // STRIP-2: the column is now the encoded list of every revision-0
        // bucket; the revision-1 row must not appear in it.
        auto refs = ThumbnailCacheOps::parseCachedThumbnailList(path);
        ASSERT_EQ(refs.size(), 1u);
        EXPECT_EQ(refs[0].size, 256);
        EXPECT_EQ(refs[0].path, "/cache/a_256_r0.jpg");
        EXPECT_EQ(ThumbnailCacheOps::bestFitPath(refs, 256), "/cache/a_256_r0.jpg");
    }

    // A file that only has a revision-1 row is a miss at revision 0.
    ASSERT_TRUE(ThumbnailCacheOps::upsertThumbnail(*db_, record("/media/b.jpg", 256, 1, "/cache/b_256_r1.jpg")));
    EXPECT_FALSE(ThumbnailCacheOps::getThumbnail(*db_, "/media/b.jpg", 256).has_value());
    EXPECT_FALSE(ThumbnailCacheOps::getBestFitThumbnail(*db_, "/media/b.jpg", 128).has_value());

    // deleteThumbnail(path, size) is revision-keyed; deleteThumbnail(path) is not.
    ASSERT_TRUE(ThumbnailCacheOps::deleteThumbnail(*db_, "/media/a.jpg", 256));
    EXPECT_EQ(rowCount(), 2) << "only the revision-0 row of a.jpg went";
    ASSERT_TRUE(ThumbnailCacheOps::deleteThumbnail(*db_, "/media/a.jpg"));
    EXPECT_EQ(rowCount(), 1) << "all revisions of a.jpg went";
}

// ADJ-1: the subquery follows the file's CURRENT revision from
// image_adjustments — an edited file's list rows carry its edited buckets
// and never a pre-edit one.
TEST_F(ThumbnailCacheOpsTest, BestThumbSubqueryFollowsTheFilesRevision)
{
    ASSERT_TRUE(ThumbnailCacheOps::ensureTable(*db_));
    ASSERT_TRUE(ThumbnailCacheOps::upsertThumbnail(*db_, record("/media/a.jpg", 256, 0, "/cache/a_256_r0.jpg")));
    ASSERT_TRUE(ThumbnailCacheOps::upsertThumbnail(*db_, record("/media/a.jpg", 512, 77, "/cache/a_512_r77.jpg")));
    {
        auto lease = db_->acquireSessionLease();
        lease.get() << "INSERT INTO image_adjustments(file_path, location_key, render_revision, document, sidecar_path, "
                       "sidecar_mtime, updated_at) VALUES('/media/a.jpg', 'mediaLocation:x', 77, '{}', '/media/a.jpg.vurio.json', 1, 1)",
            now;
    }
    auto lease = db_->acquireSessionLease();
    std::string encoded;
    lease.get() << "SELECT " VURIO_BEST_THUMB_SUBQUERY("'/media/a.jpg'"), into(encoded), now;
    auto refs = ThumbnailCacheOps::parseCachedThumbnailList(encoded);
    ASSERT_EQ(refs.size(), 1u);
    EXPECT_EQ(refs[0].size, 512);
    EXPECT_EQ(refs[0].path, "/cache/a_512_r77.jpg");

    // Revision-keyed lookups take the revision explicitly.
    EXPECT_TRUE(ThumbnailCacheOps::getBestFitThumbnail(*db_, "/media/a.jpg", 128, nullptr, 77).has_value());
    EXPECT_EQ(ThumbnailCacheOps::getBestFitThumbnail(*db_, "/media/a.jpg", 128, nullptr, 77)->cached_path, "/cache/a_512_r77.jpg");
    EXPECT_EQ(ThumbnailCacheOps::listForPath(*db_, "/media/a.jpg").size(), 2u);
}

TEST_F(ThumbnailCacheOpsTest, UpsertTwiceUpdatesInPlace)
{
    ASSERT_TRUE(ThumbnailCacheOps::ensureTable(*db_));

    ASSERT_TRUE(ThumbnailCacheOps::upsertThumbnail(*db_, record("/media/a.jpg", 256, 0, "/cache/first.jpg")));
    // This is the ON CONFLICT-target regression: if the conflict clause does
    // not match the UNIQUE constraint exactly, SQLite rejects the statement
    // and this second call returns false.
    ASSERT_TRUE(ThumbnailCacheOps::upsertThumbnail(*db_, record("/media/a.jpg", 256, 0, "/cache/second.jpg")));
    EXPECT_EQ(rowCount(), 1);
    auto got = ThumbnailCacheOps::getThumbnail(*db_, "/media/a.jpg", 256);
    ASSERT_TRUE(got.has_value());
    EXPECT_EQ(got->cached_path, "/cache/second.jpg");

    // Access-time update is revision-keyed and must hit the row.
    ASSERT_TRUE(ThumbnailCacheOps::updateAccessTime(*db_, "/media/a.jpg", 256, 42));
    got = ThumbnailCacheOps::getThumbnail(*db_, "/media/a.jpg", 256);
    ASSERT_TRUE(got.has_value());
    EXPECT_EQ(got->last_accessed_at, 42);
}

TEST_F(ThumbnailCacheOpsTest, EnsureTableMigratesPreRevisionTable)
{
    // Build the OLD shape by hand: no render_revision, two-column UNIQUE.
    {
        auto lease = db_->acquireSessionLease();
        auto &sess = lease.get();
        sess << "CREATE TABLE thumbnail_cache ("
                "id INTEGER PRIMARY KEY AUTOINCREMENT, source_path TEXT NOT NULL, cached_path TEXT NOT NULL, "
                "thumbnail_size INTEGER NOT NULL, file_size_bytes INTEGER NOT NULL, source_modified_at INTEGER NOT NULL, "
                "created_at INTEGER NOT NULL, last_accessed_at INTEGER NOT NULL, UNIQUE(source_path, thumbnail_size))",
            now;
        sess << "CREATE INDEX IF NOT EXISTS idx_thumbnail_source_path ON thumbnail_cache(source_path)", now;
        sess << "INSERT INTO thumbnail_cache(source_path, cached_path, thumbnail_size, file_size_bytes, "
                "source_modified_at, created_at, last_accessed_at) VALUES('/media/old.jpg', '/cache/old_128.jpg', 128, 1, 1, 1, 1)",
            now;
    }
    ASSERT_EQ(hasRenderRevisionColumn(), 0);
    ASSERT_EQ(rowCount(), 1);

    ASSERT_TRUE(ThumbnailCacheOps::ensureTable(*db_));

    EXPECT_EQ(hasRenderRevisionColumn(), 1) << "table was rebuilt with the new column";
    EXPECT_EQ(rowCount(), 0) << "old rows are discarded (cache invalidated)";

    // The new shape is fully functional: writes, revision-keyed reads, upsert.
    ASSERT_TRUE(ThumbnailCacheOps::upsertThumbnail(*db_, record("/media/new.jpg", 256, 0, "/cache/new_256_r0.jpg")));
    ASSERT_TRUE(ThumbnailCacheOps::upsertThumbnail(*db_, record("/media/new.jpg", 256, 0, "/cache/new_256_r0b.jpg")));
    EXPECT_EQ(rowCount(), 1);

    // Idempotent: a second ensureTable on the NEW shape keeps the rows.
    ASSERT_TRUE(ThumbnailCacheOps::ensureTable(*db_));
    EXPECT_EQ(rowCount(), 1);
    EXPECT_EQ(hasRenderRevisionColumn(), 1);
}

TEST_F(ThumbnailCacheOpsTest, CacheFileNameIsRevisionQualified)
{
    const std::string a0 = ThumbnailCacheOps::cacheFileName("/media/a.jpg", 256, 0);
    const std::string a1 = ThumbnailCacheOps::cacheFileName("/media/a.jpg", 256, 1);
    const std::string a0_512 = ThumbnailCacheOps::cacheFileName("/media/a.jpg", 512, 0);
    const std::string b0 = ThumbnailCacheOps::cacheFileName("/media/b.jpg", 256, 0);
    EXPECT_NE(a0, a1) << "two revisions of one file must not collide on disk";
    EXPECT_NE(a0, a0_512);
    EXPECT_NE(a0, b0);
    EXPECT_EQ(ThumbnailCacheOps::cacheFileName("/media/a.jpg", 256), a0) << "default revision is 0";
    EXPECT_NE(a0.find("_256_r0.jpg"), std::string::npos);
    EXPECT_NE(a1.find("_256_r1.jpg"), std::string::npos);
}

// STRIP-2: the list queries ship every cached bucket of a file as one
// encoded column; the decoder must sort by size and the best-fit rule must
// match what the old single-row subquery returned.
TEST(ThumbnailCacheListEncoding, ParsesSortsAndPicksBestFit)
{
    std::string encoded = std::string("512:/c/a_512.jpg") + '\x1f' + "256:/c/a_256.jpg" + '\x1f' + "bogus" + '\x1f' + "128:/c/a_128.jpg";
    auto refs = ThumbnailCacheOps::parseCachedThumbnailList(encoded);
    ASSERT_EQ(refs.size(), 3u);
    EXPECT_EQ(refs[0].size, 128);
    EXPECT_EQ(refs[1].size, 256);
    EXPECT_EQ(refs[2].size, 512);
    EXPECT_EQ(refs[2].path, "/c/a_512.jpg");

    EXPECT_EQ(ThumbnailCacheOps::bestFitPath(refs, 256), "/c/a_256.jpg");
    EXPECT_EQ(ThumbnailCacheOps::bestFitPath(refs, 300), "/c/a_512.jpg") << "smallest bucket that covers";
    EXPECT_EQ(ThumbnailCacheOps::bestFitPath(refs, 1024), "/c/a_512.jpg") << "largest smaller bucket";
    EXPECT_EQ(ThumbnailCacheOps::bestFitPath({}, 256), "");
    EXPECT_TRUE(ThumbnailCacheOps::parseCachedThumbnailList("").empty());
    // A path containing ':' keeps everything after the first separator.
    auto odd = ThumbnailCacheOps::parseCachedThumbnailList("256:/c/x:y.jpg");
    ASSERT_EQ(odd.size(), 1u);
    EXPECT_EQ(odd[0].path, "/c/x:y.jpg");
}

// ---- Housekeeping the cache eviction and startup paths rely on ----

TEST_F(ThumbnailCacheOpsTest, CountClearAndAccessTime)
{
    ASSERT_TRUE(ThumbnailCacheOps::ensureTable(*db_));
    EXPECT_EQ(ThumbnailCacheOps::getCount(*db_), 0);
    ASSERT_TRUE(ThumbnailCacheOps::upsertThumbnail(*db_, record("/media/a.jpg", 256, 0, "/cache/a_256.jpg")));
    ASSERT_TRUE(ThumbnailCacheOps::upsertThumbnail(*db_, record("/media/a.jpg", 512, 0, "/cache/a_512.jpg")));
    EXPECT_EQ(ThumbnailCacheOps::getCount(*db_), 2);

    ASSERT_TRUE(ThumbnailCacheOps::updateAccessTime(*db_, "/media/a.jpg", 512, 99));
    EXPECT_EQ(ThumbnailCacheOps::getThumbnail(*db_, "/media/a.jpg", 512)->last_accessed_at, 99);
    EXPECT_EQ(ThumbnailCacheOps::getThumbnail(*db_, "/media/a.jpg", 256)->last_accessed_at, 3)
        << "only the size that was read is touched";

    EXPECT_TRUE(ThumbnailCacheOps::clearCache(*db_));
    EXPECT_EQ(ThumbnailCacheOps::getCount(*db_), 0);
    EXPECT_TRUE(ThumbnailCacheOps::clearCache(*db_)) << "clearing an empty cache is not an error";
}

TEST_F(ThumbnailCacheOpsTest, LruPathsComeOldestFirstAndDeleteByCachedPathRemovesOnlyThose)
{
    ASSERT_TRUE(ThumbnailCacheOps::ensureTable(*db_));
    const int64_t accessed[] = {50, 10, 30, 20};
    for (int i = 0; i < 4; ++i)
    {
        auto r = record("/media/" + std::to_string(i) + ".jpg", 256, 0, "/cache/" + std::to_string(i) + ".jpg");
        r.last_accessed_at = accessed[i];
        ASSERT_TRUE(ThumbnailCacheOps::upsertThumbnail(*db_, r));
    }

    auto lru = ThumbnailCacheOps::lruCachedPaths(*db_, 2);
    ASSERT_EQ(lru.size(), 2u);
    EXPECT_EQ(lru[0], "/cache/1.jpg");
    EXPECT_EQ(lru[1], "/cache/3.jpg");
    EXPECT_EQ(ThumbnailCacheOps::lruCachedPaths(*db_, 100).size(), 4u);
    EXPECT_TRUE(ThumbnailCacheOps::lruCachedPaths(*db_, 0).empty());

    EXPECT_TRUE(ThumbnailCacheOps::deleteByCachedPaths(*db_, {})) << "nothing to delete is a success";
    EXPECT_EQ(rowCount(), 4);
    EXPECT_TRUE(ThumbnailCacheOps::deleteByCachedPaths(*db_, lru));
    EXPECT_EQ(rowCount(), 2);
    EXPECT_FALSE(ThumbnailCacheOps::getThumbnail(*db_, "/media/1.jpg", 256).has_value());
    EXPECT_TRUE(ThumbnailCacheOps::getThumbnail(*db_, "/media/0.jpg", 256).has_value());
    EXPECT_TRUE(ThumbnailCacheOps::deleteByCachedPaths(*db_, {"/cache/not-there.jpg"}));
    EXPECT_EQ(rowCount(), 2);
}

// More paths than one statement takes: the delete runs in chunks of 500.
TEST_F(ThumbnailCacheOpsTest, DeleteByCachedPathsHandlesMoreThanOneChunk)
{
    ASSERT_TRUE(ThumbnailCacheOps::ensureTable(*db_));
    std::vector<std::string> doomed;
    for (int i = 0; i < 1203; ++i)
    {
        std::string cached = "/cache/bulk_" + std::to_string(i) + ".jpg";
        ASSERT_TRUE(ThumbnailCacheOps::upsertThumbnail(*db_, record("/media/bulk_" + std::to_string(i) + ".jpg", 256, 0, cached)));
        if (i != 600)
            doomed.push_back(cached);
    }
    ASSERT_EQ(rowCount(), 1203);
    EXPECT_TRUE(ThumbnailCacheOps::deleteByCachedPaths(*db_, doomed));
    EXPECT_EQ(rowCount(), 1);
    EXPECT_TRUE(ThumbnailCacheOps::getThumbnail(*db_, "/media/bulk_600.jpg", 256).has_value());
}

TEST_F(ThumbnailCacheOpsTest, DeleteStaleEntriesRemovesOnlyRowsOlderThanTheCutoff)
{
    ASSERT_TRUE(ThumbnailCacheOps::ensureTable(*db_));
    const int64_t modified[] = {100, 200, 300};
    for (int i = 0; i < 3; ++i)
    {
        auto r = record("/media/s" + std::to_string(i) + ".jpg", 256, 0, "/cache/s" + std::to_string(i) + ".jpg");
        r.source_modified_at = modified[i];
        ASSERT_TRUE(ThumbnailCacheOps::upsertThumbnail(*db_, r));
    }
    EXPECT_EQ(ThumbnailCacheOps::deleteStaleEntries(*db_, 100), 0) << "the cutoff itself is not stale";
    EXPECT_EQ(rowCount(), 3);
    EXPECT_EQ(ThumbnailCacheOps::deleteStaleEntries(*db_, 250), 2);
    EXPECT_EQ(rowCount(), 1);
    EXPECT_TRUE(ThumbnailCacheOps::getThumbnail(*db_, "/media/s2.jpg", 256).has_value());
    EXPECT_EQ(ThumbnailCacheOps::deleteStaleEntries(*db_, 250), 0);
}

TEST_F(ThumbnailCacheOpsTest, UpdateCacheLocationRewritesOnlyPathsUnderTheOldBase)
{
    ASSERT_TRUE(ThumbnailCacheOps::ensureTable(*db_));
    ASSERT_TRUE(ThumbnailCacheOps::upsertThumbnail(*db_, record("/media/a.jpg", 256, 0, "/old/cache/ab/a.jpg")));
    ASSERT_TRUE(ThumbnailCacheOps::upsertThumbnail(*db_, record("/media/b.jpg", 256, 0, "/elsewhere/b.jpg")));

    EXPECT_TRUE(ThumbnailCacheOps::updateCacheLocation(*db_, "/old/cache", "/new/place"));
    EXPECT_EQ(ThumbnailCacheOps::getThumbnail(*db_, "/media/a.jpg", 256)->cached_path, "/new/place/ab/a.jpg");
    EXPECT_EQ(ThumbnailCacheOps::getThumbnail(*db_, "/media/b.jpg", 256)->cached_path, "/elsewhere/b.jpg");
}

// A size-0 row is a poisoned entry from an old build; startup removes the
// rows and hands back their files so the caller can delete them.
TEST_F(ThumbnailCacheOpsTest, PurgeSizeZeroReturnsTheirFilesAndLeavesTheRest)
{
    ASSERT_TRUE(ThumbnailCacheOps::ensureTable(*db_));
    EXPECT_TRUE(ThumbnailCacheOps::purgeSizeZeroThumbnails(*db_).empty());
    ASSERT_TRUE(ThumbnailCacheOps::upsertThumbnail(*db_, record("/media/a.jpg", 0, 0, "/cache/a_0.jpg")));
    ASSERT_TRUE(ThumbnailCacheOps::upsertThumbnail(*db_, record("/media/b.jpg", 0, 0, "/cache/b_0.jpg")));
    ASSERT_TRUE(ThumbnailCacheOps::upsertThumbnail(*db_, record("/media/a.jpg", 256, 0, "/cache/a_256.jpg")));

    auto purged = ThumbnailCacheOps::purgeSizeZeroThumbnails(*db_);
    std::sort(purged.begin(), purged.end());
    ASSERT_EQ(purged.size(), 2u);
    EXPECT_EQ(purged[0], "/cache/a_0.jpg");
    EXPECT_EQ(purged[1], "/cache/b_0.jpg");
    EXPECT_EQ(rowCount(), 1);
    EXPECT_TRUE(ThumbnailCacheOps::purgeSizeZeroThumbnails(*db_).empty());
}

// PREVIEW-1: pictures of a RAW made from its embedded JPEG give way to
// developed ones. Only a RAW's, only those made before the mark, never an
// edited file's thumbnail, and never those of a file that cannot be reached.
TEST_F(ThumbnailCacheOpsTest, EmbeddedRawPicturesAreRetiredOnce)
{
    ASSERT_TRUE(ThumbnailCacheOps::ensureTable(*db_));
    ASSERT_TRUE(PreviewCacheOps::ensureTable(*db_));
    ASSERT_TRUE(UserSettingsOps::ensureTable(*db_));

    const auto dir = std::filesystem::temp_directory_path() / ("mds_retire_" + std::to_string(std::time(nullptr)));
    std::filesystem::create_directories(dir);
    auto file = [&](const std::string &name) {
        const std::string path = (dir / name).string();
        std::ofstream(path) << "x";
        return path;
    };
    const std::string raw_tile = file("raw_256.jpg"), raw_edited = file("raw_256_r7.jpg"),
                      jpg_tile = file("jpg_256.jpg"), offline_tile = file("offline_256.jpg"),
                      raw_preview = file("raw_preview.jpg"), jpg_preview = file("jpg_preview.jpg");

    ASSERT_TRUE(ThumbnailCacheOps::upsertThumbnail(*db_, record("/lib/a.RAF", 256, 0, raw_tile)));
    ASSERT_TRUE(ThumbnailCacheOps::upsertThumbnail(*db_, record("/lib/a.RAF", 256, 7, raw_edited)));
    ASSERT_TRUE(ThumbnailCacheOps::upsertThumbnail(*db_, record("/lib/b.jpg", 256, 0, jpg_tile)));
    ASSERT_TRUE(ThumbnailCacheOps::upsertThumbnail(*db_, record("/gone/c.cr2", 256, 0, offline_tile)));
    auto preview = [&](const std::string &src, const std::string &cached) {
        PreviewCacheRecord r;
        r.source_path = src;
        r.cached_path = cached;
        r.file_size_bytes = 1;
        r.source_modified_at = 1;
        r.created_at = 2;
        r.last_accessed_at = 3;
        return r;
    };
    ASSERT_TRUE(PreviewCacheOps::upsertPreview(*db_, preview("/lib/a.RAF", raw_preview)));
    ASSERT_TRUE(PreviewCacheOps::upsertPreview(*db_, preview("/lib/b.jpg", jpg_preview)));

    const std::vector<std::string> raw = {"raf", "cr2"};
    auto reachable = [](const std::string &source) { return source.rfind("/lib/", 0) == 0; };

    auto first = ThumbnailCacheOps::retireEmbeddedRawPictures(*db_, raw, nullptr, nullptr, reachable);
    EXPECT_EQ(first.thumbnails, 1);
    EXPECT_EQ(first.previews, 1);
    EXPECT_EQ(first.unreachable, 1);
    EXPECT_FALSE(std::filesystem::exists(raw_tile));
    EXPECT_FALSE(std::filesystem::exists(raw_preview));
    EXPECT_TRUE(std::filesystem::exists(raw_edited)) << "an edited file's tile came from a develop";
    EXPECT_TRUE(std::filesystem::exists(jpg_tile));
    EXPECT_TRUE(std::filesystem::exists(jpg_preview));
    EXPECT_TRUE(std::filesystem::exists(offline_tile)) << "all there is to show of an unreachable file";
    EXPECT_FALSE(ThumbnailCacheOps::getThumbnail(*db_, "/lib/a.RAF", 256).has_value());
    EXPECT_TRUE(ThumbnailCacheOps::getThumbnail(*db_, "/gone/c.cr2", 256).has_value());
    EXPECT_FALSE(PreviewCacheOps::getPreview(*db_, "/lib/a.RAF").has_value());
    EXPECT_TRUE(PreviewCacheOps::getPreview(*db_, "/lib/b.jpg").has_value());

    // A tile made after the mark is a developed one and stays.
    std::string since;
    ASSERT_TRUE(UserSettingsOps::get(*db_, "preview.raw_developed_since", since));
    const std::string fresh_tile = file("raw_256_new.jpg");
    ThumbnailCacheRecord fresh = record("/lib/a.RAF", 256, 0, fresh_tile);
    fresh.created_at = std::stoll(since) + 1;
    ASSERT_TRUE(ThumbnailCacheOps::upsertThumbnail(*db_, fresh));
    auto second = ThumbnailCacheOps::retireEmbeddedRawPictures(*db_, raw, nullptr, nullptr, reachable);
    EXPECT_EQ(second.thumbnails, 0);
    EXPECT_EQ(second.previews, 0);
    EXPECT_TRUE(std::filesystem::exists(fresh_tile));

    // The drive comes back: its old tile goes at the next start.
    auto third = ThumbnailCacheOps::retireEmbeddedRawPictures(*db_, raw, nullptr, nullptr,
                                                              [](const std::string &) { return true; });
    EXPECT_EQ(third.thumbnails, 1);
    EXPECT_FALSE(std::filesystem::exists(offline_tile));

    std::filesystem::remove_all(dir);
}

// PREVIEW-1: when a RAW's preview is developed at half size.
TEST_F(ThumbnailCacheOpsTest, RawPreviewHalfSizeRule)
{
    using R = RawDemosaicRenderer;
    // Bayer: half the sensor within 5% of the picture asked for.
    EXPECT_TRUE(R::previewUsesHalfSize(5496, false, 2560));  // 20 MP Sony, preview
    EXPECT_TRUE(R::previewUsesHalfSize(4952, false, 2560));  // 2476, within 5%
    EXPECT_FALSE(R::previewUsesHalfSize(3522, false, 2560)); // 8 MP Canon: full
    EXPECT_TRUE(R::previewUsesHalfSize(3522, false, 512));   // its tile
    // X-Trans: half size only when it is reduced to half again or less.
    EXPECT_FALSE(R::previewUsesHalfSize(6246, true, 2560)); // X-T4 preview: full
    EXPECT_TRUE(R::previewUsesHalfSize(6246, true, 512));   // X-T4 tile
    EXPECT_TRUE(R::previewUsesHalfSize(6246, true, 1024));
    EXPECT_FALSE(R::previewUsesHalfSize(0, false, 512));
    // A file LibRaw cannot read fails and leaves nothing behind.
    R::Preview preview;
    EXPECT_FALSE(R::renderPreviewToFile("/nowhere/not-a-raw.raf", 512, 1000, preview));
    EXPECT_TRUE(preview.jpeg_path.empty());
}
