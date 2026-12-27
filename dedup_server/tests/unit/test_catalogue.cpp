// CAT-1 (docs/todo_catalogue.md): the catalogue folder, the app's list of
// catalogues, and which one a server opens.
#include <gtest/gtest.h>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <unistd.h>

#include "catalogue/catalogue_manager.hpp"
#include "catalogue/importer.hpp"
#include "core/process_restart.hpp"
#include "database/preview_cache_ops.hpp"
#include "database/thumbnail_cache_ops.hpp"
#include <Poco/Data/RecordSet.h>
#include <Poco/Data/Session.h>
#include <Poco/Data/Statement.h>
#include "database/audit_ops.hpp"
#include "database/database_manager.hpp"
#include <nlohmann/json.hpp>
#include "database/user_settings_ops.hpp"

namespace fs = std::filesystem;
using namespace MediaDedup;
using namespace MediaDedup::Catalogue;

class CatalogueTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        home_ = fs::temp_directory_path() / ("mds_catalogue_" + std::to_string(::getpid()) + "_" + std::to_string(++counter_));
        fs::remove_all(home_);
        fs::create_directories(home_);
        home_ = fs::canonical(home_); // /var is a link to /private/var here
        ::setenv("VURIO_APP_HOME", home_.c_str(), 1);
        openAppDb();
    }

    void TearDown() override
    {
        Manager::instance().shutdown();
        app_db_.reset();
        ::unsetenv("VURIO_APP_HOME");
        fs::remove_all(home_);
    }

    void openAppDb()
    {
        app_db_ = std::make_shared<DatabaseManager>(AppHome::databasePath().string());
        ASSERT_TRUE(app_db_->initialize());
    }

    // What a server does at launch, then at exit.
    Status launch(const std::string &requested = "") { return Manager::instance().start(app_db_, requested); }
    void quit()
    {
        Manager::instance().shutdown();
    }

    fs::path home_;
    std::shared_ptr<DatabaseManager> app_db_;
    static int counter_;
};
int CatalogueTest::counter_ = 0;

TEST_F(CatalogueTest, TheAppHomeFollowsTheOverride)
{
    EXPECT_EQ(AppHome::dir(), home_);
    EXPECT_EQ(AppHome::databasePath(), home_ / "app.db");
    EXPECT_EQ(AppHome::defaultCataloguesParent(), home_ / "catalogues");
}

TEST_F(CatalogueTest, ANameMustAlsoWorkAsAFolderName)
{
    EXPECT_TRUE(Folder::nameProblem("Holidays 2026").empty());
    EXPECT_TRUE(Folder::nameProblem("default").empty());
    EXPECT_FALSE(Folder::nameProblem("").empty());
    EXPECT_FALSE(Folder::nameProblem("a/b").empty());
    EXPECT_FALSE(Folder::nameProblem("a:b").empty());
    EXPECT_FALSE(Folder::nameProblem(".hidden").empty());
    EXPECT_FALSE(Folder::nameProblem(" padded").empty());
    EXPECT_FALSE(Folder::nameProblem("padded ").empty());
    EXPECT_FALSE(Folder::nameProblem(std::string(101, 'x')).empty());
}

TEST_F(CatalogueTest, AFirstLaunchCreatesAndOpensDefault)
{
    Status st = launch();
    ASSERT_TRUE(st.open) << st.detail;
    EXPECT_EQ(st.catalogue.name, "default");
    Paths paths = Manager::instance().paths();
    EXPECT_EQ(paths.root, fs::path(st.catalogue.path));
    EXPECT_EQ(fs::path(st.catalogue.path).filename(), "default") << "the name is the folder";
    EXPECT_TRUE(fs::exists(paths.manifest()));
    EXPECT_TRUE(fs::is_directory(paths.thumbnails()));
    EXPECT_TRUE(fs::is_directory(paths.previews()));
    EXPECT_TRUE(fs::is_directory(paths.fullres()));
    EXPECT_TRUE(fs::is_directory(paths.imports()));
    EXPECT_EQ(paths.database(), paths.root / "catalogue.db");
    auto manifest = Folder::readManifest(paths.root);
    ASSERT_TRUE(manifest.has_value());
    EXPECT_EQ(manifest->id, st.catalogue.id);

    // The next launch reopens it instead of making another.
    quit();
    openAppDb();
    Status again = launch();
    ASSERT_TRUE(again.open) << again.detail;
    EXPECT_EQ(again.catalogue.id, st.catalogue.id);
    EXPECT_EQ(CataloguesOps::list(*app_db_).size(), 1u);
}

