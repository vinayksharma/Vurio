#include "catalogue/catalogue_manager.hpp"
#include "database/audit_ops.hpp"
#include "database/database_manager.hpp"
#include "database/user_settings_ops.hpp"
#include <Poco/Data/Session.h>
#include <Poco/Data/Statement.h>
#include <Poco/Logger.h>
#include <nlohmann/json.hpp>
#include <chrono>
#include <csignal>
#include <unistd.h>

namespace fs = std::filesystem;

namespace MediaDedup::Catalogue
{
    namespace
    {
        Poco::Logger &log() { return Poco::Logger::get("Catalogue"); }

        std::int64_t nowSeconds()
        {
            return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
        }

        std::string normalized(const fs::path &p)
        {
            std::error_code ec;
            fs::path abs = fs::absolute(p, ec);
            if (ec)
                abs = p;
            fs::path canon = fs::weakly_canonical(abs, ec);
            std::string s = (ec ? abs.lexically_normal() : canon).string();
            while (s.size() > 1 && s.back() == '/')
                s.pop_back();
            return s;
        }

        // Stand-ins left by servers that are no longer running.
        void sweepScratch()
        {
            std::error_code ec;
            for (const auto &entry : fs::directory_iterator(AppHome::scratchRoot(), ec))
            {
                const std::string name = entry.path().filename().string();
                if (name.empty() || name.find_first_not_of("0123456789") != std::string::npos)
                    continue;
                pid_t pid = static_cast<pid_t>(std::stol(name));
                if (pid != ::getpid() && ::kill(pid, 0) != 0 && errno == ESRCH)
                    fs::remove_all(entry.path(), ec);
            }
        }
    }

    const char *toString(Problem problem)
    {
        switch (problem)
        {
        case Problem::None: return "none";
        case Problem::Unknown: return "unknown";
        case Problem::Missing: return "missing";
        case Problem::NotACatalogue: return "not_a_catalogue";
        case Problem::WrongCatalogue: return "wrong_catalogue";
        case Problem::InUse: return "in_use";
        case Problem::Unusable: return "unusable";
        }
        return "none";
    }

    namespace
    {
        // AUDIT-1: one row in the app's trail about a catalogue as a whole.
        // file_path is its folder before the change.
        void audit(DatabaseManager &app_db, const char *event, const CatalogueRow &row, nlohmann::json detail = nlohmann::json::object())
        {
            detail["id"] = row.id;
            detail["name"] = row.name;
            AuditOps::record(app_db, event, row.path, detail.dump());
        }
    }

    Manager &Manager::instance()
    {
        static Manager manager;
        return manager;
    }

