#include <gtest/gtest.h>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>
#include "database/database_manager.hpp"
#include "database/preview_cache_ops.hpp"
#include "database/scanned_files_ops.hpp"

using namespace MediaDedup;

class PreviewCacheOpsTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        db_path_ = (std::filesystem::temp_directory_path() / "mds_preview_cache_test.sqlite").string();
        std::remove(db_path_.c_str());

        db_manager_ = std::make_shared<DatabaseManager>(db_path_);
        ASSERT_TRUE(db_manager_->initialize());

        ASSERT_TRUE(PreviewCacheOps::ensureTable(*db_manager_));
        
        // Required for foreign keys or path updates if tested together
        ASSERT_TRUE(ScannedFilesOps::ensureTable(*db_manager_));
    }

    void TearDown() override
    {
        db_manager_.reset();
        if (std::filesystem::exists(db_path_))
        {
            std::filesystem::remove(db_path_);
        }
    }

    std::string db_path_;
    std::shared_ptr<DatabaseManager> db_manager_;
};

TEST_F(PreviewCacheOpsTest, EnsureTable_CreatesTableSuccessfully)
{
    // ensureTable was called in SetUp, let's just make sure it returns true again safely
    EXPECT_TRUE(PreviewCacheOps::ensureTable(*db_manager_));
}

TEST_F(PreviewCacheOpsTest, UpsertAndGet_Success)
{
    std::string source_path = "/path/to/source.cr2";
    std::string cached_path = "/path/to/cache/preview.jpg";

    PreviewCacheRecord record;
    record.source_path = source_path;
    record.cached_path = cached_path;

    EXPECT_TRUE(PreviewCacheOps::upsertPreview(*db_manager_, record));

    auto result = PreviewCacheOps::getPreview(*db_manager_, source_path);
    ASSERT_TRUE(result.has_value());
    EXPECT_EQ(result->source_path, source_path);
    EXPECT_EQ(result->cached_path, cached_path);
}

TEST_F(PreviewCacheOpsTest, Upsert_UpdatesExistingEntry)
{
    std::string source_path = "/path/to/source.cr2";
    std::string first_cached_path = "/path/to/cache/preview1.jpg";
    std::string second_cached_path = "/path/to/cache/preview2.jpg";

    PreviewCacheRecord record;
    record.source_path = source_path;
    record.cached_path = first_cached_path;

    EXPECT_TRUE(PreviewCacheOps::upsertPreview(*db_manager_, record));
    
    auto result1 = PreviewCacheOps::getPreview(*db_manager_, source_path);
    ASSERT_TRUE(result1.has_value());
    EXPECT_EQ(result1->cached_path, first_cached_path);

    record.cached_path = second_cached_path;
    EXPECT_TRUE(PreviewCacheOps::upsertPreview(*db_manager_, record));

    auto result2 = PreviewCacheOps::getPreview(*db_manager_, source_path);
    ASSERT_TRUE(result2.has_value());
    EXPECT_EQ(result2->cached_path, second_cached_path);
}

TEST_F(PreviewCacheOpsTest, DeleteBySourcePath_RemovesEntry)
{
    std::string source_path = "/path/to/source.cr2";
    std::string cached_path = "/path/to/cache/preview.jpg";

    PreviewCacheRecord record;
    record.source_path = source_path;
    record.cached_path = cached_path;

    EXPECT_TRUE(PreviewCacheOps::upsertPreview(*db_manager_, record));
    
    EXPECT_TRUE(PreviewCacheOps::deletePreview(*db_manager_, source_path));

    auto result = PreviewCacheOps::getPreview(*db_manager_, source_path);
    EXPECT_FALSE(result.has_value());
}

// QW-8 (backend_optimization_plan.md): every generation site builds its record
// via makeRecord so the freshness fields are populated. A record with
// source_modified_at = 0 permanently fails ingest's `== source_mtime` check
// and the RAW gets re-transcoded although a good preview exists.
TEST_F(PreviewCacheOpsTest, MakeRecord_PopulatesFreshnessFields)
{
    namespace fs = std::filesystem;
    fs::path source = fs::temp_directory_path() / "qw8_source.arw";
    fs::path cached = fs::temp_directory_path() / "qw8_cached.jpg";
    {
        std::ofstream(source.string()) << "raw-bytes-raw-bytes";
        std::ofstream(cached.string()) << "jpeg";
    }

    PreviewCacheRecord record = PreviewCacheOps::makeRecord(source.string(), cached.string());

    EXPECT_EQ(record.source_path, source.string());
    EXPECT_EQ(record.cached_path, cached.string());
    EXPECT_GT(record.source_modified_at, 0) << "zeroed mtime defeats the freshness check";
    EXPECT_EQ(record.file_size_bytes, static_cast<int64_t>(fs::file_size(cached)));
    EXPECT_GT(record.created_at, 0);
    EXPECT_EQ(record.last_accessed_at, record.created_at);

    // And the mtime matches what ingest computes for the same file.
    auto ftime = fs::last_write_time(source);
    auto sctp = std::chrono::time_point_cast<std::chrono::system_clock::duration>(
        ftime - fs::file_time_type::clock::now() + std::chrono::system_clock::now());
    EXPECT_NEAR(static_cast<double>(record.source_modified_at),
                static_cast<double>(std::chrono::system_clock::to_time_t(sctp)), 1.0);

    fs::remove(source);
    fs::remove(cached);
}

