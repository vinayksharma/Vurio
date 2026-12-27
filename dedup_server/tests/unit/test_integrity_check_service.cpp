// The library integrity check (Settings > Advanced): files that are gone
// from disk leave the database together with everything recorded about
// them, duplicate groups are repaired or removed, orphaned cache rows and
// error rows are cleaned, and the scheduler it paused is running again
// afterwards. It deletes rows, so what it leaves alone matters as much as
// what it removes.

#include <gtest/gtest.h>
#include <Poco/Data/Session.h>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <future>
#include <string>
#include <thread>

#include "config/config_manager_factory.hpp"
#include "config/unified_observable_config.hpp"
#include "core/media_backfill.hpp"
#include "database/database_manager.hpp"
#include "database/duplicate_groups_ops.hpp"
#include "database/ejected_files_ops.hpp"
#include "database/image_artifacts_ops.hpp"
#include "database/places_ops.hpp"
#include "database/preview_cache_ops.hpp"
#include "database/processing_errors_ops.hpp"
#include "database/scanned_files_ops.hpp"
#include "database/thumbnail_cache_ops.hpp"
#include "database/user_settings_ops.hpp"
#include "orchestration/integrity_check_service.hpp"
#include "orchestration/scheduler_service.hpp"
#include "orchestration/thread_pool_manager.hpp"

using namespace MediaDedup;
using namespace MediaDedup::Orchestration;
using Poco::Data::Keywords::into;
using Poco::Data::Keywords::now;
using Poco::Data::Keywords::use;
namespace fs = std::filesystem;

class IntegrityCheckServiceTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        dir_ = fs::temp_directory_path() /
               ("vurio_integrity_" + std::string(::testing::UnitTest::GetInstance()->current_test_info()->name()));
        fs::remove_all(dir_);
        fs::create_directories(dir_ / "media");
        fs::create_directories(dir_ / "cache");

        cfg_ = ConfigManagerFactory::createForTesting("");
        db_ = std::make_shared<DatabaseManager>((dir_ / "library.sqlite").string());
        ASSERT_TRUE(db_->initialize());
        ASSERT_TRUE(ScannedFilesOps::ensureTable(*db_));
        ASSERT_TRUE(DuplicateGroupsOps::ensureTables(*db_));
        ASSERT_TRUE(EjectedFilesOps::ensureTable(*db_));
        ASSERT_TRUE(ImageArtifactsOps::ensureTable(*db_));
        ASSERT_TRUE(ProcessingErrorsOps::ensureTable(*db_));
        ASSERT_TRUE(ThumbnailCacheOps::ensureTable(*db_));
        ASSERT_TRUE(PreviewCacheOps::ensureTable(*db_));
        ASSERT_TRUE(PlacesOps::ensureTable(*db_));

        tpm_ = std::make_shared<ThreadPoolManager>(cfg_);
        tpm_->initialize();
        scheduler_ = std::make_shared<SchedulerService>(cfg_, tpm_);
        scheduler_->start();
        MediaBackfillHook::install(nullptr);
    }

    void TearDown() override
    {
        MediaBackfillHook::install(nullptr);
        waitUntilIdle();
        scheduler_->stop();
        tpm_->shutdownAndDrain(std::chrono::milliseconds(1000));
        scheduler_.reset();
        tpm_.reset();
        db_.reset();
        fs::remove_all(dir_);
    }

    // A scanned file; `on_disk` decides whether the file itself exists.
    int addFile(const std::string &name, bool on_disk)
    {
        const std::string path = (dir_ / "media" / name).string();
        if (on_disk)
            std::ofstream(path) << "pixels";
        ScannedFileRow row{0, path, name, "share", name, "{}", 100, std::nullopt, "[]", false, "loc1", "", std::nullopt, std::nullopt, std::nullopt};
        EXPECT_TRUE(ScannedFilesOps::upsert(*db_, row));
        return ScannedFilesOps::getByPath(*db_, path).value().id;
    }
    std::string pathOf(const std::string &name) const { return (dir_ / "media" / name).string(); }

    int group(const std::string &rep, const std::vector<std::string> &others)
    {
        auto r = ScannedFilesOps::getByPath(*db_, pathOf(rep)).value();
        int id = DuplicateGroupsOps::createGroup(*db_, "EMBEDDING", r.id, r.file_path, 100, "", 0.95);
        EXPECT_GT(id, 0);
        EXPECT_TRUE(DuplicateGroupsOps::addMember(*db_, id, r.id, r.file_path, 1.0, 100, "", true));
        for (const auto &name : others)
        {
            auto m = ScannedFilesOps::getByPath(*db_, pathOf(name)).value();
            EXPECT_TRUE(DuplicateGroupsOps::addMember(*db_, id, m.id, m.file_path, 0.97, 100, "", false));
        }
        return id;
    }

    int count(const std::string &sql)
    {
        auto lease = db_->acquireSessionLease();
        int n = -1;
        lease.get() << sql, into(n), now;
        return n;
    }

    void setProcessed(const std::string &name, int processed)
    {
        auto lease = db_->acquireSessionLease();
        std::string path = pathOf(name);
        lease.get() << "UPDATE scanned_files SET processed = ? WHERE file_path = ?", use(processed), use(path), now;
    }

    bool waitUntilIdle(std::chrono::seconds limit = std::chrono::seconds(30))
    {
        const auto deadline = std::chrono::steady_clock::now() + limit;
        while (IntegrityCheckService::status().is_running)
        {
            if (std::chrono::steady_clock::now() > deadline)
                return false;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        return true;
    }

    bool runCheck()
    {
        std::string error;
        if (!IntegrityCheckService::start(db_, cfg_, scheduler_, tpm_, error))
        {
            ADD_FAILURE() << "start refused: " << error;
            return false;
        }
        return waitUntilIdle();
    }

    fs::path dir_;
    std::shared_ptr<UnifiedObservableConfigManager> cfg_;
    std::shared_ptr<DatabaseManager> db_;
    std::shared_ptr<ThreadPoolManager> tpm_;
    std::shared_ptr<SchedulerService> scheduler_;
};