TEST_F(CatalogueTest, NamesAreUniqueAndAPlainLaunchOpensTheDefault)
{
    ASSERT_TRUE(launch().open);
    CreateResult trips = Manager::instance().create("Trips", "");
    ASSERT_TRUE(trips.ok) << trips.error;
    EXPECT_EQ(fs::path(trips.catalogue.path), home_ / "catalogues" / "Trips");
    EXPECT_FALSE(Manager::instance().create("trips", "").ok) << "names differ by more than case";
    EXPECT_FALSE(Manager::instance().create("bad/name", "").ok);

    // Somewhere other than the usual place.
    fs::path elsewhere = home_ / "elsewhere";
    CreateResult work = Manager::instance().create("Work", elsewhere.string());
    ASSERT_TRUE(work.ok) << work.error;
    EXPECT_TRUE(fs::exists(elsewhere / "Work" / "catalogue.json"));

    // A folder that already holds something is never taken over.
    fs::create_directories(home_ / "catalogues" / "Busy");
    std::ofstream(home_ / "catalogues" / "Busy" / "photo.jpg") << "x";
    EXPECT_FALSE(Manager::instance().create("Busy", "").ok);

    quit();
    openAppDb();
    Status st = launch("Trips");
    ASSERT_TRUE(st.open) << st.detail;
    EXPECT_EQ(st.catalogue.id, trips.catalogue.id);
    quit();
    openAppDb();
    EXPECT_EQ(launch().catalogue.name, "default") << "a plain launch opens the default, not the last one asked for";
    quit();
    openAppDb();
    EXPECT_EQ(launch(work.catalogue.id).catalogue.name, "Work") << "by id";
    quit();
    openAppDb();
    EXPECT_EQ(launch((home_ / "catalogues" / "default").string()).catalogue.name, "default") << "by folder";
}

TEST_F(CatalogueTest, AMissingFolderLeavesTheServerOnAStandIn)
{
    Status first = launch();
    ASSERT_TRUE(first.open);
    quit();
    fs::rename(first.catalogue.path, home_ / "moved");

    openAppDb();
    Status st = launch();
    EXPECT_FALSE(st.open);
    EXPECT_EQ(st.problem, Problem::Missing);
    EXPECT_EQ(st.catalogue.id, first.catalogue.id) << "the app still knows which one it wants";
    EXPECT_FALSE(st.detail.empty());
    Paths paths = Manager::instance().paths();
    EXPECT_EQ(paths.root, AppHome::scratchRoot() / std::to_string(::getpid()));
    EXPECT_TRUE(fs::is_directory(paths.thumbnails())) << "a stand-in a server can run on";
    EXPECT_EQ(CataloguesOps::list(*app_db_).size(), 1u) << "nothing new was created in its place";
    quit();
    EXPECT_FALSE(fs::exists(paths.root)) << "the stand-in goes with the server";
}

TEST_F(CatalogueTest, ADamagedDatabaseLeavesTheServerOnAStandIn)
{
    // Found in the trial app 2026-12-27: a catalogue whose database file
    // was not a database took the server down as it started.
    Status first = launch();
    ASSERT_TRUE(first.open);
    quit();
    const fs::path database = Paths{fs::path(first.catalogue.path)}.database();
    {
        std::ofstream noise(database, std::ios::binary | std::ios::trunc);
        for (int i = 0; i < 4096; ++i)
            noise.put(static_cast<char>((i * 131 + 7) % 251));
    }
    fs::remove(database.string() + "-wal");
    fs::remove(database.string() + "-shm");

    openAppDb();
    Status st = launch();
    EXPECT_FALSE(st.open);
    EXPECT_EQ(st.problem, Problem::Unusable);
    EXPECT_EQ(st.catalogue.id, first.catalogue.id);
    EXPECT_NE(st.detail.find("damaged"), std::string::npos) << st.detail;
    EXPECT_EQ(Manager::instance().paths().root, AppHome::scratchRoot() / std::to_string(::getpid()));
    quit();

    // An empty file is a catalogue not used yet, not a damaged one.
    {
        std::ofstream empty(database, std::ios::binary | std::ios::trunc);
    }
    openAppDb();
    EXPECT_TRUE(launch().open);
    quit();
}

TEST_F(CatalogueTest, AFolderThatIsNotTheCatalogueIsRefused)
{
    Status first = launch();
    ASSERT_TRUE(first.open);
    CreateResult other = Manager::instance().create("Other", "");
    ASSERT_TRUE(other.ok);
    quit();

    // Its manifest is gone.
    fs::path root(first.catalogue.path);
    fs::rename(root / "catalogue.json", root / "catalogue.json.bak");
    openAppDb();
    EXPECT_EQ(launch("default").problem, Problem::NotACatalogue);
    quit();

    // Another catalogue's folder sits where this one should be.
    fs::remove_all(root);
    fs::copy(other.catalogue.path, root, fs::copy_options::recursive);
    openAppDb();
    EXPECT_EQ(launch("default").problem, Problem::WrongCatalogue);
    quit();

    openAppDb();
    EXPECT_EQ(launch("No such catalogue").problem, Problem::Unknown);
}

TEST_F(CatalogueTest, OneServerPerCatalogue)
{
    Status st = launch();
    ASSERT_TRUE(st.open);
    Lock second;
    EXPECT_FALSE(second.acquire(Manager::instance().paths().lock())) << "held by the running server";
    quit();
    EXPECT_TRUE(second.acquire(fs::path(st.catalogue.path) / ".lock")) << "released at exit";

    // Somebody else has it: this server comes up on a stand-in and says so.
    openAppDb();
    Status blocked = launch();
    EXPECT_FALSE(blocked.open);
    EXPECT_EQ(blocked.problem, Problem::InUse);
}

