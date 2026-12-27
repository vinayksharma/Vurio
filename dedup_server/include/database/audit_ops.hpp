#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace Poco { namespace Data { class Session; } }

namespace MediaDedup
{
    class DatabaseManager;

    // AUDIT-1: one thing that was done to the library. `event` names it
    // ("eject", "restore"; add more as they are audited), `file_path` is
    // the file's path before the event, `detail` a JSON object of whatever
    // else that event has to say, and `actor` who asked (the client's
    // address today; empty when the server acted on its own).
    struct AuditEvent
    {
        int64_t id = 0;
        std::string event;
        int file_id = 0; // 0: not about one file
        std::string file_path;
        std::string detail = "{}";
        std::string actor;
        std::string occurred_at; // UTC, ISO 8601 "YYYY-MM-DDTHH:MM:SSZ"; set by the database
    };

    namespace Audit
    {
        // In a catalogue's own trail. An eject or restore of a whole
        // category says which in detail.category ("errored", "ignored").
        inline constexpr const char *kEject = "eject";
        inline constexpr const char *kRestore = "restore";
        inline constexpr const char *kPurge = "purge";               // a file's records removed from the catalogue
        inline constexpr const char *kExport = "export";             // a file written to the user's folder
        inline constexpr const char *kEdit = "edit";                 // a photograph's chain committed
        inline constexpr const char *kEditsRoot = "edits.root";      // a location's edits folder changed
        inline constexpr const char *kAdd = "catalogue.add";         // photographs imported or linked
        inline constexpr const char *kLocationAdd = "location.add";
        inline constexpr const char *kLocationRemove = "location.remove";
        inline constexpr const char *kLocationMove = "location.move";
        inline constexpr const char *kFileRelink = "file.relink";    // a missing file found again by the user
        inline constexpr const char *kRecipeSave = "recipe.save";
        inline constexpr const char *kRecipeUpdate = "recipe.update";
        inline constexpr const char *kRecipeDelete = "recipe.delete";
        inline constexpr const char *kRecipeArchive = "recipe.archive";
        inline constexpr const char *kRecipeImport = "recipe.import";
        // In the app's trail (the app database): they are about a catalogue
        // as a whole and must outlive it.
        inline constexpr const char *kCatalogueCreate = "catalogue.create";
        inline constexpr const char *kCatalogueOpen = "catalogue.open";
        inline constexpr const char *kCatalogueDefault = "catalogue.default";
        inline constexpr const char *kCatalogueRename = "catalogue.rename";
        inline constexpr const char *kCatalogueMove = "catalogue.move";
        inline constexpr const char *kCatalogueDelete = "catalogue.delete";
        inline constexpr const char *kCatalogueLocate = "catalogue.locate";

        // Who is asking, for everything recorded on this thread while the
        // scope lives: a request handler opens one, and code far below it
        // (the adjustment store, the catalogue manager) need not be handed
        // the actor. An event that names its own actor keeps it.
        class ActorScope
        {
        public:
            explicit ActorScope(std::string actor);
            ~ActorScope();
            ActorScope(const ActorScope &) = delete;
            ActorScope &operator=(const ActorScope &) = delete;
            // "" outside any scope: the server acted on its own.
            static const std::string &current();

        private:
            std::string previous_;
        };
    }

    // The audit trail (audit_events). Rows are only added, never changed.
    class AuditOps
    {
    public:
        static bool ensureTable(DatabaseManager &db);

        // Never throws: a trail that cannot be written must not fail the
        // act it records. The Session form joins the caller's transaction.
        static bool record(Poco::Data::Session &sess, const AuditEvent &event);
        static bool record(DatabaseManager &db, const AuditEvent &event);

        // One call for the usual case: `detail_json` is a dumped JSON object.
        static bool record(DatabaseManager &db, const char *event, const std::string &file_path,
                           const std::string &detail_json = "{}", int file_id = 0);

        // Newest first; `event` empty lists every kind. `before_id` > 0
        // continues below that row (the next page).
        static std::vector<AuditEvent> list(DatabaseManager &db, const std::string &event = "", int limit = 100,
                                            int64_t before_id = 0);
        // How many rows `list` would give with no limit, and the kinds of
        // event the trail holds (for the filter).
        static int64_t count(DatabaseManager &db, const std::string &event = "");
        static std::vector<std::string> kinds(DatabaseManager &db);
    };
}
