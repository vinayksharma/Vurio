// The files service beyond a plain path change: registering a folder whose
// files are already known, forgetting a folder, finding a library again from
// one file the user points at ("locate"), checking a finished remap, and the
// ways a path change is refused or only partly succeeds.

#include <gtest/gtest.h>
#include <Poco/Data/Session.h>
#include <filesystem>
#include <fstream>
#include <memory>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

#include "config/config_manager_factory.hpp"
#include "config/unified_observable_config.hpp"
#include "database/database_manager.hpp"
#include "database/duplicate_groups_ops.hpp"
#include "database/ejected_files_ops.hpp"
#include "database/image_artifacts_ops.hpp"
#include "database/preview_cache_ops.hpp"
#include "database/processing_errors_ops.hpp"
#include "database/scanned_files_ops.hpp"
#include "database/thumbnail_cache_ops.hpp"
#include "database/user_settings_ops.hpp"
#include "filesmanager/files_service.hpp"

using namespace MediaDedup;
namespace fs = std::filesystem;

class FilesServiceLocationsTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        root_ = fs::temp_directory_path() /
                ("vurio_files_service_" + std::string(::testing::UnitTest::GetInstance()->current_test_info()->name()));
        fs::remove_all(root_);
        fs::create_directories(root_ / "old");
        fs::create_directories(root_ / "new");
        old_ = (root_ / "old").string();
        new_ = (root_ / "new").string();

        db_ = std::make_shared<DatabaseManager>((root_ / "library.sqlite").string());
        ASSERT_TRUE(db_->initialize());
        ASSERT_TRUE(UserSettingsOps::ensureTable(*db_));
        ASSERT_TRUE(ScannedFilesOps::ensureTable(*db_));
        ASSERT_TRUE(EjectedFilesOps::ensureTable(*db_));
        ASSERT_TRUE(ImageArtifactsOps::ensureTable(*db_));
        ASSERT_TRUE(ProcessingErrorsOps::ensureTable(*db_));
        ASSERT_TRUE(DuplicateGroupsOps::ensureTables(*db_));
        ASSERT_TRUE(ThumbnailCacheOps::ensureTable(*db_));
        ASSERT_TRUE(PreviewCacheOps::ensureTable(*db_));
        service_ = std::make_unique<FilesService>(*db_, ConfigManagerFactory::createForTesting(""));
    }

    void TearDown() override
    {
        service_.reset();
        db_.reset();
        std::error_code ec;
        fs::remove_all(root_, ec);
    }

    static std::string write(const std::string &base, const std::string &relative, std::size_t size)
    {
        const fs::path p = fs::path(base) / relative;
        fs::create_directories(p.parent_path());
        std::ofstream(p, std::ios::binary) << std::string(size, 'A');
        return p.string();
    }

    // A database row for `file_path`, belonging to the location registered
    // (or to be registered) at `location_root`.
    int addRow(const std::string &file_path, const std::string &relative, const std::string &location_root,
               std::size_t size = 100)
    {
        ScannedFileRow row;
        row.file_path = file_path;
        row.relative_path = relative;
        row.file_name = fs::path(file_path).filename().string();
        row.file_metadata = nlohmann::json({{"sizeBytes", size}}).dump();
        row.location_key = FilesService::makeMediaLocationKey(location_root);
        EXPECT_TRUE(ScannedFilesOps::upsert(*db_, row));
        return ScannedFilesOps::getByPath(*db_, file_path).value().id;
    }

    // A library of `names` at the old root, on disk and in the database, and
    // the same files on disk at the new root (the drive came back elsewhere).
    void libraryAtOldAndCopyAtNew(const std::vector<std::string> &names, std::size_t size = 100)
    {
        ASSERT_TRUE(service_->registerMediaLocation(old_));
        for (const auto &n : names)
        {
            addRow(write(old_, n, size), n, old_, size);
            write(new_, n, size);
        }
    }

    std::string setting(const std::string &key)
    {
        std::string v;
        return UserSettingsOps::get(*db_, key, v) ? v : std::string("<none>");
    }

    int count(const std::string &sql)
    {
        auto lease = db_->acquireSessionLease();
        int n = -1;
        lease.get() << sql, Poco::Data::Keywords::into(n), Poco::Data::Keywords::now;
        return n;
    }

    std::string at(const std::string &base, const std::string &relative) const { return (fs::path(base) / relative).string(); }

    fs::path root_;
    std::string old_, new_;
    std::shared_ptr<DatabaseManager> db_;
    std::unique_ptr<FilesService> service_;
};