TEST_F(CatalogueTest, ACatalogueFromElsewhereIsTakenUpByItsFolder)
{
    // A catalogue the app has never met: made by another app home.
    Manifest manifest;
    std::string error;
    fs::path foreign = home_ / "from_another_mac" / "Archive";
    ASSERT_TRUE(Folder::create(foreign, "Archive", manifest, error)) << error;

    Status st = launch(foreign.string());
    ASSERT_TRUE(st.open) << st.detail;
    EXPECT_EQ(st.catalogue.id, manifest.id);
    EXPECT_EQ(st.catalogue.name, "Archive");
    EXPECT_TRUE(CataloguesOps::getByName(*app_db_, "archive").has_value());
}

TEST_F(CatalogueTest, ADefaultAlreadyInTheUsualPlaceIsReusedAfterAReset)
{
    Status first = launch();
    ASSERT_TRUE(first.open);
    quit();
    app_db_.reset();
    for (const char *name : {"app.db", "app.db-wal", "app.db-shm"})
        fs::remove(home_ / name);

    openAppDb();
    Status st = launch();
    ASSERT_TRUE(st.open) << st.detail;
    EXPECT_EQ(st.catalogue.id, first.catalogue.id);
}

// ---- CAT-2: managing catalogues ---------------------------------------

namespace
{
    void touch(const fs::path &file)
    {
        fs::create_directories(file.parent_path());
        std::ofstream(file) << "photo";
    }
}

TEST_F(CatalogueTest, TheListSaysWhichIsOpenAndWhichAreThere)
{
    ASSERT_TRUE(launch().open);
    CreateResult trips = Manager::instance().create("Trips", "");
    CreateResult gone = Manager::instance().create("Gone", "");
    ASSERT_TRUE(trips.ok && gone.ok);
    fs::remove_all(gone.catalogue.path);

    auto list = Manager::instance().list();
    ASSERT_EQ(list.size(), 3u);
    for (const auto &l : list)
    {
        EXPECT_EQ(l.current, l.row.name == "default") << l.row.name;
        EXPECT_EQ(l.available, l.row.name != "Gone") << l.row.name;
    }
}

TEST_F(CatalogueTest, OpeningAnotherCatalogueTakesARestart)
{
    Status first = launch();
    ASSERT_TRUE(first.open);
    CreateResult trips = Manager::instance().create("Trips", "");
    ASSERT_TRUE(trips.ok);

    ActionResult same = Manager::instance().select(first.catalogue.id);
    EXPECT_TRUE(same.ok);
    EXPECT_FALSE(same.restart) << "already open";
    EXPECT_FALSE(Manager::instance().select("nope").ok);

    ActionResult r = Manager::instance().select(trips.catalogue.id);
    ASSERT_TRUE(r.ok);
    EXPECT_TRUE(r.restart);
    quit();
    openAppDb();
    EXPECT_EQ(launch().catalogue.name, "Trips");
}

TEST_F(CatalogueTest, ALaunchOpensTheDefaultNotTheLastOneOpened)
{
    Status first = launch();
    ASSERT_TRUE(first.open);
    EXPECT_EQ(Manager::instance().defaultId(), first.catalogue.id) << "the first one opened is the default";
    CreateResult trips = Manager::instance().create("Trips", "");
    ASSERT_TRUE(trips.ok);

    // Opened for a session: the restart lands on it, the launch after does not.
    ASSERT_TRUE(Manager::instance().select(trips.catalogue.id).restart);
    quit();
    openAppDb();
    EXPECT_EQ(launch().catalogue.name, "Trips");
    quit();
    openAppDb();
    EXPECT_EQ(launch().catalogue.name, "default");

    EXPECT_FALSE(Manager::instance().setDefault("nope").ok);
    ActionResult chosen = Manager::instance().setDefault(trips.catalogue.id);
    ASSERT_TRUE(chosen.ok);
    EXPECT_FALSE(chosen.restart) << "nothing changes until the next launch";
    for (auto &l : Manager::instance().list())
        EXPECT_EQ(l.is_default, l.row.name == "Trips") << l.row.name;
    quit();
    openAppDb();
    EXPECT_EQ(launch().catalogue.name, "Trips");
}

TEST_F(CatalogueTest, DeletingTheDefaultLeavesTheNextOneOpenedAsDefault)
{
    Status first = launch();
    ASSERT_TRUE(first.open);
    CreateResult trips = Manager::instance().create("Trips", "");
    ASSERT_TRUE(trips.ok);
    ASSERT_TRUE(Manager::instance().remove(first.catalogue.id).restart);
    quit();
    openAppDb();
    Status after = launch();
    EXPECT_EQ(after.catalogue.name, "Trips");
    EXPECT_EQ(Manager::instance().defaultId(), after.catalogue.id);
}