TEST_F(PreviewCacheOpsTest, MakeRecord_MissingSourceYieldsZeroMtime)
{
    namespace fs = std::filesystem;
    fs::path cached = fs::temp_directory_path() / "qw8_cached_only.jpg";
    std::ofstream(cached.string()) << "jpeg";

    PreviewCacheRecord record = PreviewCacheOps::makeRecord("/does/not/exist.arw", cached.string());
    EXPECT_EQ(record.source_modified_at, 0);
    EXPECT_GT(record.file_size_bytes, 0);

    fs::remove(cached);
}

TEST_F(PreviewCacheOpsTest, GetBySourcePath_NotFound_ReturnsNullopt)
{
    auto result = PreviewCacheOps::getPreview(*db_manager_, "/nonexistent/path");
    EXPECT_FALSE(result.has_value());
}

TEST_F(PreviewCacheOpsTest, UpdateFilePathInPreviewCache_UpdatesSourcePath)
{
    std::string old_path = "/old/path/source.cr2";
    std::string new_path = "/new/path/source.cr2";
    std::string cached_path = "/path/to/cache/preview.jpg";

    PreviewCacheRecord record;
    record.source_path = old_path;
    record.cached_path = cached_path;

    // Insert with old path
    EXPECT_TRUE(PreviewCacheOps::upsertPreview(*db_manager_, record));

    // Verify it exists at old path
    auto old_result = PreviewCacheOps::getPreview(*db_manager_, old_path);
    ASSERT_TRUE(old_result.has_value());

    // Call update through ScannedFilesOps
    int updated = ScannedFilesOps::updateFilePathInPreviewCache(*db_manager_, old_path, new_path);
    EXPECT_EQ(updated, 1);

    // Verify it no longer exists at old path
    auto missing_old = PreviewCacheOps::getPreview(*db_manager_, old_path);
    EXPECT_FALSE(missing_old.has_value());

    // Verify it exists at new path with correct cached path
    auto new_result = PreviewCacheOps::getPreview(*db_manager_, new_path);
    ASSERT_TRUE(new_result.has_value());
    EXPECT_EQ(new_result->source_path, new_path);
    EXPECT_EQ(new_result->cached_path, cached_path);
}

// ---- Housekeeping the cache eviction path relies on ----

namespace
{
    PreviewCacheRecord previewRecord(const std::string &name, int64_t modified, int64_t accessed,
                                     const std::string &cache_dir = "/cache")
    {
        PreviewCacheRecord r;
        r.source_path = "/media/" + name + ".raf";
        r.cached_path = cache_dir + "/" + name + ".jpg";
        r.file_size_bytes = 10;
        r.source_modified_at = modified;
        r.created_at = 1;
        r.last_accessed_at = accessed;
        return r;
    }
} // namespace

TEST_F(PreviewCacheOpsTest, CountClearAndAccessTime)
{
    EXPECT_EQ(PreviewCacheOps::getCount(*db_manager_), 0);
    ASSERT_TRUE(PreviewCacheOps::upsertPreview(*db_manager_, previewRecord("a", 1, 5)));
    ASSERT_TRUE(PreviewCacheOps::upsertPreview(*db_manager_, previewRecord("b", 1, 5)));
    EXPECT_EQ(PreviewCacheOps::getCount(*db_manager_), 2);

    EXPECT_TRUE(PreviewCacheOps::updateAccessTime(*db_manager_, "/media/a.raf", 77));
    EXPECT_EQ(PreviewCacheOps::getPreview(*db_manager_, "/media/a.raf")->last_accessed_at, 77);
    EXPECT_EQ(PreviewCacheOps::getPreview(*db_manager_, "/media/b.raf")->last_accessed_at, 5);
    EXPECT_TRUE(PreviewCacheOps::updateAccessTime(*db_manager_, "/media/unknown.raf", 77))
        << "touching a preview that is not cached is not an error";

    EXPECT_TRUE(PreviewCacheOps::clearCache(*db_manager_));
    EXPECT_EQ(PreviewCacheOps::getCount(*db_manager_), 0);
}

