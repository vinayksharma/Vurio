#include "adjustments/recipe_store.hpp"
#include "adjustments/recipe_calls.hpp"
#include "adjustments/lut3d.hpp"
#include "adjustments/drivers.hpp"
#include "adjustments/condition.hpp"
#include "adjustments/conditions.hpp"
#include "adjustments/pipeline_graph.hpp"
#include "adjustments/pipeline_requirements.hpp"
#include "database/user_settings_ops.hpp"
#include "adjustments/adjustment_document.hpp"
#include "adjustments/tool_registry.hpp"
#include "adjustments/masks.hpp"
#include "config/unified_observable_config.hpp"
#include "database/database_manager.hpp"
#include "database/scanned_files_ops.hpp"
#include <Poco/Logger.h>
#include <Poco/UUIDGenerator.h>
#include <chrono>
#include <set>
#include <vector>

namespace MediaDedup::Adjustments
{
    namespace
    {
        Poco::Logger &log() { return Poco::Logger::get("RecipeStore"); }

        bool isGeometry(const nlohmann::json &node)
        {
            std::string tool = node.value("tool", std::string());
            const AdjustmentTool *t = ToolRegistry::instance().find(tool);
            return t && t->category() == ToolCategory::Geometry;
        }

        // Wrap a chain in a format-2 document so the document parser checks
        // node shape and assigns ids.
        bool documentFor(const nlohmann::json &chain, AdjustmentDocument &doc, std::string &error)
        {
            nlohmann::json j;
            j["format"] = AdjustmentDocument::kFormat;
            j["version"] = AdjustmentDocument::kVersion;
            j["chain"] = chain;
            return AdjustmentDocument::parse(j.dump(), doc, error);
        }

        // The starter recipes live in assets/recipes/*.json, one Vurio
        // recipes file each (the format exportJson writes), and are embedded
        // at build time by cmake/embed_recipes.cmake. Offered in file-name
        // order.
        struct EmbeddedFile
        {
            const char *file_name;
            const char *text;
        };
        const EmbeddedFile kBuiltinRecipeFiles[] = {
#include "builtin_recipes.inc"
        };

        struct Starter
        {
            std::string name;
            std::string description;
            std::string chain;
        };

        // Starters that shipped under another name. A library that was
        // offered the old name is not offered the new one as well: its row,
        // if still as shipped, is renamed in place.
        struct RenamedStarter
        {
            const char *from;
            const char *to;
        };
        const RenamedStarter kRenamedStarters[] = {
            {"CineStill 800T", "Cine Tungsten 800"},
        };

        const std::vector<Starter> &builtinStarters()
        {
            static const std::vector<Starter> starters = [] {
                std::vector<Starter> out;
                for (const EmbeddedFile &f : kBuiltinRecipeFiles)
                {
                    nlohmann::json file = nlohmann::json::parse(f.text, nullptr, false);
                    std::vector<RecipeStore::FileEntry> entries;
                    std::string error;
                    if (!RecipeStore::fileEntries(file, entries, error))
                    {
                        log().error("Starter recipes file '%s': %s", std::string(f.file_name), error);
                        continue;
                    }
                    for (const auto &entry : entries)
                    {
                        if (!entry.error.empty())
                        {
                            log().error("Starter recipes file '%s', recipe '%s': %s", std::string(f.file_name),
                                        entry.name, entry.error);
                            continue;
                        }
                        out.push_back({entry.name, entry.description, entry.chain.dump()});
                    }
                }
                return out;
            }();
            return starters;
        }

        // A name held by an archived recipe is still taken; say where it is.
        std::string nameTaken(const std::string &name, const RecipeRow &holder)
        {
            return holder.archived ? "an archived recipe is named '" + name + "'; restore it or pick another name"
                                   : "a recipe named '" + name + "' already exists";
        }

        std::string trimmed(const std::string &s)
        {
            size_t a = s.find_first_not_of(" \t\r\n");
            size_t b = s.find_last_not_of(" \t\r\n");
            return a == std::string::npos ? std::string() : s.substr(a, b - a + 1);
        }
    }

    RecipeStore &RecipeStore::instance()
    {
        static RecipeStore store;
        return store;
    }