TEST_F(CatalogueTest, RenamingRenamesTheFolder)
{
    ASSERT_TRUE(launch().open);
    CreateResult trips = Manager::instance().create("Trips", "");
    CreateResult work = Manager::instance().create("Work", "");
    ASSERT_TRUE(trips.ok && work.ok);

    EXPECT_FALSE(Manager::instance().rename(trips.catalogue.id, "work").ok) << "taken";
    EXPECT_FALSE(Manager::instance().rename(trips.catalogue.id, "a/b").ok);
    fs::create_directories(home_ / "catalogues" / "Taken");
    EXPECT_FALSE(Manager::instance().rename(trips.catalogue.id, "Taken").ok) << "a folder of that name is in the way";

    ActionResult r = Manager::instance().rename(trips.catalogue.id, "Journeys");
    ASSERT_TRUE(r.ok) << r.error;
    EXPECT_FALSE(r.restart) << "not the open one";
    EXPECT_EQ(fs::path(r.catalogue.path), home_ / "catalogues" / "Journeys");
    EXPECT_FALSE(fs::exists(home_ / "catalogues" / "Trips"));
    EXPECT_EQ(Folder::readManifest(r.catalogue.path)->name, "Journeys");
    EXPECT_EQ(Folder::readManifest(r.catalogue.path)->id, trips.catalogue.id) << "still the same catalogue";

    // The open one: checked now, done when the server starts again.
    Status st = Manager::instance().status();
    EXPECT_FALSE(Manager::instance().rename(st.catalogue.id, "Work").ok);
    ActionResult open_one = Manager::instance().rename(st.catalogue.id, "Main");
    ASSERT_TRUE(open_one.ok) << open_one.error;
    EXPECT_TRUE(open_one.restart);
    EXPECT_TRUE(fs::exists(home_ / "catalogues" / "default")) << "not yet";
    quit();
    openAppDb();
    Status after = launch();
    ASSERT_TRUE(after.open) << after.detail;
    EXPECT_EQ(after.catalogue.id, st.catalogue.id);
    EXPECT_EQ(after.catalogue.name, "Main");
    EXPECT_EQ(Manager::instance().paths().root, home_ / "catalogues" / "Main");
    EXPECT_FALSE(fs::exists(home_ / "catalogues" / "default"));
    EXPECT_TRUE(after.notice.empty());
}

// AUDIT-1: what is done to a catalogue as a whole is in the app's trail,
// which outlives the catalogue. What the open catalogue is asked to do is
// done after the restart, and still names who asked.
TEST_F(CatalogueTest, WhatIsDoneToACatalogueIsInTheAppsTrail)
{
    Status st = launch();
    ASSERT_TRUE(st.open);
    // The first launch made `default` itself: nobody asked.
    auto events = AuditOps::list(*app_db_);
    ASSERT_EQ(events.size(), 1u);
    EXPECT_EQ(events[0].event, "catalogue.create");
    EXPECT_EQ(events[0].actor, "");

    CreateResult trips;
    {
        Audit::ActorScope who("the menu");
        trips = Manager::instance().create("Trips", "");
        ASSERT_TRUE(trips.ok);
        EXPECT_FALSE(Manager::instance().create("trips", "").ok) << "refused: no row";
        ASSERT_TRUE(Manager::instance().setDefault(trips.catalogue.id).ok);
        ASSERT_TRUE(Manager::instance().setDefault(trips.catalogue.id).ok); // already: no row
        ASSERT_TRUE(Manager::instance().rename(trips.catalogue.id, "Journeys").ok);
        ASSERT_TRUE(Manager::instance().select(st.catalogue.id).ok); // open already: no row
    }
    events = AuditOps::list(*app_db_);
    ASSERT_EQ(events.size(), 4u);
    EXPECT_EQ(events[0].event, "catalogue.rename");
    EXPECT_EQ(fs::path(events[0].file_path), home_ / "catalogues" / "Trips") << "where it was";
    auto detail = nlohmann::json::parse(events[0].detail);
    EXPECT_EQ(detail.value("id", ""), trips.catalogue.id);
    EXPECT_EQ(detail.value("name", ""), "Trips");
    EXPECT_EQ(detail.value("to_name", ""), "Journeys");
    EXPECT_EQ(fs::path(detail.value("to", "")), home_ / "catalogues" / "Journeys");
    EXPECT_EQ(events[1].event, "catalogue.default");
    EXPECT_EQ(events[2].event, "catalogue.create");
    EXPECT_EQ(events[2].actor, "the menu");

    // The open one: nothing is recorded until it has happened.
    fs::path elsewhere = home_ / "elsewhere";
    fs::create_directories(elsewhere);
    {
        Audit::ActorScope who("the window");
        ASSERT_TRUE(Manager::instance().move(st.catalogue.id, elsewhere.string()).restart);
    }
    EXPECT_EQ(AuditOps::count(*app_db_), 4);
    quit();
    openAppDb();
    ASSERT_TRUE(launch(st.catalogue.id).open);
    auto moves = AuditOps::list(*app_db_, "catalogue.move");
    ASSERT_EQ(moves.size(), 1u);
    EXPECT_EQ(moves[0].actor, "the window") << "who asked before the restart";
    EXPECT_EQ(fs::path(nlohmann::json::parse(moves[0].detail).value("to", "")), elsewhere / "default");

    // Opening another one, and deleting one: the row is still there when
    // the catalogue is not.
    {
        Audit::ActorScope who("the menu");
        ASSERT_TRUE(Manager::instance().select(trips.catalogue.id).restart);
        touch(home_ / "catalogues" / "Journeys" / "vurio" / "2026-12-19" / "a.jpg");
    }
    EXPECT_EQ(AuditOps::list(*app_db_, "catalogue.open").size(), 1u);
    quit();
    openAppDb();
    ASSERT_TRUE(launch(st.catalogue.id).open);
    ASSERT_TRUE(Manager::instance().remove(trips.catalogue.id).ok);
    auto deletes = AuditOps::list(*app_db_, "catalogue.delete");
    ASSERT_EQ(deletes.size(), 1u);
    detail = nlohmann::json::parse(deletes[0].detail);
    EXPECT_EQ(detail.value("name", ""), "Journeys");
    EXPECT_EQ(detail.value("kept_files", 0), 1);
    EXPECT_FALSE(detail.value("kept_folder", "").empty());
    EXPECT_EQ(AuditOps::kinds(*app_db_),
              (std::vector<std::string>{"catalogue.create", "catalogue.default", "catalogue.delete", "catalogue.move",
                                        "catalogue.open", "catalogue.rename"}));
}

