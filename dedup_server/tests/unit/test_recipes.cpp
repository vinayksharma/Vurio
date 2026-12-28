// CHAIN-3 (docs/todo_tool_chain.md §7, §12): the recipe store end to end
// against a temp database — validation at save/import/apply, geometry
// exclusion, replace/append/insert with fresh ids, export/import round trip,
// conflict policies, newer-version refusal, hash dedup, starter seeding.

#include <Poco/Data/Session.h>
#include <gtest/gtest.h>
#include <algorithm>
#include <iostream>
#include <iomanip>
#include <cstdlib>
#include "adjustments/tool_registry.hpp"
#include "adjustments/render_plan.hpp"
#include "adjustments/export_renderer.hpp"
#include "adjustments/chain_engine.hpp"
#include <opencv2/imgproc.hpp>
#include <opencv2/imgcodecs.hpp>
#include <filesystem>
#include <fstream>
#include <string>
#include <unistd.h>

#include "adjustments/adjustment_document.hpp"
#include "adjustments/adjustment_store.hpp"
#include "adjustments/auto_enhance.hpp"
#include "adjustments/conditions.hpp"
#include "adjustments/drivers.hpp"
#include "adjustments/pipeline_requirements.hpp"
#include "adjustments/recipe_store.hpp"
#include "core/grpc_server/recipes_service.hpp"
#include "adjustments/scene_signals.hpp"
#include "adjustments/sidecar_store.hpp"
#include "database/audit_ops.hpp"
#include "database/database_manager.hpp"
#include "database/scanned_files_ops.hpp"
#include "database/thumbnail_cache_ops.hpp"
#include "database/user_settings_ops.hpp"
#include "filesmanager/files_service.hpp"

namespace fs = std::filesystem;
using namespace MediaDedup;
using MediaDedup::Adjustments::AdjustmentStore;
using MediaDedup::Adjustments::RecipeStore;
using nlohmann::json;

namespace
{
    const char *kRotateCropExposure = R"([
        {"id":"rot00001","tool":"rotate","params":{"version":1,"quarter_turns":1,"angle":0}},
        {"id":"crp00001","tool":"crop","params":{"version":1,"left":0.1,"top":0.1,"width":0.5,"height":0.5}},
        {"id":"exp00001","tool":"exposure","params":{"version":1,"ev":0.5},"blend":"multiply","strength":0.7}])";
    const char *kMono = R"([{"tool":"monochrome","params":{"version":1,"preset":"red_filter"}}])";
}

class RecipeStoreTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        base_ = fs::temp_directory_path() / ("mds_recipes_" + std::to_string(::getpid()) + "_" + std::to_string(++counter_));
        fs::remove_all(base_);
        fs::create_directories(base_ / "lib" / "2024");
        fs::create_directories(base_ / "data");
        db_path_ = (base_ / "data" / "dedup_server.db").string();
        db_ = std::make_shared<DatabaseManager>(db_path_);
        ASSERT_TRUE(db_->initialize());
        ASSERT_TRUE(ScannedFilesOps::ensureTable(*db_));
        ASSERT_TRUE(ThumbnailCacheOps::ensureTable(*db_));
        ASSERT_TRUE(UserSettingsOps::ensureTable(*db_));
        root_ = (base_ / "lib").string();
        FilesService files(*db_, nullptr);
        ASSERT_TRUE(files.registerMediaLocation(root_));
        key_ = FilesService::makeMediaLocationKey(root_);
        asset_ = (base_ / "lib" / "2024" / "DSC04624.JPG").string();
        {
            fs::create_directories(fs::path(asset_).parent_path());
            std::ofstream(asset_, std::ios::binary) << "not really a jpeg";
        }
        ScannedFileRow row;
        row.file_path = asset_;
        row.relative_path = "2024/DSC04624.JPG";
        row.file_name = "DSC04624.JPG";
        row.file_metadata = R"({"sizeBytes":17,"createdAt":1,"modifiedAt":1})";
        row.location_key = key_;
        row.processed = 2;
        row.exif_resolution = "1000x800";
        ASSERT_TRUE(ScannedFilesOps::upsert(*db_, row));
        AdjustmentStore::instance().initialize(db_, nullptr, Adjustments::SidecarStore::defaultSpoolRoot(db_path_));
        RecipeStore::instance().initialize(db_, nullptr);
    }

    void TearDown() override
    {
        RecipeStore::instance().reset();
        AdjustmentStore::instance().reset();
        db_.reset();
        fs::remove_all(base_);
    }

    static int counter_;
    fs::path base_;
    std::string db_path_, root_, key_, asset_;
    std::shared_ptr<DatabaseManager> db_;
};
int RecipeStoreTest::counter_ = 0;

// AUDIT-1: a recipe saved, changed, archived, deleted or imported through
// the service leaves a row that names it; applying one is an edit of the
// photograph.
TEST_F(RecipeStoreTest, RecipeChangesAndAppliedRecipesAreAudited)
{
    ASSERT_TRUE(AuditOps::ensureTable(*db_));
    MediaDedup::Core::RecipesServiceImpl service;

    vurio::dedup::SaveRecipeRequest save;
    save.set_name("Mono");
    save.set_chain_json(kMono);
    vurio::dedup::RecipeResponse saved;
    ASSERT_TRUE(service.SaveRecipe(nullptr, &save, &saved).ok());
    const std::string id = saved.recipe().id();
    ASSERT_FALSE(id.empty());
    vurio::dedup::RecipeResponse refused;
    EXPECT_FALSE(service.SaveRecipe(nullptr, &save, &refused).ok()) << "the name is taken";

    vurio::dedup::UpdateRecipeRequest update;
    update.set_id(id);
    update.set_name("Mono red");
    vurio::dedup::RecipeResponse updated;
    ASSERT_TRUE(service.UpdateRecipe(nullptr, &update, &updated).ok());

    vurio::dedup::SetRecipeArchivedRequest archive;
    archive.set_id(id);
    archive.set_archived(true);
    ASSERT_TRUE(service.SetRecipeArchived(nullptr, &archive, &updated).ok());

    vurio::dedup::ApplyRecipeRequest apply;
    apply.set_file_path(asset_);
    apply.set_recipe_id(id);
    vurio::dedup::SetAdjustmentsResponse applied;
    ASSERT_TRUE(service.ApplyRecipe(nullptr, &apply, &applied).ok());

    vurio::dedup::RecipeIdsRequest ids;
    ids.add_ids(id);
    vurio::dedup::RecipesFile file;
    ASSERT_TRUE(service.ExportRecipes(nullptr, &ids, &file).ok());

    vurio::dedup::RecipeIdRequest which;
    which.set_id(id);
    vurio::dedup::Empty nothing;
    ASSERT_TRUE(service.DeleteRecipe(nullptr, &which, &nothing).ok());
    EXPECT_FALSE(service.DeleteRecipe(nullptr, &which, &nothing).ok()) << "gone already";

    vurio::dedup::ImportRecipesRequest import;
    import.set_json(file.json());
    vurio::dedup::ImportRecipesResult imported;
    ASSERT_TRUE(service.ImportRecipes(nullptr, &import, &imported).ok());
    ASSERT_EQ(imported.imported(), 1) << imported.error_message();

    auto events = AuditOps::list(*db_);
    std::vector<std::string> kinds;
    for (auto it = events.rbegin(); it != events.rend(); ++it)
        kinds.push_back(it->event);
    EXPECT_EQ(kinds, (std::vector<std::string>{"recipe.save", "recipe.update", "recipe.archive", "edit",
                                               "recipe.delete", "recipe.import"}));
    ASSERT_EQ(events.size(), 6u);
    auto detail = json::parse(events[4].detail); // the update
    EXPECT_EQ(detail.value("name", ""), "Mono red");
    EXPECT_EQ(detail.value("was_name", ""), "Mono");
    EXPECT_EQ(detail.value("id", ""), id);
    detail = json::parse(events[2].detail); // the edit
    EXPECT_EQ(events[2].file_path, asset_);
    EXPECT_NE(detail.value("step", "").find("Mono red"), std::string::npos) << detail.dump();
    detail = json::parse(events[1].detail);
    EXPECT_EQ(detail.value("name", ""), "Mono red") << "a deleted recipe is still named";
    detail = json::parse(events[0].detail);
    EXPECT_EQ(detail.value("imported", 0), 1);
    EXPECT_EQ(detail["names"], json::array({"Mono red"}));
}

TEST_F(RecipeStoreTest, SaveDropsGeometryByDefaultAndValidates)
{
    auto &store = RecipeStore::instance();
    auto r = store.save("Mono lift", "test", kRotateCropExposure, "", false);
    ASSERT_EQ(r.outcome, RecipeStore::Outcome::Ok) << r.error;
    ASSERT_TRUE(r.recipe.has_value());
    EXPECT_FALSE(r.recipe->includes_geometry);
    json chain = json::parse(r.recipe->chain);
    ASSERT_EQ(chain.size(), 1u) << "rotate and crop dropped";
    EXPECT_EQ(chain[0]["tool"], "exposure");
    EXPECT_NE(chain[0]["id"], "exp00001") << "ids are fresh";
    EXPECT_EQ(chain[0]["blend"], "multiply");

    auto with = store.save("With crop", "", kRotateCropExposure, "", true);
    ASSERT_EQ(with.outcome, RecipeStore::Outcome::Ok) << with.error;
    EXPECT_TRUE(with.recipe->includes_geometry);
    EXPECT_EQ(json::parse(with.recipe->chain).size(), 3u);

    EXPECT_EQ(store.save("mono LIFT", "", kMono, "", false).outcome, RecipeStore::Outcome::AlreadyExists)
        << "names are unique, case-insensitively";
    EXPECT_EQ(store.save("", "", kMono, "", false).outcome, RecipeStore::Outcome::Invalid);
    EXPECT_EQ(store.save("Only geometry", "", R"([{"tool":"rotate","params":{"version":1,"quarter_turns":1}}])", "", false).outcome,
              RecipeStore::Outcome::Invalid) << "nothing left after dropping geometry";
    auto bad = store.save("Bad", "", R"([{"tool":"exposure","params":{"version":1,"ev":99}}])", "", false);
    EXPECT_EQ(bad.outcome, RecipeStore::Outcome::Invalid);
    EXPECT_NE(bad.error.find("ev"), std::string::npos);
    EXPECT_EQ(store.save("Split", "", R"([{"tool":"split","lanes":[{"steps":[{"tool":"rotate","params":{"version":1,"quarter_turns":1}}]}]}])", "", false).outcome,
              RecipeStore::Outcome::Invalid) << "geometry cannot live in a lane";
    EXPECT_EQ(store.save("Garbage", "", "not json", "", false).outcome, RecipeStore::Outcome::Invalid);
    EXPECT_EQ(store.list().size(), 2u);

    auto v = store.validate(kRotateCropExposure, asset_);
    EXPECT_TRUE(v.ok) << v.error;
    EXPECT_EQ(v.node_count, 3);
    auto corners = store.validate(R"([{"tool":"rotate","params":{"version":1,"angle":3}}])", asset_);
    EXPECT_FALSE(corners.ok);
    EXPECT_NE(corners.error.find("following crop"), std::string::npos);
}

TEST_F(RecipeStoreTest, SaveFromAPhotoUsesItsCommittedChain)
{
    auto &store = RecipeStore::instance();
    json doc = {{"format", "vurio-adjustments"}, {"version", 2}, {"chain", json::parse(kRotateCropExposure)}};
    ASSERT_EQ(AdjustmentStore::instance().setDocument(asset_, doc.dump(), "edit").outcome, AdjustmentStore::Outcome::Ok);
    auto r = store.save("From photo", "", "", asset_, false);
    ASSERT_EQ(r.outcome, RecipeStore::Outcome::Ok) << r.error;
    EXPECT_EQ(json::parse(r.recipe->chain).size(), 1u);
    std::string other = (base_ / "lib" / "2024" / "other.JPG").string();
    EXPECT_EQ(store.save("Nothing", "", "", other, false).outcome, RecipeStore::Outcome::NotFound);
}

TEST_F(RecipeStoreTest, ApplyReplacesAppendsAndInsertsWithFreshIds)
{
    auto &store = RecipeStore::instance();
    auto mono = store.save("Mono", "", kMono, "", false);
    ASSERT_EQ(mono.outcome, RecipeStore::Outcome::Ok);

    // Replace onto an un-edited photo.
    auto applied = store.apply(asset_, mono.recipe->id, RecipeStore::ApplyMode::Replace, 0);
    ASSERT_EQ(applied.outcome, AdjustmentStore::Outcome::Ok) << applied.error;
    EXPECT_NE(applied.render_revision, 0);
    ASSERT_GE(applied.history_steps.size(), 2u);
    EXPECT_EQ(applied.history_steps.back().first, "Apply recipe Mono");
    json chain = json::parse(AdjustmentStore::instance().documentJsonFor(asset_))["chain"];
    ASSERT_EQ(chain.size(), 1u);
    std::string first_id = chain[0]["id"];

    // Append: the recipe lands after the existing nodes with new ids.
    auto appended = store.apply(asset_, mono.recipe->id, RecipeStore::ApplyMode::Append, 0);
    ASSERT_EQ(appended.outcome, AdjustmentStore::Outcome::Ok) << appended.error;
    chain = json::parse(AdjustmentStore::instance().documentJsonFor(asset_))["chain"];
    ASSERT_EQ(chain.size(), 2u);
    EXPECT_EQ(chain[0]["id"], first_id);
    EXPECT_NE(chain[1]["id"], first_id);
    EXPECT_EQ(appended.history_steps.back().first, "Add recipe Mono");

    // Insert at 1 with a two-node recipe: order is kept.
    auto two = store.save("Two", "", R"([{"tool":"exposure","params":{"version":1,"ev":0.3}},{"tool":"gamma","params":{"version":1,"gamma":1.2}}])", "", false);
    ASSERT_EQ(two.outcome, RecipeStore::Outcome::Ok) << two.error;
    auto inserted = store.apply(asset_, two.recipe->id, RecipeStore::ApplyMode::Insert, 1);
    ASSERT_EQ(inserted.outcome, AdjustmentStore::Outcome::Ok) << inserted.error;
    chain = json::parse(AdjustmentStore::instance().documentJsonFor(asset_))["chain"];
    ASSERT_EQ(chain.size(), 4u);
    EXPECT_EQ(chain[0]["tool"], "monochrome");
    EXPECT_EQ(chain[1]["tool"], "exposure");
    EXPECT_EQ(chain[2]["tool"], "gamma");
    EXPECT_EQ(chain[3]["tool"], "monochrome");

    EXPECT_EQ(store.apply(asset_, "nope", RecipeStore::ApplyMode::Replace, 0).outcome, AdjustmentStore::Outcome::NotFound);
    EXPECT_EQ(store.apply("/nope.jpg", mono.recipe->id, RecipeStore::ApplyMode::Replace, 0).outcome,
              AdjustmentStore::Outcome::NotFound);
}