    Status Manager::status() const
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return status_;
    }

    Paths Manager::paths() const
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return paths_;
    }

    std::shared_ptr<DatabaseManager> Manager::appDatabase() const
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return app_db_;
    }

    CreateResult Manager::create(const std::string &name, const std::string &parent)
    {
        CreateResult result;
        auto db = appDatabase();
        if (!db)
        {
            result.error = "The app database is not open.";
            return result;
        }
        result.error = Folder::nameProblem(name);
        if (!result.error.empty())
            return result;
        if (CataloguesOps::getByName(*db, name))
        {
            result.error = "There is already a catalogue called \"" + name + "\".";
            return result;
        }
        fs::path root = (parent.empty() ? AppHome::defaultCataloguesParent() : fs::path(parent)) / name;
        Manifest manifest;
        if (!Folder::create(root, name, manifest, result.error))
            return result;
        CatalogueRow row;
        row.id = manifest.id;
        row.name = name;
        row.path = normalized(root);
        row.created_at = manifest.created_at;
        if (!CataloguesOps::upsert(*db, row))
        {
            result.error = "Could not record the new catalogue.";
            return result;
        }
        log().information("Catalogue '%s' created at %s", row.name, row.path);
        audit(*db, Audit::kCatalogueCreate, row);
        result.ok = true;
        result.catalogue = row;
        return result;
    }

    namespace
    {
        // A database file that is there must be one SQLite can read. A
        // damaged one used to take the server down as it started, with the
        // app left at an empty window and nothing said. (A cheap probe: it
        // reads the schema, it does not check every page.)
        bool databaseReadable(const fs::path &database, std::string &why)
        {
            std::error_code ec;
            if (!fs::exists(database, ec) || fs::file_size(database, ec) == 0)
                return true; // a catalogue not used yet
            try
            {
                Poco::Data::Session session("SQLite", database.string());
                int tables = 0;
                session << "SELECT count(*) FROM sqlite_master", Poco::Data::Keywords::into(tables), Poco::Data::Keywords::now;
                return true;
            }
            catch (const Poco::Exception &e)
            {
                why = e.displayText();
            }
            catch (const std::exception &e)
            {
                why = e.what();
            }
            return false;
        }
    }

    Status Manager::open(const CatalogueRow &row)
    {
        Status st;
        st.catalogue = row;
        fs::path root(row.path);
        std::error_code ec;
        if (!fs::is_directory(root, ec))
        {
            st.problem = Problem::Missing;
            st.detail = "The folder of catalogue \"" + row.name + "\" is not at " + row.path + ".";
            return st;
        }
        auto manifest = Folder::readManifest(root);
        if (!manifest)
        {
            st.problem = Problem::NotACatalogue;
            st.detail = row.path + " does not hold a catalogue.";
            return st;
        }
        if (manifest->id != row.id)
        {
            st.problem = Problem::WrongCatalogue;
            st.detail = row.path + " holds another catalogue (\"" + manifest->name + "\"), not \"" + row.name + "\".";
            return st;
        }
        Paths paths{root};
        if (!lock_.acquire(paths.lock()))
        {
            st.problem = Problem::InUse;
            st.detail = "Catalogue \"" + row.name + "\" is open in another window.";
            return st;
        }
        std::string error;
        if (!Folder::prepare(paths, error))
        {
            lock_.release();
            st.problem = Problem::Unusable;
            st.detail = error;
            return st;
        }
        std::string why;
        if (!databaseReadable(paths.database(), why))
        {
            lock_.release();
            st.problem = Problem::Unusable;
            st.detail = "The database of catalogue \"" + row.name + "\" (" + paths.database().string() +
                        ") is damaged and cannot be read. Put the file back from a backup, or open another "
                        "catalogue. The photos in the folder are untouched.";
            log().error("Catalogue '%s': %s", row.name, why);
            return st;
        }
        st.open = true;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            paths_ = paths;
        }
        return st;
    }

    void Manager::useScratch()
    {
        std::error_code ec;
        fs::path dir = AppHome::scratchRoot() / std::to_string(::getpid());
        fs::remove_all(dir, ec);
        fs::create_directories(dir, ec);
        Paths paths{dir};
        std::string ignored;
        Folder::prepare(paths, ignored);
        std::lock_guard<std::mutex> lock(mutex_);
        scratch_ = dir;
        paths_ = paths;
    }

    Status Manager::start(std::shared_ptr<DatabaseManager> app_db, const std::string &requested)
    {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            app_db_ = app_db;
        }
        DatabaseManager &db = *app_db;
        CataloguesOps::ensureTable(db);
        UserSettingsOps::ensureTable(db);
        // AUDIT-1: what is done to a catalogue as a whole is kept here, in
        // the app's database, so the record outlives the catalogue.
        AuditOps::ensureTable(db);
        sweepScratch();
        // What was asked of the catalogue that was open: now nobody has it.
        const std::string notice = applyPending(db);

        // Left by the session before this one: the catalogue it switched to.
        std::string next;
        if (UserSettingsOps::get(db, kNextKey, next))
            UserSettingsOps::remove(db, kNextKey);

        Status st;
        std::optional<CatalogueRow> row;
        if (!requested.empty())
        {
            row = CataloguesOps::get(db, requested);
            if (!row)
                row = CataloguesOps::getByName(db, requested);
            if (!row && requested.find('/') != std::string::npos)
            {
                // A folder: one the app knows under that path, or a
                // catalogue it has not met yet (copied from another Mac).
                const std::string path = normalized(requested);
                for (auto &known : CataloguesOps::list(db))
                    if (normalized(known.path) == path)
                        row = known;
                if (!row)
                {
                    if (auto manifest = Folder::readManifest(path))
                    {
                        CatalogueRow found;
                        found.id = manifest->id;
                        found.name = manifest->name;
                        found.path = path;
                        found.created_at = manifest->created_at;
                        if (CataloguesOps::get(db, found.id) || CataloguesOps::getByName(db, found.name) ||
                            !CataloguesOps::upsert(db, found))
                        {
                            st.problem = Problem::Unusable;
                            st.catalogue = found;
                            st.detail = "The catalogue at " + path + " shares its name or identity with one already in the list.";
                        }
                        else
                            row = found;
                    }
                }
            }
            if (!row && st.problem == Problem::None)
            {
                st.problem = Problem::Unknown;
                st.catalogue.name = requested;
                st.detail = "There is no catalogue \"" + requested + "\".";
            }
        }
        else
        {
            std::string chosen, current;
            if (!next.empty())
                row = CataloguesOps::get(db, next);
            if (!row && UserSettingsOps::get(db, kDefaultKey, chosen) && !chosen.empty())
                row = CataloguesOps::get(db, chosen);
            if (!row && UserSettingsOps::get(db, kCurrentKey, current) && !current.empty())
                row = CataloguesOps::get(db, current);
            if (!row)
            {
                auto all = CataloguesOps::list(db);
                if (!all.empty())
                    row = all.front(); // the most recently opened
            }
            if (!row)
            {
                // A first launch: the catalogue everybody starts with. One
                // already sitting in the usual place (the app's own folder
                // was reset) is taken up again rather than refused.
                const fs::path usual = AppHome::defaultCataloguesParent() / kDefaultName;
                CreateResult made;
                if (auto manifest = Folder::readManifest(usual))
                {
                    made.catalogue.id = manifest->id;
                    made.catalogue.name = kDefaultName;
                    made.catalogue.path = normalized(usual);
                    made.catalogue.created_at = manifest->created_at;
                    made.ok = CataloguesOps::upsert(db, made.catalogue);
                    if (!made.ok)
                        made.error = "Could not record the catalogue at " + usual.string() + ".";
                }
                else
                    made = create(kDefaultName, "");
                if (made.ok)
                    row = made.catalogue;
                else
                {
                    st.problem = Problem::Unusable;
                    st.catalogue.name = kDefaultName;
                    st.detail = made.error;
                }
            }
        }

        if (row)
            st = open(*row);

        if (st.open)
        {
            st.catalogue.last_opened_at = nowSeconds();
            CataloguesOps::upsert(db, st.catalogue);
            UserSettingsOps::upsert(db, kCurrentKey, st.catalogue.id);
            // There is always a default: the first one opened, until the
            // user picks, and again when the one picked is deleted.
            std::string chosen;
            if (!UserSettingsOps::get(db, kDefaultKey, chosen) || !CataloguesOps::get(db, chosen))
                UserSettingsOps::upsert(db, kDefaultKey, st.catalogue.id);
            log().information("Catalogue '%s' opened at %s", st.catalogue.name, st.catalogue.path);
        }
        else
        {
            useScratch();
            log().warning("No catalogue opened (%s): %s Running on an empty stand-in at %s",
                          std::string(toString(st.problem)), st.detail, paths().root.string());
        }
        st.notice = notice;
        std::lock_guard<std::mutex> lock(mutex_);
        status_ = st;
        return st;
    }

    void Manager::shutdown()
    {
        fs::path scratch;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            scratch = scratch_;
            scratch_.clear();
            app_db_.reset();
            status_ = Status{};
        }
        lock_.release();
        if (!scratch.empty())
        {
            std::error_code ec;
            fs::remove_all(scratch, ec);
        }
    }

    // ---- CAT-2: managing catalogues -------------------------------------

    namespace
    {
        bool sameCatalogueAt(const CatalogueRow &row)
        {
            std::error_code ec;
            if (!fs::is_directory(row.path, ec))
                return false;
            auto manifest = Folder::readManifest(row.path);
            return manifest && manifest->id == row.id;
        }

        // Photos, not Finder's bookkeeping.
        int countFiles(const fs::path &dir)
        {
            int n = 0;
            std::error_code ec;
            for (fs::recursive_directory_iterator it(dir, fs::directory_options::skip_permission_denied, ec), end;
                 !ec && it != end; it.increment(ec))
                if (it->is_regular_file(ec) && it->path().filename() != ".DS_Store")
                    ++n;
            return n;
        }

        struct TreeSize
        {
            std::uintmax_t files = 0, bytes = 0;
            bool operator==(const TreeSize &o) const { return files == o.files && bytes == o.bytes; }
        };
        TreeSize measure(const fs::path &dir)
        {
            TreeSize t;
            std::error_code ec;
            for (fs::recursive_directory_iterator it(dir, fs::directory_options::skip_permission_denied, ec), end;
                 !ec && it != end; it.increment(ec))
                if (it->is_regular_file(ec))
                {
                    ++t.files;
                    t.bytes += it->file_size(ec);
                }
            return t;
        }

        // A rename where it can be one; across volumes copy, check, remove.
        bool moveFolder(const fs::path &from, const fs::path &to, std::string &error)
        {
            std::error_code ec;
            fs::create_directories(to.parent_path(), ec);
            if (ec)
            {
                error = "Could not create " + to.parent_path().string() + ": " + ec.message();
                return false;
            }
            fs::rename(from, to, ec);
            if (!ec)
                return true;
            if (ec != std::errc::cross_device_link)
            {
                error = "Could not move " + from.string() + " to " + to.string() + ": " + ec.message();
                return false;
            }
            fs::path partial = to;
            partial += ".moving";
            fs::remove_all(partial, ec);
            fs::copy(from, partial, fs::copy_options::recursive | fs::copy_options::copy_symlinks, ec);
            if (ec || !(measure(from) == measure(partial)))
            {
                error = "Could not copy " + from.string() + " to " + to.string() +
                        (ec ? ": " + ec.message() : ": the copy is incomplete") + ". Nothing was moved.";
                fs::remove_all(partial, ec);
                return false;
            }
            fs::rename(partial, to, ec);
            if (ec)
            {
                error = "Could not finish the move to " + to.string() + ": " + ec.message();
                fs::remove_all(partial, ec);
                return false;
            }
            fs::remove_all(from, ec); // the copy is complete; a leftover source is only clutter
            return true;
        }
    }

    bool Manager::isOpenHere(const std::string &id) const
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return status_.open && status_.catalogue.id == id;
    }

    std::vector<Listed> Manager::list() const
    {
        std::vector<Listed> out;
        auto db = appDatabase();
        if (!db)
            return out;
        const std::string chosen = defaultId();
        for (auto &row : CataloguesOps::list(*db))
        {
            Listed l;
            l.is_default = row.id == chosen;
            l.current = isOpenHere(row.id);
            l.available = l.current || sameCatalogueAt(row);
            l.row = std::move(row);
            out.push_back(std::move(l));
        }
        return out;
    }

    ActionResult Manager::select(const std::string &id)
    {
        ActionResult r;
        auto db = appDatabase();
        auto row = db ? CataloguesOps::get(*db, id) : std::nullopt;
        if (!row)
        {
            r.error = "That catalogue is no longer in the list.";
            return r;
        }
        r.catalogue = *row;
        r.ok = true;
        if (isOpenHere(id))
            return r;
        UserSettingsOps::upsert(*db, kNextKey, id);
        r.restart = true;
        audit(*db, Audit::kCatalogueOpen, *row);
        return r;
    }

    ActionResult Manager::setDefault(const std::string &id)
    {
        ActionResult r;
        auto db = appDatabase();
        auto row = db ? CataloguesOps::get(*db, id) : std::nullopt;
        if (!row)
        {
            r.error = "That catalogue is no longer in the list.";
            return r;
        }
        r.catalogue = *row;
        std::string was;
        UserSettingsOps::get(*db, kDefaultKey, was);
        r.ok = UserSettingsOps::upsert(*db, kDefaultKey, id);
        if (!r.ok)
            r.error = "Could not record the default catalogue.";
        else if (was != id)
            audit(*db, Audit::kCatalogueDefault, *row);
        return r;
    }

    std::string Manager::defaultId() const
    {
        std::string chosen;
        if (auto db = appDatabase())
            UserSettingsOps::get(*db, kDefaultKey, chosen);
        return chosen;
    }

    ActionResult Manager::applyRename(DatabaseManager &db, CatalogueRow row, const std::string &name)
    {
        ActionResult r;
        r.catalogue = row;
        r.error = Folder::nameProblem(name);
        if (!r.error.empty())
            return r;
        if (name == row.name)
        {
            r.ok = true;
            return r;
        }
        if (auto other = CataloguesOps::getByName(db, name); other && other->id != row.id)
        {
            r.error = "There is already a catalogue called \"" + name + "\".";
            return r;
        }
        if (!sameCatalogueAt(row))
        {
            r.error = "The folder of \"" + row.name + "\" is not at " + row.path + "; locate it first.";
            return r;
        }
        Lock lock;
        if (!lock.acquire(Paths{row.path}.lock()))
        {
            r.error = "Catalogue \"" + row.name + "\" is open in another window.";
            return r;
        }
        fs::path from(row.path), to = from.parent_path() / name;
        std::error_code ec;
        // A change of case only is the same folder on the usual Mac volume.
        if (fs::exists(to, ec) && !fs::equivalent(from, to, ec))
        {
            r.error = to.string() + " already exists.";
            return r;
        }
        lock.release();
        if (!moveFolder(from, to, r.error))
            return r;
        Manifest manifest = *Folder::readManifest(to);
        manifest.name = name;
        std::string ignored;
        Folder::writeManifest(to, manifest, ignored);
        const CatalogueRow before = row;
        row.name = name;
        row.path = normalized(to);
        // The folder has moved, whatever becomes of the list.
        audit(db, Audit::kCatalogueRename, before, {{"to_name", row.name}, {"to", row.path}});
        if (!CataloguesOps::upsert(db, row))
        {
            r.error = "The folder was renamed but the list could not be updated.";
            return r;
        }
        log().information("Catalogue renamed to '%s' (%s)", row.name, row.path);
        r.catalogue = row;
        r.ok = true;
        return r;
    }

    ActionResult Manager::applyMove(DatabaseManager &db, CatalogueRow row, const std::string &parent)
    {
        ActionResult r;
        r.catalogue = row;
        if (parent.empty())
        {
            r.error = "No folder was chosen.";
            return r;
        }
        if (!sameCatalogueAt(row))
        {
            r.error = "The folder of \"" + row.name + "\" is not at " + row.path + "; locate it first.";
            return r;
        }
        fs::path from(row.path), to = fs::path(parent) / row.name;
        const std::string from_n = normalized(from), to_n = normalized(to);
        if (from_n == to_n)
        {
            r.ok = true;
            return r;
        }
        if (to_n.rfind(from_n + "/", 0) == 0)
        {
            r.error = "A catalogue cannot be moved into itself.";
            return r;
        }
        std::error_code ec;
        if (fs::exists(to, ec))
        {
            r.error = to.string() + " already exists.";
            return r;
        }
        Lock lock;
        if (!lock.acquire(Paths{row.path}.lock()))
        {
            r.error = "Catalogue \"" + row.name + "\" is open in another window.";
            return r;
        }
        lock.release();
        if (!moveFolder(from, to, r.error))
            return r;
        const CatalogueRow before = row;
        row.path = normalized(to);
        audit(db, Audit::kCatalogueMove, before, {{"to", row.path}});
        if (!CataloguesOps::upsert(db, row))
        {
            r.error = "The folder was moved but the list could not be updated.";
            return r;
        }
        log().information("Catalogue '%s' moved to %s", row.name, row.path);
        r.catalogue = row;
        r.ok = true;
        return r;
    }

    ActionResult Manager::applyRemove(DatabaseManager &db, const CatalogueRow &row)
    {
        ActionResult r;
        r.catalogue = row;
        // Only a folder that is this catalogue is ever emptied. One that is
        // gone, or is something else now, just leaves the list.
        if (sameCatalogueAt(row))
        {
            Paths paths{row.path};
            Lock lock;
            if (!lock.acquire(paths.lock()))
            {
                r.error = "Catalogue \"" + row.name + "\" is open in another window.";
                return r;
            }
            lock.release();
            std::error_code ec;
            const int photos = fs::is_directory(paths.imports(), ec) ? countFiles(paths.imports()) : 0;
            for (const auto &entry : fs::directory_iterator(paths.root, ec))
            {
                if (photos > 0 && entry.path().filename() == paths.imports().filename())
                    continue; // imported photos are never deleted
                std::error_code rm;
                fs::remove_all(entry.path(), rm);
            }
            if (photos > 0)
            {
                r.kept_folder = paths.imports().string();
                r.kept_files = photos;
            }
            else
                fs::remove(paths.root, ec); // nothing of the user's is in it
        }
        CataloguesOps::remove(db, row.id);
        std::string current;
        if (UserSettingsOps::get(db, kCurrentKey, current) && current == row.id)
            UserSettingsOps::remove(db, kCurrentKey);
        if (UserSettingsOps::get(db, kDefaultKey, current) && current == row.id)
            UserSettingsOps::remove(db, kDefaultKey);
        log().information("Catalogue '%s' deleted (%d imported photos kept%s%s)", row.name, r.kept_files,
                          std::string(r.kept_files ? " in " : ""), r.kept_folder);
        audit(db, Audit::kCatalogueDelete, row, {{"kept_files", r.kept_files}, {"kept_folder", r.kept_folder}});
        r.ok = true;
        return r;
    }

    ActionResult Manager::rename(const std::string &id, const std::string &name)
    {
        ActionResult r;
        auto db = appDatabase();
        auto row = db ? CataloguesOps::get(*db, id) : std::nullopt;
        if (!row)
        {
            r.error = "That catalogue is no longer in the list.";
            return r;
        }
        if (!isOpenHere(id))
            return applyRename(*db, *row, name);
        // Checked now so the user hears about it now, done after the restart.
        r.catalogue = *row;
        r.error = Folder::nameProblem(name);
        if (r.error.empty())
            if (auto other = CataloguesOps::getByName(*db, name); other && other->id != id)
                r.error = "There is already a catalogue called \"" + name + "\".";
        std::error_code ec;
        fs::path to = fs::path(row->path).parent_path() / name;
        if (r.error.empty() && fs::exists(to, ec) && !fs::equivalent(row->path, to, ec))
            r.error = to.string() + " already exists.";
        if (!r.error.empty())
            return r;
        UserSettingsOps::upsert(*db, kPendingKey, nlohmann::json{{"op", "rename"}, {"id", id}, {"name", name}, {"actor", Audit::ActorScope::current()}}.dump());
        UserSettingsOps::upsert(*db, kNextKey, id); // and come back to it
        r.ok = r.restart = true;
        return r;
    }

    ActionResult Manager::move(const std::string &id, const std::string &parent)
    {
        ActionResult r;
        auto db = appDatabase();
        auto row = db ? CataloguesOps::get(*db, id) : std::nullopt;
        if (!row)
        {
            r.error = "That catalogue is no longer in the list.";
            return r;
        }
        if (!isOpenHere(id))
            return applyMove(*db, *row, parent);
        r.catalogue = *row;
        std::error_code ec;
        fs::path to = fs::path(parent) / row->name;
        if (parent.empty())
            r.error = "No folder was chosen.";
        else if (normalized(to) == normalized(row->path))
        {
            r.ok = true;
            return r;
        }
        else if (normalized(to).rfind(normalized(row->path) + "/", 0) == 0)
            r.error = "A catalogue cannot be moved into itself.";
        else if (fs::exists(to, ec))
            r.error = to.string() + " already exists.";
        else if (!fs::is_directory(parent, ec))
            r.error = parent + " is not a folder.";
        if (!r.error.empty())
            return r;
        UserSettingsOps::upsert(*db, kPendingKey, nlohmann::json{{"op", "move"}, {"id", id}, {"parent", parent}, {"actor", Audit::ActorScope::current()}}.dump());
        UserSettingsOps::upsert(*db, kNextKey, id); // and come back to it
        r.ok = r.restart = true;
        return r;
    }

    ActionResult Manager::remove(const std::string &id)
    {
        ActionResult r;
        auto db = appDatabase();
        auto row = db ? CataloguesOps::get(*db, id) : std::nullopt;
        if (!row)
        {
            r.error = "That catalogue is no longer in the list.";
            return r;
        }
        if (!isOpenHere(id))
            return applyRemove(*db, *row);
        // What will be left, said now: the answer has to reach the user
        // before the server goes away to do it.
        r.catalogue = *row;
        Paths paths{row->path};
        std::error_code ec;
        r.kept_files = fs::is_directory(paths.imports(), ec) ? countFiles(paths.imports()) : 0;
        if (r.kept_files > 0)
            r.kept_folder = paths.imports().string();
        UserSettingsOps::upsert(*db, kPendingKey, nlohmann::json{{"op", "delete"}, {"id", id}, {"actor", Audit::ActorScope::current()}}.dump());
        r.ok = r.restart = true;
        return r;
    }

    ActionResult Manager::locate(const std::string &id, const std::string &folder)
    {
        ActionResult r;
        auto db = appDatabase();
        auto row = db ? CataloguesOps::get(*db, id) : std::nullopt;
        if (!row)
        {
            r.error = "That catalogue is no longer in the list.";
            return r;
        }
        r.catalogue = *row;
        if (isOpenHere(id))
        {
            r.error = "Catalogue \"" + row->name + "\" is open; there is nothing to locate.";
            return r;
        }
        auto manifest = Folder::readManifest(folder);
        if (!manifest)
        {
            r.error = folder + " does not hold a catalogue.";
            return r;
        }
        if (manifest->id != id)
        {
            r.error = folder + " holds another catalogue (\"" + manifest->name + "\"), not \"" + row->name + "\".";
            return r;
        }
        const CatalogueRow before = *row;
        row->path = normalized(folder);
        // The name is the folder's name: follow a folder renamed in Finder
        // when that name is free, otherwise keep the one in the list.
        const std::string folder_name = fs::path(row->path).filename().string();
        if (folder_name != row->name && Folder::nameProblem(folder_name).empty())
        {
            auto other = CataloguesOps::getByName(*db, folder_name);
            if (!other || other->id == id)
            {
                row->name = folder_name;
                Manifest updated = *manifest;
                updated.name = folder_name;
                std::string ignored;
                Folder::writeManifest(row->path, updated, ignored);
            }
        }
        if (!CataloguesOps::upsert(*db, *row))
        {
            r.error = "Could not record where the catalogue is.";
            return r;
        }
        log().information("Catalogue '%s' located at %s", row->name, row->path);
        audit(*db, Audit::kCatalogueLocate, before, {{"to", row->path}, {"to_name", row->name}});
        r.catalogue = *row;
        r.ok = true;
        // The one this server was meant to open: open it now.
        Status st = status();
        if (!st.open && st.catalogue.id == id)
        {
            UserSettingsOps::upsert(*db, kNextKey, id);
            r.restart = true;
        }
        return r;
    }

    std::string Manager::applyPending(DatabaseManager &db)
    {
        std::string text;
        if (!UserSettingsOps::get(db, kPendingKey, text) || text.empty())
            return "";
        UserSettingsOps::remove(db, kPendingKey); // once, whatever comes of it
        nlohmann::json j = nlohmann::json::parse(text, nullptr, false);
        if (!j.is_object())
            return "";
        const std::string op = j.value("op", std::string()), id = j.value("id", std::string());
        auto row = CataloguesOps::get(db, id);
        if (!row)
            return "";
        // Done now, asked for before the restart: the trail names who asked.
        Audit::ActorScope who(j.value("actor", std::string()));
        ActionResult r;
        if (op == "rename")
            r = applyRename(db, *row, j.value("name", std::string()));
        else if (op == "move")
            r = applyMove(db, *row, j.value("parent", std::string()));
        else if (op == "delete")
            r = applyRemove(db, *row);
        else
            return "";
        if (r.ok)
            return "";
        log().warning("Catalogue %s of '%s' failed: %s", op, row->name, r.error);
        return r.error;
    }

    void Manager::rebase(DatabaseManager &catalogue_db)
    {
        const std::string now_root = normalized(paths().root);
        UserSettingsOps::ensureTable(catalogue_db);
        std::string was_root;
        const bool known = UserSettingsOps::get(catalogue_db, kRootKey, was_root) && !was_root.empty();
        if (known && was_root != now_root)
        {
            // Every stored path under the old root, onto the new one.
            static const char *kColumns[][2] = {{"thumbnail_cache", "cached_path"}, {"preview_cache", "cached_path"}};
            std::string from = was_root + "/", to = now_root + "/";
            for (const auto &tc : kColumns)
            {
                try
                {
                    auto lease = catalogue_db.acquireSessionLease();
                    Poco::Data::Statement stmt(lease.get());
                    std::string a = to, b = from, c = from, d = from;
                    stmt << std::string("UPDATE ") + tc[0] + " SET " + tc[1] + " = ? || substr(" + tc[1] +
                                ", length(?) + 1) WHERE substr(" + tc[1] + ", 1, length(?)) = ?",
                        Poco::Data::Keywords::use(a), Poco::Data::Keywords::use(b), Poco::Data::Keywords::use(c),
                        Poco::Data::Keywords::use(d), Poco::Data::Keywords::now;
                }
                catch (const std::exception &e)
                {
                    log().warning("Could not carry %s over to the catalogue's new place: %s", std::string(tc[0]), std::string(e.what()));
                }
            }
            // Its own locations are re-pointed once the files service is up;
            // an older move still waiting keeps its starting point.
            std::string pending_from;
            if (!UserSettingsOps::get(catalogue_db, kPreviousRootKey, pending_from) || pending_from.empty())
                UserSettingsOps::upsert(catalogue_db, kPreviousRootKey, was_root);
            log().information("Catalogue moved from %s to %s; stored paths follow", was_root, now_root);
        }
        if (!known || was_root != now_root)
            UserSettingsOps::upsert(catalogue_db, kRootKey, now_root);
    }
}
