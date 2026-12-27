// AR-2: these tests exercise MediaDedup::Services (eject_service) directly —
// the shared implementation behind BOTH the gRPC and HTTP surfaces — so the
// coverage survives AR-3's deletion of the legacy HTTP handlers.
#include <gtest/gtest.h>
#include <Poco/File.h>
#include <Poco/Timestamp.h>
#include <algorithm>
#include <chrono>
#include <fstream>
#include <sstream>
#include <filesystem>

#include "services/eject_service.hpp"
#include "database/database_manager.hpp"
#include "database/user_settings_ops.hpp"
#include "database/scanned_files_ops.hpp"
#include "database/ejected_files_ops.hpp"
#include "config/unified_observable_config.hpp"

using namespace MediaDedup;
using namespace MediaDedup::Services;

class EjectCollisionTest : public ::testing::Test {
protected:
    void SetUp() override {
        test_dir_ = "/tmp/vurio_test_eject_" + std::to_string(Poco::Timestamp().epochMicroseconds());
        std::filesystem::create_directories(test_dir_);

        media_location_ = test_dir_ + "/media";
        std::filesystem::create_directories(media_location_ + "/folder1");
        std::filesystem::create_directories(media_location_ + "/folder2");
        std::filesystem::create_directories(media_location_ + "/folder3");

        test_file1_ = media_location_ + "/folder1/collision.jpg";
        test_file2_ = media_location_ + "/folder2/collision.jpg";
        test_file3_ = media_location_ + "/folder3/collision.jpg";

        createDummyFile(test_file1_, "content1");
        createDummyFile(test_file2_, "content2");
        createDummyFile(test_file3_, "content3");

        auto config_manager = std::make_shared<UnifiedObservableConfigManager>("fake.yaml", false);
        config_manager->setPropertyValue("database.path", ":memory:");

        db_manager_ = std::make_shared<DatabaseManager>(":memory:", config_manager);
        db_manager_->initialize();

        UserSettingsOps::ensureTable(*db_manager_);
        ScannedFilesOps::ensureTable(*db_manager_);
        EjectedFilesOps::ensureTable(*db_manager_);

        UserSettingsOps::upsert(*db_manager_, "location_1", media_location_);

        ScannedFileRow row1;
        row1.file_path = test_file1_;
        row1.relative_path = "folder1/collision.jpg";
        row1.location_key = "location_1";
        ScannedFilesOps::upsert(*db_manager_, row1);

        ScannedFileRow row2;
        row2.file_path = test_file2_;
        row2.relative_path = "folder2/collision.jpg";
        row2.location_key = "location_1";
        ScannedFilesOps::upsert(*db_manager_, row2);

        ScannedFileRow row3;
        row3.file_path = test_file3_;
        row3.relative_path = "folder3/collision.jpg";
        row3.location_key = "location_1";
        ScannedFilesOps::upsert(*db_manager_, row3);
    }

    void TearDown() override {
        std::error_code ec;
        std::filesystem::remove_all(test_dir_, ec);
    }

    void createDummyFile(const std::string& path, const std::string& content) {
        std::ofstream ofs(path);
        ofs << content;
        ofs.close();
    }

    std::shared_ptr<DatabaseManager> db_manager_;
    std::string test_dir_;
    std::string media_location_;
    std::string test_file1_;
    std::string test_file2_;
    std::string test_file3_;
};

TEST_F(EjectCollisionTest, TestEjectionCollisionFolders) {
    // 1. Eject the first file
    {
        auto r = bulkEject(*db_manager_, {test_file1_});
        EXPECT_EQ(r.successCount, 1);
        EXPECT_EQ(r.failureCount, 0);
    }

    // Determine the ejection path
    std::string ejection_path;
    ASSERT_TRUE(UserSettingsOps::get(*db_manager_, "ejectionPath:location_1", ejection_path));

    std::filesystem::path ejected1 = std::filesystem::path(ejection_path) / "collision.jpg";
    EXPECT_TRUE(std::filesystem::exists(ejected1));
    EXPECT_FALSE(std::filesystem::exists(test_file1_));

    // 2. Eject the second file (first collision)
    {
        auto r = bulkEject(*db_manager_, {test_file2_});
        EXPECT_EQ(r.successCount, 1);
        EXPECT_EQ(r.failureCount, 0);
    }

    std::filesystem::path ejected2 = std::filesystem::path(ejection_path) / "collision.jpg_1" / "collision.jpg";
    EXPECT_TRUE(std::filesystem::exists(ejected2));
    EXPECT_FALSE(std::filesystem::exists(test_file2_));

    // 3. Eject the third file (second collision)
    {
        auto r = bulkEject(*db_manager_, {test_file3_});
        EXPECT_EQ(r.successCount, 1);
        EXPECT_EQ(r.failureCount, 0);
    }

    std::filesystem::path ejected3 = std::filesystem::path(ejection_path) / "collision.jpg_2" / "collision.jpg";
    EXPECT_TRUE(std::filesystem::exists(ejected3));
    EXPECT_FALSE(std::filesystem::exists(test_file3_));

    // 4. Undo eject third file (the file in DB is now at the ejected path)
    {
        std::string ejected3_str = ejected3.string();
        std::replace(ejected3_str.begin(), ejected3_str.end(), '\\', '/');
        auto r = bulkUndoEject(*db_manager_, {ejected3_str}, false);
        EXPECT_EQ(r.successCount, 1);
        EXPECT_EQ(r.failureCount, 0);
    }

    // Check that collision directory was removed and file is restored
    EXPECT_FALSE(std::filesystem::exists(ejected3.parent_path()));
    EXPECT_TRUE(std::filesystem::exists(test_file3_));
}

namespace {
    std::string readFileContent(const std::string& path) {
        std::ifstream ifs(path, std::ios::binary);
        std::ostringstream ss;
        ss << ifs.rdbuf();
        return ss.str();
    }

    int countRegularFiles(const std::filesystem::path& root) {
        int n = 0;
        for (auto it = std::filesystem::recursive_directory_iterator(root);
             it != std::filesystem::recursive_directory_iterator(); ++it) {
            if (it->is_regular_file()) ++n;
        }
        return n;
    }
}