TEST_F(RecipeStoreTest, ExportImportRoundTripConflictsAndDedup)
{
    auto &store = RecipeStore::instance();
    ASSERT_EQ(store.save("Mono", "bw", kMono, "", false).outcome, RecipeStore::Outcome::Ok);
    ASSERT_EQ(store.save("With crop", "", kRotateCropExposure, "", true).outcome, RecipeStore::Outcome::Ok);
    std::string text = store.exportJson({});
    json file = json::parse(text);
    // SPEC-1: the published pipeline format, each recipe a flat graph.
    EXPECT_EQ(file["format"], "vurio-pipeline");
    EXPECT_EQ(file["version"], 1);
    EXPECT_EQ(file["environment"], "vurio.pipeline.v1");
    ASSERT_EQ(file["pipelines"].size(), 2u);
    EXPECT_EQ(file["pipelines"][0]["name"], "Mono");
    EXPECT_EQ(file["pipelines"][0]["description"], "bw");
    EXPECT_EQ(file["pipelines"][0]["nodes"].size(), 1u);
    EXPECT_EQ(file["pipelines"][0]["edges"].size(), 2u);
    EXPECT_FALSE(file["pipelines"][0].contains("chain"));
    EXPECT_TRUE(file["pipelines"][1]["includes_geometry"].get<bool>());

    // Export a subset.
    std::string mono_id = store.list()[0].id;
    EXPECT_EQ(json::parse(store.exportJson({mono_id}))["pipelines"].size(), 1u);

    // Import into the same store: both already present by hash → skipped.
    auto skipped = store.importJson(text, RecipeStore::ConflictPolicy::Skip);
    ASSERT_TRUE(skipped.ok) << skipped.error;
    EXPECT_EQ(skipped.imported, 0);
    EXPECT_EQ(skipped.skipped, 2);
    EXPECT_EQ(skipped.outcomes[0].outcome, "skipped");

    // API-FIX-1: each outcome names the stored recipe, so a caller can
    // apply it without listing the library and matching names.
    EXPECT_EQ(skipped.outcomes[0].id, mono_id);

    // API-FIX-1: a check stores nothing and says what an import would.
    {
        json probe = {{"format", "vurio-recipes"}, {"version", 1}};
        probe["recipes"] = json::array({{{"name", "Fine"}, {"chain", json::parse(R"([{"tool":"gamma","params":{"version":1,"gamma":1.2}}])")}},
                                        {{"name", "Broken"}, {"chain", json::parse(R"([{"tool":"exposure","params":{"version":1,"ev":50}}])")}},
                                        {{"name", "Misspelt"}, {"chain", json::parse(R"([{"tool":"exposure","params":{"version":1,"evv":1}}])")}}});
        const size_t before = store.list().size();
        auto checked = store.importJson(probe.dump(), RecipeStore::ConflictPolicy::KeepBoth, true);
        ASSERT_TRUE(checked.ok);
        ASSERT_EQ(checked.outcomes.size(), 3u);
        EXPECT_EQ(checked.outcomes[0].outcome, "valid");
        EXPECT_EQ(checked.outcomes[1].outcome, "error");
        EXPECT_FALSE(checked.outcomes[1].message.empty());
        EXPECT_EQ(checked.outcomes[2].outcome, "error");
        EXPECT_EQ(checked.imported, 0);
        // A refusal names the node by the id its author gave it.
        json graph = {{"format", "vurio-pipeline"}, {"version", 1}, {"environment", "vurio.pipeline.v1"}};
        graph["pipelines"] = json::array({{{"name", "Turned"},
                                           {"nodes", json::parse(R"([{"id":"my_turn","tool":"exposure","params":{"version":1,"ev":50}}])")},
                                           {"edges", json::parse(R"([{"from":"in","to":"my_turn"},{"from":"my_turn","to":"out"}])")}}});
        auto named = store.importJson(graph.dump(), RecipeStore::ConflictPolicy::KeepBoth, true);
        ASSERT_EQ(named.outcomes.size(), 1u);
        EXPECT_EQ(named.outcomes[0].outcome, "error");
        EXPECT_NE(named.outcomes[0].message.find("my_turn"), std::string::npos) << named.outcomes[0].message;
        EXPECT_EQ(store.list().size(), before);
    }

    // Keep both: stored again under a suffixed name.
    auto both = store.importJson(text, RecipeStore::ConflictPolicy::KeepBoth);
    ASSERT_EQ(both.outcomes.size(), 2u);
    EXPECT_FALSE(both.outcomes[0].id.empty());
    EXPECT_NE(both.outcomes[0].id, mono_id);
    EXPECT_EQ(both.imported, 2);
    EXPECT_EQ(both.outcomes[0].outcome, "renamed");
    EXPECT_NE(both.outcomes[0].message.find("Mono 2"), std::string::npos);
    EXPECT_EQ(store.list().size(), 4u);
    EXPECT_EQ(store.get(store.list()[1].id)->source, "imported");

    // Replace: a different chain under an existing name overwrites it.
    // Written in the format before SPEC-1, which still imports.
    json changed = {{"format", "vurio-recipes"}, {"version", 1}};
    changed["recipes"] = json::array({{{"name", "Mono"}, {"description", "new"}, {"chain", json::parse(R"([{"tool":"gamma","params":{"version":1,"gamma":1.5}}])")}}});
    auto replaced = store.importJson(changed.dump(), RecipeStore::ConflictPolicy::Replace);
    EXPECT_EQ(replaced.replaced, 1);
    auto mono_now = store.get(mono_id);
    ASSERT_TRUE(mono_now.has_value());
    EXPECT_EQ(mono_now->description, "new");
    EXPECT_EQ(json::parse(mono_now->chain)[0]["tool"], "gamma");

    // Invalid entries are reported, not stored; newer files are refused.
    json bad = {{"format", "vurio-recipes"}, {"version", 1}};
    bad["recipes"] = json::array({{{"name", "Broken"}, {"chain", json::parse(R"([{"tool":"exposure","params":{"version":1,"ev":50}}])")}},
                                  {{"chain", json::array()}}});
    auto broken = store.importJson(bad.dump(), RecipeStore::ConflictPolicy::KeepBoth);
    EXPECT_TRUE(broken.ok);
    EXPECT_EQ(broken.imported, 0);
    ASSERT_EQ(broken.outcomes.size(), 2u);
    EXPECT_EQ(broken.outcomes[0].outcome, "error");
    EXPECT_EQ(broken.outcomes[1].outcome, "error");
    json newer = file;
    newer["version"] = 99;
    EXPECT_FALSE(store.importJson(newer.dump(), RecipeStore::ConflictPolicy::KeepBoth).ok);
    EXPECT_FALSE(store.importJson("{\"format\":\"xmp\"}", RecipeStore::ConflictPolicy::KeepBoth).ok);
    EXPECT_FALSE(store.importJson("nope", RecipeStore::ConflictPolicy::KeepBoth).ok);
}

TEST_F(RecipeStoreTest, UpdateRenamesAndReplacesTheChainAndDeleteRemoves)
{
    auto &store = RecipeStore::instance();
    auto a = store.save("A", "", kMono, "", false);
    auto b = store.save("B", "", kRotateCropExposure, "", false);
    ASSERT_EQ(a.outcome, RecipeStore::Outcome::Ok);
    ASSERT_EQ(b.outcome, RecipeStore::Outcome::Ok);
    EXPECT_EQ(store.update(a.recipe->id, "b", "", false, "").outcome, RecipeStore::Outcome::AlreadyExists);
    auto renamed = store.update(a.recipe->id, "A2", "desc", false, "");
    ASSERT_EQ(renamed.outcome, RecipeStore::Outcome::Ok) << renamed.error;
    EXPECT_EQ(store.get(a.recipe->id)->name, "A2");
    EXPECT_EQ(store.get(a.recipe->id)->description, "desc");
    auto rechained = store.update(a.recipe->id, "", "desc", true, kRotateCropExposure);
    ASSERT_EQ(rechained.outcome, RecipeStore::Outcome::Ok) << rechained.error;
    EXPECT_TRUE(store.get(a.recipe->id)->includes_geometry) << "update keeps geometry as given";
    EXPECT_EQ(store.update(a.recipe->id, "", "", true, "[{\"tool\":\"exposure\",\"params\":{\"ev\":9}}]").outcome,
              RecipeStore::Outcome::Invalid);
    EXPECT_EQ(store.update("nope", "x", "", false, "").outcome, RecipeStore::Outcome::NotFound);
    EXPECT_TRUE(store.remove(a.recipe->id));
    EXPECT_FALSE(store.get(a.recipe->id).has_value());
    EXPECT_EQ(store.list().size(), 1u);
}

TEST_F(RecipeStoreTest, ADrivenRecipeIsResolvedForThePhotoItIsAppliedTo)
{
    auto &store = RecipeStore::instance();
    const std::string driven = R"([{"tool":"grain","params":{"version":1,"amount":0.2},
        "drivers":{"amount":{"signal":"scene_brightness","points":[[0.2,0.5],[0.8,0.1]]}}}])";
    auto saved = store.save("Adaptive grain", "", driven, "", false);
    ASSERT_EQ(saved.outcome, RecipeStore::Outcome::Ok) << saved.error;
    EXPECT_NE(saved.recipe->chain.find("\"drivers\""), std::string::npos) << "the recipe keeps its drivers";
    // The same nodes following something else are another recipe.
    const std::string plain = R"([{"tool":"grain","params":{"version":1,"amount":0.2}}])";
    EXPECT_NE(RecipeStore::contentHash(json::parse(driven)), RecipeStore::contentHash(json::parse(plain)));
    EXPECT_EQ(store.save("Bad driver", "", R"([{"tool":"grain","drivers":{"amount":{"signal":"mood","points":[[0,0]]}}}])", "", false).outcome,
              RecipeStore::Outcome::Invalid);

    // A dark scene by its exposure; the picture itself is unreadable here.
    Adjustments::SignalService::instance().configure(
        [](const std::string &, int, Adjustments::Size &) { return cv::Mat(); },
        [](const std::string &) {
            Adjustments::SceneSignals::Exposure e;
            e.iso = 3200;
            e.shutter_seconds = 1.0 / 30;
            e.aperture = 1.8;
            return e;
        });
    auto applied = store.apply(asset_, saved.recipe->id, RecipeStore::ApplyMode::Replace, 0);
    Adjustments::SignalService::instance().reset();
    ASSERT_EQ(applied.outcome, AdjustmentStore::Outcome::Ok) << applied.error;
    json chain;
    std::string error;
    ASSERT_TRUE(RecipeStore::parseChain(AdjustmentStore::instance().documentJsonFor(asset_), chain, error)) << error;
    ASSERT_EQ(chain.size(), 1u);
    // EV 1.6 -> brightness 0.225 -> amount 0.5 - (0.025/0.6)·0.4
    EXPECT_NEAR(chain[0]["params"]["amount"].get<double>(), 0.4833, 2e-3);
    EXPECT_TRUE(chain[0].contains("drivers")) << "the photo's node still knows what it follows";
}

