#include "database/catalogues_ops.hpp"
#include "database/database_manager.hpp"
#include "database/sql_constants.hpp"
#include <Poco/Data/RecordSet.h>
#include <Poco/Data/Session.h>
#include <Poco/Data/Statement.h>
#include <algorithm>
#include <cctype>

namespace MediaDedup
{
    using Poco::Data::Keywords::now;
    using Poco::Data::Keywords::use;

    bool CataloguesOps::ensureTable(DatabaseManager &db)
    {
        return db.ensureTableExists("catalogues", SQL::kCreateCataloguesTable);
    }

    bool CataloguesOps::upsert(DatabaseManager &db, const CatalogueRow &row)
    {
        try
        {
            auto lease = db.acquireSessionLease();
            Poco::Data::Statement stmt(lease.get());
            std::string id = row.id, name = row.name, path = row.path;
            Poco::Int64 created = row.created_at, opened = row.last_opened_at;
            stmt << std::string(SQL::kUpsertCatalogue), use(id), use(name), use(path), use(created), use(opened), now;
            return true;
        }
        catch (...)
        {
            return false;
        }
    }

    bool CataloguesOps::remove(DatabaseManager &db, const std::string &id)
    {
        try
        {
            auto lease = db.acquireSessionLease();
            Poco::Data::Statement stmt(lease.get());
            std::string copy = id;
            stmt << std::string(SQL::kDeleteCatalogue), use(copy), now;
            return true;
        }
        catch (...)
        {
            return false;
        }
    }

    std::vector<CatalogueRow> CataloguesOps::list(DatabaseManager &db)
    {
        std::vector<CatalogueRow> out;
        try
        {
            auto lease = db.acquireSessionLease();
            Poco::Data::Statement stmt(lease.get());
            stmt << std::string(SQL::kSelectCatalogues), now;
            Poco::Data::RecordSet rs(stmt);
            for (bool more = rs.moveFirst(); more; more = rs.moveNext())
            {
                CatalogueRow r;
                r.id = rs[0].convert<std::string>();
                r.name = rs[1].convert<std::string>();
                r.path = rs[2].convert<std::string>();
                r.created_at = rs[3].convert<Poco::Int64>();
                r.last_opened_at = rs[4].convert<Poco::Int64>();
                out.push_back(std::move(r));
            }
        }
        catch (...)
        {
        }
        return out;
    }

    std::optional<CatalogueRow> CataloguesOps::get(DatabaseManager &db, const std::string &id)
    {
        for (auto &row : list(db))
            if (row.id == id)
                return row;
        return std::nullopt;
    }

    std::optional<CatalogueRow> CataloguesOps::getByName(DatabaseManager &db, const std::string &name)
    {
        auto lower = [](std::string s) {
            std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            return s;
        };
        const std::string wanted = lower(name);
        for (auto &row : list(db))
            if (lower(row.name) == wanted)
                return row;
        return std::nullopt;
    }
}