// Eject all three files in a SINGLE call, then restore them all with undo_all.
// Exercises the batched (one-transaction-per-request) path and the rename fast
// path with N > 1, including intra-batch filename collisions, and asserts byte
// content survives the eject -> restore round trip.
TEST_F(EjectCollisionTest, BatchEjectAndUndoAllPreservesContent) {
    // Batch eject: all three colliding files in one call.
    {
        auto r = bulkEject(*db_manager_, {test_file1_, test_file2_, test_file3_});
        EXPECT_EQ(r.successCount, 3);
        EXPECT_EQ(r.failureCount, 0);
    }

    // All sources moved out; all three landed in the ejection folder; all three
    // recorded in ejection history (committed by the single batch transaction).
    std::string ejection_path;
    ASSERT_TRUE(UserSettingsOps::get(*db_manager_, "ejectionPath:location_1", ejection_path));
    EXPECT_FALSE(std::filesystem::exists(test_file1_));
    EXPECT_FALSE(std::filesystem::exists(test_file2_));
    EXPECT_FALSE(std::filesystem::exists(test_file3_));
    EXPECT_EQ(countRegularFiles(ejection_path), 3);
    EXPECT_EQ(EjectedFilesOps::getAll(*db_manager_).size(), 3u);

    // Batch restore via undo_all.
    {
        auto r = bulkUndoEject(*db_manager_, {}, true);
        EXPECT_EQ(r.successCount, 3);
        EXPECT_EQ(r.failureCount, 0);
    }

    // Everything restored to its original location with content intact, history cleared.
    ASSERT_TRUE(std::filesystem::exists(test_file1_));
    ASSERT_TRUE(std::filesystem::exists(test_file2_));
    ASSERT_TRUE(std::filesystem::exists(test_file3_));
    EXPECT_EQ(readFileContent(test_file1_), "content1");
    EXPECT_EQ(readFileContent(test_file2_), "content2");
    EXPECT_EQ(readFileContent(test_file3_), "content3");
    EXPECT_EQ(EjectedFilesOps::getAll(*db_manager_).size(), 0u);
}

// Direct unit tests for the move helpers, including the cross-device copy+verify
// fallback whose logic is otherwise unreachable without a second mounted volume.
class VerifiedMoveTest : public ::testing::Test {
protected:
    void SetUp() override {
        dir_ = "/tmp/vurio_test_move_" + std::to_string(Poco::Timestamp().epochMicroseconds());
        std::filesystem::create_directories(dir_);
    }
    void TearDown() override {
        std::error_code ec;
        std::filesystem::remove_all(dir_, ec);
    }
    std::filesystem::path dir_;
};

TEST_F(VerifiedMoveTest, MoveUsesRenameOnSameFilesystem) {
    std::filesystem::path src = dir_ / "src.bin";
    std::filesystem::path dest = dir_ / "dest.bin";
    {
        std::ofstream ofs(src, std::ios::binary);
        ofs << std::string("hello\0world", 11); // embedded NUL
    }

    VerifiedMoveResult r = moveFileVerified(src, dest);
    EXPECT_TRUE(r.ok) << r.error;
    EXPECT_TRUE(r.wasRename);                       // same fs -> atomic rename, no copy
    EXPECT_FALSE(std::filesystem::exists(src));     // source relocated
    ASSERT_TRUE(std::filesystem::exists(dest));
    EXPECT_EQ(readFileContent(dest.string()), std::string("hello\0world", 11));
}

TEST_F(VerifiedMoveTest, CopyVerifiedPreservesContentAcrossBufferBoundary) {
    // > 1 MiB so the single-pass streaming loop runs over several buffer reads.
    std::string payload;
    payload.reserve(2'500'000);
    for (size_t i = 0; i < 2'500'000; ++i) {
        payload.push_back(static_cast<char>((i * 31 + 7) & 0xFF));
    }

    std::filesystem::path src = dir_ / "big_src.bin";
    std::filesystem::path dest = dir_ / "big_dest.bin";
    {
        std::ofstream ofs(src, std::ios::binary);
        ofs.write(payload.data(), static_cast<std::streamsize>(payload.size()));
    }

    VerifiedMoveResult r = copyFileVerified(src, dest);
    EXPECT_TRUE(r.ok) << r.error;
    EXPECT_FALSE(r.wasRename);                       // copy path, not rename
    EXPECT_TRUE(std::filesystem::exists(src));       // copy leaves the source in place
    ASSERT_TRUE(std::filesystem::exists(dest));
    EXPECT_EQ(readFileContent(dest.string()), payload); // byte-for-byte identical
}