// SPEC-1: a step whose condition says no for the photo goes in switched off.
TEST_F(RecipeStoreTest, AConditionIsAnsweredForThePhotoTheRecipeIsAppliedTo)
{
    auto &store = RecipeStore::instance();
    const std::string conditional = R"([
        {"tool":"denoise","params":{"version":1,"luminance":0.2,"color":0.2},"when":"source.iso >= 1600"},
        {"tool":"grain","params":{"version":1,"amount":0.2},"when":"source.iso < 1600"},
        {"tool":"split","lanes":[{"name":"Glow","when":"source.camera_model == 'X-T5'",
            "mask":{"components":[{"source":"luminance","params":{"lo":0.0,"hi":0.35,"knee":0.3}}]},
            "steps":[{"tool":"blur","params":{"version":1,"radius":0.01,"linear":true}}],
            "merge":{"blend":"linear_add","strength":0.5}}]}])";
    auto saved = store.save("Conditional", "", conditional, "", false);
    ASSERT_EQ(saved.outcome, RecipeStore::Outcome::Ok) << saved.error;
    EXPECT_NE(saved.recipe->chain.find("\"when\""), std::string::npos) << "the recipe keeps its conditions";
    // The same steps acting at another time are another recipe.
    json other = json::parse(conditional);
    other[0]["when"] = "source.iso >= 6400";
    EXPECT_NE(RecipeStore::contentHash(json::parse(conditional)), RecipeStore::contentHash(other));
    // A condition that does not check is refused when the recipe is saved, naming the step.
    auto refused = store.save("Typo", "", R"([{"tool":"grain","params":{"version":1,"amount":0.2},"when":"source.isoo > 100"}])", "", false);
    EXPECT_EQ(refused.outcome, RecipeStore::Outcome::Invalid);
    EXPECT_NE(refused.error.find("grain"), std::string::npos) << refused.error;
    EXPECT_NE(refused.error.find("isoo"), std::string::npos) << refused.error;

    Adjustments::SignalService::instance().configure(
        [](const std::string &, int, Adjustments::Size &) { return cv::Mat(); },
        [](const std::string &) {
            Adjustments::SceneSignals::Exposure e;
            e.iso = 3200;
            e.shutter_seconds = 1.0 / 30;
            e.aperture = 1.8;
            return e;
        });
    Adjustments::Conditions::configure([](const std::string &) { return json{{"camera_model", "ILCE-7M4"}}; });
    auto applied = store.apply(asset_, saved.recipe->id, RecipeStore::ApplyMode::Replace, 0);
    Adjustments::Conditions::configure(nullptr);
    Adjustments::SignalService::instance().reset();
    ASSERT_EQ(applied.outcome, AdjustmentStore::Outcome::Ok) << applied.error;
    json chain;
    std::string error;
    ASSERT_TRUE(RecipeStore::parseChain(AdjustmentStore::instance().documentJsonFor(asset_), chain, error)) << error;
    ASSERT_EQ(chain.size(), 3u);
    EXPECT_TRUE(chain[0].value("enabled", true)) << "ISO 3200: denoise runs";
    EXPECT_FALSE(chain[1].value("enabled", true)) << "ISO 3200: grain is switched off";
    EXPECT_EQ(chain[1]["when"], "source.iso < 1600") << "and still says why";
    EXPECT_FALSE(chain[2]["lanes"][0].value("enabled", true)) << "another camera: the branch is switched off";

    // The conditions travel in the file and come back.
    json file = json::parse(store.exportJson({saved.recipe->id}));
    ASSERT_EQ(file["pipelines"][0]["nodes"].size(), 4u);
    EXPECT_EQ(file["pipelines"][0]["nodes"][3]["when"], "source.camera_model == 'X-T5'");
    ASSERT_TRUE(store.remove(saved.recipe->id));
    auto imported = store.importJson(file.dump(), RecipeStore::ConflictPolicy::Skip);
    ASSERT_TRUE(imported.ok) << imported.error;
    ASSERT_EQ(imported.imported, 1) << imported.outcomes[0].message;
    EXPECT_EQ(store.list()[0].content_hash, saved.recipe->content_hash);
}

// SPEC-1: a parameter the tool does not have is refused on import, as the
// schema refuses it; the engine would have ignored it without a word.
TEST_F(RecipeStoreTest, ImportRefusesAParameterTheToolDoesNotHave)
{
    auto &store = RecipeStore::instance();
    const auto file = [](const std::string &params, const std::string &mask_params = R"({"version":1})") {
        return R"({"format":"vurio-pipeline","version":1,"pipelines":[{"name":"Typo","nodes":[
            {"id":"g","tool":"grain","params":)" + params + R"(},
            {"id":"k","tool":"bright_contrast","params":{"version":1,"contrast":0.1}},
            {"id":"m","name":"Glow","merge":{"blend":"normal","strength":1},
             "mask":{"components":[{"source":"full","params":)" + mask_params + R"(}]}}],
            "edges":[{"from":"in","to":"g"},{"from":"g","to":"k"},{"from":"k","to":"m","port":"layer"},
                     {"from":"g","to":"m"},{"from":"m","to":"out"}]}]})";
    };
    auto good = store.importJson(file(R"({"version":1,"amount":0.2})"), RecipeStore::ConflictPolicy::KeepBoth);
    ASSERT_TRUE(good.ok) << good.error;
    ASSERT_EQ(good.outcomes.size(), 1u);
    EXPECT_EQ(good.outcomes[0].outcome, "imported") << good.outcomes[0].message;

    auto typo = store.importJson(file(R"({"version":1,"amout":0.2})"), RecipeStore::ConflictPolicy::KeepBoth);
    ASSERT_EQ(typo.outcomes.size(), 1u);
    EXPECT_EQ(typo.outcomes[0].outcome, "error");
    EXPECT_NE(typo.outcomes[0].message.find("'amout'"), std::string::npos) << typo.outcomes[0].message;
    EXPECT_NE(typo.outcomes[0].message.find("Grain"), std::string::npos) << typo.outcomes[0].message;

    auto mask = store.importJson(file(R"({"version":1,"amount":0.2})", R"({"version":1,"fether":0.1})"),
                                 RecipeStore::ConflictPolicy::KeepBoth);
    ASSERT_EQ(mask.outcomes.size(), 1u);
    EXPECT_EQ(mask.outcomes[0].outcome, "error");
    EXPECT_NE(mask.outcomes[0].message.find("'fether'"), std::string::npos) << mask.outcomes[0].message;
    EXPECT_NE(mask.outcomes[0].message.find("Glow"), std::string::npos) << mask.outcomes[0].message;
}

// SPEC-3: a recipe that needs what this build does not have is refused,
// and the message says what it needs.
TEST_F(RecipeStoreTest, ImportRefusesWhatThisBuildDoesNotHaveAndSaysWhat)
{
    auto &store = RecipeStore::instance();
    const auto file = [](const std::string &node, const std::string &requires_list = "") {
        return R"({"format":"vurio-pipeline","version":1,"minor":3,"pipelines":[{"name":"Newer",)" +
               (requires_list.empty() ? std::string() : "\"requires\":" + requires_list + ",") +
               R"("nodes":[)" + node + R"(],"edges":[{"from":"in","to":"n"},{"from":"n","to":"out"}]}]})";
    };
    const auto refused = [&](const std::string &text, const std::vector<std::string> &expect) {
        auto r = store.importJson(text, RecipeStore::ConflictPolicy::KeepBoth);
        ASSERT_EQ(r.outcomes.size(), 1u) << r.error;
        EXPECT_EQ(r.outcomes[0].outcome, "error") << text;
        EXPECT_NE(r.outcomes[0].message.find("needs a newer version of Vurio"), std::string::npos) << r.outcomes[0].message;
        for (const auto &e : expect)
            EXPECT_NE(r.outcomes[0].message.find(e), std::string::npos) << r.outcomes[0].message;
    };
    const std::string grain = R"({"id":"n","tool":"grain","params":{"version":1,"amount":0.2}})";

    // Nothing missing: imported, with or without the list.
    auto ok = store.importJson(file(grain, R"(["tool.grain@1","blend.normal","signal.iso","field.source.iso","mask.sky@1"])"),
                               RecipeStore::ConflictPolicy::KeepBoth);
    ASSERT_EQ(ok.outcomes.size(), 1u) << ok.error;
    EXPECT_EQ(ok.outcomes[0].outcome, "imported") << ok.outcomes[0].message;

    // A tool this build does not have: before SPEC-3 it was kept and did nothing.
    refused(file(R"({"id":"n","tool":"halation","params":{"version":1,"amount":0.2}})"), {"the tool 'halation'"});
    // A known tool written for a newer version of its parameters.
    refused(file(R"({"id":"n","tool":"grain","params":{"version":9,"amount":0.2}})"),
            {"version 9 of the Grain tool", "this version has 1"});
    // Listed needs are enough on their own, whatever the kind, and all are named.
    refused(file(grain, R"(["tool.grain@1","tool.halation@1","mask.depth@1","blend.glow","signal.tilt","field.source.face_count","node.loop"])"),
            {"the tool 'halation'", "the mask source 'depth'", "the blend mode 'glow'", "the scene signal 'tilt'",
             "the condition value 'source.face_count'", "'node.loop'"});
    // A condition that reads a value this build does not measure.
    refused(file(R"({"id":"n","tool":"grain","params":{"version":1,"amount":0.2},"when":"source.face_count > 0"})"),
            {"the condition value 'source.face_count'"});
    // A malformed list is said to be one.
    auto bad = store.importJson(file(grain, R"("tool.grain@1")"), RecipeStore::ConflictPolicy::KeepBoth);
    ASSERT_EQ(bad.outcomes.size(), 1u);
    EXPECT_EQ(bad.outcomes[0].outcome, "error");
    EXPECT_NE(bad.outcomes[0].message.find("'requires'"), std::string::npos) << bad.outcomes[0].message;

    // The older recipes format is held to the same.
    auto old = store.importJson(R"({"format":"vurio-recipes","version":1,"recipes":[{"name":"Old newer",
                                    "chain":[{"tool":"halation","params":{"version":1}}]}]})",
                                RecipeStore::ConflictPolicy::KeepBoth);
    ASSERT_EQ(old.outcomes.size(), 1u) << old.error;
    EXPECT_EQ(old.outcomes[0].outcome, "error");
    EXPECT_NE(old.outcomes[0].message.find("the tool 'halation'"), std::string::npos) << old.outcomes[0].message;
}

// SPEC-3: export says what each recipe needs, and this build has all of it.
TEST_F(RecipeStoreTest, ExportListsWhatEachRecipeNeeds)
{
    auto &store = RecipeStore::instance();
    const std::string chain = R"J([
        {"tool":"denoise","params":{"version":1,"luminance":0.2},"when":"has(source.iso) && source.iso >= 1600 || scene.noise > 0.5"},
        {"tool":"grain","params":{"version":1,"amount":0.2},"blend":"overlay",
         "drivers":{"amount":{"signal":"scene_brightness","points":[[0,0.4],[1,0.1]]}}},
        {"tool":"split","lanes":[{"name":"Sky","merge":{"blend":"screen","strength":1},
          "when":"source.camera_make.startsWith('scene.fake') && !source.camera_model.contains(\"source.iso2\")",
          "mask":{"components":[{"source":"sky","params":{"version":1}}]},
          "steps":[{"tool":"exposure","params":{"version":1,"ev":0.2}}]}]}])J";
    auto saved = store.save("Needs", "", chain, "", false);
    ASSERT_EQ(saved.outcome, RecipeStore::Outcome::Ok) << saved.error;
    const json file = json::parse(store.exportJson({saved.recipe->id}));
    EXPECT_EQ(file.value("minor", -1), MediaDedup::Adjustments::PipelineRequirements::kMinor);
    const std::vector<std::string> needs = file["pipelines"][0]["requires"].get<std::vector<std::string>>();
    const std::vector<std::string> expect = {"blend.overlay", "blend.screen", "field.scene.noise", "field.source.camera_make",
                                             "field.source.camera_model", "field.source.iso", "mask.sky@1",
                                             "signal.scene_brightness", "tool.denoise@1", "tool.exposure@1", "tool.grain@1"};
    EXPECT_EQ(needs, expect);
    EXPECT_TRUE(MediaDedup::Adjustments::PipelineRequirements::missing(needs).empty());

    // Everything a recipe can need is among what the build says it has.
    const std::vector<std::string> features = MediaDedup::Adjustments::PipelineRequirements::features();
    for (const auto &n : needs)
        EXPECT_NE(std::find(features.begin(), features.end(), n), features.end()) << n;
    for (const auto &f : features)
        EXPECT_TRUE(MediaDedup::Adjustments::PipelineRequirements::missing({f}).empty()) << f;
    EXPECT_EQ(std::find(features.begin(), features.end(), "tool.split@1"), features.end());

    // And the file imports again.
    auto back = store.importJson(file.dump(), RecipeStore::ConflictPolicy::KeepBoth);
    ASSERT_EQ(back.outcomes.size(), 1u) << back.error;
    EXPECT_EQ(back.outcomes[0].outcome, "renamed") << back.outcomes[0].message;
}

TEST_F(RecipeStoreTest, AnAppliedRecipeIsOneGroupOnThePhoto)
{
    auto &store = RecipeStore::instance();
    const std::string two = R"([{"tool":"grain","params":{"version":1,"amount":0.2}},
                                {"tool":"vignette","params":{"version":1,"amount":0.1}}])";
    auto saved = store.save("Two steps", "", two, "", false);
    ASSERT_EQ(saved.outcome, RecipeStore::Outcome::Ok) << saved.error;
    EXPECT_EQ(saved.recipe->chain.find("\"group\""), std::string::npos);

    ASSERT_EQ(store.apply(asset_, saved.recipe->id, RecipeStore::ApplyMode::Replace, 0).outcome, AdjustmentStore::Outcome::Ok);
    auto appended = store.apply(asset_, saved.recipe->id, RecipeStore::ApplyMode::Append, 0);
    ASSERT_EQ(appended.outcome, AdjustmentStore::Outcome::Ok) << appended.error;
    json chain;
    std::string error;
    ASSERT_TRUE(RecipeStore::parseChain(AdjustmentStore::instance().documentJsonFor(asset_), chain, error)) << error;
    ASSERT_EQ(chain.size(), 4u);
    for (const auto &n : chain)
        EXPECT_EQ(n["group"]["name"], "Two steps");
    EXPECT_EQ(chain[0]["group"]["id"], chain[1]["group"]["id"]) << "one application, one group";
    EXPECT_EQ(chain[2]["group"]["id"], chain[3]["group"]["id"]);
    EXPECT_NE(chain[0]["group"]["id"], chain[2]["group"]["id"]) << "a second application is its own group";

    // The group is the photo's, not the recipe's: saving the chain drops it,
    // and it is no part of what the chain renders.
    for (const auto &n : RecipeStore::prepared(chain, true))
        EXPECT_FALSE(n.contains("group"));
    json bare = chain;
    for (auto &n : bare)
        n.erase("group");
    EXPECT_EQ(Adjustments::AdjustmentDocument::canonicalOf(chain), Adjustments::AdjustmentDocument::canonicalOf(bare));
}

