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
        std::string occurred_at; // UTC "YYYY-MM-DD HH:MM:SS", set by the database
    };

    namespace Audit
    {
        inline constexpr const char *kEject = "eject";
        inline constexpr const char *kRestore = "restore";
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

        // Newest first; `event` empty lists every kind.
        static std::vector<AuditEvent> list(DatabaseManager &db, const std::string &event = "", int limit = 100);
    };
}
