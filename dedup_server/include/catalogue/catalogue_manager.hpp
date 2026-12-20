#pragma once

// CAT-1 (docs/todo_catalogue.md): which catalogue this server runs on.
//
// A server opens exactly one catalogue for its whole life. start() picks it
// (the one asked for, else the last one used, else `default`, created on a
// first launch), locks it, and publishes where its database and caches are.
// A catalogue that cannot be opened — its folder is gone, it is not the
// catalogue the app remembers, another window has it — does not stop the
// server: it runs on an empty stand-in so the app can come up, say what is
// wrong and offer to locate the folder (status().problem).

#include "catalogue/catalogue.hpp"
#include "database/catalogues_ops.hpp"
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace MediaDedup
{
    class DatabaseManager;
}

namespace MediaDedup::Catalogue
{
    enum class Problem
    {
        None,
        Unknown,       // asked for a catalogue the app has no record of
        Missing,       // its folder is not there
        NotACatalogue, // the folder is there but holds no catalogue
        WrongCatalogue, // the folder holds a different catalogue
        InUse,         // another server has it open
        Unusable,      // could not be created or prepared (see detail)
    };

    const char *toString(Problem problem);

    struct Status
    {
        bool open = false;     // false: running on the stand-in
        Problem problem = Problem::None;
        CatalogueRow catalogue; // the one opened, or the one that could not be
        std::string detail;    // a sentence for the user when !open
        // CAT-2: something the user asked for before the restart did not
        // work out (a move that failed, …). Shown once.
        std::string notice;
    };

    // CAT-2: a catalogue as the Catalogue menu lists it.
    struct Listed
    {
        CatalogueRow row;
        bool current = false;   // the one this server has open
        bool available = false;
        bool is_default = false; // its folder is there and is this catalogue
    };

    struct ActionResult
    {
        bool ok = false;
        std::string error;
        CatalogueRow catalogue;
        // The change takes effect when the server starts again; the caller
        // answers its client and then asks for the restart.
        bool restart = false;
        // Delete: the folder that still holds imported photos, and how many.
        std::string kept_folder;
        int kept_files = 0;
    };

    struct CreateResult
    {
        bool ok = false;
        std::string error;
        CatalogueRow catalogue;
    };

    class Manager
    {
    public:
        static constexpr const char *kCurrentKey = "catalogue.current";
        // The catalogue a launch opens. Opening another one is for that
        // session: kNextKey names it across the one restart it takes.
        static constexpr const char *kDefaultKey = "catalogue.default";
        static constexpr const char *kNextKey = "catalogue.next";
        static constexpr const char *kDefaultName = "default";

        static Manager &instance();

        // `requested`: a catalogue's name, id or folder; empty for the usual
        // choice. Always leaves the server with usable paths().
        Status start(std::shared_ptr<DatabaseManager> app_db, const std::string &requested);
        // Releases the lock and removes the stand-in. Safe to call twice.
        void shutdown();

        Status status() const;
        Paths paths() const;
        std::shared_ptr<DatabaseManager> appDatabase() const;

        // A new, empty catalogue named `name` in <parent>/<name>; the default
        // parent when `parent` is empty. Registered, not opened.
        CreateResult create(const std::string &name, const std::string &parent);

        // CAT-2. What happens to the open catalogue happens at the next
        // start (result.restart): its database has to be closed first.
        std::vector<Listed> list() const;
        ActionResult select(const std::string &id);                            // open it next
        ActionResult setDefault(const std::string &id);                        // open it at every launch
        std::string defaultId() const;
        ActionResult rename(const std::string &id, const std::string &name);   // and its folder
        ActionResult move(const std::string &id, const std::string &parent);   // to <parent>/<name>
        // Everything of the catalogue goes except the photos imported into
        // it: vurio/ and what is in it are never deleted.
        ActionResult remove(const std::string &id);
        // The catalogue's folder is now `folder` (the user moved it).
        ActionResult locate(const std::string &id, const std::string &folder);

        // Once the catalogue's database is open: paths stored in it are
        // absolute, so a catalogue that sits somewhere else than last time
        // (moved, renamed, located) has them rewritten to where it is now.
        void rebase(DatabaseManager &catalogue_db);
        static constexpr const char *kRootKey = "catalogue.root";
        static constexpr const char *kPendingKey = "catalogue.pending";
        // In the catalogue's database: where it was before it moved, until
        // its own locations (imports, links) have been re-pointed.
        static constexpr const char *kPreviousRootKey = "catalogue.root.previous";

    private:
        Manager() = default;
        Status open(const CatalogueRow &row);
        void useScratch();
        bool isOpenHere(const std::string &id) const;
        std::string applyPending(DatabaseManager &db);
        ActionResult applyRename(DatabaseManager &db, CatalogueRow row, const std::string &name);
        ActionResult applyMove(DatabaseManager &db, CatalogueRow row, const std::string &parent);
        ActionResult applyRemove(DatabaseManager &db, const CatalogueRow &row);

        mutable std::mutex mutex_;
        std::shared_ptr<DatabaseManager> app_db_;
        Status status_;
        Paths paths_;
        Lock lock_;
        std::filesystem::path scratch_;
    };
}