TEST_F(CatalogueTest, MovingTakesTheFolderAlong)
{
    Status st = launch();
    ASSERT_TRUE(st.open);
    CreateResult trips = Manager::instance().create("Trips", "");
    ASSERT_TRUE(trips.ok);
    touch(fs::path(trips.catalogue.path) / "vurio" / "2026-12-19" / "a.jpg");
    fs::path elsewhere = home_ / "elsewhere";
    fs::create_directories(elsewhere);

    fs::create_directories(elsewhere / "blocked" / "Trips");
    EXPECT_FALSE(Manager::instance().move(trips.catalogue.id, (elsewhere / "blocked").string()).ok);
    EXPECT_FALSE(Manager::instance().move(trips.catalogue.id, trips.catalogue.path).ok) << "into itself";

    ActionResult r = Manager::instance().move(trips.catalogue.id, elsewhere.string());
    ASSERT_TRUE(r.ok) << r.error;
    EXPECT_EQ(fs::path(r.catalogue.path), elsewhere / "Trips");
    EXPECT_TRUE(fs::exists(elsewhere / "Trips" / "vurio" / "2026-12-19" / "a.jpg"));
    EXPECT_FALSE(fs::exists(home_ / "catalogues" / "Trips"));

    // The open one moves at the next start; a move that cannot be done is
    // reported then, and the catalogue stays where it was.
    ActionResult open_one = Manager::instance().move(st.catalogue.id, elsewhere.string());
    ASSERT_TRUE(open_one.ok) << open_one.error;
    EXPECT_TRUE(open_one.restart);
    fs::create_directories(elsewhere / "default"); // somebody got there first
    quit();
    openAppDb();
    Status blocked = launch();
    ASSERT_TRUE(blocked.open) << blocked.detail;
    EXPECT_FALSE(blocked.notice.empty());
    EXPECT_EQ(Manager::instance().paths().root, home_ / "catalogues" / "default");

    fs::remove(elsewhere / "default");
    ASSERT_TRUE(Manager::instance().move(st.catalogue.id, elsewhere.string()).restart);
    quit();
    openAppDb();
    Status moved = launch();
    ASSERT_TRUE(moved.open) << moved.detail;
    EXPECT_TRUE(moved.notice.empty());
    EXPECT_EQ(Manager::instance().paths().root, elsewhere / "default");
}

