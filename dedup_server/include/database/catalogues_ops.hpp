#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace MediaDedup
{
    class DatabaseManager;

    // CAT-1: one row per catalogue the app knows, in the app database.
    struct CatalogueRow
    {
        std::string id;
        std::string name;
        std::string path; // the catalogue's folder
        std::int64_t created_at = 0;
        std::int64_t last_opened_at = 0;
    };

    class CataloguesOps
    {
    public:
        static bool ensureTable(DatabaseManager &db);
        // Insert, or update name/path/last_opened_at of the row with this id.
        // False when the name is taken by another catalogue.
        static bool upsert(DatabaseManager &db, const CatalogueRow &row);
        static bool remove(DatabaseManager &db, const std::string &id);
        // Most recently opened first.
        static std::vector<CatalogueRow> list(DatabaseManager &db);
        static std::optional<CatalogueRow> get(DatabaseManager &db, const std::string &id);
        static std::optional<CatalogueRow> getByName(DatabaseManager &db, const std::string &name);
    };
}