TEST_F(RecipeStoreTest, AnArchivedRecipeIsKeptAndCanBeRestored)
{
    auto &store = RecipeStore::instance();
    ASSERT_EQ(store.seedBuiltins(), 4);
    auto a = store.save("Keeper", "", kRotateCropExposure, "", false);
    ASSERT_EQ(a.outcome, RecipeStore::Outcome::Ok) << a.error;
    EXPECT_FALSE(store.get(a.recipe->id)->archived);

    auto archived = store.setArchived(a.recipe->id, true);
    ASSERT_EQ(archived.outcome, RecipeStore::Outcome::Ok) << archived.error;
    EXPECT_TRUE(archived.recipe->archived);
    EXPECT_EQ(store.list().size(), 5u) << "archived recipes stay in the store";
    EXPECT_TRUE(store.get(a.recipe->id)->archived);
    EXPECT_EQ(store.get(a.recipe->id)->updated_at, a.recipe->updated_at) << "archiving is not an edit";

    // The name is still held, and the refusal says by what.
    auto clash = store.save("keeper", "", kRotateCropExposure, "", false);
    EXPECT_EQ(clash.outcome, RecipeStore::Outcome::AlreadyExists);
    EXPECT_NE(clash.error.find("archived"), std::string::npos) << clash.error;

    auto restored = store.setArchived(a.recipe->id, false);
    ASSERT_EQ(restored.outcome, RecipeStore::Outcome::Ok) << restored.error;
    EXPECT_FALSE(store.get(a.recipe->id)->archived);
    EXPECT_EQ(store.setArchived("nope", true).outcome, RecipeStore::Outcome::NotFound);

    // Starters archive and delete like any other; neither comes back on its own.
    std::string film_id, mono_id;
    for (const auto &row : store.list())
    {
        if (row.name == "Cine Tungsten 800") film_id = row.id;
        if (row.name == "Mono, red filter") mono_id = row.id;
    }
    ASSERT_EQ(store.setArchived(film_id, true).outcome, RecipeStore::Outcome::Ok);
    EXPECT_TRUE(store.remove(mono_id));
    EXPECT_EQ(store.seedBuiltins(), 0);
    EXPECT_TRUE(store.get(film_id)->archived) << "a restart does not un-archive a starter";
    EXPECT_FALSE(store.get(mono_id).has_value()) << "a deleted starter stays deleted";

    // Importing a recipe that sits in the archive brings it back.
    store.setArchived(a.recipe->id, true);
    std::string file = store.exportJson({a.recipe->id});
    auto imported = store.importJson(file, RecipeStore::ConflictPolicy::Skip);
    ASSERT_TRUE(imported.ok) << imported.error;
    EXPECT_EQ(imported.skipped, 1);
    EXPECT_EQ(store.list().size(), 4u) << "no second copy";
    EXPECT_FALSE(store.get(a.recipe->id)->archived);
}

TEST_F(RecipeStoreTest, ALibraryFromBeforeArchivingGainsTheColumn)
{
    // The table as it shipped before recipes could be archived, with a row.
    {
        auto lease = db_->acquireSessionLease();
        using Poco::Data::Keywords::now;
        lease.get() << "DROP TABLE recipes", now;
        lease.get() << "CREATE TABLE recipes (id TEXT PRIMARY KEY, name TEXT NOT NULL UNIQUE COLLATE NOCASE, "
                       "description TEXT NOT NULL DEFAULT '', chain TEXT NOT NULL, content_hash INTEGER NOT NULL, "
                       "includes_geometry INTEGER NOT NULL DEFAULT 0, source TEXT NOT NULL DEFAULT 'user', "
                       "created_at INTEGER NOT NULL, updated_at INTEGER NOT NULL)", now;
        lease.get() << "INSERT INTO recipes(id, name, chain, content_hash, created_at, updated_at) "
                       "VALUES('old1', 'Old one', '[]', 7, 1, 1)", now;
    }
    ASSERT_TRUE(RecipesOps::ensureTable(*db_)) << "adds the column";
    ASSERT_TRUE(RecipesOps::ensureTable(*db_)) << "and is a no-op on every later start";
    auto &store = RecipeStore::instance();
    ASSERT_TRUE(store.get("old1").has_value());
    EXPECT_FALSE(store.get("old1")->archived) << "existing recipes stay in the catalogue";
    EXPECT_EQ(store.setArchived("old1", true).outcome, RecipeStore::Outcome::Ok);
    EXPECT_TRUE(store.get("old1")->archived);
}

TEST_F(RecipeStoreTest, StarterRecipesAreOfferedToALibraryOnce)
{
    auto &store = RecipeStore::instance();
    EXPECT_EQ(store.seedBuiltins(), 4);
    EXPECT_EQ(store.list().size(), 4u);
    EXPECT_EQ(store.list()[0].source, "builtin");
    EXPECT_EQ(store.seedBuiltins(), 0) << "nothing is offered twice";
    bool film = false;
    for (const auto &row : store.list())
    {
        EXPECT_TRUE(store.validate(row.chain).ok) << row.name;
        if (row.name == "Cine Tungsten 800")
        {
            film = true;
            EXPECT_NE(row.chain.find("\"linear_add\""), std::string::npos) << "halation lanes";
            EXPECT_NE(row.chain.find("\"drivers\""), std::string::npos) << "it follows the scene";
        }
    }
    EXPECT_TRUE(film);
    // A starter left as shipped follows the build; one the user edited does not.
    std::string film_id, mono_id;
    for (const auto &row : store.list())
    {
        if (row.name == "Cine Tungsten 800") film_id = row.id;
        if (row.name == "Mono, red filter") mono_id = row.id;
    }
    const std::string older = R"([{"tool":"grain","params":{"version":1,"amount":0.1}}])";
    {
        // As an older build shipped them: same rows, another chain.
        for (const std::string &id : {film_id, mono_id})
        {
            auto row = RecipesOps::get(*db_, id);
            ASSERT_TRUE(row.has_value());
            row->chain = older;
            row->content_hash = RecipeStore::contentHash(json::parse(older));
            ASSERT_TRUE(RecipesOps::update(*db_, *row));
        }
        auto mine = RecipesOps::get(*db_, mono_id);
        mine->updated_at = mine->created_at + 60; // the user changed this one
        ASSERT_TRUE(RecipesOps::update(*db_, *mine));
    }
    EXPECT_EQ(store.seedBuiltins(), 0);
    EXPECT_NE(store.get(film_id)->chain.find("\"linear_add\""), std::string::npos) << "refreshed in place";
    EXPECT_EQ(store.get(film_id)->updated_at, store.get(film_id)->created_at);
    EXPECT_EQ(json::parse(store.get(mono_id)->chain).size(), 1u);
    EXPECT_EQ(json::parse(store.get(mono_id)->chain)[0]["tool"], "grain") << "the user's version is kept";
    ASSERT_TRUE(store.update(mono_id, "", "", true, R"([{"tool":"monochrome","params":{"version":1,"preset":"red_filter"}}])").outcome == RecipeStore::Outcome::Ok);

    // A starter that shipped under another name, or with another tooltip,
    // is brought up to date in place rather than offered a second time.
    {
        auto row = RecipesOps::get(*db_, film_id);
        row->name = "CineStill 800T";
        row->description = "As an older build described it.";
        ASSERT_TRUE(RecipesOps::update(*db_, *row));
        std::string listed;
        ASSERT_TRUE(UserSettingsOps::get(*db_, RecipeStore::kBuiltinsSeededKey, listed));
        json names = json::parse(listed), old_names = json::array();
        for (const auto &n : names)
            old_names.push_back(n == "Cine Tungsten 800" ? json("CineStill 800T") : n);
        ASSERT_TRUE(UserSettingsOps::upsert(*db_, RecipeStore::kBuiltinsSeededKey, old_names.dump()));
    }
    EXPECT_EQ(store.seedBuiltins(), 0);
    EXPECT_EQ(store.list().size(), 4u);
    EXPECT_EQ(store.get(film_id)->name, "Cine Tungsten 800");
    EXPECT_EQ(store.get(film_id)->description.rfind("Tungsten cinema film", 0), 0u);
    EXPECT_EQ(store.get(film_id)->updated_at, store.get(film_id)->created_at);

    // A starter the user deleted stays deleted.
    for (const auto &row : store.list())
        if (row.name == "Soft contrast")
            EXPECT_TRUE(store.remove(row.id));
    EXPECT_EQ(store.seedBuiltins(), 0);
    EXPECT_EQ(store.list().size(), 3u);
}

TEST_F(RecipeStoreTest, ALibraryFromBeforeTheListGetsOnlyTheNewStarters)
{
    auto &store = RecipeStore::instance();
    // An existing library: the user's own recipe, the old starters long gone.
    ASSERT_EQ(store.save("Mine", "", R"([{"tool":"exposure","params":{"version":1,"ev":0.3}}])", "", false).outcome,
              RecipeStore::Outcome::Ok);
    EXPECT_EQ(store.seedBuiltins(), 1);
    ASSERT_EQ(store.list().size(), 2u);
    bool film = false;
    for (const auto &row : store.list())
        film = film || row.name == "Cine Tungsten 800";
    EXPECT_TRUE(film);
    EXPECT_EQ(store.seedBuiltins(), 0);
}

// ---- CAP-1b: a recipe with parameters, end to end ----------------------

namespace
{
    namespace Drivers = MediaDedup::Adjustments::Drivers;
    namespace PipelineRequirements = MediaDedup::Adjustments::PipelineRequirements;
    using MediaDedup::Adjustments::AdjustmentDocument;
    using MediaDedup::Adjustments::ToolRegistry;
    int revisionOf(const json &chain)
    {
        AdjustmentDocument doc;
        doc.chain = chain;
        return doc.revision();
    }
}

TEST_F(RecipeStoreTest, AParametricRecipeImportsAppliesAtChosenValuesAndExportsAsItCame)
{
    auto &store = RecipeStore::instance();
    const std::string path = std::string(VURIO_SPEC_DIR) + "/pipeline/v1/examples/parametric_print.vurio-pipeline.json";
    std::ifstream in(path);
    ASSERT_TRUE(in.good()) << path;
    const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    const json file = json::parse(text);

    auto imported = store.importJson(text, RecipeStore::ConflictPolicy::KeepBoth);
    ASSERT_TRUE(imported.ok) << imported.error;
    ASSERT_EQ(imported.imported, 1) << (imported.outcomes.empty() ? "" : imported.outcomes[0].message);
    const RecipeRow recipe = store.list().front();
    const json stored = json::parse(recipe.chain);
    // The example lists what it needs, as export would.
    EXPECT_EQ(json(PipelineRequirements::of(stored)).dump(), file["pipelines"][0]["requires"].dump());
    EXPECT_EQ(Drivers::parameters(stored).size(), 5u);

    const auto valueOf = [](const json &chain, const std::string &tool, const std::string &param) {
        for (const auto &n : chain)
            if (n.value("tool", std::string()) == tool)
                return n["params"][param].get<double>();
        ADD_FAILURE() << "no " << tool;
        return 0.0;
    };

    // Applied as it is: every knob at its default.
    ASSERT_EQ(store.apply(asset_, recipe.id, RecipeStore::ApplyMode::Replace, 0).outcome, AdjustmentStore::Outcome::Ok);
    json chain = json::parse(AdjustmentStore::instance().documentJsonFor(asset_))["chain"];
    EXPECT_NEAR(valueOf(chain, "white_balance", "temperature"), 0.1625, 1e-6); // warmth 0.25 of 0.65
    EXPECT_NEAR(valueOf(chain, "bright_contrast", "contrast"), 0.2, 1e-6);    // contrast 0.4 of 0.5
    EXPECT_NEAR(valueOf(chain, "grain", "amount"), 0.105, 1e-6);              // grain 0.3 of 0.35
    EXPECT_NEAR(valueOf(chain, "levels", "out_black"), 0.03, 1e-6);           // fade 0.2 of 0.15
    const int revision_default = revisionOf(chain);

    // Applied with knobs moved: the values follow, and so does the render.
    auto applied = store.apply(asset_, recipe.id, RecipeStore::ApplyMode::Replace, 0,
                               {{"warmth", -1.0}, {"colour", -1.0}, {"grain", 0.0}});
    ASSERT_EQ(applied.outcome, AdjustmentStore::Outcome::Ok) << applied.error;
    chain = json::parse(AdjustmentStore::instance().documentJsonFor(asset_))["chain"];
    EXPECT_NEAR(valueOf(chain, "white_balance", "temperature"), -0.65, 1e-6);
    EXPECT_NEAR(valueOf(chain, "saturation", "amount"), -1.0, 1e-6);
    EXPECT_NEAR(valueOf(chain, "grain", "amount"), 0.0, 1e-6);
    EXPECT_NEAR(valueOf(chain, "bright_contrast", "contrast"), 0.2, 1e-6) << "a knob left alone keeps its default";
    EXPECT_NE(revisionOf(chain), revision_default);
    // The knobs are in the photograph's chain, under the recipe's group.
    const std::string group = chain[0]["group"]["id"].get<std::string>();
    json knobs = Drivers::parameters(chain, &group);
    ASSERT_EQ(knobs.size(), 5u);
    EXPECT_EQ(knobs[0]["id"], "warmth");
    EXPECT_NEAR(knobs[0]["value"].get<double>(), -1.0, 1e-9);
    EXPECT_NEAR(knobs[2]["value"].get<double>(), 0.4, 1e-9);

    // A name the recipe does not have is refused and nothing is committed.
    auto typo = store.apply(asset_, recipe.id, RecipeStore::ApplyMode::Replace, 0, {{"warmht", 0.5}});
    EXPECT_EQ(typo.outcome, AdjustmentStore::Outcome::Invalid);
    EXPECT_NE(typo.error.find("warmht"), std::string::npos);

    // Moving a knob afterwards (what SetChainParameters does) and saving
    // is an ordinary edit.
    std::string error;
    ASSERT_TRUE(Drivers::setParameters(chain, {{"fade", 1.0}}, ToolRegistry::instance(), &group, error)) << error;
    EXPECT_NEAR(valueOf(chain, "levels", "out_black"), 0.15, 1e-6);
    EXPECT_NEAR(valueOf(chain, "levels", "out_white"), 0.94, 1e-6);
    json doc = {{"format", AdjustmentDocument::kFormat}, {"version", AdjustmentDocument::kVersion}, {"chain", chain}};
    ASSERT_EQ(AdjustmentStore::instance().setDocument(asset_, doc.dump(), "Fade").outcome, AdjustmentStore::Outcome::Ok);

    // Saved from that photograph as a new recipe, the knobs stay knobs and
    // where they stood is where the new recipe starts.
    auto saved = store.save("Cold mono print", "", "", asset_, false);
    ASSERT_EQ(saved.outcome, RecipeStore::Outcome::Ok) << saved.error;
    const json resaved = Drivers::parameters(json::parse(saved.recipe->chain));
    ASSERT_EQ(resaved.size(), 5u);
    EXPECT_NEAR(resaved[0]["default"].get<double>(), -1.0, 1e-9);
    EXPECT_NEAR(resaved[3]["default"].get<double>(), 1.0, 1e-9);
    EXPECT_NE(saved.recipe->content_hash, recipe.content_hash) << "other defaults, another recipe";

    // Export writes the list once; importing that file gives the same recipe.
    const json exported = json::parse(store.exportJson({recipe.id}));
    const json &p = exported["pipelines"][0];
    EXPECT_EQ(p["parameters"].dump(), file["pipelines"][0]["parameters"].dump());
    for (const auto &node : p["nodes"])
        if (node.contains("drivers"))
            for (const auto &[target, driver] : node["drivers"].items())
                EXPECT_FALSE(driver.contains("declaration") || driver.contains("value")) << node.dump();
    EXPECT_NE(std::find(p["requires"].begin(), p["requires"].end(), "spec.parameters"), p["requires"].end());
    auto again = store.importJson(exported.dump(), RecipeStore::ConflictPolicy::Skip);
    ASSERT_TRUE(again.ok) << again.error;
    EXPECT_EQ(again.skipped, 1) << "the same recipe: " << (again.outcomes.empty() ? "" : again.outcomes[0].message);

    // A file whose step follows a parameter it does not declare is refused.
    json broken = file;
    broken["pipelines"][0]["parameters"].erase(0);
    auto refused = store.importJson(broken.dump(), RecipeStore::ConflictPolicy::KeepBoth);
    ASSERT_EQ(refused.outcomes.size(), 1u);
    EXPECT_EQ(refused.outcomes[0].outcome, "error");
    EXPECT_NE(refused.outcomes[0].message.find("warmth"), std::string::npos) << refused.outcomes[0].message;
}