TEST_F(CatalogueTest, DeletingNeverDeletesImportedPhotos)
{
    Status st = launch();
    ASSERT_TRUE(st.open);
    CreateResult empty = Manager::instance().create("Empty", "");
    CreateResult trips = Manager::instance().create("Trips", "");
    ASSERT_TRUE(empty.ok && trips.ok);
    fs::path photo = fs::path(trips.catalogue.path) / "vurio" / "2026-12-19" / "a.jpg";
    touch(photo);
    touch(fs::path(trips.catalogue.path) / "cache" / "thumbnails" / "t.jpg");
    std::ofstream(fs::path(trips.catalogue.path) / "catalogue.db") << "db";

    // Nothing of the user's in it: the whole folder goes.
    ActionResult gone = Manager::instance().remove(empty.catalogue.id);
    ASSERT_TRUE(gone.ok) << gone.error;
    EXPECT_EQ(gone.kept_files, 0);
    EXPECT_FALSE(fs::exists(empty.catalogue.path));

    ActionResult r = Manager::instance().remove(trips.catalogue.id);
    ASSERT_TRUE(r.ok) << r.error;
    EXPECT_FALSE(r.restart);
    EXPECT_EQ(r.kept_files, 1);
    EXPECT_EQ(fs::path(r.kept_folder), fs::path(trips.catalogue.path) / "vurio");
    EXPECT_TRUE(fs::exists(photo));
    EXPECT_FALSE(fs::exists(fs::path(trips.catalogue.path) / "catalogue.db"));
    EXPECT_FALSE(fs::exists(fs::path(trips.catalogue.path) / "catalogue.json"));
    EXPECT_FALSE(fs::exists(fs::path(trips.catalogue.path) / "cache"));
    EXPECT_EQ(Manager::instance().list().size(), 1u);

    // A new catalogue of that name takes the photos up again.
    CreateResult again = Manager::instance().create("Trips", "");
    ASSERT_TRUE(again.ok) << again.error;
    EXPECT_NE(again.catalogue.id, trips.catalogue.id);
    EXPECT_TRUE(fs::exists(photo));

    // A folder that is no longer this catalogue is left alone entirely.
    CreateResult other = Manager::instance().create("Other", "");
    ASSERT_TRUE(other.ok);
    fs::remove(fs::path(other.catalogue.path) / "catalogue.json");
    touch(fs::path(other.catalogue.path) / "mine.txt");
    ASSERT_TRUE(Manager::instance().remove(other.catalogue.id).ok);
    EXPECT_TRUE(fs::exists(fs::path(other.catalogue.path) / "mine.txt"));

    // The open one: told now what will be left, done at the next start,
    // and the server comes back on another catalogue.
    touch(fs::path(st.catalogue.path) / "vurio" / "2026-12-18" / "b.jpg");
    ActionResult open_one = Manager::instance().remove(st.catalogue.id);
    ASSERT_TRUE(open_one.ok);
    EXPECT_TRUE(open_one.restart);
    EXPECT_EQ(open_one.kept_files, 1);
    EXPECT_TRUE(fs::exists(fs::path(st.catalogue.path) / "catalogue.json")) << "not yet";
    quit();
    openAppDb();
    Status after = launch();
    ASSERT_TRUE(after.open) << after.detail;
    EXPECT_NE(after.catalogue.id, st.catalogue.id);
    EXPECT_FALSE(fs::exists(fs::path(st.catalogue.path) / "catalogue.json"));
    EXPECT_TRUE(fs::exists(fs::path(st.catalogue.path) / "vurio" / "2026-12-18" / "b.jpg"));
}

TEST_F(CatalogueTest, DeletingTheOnlyCatalogueStartsAFreshDefault)
{
    Status st = launch();
    ASSERT_TRUE(st.open);
    touch(fs::path(st.catalogue.path) / "vurio" / "2026-12-18" / "b.jpg");
    ASSERT_TRUE(Manager::instance().remove(st.catalogue.id).restart);
    quit();
    openAppDb();
    Status after = launch();
    ASSERT_TRUE(after.open) << after.detail;
    EXPECT_EQ(after.catalogue.name, "default");
    EXPECT_NE(after.catalogue.id, st.catalogue.id);
    EXPECT_TRUE(fs::exists(Manager::instance().paths().imports() / "2026-12-18" / "b.jpg")) << "the photos are still its";
}

TEST_F(CatalogueTest, AMovedFolderCanBeLocated)
{
    Status st = launch();
    ASSERT_TRUE(st.open);
    CreateResult other = Manager::instance().create("Other", "");
    ASSERT_TRUE(other.ok);
    EXPECT_FALSE(Manager::instance().locate(st.catalogue.id, other.catalogue.path).ok) << "open: nothing to locate";
    quit();
    fs::path moved = home_ / "moved" / "Renamed in Finder";
    fs::create_directories(moved.parent_path());
    fs::rename(st.catalogue.path, moved);

    openAppDb();
    Status missing = launch();
    ASSERT_FALSE(missing.open);
    EXPECT_FALSE(Manager::instance().locate(st.catalogue.id, (home_ / "moved").string()).ok) << "not a catalogue";
    EXPECT_FALSE(Manager::instance().locate(st.catalogue.id, other.catalogue.path).ok) << "another catalogue";

    ActionResult r = Manager::instance().locate(st.catalogue.id, moved.string());
    ASSERT_TRUE(r.ok) << r.error;
    EXPECT_TRUE(r.restart) << "it is the one this server was meant to open";
    EXPECT_EQ(r.catalogue.name, "Renamed in Finder") << "the folder's name is the catalogue's name";
    quit();
    openAppDb();
    Status found = launch();
    ASSERT_TRUE(found.open) << found.detail;
    EXPECT_EQ(found.catalogue.id, st.catalogue.id);
    EXPECT_EQ(Manager::instance().paths().root, moved);
}

