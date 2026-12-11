#include <gtest/gtest.h>
#include <Poco/File.h>

#include "database/database_manager.hpp"
#include "services/eject_service.hpp"
#include "database/scanned_files_ops.hpp"
#include "database/duplicate_groups_ops.hpp"
#include "database/ejected_files_ops.hpp"
#include "database/image_artifacts_ops.hpp"
#include "database/processing_errors_ops.hpp"
#include "database/thumbnail_cache_ops.hpp"
#include "database/preview_cache_ops.hpp"
#include "config/unified_observable_config.hpp"
#include "config/config_manager_factory.hpp"
#include "orchestration/duplicate_finder.hpp"

using namespace MediaDedup;

class PurgeEjectedErroredTest : public ::testing::Test
{
protected:
    std::shared_ptr<DatabaseManager> db_manager;
    std::shared_ptr<UnifiedObservableConfigManager> config_manager;
    std::string db_path = "test_purge_ejected.db";

    void SetUp() override
    {
        Poco::File f(db_path);
        if (f.exists()) f.remove();

        config_manager = ConfigManagerFactory::createForTesting("");
        config_manager->setPropertyValue("database.path", db_path);
        config_manager->setPropertyValue("duplicates.purity.order", "FILE_SIZE");

        db_manager = std::make_shared<DatabaseManager>(db_path);
        ASSERT_TRUE(db_manager->initialize());
        
        ScannedFilesOps::ensureTable(*db_manager);
        DuplicateGroupsOps::ensureTables(*db_manager);
        EjectedFilesOps::ensureTable(*db_manager);
        ImageArtifactsOps::ensureTable(*db_manager);
        ProcessingErrorsOps::ensureTable(*db_manager);
        ThumbnailCacheOps::ensureTable(*db_manager);
        PreviewCacheOps::ensureTable(*db_manager);
    }

    void TearDown() override
    {
        db_manager.reset();
        Poco::File f(db_path);
        if (f.exists()) f.remove();
    }
};

TEST_F(PurgeEjectedErroredTest, PurgesEjectedFilesAndPromotesRepresentative)
{
    // Insert 3 files into scanned_files
    ScannedFileRow r1{0, "/path/to/media/file1.jpg", "file1.jpg", "share", "file1.jpg", "{}", 100, std::nullopt, "[]", false, "loc1", "", std::nullopt, std::nullopt, std::nullopt};
    ScannedFileRow r2{0, "/path/to/media/file2.jpg", "file2.jpg", "share", "file2.jpg", "{}", 200, std::nullopt, "[]", false, "loc1", "", std::nullopt, std::nullopt, std::nullopt};
    ScannedFileRow r3{0, "/path/to/media/file3.jpg", "file3.jpg", "share", "file3.jpg", "{}", 50, std::nullopt, "[]", false, "loc1", "", std::nullopt, std::nullopt, std::nullopt};
    
    ASSERT_TRUE(ScannedFilesOps::upsert(*db_manager, r1));
    ASSERT_TRUE(ScannedFilesOps::upsert(*db_manager, r2));
    ASSERT_TRUE(ScannedFilesOps::upsert(*db_manager, r3));
    
    auto f1 = ScannedFilesOps::getByPath(*db_manager, "/path/to/media/file1.jpg").value();
    auto f2 = ScannedFilesOps::getByPath(*db_manager, "/path/to/media/file2.jpg").value();
    auto f3 = ScannedFilesOps::getByPath(*db_manager, "/path/to/media/file3.jpg").value();

    // Create a duplicate group with f1 as representative
    int group_id = DuplicateGroupsOps::createGroup(
        *db_manager, "EMBEDDING", f1.id, f1.file_path, 100, "", 0.95);
    ASSERT_GT(group_id, 0);

    // Add members (f1 is rep, f2 and f3 are candidates)
    ASSERT_TRUE(DuplicateGroupsOps::addMember(*db_manager, group_id, f1.id, f1.file_path, 1.0, 100, "", true));
    ASSERT_TRUE(DuplicateGroupsOps::addMember(*db_manager, group_id, f2.id, f2.file_path, 0.98, 200, "", false));
    ASSERT_TRUE(DuplicateGroupsOps::addMember(*db_manager, group_id, f3.id, f3.file_path, 0.96, 50, "", false));

    // Simulate f1 and f3 being ejected
    EjectedFileHistory h1{f1.id, "/path/to/media/ejected_abc/file1.jpg", f1.file_path, "file1.jpg", "loc1", ""};
    EjectedFileHistory h3{f3.id, "/path/to/media/errored_def/file3.jpg", f3.file_path, "file3.jpg", "loc1", ""};
    
    ASSERT_TRUE(EjectedFilesOps::insert(*db_manager, h1));
    ASSERT_TRUE(EjectedFilesOps::insert(*db_manager, h3));

        // Execute Handler Logic directly to avoid POCO HTTP Mock overhead
    // AR-2: run the REAL shared purge (rep promotion + member-count sync) —
    // this is the code path both the gRPC and HTTP surfaces call.
    auto purge_result = MediaDedup::Services::purgeEjected(*db_manager, config_manager);
    ASSERT_EQ(purge_result.failureCount, 0);

    // Verify f1 and f3 are deleted from scanned_files
    ASSERT_FALSE(ScannedFilesOps::getByPath(*db_manager, f1.file_path).has_value());
    ASSERT_FALSE(ScannedFilesOps::getByPath(*db_manager, f3.file_path).has_value());
    
    // Verify f2 still exists
    ASSERT_TRUE(ScannedFilesOps::getByPath(*db_manager, f2.file_path).has_value());

    // Verify duplicate group was deleted because its true size fell to 1
    // (f1 and f3 were purged, leaving only f2)
    auto updated_group = DuplicateGroupsOps::getGroupById(*db_manager, group_id);
    ASSERT_FALSE(updated_group.has_value());

    // Verify f2 is no longer a member of any group
    auto remaining_members = DuplicateGroupsOps::getMembersByGroup(*db_manager, group_id);
    ASSERT_TRUE(remaining_members.empty());

    // Verify ejected_files_history is empty due to cascade delete
    auto histories = EjectedFilesOps::getAll(*db_manager);
    ASSERT_TRUE(histories.empty());
}