TEST_F(FilesServiceLocationsTest, OneFolderHasOneKeyHoweverItIsSpelled)
{
    const std::string key = FilesService::makeMediaLocationKey("/Volumes/Photos/2026");
    EXPECT_EQ(key.rfind("mediaLocation:", 0), 0u);
    EXPECT_EQ(key.size(), std::string("mediaLocation:").size() + 40) << "a SHA-1 in hex";
    EXPECT_EQ(FilesService::makeMediaLocationKey("/Volumes/Photos/2026/"), key);
    EXPECT_EQ(FilesService::makeMediaLocationKey("/VOLUMES/photos/2026"), key);
    EXPECT_EQ(FilesService::makeMediaLocationKey("\\Volumes\\Photos\\2026\\"), key);
    EXPECT_NE(FilesService::makeMediaLocationKey("/Volumes/Photos/2025"), key);
    EXPECT_NE(FilesService::makeMediaLocationKey("/"), FilesService::makeMediaLocationKey(""));

    EXPECT_FALSE(service_->registerMediaLocation(""));
    ASSERT_TRUE(service_->registerMediaLocation(old_ + "/"));
    ASSERT_TRUE(service_->registerMediaLocation(old_)) << "the same folder again";
    auto locations = service_->listMediaLocations();
    ASSERT_EQ(locations.size(), 1u);
    EXPECT_EQ(locations.begin()->second, old_) << "the latest spelling is the one kept";
    // Settings that are not locations are not listed.
    ASSERT_TRUE(UserSettingsOps::upsert(*db_, "ejectionPath:" + key, "/somewhere"));
    EXPECT_EQ(service_->listMediaLocations().size(), 1u);
}

// A folder registered after its files are already in the database (a library
// restored from a backup, or the same folder spelled differently): rows
// whose stored path is stale are repointed at the file under the folder.
TEST_F(FilesServiceLocationsTest, RegisteringAFolderRepointsItsStaleRows)
{
    const std::string stale = "/somewhere/else/a/photo.jpg";
    const int moved = addRow(stale, "a/photo.jpg", old_);
    write(old_, "a/photo.jpg", 100);
    const int missing = addRow("/somewhere/else/gone.jpg", "gone.jpg", old_);
    const int no_relative = addRow("/somewhere/else/unknown.jpg", "", old_);
    const int correct = addRow(write(old_, "ok.jpg", 100), "ok.jpg", old_);
    ASSERT_TRUE(ThumbnailCacheOps::upsertThumbnail(*db_, {0, stale, "/cache/t.jpg", 256, 0, 1, 1, 1, 1}));
    ASSERT_TRUE(ProcessingErrorsOps::insertError(*db_, stale, ServerMode::EMBEDDING, 1, "note", "test"));

    ASSERT_TRUE(service_->registerMediaLocation(old_));

    auto row = ScannedFilesOps::getByPath(*db_, at(old_, "a/photo.jpg"));
    ASSERT_TRUE(row.has_value());
    EXPECT_EQ(row->id, moved);
    EXPECT_EQ(row->relative_path, "a/photo.jpg");
    EXPECT_FALSE(ScannedFilesOps::getByPath(*db_, stale).has_value());
    EXPECT_TRUE(ThumbnailCacheOps::getThumbnail(*db_, at(old_, "a/photo.jpg"), 256).has_value());
    EXPECT_EQ(count("SELECT COUNT(*) FROM processing_errors WHERE file_path LIKE '/somewhere/%'"), 0);

    // Not found under the folder, or with no relative path to look for: left as they were.
    EXPECT_EQ(ScannedFilesOps::getByPath(*db_, "/somewhere/else/gone.jpg").value().id, missing);
    EXPECT_EQ(ScannedFilesOps::getByPath(*db_, "/somewhere/else/unknown.jpg").value().id, no_relative);
    EXPECT_EQ(ScannedFilesOps::getByPath(*db_, at(old_, "ok.jpg")).value().id, correct);

    // Registering once more changes nothing.
    ASSERT_TRUE(service_->registerMediaLocation(old_));
    EXPECT_EQ(ScannedFilesOps::getByPath(*db_, at(old_, "a/photo.jpg")).value().id, moved);
    EXPECT_EQ(ScannedFilesOps::count(*db_), 4);
}