TEST_F(IntegrityCheckServiceTest, AHealthyLibraryIsLeftExactlyAsItWas)
{
    addFile("a.jpg", true);
    addFile("b.jpg", true);
    const int g = group("a.jpg", {"b.jpg"});
    ASSERT_TRUE(ThumbnailCacheOps::upsertThumbnail(
        *db_, {0, pathOf("a.jpg"), (dir_ / "cache" / "a.jpg").string(), 256, 0, 10, 1, 1, 1}));

    ASSERT_TRUE(runCheck());

    auto s = IntegrityCheckService::status();
    EXPECT_FALSE(s.is_running);
    EXPECT_EQ(s.current_phase, "Complete");
    EXPECT_EQ(s.progress, 100);
    EXPECT_EQ(s.files_removed, 0);
    EXPECT_EQ(s.groups_removed, 0);
    EXPECT_EQ(s.thumbnails_removed, 0);
    EXPECT_EQ(s.errors_removed, 0);
    EXPECT_EQ(ScannedFilesOps::count(*db_), 2);
    EXPECT_TRUE(DuplicateGroupsOps::getGroupById(*db_, g).has_value());
    EXPECT_EQ(count("SELECT COUNT(*) FROM thumbnail_cache"), 1);
    EXPECT_FALSE(scheduler_->isPaused()) << "the scheduler it paused must be running again";
}

TEST_F(IntegrityCheckServiceTest, AnEmptyLibraryCompletes)
{
    ASSERT_TRUE(runCheck());
    auto s = IntegrityCheckService::status();
    EXPECT_EQ(s.current_phase, "Complete");
    EXPECT_EQ(s.total_files, 0);
    EXPECT_EQ(s.files_removed, 0);
    EXPECT_FALSE(scheduler_->isPaused());
}