TEST_F(CatalogueTest, StoredPathsFollowACatalogueThatMoved)
{
    Status st = launch();
    ASSERT_TRUE(st.open);
    const fs::path old_root = Manager::instance().paths().root;
    auto run = [](DatabaseManager &db, const std::string &sql) {
        auto lease = db.acquireSessionLease();
        Poco::Data::Statement stmt(lease.get());
        stmt << sql, Poco::Data::Keywords::now;
    };
    auto cached = [](DatabaseManager &db, const std::string &table) {
        auto lease = db.acquireSessionLease();
        Poco::Data::Statement stmt(lease.get());
        stmt << "SELECT cached_path FROM " + table, Poco::Data::Keywords::now;
        Poco::Data::RecordSet rs(stmt);
        return rs.moveFirst() ? rs[0].convert<std::string>() : std::string();
    };
    {
        DatabaseManager db(Manager::instance().paths().database().string());
        ASSERT_TRUE(db.initialize());
        ASSERT_TRUE(ThumbnailCacheOps::ensureTable(db));
        ASSERT_TRUE(PreviewCacheOps::ensureTable(db));
        Manager::instance().rebase(db); // a first open records where it is
        run(db, "INSERT INTO thumbnail_cache(source_path,cached_path,thumbnail_size,file_size_bytes,source_modified_at,created_at,last_accessed_at) "
                "VALUES('/photos/a.jpg','" + (old_root / "cache/thumbnails/aa/a.jpg").string() + "',256,1,1,1,1)");
        run(db, "INSERT INTO preview_cache(source_path,cached_path,file_size_bytes,source_modified_at,created_at,last_accessed_at) "
                "VALUES('" + (old_root / "not/a/cache/b.jpg").string() + "','" + (old_root / "cache/previews/bb/b.jpg").string() + "',1,1,1,1)");
    }
    fs::path elsewhere = home_ / "elsewhere";
    fs::create_directories(elsewhere);
    ASSERT_TRUE(Manager::instance().move(st.catalogue.id, elsewhere.string()).restart);
    quit();
    openAppDb();
    ASSERT_TRUE(launch().open);
    const fs::path new_root = Manager::instance().paths().root;
    ASSERT_NE(new_root, old_root);
    DatabaseManager db(Manager::instance().paths().database().string());
    ASSERT_TRUE(db.initialize());
    Manager::instance().rebase(db);
    EXPECT_EQ(cached(db, "thumbnail_cache"), (new_root / "cache/thumbnails/aa/a.jpg").string());
    EXPECT_EQ(cached(db, "preview_cache"), (new_root / "cache/previews/bb/b.jpg").string());
    std::string root;
    ASSERT_TRUE(UserSettingsOps::get(db, Manager::kRootKey, root));
    EXPECT_EQ(root, new_root.string());
}

TEST(ProcessRestartTest, ARestartForgetsTheCatalogueItWasStartedOn)
{
    using MediaDedup::Core::ProcessRestart;
    std::vector<std::string> kept = {"server", "--config", "c.yaml", "--debug"};
    EXPECT_EQ(ProcessRestart::restartArguments({"server", "--config", "c.yaml", "--catalogue=Trips", "--debug"}), kept);
    EXPECT_EQ(ProcessRestart::restartArguments({"server", "--catalogue", "Trips", "--config", "c.yaml", "--debug"}), kept);
    EXPECT_EQ(ProcessRestart::restartArguments(kept), kept);
}

// ---- CAT-4: import and link -------------------------------------------

namespace
{
    void write(const fs::path &file, const std::string &content)
    {
        fs::create_directories(file.parent_path());
        std::ofstream(file) << content;
    }

    std::string read(const fs::path &file)
    {
        std::ifstream in(file);
        return std::string(std::istreambuf_iterator<char>(in), {});
    }

    AddOptions photoOptions()
    {
        AddOptions o;
        o.extensions = {"jpg", "cr3"};
        // A stand-in for EXIF: the day is in the file's name when it has one.
        o.capture_day = [](const std::string &file) {
            const std::string name = fs::path(file).stem().string();
            return name.rfind("taken-", 0) == 0 ? name.substr(6, 10) : std::string();
        };
        return o;
    }
}

TEST(ImporterTest, TheDayComesFromTheExifDate)
{
    EXPECT_EQ(Importer::dayFromExif("2026:12:19 10:11:12"), "2026-12-19");
    EXPECT_EQ(Importer::dayFromExif("2026-12-19T10:11:12"), "2026-12-19");
    EXPECT_EQ(Importer::dayFromExif("0000:00:00 00:00:00"), "") << "a camera with no clock set";
    EXPECT_EQ(Importer::dayFromExif(""), "");
    EXPECT_EQ(Importer::dayFromExif("yesterday!!"), "");
}