TEST_F(FilesServiceLocationsTest, ForgettingAFolderPutsEjectedFilesBackAndDropsOnlyItsRows)
{
    ASSERT_TRUE(service_->registerMediaLocation(old_));
    ASSERT_TRUE(service_->registerMediaLocation(new_));
    const std::string key = FilesService::makeMediaLocationKey(old_);
    addRow(write(old_, "kept.jpg", 10), "kept.jpg", old_);
    addRow(write(new_, "other.jpg", 10), "other.jpg", new_);

    // One file of the folder sits in its ejection folder; a second was
    // ejected and its copy has since been deleted by hand.
    const std::string ejected = write(old_, "ejected_x/sub.jpg", 33);
    const int ejected_id = addRow(ejected, "ejected_x/sub.jpg", old_);
    const std::string home = at(old_, "deep/er/sub.jpg");
    ASSERT_TRUE(EjectedFilesOps::insert(*db_, {ejected_id, ejected, home, "deep/er/sub.jpg", key, ""}));
    const int lost_id = addRow(at(old_, "ejected_x/lost.jpg"), "ejected_x/lost.jpg", old_);
    ASSERT_TRUE(EjectedFilesOps::insert(*db_, {lost_id, at(old_, "ejected_x/lost.jpg"), at(old_, "lost.jpg"), "lost.jpg", key, ""}));
    for (const char *prefix : {"ejectionPath:", "ejectionPathErrored:", "ejectionPathIgnored:"})
        ASSERT_TRUE(UserSettingsOps::upsert(*db_, prefix + key, at(old_, "ejected_x")));

    int scans_aborted = 0;
    service_->setPathDeregisteredCallback([&] { ++scans_aborted; });

    // Spelled with a trailing slash: still the same folder.
    EXPECT_TRUE(service_->deregisterMediaLocation(old_ + "/"));
    EXPECT_EQ(scans_aborted, 1);

    EXPECT_EQ(setting(key), "<none>");
    for (const char *prefix : {"ejectionPath:", "ejectionPathErrored:", "ejectionPathIgnored:"})
        EXPECT_EQ(setting(prefix + key), "<none>") << prefix;
    EXPECT_FALSE(fs::exists(ejected));
    ASSERT_TRUE(fs::exists(home)) << "restored to where it came from, folders recreated";
    EXPECT_EQ(fs::file_size(home), 33u);
    EXPECT_TRUE(fs::exists(at(old_, "kept.jpg"))) << "the user's files are never deleted";

    EXPECT_EQ(ScannedFilesOps::countFilesByLocationKey(*db_, key), 0);
    EXPECT_EQ(ScannedFilesOps::count(*db_), 1);
    EXPECT_TRUE(ScannedFilesOps::getByPath(*db_, at(new_, "other.jpg")).has_value());
    EXPECT_EQ(service_->listMediaLocations().size(), 1u);

    // Forgetting it twice, or forgetting what was never registered, succeeds
    // and changes nothing: the call is idempotent, it does not report
    // whether the folder was known.
    EXPECT_TRUE(service_->deregisterMediaLocation(old_));
    EXPECT_TRUE(service_->deregisterMediaLocation("/never/registered"));
    EXPECT_EQ(ScannedFilesOps::count(*db_), 1);
    EXPECT_EQ(service_->listMediaLocations().size(), 1u);
    EXPECT_TRUE(fs::exists(home));
}