TEST_F(IntegrityCheckServiceTest, FilesGoneFromDiskAreRemovedAndTheirGroupsRepaired)
{
    // Group 1 loses a plain member and stays a pair.
    addFile("a.jpg", true);
    addFile("b_gone.jpg", false);
    addFile("c.jpg", true);
    const int g1 = group("a.jpg", {"b_gone.jpg", "c.jpg"});
    // Group 2 loses its representative; one of the two left takes over.
    const int d = addFile("d_gone.jpg", false);
    addFile("e.jpg", true);
    addFile("f.jpg", true);
    const int g2 = group("d_gone.jpg", {"e.jpg", "f.jpg"});
    // Group 3 loses its representative and is left with one file: no group.
    addFile("h_gone.jpg", false);
    addFile("i.jpg", true);
    const int g3 = group("h_gone.jpg", {"i.jpg"});

    ASSERT_TRUE(runCheck());

    auto s = IntegrityCheckService::status();
    EXPECT_EQ(s.current_phase, "Complete");
    EXPECT_EQ(s.files_removed, 3);
    EXPECT_EQ(s.groups_removed, 1);
    for (const char *gone : {"b_gone.jpg", "d_gone.jpg", "h_gone.jpg"})
        EXPECT_FALSE(ScannedFilesOps::getByPath(*db_, pathOf(gone)).has_value()) << gone;
    for (const char *kept : {"a.jpg", "c.jpg", "e.jpg", "f.jpg", "i.jpg"})
        EXPECT_TRUE(ScannedFilesOps::getByPath(*db_, pathOf(kept)).has_value()) << kept;

    auto group1 = DuplicateGroupsOps::getGroupById(*db_, g1);
    ASSERT_TRUE(group1.has_value());
    EXPECT_EQ(group1->member_count, 2);

    auto group2 = DuplicateGroupsOps::getGroupById(*db_, g2);
    ASSERT_TRUE(group2.has_value());
    EXPECT_EQ(group2->member_count, 2);
    EXPECT_NE(group2->representative_file_id, d);
    EXPECT_TRUE(group2->representative_file_path == pathOf("e.jpg") || group2->representative_file_path == pathOf("f.jpg"))
        << group2->representative_file_path;

    EXPECT_FALSE(DuplicateGroupsOps::getGroupById(*db_, g3).has_value());
    EXPECT_EQ(count("SELECT COUNT(*) FROM duplicate_members WHERE file_path LIKE '%_gone.jpg'"), 0);
}

// API-FIX-1: a drive that is unplugged, or a location whose folder cannot
// be read, says nothing about its files. Their records stay.
TEST_F(IntegrityCheckServiceTest, FilesThatCannotBeReachedAreLeftAlone)
{
    addFile("here.jpg", true);
    addFile("gone.jpg", false);
    // On a volume that is not mounted.
    const std::string offline = "/Volumes/vurio_test_volume_that_is_not_mounted/photo.jpg";
    ScannedFileRow row{0, offline, "photo.jpg", "share", "photo.jpg", "{}", 100, std::nullopt, "[]", false, "loc1", "", std::nullopt, std::nullopt, std::nullopt};
    ASSERT_TRUE(ScannedFilesOps::upsert(*db_, row));
    // In a location whose folder is gone (a network share that dropped).
    const std::string lost = (dir_ / "lost_location" / "a.jpg").string();
    ScannedFileRow lost_row{0, lost, "a.jpg", "share", "a.jpg", "{}", 100, std::nullopt, "[]", false, "loc_lost", "", std::nullopt, std::nullopt, std::nullopt};
    ASSERT_TRUE(ScannedFilesOps::upsert(*db_, lost_row));
    ASSERT_TRUE(UserSettingsOps::ensureTable(*db_));
    ASSERT_TRUE(UserSettingsOps::upsert(*db_, "loc_lost", (dir_ / "lost_location").string()));

    ASSERT_TRUE(runCheck());

    auto s = IntegrityCheckService::status();
    EXPECT_EQ(s.current_phase, "Complete");
    EXPECT_EQ(s.files_removed, 1);
    EXPECT_EQ(s.files_unreachable, 2);
    EXPECT_FALSE(ScannedFilesOps::getByPath(*db_, pathOf("gone.jpg")).has_value());
    EXPECT_TRUE(ScannedFilesOps::getByPath(*db_, pathOf("here.jpg")).has_value());
    EXPECT_TRUE(ScannedFilesOps::getByPath(*db_, offline).has_value());
    EXPECT_TRUE(ScannedFilesOps::getByPath(*db_, lost).has_value());
}