// CAP-1b on real photographs. Set VURIO_PARAM_PHOTOS to a folder of COPIES
// (the test registers them in its own database; each gets an edit sidecar
// written beside it, the photograph itself is only read) and
// VURIO_PARAM_OUT to a folder for the renders. Each photograph
// gets the "Parametric print" example at its defaults and with one knob at
// a time at each end; the renders must move the way the knob says.
TEST_F(RecipeStoreTest, LiveAParametricRecipeMovesRealPhotographsTheWayItsKnobsSay)
{
    using namespace MediaDedup::Adjustments;
    const char *photos_env = std::getenv("VURIO_PARAM_PHOTOS");
    const char *out_env = std::getenv("VURIO_PARAM_OUT");
    if (!photos_env || !out_env)
        GTEST_SKIP() << "set VURIO_PARAM_PHOTOS to a folder of COPIES of photographs and VURIO_PARAM_OUT to a folder";
    std::vector<fs::path> photos;
    for (const auto &entry : fs::directory_iterator(photos_env))
        if (entry.is_regular_file() && entry.path().filename().string()[0] != '.')
            photos.push_back(entry.path());
    std::sort(photos.begin(), photos.end());
    ASSERT_FALSE(photos.empty());

    FilesService files(*db_, nullptr);
    ASSERT_TRUE(files.registerMediaLocation(photos_env));
    const std::string key = FilesService::makeMediaLocationKey(photos_env);
    SignalService::instance().configure(
        [](const std::string &path, int max_side, Size &base_full) {
            cv::Mat full = ChainEngine::decodeBgr8(path, 0);
            base_full = Size{static_cast<double>(full.cols), static_cast<double>(full.rows)};
            return ChainEngine::decodeBgr8(path, max_side);
        },
        [](const std::string &) { return SceneSignals::Exposure{}; });
    Exporter::instance().configure(
        Exporter::Defaults{"jpeg", 92}, [](const std::string &path) { return ChainEngine::decodeBgr8(path, 0); },
        [](const std::string &, bool, const std::string &) {});

    auto &store = RecipeStore::instance();
    std::ifstream in(std::string(VURIO_SPEC_DIR) + "/pipeline/v1/examples/parametric_print.vurio-pipeline.json");
    const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    auto imported = store.importJson(text, RecipeStore::ConflictPolicy::KeepBoth);
    ASSERT_EQ(imported.imported, 1) << imported.error;
    const RecipeRow recipe = store.list().front();

    struct Measure
    {
        double warmth = 0, colour = 0, contrast = 0, blacks = 0, whites = 0, texture = 0;
    };
    const auto measure = [](const std::string &path) {
        Measure m;
        cv::Mat bgr = cv::imread(path, cv::IMREAD_COLOR);
        if (bgr.empty())
            return m;
        const cv::Scalar mean = cv::mean(bgr);
        m.warmth = mean[2] - mean[0]; // red over blue
        cv::Mat hsv, grey, lap;
        cv::cvtColor(bgr, hsv, cv::COLOR_BGR2HSV);
        m.colour = cv::mean(hsv)[1] / 255.0;
        cv::cvtColor(bgr, grey, cv::COLOR_BGR2GRAY);
        cv::Scalar mu, sigma;
        cv::meanStdDev(grey, mu, sigma);
        m.contrast = sigma[0];
        std::vector<uchar> sorted(grey.begin<uchar>(), grey.end<uchar>());
        std::sort(sorted.begin(), sorted.end());
        m.blacks = sorted[sorted.size() / 100];
        m.whites = sorted[sorted.size() - 1 - sorted.size() / 100];
        cv::Laplacian(grey, lap, CV_64F);
        cv::meanStdDev(lap, mu, sigma);
        m.texture = sigma[0];
        return m;
    };

    struct Setting
    {
        std::string name;
        std::map<std::string, double> values;
    };
    const std::vector<Setting> settings = {
        {"default", {}},
        {"warmth-lo", {{"warmth", -1}}}, {"warmth-hi", {{"warmth", 1}}},
        {"colour-lo", {{"colour", -1}}}, {"colour-hi", {{"colour", 1}}},
        {"contrast-lo", {{"contrast", 0}}}, {"contrast-hi", {{"contrast", 1}}},
        {"fade-lo", {{"fade", 0}}}, {"fade-hi", {{"fade", 1}}},
        {"grain-lo", {{"grain", 0}}}, {"grain-hi", {{"grain", 1}}},
    };

    std::cout << std::fixed << std::setprecision(2);
    for (const auto &photo : photos)
    {
        ScannedFileRow row;
        row.file_path = photo.string();
        row.relative_path = photo.filename().string();
        row.file_name = photo.filename().string();
        row.file_metadata = R"({"sizeBytes":1,"createdAt":1,"modifiedAt":1})";
        row.location_key = key;
        row.processed = 2;
        ASSERT_TRUE(ScannedFilesOps::upsert(*db_, row));
        const auto before_bytes = fs::file_size(photo);
        const auto before_time = fs::last_write_time(photo);

        std::map<std::string, Measure> got;
        got["source"] = measure(photo.string());
        for (const auto &setting : settings)
        {
            auto applied = store.apply(photo.string(), recipe.id, RecipeStore::ApplyMode::Replace, 0, setting.values);
            ASSERT_EQ(applied.outcome, AdjustmentStore::Outcome::Ok) << applied.error;
            AdjustmentDocument doc;
            std::string error;
            ASSERT_TRUE(AdjustmentDocument::parse(AdjustmentStore::instance().documentJsonFor(photo.string()), doc, error)) << error;
            RenderPlan plan;
            ASSERT_TRUE(doc.compile(ToolRegistry::instance(), plan, error)) << error;
            ExportRequest request;
            request.file_path = photo.string();
            request.folder = out_env;
            request.format = "jpeg";
            request.quality = 92;
            request.max_side = 1200;
            request.name_suffix = setting.name;
            request.overwrite = true;
            const ExportResult result = Exporter::instance().run(request, plan);
            ASSERT_EQ(result.outcome, ExportResult::Outcome::Ok) << result.error;
            got[setting.name] = measure(result.written_path);
        }
        std::cout << "PARAM " << photo.filename().string() << "\n";
        for (const auto &name : std::vector<std::string>{"source", "default", "warmth-lo", "warmth-hi", "colour-lo", "colour-hi",
                                                          "contrast-lo", "contrast-hi", "fade-lo", "fade-hi", "grain-lo", "grain-hi"})
        {
            const Measure &m = got[name];
            std::cout << "PARAM   " << std::left << std::setw(12) << name << " warmth " << std::setw(8) << m.warmth
                      << " colour " << std::setw(6) << m.colour << " contrast " << std::setw(7) << m.contrast << " blacks "
                      << std::setw(7) << m.blacks << " whites " << std::setw(7) << m.whites << " texture " << m.texture << "\n";
        }
        const std::string who = photo.filename().string();
        EXPECT_LT(got["warmth-lo"].warmth, got["default"].warmth) << who;
        EXPECT_LT(got["default"].warmth, got["warmth-hi"].warmth) << who;
        EXPECT_LT(got["colour-lo"].colour, 0.02) << who << ": far left is black and white";
        EXPECT_LE(got["default"].colour, got["colour-hi"].colour) << who;
        EXPECT_LT(got["contrast-lo"].contrast, got["contrast-hi"].contrast) << who;
        EXPECT_LT(got["fade-lo"].blacks, got["fade-hi"].blacks) << who;
        EXPECT_GE(got["fade-lo"].whites, got["fade-hi"].whites) << who;
        EXPECT_LT(got["grain-lo"].texture, got["grain-hi"].texture) << who;
        // The photograph itself was read, never written.
        EXPECT_EQ(fs::file_size(photo), before_bytes) << who;
        EXPECT_EQ(fs::last_write_time(photo), before_time) << who;
    }
    Exporter::instance().reset();
    SignalService::instance().reset();
}

// CAP-1b: the call the app moves a knob with.
TEST_F(RecipeStoreTest, SetChainParametersMovesOneRecipesKnobsAndListsThem)
{
    const std::string chain = R"([
      {"id":"a","tool":"grain","params":{"version":1,"amount":0.1},"group":{"id":"g1","name":"One"},
       "drivers":{"amount":{"param":"strength","points":[[0,0],[1,0.6]],
                  "declaration":{"label":"Strength","min":0,"max":1,"default":0.5,"description":"How much."}}}},
      {"id":"b","tool":"grain","params":{"version":1,"amount":0.1},"group":{"id":"g2","name":"Two"},
       "drivers":{"amount":{"param":"strength","points":[[0,0],[1,0.6]],
                  "declaration":{"min":0,"max":1,"default":0.5}}}}
    ])";
    MediaDedup::Core::RecipesServiceImpl service;
    vurio::dedup::SetChainParametersRequest request;
    request.set_chain_json(chain);
    request.set_group_id("g1");
    (*request.mutable_values())["strength"] = 1.0;
    vurio::dedup::SetChainParametersResponse reply;
    ASSERT_TRUE(service.SetChainParameters(nullptr, &request, &reply).ok());
    ASSERT_TRUE(reply.ok()) << reply.error_message();
    EXPECT_EQ(reply.resolved(), 1);
    const json out = json::parse(reply.chain_json());
    EXPECT_NEAR(out[0]["params"]["amount"].get<double>(), 0.6, 1e-9);
    EXPECT_NEAR(out[1]["params"]["amount"].get<double>(), 0.1, 1e-9) << "the other recipe is untouched";
    ASSERT_EQ(reply.parameters_size(), 1);
    EXPECT_EQ(reply.parameters(0).id(), "strength");
    EXPECT_EQ(reply.parameters(0).label(), "Strength");
    EXPECT_EQ(reply.parameters(0).description(), "How much.");
    EXPECT_NEAR(reply.parameters(0).value(), 1.0, 1e-9);
    EXPECT_NEAR(reply.parameters(0).default_value(), 0.5, 1e-9);

    // No values: only the list.
    request.clear_values();
    request.set_group_id("g2");
    reply.Clear(); // a call gets an empty reply
    ASSERT_TRUE(service.SetChainParameters(nullptr, &request, &reply).ok());
    ASSERT_TRUE(reply.ok());
    EXPECT_EQ(reply.resolved(), 0);
    EXPECT_NEAR(reply.parameters(0).value(), 0.5, 1e-9);
    EXPECT_EQ(reply.parameters(0).label(), "strength") << "no label: the id";

    // A name that is no knob of that recipe, and a chain that is not one.
    (*request.mutable_values())["warmth"] = 0.5;
    reply.Clear();
    ASSERT_TRUE(service.SetChainParameters(nullptr, &request, &reply).ok());
    EXPECT_FALSE(reply.ok());
    EXPECT_NE(reply.error_message().find("warmth"), std::string::npos);
    request.set_chain_json("not json");
    reply.Clear();
    ASSERT_TRUE(service.SetChainParameters(nullptr, &request, &reply).ok());
    EXPECT_FALSE(reply.ok());
}