#ifndef ALL_UNIT_TESTS
int main(int argc, char **argv) {
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
#endif

// ---------------------------------------------------------------------------
// The rest of the eject service: what is refused, what follows a moved file
// in the database, restoring one file at a time, and the two category ejects
// (errored and ignored files) with their undo.
// ---------------------------------------------------------------------------

#include <Poco/Data/Session.h>
#include "database/duplicate_groups_ops.hpp"
#include "database/image_artifacts_ops.hpp"
#include "database/preview_cache_ops.hpp"
#include "database/processing_errors_ops.hpp"
#include "database/thumbnail_cache_ops.hpp"

namespace
{
    namespace fs = std::filesystem;
    using Poco::Data::Keywords::into;
    using Poco::Data::Keywords::now;
    using Poco::Data::Keywords::use;

    class EjectServiceTest : public ::testing::Test
    {
    protected:
        void SetUp() override
        {
            root_ = fs::temp_directory_path() /
                    ("vurio_eject_service_" + std::string(::testing::UnitTest::GetInstance()->current_test_info()->name()));
            fs::remove_all(root_);
            media_ = (root_ / "media").string();
            fs::create_directories(root_ / "media" / "a");
            fs::create_directories(root_ / "media" / "b");

            db_ = std::make_shared<DatabaseManager>((root_ / "library.sqlite").string());
            ASSERT_TRUE(db_->initialize());
            ASSERT_TRUE(UserSettingsOps::ensureTable(*db_));
            ASSERT_TRUE(ScannedFilesOps::ensureTable(*db_));
            ASSERT_TRUE(EjectedFilesOps::ensureTable(*db_));
            ASSERT_TRUE(DuplicateGroupsOps::ensureTables(*db_));
            ASSERT_TRUE(ImageArtifactsOps::ensureTable(*db_));
            ASSERT_TRUE(ProcessingErrorsOps::ensureTable(*db_));
            ASSERT_TRUE(ThumbnailCacheOps::ensureTable(*db_));
            ASSERT_TRUE(PreviewCacheOps::ensureTable(*db_));
            ASSERT_TRUE(UserSettingsOps::upsert(*db_, kLocation, media_));
        }

        void TearDown() override
        {
            db_.reset();
            std::error_code ec;
            fs::remove_all(root_, ec);
        }

        // A scanned file under the media root; `processed` as the scan left it.
        std::string addFile(const std::string &relative, const std::string &content, int processed = 2,
                            bool on_disk = true, const std::string &location = kLocation)
        {
            const std::string path = (fs::path(media_) / relative).string();
            if (on_disk)
            {
                fs::create_directories(fs::path(path).parent_path());
                std::ofstream(path, std::ios::binary) << content;
            }
            ScannedFileRow row;
            row.file_path = path;
            row.relative_path = relative;
            row.file_name = fs::path(relative).filename().string();
            row.location_key = location;
            EXPECT_TRUE(ScannedFilesOps::upsert(*db_, row));
            auto lease = db_->acquireSessionLease();
            std::string p = path;
            lease.get() << "UPDATE scanned_files SET processed = ? WHERE file_path = ?", use(processed), use(p), now;
            return path;
        }

        int processedOf(const std::string &path)
        {
            auto lease = db_->acquireSessionLease();
            int v = -1000;
            std::string p = path;
            lease.get() << "SELECT processed FROM scanned_files WHERE file_path = ?", into(v), use(p), now;
            return v;
        }

        int count(const std::string &sql)
        {
            auto lease = db_->acquireSessionLease();
            int n = -1;
            lease.get() << sql, into(n), now;
            return n;
        }

        std::string setting(const std::string &key)
        {
            std::string v;
            return UserSettingsOps::get(*db_, key, v) ? v : std::string();
        }

        static std::string read(const std::string &path)
        {
            std::ifstream in(path, std::ios::binary);
            std::ostringstream ss;
            ss << in.rdbuf();
            return ss.str();
        }

        static constexpr const char *kLocation = "mediaLocation:one";
        fs::path root_;
        std::string media_;
        std::shared_ptr<DatabaseManager> db_;
    };
} // namespace

TEST_F(EjectServiceTest, EjectRefusesWhatItCannotMoveAndSaysWhy)
{
    const std::string good = addFile("a/good.jpg", "good");
    const std::string not_on_disk = addFile("a/vanished.jpg", "", 2, /*on_disk=*/false);
    const std::string no_location = addFile("a/orphan.jpg", "x", 2, true, "mediaLocation:unknown");
    const std::string unknown = (fs::path(media_) / "a" / "never-scanned.jpg").string();

    auto r = bulkEject(*db_, {unknown});
    EXPECT_EQ(r.successCount, 0);
    EXPECT_EQ(r.failureCount, 1);
    EXPECT_NE(r.lastError.find("not found in database"), std::string::npos) << r.lastError;

    r = bulkEject(*db_, {no_location});
    EXPECT_EQ(r.failureCount, 1);
    EXPECT_NE(r.lastError.find("mediaLocation:unknown"), std::string::npos) << r.lastError;
    EXPECT_TRUE(fs::exists(no_location));

    r = bulkEject(*db_, {not_on_disk});
    EXPECT_EQ(r.failureCount, 1);
    EXPECT_NE(r.lastError.find("does not exist on disk"), std::string::npos) << r.lastError;
    EXPECT_TRUE(EjectedFilesOps::getAll(*db_).empty());

    // One bad file does not stop the good one in the same request.
    r = bulkEject(*db_, {not_on_disk, good, unknown});
    EXPECT_EQ(r.successCount, 1);
    EXPECT_EQ(r.failureCount, 2);
    EXPECT_FALSE(fs::exists(good));
    EXPECT_EQ(EjectedFilesOps::getAll(*db_).size(), 1u);
}

// API-FIX-1: a restore never replaces a file. Something else at the
// original path stays, and so does the ejected file with its record.
TEST_F(EjectServiceTest, ARestoreNeverReplacesAFileAtTheOriginalPath)
{
    const std::string path = addFile("a/photo.jpg", "the ejected one");
    auto r = bulkEject(*db_, {path});
    ASSERT_EQ(r.successCount, 1) << r.lastError;
    const std::string ejected = EjectedFilesOps::getAll(*db_).at(0).ejected_path;
    ASSERT_FALSE(fs::exists(path));
    std::ofstream(path, std::ios::binary) << "a newer, different photograph";

    r = bulkUndoEject(*db_, {ejected}, false);
    EXPECT_EQ(r.successCount, 0);
    EXPECT_EQ(r.failureCount, 1);
    EXPECT_NE(r.lastError.find("already at"), std::string::npos) << r.lastError;
    std::ifstream in(path, std::ios::binary);
    std::string now_there((std::istreambuf_iterator<char>(in)), {});
    EXPECT_EQ(now_there, "a newer, different photograph");
    EXPECT_TRUE(fs::exists(ejected));
    EXPECT_EQ(EjectedFilesOps::getAll(*db_).size(), 1u);

    // With the way clear the same restore works.
    fs::remove(path);
    r = bulkUndoEject(*db_, {ejected}, false);
    EXPECT_EQ(r.successCount, 1) << r.lastError;
    EXPECT_TRUE(fs::exists(path));
}

// API-FIX-1: "eject errors" takes files that failed, not files that are
// only queued (-99) or held back (-2); and its undo replaces nothing.
TEST_F(EjectServiceTest, EjectErrorsTakesOnlyFailuresAndItsUndoReplacesNothing)
{
    const std::string failed = addFile("e/failed.jpg", "failed", -1);
    const std::string queued = addFile("e/queued.jpg", "queued", -99);
    const std::string held = addFile("e/held.jpg", "held", -2);

    auto r = ejectErrored(*db_);
    EXPECT_EQ(r.successCount, 1) << r.lastError;
    EXPECT_FALSE(fs::exists(failed));
    EXPECT_TRUE(fs::exists(queued));
    EXPECT_TRUE(fs::exists(held));
    ASSERT_EQ(EjectedFilesOps::getAll(*db_).size(), 1u);
    const std::string ejected = EjectedFilesOps::getAll(*db_).at(0).ejected_path;

    std::ofstream(failed, std::ios::binary) << "something else";
    r = undoEjectErrored(*db_);
    EXPECT_EQ(r.successCount, 0);
    EXPECT_EQ(r.failureCount, 1);
    EXPECT_NE(r.lastError.find("already at"), std::string::npos) << r.lastError;
    std::ifstream in(failed, std::ios::binary);
    std::string now_there((std::istreambuf_iterator<char>(in)), {});
    EXPECT_EQ(now_there, "something else");
    EXPECT_TRUE(fs::exists(ejected));
    EXPECT_EQ(EjectedFilesOps::getAll(*db_).size(), 1u);

    fs::remove(failed);
    r = undoEjectErrored(*db_);
    EXPECT_EQ(r.successCount, 1) << r.lastError;
    EXPECT_TRUE(fs::exists(failed));
    EXPECT_TRUE(EjectedFilesOps::getAll(*db_).empty());
}

TEST_F(EjectServiceTest, FilesOnADisconnectedVolumeAreSkippedNotFailed)
{
    const std::string offline = "/Volumes/vurio_test_volume_that_is_not_mounted/photo.jpg";
    auto r = bulkEject(*db_, {offline});
    EXPECT_EQ(r.skippedUnavailable, 1);
    EXPECT_EQ(r.failureCount, 0);
    EXPECT_EQ(r.successCount, 0);

    // The same for a restore whose original home is offline: the ejected
    // copy stays where it is and its history is kept.
    const std::string ejected = addFile("ejected_x/photo.jpg", "kept");
    const int id = ScannedFilesOps::getByPath(*db_, ejected).value().id;
    ASSERT_TRUE(EjectedFilesOps::insert(*db_, {id, ejected, offline, "photo.jpg", kLocation, ""}));
    r = bulkUndoEject(*db_, {ejected}, false);
    EXPECT_EQ(r.skippedUnavailable, 1);
    EXPECT_EQ(r.failureCount, 0);
    EXPECT_TRUE(fs::exists(ejected));
    EXPECT_EQ(EjectedFilesOps::getAll(*db_).size(), 1u);
}

TEST_F(EjectServiceTest, EverythingRecordedAboutAFileFollowsItOutAndBack)
{
    const std::string path = addFile("a/photo.jpg", "pixels");
    const std::string other = addFile("b/other.jpg", "other");
    const int id = ScannedFilesOps::getByPath(*db_, path).value().id;
    const int other_id = ScannedFilesOps::getByPath(*db_, other).value().id;
    const int group = DuplicateGroupsOps::createGroup(*db_, "EMBEDDING", id, path, 6, "", 0.95);
    ASSERT_GT(group, 0);
    ASSERT_TRUE(DuplicateGroupsOps::addMember(*db_, group, id, path, 1.0, 6, "", true));
    ASSERT_TRUE(DuplicateGroupsOps::addMember(*db_, group, other_id, other, 0.97, 5, "", false));
    ASSERT_TRUE(ThumbnailCacheOps::upsertThumbnail(*db_, {0, path, "/cache/t.jpg", 256, 0, 1, 1, 1, 1}));
    ASSERT_TRUE(ProcessingErrorsOps::insertError(*db_, path, ServerMode::EMBEDDING, 5, "note", "test"));

    auto r = bulkEject(*db_, {path});
    ASSERT_EQ(r.successCount, 1) << r.lastError;

    const std::string folder = setting(std::string("ejectionPath:") + kLocation);
    ASSERT_FALSE(folder.empty());
    EXPECT_EQ(fs::path(folder).parent_path().string(), media_) << "the ejection folder lives under the media root";
    EXPECT_EQ(fs::path(folder).filename().string().rfind("ejected_", 0), 0u);
    const std::string ejected = (fs::path(folder) / "photo.jpg").string();
    EXPECT_EQ(read(ejected), "pixels");

    auto row = ScannedFilesOps::getByPath(*db_, ejected);
    ASSERT_TRUE(row.has_value());
    EXPECT_EQ(row->id, id) << "the same row, moved";
    EXPECT_EQ(row->relative_path, fs::path(folder).filename().string() + "/photo.jpg");
    EXPECT_FALSE(ScannedFilesOps::getByPath(*db_, path).has_value());
    EXPECT_TRUE(ThumbnailCacheOps::getThumbnail(*db_, ejected, 256).has_value());
    EXPECT_EQ(count("SELECT COUNT(*) FROM processing_errors WHERE file_path LIKE '%/ejected_%/photo.jpg'"), 1);
    EXPECT_EQ(count("SELECT COUNT(*) FROM duplicate_members WHERE file_path LIKE '%/ejected_%/photo.jpg'"), 1);
    EXPECT_EQ(DuplicateGroupsOps::getGroupById(*db_, group).value().representative_file_path, ejected);
    auto history = EjectedFilesOps::getByEjectedPath(*db_, ejected);
    ASSERT_TRUE(history.has_value());
    EXPECT_EQ(history->original_file_path, path);
    EXPECT_EQ(history->original_relative_path, "a/photo.jpg");

    // Ejecting it again is a no-op that counts as done.
    r = bulkEject(*db_, {ejected});
    EXPECT_EQ(r.successCount, 1);
    EXPECT_EQ(r.failureCount, 0);
    EXPECT_EQ(EjectedFilesOps::getAll(*db_).size(), 1u);

    // Restore it by naming where it used to be.
    r = bulkUndoEject(*db_, {path}, false);
    ASSERT_EQ(r.successCount, 1) << r.lastError;
    EXPECT_EQ(r.failureCount, 0);
    EXPECT_EQ(read(path), "pixels");
    row = ScannedFilesOps::getByPath(*db_, path);
    ASSERT_TRUE(row.has_value());
    EXPECT_EQ(row->id, id);
    EXPECT_EQ(row->relative_path, "a/photo.jpg");
    EXPECT_TRUE(ThumbnailCacheOps::getThumbnail(*db_, path, 256).has_value());
    EXPECT_EQ(count("SELECT COUNT(*) FROM processing_errors WHERE file_path LIKE '%/ejected_%'"), 0);
    EXPECT_EQ(count("SELECT COUNT(*) FROM duplicate_members WHERE file_path LIKE '%/ejected_%'"), 0);
    EXPECT_EQ(DuplicateGroupsOps::getGroupById(*db_, group).value().representative_file_path, path);
    EXPECT_TRUE(EjectedFilesOps::getAll(*db_).empty());

    // The folder was emptied, so it and its setting are gone.
    EXPECT_FALSE(fs::exists(folder));
    EXPECT_TRUE(setting(std::string("ejectionPath:") + kLocation).empty());
}

TEST_F(EjectServiceTest, ARecordedEjectionFolderThatWasDeletedIsMadeAgain)
{
    const std::string first = addFile("a/one.jpg", "1");
    const std::string second = addFile("a/two.jpg", "2");
    ASSERT_EQ(bulkEject(*db_, {first}).successCount, 1);
    const std::string folder = setting(std::string("ejectionPath:") + kLocation);
    ASSERT_TRUE(fs::exists(folder));

    // Someone empties the trash folder by hand.
    fs::remove_all(folder);
    auto r = bulkEject(*db_, {second});
    EXPECT_EQ(r.successCount, 1) << r.lastError;
    EXPECT_EQ(setting(std::string("ejectionPath:") + kLocation), folder) << "the same folder, not a second one";
    EXPECT_EQ(read((fs::path(folder) / "two.jpg").string()), "2");

    // The first file's copy is gone for good: restoring it fails, forgets
    // its history, and leaves the other alone.
    r = bulkUndoEject(*db_, {(fs::path(folder) / "one.jpg").string()}, false);
    EXPECT_EQ(r.successCount, 0);
    EXPECT_EQ(r.failureCount, 1);
    EXPECT_EQ(EjectedFilesOps::getAll(*db_).size(), 1u);
    EXPECT_TRUE(fs::exists(fs::path(folder) / "two.jpg"));
}

TEST_F(EjectServiceTest, RestoringSomethingNeverEjectedFailsOnce)
{
    const std::string path = addFile("a/photo.jpg", "pixels");
    auto r = bulkUndoEject(*db_, {path}, false);
    EXPECT_EQ(r.successCount, 0);
    EXPECT_EQ(r.failureCount, 1) << "one file asked for, one failure";
    EXPECT_NE(r.lastError.find("No ejection history"), std::string::npos) << r.lastError;
    EXPECT_TRUE(fs::exists(path));

    // Mixed request: the known one is restored, the unknown one counted once.
    ASSERT_EQ(bulkEject(*db_, {path}).successCount, 1);
    r = bulkUndoEject(*db_, {path, (fs::path(media_) / "a" / "nope.jpg").string()}, false);
    EXPECT_EQ(r.successCount, 1);
    EXPECT_EQ(r.failureCount, 1);
}

TEST_F(EjectServiceTest, AFileStrandedInTheEjectionFolderWithNoHistoryGoesBackToTheRoot)
{
    const std::string path = addFile("a/photo.jpg", "pixels");
    ASSERT_EQ(bulkEject(*db_, {path}).successCount, 1);
    const std::string folder = setting(std::string("ejectionPath:") + kLocation);
    const std::string ejected = (fs::path(folder) / "photo.jpg").string();
    const int id = ScannedFilesOps::getByPath(*db_, ejected).value().id;
    ASSERT_TRUE(EjectedFilesOps::deleteAll(*db_));

    auto r = bulkUndoEject(*db_, {ejected}, false);
    ASSERT_EQ(r.successCount, 1) << r.lastError;
    // Its old sub-folder is not known any more; it lands in the media root.
    const std::string restored = (fs::path(media_) / "photo.jpg").string();
    EXPECT_EQ(read(restored), "pixels");
    auto row = ScannedFilesOps::getByPath(*db_, restored);
    ASSERT_TRUE(row.has_value());
    EXPECT_EQ(row->id, id);
    EXPECT_EQ(row->relative_path, "photo.jpg");
}

TEST_F(EjectServiceTest, UndoAllRestoresEjectedFilesButNotErroredOrIgnoredOnes)
{
    const std::string plain = addFile("a/plain.jpg", "plain");
    const std::string broken = addFile("a/broken.jpg", "broken", -1);
    ASSERT_EQ(bulkEject(*db_, {plain}).successCount, 1);
    ASSERT_EQ(ejectErrored(*db_).successCount, 1);
    ASSERT_EQ(EjectedFilesOps::getAll(*db_).size(), 2u);

    auto r = bulkUndoEject(*db_, {}, true);
    EXPECT_EQ(r.successCount, 1);
    EXPECT_EQ(r.failureCount, 0);
    EXPECT_TRUE(fs::exists(plain));
    EXPECT_FALSE(fs::exists(broken)) << "errored files have their own undo";
    EXPECT_EQ(EjectedFilesOps::getAll(*db_).size(), 1u);
}

TEST_F(EjectServiceTest, ErroredFilesAreSetAsideAndUndoMakesThemFreshAgain)
{
    const std::string fine = addFile("a/fine.jpg", "fine", 2);
    const std::string bad1 = addFile("a/clash.jpg", "bad one", -1);
    const std::string bad2 = addFile("b/clash.jpg", "bad two", -7);
    const std::string ignored = addFile("b/ignored.jpg", "ignored", 3);
    ASSERT_TRUE(ProcessingErrorsOps::insertError(*db_, bad1, ServerMode::EMBEDDING, 1, "decode failed", "test"));
    ASSERT_TRUE(ProcessingErrorsOps::insertError(*db_, bad2, ServerMode::EMBEDDING, 7, "decode failed", "test"));
    const int id1 = ScannedFilesOps::getByPath(*db_, bad1).value().id;

    auto r = ejectErrored(*db_);
    EXPECT_EQ(r.successCount, 2) << r.lastError;
    EXPECT_EQ(r.failureCount, 0);
    EXPECT_TRUE(fs::exists(fine));
    EXPECT_TRUE(fs::exists(ignored));
    EXPECT_FALSE(fs::exists(bad1));
    EXPECT_FALSE(fs::exists(bad2));

    const std::string folder = setting(std::string("ejectionPathErrored:") + kLocation);
    ASSERT_FALSE(folder.empty());
    EXPECT_EQ(fs::path(folder).filename().string().rfind("errored_", 0), 0u);
    EXPECT_TRUE(setting(std::string("ejectionPath:") + kLocation).empty()) << "not the ordinary ejection folder";
    // Two files of one name: the second gets its own sub-folder, neither is lost.
    const std::string in1 = (fs::path(folder) / "clash.jpg").string();
    const std::string in2 = (fs::path(folder) / "clash.jpg_1" / "clash.jpg").string();
    ASSERT_TRUE(fs::exists(in1));
    ASSERT_TRUE(fs::exists(in2));
    std::vector<std::string> contents{read(in1), read(in2)};
    std::sort(contents.begin(), contents.end());
    EXPECT_EQ(contents, (std::vector<std::string>{"bad one", "bad two"}));
    EXPECT_EQ(EjectedFilesOps::getAll(*db_).size(), 2u);
    EXPECT_EQ(count("SELECT COUNT(*) FROM processing_errors WHERE file_path LIKE '%/errored_%'"), 2);
    EXPECT_EQ(count("SELECT COUNT(*) FROM scanned_files WHERE file_path LIKE '%/errored_%' AND processed < 0"), 2);

    // Running it again moves nothing more.
    r = ejectErrored(*db_);
    EXPECT_EQ(r.successCount, 2);
    EXPECT_EQ(r.failureCount, 0);
    EXPECT_EQ(EjectedFilesOps::getAll(*db_).size(), 2u);

    // The ignored undo does not touch errored files.
    r = undoEjectIgnored(*db_);
    EXPECT_EQ(r.successCount, 0);
    EXPECT_FALSE(fs::exists(bad1));

    r = undoEjectErrored(*db_);
    EXPECT_EQ(r.successCount, 2);
    EXPECT_EQ(r.failureCount, 0);
    EXPECT_EQ(read(bad1), "bad one");
    EXPECT_EQ(read(bad2), "bad two");
    EXPECT_EQ(ScannedFilesOps::getByPath(*db_, bad1).value().id, id1);
    EXPECT_EQ(processedOf(bad1), 0) << "back to unprocessed, to be tried again";
    EXPECT_EQ(processedOf(bad2), 0);
    EXPECT_EQ(count("SELECT COUNT(*) FROM processing_errors"), 0) << "their errors are cleared";
    EXPECT_TRUE(EjectedFilesOps::getAll(*db_).empty());
    EXPECT_FALSE(fs::exists(folder));
    EXPECT_TRUE(setting(std::string("ejectionPathErrored:") + kLocation).empty());
    EXPECT_EQ(processedOf(fine), 2);
}

TEST_F(EjectServiceTest, IgnoredFilesAreSetAsideAndUndoKeepsTheirErrors)
{
    const std::string ignored = addFile("a/ignored.jpg", "ignored", 3);
    const std::string bad = addFile("a/bad.jpg", "bad", -1);
    ASSERT_TRUE(ProcessingErrorsOps::insertError(*db_, ignored, ServerMode::EMBEDDING, 3, "too small", "test"));

    auto r = ejectIgnored(*db_);
    EXPECT_EQ(r.successCount, 1) << r.lastError;
    EXPECT_FALSE(fs::exists(ignored));
    EXPECT_TRUE(fs::exists(bad));
    const std::string folder = setting(std::string("ejectionPathIgnored:") + kLocation);
    ASSERT_FALSE(folder.empty());
    EXPECT_EQ(fs::path(folder).filename().string().rfind("ignored_", 0), 0u);
    EXPECT_EQ(read((fs::path(folder) / "ignored.jpg").string()), "ignored");

    r = undoEjectIgnored(*db_);
    EXPECT_EQ(r.successCount, 1);
    EXPECT_EQ(read(ignored), "ignored");
    EXPECT_EQ(processedOf(ignored), 0);
    EXPECT_EQ(count("SELECT COUNT(*) FROM processing_errors"), 1) << "only the errored undo clears errors";
    EXPECT_FALSE(fs::exists(folder));
    EXPECT_TRUE(setting(std::string("ejectionPathIgnored:") + kLocation).empty());
}

TEST_F(EjectServiceTest, CategoryEjectReportsWhatItCouldNotMove)
{
    addFile("a/vanished.jpg", "", -1, /*on_disk=*/false);
    addFile("a/orphan.jpg", "x", -1, true, "mediaLocation:unknown");
    const std::string good = addFile("a/good.jpg", "good", -1);

    auto r = ejectErrored(*db_);
    EXPECT_EQ(r.successCount, 1);
    EXPECT_EQ(r.failureCount, 2);
    EXPECT_FALSE(r.lastError.empty());
    EXPECT_FALSE(fs::exists(good));
    EXPECT_EQ(EjectedFilesOps::getAll(*db_).size(), 1u);

    // The set-aside copy disappears: undo fails for it and forgets it.
    fs::remove_all(setting(std::string("ejectionPathErrored:") + kLocation));
    r = undoEjectErrored(*db_);
    EXPECT_EQ(r.successCount, 0);
    EXPECT_EQ(r.failureCount, 1);
    EXPECT_TRUE(EjectedFilesOps::getAll(*db_).empty());

    // With nothing set aside, both undos are quiet no-ops.
    r = undoEjectErrored(*db_);
    EXPECT_EQ(r.successCount + r.failureCount, 0);
}

TEST_F(VerifiedMoveTest, FailuresLeaveNoHalfWrittenDestination)
{
    const std::filesystem::path missing = dir_ / "missing.bin";
    const std::filesystem::path dest = dir_ / "dest.bin";

    VerifiedMoveResult r = copyFileVerified(missing, dest);
    EXPECT_FALSE(r.ok);
    EXPECT_FALSE(r.error.empty());
    EXPECT_FALSE(std::filesystem::exists(dest));

    r = moveFileVerified(missing, dest);
    EXPECT_FALSE(r.ok);
    EXPECT_FALSE(r.wasRename);
    EXPECT_FALSE(r.error.empty());
    EXPECT_FALSE(std::filesystem::exists(dest));

    // A destination whose folder does not exist.
    const std::filesystem::path src = dir_ / "src.bin";
    { std::ofstream(src) << "data"; }
    r = copyFileVerified(src, dir_ / "no-such-folder" / "dest.bin");
    EXPECT_FALSE(r.ok);
    EXPECT_TRUE(std::filesystem::exists(src)) << "the source is never touched by a failed copy";
    r = moveFileVerified(src, dir_ / "no-such-folder" / "dest.bin");
    EXPECT_FALSE(r.ok);
    EXPECT_TRUE(std::filesystem::exists(src));
}

TEST_F(VerifiedMoveTest, CopyKeepsTheModificationTimeAndHandlesAnEmptyFile)
{
    const std::filesystem::path src = dir_ / "src.bin";
    const std::filesystem::path dest = dir_ / "dest.bin";
    { std::ofstream(src) << "data"; }
    const auto stamp = std::filesystem::file_time_type::clock::now() - std::chrono::hours(48);
    std::filesystem::last_write_time(src, stamp);

    VerifiedMoveResult r = copyFileVerified(src, dest);
    ASSERT_TRUE(r.ok) << r.error;
    EXPECT_EQ(std::filesystem::last_write_time(dest), std::filesystem::last_write_time(src));

    const std::filesystem::path empty = dir_ / "empty.bin";
    { std::ofstream touch(empty); }
    r = copyFileVerified(empty, dir_ / "empty-copy.bin");
    ASSERT_TRUE(r.ok) << r.error;
    EXPECT_EQ(std::filesystem::file_size(dir_ / "empty-copy.bin"), 0u);
}

// AUDIT-1 / EJECT-FOLD-1: an eject and a restore each leave a row in the
// audit trail, and an ejected photo is folded only once it is old enough.
#include "database/audit_ops.hpp"
#include "database/duplicate_groups_ops.hpp"
#include <Poco/Data/Session.h>

TEST_F(EjectCollisionTest, EjectAndRestoreAreAuditedAndOldEjectsFold) {
    // The fold query reads group membership to find the day a photo shows on.
    DuplicateGroupsOps::ensureTables(*db_manager_);
    auto ejected = bulkEject(*db_manager_, {test_file1_}, "tester");
    ASSERT_EQ(ejected.successCount, 1);

    auto events = AuditOps::list(*db_manager_);
    ASSERT_EQ(events.size(), 1u);
    EXPECT_EQ(events[0].event, "eject");
    EXPECT_EQ(events[0].file_path, test_file1_);
    EXPECT_EQ(events[0].actor, "tester");
    EXPECT_GT(events[0].file_id, 0);
    EXPECT_NE(events[0].detail.find("ejected_"), std::string::npos);

    // Just ejected: old enough for "at once", not for a day.
    auto now = EjectedFilesOps::folded(*db_manager_, 0);
    ASSERT_EQ(now.size(), 1u);
    EXPECT_FALSE(now[0].day.empty());
    EXPECT_TRUE(EjectedFilesOps::folded(*db_manager_, 24).empty());

    {
        auto lease = db_manager_->acquireSessionLease();
        lease.get() << "UPDATE ejected_files_history SET ejected_at = datetime('now', '-25 hours')",
            Poco::Data::Keywords::now;
    }
    auto old = EjectedFilesOps::folded(*db_manager_, 24);
    ASSERT_EQ(old.size(), 1u);
    EXPECT_EQ(old[0].file_id, events[0].file_id);
    EXPECT_TRUE(EjectedFilesOps::folded(*db_manager_, 48).empty());

    auto restored = bulkUndoEject(*db_manager_, {old[0].ejected_path}, false, "tester");
    ASSERT_EQ(restored.successCount, 1);
    EXPECT_TRUE(EjectedFilesOps::folded(*db_manager_, 0).empty());

    events = AuditOps::list(*db_manager_);
    ASSERT_EQ(events.size(), 2u);
    EXPECT_EQ(events[0].event, "restore");
    EXPECT_EQ(events[0].file_path, old[0].ejected_path);
    EXPECT_NE(events[0].detail.find(test_file1_), std::string::npos);
    EXPECT_EQ(AuditOps::list(*db_manager_, "eject").size(), 1u);
}

// AUDIT-1: the category ejects, their undo and the purge leave a row per
// file, saying which category, with the actor of the request that asked.
#include <nlohmann/json.hpp>

TEST_F(EjectServiceTest, CategoryEjectsTheirUndoAndThePurgeAreAudited)
{
    const std::string bad = addFile("a/bad.jpg", "bad", -1);
    const std::string ignored = addFile("a/ignored.jpg", "ignored", 3);
    const std::string kept = addFile("a/kept.jpg", "kept", -1);
    const int bad_id = ScannedFilesOps::getByPath(*db_, bad).value().id;

    {
        Audit::ActorScope who("the settings window");
        EXPECT_EQ(Audit::ActorScope::current(), "the settings window");
        ASSERT_EQ(ejectErrored(*db_).successCount, 2);
        {
            Audit::ActorScope inner("someone else");
            ASSERT_EQ(ejectIgnored(*db_).successCount, 1);
        }
        EXPECT_EQ(Audit::ActorScope::current(), "the settings window") << "a scope ends where it began";
    }
    EXPECT_EQ(Audit::ActorScope::current(), "");

    auto events = AuditOps::list(*db_);
    ASSERT_EQ(events.size(), 3u);
    EXPECT_EQ(AuditOps::count(*db_), 3);
    // Newest first: the ignored one, then the two errored.
    EXPECT_EQ(events[0].event, "eject");
    EXPECT_EQ(events[0].file_path, ignored);
    EXPECT_EQ(events[0].actor, "someone else");
    auto detail = nlohmann::json::parse(events[0].detail);
    EXPECT_EQ(detail.value("category", ""), "ignored");
    EXPECT_NE(detail.value("to", "").find("/ignored_"), std::string::npos);
    for (size_t i = 1; i < 3; ++i)
    {
        EXPECT_EQ(events[i].actor, "the settings window");
        detail = nlohmann::json::parse(events[i].detail);
        EXPECT_EQ(detail.value("category", ""), "errored");
        EXPECT_TRUE(fs::exists(detail.value("to", ""))) << "the trail says where the file went";
    }

    // Ejecting again moves nothing and so records nothing.
    ASSERT_EQ(ejectErrored(*db_).successCount, 2);
    EXPECT_EQ(AuditOps::count(*db_), 3);

    // One errored file comes back by its own undo; its row names the path
    // it was ejected to and the one it is restored at.
    const std::string errored_folder = setting(std::string("ejectionPathErrored:") + kLocation);
    fs::remove(fs::path(errored_folder) / "kept.jpg"); // gone by hand: cannot be restored
    auto undone = undoEjectErrored(*db_);
    EXPECT_EQ(undone.successCount, 1);
    EXPECT_EQ(undone.failureCount, 1);
    auto restores = AuditOps::list(*db_, "restore");
    ASSERT_EQ(restores.size(), 1u) << "only what was restored";
    EXPECT_EQ(restores[0].file_id, bad_id);
    EXPECT_EQ(restores[0].actor, "") << "no request, no actor";
    detail = nlohmann::json::parse(restores[0].detail);
    EXPECT_EQ(detail.value("to", ""), bad);
    EXPECT_EQ(detail.value("category", ""), "errored");
    (void)kept;

    // The purge forgets the ignored file, which is still set aside.
    {
        Audit::ActorScope who("purger");
        auto purged = purgeEjected(*db_, nullptr);
        EXPECT_EQ(purged.successCount, 1);
    }
    auto purges = AuditOps::list(*db_, "purge");
    ASSERT_EQ(purges.size(), 1u);
    EXPECT_EQ(purges[0].actor, "purger");
    EXPECT_NE(purges[0].file_path.find("/ignored_"), std::string::npos);
    EXPECT_TRUE(fs::exists(purges[0].file_path)) << "a purge removes records, not the file";
    EXPECT_EQ(nlohmann::json::parse(purges[0].detail).value("original", ""), ignored);

    // Pages: newest first, continued below the last row of the page before.
    EXPECT_EQ(AuditOps::count(*db_), 5);
    EXPECT_EQ(AuditOps::count(*db_, "eject"), 3);
    EXPECT_EQ(AuditOps::kinds(*db_), (std::vector<std::string>{"eject", "purge", "restore"}));
    auto page = AuditOps::list(*db_, "", 2);
    ASSERT_EQ(page.size(), 2u);
    EXPECT_EQ(page[0].event, "purge");
    auto next = AuditOps::list(*db_, "", 2, page.back().id);
    ASSERT_EQ(next.size(), 2u);
    EXPECT_LT(next[0].id, page.back().id);
    auto last = AuditOps::list(*db_, "", 2, next.back().id);
    ASSERT_EQ(last.size(), 1u);
    EXPECT_TRUE(AuditOps::list(*db_, "", 2, last.back().id).empty());
    EXPECT_EQ(AuditOps::list(*db_, "eject", 2, events[0].id).size(), 2u) << "a filter and a page together";
}

// EJECT-FOLD-2: a day's ejects folded and unfolded by hand. The state is
// two columns of the photo's row in ejected_files_history.
namespace {
    // The fold state of the only ejected photo, read as the server reads it.
    bool onlyOneIsFolded(DatabaseManager& db, bool auto_fold, int after_hours) {
        auto states = EjectedFilesOps::foldStates(db, auto_fold, after_hours);
        EXPECT_EQ(states.size(), 1u);
        return !states.empty() && states[0].folded;
    }
    void ageColumn(DatabaseManager& db, const std::string& column, const std::string& modifier) {
        auto lease = db.acquireSessionLease();
        lease.get() << "UPDATE ejected_files_history SET " + column + " = datetime('now', '" + modifier + "')",
            Poco::Data::Keywords::now;
    }
}

TEST_F(EjectCollisionTest, FreshEjectIsFoldedByHand) {
    DuplicateGroupsOps::ensureTables(*db_manager_);
    ASSERT_EQ(bulkEject(*db_manager_, {test_file1_, test_file2_}, "tester").successCount, 2);

    // Just ejected, a day's delay: both are shown on their own.
    auto states = EjectedFilesOps::foldStates(*db_manager_, true, 24);
    ASSERT_EQ(states.size(), 2u);
    EXPECT_FALSE(states[0].folded);
    EXPECT_FALSE(states[1].folded);
    EXPECT_FALSE(states[0].day.empty());
    EXPECT_TRUE(EjectedFilesOps::folded(*db_manager_, 24).empty());

    // One of them folded by hand: only that one, and at once.
    EXPECT_EQ(EjectedFilesOps::setFolded(*db_manager_, {states[0].file_id}, true), 1);
    auto folded = EjectedFilesOps::folded(*db_manager_, 24);
    ASSERT_EQ(folded.size(), 1u);
    EXPECT_EQ(folded[0].file_id, states[0].file_id);
    EXPECT_EQ(EjectedFilesOps::foldStates(*db_manager_, true, 24).size(), 2u);

    // Nothing to change is not an error, and an unknown id changes nothing.
    EXPECT_EQ(EjectedFilesOps::setFolded(*db_manager_, {}, true), 0);
    EXPECT_EQ(EjectedFilesOps::setFolded(*db_manager_, {987654}, true), 0);
}

TEST_F(EjectCollisionTest, OldEjectUnfoldedByHandFoldsAgainAfterTheDelay) {
    DuplicateGroupsOps::ensureTables(*db_manager_);
    ASSERT_EQ(bulkEject(*db_manager_, {test_file1_}, "tester").successCount, 1);
    ageColumn(*db_manager_, "ejected_at", "-25 hours");
    ASSERT_TRUE(onlyOneIsFolded(*db_manager_, true, 24));
    const int id = EjectedFilesOps::foldStates(*db_manager_, true, 24)[0].file_id;

    // Unfolded: the clock starts again, so the eject's age no longer folds it.
    EXPECT_EQ(EjectedFilesOps::setFolded(*db_manager_, {id}, false), 1);
    EXPECT_FALSE(onlyOneIsFolded(*db_manager_, true, 24));

    // The delay has passed since the unfold: folded again, with no hand in it.
    ageColumn(*db_manager_, "unfolded_at", "-25 hours");
    EXPECT_TRUE(onlyOneIsFolded(*db_manager_, true, 24));
    EXPECT_FALSE(onlyOneIsFolded(*db_manager_, true, 48));

    // A photo folded by hand and then unfolded is shown again too.
    EXPECT_EQ(EjectedFilesOps::setFolded(*db_manager_, {id}, true), 1);
    EXPECT_TRUE(onlyOneIsFolded(*db_manager_, true, 48));
    EXPECT_EQ(EjectedFilesOps::setFolded(*db_manager_, {id}, false), 1);
    EXPECT_FALSE(onlyOneIsFolded(*db_manager_, true, 24));
}

TEST_F(EjectCollisionTest, WithAutomaticFoldingOffOnlyTheHandFolds) {
    DuplicateGroupsOps::ensureTables(*db_manager_);
    ASSERT_EQ(bulkEject(*db_manager_, {test_file1_}, "tester").successCount, 1);
    ageColumn(*db_manager_, "ejected_at", "-1000 hours");
    const int id = EjectedFilesOps::foldStates(*db_manager_, false, 24)[0].file_id;

    // However old, it is shown while automatic folding is off.
    EXPECT_FALSE(onlyOneIsFolded(*db_manager_, false, 24));
    EXPECT_FALSE(onlyOneIsFolded(*db_manager_, false, 0));

    // The fold by hand still works.
    EXPECT_EQ(EjectedFilesOps::setFolded(*db_manager_, {id}, true), 1);
    EXPECT_TRUE(onlyOneIsFolded(*db_manager_, false, 24));

    // And an unfold stays open for good, however long ago it was.
    EXPECT_EQ(EjectedFilesOps::setFolded(*db_manager_, {id}, false), 1);
    ageColumn(*db_manager_, "unfolded_at", "-1000 hours");
    EXPECT_FALSE(onlyOneIsFolded(*db_manager_, false, 24));
    // Until automatic folding is switched on again.
    EXPECT_TRUE(onlyOneIsFolded(*db_manager_, true, 24));
}

TEST_F(EjectCollisionTest, FoldStateIsGoneAfterARestore) {
    DuplicateGroupsOps::ensureTables(*db_manager_);
    ASSERT_EQ(bulkEject(*db_manager_, {test_file1_}, "tester").successCount, 1);
    auto states = EjectedFilesOps::foldStates(*db_manager_, true, 24);
    ASSERT_EQ(states.size(), 1u);
    ASSERT_EQ(EjectedFilesOps::setFolded(*db_manager_, {states[0].file_id}, true), 1);
    ASSERT_TRUE(onlyOneIsFolded(*db_manager_, true, 24));

    ASSERT_EQ(bulkUndoEject(*db_manager_, {states[0].ejected_path}, false, "tester").successCount, 1);
    EXPECT_TRUE(EjectedFilesOps::foldStates(*db_manager_, true, 24).empty());

    // Ejected again, it starts as any fresh eject: shown, never unfolded.
    ASSERT_EQ(bulkEject(*db_manager_, {test_file1_}, "tester").successCount, 1);
    EXPECT_FALSE(onlyOneIsFolded(*db_manager_, true, 24));
    int never_unfolded = 0;
    {
        auto lease = db_manager_->acquireSessionLease();
        lease.get() << "SELECT COUNT(*) FROM ejected_files_history WHERE manual_fold = 0 AND unfolded_at IS NULL",
            Poco::Data::Keywords::into(never_unfolded), Poco::Data::Keywords::now;
    }
    EXPECT_EQ(never_unfolded, 1);

    // Fold and unfold move no file, so they leave nothing in the audit trail.
    for (const auto& e : AuditOps::list(*db_manager_))
        EXPECT_TRUE(e.event == "eject" || e.event == "restore") << e.event;
}

// A catalogue made before EJECT-FOLD-2 gains the two columns when it is
// opened, and its ejects keep folding by their age.
TEST_F(EjectCollisionTest, OlderCatalogueGainsTheFoldColumns) {
    DuplicateGroupsOps::ensureTables(*db_manager_);
    {
        auto lease = db_manager_->acquireSessionLease();
        lease.get() << "DROP TABLE ejected_files_history", Poco::Data::Keywords::now;
        lease.get() << "CREATE TABLE ejected_files_history ("
                       "file_id INTEGER PRIMARY KEY, ejected_path TEXT NOT NULL UNIQUE, "
                       "original_file_path TEXT NOT NULL, original_relative_path TEXT NOT NULL, "
                       "original_location_key TEXT NOT NULL, ejected_at TIMESTAMP DEFAULT CURRENT_TIMESTAMP, "
                       "FOREIGN KEY (file_id) REFERENCES scanned_files(id) ON DELETE CASCADE)",
            Poco::Data::Keywords::now;
    }
    ASSERT_TRUE(EjectedFilesOps::ensureTable(*db_manager_));
    ASSERT_TRUE(EjectedFilesOps::ensureTable(*db_manager_)) << "a second start must find the columns there";

    ASSERT_EQ(bulkEject(*db_manager_, {test_file1_}, "tester").successCount, 1);
    EXPECT_FALSE(onlyOneIsFolded(*db_manager_, true, 24));
    ageColumn(*db_manager_, "ejected_at", "-25 hours");
    EXPECT_TRUE(onlyOneIsFolded(*db_manager_, true, 24));
    const int id = EjectedFilesOps::foldStates(*db_manager_, true, 24)[0].file_id;
    EXPECT_EQ(EjectedFilesOps::setFolded(*db_manager_, {id}, false), 1);
    EXPECT_FALSE(onlyOneIsFolded(*db_manager_, true, 24));
}
