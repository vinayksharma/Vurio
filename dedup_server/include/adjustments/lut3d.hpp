#pragma once

// CATCHUP-7 / CAP-1d "colour": a 3D colour lookup table, read from a
// `.cube` file, and the library of them a chain's LUT steps name. The
// lookup's formula is in spec/pipeline/v1/rendering.md; test_lut.cpp pins
// the reader and the lookup.

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <nlohmann/json.hpp>
#include <set>
#include <opencv2/core.hpp>
#include <string>
#include <vector>

namespace MediaDedup
{
    class DatabaseManager;
}

namespace MediaDedup::Adjustments
{
    struct Lut3D
    {
        // Edge lengths this build reads. 65 is the largest in common use
        // (3.3 MB as stored); a larger table is refused, not thinned.
        static constexpr int kMinSize = 2;
        static constexpr int kMaxSize = 65;

        int size = 0;                     // N: the table is N × N × N
        float domain_min[3] = {0, 0, 0};  // R, G, B: the input that reads the first entry
        float domain_max[3] = {1, 1, 1};  // … and the last
        std::string title;                // the file's TITLE; not part of the id
        // N³ entries of R, G, B. Entry (r, g, b) is at ((b·N + g)·N + r)·3:
        // red changes fastest, as a `.cube` file lists them.
        std::vector<float> table;

        // ---- the `.cube` file (Adobe's Cube LUT specification 1.0) ----
        // Read: `#` comments, TITLE "…", LUT_3D_SIZE N, DOMAIN_MIN r g b,
        // DOMAIN_MAX r g b, then N³ lines of three numbers. Other keyword
        // lines are passed over (LUT_3D_INPUT_RANGE lo hi, as some tools
        // write, sets the domain of all three channels). Refused, with the
        // reason and the line: a 1D table (LUT_1D_SIZE), no size, a size
        // outside kMinSize..kMaxSize, a data line that is not three
        // numbers, a number that is not finite, too few or too many
        // entries, a domain whose maximum is not above its minimum.
        static std::shared_ptr<const Lut3D> parseCube(const std::string &text, std::string &error);
        // The same table as `.cube` text: the size, the domain when it is
        // not 0..1, and each entry with nine significant digits, which a
        // float survives exactly. parseCube(toCube()) has the same id.
        std::string toCube() const;

        // What a step calls the table by: the SHA-256, in hex, of the
        // size, the domain and the entries as stored (little-endian
        // 32-bit floats). The same numbers give the same id wherever and
        // however the file was written; the title does not count.
        std::string id() const;

        // The table that changes nothing.
        static Lut3D identity(int size);
        // Every entry within `tolerance` of the identity's.
        bool isIdentity(float tolerance = 1e-6f) const;

        // The lookup, in place, on CV_32FC3 pixels in B, G, R order (the
        // engine's) holding encoded values. Per pixel, with v its R, G, B:
        //   t_c = clip01((v_c − min_c) / (max_c − min_c)) · (N − 1)
        //   i_c = min(floor(t_c), N − 2),  f_c = t_c − i_c
        //   out = Σ over the 8 corners (i_r + a, i_g + b, i_b + c), a, b, c
        //         in {0, 1}, of the entry there times the product of
        //         f_c or (1 − f_c)                       (trilinear)
        // The input is clipped to the domain; the output is whatever the
        // table holds, which may lie outside 0..1.
        void apply(cv::Mat &bgr32f) const;
        // One colour, R, G, B in and out. The same arithmetic as `apply`.
        void lookup(const float rgb_in[3], float rgb_out[3]) const;
    };

    // The tables the running server can render with, by id. A table is
    // looked for in memory first, then asked of the loader (the server's:
    // the `luts` table kept beside the recipes) and kept. A step whose table is
    // nowhere changes nothing.
    class LutLibrary
    {
    public:
        using Loader = std::function<std::shared_ptr<const Lut3D>(const std::string &id)>;

        static LutLibrary &instance();

        void configure(Loader loader);
        void reset(); // forgets the loader and every table

        std::shared_ptr<const Lut3D> find(const std::string &id);
        // Makes a table known without a loader (tests, a table just
        // imported). Returns its id.
        std::string put(std::shared_ptr<const Lut3D> lut);
        void forget(const std::string &id);

    private:
        static constexpr size_t kKept = 12; // tables held in memory at once
        std::mutex mutex_;
        Loader loader_;
        std::map<std::string, std::shared_ptr<const Lut3D>> tables_;
        std::vector<std::string> order_; // least recently used first
        void keep(const std::string &id, std::shared_ptr<const Lut3D> lut);
    };

    // What the library says about a table without handing it over.
    struct LutInfo
    {
        std::string id;
        std::string name;
        int size = 0;
        int64_t created_at = 0; // seconds since 1970
    };

    // The tables the app keeps, beside its recipes: rows of `luts` (id,
    // name, size, domain, the entries as little-endian 32-bit floats). A table is stored once,
    // under its id: adding the same numbers again finds the row that is
    // there and leaves its name alone. LutLibrary reads through this.
    class LutStore
    {
    public:
        static LutStore &instance();
        // Called with a table's id after it was added or removed, outside
        // any lock: what was rendered with or without it is out of date.
        void onChange(std::function<void(const std::string &id)> listener);

        // Creates the table when it is missing and makes this store what
        // LutLibrary loads from.
        void initialize(std::shared_ptr<MediaDedup::DatabaseManager> db);
        void reset();
        bool isInitialized() const;

        enum class Outcome { Ok, Invalid, NotFound, Internal };

        // `name` empty: the file's TITLE, or "LUT " and the id's first 8
        // characters. Invalid with the reader's reason when the text is
        // not a 3D `.cube` table.
        Outcome addCube(const std::string &cube_text, const std::string &name, LutInfo &out, std::string &error);
        Outcome add(const std::shared_ptr<const Lut3D> &lut, const std::string &name, LutInfo &out, std::string &error);
        std::vector<LutInfo> list() const; // by name, then id
        bool info(const std::string &id, LutInfo &out) const;
        std::shared_ptr<const Lut3D> load(const std::string &id) const;
        // Steps that name the table render as if they were not there.
        Outcome remove(const std::string &id);

    private:
        mutable std::mutex mutex_;
        std::shared_ptr<MediaDedup::DatabaseManager> db_;
        std::function<void(const std::string &id)> listener_;
        void changed(const std::string &id) const;
        std::shared_ptr<MediaDedup::DatabaseManager> db() const;
    };

    // The tables a chain (or a pipeline's node list) names: every step
    // whose tool is the LUT tool, in lanes too.
    namespace LutRefs
    {
        constexpr const char *kTool = "lut";
        constexpr const char *kParam = "lut";
        // The key under which a pipeline file carries its tables:
        // { "<id>": { "name": "…", "cube": "<the .cube text>" }, … }.
        constexpr const char *kFileKey = "luts";

        void collect(const nlohmann::json &chain, std::set<std::string> &ids);
        // Gives each step that names a key of `from_to` the value instead.
        void rename(nlohmann::json &chain, const std::map<std::string, std::string> &from_to);
    }
}