TEST_F(PurgeEjectedErroredTest, PurgeCandidateGroupSurvives)
{
    // Insert 3 files into scanned_files
    ScannedFileRow r1{0, "/path/to/media/file1.jpg", "file1.jpg", "share", "file1.jpg", "{}", 100, std::nullopt, "[]", false, "loc1", "", std::nullopt, std::nullopt, std::nullopt};
    ScannedFileRow r2{0, "/path/to/media/file2.jpg", "file2.jpg", "share", "file2.jpg", "{}", 200, std::nullopt, "[]", false, "loc1", "", std::nullopt, std::nullopt, std::nullopt};
    ScannedFileRow r3{0, "/path/to/media/file3.jpg", "file3.jpg", "share", "file3.jpg", "{}", 50, std::nullopt, "[]", false, "loc1", "", std::nullopt, std::nullopt, std::nullopt};
    
    ASSERT_TRUE(ScannedFilesOps::upsert(*db_manager, r1));
    ASSERT_TRUE(ScannedFilesOps::upsert(*db_manager, r2));
    ASSERT_TRUE(ScannedFilesOps::upsert(*db_manager, r3));
    
    auto f1 = ScannedFilesOps::getByPath(*db_manager, "/path/to/media/file1.jpg").value();
    auto f2 = ScannedFilesOps::getByPath(*db_manager, "/path/to/media/file2.jpg").value();
    auto f3 = ScannedFilesOps::getByPath(*db_manager, "/path/to/media/file3.jpg").value();

    // Create a duplicate group with f1 as representative
    int group_id = DuplicateGroupsOps::createGroup(
        *db_manager, "EMBEDDING", f1.id, f1.file_path, 100, "", 0.95);
    ASSERT_GT(group_id, 0);

    // Add members (f1 is rep, f2 and f3 are candidates)
    ASSERT_TRUE(DuplicateGroupsOps::addMember(*db_manager, group_id, f1.id, f1.file_path, 1.0, 100, "", true));
    ASSERT_TRUE(DuplicateGroupsOps::addMember(*db_manager, group_id, f2.id, f2.file_path, 0.98, 200, "", false));
    ASSERT_TRUE(DuplicateGroupsOps::addMember(*db_manager, group_id, f3.id, f3.file_path, 0.96, 50, "", false));

    // Simulate ONLY f3 (candidate) being ejected
    EjectedFileHistory h3{f3.id, "/path/to/media/ejected_xyz/file3.jpg", f3.file_path, "file3.jpg", "loc1", ""};
    ASSERT_TRUE(EjectedFilesOps::insert(*db_manager, h3));

    // Execute Handler Logic
    // AR-2: run the REAL shared purge (rep promotion + member-count sync) —
    // this is the code path both the gRPC and HTTP surfaces call.
    auto purge_result = MediaDedup::Services::purgeEjected(*db_manager, config_manager);
    ASSERT_EQ(purge_result.failureCount, 0);

    // Verify f3 is deleted
    ASSERT_FALSE(ScannedFilesOps::getByPath(*db_manager, f3.file_path).has_value());
    
    // Verify f1 and f2 still exist
    ASSERT_TRUE(ScannedFilesOps::getByPath(*db_manager, f1.file_path).has_value());
    ASSERT_TRUE(ScannedFilesOps::getByPath(*db_manager, f2.file_path).has_value());

    // Verify duplicate group SURVIVED because its true size fell to 2
    auto updated_group = DuplicateGroupsOps::getGroupById(*db_manager, group_id);
    ASSERT_TRUE(updated_group.has_value());
    ASSERT_EQ(updated_group->member_count, 2); // f1 and f2

    // Verify remaining candidates
    auto remaining_members = DuplicateGroupsOps::getMembersByGroup(*db_manager, group_id);
    ASSERT_EQ(remaining_members.size(), 2); // f1 and f2 are still members in the test DB
}