// CAP-1b: a condition that reads a knob is answered where the knob stands:
// when the recipe is applied, and again when the knob is moved.
TEST_F(RecipeStoreTest, AConditionOnAKnobFollowsTheKnob)
{
    auto &store = RecipeStore::instance();
    const std::string recipe_chain = R"([
      {"tool":"grain","params":{"version":1,"amount":0.3},
       "drivers":{"amount":{"param":"strength","points":[[0,0],[1,0.6]],
                  "declaration":{"label":"Strength","min":0,"max":1,"default":0.5}}}},
      {"tool":"vignette","params":{"version":1,"amount":0.3},"when":"params.strength >= 0.7"}
    ])";
    auto saved = store.save("Knob", "", recipe_chain, "", false);
    ASSERT_EQ(saved.outcome, RecipeStore::Outcome::Ok) << saved.error;

    // One that reads a parameter the recipe does not have is not saved.
    auto refused = store.save("Typo", "", R"([
      {"tool":"grain","params":{"version":1,"amount":0.3},"when":"params.strength >= 0.7"}])", "", false);
    EXPECT_EQ(refused.outcome, RecipeStore::Outcome::Invalid);
    EXPECT_NE(refused.error.find("strength"), std::string::npos) << refused.error;

    // Applied at the default the step is off; applied with the knob high it is on.
    ASSERT_EQ(store.apply(asset_, saved.recipe->id, RecipeStore::ApplyMode::Replace, 0).outcome, AdjustmentStore::Outcome::Ok);
    json chain = json::parse(AdjustmentStore::instance().documentJsonFor(asset_))["chain"];
    ASSERT_EQ(chain.size(), 2u);
    EXPECT_FALSE(chain[1].value("enabled", true));
    ASSERT_EQ(store.apply(asset_, saved.recipe->id, RecipeStore::ApplyMode::Replace, 0, {{"strength", 0.9}}).outcome,
              AdjustmentStore::Outcome::Ok);
    chain = json::parse(AdjustmentStore::instance().documentJsonFor(asset_))["chain"];
    EXPECT_TRUE(chain[1].value("enabled", true));
    EXPECT_EQ(chain[1]["when"], "params.strength >= 0.7");

    // The knob moved down on the photograph: the step goes off, and the reply says one changed.
    const std::string group = chain[0]["group"]["id"].get<std::string>();
    MediaDedup::Core::RecipesServiceImpl service;
    vurio::dedup::SetChainParametersRequest request;
    request.set_chain_json(chain.dump());
    request.set_group_id(group);
    (*request.mutable_values())["strength"] = 0.2;
    vurio::dedup::SetChainParametersResponse reply;
    ASSERT_TRUE(service.SetChainParameters(nullptr, &request, &reply).ok());
    ASSERT_TRUE(reply.ok()) << reply.error_message();
    EXPECT_EQ(reply.conditions_changed(), 1);
    EXPECT_EQ(reply.condition_errors_size(), 0);
    json moved = json::parse(reply.chain_json());
    EXPECT_FALSE(moved[1].value("enabled", true));
    // And up again.
    request.set_chain_json(moved.dump());
    (*request.mutable_values())["strength"] = 0.7;
    reply.Clear();
    ASSERT_TRUE(service.SetChainParameters(nullptr, &request, &reply).ok());
    EXPECT_EQ(reply.conditions_changed(), 1);
    EXPECT_TRUE(json::parse(reply.chain_json())[1].value("enabled", true));

    // The export lists what the file needs, and the file comes back in as it left.
    const json file = json::parse(store.exportJson({saved.recipe->id}));
    const auto needs = file["pipelines"][0]["requires"].get<std::vector<std::string>>();
    EXPECT_NE(std::find(needs.begin(), needs.end(), "spec.parameters.conditions"), needs.end());
    ASSERT_TRUE(store.remove(saved.recipe->id));
    auto imported = store.importJson(file.dump(), RecipeStore::ConflictPolicy::KeepBoth);
    ASSERT_TRUE(imported.ok) << imported.error;
    EXPECT_EQ(imported.imported, 1) << (imported.outcomes.empty() ? "" : imported.outcomes[0].message);

    // CheckCondition answers with the values the caller gives, and refuses a parameter not given.
    vurio::dedup::CheckConditionRequest check;
    check.set_expression("params.strength >= 0.7");
    vurio::dedup::CheckConditionResponse checked;
    ASSERT_TRUE(service.CheckCondition(nullptr, &check, &checked).ok());
    EXPECT_FALSE(checked.ok());
    EXPECT_NE(checked.error_message().find("strength"), std::string::npos);
    (*check.mutable_parameters())["strength"] = 0.9;
    checked.Clear();
    ASSERT_TRUE(service.CheckCondition(nullptr, &check, &checked).ok());
    EXPECT_TRUE(checked.ok()) << checked.error_message();
}

// CAP-1b: a recipe runs another by name. Applying it puts the other's
// steps in its place, its knobs where the call sets them.
TEST_F(RecipeStoreTest, ARecipeRunsAnotherRecipe)
{
    auto &store = RecipeStore::instance();
    auto base = store.save("Base", "", R"([
      {"tool":"crop","params":{"version":1,"left":0.1,"top":0.1,"width":0.8,"height":0.8}},
      {"tool":"grain","params":{"version":1,"amount":0.3},
       "drivers":{"amount":{"param":"strength","points":[[0,0],[1,0.6]],
                  "declaration":{"label":"Strength","min":0,"max":1,"default":0.5}}}},
      {"tool":"vignette","params":{"version":1,"amount":0.3},"when":"params.strength >= 0.7"},
      {"tool":"exposure","params":{"version":1,"ev":0.3},"when":"source.iso >= 1600"}
    ])", "", true);
    ASSERT_EQ(base.outcome, RecipeStore::Outcome::Ok) << base.error;

    const std::string caller_chain = R"([
      {"tool":"saturation","params":{"version":1,"amount":0.1}},
      {"tool":"recipe","params":{"version":1,"name":"Base","values":{"strength":0.9}},"when":"scene.brightness <= 1.0"},
      {"tool":"gamma","params":{"version":1,"gamma":1.1}}
    ])";
    auto caller = store.save("Caller", "", caller_chain, "", false);
    ASSERT_EQ(caller.outcome, RecipeStore::Outcome::Ok) << caller.error;
    const json stored = json::parse(caller.recipe->chain);
    EXPECT_EQ(stored[1]["tool"], "recipe") << "the recipe keeps the call";
    const auto needs = PipelineRequirements::of(stored);
    EXPECT_NE(std::find(needs.begin(), needs.end(), "tool.recipe@1"), needs.end());
    EXPECT_TRUE(PipelineRequirements::missing(needs).empty());
    EXPECT_FALSE(PipelineRequirements::missing({"tool.recipe@2"}).empty());

    ASSERT_EQ(store.apply(asset_, caller.recipe->id, RecipeStore::ApplyMode::Replace, 0).outcome, AdjustmentStore::Outcome::Ok);
    json chain = json::parse(AdjustmentStore::instance().documentJsonFor(asset_))["chain"];
    ASSERT_EQ(chain.size(), 5u) << chain.dump();
    EXPECT_EQ(chain[0]["tool"], "saturation");
    EXPECT_EQ(chain[1]["tool"], "grain") << "the called recipe's crop is left out";
    EXPECT_NEAR(chain[1]["params"]["amount"].get<double>(), 0.54, 1e-6) << "strength 0.9 of 0.6";
    EXPECT_FALSE(chain[1].contains("drivers")) << "the called recipe's knob ends at the call";
    EXPECT_EQ(chain[1]["when"], "scene.brightness <= 1.0") << "each step acts only where the call does";
    EXPECT_EQ(chain[2]["tool"], "vignette");
    EXPECT_TRUE(chain[2].value("enabled", true)) << "its condition on the knob was settled: 0.9 >= 0.7";
    EXPECT_EQ(chain[2]["when"], "scene.brightness <= 1.0");
    EXPECT_EQ(chain[3]["tool"], "exposure");
    EXPECT_EQ(chain[3]["when"], "(scene.brightness <= 1.0) && (source.iso >= 1600)");
    EXPECT_FALSE(chain[3].value("enabled", true)) << "the test photograph has no ISO";
    EXPECT_EQ(chain[4]["tool"], "gamma");
    const std::string group = chain[0]["group"]["id"].get<std::string>();
    std::set<std::string> ids;
    for (const auto &n : chain)
    {
        EXPECT_EQ(n["group"]["id"], group) << "one application, one group";
        EXPECT_EQ(n["group"]["name"], "Caller");
        ids.insert(n["id"].get<std::string>());
    }
    EXPECT_EQ(ids.size(), 5u);
    EXPECT_TRUE(Drivers::parameters(chain, &group).empty());

    // Without a value the knob stands at the called recipe's default, and its condition says no.
    json plain = json::parse(caller_chain);
    plain[1]["params"].erase("values");
    plain[1].erase("when");
    auto second = store.save("Caller at defaults", "", plain.dump(), "", false);
    ASSERT_EQ(second.outcome, RecipeStore::Outcome::Ok) << second.error;
    EXPECT_NE(second.recipe->content_hash, caller.recipe->content_hash);
    ASSERT_EQ(store.apply(asset_, second.recipe->id, RecipeStore::ApplyMode::Replace, 0).outcome, AdjustmentStore::Outcome::Ok);
    chain = json::parse(AdjustmentStore::instance().documentJsonFor(asset_))["chain"];
    EXPECT_NEAR(chain[1]["params"]["amount"].get<double>(), 0.3, 1e-6);
    EXPECT_FALSE(chain[2].value("enabled", true));
    EXPECT_FALSE(chain[2].contains("when"));
    EXPECT_FALSE(chain[1].contains("when"));

    // A call switched off: its steps go in switched off.
    plain[1]["enabled"] = false;
    auto off = store.save("Caller off", "", plain.dump(), "", false);
    ASSERT_EQ(off.outcome, RecipeStore::Outcome::Ok) << off.error;
    ASSERT_EQ(store.apply(asset_, off.recipe->id, RecipeStore::ApplyMode::Replace, 0).outcome, AdjustmentStore::Outcome::Ok);
    chain = json::parse(AdjustmentStore::instance().documentJsonFor(asset_))["chain"];
    EXPECT_FALSE(chain[1].value("enabled", true));
    EXPECT_TRUE(chain[0].value("enabled", true));

    // Refused when applied: a parameter the called recipe does not have, a recipe that is not there, a circle.
    const auto applyError = [&](const std::string &name, const std::string &chain_text) {
        auto saved = store.save(name, "", chain_text, "", false);
        EXPECT_EQ(saved.outcome, RecipeStore::Outcome::Ok) << saved.error;
        if (!saved.recipe)
            return std::string("not saved");
        auto applied = store.apply(asset_, saved.recipe->id, RecipeStore::ApplyMode::Replace, 0);
        EXPECT_EQ(applied.outcome, AdjustmentStore::Outcome::Invalid);
        return applied.error;
    };
    EXPECT_NE(applyError("Wrong knob", R"([{"tool":"recipe","params":{"version":1,"name":"Base","values":{"warmth":0.5}}}])").find("warmth"),
              std::string::npos);
    EXPECT_NE(applyError("Missing", R"([{"tool":"recipe","params":{"version":1,"name":"Nowhere"}}])").find("not in the library"),
              std::string::npos);
    ASSERT_EQ(store.save("Ping", "", R"([{"tool":"recipe","params":{"version":1,"name":"Pong"}}])", "", false).outcome,
              RecipeStore::Outcome::Ok);
    EXPECT_NE(applyError("Pong", R"([{"tool":"recipe","params":{"version":1,"name":"Ping"}}])").find("cannot run itself"),
              std::string::npos);

    // Refused when saved: a recipe that names itself, and a call that is not well formed.
    const auto refused = [&](const std::string &name, const std::string &chain_text) {
        auto r = store.save(name, "", chain_text, "", false);
        EXPECT_EQ(r.outcome, RecipeStore::Outcome::Invalid) << chain_text;
        return r.error;
    };
    EXPECT_NE(refused("Self", R"([{"tool":"recipe","params":{"version":1,"name":"Self"}}])").find("itself"), std::string::npos);
    refused("No name", R"([{"tool":"recipe","params":{"version":1}}])");
    refused("Newer", R"([{"tool":"recipe","params":{"version":2,"name":"Base"}}])");
    refused("Text value", R"([{"tool":"recipe","params":{"version":1,"name":"Base","values":{"strength":"high"}}}])");
    refused("Other key", R"([{"tool":"recipe","params":{"version":1,"name":"Base","mix":0.5}}])");
    refused("Blend", R"([{"tool":"recipe","blend":"screen","params":{"version":1,"name":"Base"}}])");

    // A file carries the call, lists what it needs, and comes back in as it left.
    const json file = json::parse(store.exportJson({caller.recipe->id}));
    const auto listed = file["pipelines"][0]["requires"].get<std::vector<std::string>>();
    EXPECT_NE(std::find(listed.begin(), listed.end(), "tool.recipe@1"), listed.end());
    const int64_t hash = caller.recipe->content_hash;
    ASSERT_TRUE(store.remove(caller.recipe->id));
    auto imported = store.importJson(file.dump(), RecipeStore::ConflictPolicy::KeepBoth);
    ASSERT_TRUE(imported.ok) << imported.error;
    ASSERT_EQ(imported.imported, 1) << (imported.outcomes.empty() ? "" : imported.outcomes[0].message);
    bool found = false;
    for (const auto &row : store.list())
        if (row.name == "Caller")
        {
            found = true;
            EXPECT_EQ(row.content_hash, hash);
        }
    EXPECT_TRUE(found);
}

