#pragma once

#include <string>
#include <vector>
#include <optional>

namespace Poco { namespace Data { class Session; } }

namespace MediaDedup
{
    class DatabaseManager;

    struct EjectedFileHistory {
        int file_id;
        std::string ejected_path;
        std::string original_file_path;
        std::string original_relative_path;
        std::string original_location_key;
        std::string ejected_at;
    };

    // EJECT-FOLD-1/2: an ejected photo, the day the day view shows it on,
    // and whether it is folded into that day's tile.
    struct FoldedEjected {
        int file_id = 0;
        std::string ejected_path;
        std::string day; // "YYYY-MM-DD"
        bool folded = false;
    };

    class EjectedFilesOps
    {
    public:
        // Also ensures the audit trail (AUDIT-1), which every eject writes to.
        static bool ensureTable(DatabaseManager &db);

        // EJECT-FOLD-2: every ejected photo of the day view with its fold
        // state. A photo is folded if it was folded by hand, or if
        // `auto_fold` is set and `after_hours` have passed since it was last
        // unfolded by hand (since its eject when never unfolded; 0: at once).
        static std::vector<FoldedEjected> foldStates(DatabaseManager &db, bool auto_fold, int after_hours);

        // The folded ones of foldStates().
        static std::vector<FoldedEjected> folded(DatabaseManager &db, int after_hours, bool auto_fold = true);

        // EJECT-FOLD-2: folds (manual_fold set) or unfolds (manual_fold
        // cleared, the delay counted from now) the given ejected photos.
        // Returns how many rows were changed, -1 on a database error.
        static int setFolded(DatabaseManager &db, const std::vector<int> &file_ids, bool folded);
        
        static bool insert(DatabaseManager &db, const EjectedFileHistory &history);
        static bool insert(Poco::Data::Session &sess, const EjectedFileHistory &history);
        
        static std::optional<EjectedFileHistory> getByEjectedPath(DatabaseManager &db, const std::string &ejected_path);
        static std::optional<EjectedFileHistory> getByOriginalPath(DatabaseManager &db, const std::string &original_path);
        static std::vector<EjectedFileHistory> getByLocationKey(DatabaseManager &db, const std::string &location_key);
        static std::vector<EjectedFileHistory> getAll(DatabaseManager &db);
        static bool hasAny(DatabaseManager &db);
        
        static bool deleteByEjectedPath(DatabaseManager &db, const std::string &ejected_path);
        static bool deleteByEjectedPath(Poco::Data::Session &sess, const std::string &ejected_path);

        static bool deleteAll(DatabaseManager &db);

        // Remaps ejected-file history rows from one media location root to another
        // (used when a location's path changes). Rewrites the old_root prefix to
        // new_root in ejected_path and original_file_path, and updates
        // original_location_key. Returns the number of rows updated.
        static int remapLocation(DatabaseManager &db,
                                 const std::string &old_location_key,
                                 const std::string &new_location_key,
                                 const std::string &old_root,
                                 const std::string &new_root);
    };
}