TEST_F(PreviewCacheOpsTest, LruPathsComeOldestFirstAndDeleteByCachedPathRemovesOnlyThose)
{
    ASSERT_TRUE(PreviewCacheOps::upsertPreview(*db_manager_, previewRecord("newest", 1, 50)));
    ASSERT_TRUE(PreviewCacheOps::upsertPreview(*db_manager_, previewRecord("oldest", 1, 10)));
    ASSERT_TRUE(PreviewCacheOps::upsertPreview(*db_manager_, previewRecord("middle", 1, 30)));

    auto lru = PreviewCacheOps::lruCachedPaths(*db_manager_, 2);
    ASSERT_EQ(lru.size(), 2u);
    EXPECT_EQ(lru[0], "/cache/oldest.jpg");
    EXPECT_EQ(lru[1], "/cache/middle.jpg");

    EXPECT_TRUE(PreviewCacheOps::deleteByCachedPaths(*db_manager_, {}));
    EXPECT_EQ(PreviewCacheOps::getCount(*db_manager_), 3);
    EXPECT_TRUE(PreviewCacheOps::deleteByCachedPaths(*db_manager_, lru));
    EXPECT_EQ(PreviewCacheOps::getCount(*db_manager_), 1);
    EXPECT_TRUE(PreviewCacheOps::getPreview(*db_manager_, "/media/newest.raf").has_value());
}

TEST_F(PreviewCacheOpsTest, DeleteByCachedPathsHandlesMoreThanOneChunk)
{
    std::vector<std::string> doomed;
    for (int i = 0; i < 620; ++i)
    {
        auto r = previewRecord("bulk" + std::to_string(i), 1, i);
        ASSERT_TRUE(PreviewCacheOps::upsertPreview(*db_manager_, r));
        if (i != 7)
            doomed.push_back(r.cached_path);
    }
    EXPECT_TRUE(PreviewCacheOps::deleteByCachedPaths(*db_manager_, doomed));
    EXPECT_EQ(PreviewCacheOps::getCount(*db_manager_), 1);
    EXPECT_TRUE(PreviewCacheOps::getPreview(*db_manager_, "/media/bulk7.raf").has_value());
}

TEST_F(PreviewCacheOpsTest, DeleteStaleEntriesRemovesOnlyRowsOlderThanTheCutoff)
{
    ASSERT_TRUE(PreviewCacheOps::upsertPreview(*db_manager_, previewRecord("a", 100, 1)));
    ASSERT_TRUE(PreviewCacheOps::upsertPreview(*db_manager_, previewRecord("b", 200, 1)));
    ASSERT_TRUE(PreviewCacheOps::upsertPreview(*db_manager_, previewRecord("c", 300, 1)));

    EXPECT_EQ(PreviewCacheOps::deleteStaleEntries(*db_manager_, 100), 0) << "the cutoff itself is not stale";
    EXPECT_EQ(PreviewCacheOps::deleteStaleEntries(*db_manager_, 250), 2);
    EXPECT_EQ(PreviewCacheOps::getCount(*db_manager_), 1);
    EXPECT_TRUE(PreviewCacheOps::getPreview(*db_manager_, "/media/c.raf").has_value());
}

TEST_F(PreviewCacheOpsTest, UpdateCacheLocationRewritesOnlyPathsUnderTheOldBase)
{
    ASSERT_TRUE(PreviewCacheOps::upsertPreview(*db_manager_, previewRecord("a", 1, 1, "/old/cache/ab")));
    ASSERT_TRUE(PreviewCacheOps::upsertPreview(*db_manager_, previewRecord("b", 1, 1, "/elsewhere")));

    EXPECT_TRUE(PreviewCacheOps::updateCacheLocation(*db_manager_, "/old/cache", "/new/place"));
    EXPECT_EQ(PreviewCacheOps::getPreview(*db_manager_, "/media/a.raf")->cached_path, "/new/place/ab/a.jpg");
    EXPECT_EQ(PreviewCacheOps::getPreview(*db_manager_, "/media/b.raf")->cached_path, "/elsewhere/b.jpg");
}

#ifdef STANDALONE_MAIN_TEST_PREVIEW_CACHE
int main(int argc, char **argv)
{
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
#endif