// CAP-1b: the published example with a call, a choice and a condition on a
// knob imports, lists what it needs, and decides by the photograph.
TEST_F(RecipeStoreTest, TheChooseAndCallExampleImportsAndApplies)
{
    auto &store = RecipeStore::instance();
    const std::string path = std::string(VURIO_SPEC_DIR) + "/pipeline/v1/examples/choose_and_call.vurio-pipeline.json";
    std::ifstream in(path);
    ASSERT_TRUE(in.good()) << path;
    const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    const json file = json::parse(text);
    auto imported = store.importJson(text, RecipeStore::ConflictPolicy::KeepBoth);
    ASSERT_TRUE(imported.ok) << imported.error;
    ASSERT_EQ(imported.imported, 2) << (imported.outcomes.empty() ? "" : imported.outcomes[0].message);
    std::string finish_id;
    for (const auto &row : store.list())
    {
        for (const auto &pipeline : file["pipelines"])
            if (pipeline["name"] == row.name)
                EXPECT_EQ(json(PipelineRequirements::of(json::parse(row.chain))).dump(), pipeline["requires"].dump()) << row.name;
        if (row.name == "Finish by light")
            finish_id = row.id;
    }
    ASSERT_FALSE(finish_id.empty());

    const auto applied = [&](double look) {
        auto r = store.apply(asset_, finish_id, RecipeStore::ApplyMode::Replace, 0, {{"look", look}});
        EXPECT_EQ(r.outcome, AdjustmentStore::Outcome::Ok) << r.error;
        return json::parse(AdjustmentStore::instance().documentJsonFor(asset_))["chain"];
    };
    json chain = applied(0.9);
    // Soft base at strength 0.8: contrast 0.24 and its grain; then the fork; then the vignette.
    ASSERT_EQ(chain.size(), 4u) << chain.dump();
    EXPECT_NEAR(chain[0]["params"]["contrast"].get<double>(), 0.24, 1e-6);
    EXPECT_EQ(chain[1]["tool"], "grain");
    EXPECT_TRUE(chain[1].value("enabled", true));
    ASSERT_EQ(chain[2]["lanes"].size(), 3u);
    int on = 0;
    for (const auto &lane : chain[2]["lanes"])
        on += lane.value("enabled", true);
    EXPECT_EQ(on, 1) << "one branch is chosen";
    EXPECT_TRUE(chain[3].value("enabled", true)) << "look 0.9: the vignette";
    const std::string group = chain[0]["group"]["id"].get<std::string>();
    ASSERT_EQ(Drivers::parameters(chain, &group).size(), 1u) << "the caller's knob alone";

    chain = applied(0.2);
    EXPECT_FALSE(chain[3].value("enabled", true));
}

// CAP-1b: the packaged recipes have knobs, and at their defaults each gives
// exactly the values the recipe shipped with before it had any (the files
// keep those values in `params` and `merge`).
TEST_F(RecipeStoreTest, ThePackagedRecipesHaveKnobsWhoseDefaultsGiveTheShippedValues)
{
    using namespace MediaDedup::Adjustments;
    std::map<std::string, std::vector<std::string>> expected = {
        {"Mono, red filter", {"strength", "tone"}},
        {"Soft contrast", {"contrast", "colour"}},
        {"Warm vignette", {"warmth", "vignette"}},
        {"Cine Tungsten 800", {"halation", "tint", "grain", "vignette"}},
    };
    int seen = 0;
    for (const auto &file : fs::directory_iterator(VURIO_RECIPE_ASSETS_DIR))
    {
        if (file.path().extension() != ".json")
            continue;
        std::ifstream in(file.path());
        const json parsed = json::parse(in);
        std::vector<RecipeStore::FileEntry> entries;
        std::string error;
        ASSERT_TRUE(RecipeStore::fileEntries(parsed, entries, error)) << error;
        for (const auto &entry : entries)
        {
            ASSERT_TRUE(entry.error.empty()) << entry.name << ": " << entry.error;
            ASSERT_TRUE(expected.count(entry.name)) << entry.name;
            ++seen;
            std::vector<std::string> ids;
            for (const auto &p : Drivers::parameters(entry.chain))
                ids.push_back(p["id"].get<std::string>());
            std::sort(ids.begin(), ids.end());
            std::vector<std::string> want = expected[entry.name];
            std::sort(want.begin(), want.end());
            EXPECT_EQ(ids, want) << entry.name;
            ASSERT_TRUE(Drivers::validateParameters(entry.chain, error)) << entry.name << ": " << error;

            // Every knob at its default: nothing a knob drives moves.
            std::map<std::string, double> defaults;
            for (const auto &p : Drivers::parameters(entry.chain))
                defaults[p["id"].get<std::string>()] = p["default"].get<double>();
            json moved = entry.chain;
            int changed = 0;
            ASSERT_TRUE(Drivers::setParameters(moved, defaults, ToolRegistry::instance(), nullptr, error, &changed)) << error;
            EXPECT_GT(changed, 0);
            const auto same = [&](const json &before, const json &after, const std::string &where) {
                if (!before.contains("drivers"))
                    return;
                for (const auto &[target, driver] : before["drivers"].items())
                {
                    if (!driver.contains("param"))
                        continue;
                    double was = 1.0, now = 1.0; // a strength left out is 1
                    if (target == "strength")
                    {
                        const bool lane = before.contains("steps");
                        const json &b = lane ? before.value("merge", json::object()) : before;
                        const json &a = lane ? after.value("merge", json::object()) : after;
                        was = b.value("strength", 1.0);
                        now = a.value("strength", 1.0);
                    }
                    else
                    {
                        ASSERT_TRUE(before["params"].contains(target)) << where << ": the file does not say what " << target << " shipped as";
                        was = before["params"][target].get<double>();
                        now = after["params"][target].get<double>();
                    }
                    EXPECT_NEAR(now, was, 1e-6) << entry.name << " " << where << " " << target;
                }
            };
            for (size_t i = 0; i < entry.chain.size(); ++i)
            {
                same(entry.chain[i], moved[i], entry.chain[i].value("tool", std::string("?")));
                if (!entry.chain[i].contains("lanes"))
                    continue;
                for (size_t l = 0; l < entry.chain[i]["lanes"].size(); ++l)
                {
                    const json &lane = entry.chain[i]["lanes"][l];
                    same(lane, moved[i]["lanes"][l], "branch " + lane.value("name", std::string("?")));
                    for (size_t st = 0; st < lane["steps"].size(); ++st)
                        same(lane["steps"][st], moved[i]["lanes"][l]["steps"][st], "branch step");
                }
            }
        }
    }
    EXPECT_EQ(seen, 4);
}

// CAP-1b on real photographs, the packaged recipes: each knob at each end
// must change the render. Same folders as the live test above.
TEST_F(RecipeStoreTest, LiveEveryKnobOfEveryPackagedRecipeChangesTheRender)
{
    using namespace MediaDedup::Adjustments;
    const char *photos_env = std::getenv("VURIO_PARAM_PHOTOS");
    const char *out_env = std::getenv("VURIO_PARAM_OUT");
    if (!photos_env || !out_env)
        GTEST_SKIP() << "set VURIO_PARAM_PHOTOS to a folder of COPIES of photographs and VURIO_PARAM_OUT to a folder";
    std::vector<fs::path> photos;
    for (const auto &entry : fs::directory_iterator(photos_env))
        if (entry.is_regular_file() && entry.path().extension() == ".jpg")
            photos.push_back(entry.path());
    std::sort(photos.begin(), photos.end());
    if (photos.size() > 2)
        photos = {photos.front(), photos.back()};
    ASSERT_FALSE(photos.empty());

    FilesService files(*db_, nullptr);
    ASSERT_TRUE(files.registerMediaLocation(photos_env));
    const std::string key = FilesService::makeMediaLocationKey(photos_env);
    SignalService::instance().configure(
        [](const std::string &path, int max_side, Size &base_full) {
            cv::Mat full = ChainEngine::decodeBgr8(path, 0);
            base_full = Size{static_cast<double>(full.cols), static_cast<double>(full.rows)};
            return ChainEngine::decodeBgr8(path, max_side);
        },
        [](const std::string &) { return SceneSignals::Exposure{}; });
    Exporter::instance().configure(
        Exporter::Defaults{"jpeg", 92}, [](const std::string &path) { return ChainEngine::decodeBgr8(path, 0); },
        [](const std::string &, bool, const std::string &) {});
    auto &store = RecipeStore::instance();
    ASSERT_EQ(store.seedBuiltins(), 4);

    std::cout << std::fixed << std::setprecision(2);
    for (const auto &photo : photos)
    {
        ScannedFileRow row;
        row.file_path = photo.string();
        row.relative_path = photo.filename().string();
        row.file_name = photo.filename().string();
        row.file_metadata = R"({"sizeBytes":1,"createdAt":1,"modifiedAt":1})";
        row.location_key = key;
        row.processed = 2;
        ASSERT_TRUE(ScannedFilesOps::upsert(*db_, row));
        const auto render = [&](const RecipeRow &recipe, const std::map<std::string, double> &values, const std::string &name) {
            cv::Mat out;
            auto applied = store.apply(photo.string(), recipe.id, RecipeStore::ApplyMode::Replace, 0, values);
            EXPECT_EQ(applied.outcome, AdjustmentStore::Outcome::Ok) << applied.error;
            AdjustmentDocument doc;
            std::string error;
            if (!AdjustmentDocument::parse(AdjustmentStore::instance().documentJsonFor(photo.string()), doc, error))
                return out;
            RenderPlan plan;
            if (!doc.compile(ToolRegistry::instance(), plan, error))
                return out;
            ExportRequest request;
            request.file_path = photo.string();
            request.folder = out_env;
            request.format = "jpeg";
            request.max_side = 1200;
            request.name_suffix = name;
            request.overwrite = true;
            const ExportResult result = Exporter::instance().run(request, plan);
            EXPECT_EQ(result.outcome, ExportResult::Outcome::Ok) << result.error;
            return cv::imread(result.written_path, cv::IMREAD_COLOR);
        };
        for (const RecipeRow &recipe : store.list())
        {
            std::string tag = recipe.name;
            for (char &c : tag)
                if (!std::isalnum(static_cast<unsigned char>(c)))
                    c = '_';
            const cv::Mat base = render(recipe, {}, tag + "-default");
            ASSERT_FALSE(base.empty()) << recipe.name;
            for (const auto &p : Drivers::parameters(json::parse(recipe.chain)))
            {
                const std::string id = p["id"].get<std::string>();
                for (const char *end : {"min", "max"})
                {
                    const double v = p[end].get<double>();
                    if (std::abs(v - p["default"].get<double>()) < 1e-9)
                        continue; // the default is this end
                    const cv::Mat moved = render(recipe, {{id, v}}, tag + "-" + id + "-" + end);
                    ASSERT_EQ(moved.size(), base.size());
                    cv::Mat diff;
                    cv::absdiff(base, moved, diff);
                    const cv::Scalar m = cv::mean(diff);
                    const double change = (m[0] + m[1] + m[2]) / 3.0;
                    std::cout << "KNOB " << photo.filename().string() << " | " << recipe.name << " | " << id << " " << end
                              << " | mean change " << change << " of 255\n";
                    EXPECT_GT(change, 0.3) << recipe.name << " " << id << " " << end << " on " << photo.filename().string();
                }
            }
        }
    }
    Exporter::instance().reset();
    SignalService::instance().reset();
}

// ---- CATCHUP-7: the LUT library, and the tables a pipeline file carries ----

#include "adjustments/lut3d.hpp"

namespace
{
    using MediaDedup::Adjustments::Lut3D;
    using MediaDedup::Adjustments::LutInfo;
    using MediaDedup::Adjustments::LutLibrary;
    using MediaDedup::Adjustments::LutStore;

    // The LUT store on the test's database for one test.
    struct Luts
    {
        explicit Luts(std::shared_ptr<DatabaseManager> db) { LutStore::instance().initialize(std::move(db)); }
        ~Luts() { LutStore::instance().reset(); }
    };

    // A warm fade as `.cube` text: a 3-point table.
    std::string warmCube(const char *title = "Warm fade", double lift = 0.06)
    {
        std::string text = std::string("TITLE \"") + title + "\"\nLUT_3D_SIZE 3\n";
        char line[64];
        for (int b = 0; b < 3; ++b)
            for (int g = 0; g < 3; ++g)
                for (int r = 0; r < 3; ++r)
                {
                    std::snprintf(line, sizeof(line), "%.4f %.4f %.4f\n", lift + 0.94 * (r / 2.0), lift / 2 + 0.9 * (g / 2.0),
                                  0.85 * (b / 2.0));
                    text += line;
                }
        return text;
    }

    std::string lutChain(const std::string &id)
    {
        return json::array({{{"tool", "lut"}, {"params", {{"version", 1}, {"lut", id}}}},
                            {{"tool", "exposure"}, {"params", {{"version", 1}, {"ev", 0.2}}}}})
            .dump();
    }
}

TEST_F(RecipeStoreTest, TheLutLibraryKeepsATableOnceUnderItsId)
{
    Luts luts(db_);
    auto &store = LutStore::instance();
    EXPECT_TRUE(store.list().empty());

    LutInfo warm;
    std::string error;
    ASSERT_EQ(store.addCube(warmCube(), "", warm, error), LutStore::Outcome::Ok) << error;
    EXPECT_EQ(warm.id.size(), 64u);
    EXPECT_EQ(warm.name, "Warm fade") << "the file's TITLE when no name is given";
    EXPECT_EQ(warm.size, 3);
    EXPECT_GT(warm.created_at, 1700000000);

    // The same numbers again, under another name and title: the table
    // that is there, as it is.
    LutInfo again;
    ASSERT_EQ(store.addCube(warmCube("Another title"), "Renamed", again, error), LutStore::Outcome::Ok) << error;
    EXPECT_EQ(again.id, warm.id);
    EXPECT_EQ(again.name, "Warm fade");
    EXPECT_EQ(store.list().size(), 1u);

    // Other numbers are another table; the list is by name.
    LutInfo cool;
    ASSERT_EQ(store.addCube(warmCube("x", 0.02), "A cooler one", cool, error), LutStore::Outcome::Ok) << error;
    EXPECT_NE(cool.id, warm.id);
    ASSERT_EQ(store.list().size(), 2u);
    EXPECT_EQ(store.list()[0].name, "A cooler one");
    LutInfo untitled;
    ASSERT_EQ(store.addCube(Lut3D::identity(2).toCube(), "", untitled, error), LutStore::Outcome::Ok) << error;
    EXPECT_EQ(untitled.name, "LUT " + untitled.id.substr(0, 8));

    // What is not a table is refused with the reader's reason.
    LutInfo none;
    EXPECT_EQ(store.addCube("LUT_1D_SIZE 4\n", "", none, error), LutStore::Outcome::Invalid);
    EXPECT_NE(error.find("1D table"), std::string::npos) << error;
    EXPECT_EQ(store.list().size(), 3u);

    // Read back from the database, entry for entry: the library forgets
    // what it holds and asks the store.
    std::string ignored;
    const auto original = Lut3D::parseCube(warmCube(), ignored);
    LutLibrary::instance().forget(warm.id);
    const auto loaded = LutLibrary::instance().find(warm.id);
    ASSERT_NE(loaded, nullptr);
    EXPECT_EQ(loaded->table, original->table);
    EXPECT_EQ(loaded->id(), warm.id);
    // A domain survives the database.
    Lut3D narrow = Lut3D::identity(2);
    narrow.domain_min[1] = 0.125f;
    narrow.domain_max[2] = 0.875f;
    LutInfo narrow_info;
    ASSERT_EQ(store.add(std::make_shared<Lut3D>(narrow), "Narrow", narrow_info, error), LutStore::Outcome::Ok) << error;
    LutLibrary::instance().forget(narrow_info.id);
    const auto narrow_back = store.load(narrow_info.id);
    ASSERT_NE(narrow_back, nullptr);
    EXPECT_FLOAT_EQ(narrow_back->domain_min[1], 0.125f);
    EXPECT_FLOAT_EQ(narrow_back->domain_max[2], 0.875f);
    EXPECT_EQ(narrow_back->id(), narrow_info.id);

    // Removed: gone from the list and from the library.
    EXPECT_EQ(store.remove(warm.id), LutStore::Outcome::Ok);
    EXPECT_EQ(store.remove(warm.id), LutStore::Outcome::NotFound);
    EXPECT_EQ(LutLibrary::instance().find(warm.id), nullptr);
    EXPECT_EQ(store.list().size(), 3u);
    LutInfo gone;
    EXPECT_FALSE(store.info(warm.id, gone));
}