TEST_F(CatalogueTest, ImportCopiesIntoOneFolderPerDay)
{
    ASSERT_TRUE(launch().open);
    const Paths paths = Manager::instance().paths();
    const fs::path src = home_ / "card";
    write(src / "taken-2026-12-18.jpg", "one");
    write(src / "deep" / "er" / "taken-2026-12-19.JPG", "two");
    write(src / "deep" / "no-date.cr3", "three");
    write(src / "notes.txt", "not a photo");
    write(src / ".hidden" / "taken-2026-12-01.jpg", "hidden");

    AddResult r = Importer::import(paths, {(src / "taken-2026-12-18.jpg").string(), (src / "deep").string(),
                                           (src / "notes.txt").string(), (src / "gone.jpg").string()},
                                   photoOptions());
    EXPECT_EQ(r.imported, 3);
    ASSERT_EQ(r.skipped.size(), 1u);
    EXPECT_EQ(fs::path(r.skipped[0]).filename(), "notes.txt");
    ASSERT_EQ(r.failed.size(), 1u);

    EXPECT_EQ(read(paths.imports() / "2026-12-18" / "taken-2026-12-18.jpg"), "one");
    // A dropped folder's own structure is not kept.
    EXPECT_EQ(read(paths.imports() / "2026-12-19" / "taken-2026-12-19.JPG"), "two");
    // No date taken: the day the file was created.
    EXPECT_EQ(read(paths.imports() / Importer::dayFromFile(src / "deep" / "no-date.cr3") / "no-date.cr3"), "three");
    // The originals are as they were.
    EXPECT_EQ(read(src / "taken-2026-12-18.jpg"), "one");
    EXPECT_EQ(read(src / "deep" / "er" / "taken-2026-12-19.JPG"), "two");
    // Nothing half-copied is left behind.
    for (const auto &e : fs::recursive_directory_iterator(paths.imports()))
        EXPECT_NE(e.path().extension(), ".importing") << e.path();
}

TEST_F(CatalogueTest, ImportingTwiceAddsNothingAndANamesakeGetsANumber)
{
    ASSERT_TRUE(launch().open);
    const Paths paths = Manager::instance().paths();
    const fs::path a = home_ / "a" / "taken-2026-12-18.jpg", b = home_ / "b" / "taken-2026-12-18.jpg";
    write(a, "one");
    write(b, "another photo");

    EXPECT_EQ(Importer::import(paths, {a.string()}, photoOptions()).imported, 1);
    AddResult again = Importer::import(paths, {a.string()}, photoOptions());
    EXPECT_EQ(again.imported, 0);
    EXPECT_EQ(again.already, 1);

    // Same name, same day, another photo: both are kept.
    EXPECT_EQ(Importer::import(paths, {b.string()}, photoOptions()).imported, 1);
    EXPECT_EQ(read(paths.imports() / "2026-12-18" / "taken-2026-12-18.jpg"), "one");
    EXPECT_EQ(read(paths.imports() / "2026-12-18" / "taken-2026-12-18 (2).jpg"), "another photo");
    AddResult both = Importer::import(paths, {a.string(), b.string()}, photoOptions());
    EXPECT_EQ(both.imported, 0);
    EXPECT_EQ(both.already, 2);

    // Dropped from the catalogue's own folder: it is in already.
    AddResult own = Importer::import(paths, {(paths.imports() / "2026-12-18").string()}, photoOptions());
    EXPECT_EQ(own.imported, 0);
    EXPECT_EQ(own.already, 2);
}

TEST_F(CatalogueTest, LinkLeavesPhotosWhereTheyAre)
{
    ASSERT_TRUE(launch().open);
    const Paths paths = Manager::instance().paths();
    const fs::path a = home_ / "a" / "photo.jpg", b = home_ / "b" / "photo.jpg", folder = home_ / "shoot";
    write(a, "one");
    write(b, "another photo");
    write(home_ / "a" / "notes.txt", "not a photo");
    write(folder / "x.jpg", "x");

    AddResult r = Importer::link(paths, {a.string(), b.string(), (home_ / "a" / "notes.txt").string(), folder.string()},
                                 photoOptions());
    EXPECT_EQ(r.linked, 2);
    EXPECT_EQ(r.skipped.size(), 1u);
    // A folder is for the caller to scan as a location; nothing is linked from it.
    ASSERT_EQ(r.folders.size(), 1u);
    EXPECT_EQ(fs::path(r.folders[0]), folder);

    EXPECT_TRUE(fs::is_symlink(paths.linked() / "photo.jpg"));
    EXPECT_EQ(fs::read_symlink(paths.linked() / "photo.jpg"), a);
    EXPECT_EQ(fs::read_symlink(paths.linked() / "photo (2).jpg"), b);
    EXPECT_EQ(read(paths.linked() / "photo (2).jpg"), "another photo") << "the link reads as the photo";
    EXPECT_FALSE(fs::is_symlink(a)) << "the original is as it was";

    AddResult again = Importer::link(paths, {a.string(), b.string()}, photoOptions());
    EXPECT_EQ(again.linked, 0);
    EXPECT_EQ(again.already, 2);

    // Deleting the catalogue takes the links, never what they point to.
    Status st = Manager::instance().status();
    ASSERT_TRUE(Manager::instance().remove(st.catalogue.id).restart);
    quit();
    openAppDb();
    launch();
    std::error_code ec;
    EXPECT_FALSE(fs::exists(fs::symlink_status(fs::path(st.catalogue.path) / "linked" / "photo.jpg", ec)));
    EXPECT_EQ(read(a), "one");
    EXPECT_EQ(read(b), "another photo");
}