TEST_F(FilesServiceLocationsTest, LocateRefusesTheWrongFileAndSaysWhy)
{
    libraryAtOldAndCopyAtNew({"a/one.jpg", "a/two.jpg"});
    const std::string member = at(old_, "a/one.jpg");

    auto r = service_->locateMissingFile("", at(new_, "a/one.jpg"));
    EXPECT_FALSE(r.success);
    EXPECT_NE(r.error_message.find("must not be empty"), std::string::npos) << r.error_message;
    r = service_->locateMissingFile(member, "");
    EXPECT_FALSE(r.success);

    r = service_->locateMissingFile(at(old_, "a/unknown.jpg"), at(new_, "a/one.jpg"));
    EXPECT_FALSE(r.success);
    EXPECT_NE(r.error_message.find("not found in database"), std::string::npos) << r.error_message;

    r = service_->locateMissingFile(member, at(new_, "a/nothing-here.jpg"));
    EXPECT_FALSE(r.success);
    EXPECT_NE(r.error_message.find("does not exist"), std::string::npos) << r.error_message;
    r = service_->locateMissingFile(member, at(new_, "a"));
    EXPECT_FALSE(r.success) << "a folder is not a file";

    // A file of the right name but another size is not the same photo.
    const std::string wrong_size = write((root_ / "elsewhere").string(), "a/one.jpg", 7);
    r = service_->locateMissingFile(member, wrong_size);
    EXPECT_FALSE(r.success);
    EXPECT_NE(r.error_message.find("size does not match"), std::string::npos) << r.error_message;

    // The right size but not at the same sub-path: no root can be derived.
    const std::string renamed = write(new_, "b/renamed.jpg", 100);
    r = service_->locateMissingFile(member, renamed);
    EXPECT_FALSE(r.success);
    EXPECT_NE(r.error_message.find("sub-path"), std::string::npos) << r.error_message;

    // Nothing was changed by any of it.
    EXPECT_EQ(ScannedFilesOps::countFilesByLocationKey(*db_, FilesService::makeMediaLocationKey(old_)), 2);
    EXPECT_EQ(setting(FilesService::makeMediaLocationKey(old_)), old_);
    EXPECT_EQ(setting(FilesService::makeMediaLocationKey(new_)), "<none>");
}

TEST_F(FilesServiceLocationsTest, LocatingOneFileMovesTheWholeLibraryAndTheCheckAgrees)
{
    libraryAtOldAndCopyAtNew({"a/one.jpg", "a/two.jpg", "b/three.jpg", "four.jpg"});
    const std::string old_key = FilesService::makeMediaLocationKey(old_);
    const std::string new_key = FilesService::makeMediaLocationKey(new_);
    const int one = ScannedFilesOps::getByPath(*db_, at(old_, "a/one.jpg")).value().id;
    // The registered root carries a trailing slash, as an older client wrote it.
    ASSERT_TRUE(UserSettingsOps::upsert(*db_, old_key, old_ + "/"));
    // A previously ejected file of this library must stay restorable.
    ASSERT_TRUE(EjectedFilesOps::insert(*db_, {one, at(old_, "ejected_x/e.jpg"), at(old_, "e.jpg"), "e.jpg", old_key, ""}));

    // Before: the check reports every reason the remap is not done.
    auto before = service_->verifyPathRemapping(old_, new_);
    EXPECT_FALSE(before.is_successful);
    EXPECT_FALSE(before.is_in_progress);
    EXPECT_TRUE(before.old_location_registered);
    EXPECT_FALSE(before.new_location_registered);
    EXPECT_EQ(before.old_location_key_file_count, 4);
    EXPECT_EQ(before.files_with_old_path_prefix, 4);
    EXPECT_EQ(before.new_location_key_file_count, 0);
    EXPECT_EQ(before.old_location_key, old_key);
    EXPECT_EQ(before.new_location_key, new_key);
    EXPECT_NE(before.error_message.find("still has 4 files"), std::string::npos) << before.error_message;
    EXPECT_NE(before.error_message.find("No files found with new location_key"), std::string::npos);
    EXPECT_NE(before.error_message.find("New location not registered"), std::string::npos);

    auto r = service_->locateMissingFile(at(old_, "b/three.jpg"), at(new_, "b/three.jpg"));
    ASSERT_TRUE(r.success) << r.error_message;
    EXPECT_EQ(r.files_updated, 4);
    EXPECT_EQ(r.old_path, old_) << "without the trailing slash";
    EXPECT_EQ(r.new_path, new_);

    for (const char *name : {"a/one.jpg", "a/two.jpg", "b/three.jpg", "four.jpg"})
    {
        auto row = ScannedFilesOps::getByPath(*db_, at(new_, name));
        ASSERT_TRUE(row.has_value()) << name;
        EXPECT_EQ(row->location_key, new_key);
        EXPECT_EQ(row->relative_path, name);
    }
    EXPECT_EQ(ScannedFilesOps::getByPath(*db_, at(new_, "a/one.jpg")).value().id, one) << "the same rows, moved";
    EXPECT_EQ(setting(new_key), new_);
    EXPECT_EQ(setting(old_key), "<none>");
    auto history = EjectedFilesOps::getByLocationKey(*db_, new_key);
    ASSERT_EQ(history.size(), 1u);
    EXPECT_EQ(history[0].original_file_path, at(new_, "e.jpg"));
    EXPECT_EQ(history[0].ejected_path, at(new_, "ejected_x/e.jpg"));

    auto after = service_->verifyPathRemapping(old_, new_, 2);
    EXPECT_TRUE(after.is_successful) << after.error_message;
    EXPECT_FALSE(after.is_in_progress);
    EXPECT_FALSE(after.old_location_registered);
    EXPECT_TRUE(after.new_location_registered);
    EXPECT_EQ(after.old_location_key_file_count, 0);
    EXPECT_EQ(after.new_location_key_file_count, 4);
    EXPECT_EQ(after.sampled_files_total, 2) << "no more than the sample asked for";
    EXPECT_EQ(after.sampled_files_verified, 2);
    EXPECT_EQ(after.files_with_new_path_prefix, 2);
    EXPECT_TRUE(after.error_message.empty());
}

