#pragma once

// CAT-4 (docs/todo_catalogue.md §6): what a drop onto the app does.
//
// Import copies every photo into <catalogue>/vurio/<yyyy-mm-dd>/, the day
// being the one the photo was taken (or, without one, the day the file was
// created). The originals are never touched, and a dropped folder's own
// structure is not kept.
//
// Link leaves the photos where they are. A file gets a symbolic link in
// <catalogue>/linked/, which is scanned like any other location, so a linked
// photo is in the catalogue under the link's path and its edits stay inside
// the catalogue. A folder becomes a location of its own.
//
// Both work on the folder alone; the caller starts the scan.

#include "catalogue/catalogue.hpp"
#include <functional>
#include <set>
#include <string>
#include <vector>

namespace MediaDedup::Catalogue
{
    struct AddOptions
    {
        // Lowercase, without the dot. Anything else is skipped and listed.
        std::set<std::string> extensions;
        // The day a photo was taken as "yyyy-mm-dd"; empty when unknown.
        std::function<std::string(const std::string &file)> capture_day;
    };

    struct AddResult
    {
        int imported = 0;        // copied into the catalogue
        int linked = 0;          // files linked
        int already = 0;         // the same photo was there already
        std::vector<std::string> folders;  // link: folders to scan as locations
        std::vector<std::string> skipped;  // not a kind of file the catalogue takes
        std::vector<std::string> failed;   // "path: reason"
    };

    class Importer
    {
    public:
        static AddResult import(const Paths &paths, const std::vector<std::string> &dropped, const AddOptions &options);
        static AddResult link(const Paths &paths, const std::vector<std::string> &dropped, const AddOptions &options);

        // "2026:12:19 10:11:12" (EXIF) → "2026-12-19"; "" when it is not a date.
        static std::string dayFromExif(const std::string &exif_datetime);
        // The day the file was created, local time.
        static std::string dayFromFile(const std::filesystem::path &file);
    };
}
