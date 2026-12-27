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
            std::string actor = event.actor;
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

    std::vector<AuditEvent> AuditOps::list(DatabaseManager &db, const std::string &event, int limit)
    {
        std::vector<AuditEvent> out;
        try
        {
            auto lease = db.acquireSessionLease();
            Session &sess = lease.get();
            Statement stmt(sess);
            std::string name = event;
            std::string sql = "SELECT id, event, COALESCE(file_id, 0), file_path, detail, actor, occurred_at FROM audit_events";
            if (!name.empty())
                sql += " WHERE event = ?";
            sql += " ORDER BY id DESC LIMIT ?";
            stmt << sql;
            if (!name.empty())
                stmt, Keywords::use(name);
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
                    e.occurred_at = row[6].convert<std::string>();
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