// A library whose folder registration was lost, and whose rows carry no
// relative path: both are worked out from the file's own path.
TEST_F(FilesServiceLocationsTest, LocateWorksOutTheRootWhenTheRegistrationOrRelativePathIsMissing)
{
    // No relative path, registration present.
    ASSERT_TRUE(service_->registerMediaLocation(old_));
    addRow(write(old_, "a/one.jpg", 100), "", old_);
    write(new_, "a/one.jpg", 100);
    auto r = service_->locateMissingFile(at(old_, "a/one.jpg"), at(new_, "a/one.jpg"));
    ASSERT_TRUE(r.success) << r.error_message;
    EXPECT_EQ(r.old_path, old_);
    EXPECT_EQ(r.new_path, new_);
    EXPECT_EQ(ScannedFilesOps::getByPath(*db_, at(new_, "a/one.jpg")).value().relative_path, "a/one.jpg");

    // Relative path present, registration gone.
    const std::string lost = (root_ / "lost").string();
    const std::string found = (root_ / "found").string();
    addRow(write(lost, "x/two.jpg", 50), "x/two.jpg", lost, 50);
    write(found, "x/two.jpg", 50);
    r = service_->locateMissingFile(at(lost, "x/two.jpg"), at(found, "x/two.jpg"));
    ASSERT_TRUE(r.success) << r.error_message;
    EXPECT_EQ(r.old_path, lost);
    EXPECT_EQ(r.new_path, found);
    EXPECT_EQ(setting(FilesService::makeMediaLocationKey(found)), found);

    // Neither: nothing to go on.
    addRow("/nowhere/z.jpg", "", "/unregistered/root", 0);
    write(found, "z.jpg", 5);
    r = service_->locateMissingFile("/nowhere/z.jpg", at(found, "z.jpg"));
    EXPECT_FALSE(r.success);
    EXPECT_NE(r.error_message.find("relative path"), std::string::npos) << r.error_message;
}

TEST_F(FilesServiceLocationsTest, PathChangeIsRefusedWithAReasonWhenItCannotStart)
{
    ASSERT_TRUE(service_->registerMediaLocation(new_));

    // Not registered and no files: the answer lists what is registered.
    auto r = service_->changeMediaLocationPath("/never/registered", new_);
    EXPECT_FALSE(r.success);
    EXPECT_NE(r.error_message.find("not registered"), std::string::npos) << r.error_message;
    EXPECT_NE(r.error_message.find(new_), std::string::npos) << "names the folders that are registered";
    EXPECT_NE(r.error_message.find(FilesService::makeMediaLocationKey(new_)), std::string::npos);

    // Registered with an empty value.
    ASSERT_TRUE(UserSettingsOps::upsert(*db_, FilesService::makeMediaLocationKey(old_), ""));
    r = service_->changeMediaLocationPath(old_, new_);
    EXPECT_FALSE(r.success);
    EXPECT_NE(r.error_message.find("empty value"), std::string::npos) << r.error_message;

    // Registered, but nothing was ever scanned there.
    ASSERT_TRUE(service_->registerMediaLocation(old_));
    r = service_->changeMediaLocationPath(old_, new_);
    EXPECT_FALSE(r.success);
    EXPECT_EQ(r.total_files, 0);
    EXPECT_NE(r.error_message.find("No files found"), std::string::npos) << r.error_message;
    EXPECT_EQ(setting(FilesService::makeMediaLocationKey(old_)), old_);
}