    void RecipeStore::initialize(std::shared_ptr<DatabaseManager> db, std::shared_ptr<UnifiedObservableConfigManager> config)
    {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            db_ = std::move(db);
            config_ = std::move(config);
        }
        if (db_)
            RecipesOps::ensureTable(*db_);
    }

    void RecipeStore::reset()
    {
        std::lock_guard<std::mutex> lock(mutex_);
        db_.reset();
        config_.reset();
    }

    bool RecipeStore::isInitialized() const
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return db_ != nullptr;
    }

    std::shared_ptr<DatabaseManager> RecipeStore::db() const
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return db_;
    }

    std::string RecipeStore::newId()
    {
        return Poco::UUIDGenerator::defaultGenerator().createRandom().toString();
    }

    int64_t RecipeStore::nowSeconds()
    {
        return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    }

    std::vector<RecipeRow> RecipeStore::list() const
    {
        auto d = db();
        return d ? RecipesOps::listAll(*d) : std::vector<RecipeRow>{};
    }

    std::optional<RecipeRow> RecipeStore::get(const std::string &id) const
    {
        auto d = db();
        return d ? RecipesOps::get(*d, id) : std::nullopt;
    }

    bool RecipeStore::parseChain(const std::string &text, nlohmann::json &chain, std::string &error)
    {
        nlohmann::json j;
        try
        {
            j = nlohmann::json::parse(text);
        }
        catch (const std::exception &e)
        {
            error = std::string("chain is not valid JSON: ") + e.what();
            return false;
        }
        if (j.is_array())
        {
            chain = j;
            AdjustmentDocument::upgradeChain(chain); // a recipe saved by an older tool version
            return true;
        }
        if (j.is_object())
        {
            if (j.contains("chain") && j["chain"].is_array())
            {
                int version = j.value("version", 2);
                if (version > AdjustmentDocument::kVersion)
                {
                    error = "document version " + std::to_string(version) + " is newer than supported";
                    return false;
                }
                chain = j["chain"];
                AdjustmentDocument::upgradeChain(chain);
                return true;
            }
            if (j.contains("tools") && j["tools"].is_object())
            {
                AdjustmentDocument doc;
                if (!AdjustmentDocument::parse(text, doc, error))
                    return false;
                chain = doc.chain;
                return true;
            }
        }
        error = "chain must be a JSON array of nodes or an adjustment document";
        return false;
    }

    int64_t RecipeStore::contentHash(const nlohmann::json &chain)
    {
        // LOOK-5: what a recipe follows is part of what it is. A chain
        // without drivers hashes as it always did.
        // SPEC-1: so is when it acts. A chain without conditions likewise.
        // CAP-1b: so is which recipes it runs. A chain without calls likewise.
        return static_cast<int64_t>(AdjustmentDocument::fnv1a32(AdjustmentDocument::canonicalOf(chain) +
                                                                Drivers::canonical(chain) + Conditions::canonical(chain) +
                                                                RecipeCalls::canonical(chain)));
    }

    nlohmann::json RecipeStore::prepared(const nlohmann::json &chain, bool include_geometry)
    {
        nlohmann::json out = nlohmann::json::array();
        if (!chain.is_array())
            return out;
        std::set<std::string> ids;
        for (const auto &node : chain)
        {
            if (!node.is_object())
                continue;
            if (!include_geometry && isGeometry(node))
                continue;
            nlohmann::json n = node;
            std::string id;
            do
                id = AdjustmentDocument::newNodeId();
            while (!ids.insert(id).second);
            n["id"] = id;
            // Which recipe a node came from belongs to one application of
            // it on one photo, never to the recipe itself.
            n.erase(kGroupKey);
            out.push_back(n);
        }
        // CAP-1b: nor does where a knob stood on that photo; it becomes
        // the parameter's default.
        Drivers::valuesToDefaults(out);
        return out;
    }

    RecipeStore::Validation RecipeStore::validate(const std::string &chain_text, const std::string &file_path) const
    {
        Validation v;
        nlohmann::json chain;
        if (!parseChain(chain_text, chain, v.error))
            return v;
        AdjustmentDocument doc;
        if (!documentFor(chain, doc, v.error))
            return v;
        RenderPlan plan;
        if (!doc.compile(ToolRegistry::instance(), plan, v.error))
            return v;
        Size base{0, 0};
        if (!file_path.empty())
        {
            if (auto d = db())
            {
                auto row = ScannedFilesOps::getByPath(*d, file_path);
                if (row && row->exif_resolution)
                {
                    auto dims = displayDimensionsFromExifResolution(*row->exif_resolution);
                    base = {static_cast<double>(dims.width), static_cast<double>(dims.height)};
                }
            }
        }
        if (!plan.validate(base, v.error))
            return v;
        v.ok = true;
        v.node_count = static_cast<int>(doc.chain.size());
        return v;
    }

    RecipeRow RecipeStore::rowFor(const std::string &id, const std::string &name, const std::string &description,
                                  const nlohmann::json &chain, bool includes_geometry, const std::string &source) const
    {
        RecipeRow row;
        row.id = id;
        row.name = name;
        row.description = description;
        row.chain = chain.dump();
        row.content_hash = contentHash(chain);
        row.includes_geometry = includes_geometry;
        row.source = source;
        row.created_at = nowSeconds();
        row.updated_at = row.created_at;
        return row;
    }

    RecipeStore::Result RecipeStore::save(const std::string &name_in, const std::string &description,
                                          const std::string &chain_text, const std::string &from_file_path,
                                          bool include_geometry, const std::string &source)
    {
        Result r;
        auto d = db();
        if (!d)
        {
            r.error = "recipe store is not initialized";
            return r;
        }
        std::string name = trimmed(name_in);
        if (name.empty())
        {
            r.outcome = Outcome::Invalid;
            r.error = "a recipe needs a name";
            return r;
        }
        std::string text = chain_text;
        if (!from_file_path.empty())
        {
            text = AdjustmentStore::instance().documentJsonFor(from_file_path);
            if (text.empty())
            {
                r.outcome = Outcome::NotFound;
                r.error = "the photo has no edits to save";
                return r;
            }
        }
        nlohmann::json chain;
        if (!parseChain(text, chain, r.error))
        {
            r.outcome = Outcome::Invalid;
            return r;
        }
        nlohmann::json ready = prepared(chain, include_geometry);
        if (ready.empty())
        {
            r.outcome = Outcome::Invalid;
            r.error = include_geometry ? "the chain has no nodes" : "the chain has no nodes besides crop and rotation";
            return r;
        }
        Validation v = validate(ready.dump());
        if (v.ok)
            v.ok = Drivers::validateParameters(ready, v.error) && Conditions::validateParameters(ready, v.error) &&
                       RecipeCalls::validate(ready, name, v.error);
        if (!v.ok)
        {
            r.outcome = Outcome::Invalid;
            r.error = v.error;
            return r;
        }
        if (auto taken = RecipesOps::getByName(*d, name))
        {
            r.outcome = Outcome::AlreadyExists;
            r.error = nameTaken(name, *taken);
            return r;
        }
        bool has_geometry = false;
        for (const auto &n : ready)
            if (isGeometry(n))
                has_geometry = true;
        RecipeRow row = rowFor(newId(), name, description, ready, has_geometry, source);
        if (!RecipesOps::insert(*d, row))
        {
            r.error = "the recipe could not be stored";
            return r;
        }
        log().information("Recipe saved: %s (%d nodes, %s)", name, static_cast<int>(ready.size()), source);
        r.outcome = Outcome::Ok;
        r.recipe = row;
        return r;
    }

    RecipeStore::Result RecipeStore::update(const std::string &id, const std::string &name_in,
                                            const std::string &description, bool set_chain,
                                            const std::string &chain_text)
    {
        Result r;
        auto d = db();
        if (!d)
        {
            r.error = "recipe store is not initialized";
            return r;
        }
        auto existing = RecipesOps::get(*d, id);
        if (!existing)
        {
            r.outcome = Outcome::NotFound;
            r.error = "no recipe with id " + id;
            return r;
        }
        RecipeRow row = *existing;
        std::string name = trimmed(name_in);
        if (!name.empty() && name != row.name)
        {
            if (auto other = RecipesOps::getByName(*d, name); other && other->id != id)
            {
                r.outcome = Outcome::AlreadyExists;
                r.error = nameTaken(name, *other);
                return r;
            }
            row.name = name;
        }
        row.description = description;
        if (set_chain)
        {
            nlohmann::json chain;
            if (!parseChain(chain_text, chain, r.error))
            {
                r.outcome = Outcome::Invalid;
                return r;
            }
            nlohmann::json ready = prepared(chain, true);
            Validation v = validate(ready.dump());
            if (v.ok)
                v.ok = Drivers::validateParameters(ready, v.error) && Conditions::validateParameters(ready, v.error) &&
                       RecipeCalls::validate(ready, row.name, v.error);
            if (!v.ok)
            {
                r.outcome = Outcome::Invalid;
                r.error = v.error;
                return r;
            }
            row.chain = ready.dump();
            row.content_hash = contentHash(ready);
            row.includes_geometry = false;
            for (const auto &n : ready)
                if (isGeometry(n))
                    row.includes_geometry = true;
        }
        row.updated_at = nowSeconds();
        if (!RecipesOps::update(*d, row))
        {
            r.error = "the recipe could not be updated";
            return r;
        }
        r.outcome = Outcome::Ok;
        r.recipe = row;
        return r;
    }

    RecipeStore::Result RecipeStore::setArchived(const std::string &id, bool archived)
    {
        Result r;
        auto d = db();
        if (!d)
        {
            r.error = "recipe store is not initialized";
            return r;
        }
        auto row = RecipesOps::get(*d, id);
        if (!row)
        {
            r.outcome = Outcome::NotFound;
            r.error = "no recipe with id " + id;
            return r;
        }
        if (row->archived != archived)
        {
            if (!RecipesOps::setArchived(*d, id, archived))
            {
                r.error = "the recipe could not be updated";
                return r;
            }
            row->archived = archived;
            log().information("Recipe %s: %s", std::string(archived ? "archived" : "restored"), row->name);
        }
        r.outcome = Outcome::Ok;
        r.recipe = row;
        return r;
    }

    bool RecipeStore::remove(const std::string &id)
    {
        auto d = db();
        return d && RecipesOps::remove(*d, id);
    }

    AdjustmentStore::CommitResult RecipeStore::apply(const std::string &file_path, const std::string &recipe_id,
                                                     ApplyMode mode, int index,
                                                     const std::map<std::string, double> &parameters)
    {
        AdjustmentStore::CommitResult result;
        auto d = db();
        auto recipe = d ? RecipesOps::get(*d, recipe_id) : std::nullopt;
        if (!recipe)
        {
            result.outcome = AdjustmentStore::Outcome::NotFound;
            result.error = "no recipe with id " + recipe_id;
            return result;
        }
        nlohmann::json recipe_chain;
        std::string error;
        if (!parseChain(recipe->chain, recipe_chain, error))
        {
            result.outcome = AdjustmentStore::Outcome::Invalid;
            result.error = error;
            return result;
        }
        nlohmann::json incoming = prepared(recipe_chain, true); // fresh ids on every apply
        // CAP-1b: a step that runs another recipe becomes that recipe's
        // steps, here, so the photograph's chain holds plain steps.
        if (RecipeCalls::hasAny(incoming))
        {
            std::vector<std::string> warnings;
            const auto lookup = [&](const std::string &name, nlohmann::json &chain) {
                auto row = RecipesOps::getByName(*d, name);
                std::string ignored;
                return row && parseChain(row->chain, chain, ignored);
            };
            if (!RecipeCalls::expand(incoming, recipe->name, lookup, Conditions::bindingsFor(file_path), error, &warnings))
            {
                result.outcome = AdjustmentStore::Outcome::Invalid;
                result.error = error;
                return result;
            }
            for (const auto &warning : warnings)
                log().warning("Recipe '%s' on %s: %s", recipe->name, file_path, warning);
        }
        // CAP-1b: where the caller wants the recipe's knobs. The drivers
        // that follow them are resolved with the others, below.
        if (!parameters.empty() &&
            !Drivers::setParameters(incoming, parameters, ToolRegistry::instance(), nullptr, error))
        {
            result.outcome = AdjustmentStore::Outcome::Invalid;
            result.error = error;
            return result;
        }
        // SPEC-1: a step or branch whose condition says no for this photo
        // goes in switched off, its condition kept. Before the drivers, so
        // the order a file is read in is the order it is resolved in.
        if (Conditions::hasAny(incoming))
        {
            std::vector<std::string> failures;
            Conditions::resolve(incoming, Conditions::bindingsFor(file_path), &failures);
            for (const auto &failure : failures)
                log().warning("Recipe '%s' on %s: %s", recipe->name, file_path, failure);
        }
        // LOOK-5: the recipe's driven values, for this photo's scene.
        if (Drivers::hasAny(incoming))
            Drivers::resolve(incoming, SignalService::instance().forFile(file_path), ToolRegistry::instance());
        // The steps of one application carry one group, so the client can
        // show the recipe as a single row with its steps folded under it.
        // The engine and the revision never read it.
        {
            const std::string group_id = AdjustmentDocument::newNodeId();
            for (auto &n : incoming)
                n[kGroupKey] = {{"id", group_id}, {"name", recipe->name}};
        }

        nlohmann::json current = nlohmann::json::array();
        std::string current_text = AdjustmentStore::instance().documentJsonFor(file_path);
        if (!current_text.empty())
            parseChain(current_text, current, error);

        nlohmann::json merged = nlohmann::json::array();
        switch (mode)
        {
        case ApplyMode::Replace:
            merged = incoming;
            break;
        case ApplyMode::Append:
            merged = current;
            for (const auto &n : incoming)
                merged.push_back(n);
            break;
        case ApplyMode::Insert:
        {
            int at = std::max(0, std::min(index, static_cast<int>(current.size())));
            for (int i = 0; i < at; ++i)
                merged.push_back(current[static_cast<size_t>(i)]);
            for (const auto &n : incoming)
                merged.push_back(n);
            for (size_t i = static_cast<size_t>(at); i < current.size(); ++i)
                merged.push_back(current[i]);
            break;
        }
        }
        nlohmann::json doc;
        doc["format"] = AdjustmentDocument::kFormat;
        doc["version"] = AdjustmentDocument::kVersion;
        doc["chain"] = merged;
        std::string label = (mode == ApplyMode::Replace ? "Apply recipe " : "Add recipe ") + recipe->name;
        return AdjustmentStore::instance().setDocument(file_path, doc.dump(), label);
    }

    std::string RecipeStore::exportJson(const std::vector<std::string> &ids) const
    {
        nlohmann::json file;
        file["format"] = kPipelineFormat;
        file["version"] = kPipelineVersion;
        file["environment"] = ConditionEngine::kEnvironmentName;
        file["minor"] = PipelineRequirements::kMinor;
        file["exported_at"] = AdjustmentDocument::nowIso8601();
        nlohmann::json recipes = nlohmann::json::array();
        std::set<std::string> wanted(ids.begin(), ids.end());
        for (const RecipeRow &row : list())
        {
            if (!wanted.empty() && !wanted.count(row.id))
                continue;
            nlohmann::json r;
            r["name"] = row.name;
            r["description"] = row.description;
            r["includes_geometry"] = row.includes_geometry;
            r["created_at"] = row.created_at;
            nlohmann::json chain;
            std::string error;
            if (!parseChain(row.chain, chain, error))
                chain = nlohmann::json::array();
            r["requires"] = PipelineRequirements::of(chain);
            // CAP-1b: a file lists the recipe's parameters once; its
            // drivers only name them.
            const nlohmann::json declared = Drivers::hoistParameters(chain);
            if (!declared.empty())
                r[Drivers::kParameters] = declared;
            const nlohmann::json graph = PipelineGraph::fromChain(chain);
            r["nodes"] = graph["nodes"];
            r["edges"] = graph["edges"];
            recipes.push_back(r);
        }
        file["pipelines"] = recipes;
        // CATCHUP-7: the tables the recipes' LUT steps name travel with
        // them, as `.cube` text. One that is not in the library is left
        // out; the reader will refuse the recipe that wants it.
        std::set<std::string> luts;
        LutRefs::collect(recipes, luts);
        for (const std::string &id : luts)
        {
            const std::shared_ptr<const Lut3D> table = LutLibrary::instance().find(id);
            if (!table)
                continue;
            LutInfo info;
            nlohmann::json entry;
            entry["name"] = LutStore::instance().info(id, info) ? info.name : table->title;
            entry["cube"] = table->toCube();
            file[LutRefs::kFileKey][id] = entry;
        }
        return file.dump(2);
    }

    namespace
    {
        // CATCHUP-7: the tables a pipeline file carries, and what becomes
        // of a recipe's LUT steps on import.
        struct FileLuts
        {
            struct Table
            {
                std::string name;
                std::shared_ptr<const Lut3D> lut; // null: `error` says why
                std::string error;
            };
            std::map<std::string, Table> tables;

            explicit FileLuts(const nlohmann::json &file)
            {
                if (!file.is_object() || !file.contains(LutRefs::kFileKey) || !file[LutRefs::kFileKey].is_object())
                    return;
                for (const auto &[key, value] : file[LutRefs::kFileKey].items())
                {
                    Table t;
                    t.name = value.is_object() ? value.value("name", std::string()) : std::string();
                    if (!value.is_object() || !value.contains("cube") || !value["cube"].is_string())
                        t.error = "it has no `cube` text";
                    else
                        t.lut = Lut3D::parseCube(value["cube"].get<std::string>(), t.error);
                    tables[key] = std::move(t);
                }
            }

            // Stores the tables `chain` names and gives its steps the ids
            // they are stored under. False with the reason when a table
            // is neither readable in the file nor already in the library.
            bool settle(nlohmann::json &chain, std::string &error, bool store = true) const
            {
                std::set<std::string> used;
                LutRefs::collect(chain, used);
                std::map<std::string, std::string> stored_as;
                for (const std::string &key : used)
                {
                    const auto it = tables.find(key);
                    if (it == tables.end())
                    {
                        if (LutLibrary::instance().find(key))
                            continue; // already here
                        error = "it uses a LUT that is not in the file (" + key.substr(0, 12) + ")";
                        return false;
                    }
                    const Table &t = it->second;
                    const std::string called = t.name.empty() ? key.substr(0, 12) : t.name;
                    if (!t.lut)
                    {
                        error = "its LUT '" + called + "' cannot be read: " + t.error;
                        return false;
                    }
                    if (store && LutStore::instance().isInitialized())
                    {
                        LutInfo info;
                        std::string why;
                        if (LutStore::instance().add(t.lut, t.name, info, why) != LutStore::Outcome::Ok)
                        {
                            error = "its LUT '" + called + "' could not be stored: " + why;
                            return false;
                        }
                        stored_as[key] = info.id;
                    }
                    else if (store)
                        stored_as[key] = LutLibrary::instance().put(t.lut);
                }
                LutRefs::rename(chain, stored_as);
                return true;
            }
        };
    }

    namespace
    {
        // A parameter the tool or mask source does not have, in `params`
        // written for its current version. The engine would ignore it, so
        // a misspelt name would import and silently do nothing; the schema
        // (spec/pipeline/v1) refuses it and so does import. Older versions
        // are left to the tool's own migration, which knows their names.
        bool knownParams(const nlohmann::json &params, const ToolDescriptor &d, const std::string &where, std::string &error)
        {
            if (!params.is_object() || params.value("version", d.version) != d.version)
                return true;
            for (const auto &[key, value] : params.items())
            {
                if (key == "version")
                    continue;
                bool known = false;
                for (const ParamSpec &p : d.params)
                    known = known || p.id == key;
                if (!known)
                {
                    error = where + " has no parameter '" + key + "'";
                    return false;
                }
            }
            return true;
        }

        bool knownParamsIn(const nlohmann::json &chain, std::string &error)
        {
            if (!chain.is_array())
                return true;
            for (const auto &node : chain)
            {
                if (!node.is_object())
                    continue;
                if (node.contains("lanes") && node["lanes"].is_array())
                {
                    for (const auto &lane : node["lanes"])
                    {
                        if (!lane.is_object())
                            continue;
                        const std::string lane_name = "the mask of '" + lane.value("name", std::string("a branch")) + "'";
                        if (lane.contains("mask") && lane["mask"].is_object() && lane["mask"].contains("components") &&
                            lane["mask"]["components"].is_array())
                            for (const auto &component : lane["mask"]["components"])
                            {
                                if (!component.is_object() || !component.contains("params"))
                                    continue;
                                const MaskSource *source = MaskRegistry::instance().find(component.value("source", std::string()));
                                if (source && !knownParams(component["params"], source->descriptor(),
                                                           lane_name + " (" + source->descriptor().label + ")", error))
                                    return false;
                            }
                        if (lane.contains("steps") && !knownParamsIn(lane["steps"], error))
                            return false;
                    }
                    continue;
                }
                const AdjustmentTool *tool = ToolRegistry::instance().find(node.value("tool", std::string()));
                if (tool && node.contains("params") &&
                    !knownParams(node["params"], tool->descriptor(), tool->descriptor().label, error))
                    return false;
            }
            return true;
        }

        void stripIds(nlohmann::json &chain)
        {
            if (!chain.is_array())
                return;
            for (auto &node : chain)
            {
                if (!node.is_object())
                    continue;
                node.erase("id");
                if (node.contains("lanes") && node["lanes"].is_array())
                    for (auto &lane : node["lanes"])
                        if (lane.is_object())
                        {
                            lane.erase("id");
                            if (lane.contains("steps"))
                                stripIds(lane["steps"]);
                        }
            }
        }
    }

    bool RecipeStore::fileEntries(const nlohmann::json &file, std::vector<FileEntry> &entries, std::string &error)
    {
        entries.clear();
        const std::string format = file.is_object() ? file.value("format", std::string()) : std::string();
        const bool pipeline = format == kPipelineFormat;
        if (!pipeline && format != kFileFormat)
        {
            error = "the file is not a Vurio pipeline or recipes file";
            return false;
        }
        const int version = file.value("version", 0);
        if (version > (pipeline ? kPipelineVersion : kFileVersion))
        {
            error = "the file was written by a newer build (format version " + std::to_string(version) + ")";
            return false;
        }
        const char *list = pipeline ? "pipelines" : "recipes";
        if (!file.contains(list) || !file[list].is_array())
        {
            error = "the file holds no recipes";
            return false;
        }
        for (const auto &item : file[list])
        {
            FileEntry entry;
            entry.name = item.is_object() ? item.value("name", std::string()) : std::string();
            entry.description = item.is_object() ? item.value("description", std::string()) : std::string();
            if (entry.name.empty())
                entry.error = "entry has no name";
            else if (pipeline)
            {
                // A file's ids only say what connects to what; the chain
                // gets ids of its own.
                // What the file says it needs is checked first: a newer
                // build may write a graph this one cannot even convert.
                if (PipelineRequirements::satisfied(item.contains("requires") ? item["requires"] : nlohmann::json(),
                                                    nullptr, entry.error) &&
                    PipelineGraph::toChain(item, entry.chain, entry.error))
                {
                    entry.written = entry.chain; // with the author's ids
                    stripIds(entry.chain);
                }
            }
            else if (!item.contains("chain") || !item["chain"].is_array())
                entry.error = "entry has no chain";
            else
                entry.chain = item["chain"];
            // CAP-1b: the file's parameters go into the drivers that name them.
            if (entry.error.empty())
                Drivers::inlineParameters(entry.chain,
                                          item.contains(Drivers::kParameters) ? item[Drivers::kParameters] : nlohmann::json(),
                                          entry.error);
            if (entry.error.empty() && entry.written.is_array())
            {
                std::string ignored;
                Drivers::inlineParameters(entry.written,
                                          item.contains(Drivers::kParameters) ? item[Drivers::kParameters] : nlohmann::json(),
                                          ignored);
            }
            // And what it uses, listed or not: an unknown tool would
            // otherwise be kept and do nothing (SPEC-3).
            if (entry.error.empty())
                PipelineRequirements::satisfied(nullptr, entry.chain, entry.error);
            if (entry.error.empty())
                knownParamsIn(entry.chain, entry.error);
            if (!entry.error.empty())
                entry.chain = nullptr;
            entries.push_back(std::move(entry));
        }
        return true;
    }

    RecipeStore::ConflictPolicy RecipeStore::policyFromString(const std::string &s)
    {
        if (s == "replace")
            return ConflictPolicy::Replace;
        if (s == "skip")
            return ConflictPolicy::Skip;
        return ConflictPolicy::KeepBoth;
    }

    RecipeStore::ImportResult RecipeStore::importJson(const std::string &text, ConflictPolicy policy, bool check_only)
    {
        ImportResult result;
        auto d = db();
        if (!d)
        {
            result.error = "recipe store is not initialized";
            return result;
        }
        nlohmann::json file;
        try
        {
            file = nlohmann::json::parse(text);
        }
        catch (const std::exception &e)
        {
            result.error = std::string("the file is not valid JSON: ") + e.what();
            return result;
        }
        std::vector<FileEntry> entries;
        if (!fileEntries(file, entries, result.error))
            return result;
        result.ok = true;
        const FileLuts file_luts(file);
        for (const FileEntry &entry : entries)
        {
            ImportOutcome o;
            o.name = entry.name;
            if (!entry.error.empty())
            {
                o.outcome = "error";
                o.message = entry.error;
                result.outcomes.push_back(o);
                continue;
            }
            nlohmann::json ready = prepared(entry.chain, true);
            // Checked first as written, so a refusal names the node by the
            // id its author gave it, not by the one it is stored under
            // (API-FIX-1).
            Validation v;
            v.ok = true;
            if (entry.written.is_array())
                v = validate(entry.written.dump());
            if (v.ok)
                v = validate(ready.dump());
            if (v.ok)
                v.ok = Drivers::validateParameters(ready, v.error) && Conditions::validateParameters(ready, v.error) &&
                       RecipeCalls::validate(ready, o.name, v.error);
            // CATCHUP-7: the file's tables, kept under their own ids.
            if (v.ok)
                v.ok = file_luts.settle(ready, v.error, !check_only);
            if (!v.ok)
            {
                o.outcome = "error";
                o.message = v.error;
                result.outcomes.push_back(o);
                continue;
            }
            if (check_only)
            {
                o.outcome = "valid";
                if (auto taken = RecipesOps::getByName(*d, o.name))
                {
                    o.id = taken->id;
                    o.message = "a recipe with this name exists";
                }
                result.outcomes.push_back(o);
                continue;
            }
            int64_t hash = contentHash(ready);
            std::string description = entry.description;
            bool has_geometry = false;
            for (const auto &n : ready)
                if (isGeometry(n))
                    has_geometry = true;

            auto same_name = RecipesOps::getByName(*d, o.name);
            auto same_hash = RecipesOps::getByHash(*d, hash);
            if (same_hash && policy != ConflictPolicy::KeepBoth)
            {
                o.outcome = "skipped";
                o.id = same_hash->id;
                o.message = "already present as '" + same_hash->name + "'";
                // Asking for a recipe that sits in the archive brings it back.
                if (same_hash->archived && RecipesOps::setArchived(*d, same_hash->id, false))
                    o.message += ", restored from the archive";
                ++result.skipped;
                result.outcomes.push_back(o);
                continue;
            }
            std::string name = o.name;
            if (same_name)
            {
                switch (policy)
                {
                case ConflictPolicy::Skip:
                    o.outcome = "skipped";
                    o.id = same_name->id;
                    o.message = same_name->archived ? "an archived recipe has this name" : "a recipe with this name exists";
                    ++result.skipped;
                    result.outcomes.push_back(o);
                    continue;
                case ConflictPolicy::Replace:
                {
                    RecipeRow row = *same_name;
                    o.id = row.id;
                    row.description = description;
                    row.chain = ready.dump();
                    row.content_hash = hash;
                    row.includes_geometry = has_geometry;
                    row.updated_at = nowSeconds();
                    if (RecipesOps::update(*d, row))
                    {
                        // Importing over an archived recipe brings it back.
                        if (row.archived)
                            RecipesOps::setArchived(*d, row.id, false);
                        o.outcome = "replaced";
                        ++result.replaced;
                    }
                    else
                    {
                        o.outcome = "error";
                        o.message = "could not be stored";
                    }
                    result.outcomes.push_back(o);
                    continue;
                }
                case ConflictPolicy::KeepBoth:
                    for (int n = 2; RecipesOps::getByName(*d, name); ++n)
                        name = o.name + " " + std::to_string(n);
                    break;
                }
            }
            RecipeRow row = rowFor(newId(), name, description, ready, has_geometry, "imported");
            if (RecipesOps::insert(*d, row))
            {
                o.id = row.id;
                o.outcome = name == o.name ? "imported" : "renamed";
                if (name != o.name)
                    o.message = "stored as '" + name + "'";
                ++result.imported;
            }
            else
            {
                o.outcome = "error";
                o.message = "could not be stored";
            }
            result.outcomes.push_back(o);
        }
        log().information("Recipes imported: %d new, %d replaced, %d skipped", result.imported, result.replaced,
                          result.skipped);
        return result;
    }

    int RecipeStore::seedBuiltins()
    {
        auto d = db();
        if (!d)
            return 0;
        std::shared_ptr<UnifiedObservableConfigManager> cfg;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            cfg = config_;
        }
        if (cfg && !cfg->getPropertyValue<bool>("media.adjustments.recipes.builtin", true))
            return 0;
        const std::vector<Starter> &starters = builtinStarters();
        // Each starter is offered once per library: the names already
        // offered are remembered, so a starter the user deleted stays
        // deleted and one added by a later build still arrives. A library
        // from before the list existed has had the first three.
        UserSettingsOps::ensureTable(*d);
        std::set<std::string> offered;
        std::string stored;
        const bool has_list = UserSettingsOps::get(*d, kBuiltinsSeededKey, stored) && !stored.empty();
        if (has_list)
        {
            nlohmann::json list = nlohmann::json::parse(stored, nullptr, false);
            if (list.is_array())
                for (const auto &n : list)
                    if (n.is_string())
                        offered.insert(n.get<std::string>());
        }
        else if (RecipesOps::count(*d) > 0)
            offered = {"Mono, red filter", "Soft contrast", "Warm vignette"};
        for (const RenamedStarter &r : kRenamedStarters)
        {
            if (!offered.count(r.from) || !offered.insert(r.to).second)
                continue;
            auto row = RecipesOps::getByName(*d, r.from);
            if (row && row->source == "builtin" && row->updated_at == row->created_at &&
                !RecipesOps::getByName(*d, r.to))
            {
                row->name = r.to;
                if (RecipesOps::update(*d, *row)) // updated_at stays: still untouched by the user
                    log().information("Starter recipe '%s' renamed to '%s'", std::string(r.from), std::string(r.to));
            }
        }
        int seeded = 0;
        for (const Starter &s : starters)
        {
            if (!offered.insert(s.name).second)
            {
                // Already in this library. A starter the user has never
                // edited follows the build's version of it; one they have
                // changed (or re-made under the same name) is theirs.
                auto row = RecipesOps::getByName(*d, s.name);
                nlohmann::json chain;
                std::string error;
                if (row && row->source == "builtin" && row->updated_at == row->created_at &&
                    parseChain(s.chain, chain, error) &&
                    (contentHash(chain) != row->content_hash || row->description != s.description) &&
                    validate(s.chain).ok)
                {
                    nlohmann::json ready = prepared(chain, true);
                    row->chain = ready.dump();
                    row->content_hash = contentHash(ready);
                    row->description = s.description;
                    if (RecipesOps::update(*d, *row)) // updated_at stays: still untouched by the user
                        log().information("Starter recipe '%s' refreshed to this build's version", std::string(s.name));
                }
                continue;
            }
            Result r = save(s.name, s.description, s.chain, "", true, "builtin");
            if (r.outcome == Outcome::Ok)
                ++seeded;
            else if (r.outcome != Outcome::AlreadyExists)
                log().warning("Starter recipe '%s' not seeded: %s", std::string(s.name), r.error);
        }
        UserSettingsOps::upsert(*d, kBuiltinsSeededKey, nlohmann::json(offered).dump());
        return seeded;
    }
}