TEST_F(IntegrityCheckServiceTest, OrphanedThumbnailsAndErrorsAreCleanedAndLiveOnesKept)
{
    addFile("a.jpg", true);
    addFile("failed.jpg", true);
    addFile("fixed.jpg", true);
    setProcessed("failed.jpg", -1);
    setProcessed("fixed.jpg", 1);

    // A thumbnail for a photo the library no longer has: the row and its
    // file go. One for a photo it has: both stay.
    const std::string orphan_thumb = (dir_ / "cache" / "orphan.jpg").string();
    const std::string live_thumb = (dir_ / "cache" / "a.jpg").string();
    std::ofstream(orphan_thumb) << "t";
    std::ofstream(live_thumb) << "t";
    ASSERT_TRUE(ThumbnailCacheOps::upsertThumbnail(*db_, {0, "/nowhere/old.jpg", orphan_thumb, 256, 0, 1, 1, 1, 1}));
    ASSERT_TRUE(ThumbnailCacheOps::upsertThumbnail(*db_, {0, pathOf("a.jpg"), live_thumb, 256, 0, 1, 1, 1, 1}));
    // An orphaned row whose file is already gone is still just a row to drop.
    ASSERT_TRUE(ThumbnailCacheOps::upsertThumbnail(
        *db_, {0, "/nowhere/older.jpg", (dir_ / "cache" / "never-written.jpg").string(), 256, 0, 1, 1, 1, 1}));

    ASSERT_TRUE(ProcessingErrorsOps::insertError(*db_, "/nowhere/old.jpg", ServerMode::EMBEDDING, 1, "gone", "test"));
    ASSERT_TRUE(ProcessingErrorsOps::insertError(*db_, pathOf("failed.jpg"), ServerMode::EMBEDDING, 2, "still failing", "test"));
    ASSERT_TRUE(ProcessingErrorsOps::insertError(*db_, pathOf("fixed.jpg"), ServerMode::EMBEDDING, 3, "since processed", "test"));

    ASSERT_TRUE(runCheck());

    auto s = IntegrityCheckService::status();
    EXPECT_EQ(s.current_phase, "Complete");
    EXPECT_EQ(s.files_removed, 0);
    EXPECT_EQ(s.thumbnails_removed, 2);
    EXPECT_FALSE(fs::exists(orphan_thumb));
    EXPECT_TRUE(fs::exists(live_thumb));
    EXPECT_EQ(count("SELECT COUNT(*) FROM thumbnail_cache"), 1);
    EXPECT_TRUE(ThumbnailCacheOps::getThumbnail(*db_, pathOf("a.jpg"), 256).has_value());

    EXPECT_EQ(s.errors_removed, 2) << "the orphan's error and the one for a file that has since been processed";
    EXPECT_EQ(count("SELECT COUNT(*) FROM processing_errors"), 1);
    EXPECT_EQ(count("SELECT error_code FROM processing_errors"), 2) << "a file that is still failing keeps its error";
}

// The last phase hands over to the metadata sweep, which reports its own
// progress. While it runs the check still counts as running (a second start
// is refused) but the scheduler is already back.
TEST_F(IntegrityCheckServiceTest, SweepReportsProgressAndASecondStartIsRefusedMeanwhile)
{
    addFile("a.jpg", true);
    std::promise<void> entered, release;
    std::shared_future<void> released = release.get_future().share();
    std::atomic<bool> hook_ran{false};
    MediaBackfillHook::install([&](std::shared_ptr<DatabaseManager>, MediaBackfillHook::ProgressFn progress,
                                   MediaBackfillHook::PhaseFn phase) {
        hook_ran = true;
        phase("Naming places...");
        progress(1, 4);
        entered.set_value();
        released.wait();
    });

    std::string error;
    ASSERT_TRUE(IntegrityCheckService::start(db_, cfg_, scheduler_, tpm_, error)) << error;
    ASSERT_EQ(entered.get_future().wait_for(std::chrono::seconds(30)), std::future_status::ready);

    auto during = IntegrityCheckService::status();
    EXPECT_TRUE(during.is_running);
    EXPECT_EQ(during.current_phase, "Naming places...");
    EXPECT_EQ(during.total_files, 4);
    EXPECT_EQ(during.processed_files, 1);
    EXPECT_EQ(during.progress, 25);
    EXPECT_FALSE(scheduler_->isPaused());

    std::string second_error;
    EXPECT_FALSE(IntegrityCheckService::start(db_, cfg_, scheduler_, tpm_, second_error));
    EXPECT_NE(second_error.find("already running"), std::string::npos) << second_error;

    release.set_value();
    ASSERT_TRUE(waitUntilIdle());
    EXPECT_TRUE(hook_ran);
    EXPECT_EQ(IntegrityCheckService::status().current_phase, "Complete");
    EXPECT_EQ(IntegrityCheckService::status().progress, 100);

    // And it can be run again once finished.
    MediaBackfillHook::install(nullptr);
    EXPECT_TRUE(runCheck());
}