// ---- The ejected-files history itself (restore and relocation read it) ----

namespace
{
    int addScannedFile(DatabaseManager &db, const std::string &path)
    {
        const std::string name = path.substr(path.find_last_of('/') + 1);
        ScannedFileRow row{0, path, name, "share", name, "{}", 100, std::nullopt, "[]", false, "loc1", "", std::nullopt, std::nullopt, std::nullopt};
        EXPECT_TRUE(ScannedFilesOps::upsert(db, row));
        return ScannedFilesOps::getByPath(db, path).value().id;
    }
} // namespace

TEST_F(PurgeEjectedErroredTest, HistoryLooksUpByEitherPathAndDeletesOneOrAll)
{
    EXPECT_FALSE(EjectedFilesOps::hasAny(*db_manager));
    EXPECT_FALSE(EjectedFilesOps::getByOriginalPath(*db_manager, "/media/a.jpg").has_value());

    const int a = addScannedFile(*db_manager, "/media/a.jpg");
    const int b = addScannedFile(*db_manager, "/media/b.jpg");
    ASSERT_TRUE(EjectedFilesOps::insert(*db_manager, {a, "/media/ejected_x/a.jpg", "/media/a.jpg", "a.jpg", "loc1", ""}));
    ASSERT_TRUE(EjectedFilesOps::insert(*db_manager, {b, "/media/ejected_x/b.jpg", "/media/b.jpg", "b.jpg", "loc1", ""}));
    EXPECT_TRUE(EjectedFilesOps::hasAny(*db_manager));

    auto by_original = EjectedFilesOps::getByOriginalPath(*db_manager, "/media/b.jpg");
    ASSERT_TRUE(by_original.has_value());
    EXPECT_EQ(by_original->file_id, b);
    EXPECT_EQ(by_original->ejected_path, "/media/ejected_x/b.jpg");
    EXPECT_EQ(by_original->original_relative_path, "b.jpg");
    EXPECT_EQ(by_original->original_location_key, "loc1");
    EXPECT_FALSE(by_original->ejected_at.empty()) << "the database stamps the time";
    EXPECT_FALSE(EjectedFilesOps::getByOriginalPath(*db_manager, "/media/ejected_x/b.jpg").has_value())
        << "the ejected path is not an original path";

    EXPECT_TRUE(EjectedFilesOps::deleteByEjectedPath(*db_manager, "/media/ejected_x/a.jpg"));
    EXPECT_FALSE(EjectedFilesOps::getByEjectedPath(*db_manager, "/media/ejected_x/a.jpg").has_value());
    EXPECT_TRUE(EjectedFilesOps::getByEjectedPath(*db_manager, "/media/ejected_x/b.jpg").has_value());
    EXPECT_TRUE(EjectedFilesOps::deleteByEjectedPath(*db_manager, "/media/ejected_x/never.jpg"))
        << "deleting a row that is not there is not an error";
    EXPECT_EQ(EjectedFilesOps::getAll(*db_manager).size(), 1u);

    EXPECT_TRUE(EjectedFilesOps::deleteAll(*db_manager));
    EXPECT_FALSE(EjectedFilesOps::hasAny(*db_manager));
    EXPECT_TRUE(EjectedFilesOps::getAll(*db_manager).empty());
}

