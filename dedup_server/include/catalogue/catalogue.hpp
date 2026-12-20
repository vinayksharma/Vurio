#pragma once

// CAT-1 (docs/todo_catalogue.md): a catalogue is one folder that holds a
// library's database, its caches and the photos imported into it. This file
// is the folder itself: where things live in it, its manifest, its lock.
// Which catalogue a server opens is CatalogueManager's business.

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>

namespace MediaDedup::Catalogue
{
    // The app's own folder: what belongs to the app, not to one catalogue.
    //   <home>/app.db        the catalogue list, recipes, app-wide settings
    //   <home>/scratch/<pid> the stand-in a server runs on when its
    //                        catalogue cannot be opened
    // <home> is ~/.vurio, or $VURIO_APP_HOME (tests, isolated dev runs).
    struct AppHome
    {
        static std::filesystem::path dir();
        static std::filesystem::path databasePath();
        static std::filesystem::path scratchRoot();
        // Where a new catalogue goes unless the user picks another place:
        // ~/Pictures/Vurio, or <home>/catalogues when the home is overridden.
        static std::filesystem::path defaultCataloguesParent();
    };

    // Everything inside a catalogue folder.
    struct Paths
    {
        std::filesystem::path root;

        std::filesystem::path manifest() const { return root / "catalogue.json"; }
        std::filesystem::path lock() const { return root / ".lock"; }
        std::filesystem::path database() const { return root / "catalogue.db"; }
        std::filesystem::path cache() const { return root / "cache"; }
        std::filesystem::path thumbnails() const { return cache() / "thumbnails"; }
        std::filesystem::path previews() const { return cache() / "previews"; }
        std::filesystem::path fullres() const { return cache() / "fullres"; }
        // Edits waiting for a location that could not be written to (ADJ-1).
        std::filesystem::path pendingEdits() const { return root / "pending_edits"; }
        // Imported photos, one folder per day (CAT-4). Never deleted by us.
        std::filesystem::path imports() const { return root / "vurio"; }
        // Linked photos (CAT-4): one symbolic link per photo that stays
        // where it is, scanned like any location. Their edit files sit
        // beside the links.
        std::filesystem::path linked() const { return root / "linked"; }
    };

    struct Manifest
    {
        static constexpr const char *kFormat = "vurio-catalogue";
        static constexpr int kVersion = 1;

        std::string id; // survives a rename or a move; how a folder is recognised
        std::string name;
        int version = kVersion;
        std::int64_t created_at = 0;
    };

    class Folder
    {
    public:
        // Empty when `name` can be a catalogue (and so a folder) name,
        // otherwise what is wrong with it, as a sentence for the user.
        static std::string nameProblem(const std::string &name);

        static std::optional<Manifest> readManifest(const std::filesystem::path &root);
        static bool writeManifest(const std::filesystem::path &root, const Manifest &manifest, std::string &error);

        // Makes `root` a new, empty catalogue. The folder may exist but must
        // be empty; a folder that already holds anything is refused.
        static bool create(const std::filesystem::path &root, const std::string &name, Manifest &out, std::string &error);

        // The working folders of an opened catalogue; caches are kept out of
        // Time Machine (they are rebuilt on demand).
        static bool prepare(const Paths &paths, std::string &error);

        static std::string newId();
    };

    // One server per catalogue: an exclusive advisory lock on <root>/.lock,
    // held for as long as this object lives. The kernel drops it when the
    // process dies, so a crash never leaves a catalogue locked.
    class Lock
    {
    public:
        Lock() = default;
        ~Lock();
        Lock(const Lock &) = delete;
        Lock &operator=(const Lock &) = delete;

        bool acquire(const std::filesystem::path &file);
        void release();
        bool held() const { return fd_ >= 0; }

    private:
        int fd_ = -1;
    };
}