TEST_F(RecipeStoreTest, APipelineFileCarriesTheTablesItsRecipesUse)
{
    Luts luts(db_);
    auto &store = RecipeStore::instance();
    LutInfo warm;
    std::string error;
    ASSERT_EQ(LutStore::instance().addCube(warmCube(), "Warm fade", warm, error), LutStore::Outcome::Ok) << error;
    ASSERT_EQ(store.save("Faded", "", lutChain(warm.id), "", false).outcome, RecipeStore::Outcome::Ok);
    ASSERT_EQ(store.save("Mono", "", kMono, "", false).outcome, RecipeStore::Outcome::Ok);

    // Export: the table goes with the recipe that names it, once, as
    // `.cube` text, and the recipe says it needs the tool.
    const json file = json::parse(store.exportJson({}));
    ASSERT_TRUE(file.contains("luts"));
    ASSERT_EQ(file["luts"].size(), 1u);
    ASSERT_TRUE(file["luts"].contains(warm.id));
    EXPECT_EQ(file["luts"][warm.id]["name"], "Warm fade");
    std::string ignored;
    const auto carried = Lut3D::parseCube(file["luts"][warm.id]["cube"].get<std::string>(), ignored);
    ASSERT_NE(carried, nullptr) << ignored;
    EXPECT_EQ(carried->id(), warm.id);
    const json &faded = file["pipelines"][0];
    ASSERT_EQ(faded["name"], "Faded");
    EXPECT_EQ(faded["nodes"][0]["params"]["lut"], warm.id);
    bool needs = false;
    for (const auto &r : faded["requires"])
        needs = needs || r == "tool.lut@1";
    EXPECT_TRUE(needs);
    // A file of recipes without LUT steps has no tables.
    const std::string mono_id = store.list()[1].id;
    EXPECT_FALSE(json::parse(store.exportJson({mono_id})).contains("luts"));

    // Into a library that has neither: the table arrives with the recipe.
    for (const auto &row : store.list())
        store.remove(row.id);
    ASSERT_EQ(LutStore::instance().remove(warm.id), LutStore::Outcome::Ok);
    auto imported = store.importJson(file.dump(), RecipeStore::ConflictPolicy::KeepBoth);
    ASSERT_TRUE(imported.ok) << imported.error;
    EXPECT_EQ(imported.imported, 2);
    ASSERT_EQ(LutStore::instance().list().size(), 1u);
    EXPECT_EQ(LutStore::instance().list()[0].id, warm.id);
    EXPECT_EQ(LutStore::instance().list()[0].name, "Warm fade");
    EXPECT_NE(LutLibrary::instance().find(warm.id), nullptr);

    // A hand-written file may key its table as it likes: the step is
    // given the id the table is kept under.
    json by_hand = {{"format", "vurio-pipeline"}, {"version", 1}};
    by_hand["luts"] = {{"cool", {{"name", "Cool fade"}, {"cube", warmCube("c", 0.02)}}}};
    by_hand["pipelines"] = json::array(
        {{{"name", "Cooled"},
          {"nodes", json::array({{{"id", "look"}, {"tool", "lut"}, {"params", {{"version", 1}, {"lut", "cool"}}}}})},
          {"edges", json::array({{{"from", "in"}, {"to", "look"}}, {{"from", "look"}, {"to", "out"}}})}}});
    auto hand = store.importJson(by_hand.dump(), RecipeStore::ConflictPolicy::KeepBoth);
    ASSERT_TRUE(hand.ok) << hand.error;
    ASSERT_EQ(hand.outcomes.size(), 1u);
    EXPECT_EQ(hand.outcomes[0].outcome, "imported") << hand.outcomes[0].message;
    const auto cooled = store.list()[0];
    ASSERT_EQ(cooled.name, "Cooled");
    const std::string cool_id = json::parse(cooled.chain)[0]["params"]["lut"].get<std::string>();
    EXPECT_EQ(cool_id.size(), 64u);
    EXPECT_EQ(cool_id, Lut3D::parseCube(warmCube("c", 0.02), ignored)->id());
    LutInfo cool;
    ASSERT_TRUE(LutStore::instance().info(cool_id, cool));
    EXPECT_EQ(cool.name, "Cool fade");

    // Refused, with the reason: a table the file names and does not
    // carry, and one it carries that cannot be read. The other recipes of
    // the file still import.
    json missing = by_hand;
    missing["luts"] = json::object();
    missing["pipelines"][0]["name"] = "No table";
    missing["pipelines"].push_back(json::parse(R"({"name":"Fine","nodes":[{"id":"g","tool":"gamma","params":{"version":1,"gamma":1.3}}],
                                                   "edges":[{"from":"in","to":"g"},{"from":"g","to":"out"}]})"));
    auto refused = store.importJson(missing.dump(), RecipeStore::ConflictPolicy::KeepBoth);
    ASSERT_TRUE(refused.ok);
    ASSERT_EQ(refused.outcomes.size(), 2u);
    EXPECT_EQ(refused.outcomes[0].outcome, "error");
    EXPECT_NE(refused.outcomes[0].message.find("a LUT that is not in the file"), std::string::npos) << refused.outcomes[0].message;
    EXPECT_EQ(refused.outcomes[1].outcome, "imported");
    json broken = by_hand;
    broken["luts"]["cool"]["cube"] = "LUT_3D_SIZE 3\n0 0 0\n";
    broken["pipelines"][0]["name"] = "Broken table";
    auto unread = store.importJson(broken.dump(), RecipeStore::ConflictPolicy::KeepBoth);
    ASSERT_EQ(unread.outcomes.size(), 1u);
    EXPECT_EQ(unread.outcomes[0].outcome, "error");
    EXPECT_NE(unread.outcomes[0].message.find("'Cool fade' cannot be read"), std::string::npos) << unread.outcomes[0].message;
    EXPECT_NE(unread.outcomes[0].message.find("1 entries"), std::string::npos) << unread.outcomes[0].message;
    // A step that names a table already in the library needs nothing from the file.
    json known = missing;
    known["pipelines"] = json::array({missing["pipelines"][0]});
    known["pipelines"][0]["name"] = "Known table";
    known["pipelines"][0]["nodes"][0]["params"]["lut"] = warm.id;
    auto found = store.importJson(known.dump(), RecipeStore::ConflictPolicy::KeepBoth);
    ASSERT_EQ(found.outcomes.size(), 1u);
    EXPECT_EQ(found.outcomes[0].outcome, "imported") << found.outcomes[0].message;
}

// ---------------------------------------------------------------------------
// AUTO-2: where Auto's steps go in a photograph's chain.
// ---------------------------------------------------------------------------
namespace
{
    // A dark, flat picture: Auto has Levels to do on it.
    cv::Mat dullPicture()
    {
        cv::Mat img(240, 320, CV_8UC3);
        for (int y = 0; y < img.rows; ++y)
            for (int x = 0; x < img.cols; ++x)
            {
                const uchar v = static_cast<uchar>(25 + 55 * (x / 20) / 15 + ((x * 7 + y * 13) % 5));
                img.at<cv::Vec3b>(y, x) = {v, v, v};
            }
        return img;
    }
    std::vector<std::string> toolsOf(const json &chain)
    {
        std::vector<std::string> out;
        for (const auto &n : chain)
            out.push_back(Adjustments::AutoEnhance::isAutoNode(n) ? "auto:" + n.value("tool", "") : n.value("tool", ""));
        return out;
    }
    struct AutoLoader
    {
        AutoLoader()
        {
            Adjustments::AutoEnhance::configure([](const std::string &, int, Adjustments::Size &full) {
                full = {1000, 800};
                return dullPicture();
            });
        }
        ~AutoLoader() { Adjustments::AutoEnhance::configure(nullptr); }
    };
}

TEST_F(RecipeStoreTest, AutoGoesUnderTheLookAndBehindTheGeometry)
{
    AutoLoader loader;
    // A photograph with a crop and a look on it.
    json doc = {{"format", "vurio-adjustments"},
                {"version", 2},
                {"chain", json::array({{{"id", "c1"}, {"tool", "crop"}, {"params", {{"left", 0.1}, {"top", 0.1}, {"width", 0.8}, {"height", 0.8}}}},
                                       {{"id", "s1"}, {"tool", "saturation"}, {"params", {{"amount", -1.0}}}},
                                       {{"id", "v1"}, {"tool", "vignette"}, {"params", {{"amount", -0.3}}}}})}};
    ASSERT_EQ(AdjustmentStore::instance().setDocument(asset_, doc.dump(), "look").outcome, AdjustmentStore::Outcome::Ok);

    auto first = Adjustments::AutoEnhance::apply(asset_);
    ASSERT_EQ(first.outcome, AdjustmentStore::Outcome::Ok) << first.error;
    json chain = json::parse(first.document_json)["chain"];
    std::vector<std::string> tools = toolsOf(chain);
    ASSERT_GE(tools.size(), 4u);
    EXPECT_EQ(tools.front(), "crop");
    EXPECT_EQ(tools[1].rfind("auto:", 0), 0u) << tools[1];
    EXPECT_EQ(tools[tools.size() - 2], "saturation");
    EXPECT_EQ(tools.back(), "vignette");
    // Its first step carries what Auto saw, and the group one parameter.
    EXPECT_TRUE(chain[1].contains("saw"));
    EXPECT_EQ(chain[1]["group"].value("name", ""), "Auto");
    bool has_parameter = false;
    for (const auto &n : chain)
        if (Adjustments::AutoEnhance::isAutoNode(n) && n.contains("drivers"))
            for (const auto &[param, driver] : n["drivers"].items())
                has_parameter = has_parameter || driver.value("param", "") == "auto";
    EXPECT_TRUE(has_parameter);

    // A second Auto replaces the first: one group, in the same place.
    auto second = Adjustments::AutoEnhance::apply(asset_);
    ASSERT_EQ(second.outcome, AdjustmentStore::Outcome::Ok) << second.error;
    EXPECT_EQ(toolsOf(json::parse(second.document_json)["chain"]), tools);

    // The chain, with Auto's notes in it, saves as a recipe.
    auto saved = RecipeStore::instance().save("With Auto", "", "", asset_, false);
    EXPECT_EQ(saved.outcome, RecipeStore::Outcome::Ok) << saved.error;
}

TEST_F(RecipeStoreTest, ASecondAutoTakesBackItsOwnGeometryAndLeavesAChangedOne)
{
    AutoLoader loader;
    const json lens_params = {{"profile", "Test lens"}, {"distortion", 0.08}, {"vignetting", 0.3}};
    const json params = lens_params;
    // As Auto left it: the mark holds the params it wrote.
    json lens = {{"id", "l1"}, {"tool", "lens"}, {"params", params}, {"note", "Lens: Test lens"}, {"auto", {{"params", params}}}};
    json doc = {{"format", "vurio-adjustments"}, {"version", 2}, {"chain", json::array({lens})}};
    ASSERT_EQ(AdjustmentStore::instance().setDocument(asset_, doc.dump(), "auto").outcome, AdjustmentStore::Outcome::Ok);
    auto again = Adjustments::AutoEnhance::apply(asset_);
    ASSERT_EQ(again.outcome, AdjustmentStore::Outcome::Ok) << again.error;
    // (No lens is known for this file, so the step is not written again.)
    for (const auto &n : json::parse(again.document_json)["chain"])
        EXPECT_NE(n.value("tool", ""), "lens");

    // Changed by the user since, it is the user's and stays.
    json changed = lens;
    changed["params"]["vignetting"] = params.value("vignetting", 0.0) * 0.5;
    doc["chain"] = json::array({changed});
    ASSERT_EQ(AdjustmentStore::instance().setDocument(asset_, doc.dump(), "edit").outcome, AdjustmentStore::Outcome::Ok);
    auto kept = Adjustments::AutoEnhance::apply(asset_);
    ASSERT_EQ(kept.outcome, AdjustmentStore::Outcome::Ok) << kept.error;
    const json chain = json::parse(kept.document_json)["chain"];
    ASSERT_FALSE(chain.empty());
    EXPECT_EQ(chain[0].value("tool", ""), "lens");
    EXPECT_NEAR(chain[0]["params"].value("vignetting", 0.0), params.value("vignetting", 0.0) * 0.5, 1e-6);
}