// The new folder already has a row for one of the files (it was scanned
// there as well). That file is not overwritten; the rest move, and the old
// registration stays so the change can be retried.
TEST_F(FilesServiceLocationsTest, PathChangeSkipsAFileAlreadyKnownAtTheNewPathAndKeepsTheOldRegistration)
{
    libraryAtOldAndCopyAtNew({"one.jpg", "two.jpg", "three.jpg", "four.jpg", "five.jpg"});
    const std::string old_key = FilesService::makeMediaLocationKey(old_);
    const std::string new_key = FilesService::makeMediaLocationKey(new_);
    const int existing = addRow(at(new_, "two.jpg"), "two.jpg", new_);
    const int old_two = ScannedFilesOps::getByPath(*db_, at(old_, "two.jpg")).value().id;
    const int one = ScannedFilesOps::getByPath(*db_, at(old_, "one.jpg")).value().id;
    const int three = ScannedFilesOps::getByPath(*db_, at(old_, "three.jpg")).value().id;
    const int group = DuplicateGroupsOps::createGroup(*db_, "EMBEDDING", one, at(old_, "one.jpg"), 100, "", 0.95);
    ASSERT_TRUE(DuplicateGroupsOps::addMember(*db_, group, one, at(old_, "one.jpg"), 1.0, 100, "", true));
    ASSERT_TRUE(DuplicateGroupsOps::addMember(*db_, group, three, at(old_, "three.jpg"), 0.97, 100, "", false));
    ASSERT_TRUE(ThumbnailCacheOps::upsertThumbnail(*db_, {0, at(old_, "one.jpg"), "/cache/one.jpg", 256, 0, 1, 1, 1, 1}));

    auto r = service_->changeMediaLocationPath(old_, new_, 5);
    EXPECT_FALSE(r.success);
    EXPECT_TRUE(r.partial_success);
    EXPECT_EQ(r.total_files, 5);
    EXPECT_EQ(r.files_updated, 4);
    EXPECT_EQ(r.files_failed, 1);
    EXPECT_NE(r.error_message.find("1 failed"), std::string::npos) << r.error_message;
    EXPECT_EQ(r.update_details["scanned_files"], (std::pair<int, int>{4, 1}));
    EXPECT_EQ(r.update_details["duplicate_members"].first, 2);
    EXPECT_EQ(r.update_details["duplicate_groups"].first, 1);
    EXPECT_EQ(r.update_details["thumbnail_cache"].first, 1);

    EXPECT_EQ(ScannedFilesOps::getByPath(*db_, at(new_, "two.jpg")).value().id, existing) << "not overwritten";
    EXPECT_EQ(ScannedFilesOps::getByPath(*db_, at(old_, "two.jpg")).value().id, old_two) << "left where it was";
    EXPECT_EQ(ScannedFilesOps::getByPath(*db_, at(new_, "one.jpg")).value().id, one);
    EXPECT_EQ(DuplicateGroupsOps::getGroupById(*db_, group).value().representative_file_path, at(new_, "one.jpg"));
    EXPECT_EQ(count("SELECT COUNT(*) FROM duplicate_members WHERE file_path LIKE '%/new/%'"), 2);
    EXPECT_TRUE(ThumbnailCacheOps::getThumbnail(*db_, at(new_, "one.jpg"), 256).has_value());

    EXPECT_EQ(setting(new_key), new_);
    EXPECT_EQ(setting(old_key), old_) << "kept, because one file is still there";
}

TEST_F(FilesServiceLocationsTest, PathChangeThatMovesNothingChangesNoRegistration)
{
    libraryAtOldAndCopyAtNew({"one.jpg", "two.jpg"});
    addRow(at(new_, "one.jpg"), "one.jpg", new_);
    addRow(at(new_, "two.jpg"), "two.jpg", new_);

    auto r = service_->changeMediaLocationPath(old_, new_, 2);
    EXPECT_FALSE(r.success);
    EXPECT_EQ(r.files_updated, 0);
    EXPECT_EQ(r.files_failed, 2);
    EXPECT_NE(r.error_message.find("No files were successfully updated"), std::string::npos) << r.error_message;
    EXPECT_NE(r.error_message.find("2 path conflicts"), std::string::npos) << r.error_message;
    EXPECT_EQ(setting(FilesService::makeMediaLocationKey(old_)), old_);
    EXPECT_EQ(setting(FilesService::makeMediaLocationKey(new_)), "<none>");
    EXPECT_EQ(ScannedFilesOps::countFilesByLocationKey(*db_, FilesService::makeMediaLocationKey(old_)), 2);
}
