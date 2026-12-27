#include "database/audit_ops.hpp"
#include "database/database_manager.hpp"
#include "database/sql_constants.hpp"
#include <Poco/Data/Session.h>
#include <Poco/Data/Statement.h>
#include <Poco/Data/RecordSet.h>
#include <Poco/Logger.h>

namespace MediaDedup
{
    using namespace Poco::Data;

    namespace
    {
        thread_local std::string t_actor;
    }

    Audit::ActorScope::ActorScope(std::string actor) : previous_(std::move(t_actor))
    {
        t_actor = std::move(actor);
    }

    Audit::ActorScope::~ActorScope()
    {
        t_actor = std::move(previous_);
    }

    const std::string &Audit::ActorScope::current()
    {
        return t_actor;
    }

    bool AuditOps::ensureTable(DatabaseManager &db)
    {
        if (!db.ensureTableExists("audit_events", SQL::kCreateAuditEventsTable))
            return false;
        try
        {
            auto lease = db.acquireSessionLease();
            Session &sess = lease.get();
            sess << std::string(SQL::kCreateAuditEventsIndexEvent), Keywords::now;
            sess << std::string(SQL::kCreateAuditEventsIndexFile), Keywords::now;
        }
        catch (const std::exception &e)
        {
            Poco::Logger::get("AuditOps").warning("Failed to create audit index: " + std::string(e.what()));
        }
        return true;
    }

    bool AuditOps::record(Session &sess, const AuditEvent &event)
    {
        try
        {
            std::string name = event.event;
            Poco::Nullable<int> file_id;
            if (event.file_id > 0)
                file_id = event.file_id;
            std::string path = event.file_path;
            std::string detail = event.detail.empty() ? std::string("{}") : event.detail;
            std::string actor = event.actor.empty() ? Audit::ActorScope::current() : event.actor;
            sess << std::string(SQL::kInsertAuditEvent),
                Keywords::use(name), Keywords::use(file_id), Keywords::use(path),
                Keywords::use(detail), Keywords::use(actor), Keywords::now;
            return true;
        }
        catch (const std::exception &e)
        {
            Poco::Logger::get("AuditOps").warning("Audit event not recorded (" + event.event + "): " + std::string(e.what()));
            return false;
        }
    }

    bool AuditOps::record(DatabaseManager &db, const AuditEvent &event)
    {
        try
        {
            auto lease = db.acquireSessionLease();
            return record(lease.get(), event);
        }
        catch (...)
        {
            return false;
        }
    }

    bool AuditOps::record(DatabaseManager &db, const char *event, const std::string &file_path,
                          const std::string &detail_json, int file_id)
    {
        AuditEvent e;
        e.event = event;
        e.file_path = file_path;
        e.detail = detail_json;
        e.file_id = file_id;
        return record(db, e);
    }

    int64_t AuditOps::count(DatabaseManager &db, const std::string &event)
    {
        int64_t n = 0;
        try
        {
            auto lease = db.acquireSessionLease();
            Session &sess = lease.get();
            std::string name = event;
            if (name.empty())
                sess << "SELECT COUNT(*) FROM audit_events", Keywords::into(n), Keywords::now;
            else
                sess << "SELECT COUNT(*) FROM audit_events WHERE event = ?", Keywords::into(n), Keywords::use(name), Keywords::now;
        }
        catch (const std::exception &e)
        {
            Poco::Logger::get("AuditOps").error("Failed to count audit events: " + std::string(e.what()));
        }
        return n;
    }

    std::vector<std::string> AuditOps::kinds(DatabaseManager &db)
    {
        std::vector<std::string> out;
        try
        {
            auto lease = db.acquireSessionLease();
            Session &sess = lease.get();
            sess << "SELECT DISTINCT event FROM audit_events ORDER BY event", Keywords::into(out), Keywords::now;
        }
        catch (const std::exception &e)
        {
            Poco::Logger::get("AuditOps").error("Failed to list audit event kinds: " + std::string(e.what()));
        }
        return out;
    }

    std::vector<AuditEvent> AuditOps::list(DatabaseManager &db, const std::string &event, int limit, int64_t before_id)
    {
        std::vector<AuditEvent> out;
        try
        {
            auto lease = db.acquireSessionLease();
            Session &sess = lease.get();
            Statement stmt(sess);
            std::string name = event;
            std::string sql = "SELECT id, event, COALESCE(file_id, 0), file_path, detail, actor, occurred_at FROM audit_events";
            std::string where;
            if (!name.empty())
                where = " WHERE event = ?";
            if (before_id > 0)
                where += std::string(where.empty() ? " WHERE" : " AND") + " id < ?";
            sql += where + " ORDER BY id DESC LIMIT ?";
            stmt << sql;
            if (!name.empty())
                stmt, Keywords::use(name);
            if (before_id > 0)
                stmt, Keywords::use(before_id);
            stmt, Keywords::use(limit);
            stmt.execute();
            RecordSet rs(stmt);
            for (auto &row : rs)
            {
                AuditEvent e;
                e.id = row[0].convert<int64_t>();
                e.event = row[1].convert<std::string>();
                e.file_id = row[2].convert<int>();
                e.file_path = row[3].convert<std::string>();
                e.detail = row[4].convert<std::string>();
                e.actor = row[5].convert<std::string>();
                if (!row[6].isEmpty())
                {
                    // One form for every reader. The column comes back as
                    // "YYYY-MM-DD HH:MM:SS" or already as ISO 8601,
                    // depending on how the driver types it.
                    e.occurred_at = row[6].convert<std::string>();
                    if (e.occurred_at.size() == 19 && e.occurred_at[10] == ' ')
                    {
                        e.occurred_at[10] = 'T';
                        e.occurred_at += 'Z';
                    }
                }
                out.push_back(std::move(e));
            }
        }
        catch (const std::exception &e)
        {
            Poco::Logger::get("AuditOps").error("Failed to list audit events: " + std::string(e.what()));
        }
        return out;
    }
}