// One history row per file: ejecting the same file again replaces its row.
TEST_F(PurgeEjectedErroredTest, InsertingTheSameFileAgainReplacesItsHistory)
{
    const int a = addScannedFile(*db_manager, "/media/a.jpg");
    ASSERT_TRUE(EjectedFilesOps::insert(*db_manager, {a, "/media/ejected_x/a.jpg", "/media/a.jpg", "a.jpg", "loc1", ""}));
    ASSERT_TRUE(EjectedFilesOps::insert(*db_manager, {a, "/media/ejected_y/a.jpg", "/media/a.jpg", "a.jpg", "loc1", ""}));
    EXPECT_EQ(EjectedFilesOps::getAll(*db_manager).size(), 1u);
    EXPECT_FALSE(EjectedFilesOps::getByEjectedPath(*db_manager, "/media/ejected_x/a.jpg").has_value());
    EXPECT_TRUE(EjectedFilesOps::getByEjectedPath(*db_manager, "/media/ejected_y/a.jpg").has_value());
}

TEST_F(PurgeEjectedErroredTest, RemapLocationMovesPathsUnderTheOldRootAndRekeys)
{
    const int a = addScannedFile(*db_manager, "/old/root/a.jpg");
    const int b = addScannedFile(*db_manager, "/old/root/sub/b.jpg");
    const int c = addScannedFile(*db_manager, "/other/c.jpg");
    ASSERT_TRUE(EjectedFilesOps::insert(*db_manager, {a, "/old/root/ejected_x/a.jpg", "/old/root/a.jpg", "a.jpg", "loc1", ""}));
    // The trash sits outside the location: only the original path moves.
    ASSERT_TRUE(EjectedFilesOps::insert(*db_manager, {b, "/trash/b.jpg", "/old/root/sub/b.jpg", "sub/b.jpg", "loc1", ""}));
    ASSERT_TRUE(EjectedFilesOps::insert(*db_manager, {c, "/other/ejected_x/c.jpg", "/other/c.jpg", "c.jpg", "loc2", ""}));

    EXPECT_EQ(EjectedFilesOps::remapLocation(*db_manager, "nobody", "loc9", "/old/root", "/new/home"), 0);
    // Trailing slashes on either root make no difference.
    EXPECT_EQ(EjectedFilesOps::remapLocation(*db_manager, "loc1", "loc9", "/old/root/", "/new/home/"), 2);

    auto moved = EjectedFilesOps::getByOriginalPath(*db_manager, "/new/home/a.jpg");
    ASSERT_TRUE(moved.has_value());
    EXPECT_EQ(moved->ejected_path, "/new/home/ejected_x/a.jpg");
    EXPECT_EQ(moved->original_location_key, "loc9");
    EXPECT_EQ(moved->original_relative_path, "a.jpg") << "the relative path does not depend on the root";

    auto outside = EjectedFilesOps::getByOriginalPath(*db_manager, "/new/home/sub/b.jpg");
    ASSERT_TRUE(outside.has_value());
    EXPECT_EQ(outside->ejected_path, "/trash/b.jpg");
    EXPECT_EQ(outside->original_location_key, "loc9");

    auto untouched = EjectedFilesOps::getByOriginalPath(*db_manager, "/other/c.jpg");
    ASSERT_TRUE(untouched.has_value());
    EXPECT_EQ(untouched->original_location_key, "loc2");
    EXPECT_TRUE(EjectedFilesOps::getByLocationKey(*db_manager, "loc1").empty());
    EXPECT_EQ(EjectedFilesOps::getByLocationKey(*db_manager, "loc9").size(), 2u);
}
