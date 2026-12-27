#include "adjustments/lut3d.hpp"
#include "database/database_manager.hpp"
#include <Poco/Data/LOB.h>
#include <Poco/Data/RecordSet.h>
#include <Poco/Data/Session.h>
#include <Poco/Data/Statement.h>
#include <Poco/Logger.h>
#include <ctime>
#include <Poco/DigestEngine.h>
#include <Poco/SHA2Engine.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace MediaDedup::Adjustments
{
    namespace
    {
        std::string trimmed(const std::string &s)
        {
            size_t a = 0, b = s.size();
            while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r'))
                ++a;
            while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r'))
                --b;
            return s.substr(a, b - a);
        }

        // `count` numbers and nothing else. False when there are fewer,
        // more, or something that is not a finite number.
        bool numbers(const char *p, int count, float *out)
        {
            for (int i = 0; i < count; ++i)
            {
                char *end = nullptr;
                const double v = std::strtod(p, &end);
                if (end == p || !std::isfinite(v))
                    return false;
                out[i] = static_cast<float>(v);
                p = end;
            }
            while (*p == ' ' || *p == '\t')
                ++p;
            return *p == '\0';
        }

        bool startsWith(const std::string &line, const char *keyword, const char *&rest)
        {
            const size_t n = std::strlen(keyword);
            if (line.compare(0, n, keyword) != 0)
                return false;
            if (line.size() > n && line[n] != ' ' && line[n] != '\t')
                return false;
            rest = line.c_str() + n;
            return true;
        }

        inline float clip01(float v) { return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v); }
    }

    std::shared_ptr<const Lut3D> Lut3D::parseCube(const std::string &text, std::string &error)
    {
        auto lut = std::make_shared<Lut3D>();
        size_t expected = 0, line_number = 0, at = 0;
        auto fail = [&](const std::string &why) {
            error = "line " + std::to_string(line_number) + ": " + why;
            return std::shared_ptr<const Lut3D>();
        };
        while (at < text.size())
        {
            size_t end = text.find('\n', at);
            if (end == std::string::npos)
                end = text.size();
            const std::string line = trimmed(text.substr(at, end - at));
            at = end + 1;
            ++line_number;
            if (line.empty() || line[0] == '#')
                continue;
            const char first = line[0];
            const bool data = (first >= '0' && first <= '9') || first == '-' || first == '+' || first == '.';
            if (!data)
            {
                const char *rest = nullptr;
                float v[3];
                if (startsWith(line, "TITLE", rest))
                {
                    std::string title = trimmed(rest);
                    if (title.size() >= 2 && title.front() == '"' && title.back() == '"')
                        title = title.substr(1, title.size() - 2);
                    lut->title = title;
                }
                else if (startsWith(line, "LUT_1D_SIZE", rest))
                    return fail("this is a 1D table; only 3D tables (LUT_3D_SIZE) are read");
                else if (startsWith(line, "LUT_3D_SIZE", rest))
                {
                    if (!numbers(rest, 1, v) || v[0] != std::floor(v[0]))
                        return fail("LUT_3D_SIZE is not a whole number");
                    if (v[0] < kMinSize || v[0] > kMaxSize)
                        return fail("a table of size " + std::to_string(static_cast<long>(v[0])) + " is not read; the size must be " +
                                    std::to_string(kMinSize) + " to " + std::to_string(kMaxSize));
                    if (lut->size != 0)
                        return fail("LUT_3D_SIZE is given twice");
                    lut->size = static_cast<int>(v[0]);
                    expected = static_cast<size_t>(lut->size) * lut->size * lut->size;
                    lut->table.reserve(expected * 3);
                }
                else if (startsWith(line, "DOMAIN_MIN", rest))
                {
                    if (!numbers(rest, 3, lut->domain_min))
                        return fail("DOMAIN_MIN is not three numbers");
                }
                else if (startsWith(line, "DOMAIN_MAX", rest))
                {
                    if (!numbers(rest, 3, lut->domain_max))
                        return fail("DOMAIN_MAX is not three numbers");
                }
                else if (startsWith(line, "LUT_3D_INPUT_RANGE", rest))
                {
                    if (!numbers(rest, 2, v))
                        return fail("LUT_3D_INPUT_RANGE is not two numbers");
                    for (int c = 0; c < 3; ++c)
                    {
                        lut->domain_min[c] = v[0];
                        lut->domain_max[c] = v[1];
                    }
                }
                // Any other keyword: not ours to judge.
                continue;
            }
            if (lut->size == 0)
                return fail("the entries start before LUT_3D_SIZE");
            float v[3];
            if (!numbers(line.c_str(), 3, v))
                return fail("an entry is not three numbers");
            if (lut->table.size() >= expected * 3)
                return fail("more entries than the size allows (" + std::to_string(expected) + ")");
            lut->table.insert(lut->table.end(), v, v + 3);
        }
        ++line_number;
        if (lut->size == 0)
            return fail("no LUT_3D_SIZE: not a 3D .cube file");
        if (lut->table.size() != expected * 3)
            return fail("the table has " + std::to_string(lut->table.size() / 3) + " entries; its size needs " +
                        std::to_string(expected));
        for (int c = 0; c < 3; ++c)
            if (!(lut->domain_max[c] > lut->domain_min[c]))
                return fail("the domain's maximum is not above its minimum");
        return lut;
    }

    std::string Lut3D::toCube() const
    {
        std::string out;
        out.reserve(table.size() * 12 + 128);
        char buf[96];
        std::snprintf(buf, sizeof(buf), "LUT_3D_SIZE %d\n", size);
        out += buf;
        const bool unit = domain_min[0] == 0 && domain_min[1] == 0 && domain_min[2] == 0 && domain_max[0] == 1 &&
                          domain_max[1] == 1 && domain_max[2] == 1;
        if (!unit)
        {
            std::snprintf(buf, sizeof(buf), "DOMAIN_MIN %.9g %.9g %.9g\n", domain_min[0], domain_min[1], domain_min[2]);
            out += buf;
            std::snprintf(buf, sizeof(buf), "DOMAIN_MAX %.9g %.9g %.9g\n", domain_max[0], domain_max[1], domain_max[2]);
            out += buf;
        }
        for (size_t i = 0; i + 2 < table.size(); i += 3)
        {
            std::snprintf(buf, sizeof(buf), "%.9g %.9g %.9g\n", table[i], table[i + 1], table[i + 2]);
            out += buf;
        }
        return out;
    }

    std::string Lut3D::id() const
    {
        // Floats as their little-endian bytes; −0 counts as 0 so that two
        // files that differ only in the sign of a zero are one table.
        Poco::SHA2Engine engine(Poco::SHA2Engine::SHA_256);
        auto feed = [&engine](float v) {
            uint32_t bits;
            std::memcpy(&bits, &v, 4);
            if ((bits & 0x7FFFFFFFu) == 0)
                bits = 0;
            const unsigned char bytes[4] = {static_cast<unsigned char>(bits), static_cast<unsigned char>(bits >> 8),
                                            static_cast<unsigned char>(bits >> 16), static_cast<unsigned char>(bits >> 24)};
            engine.update(bytes, 4);
        };
        const std::string head = "vurio-lut3d/1 " + std::to_string(size) + "\n";
        engine.update(head);
        for (int c = 0; c < 3; ++c)
            feed(domain_min[c]);
        for (int c = 0; c < 3; ++c)
            feed(domain_max[c]);
        for (float v : table)
            feed(v);
        return Poco::DigestEngine::digestToHex(engine.digest());
    }

    Lut3D Lut3D::identity(int n)
    {
        Lut3D lut;
        lut.size = std::min(kMaxSize, std::max(kMinSize, n));
        const int N = lut.size;
        lut.table.resize(static_cast<size_t>(N) * N * N * 3);
        size_t i = 0;
        for (int b = 0; b < N; ++b)
            for (int g = 0; g < N; ++g)
                for (int r = 0; r < N; ++r)
                {
                    lut.table[i++] = static_cast<float>(r) / (N - 1);
                    lut.table[i++] = static_cast<float>(g) / (N - 1);
                    lut.table[i++] = static_cast<float>(b) / (N - 1);
                }
        return lut;
    }

    bool Lut3D::isIdentity(float tolerance) const
    {
        if (size < kMinSize || table.size() != static_cast<size_t>(size) * size * size * 3)
            return false;
        for (int c = 0; c < 3; ++c)
            if (domain_min[c] != 0.0f || domain_max[c] != 1.0f)
                return false;
        const int N = size;
        size_t i = 0;
        for (int b = 0; b < N; ++b)
            for (int g = 0; g < N; ++g)
                for (int r = 0; r < N; ++r)
                {
                    const float want[3] = {static_cast<float>(r) / (N - 1), static_cast<float>(g) / (N - 1),
                                           static_cast<float>(b) / (N - 1)};
                    for (int c = 0; c < 3; ++c)
                        if (std::fabs(table[i++] - want[c]) > tolerance)
                            return false;
                }
        return true;
    }

    void Lut3D::lookup(const float in[3], float out[3]) const
    {
        const int N = size;
        int i[3];
        float f[3];
        for (int c = 0; c < 3; ++c)
        {
            const float t = clip01((in[c] - domain_min[c]) / (domain_max[c] - domain_min[c])) * static_cast<float>(N - 1);
            i[c] = std::min(static_cast<int>(t), N - 2);
            f[c] = t - static_cast<float>(i[c]);
        }
        // The 8 corners: red along a row, green across rows, blue across planes.
        const float *base = table.data() + (static_cast<size_t>(i[2]) * N + i[1]) * N * 3 + static_cast<size_t>(i[0]) * 3;
        const size_t dr = 3, dg = static_cast<size_t>(N) * 3, db = static_cast<size_t>(N) * N * 3;
        const float wr0 = 1.0f - f[0], wr1 = f[0], wg0 = 1.0f - f[1], wg1 = f[1], wb0 = 1.0f - f[2], wb1 = f[2];
        for (int c = 0; c < 3; ++c)
        {
            const float c00 = base[c] * wr0 + base[dr + c] * wr1;
            const float c10 = base[dg + c] * wr0 + base[dg + dr + c] * wr1;
            const float c01 = base[db + c] * wr0 + base[db + dr + c] * wr1;
            const float c11 = base[db + dg + c] * wr0 + base[db + dg + dr + c] * wr1;
            out[c] = (c00 * wg0 + c10 * wg1) * wb0 + (c01 * wg0 + c11 * wg1) * wb1;
        }
    }

    void Lut3D::apply(cv::Mat &px) const
    {
        if (px.empty() || px.type() != CV_32FC3 || size < kMinSize ||
            table.size() != static_cast<size_t>(size) * size * size * 3)
            return;
        for (int y = 0; y < px.rows; ++y)
        {
            cv::Vec3f *row = px.ptr<cv::Vec3f>(y);
            for (int x = 0; x < px.cols; ++x)
            {
                const float in[3] = {row[x][2], row[x][1], row[x][0]};
                float out[3];
                lookup(in, out);
                row[x][2] = out[0];
                row[x][1] = out[1];
                row[x][0] = out[2];
            }
        }
    }

    // ------------------------------------------------------------- library

    LutLibrary &LutLibrary::instance()
    {
        static LutLibrary library;
        return library;
    }

    void LutLibrary::configure(Loader loader)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        loader_ = std::move(loader);
        tables_.clear();
        order_.clear();
    }

    void LutLibrary::reset()
    {
        std::lock_guard<std::mutex> lock(mutex_);
        loader_ = nullptr;
        tables_.clear();
        order_.clear();
    }

    void LutLibrary::keep(const std::string &id, std::shared_ptr<const Lut3D> lut)
    {
        order_.erase(std::remove(order_.begin(), order_.end(), id), order_.end());
        order_.push_back(id);
        tables_[id] = std::move(lut);
        while (order_.size() > kKept)
        {
            tables_.erase(order_.front());
            order_.erase(order_.begin());
        }
    }

    std::shared_ptr<const Lut3D> LutLibrary::find(const std::string &id)
    {
        if (id.empty())
            return nullptr;
        Loader loader;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            const auto it = tables_.find(id);
            if (it != tables_.end())
            {
                std::shared_ptr<const Lut3D> found = it->second;
                keep(id, found);
                return found;
            }
            loader = loader_;
        }
        if (!loader)
            return nullptr;
        std::shared_ptr<const Lut3D> loaded = loader(id);
        if (!loaded)
            return nullptr;
        std::lock_guard<std::mutex> lock(mutex_);
        keep(id, loaded);
        return loaded;
    }

    std::string LutLibrary::put(std::shared_ptr<const Lut3D> lut)
    {
        if (!lut)
            return std::string();
        const std::string id = lut->id();
        std::lock_guard<std::mutex> lock(mutex_);
        keep(id, std::move(lut));
        return id;
    }

    void LutLibrary::forget(const std::string &id)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        tables_.erase(id);
        order_.erase(std::remove(order_.begin(), order_.end(), id), order_.end());
    }

    // --------------------------------------------------------------- store

    namespace
    {
        Poco::Logger &storeLog() { return Poco::Logger::get("LutStore"); }

        constexpr const char *kCreateLuts =
            "CREATE TABLE IF NOT EXISTS luts ("
            "id TEXT PRIMARY KEY, "
            "name TEXT NOT NULL, "
            "size INTEGER NOT NULL, "
            "domain TEXT NOT NULL, " // "min_r min_g min_b max_r max_g max_b"
            "entries BLOB NOT NULL, "
            "created_at INTEGER NOT NULL)";

        std::string domainText(const Lut3D &lut)
        {
            char buf[160];
            std::snprintf(buf, sizeof(buf), "%.9g %.9g %.9g %.9g %.9g %.9g", lut.domain_min[0], lut.domain_min[1],
                          lut.domain_min[2], lut.domain_max[0], lut.domain_max[1], lut.domain_max[2]);
            return buf;
        }

        // The entries as the bytes the id is taken over: little-endian floats.
        std::vector<unsigned char> entryBytes(const std::vector<float> &table)
        {
            std::vector<unsigned char> out(table.size() * 4);
            for (size_t i = 0; i < table.size(); ++i)
            {
                uint32_t bits;
                std::memcpy(&bits, &table[i], 4);
                out[4 * i] = static_cast<unsigned char>(bits);
                out[4 * i + 1] = static_cast<unsigned char>(bits >> 8);
                out[4 * i + 2] = static_cast<unsigned char>(bits >> 16);
                out[4 * i + 3] = static_cast<unsigned char>(bits >> 24);
            }
            return out;
        }

    }

    LutStore &LutStore::instance()
    {
        static LutStore store;
        return store;
    }

    void LutStore::initialize(std::shared_ptr<MediaDedup::DatabaseManager> db)
    {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            db_ = std::move(db);
        }
        if (auto held = this->db())
            held->ensureTableExists("luts", kCreateLuts);
        LutLibrary::instance().configure([](const std::string &id) { return LutStore::instance().load(id); });
    }

    void LutStore::reset()
    {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            db_.reset();
        }
        LutLibrary::instance().reset();
    }

    void LutStore::onChange(std::function<void(const std::string &id)> listener)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        listener_ = std::move(listener);
    }

    void LutStore::changed(const std::string &id) const
    {
        std::function<void(const std::string &id)> listener;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            listener = listener_;
        }
        if (listener)
            listener(id);
    }

    bool LutStore::isInitialized() const
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return db_ != nullptr;
    }

    std::shared_ptr<MediaDedup::DatabaseManager> LutStore::db() const
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return db_;
    }

    bool LutStore::info(const std::string &id, LutInfo &out) const
    {
        auto held = db();
        if (!held || id.empty())
            return false;
        try
        {
            auto lease = held->acquireSessionLease();
            Poco::Data::Statement stmt(lease.get());
            std::string key = id;
            stmt << "SELECT id, name, size, created_at FROM luts WHERE id = ?", Poco::Data::Keywords::use(key);
            stmt.execute();
            Poco::Data::RecordSet rs(stmt);
            if (!rs.moveFirst())
                return false;
            out.id = rs[0].convert<std::string>();
            out.name = rs[1].convert<std::string>();
            out.size = rs[2].convert<int>();
            out.created_at = rs[3].convert<int64_t>();
            return true;
        }
        catch (const std::exception &e)
        {
            storeLog().error("info %s: %s", id, std::string(e.what()));
            return false;
        }
    }

    std::vector<LutInfo> LutStore::list() const
    {
        std::vector<LutInfo> out;
        auto held = db();
        if (!held)
            return out;
        try
        {
            auto lease = held->acquireSessionLease();
            Poco::Data::Statement stmt(lease.get());
            stmt << "SELECT id, name, size, created_at FROM luts ORDER BY name COLLATE NOCASE, id";
            stmt.execute();
            Poco::Data::RecordSet rs(stmt);
            for (bool more = rs.moveFirst(); more; more = rs.moveNext())
            {
                LutInfo row;
                row.id = rs[0].convert<std::string>();
                row.name = rs[1].convert<std::string>();
                row.size = rs[2].convert<int>();
                row.created_at = rs[3].convert<int64_t>();
                out.push_back(std::move(row));
            }
        }
        catch (const std::exception &e)
        {
            storeLog().error("list: %s", std::string(e.what()));
        }
        return out;
    }

    std::shared_ptr<const Lut3D> LutStore::load(const std::string &id) const
    {
        auto held = db();
        if (!held || id.empty())
            return nullptr;
        try
        {
            auto lease = held->acquireSessionLease();
            Poco::Data::Statement stmt(lease.get());
            std::string key = id;
            stmt << "SELECT size, domain, entries FROM luts WHERE id = ?", Poco::Data::Keywords::use(key);
            stmt.execute();
            Poco::Data::RecordSet rs(stmt);
            if (!rs.moveFirst())
                return nullptr;
            auto lut = std::make_shared<Lut3D>();
            lut->size = rs[0].convert<int>();
            const std::string domain = rs[1].convert<std::string>();
            float d[6];
            if (!numbers(domain.c_str(), 6, d))
                return nullptr;
            for (int c = 0; c < 3; ++c)
            {
                lut->domain_min[c] = d[c];
                lut->domain_max[c] = d[3 + c];
            }
            const auto blob = rs[2].extract<Poco::Data::BLOB>();
            const size_t wanted = static_cast<size_t>(lut->size) * lut->size * lut->size * 3;
            if (lut->size < Lut3D::kMinSize || lut->size > Lut3D::kMaxSize || blob.size() != wanted * 4)
            {
                storeLog().error("table %s is damaged: size %d, %z bytes", id, lut->size, blob.size());
                return nullptr;
            }
            lut->table.resize(wanted);
            const unsigned char *bytes = blob.rawContent();
            for (size_t i = 0; i < wanted; ++i)
            {
                const uint32_t bits = uint32_t(bytes[4 * i]) | (uint32_t(bytes[4 * i + 1]) << 8) |
                                      (uint32_t(bytes[4 * i + 2]) << 16) | (uint32_t(bytes[4 * i + 3]) << 24);
                std::memcpy(&lut->table[i], &bits, 4);
            }
            return lut;
        }
        catch (const std::exception &e)
        {
            storeLog().error("load %s: %s", id, std::string(e.what()));
            return nullptr;
        }
    }

    LutStore::Outcome LutStore::add(const std::shared_ptr<const Lut3D> &lut, const std::string &name, LutInfo &out,
                                    std::string &error)
    {
        auto held = db();
        if (!held)
        {
            error = "the LUT library is not open";
            return Outcome::Internal;
        }
        if (!lut || lut->size < Lut3D::kMinSize || lut->size > Lut3D::kMaxSize ||
            lut->table.size() != static_cast<size_t>(lut->size) * lut->size * lut->size * 3)
        {
            error = "not a 3D table";
            return Outcome::Invalid;
        }
        const std::string id = lut->id();
        if (info(id, out))
            return Outcome::Ok; // the same numbers: the table that is there
        std::string given = name;
        if (given.empty())
            given = lut->title;
        if (given.empty())
            given = "LUT " + id.substr(0, 8);
        if (given.size() > 200)
            given.resize(200);
        try
        {
            auto lease = held->acquireSessionLease();
            Poco::Data::Statement stmt(lease.get());
            std::string key = id, domain = domainText(*lut);
            int size = lut->size;
            int64_t created = static_cast<int64_t>(std::time(nullptr));
            Poco::Data::BLOB blob(entryBytes(lut->table));
            stmt << "INSERT INTO luts (id, name, size, domain, entries, created_at) VALUES (?, ?, ?, ?, ?, ?)",
                Poco::Data::Keywords::use(key), Poco::Data::Keywords::use(given), Poco::Data::Keywords::use(size),
                Poco::Data::Keywords::use(domain), Poco::Data::Keywords::use(blob), Poco::Data::Keywords::use(created),
                Poco::Data::Keywords::now;
            out.id = id;
            out.name = given;
            out.size = size;
            out.created_at = created;
        }
        catch (const std::exception &e)
        {
            error = std::string("the table could not be stored: ") + e.what();
            storeLog().error("add %s: %s", id, std::string(e.what()));
            return Outcome::Internal;
        }
        LutLibrary::instance().put(lut);
        changed(id);
        return Outcome::Ok;
    }

    LutStore::Outcome LutStore::addCube(const std::string &cube_text, const std::string &name, LutInfo &out, std::string &error)
    {
        const std::shared_ptr<const Lut3D> lut = Lut3D::parseCube(cube_text, error);
        if (!lut)
            return Outcome::Invalid;
        return add(lut, name, out, error);
    }

    LutStore::Outcome LutStore::remove(const std::string &id)
    {
        auto held = db();
        if (!held)
            return Outcome::Internal;
        LutInfo there;
        if (!info(id, there))
            return Outcome::NotFound;
        try
        {
            auto lease = held->acquireSessionLease();
            Poco::Data::Statement stmt(lease.get());
            std::string key = id;
            stmt << "DELETE FROM luts WHERE id = ?", Poco::Data::Keywords::use(key), Poco::Data::Keywords::now;
        }
        catch (const std::exception &e)
        {
            storeLog().error("remove %s: %s", id, std::string(e.what()));
            return Outcome::Internal;
        }
        LutLibrary::instance().forget(id);
        changed(id);
        return Outcome::Ok;
    }

    // ---------------------------------------------------------------- refs

    namespace LutRefs
    {
        namespace
        {
            template <typename Json, typename Fn>
            void walk(Json &j, const Fn &fn)
            {
                if (j.is_array())
                {
                    for (auto &item : j)
                        walk(item, fn);
                    return;
                }
                if (!j.is_object())
                    return;
                if (j.contains("tool") && j["tool"].is_string() && j["tool"].template get<std::string>() == kTool &&
                    j.contains("params") && j["params"].is_object() && j["params"].contains(kParam) &&
                    j["params"][kParam].is_string())
                    fn(j["params"][kParam]);
                for (auto it = j.begin(); it != j.end(); ++it)
                    if (it.value().is_structured() && it.key() != "params")
                        walk(it.value(), fn);
            }
        }

        void collect(const nlohmann::json &chain, std::set<std::string> &ids)
        {
            walk(chain, [&ids](const nlohmann::json &id) {
                const std::string value = id.get<std::string>();
                if (!value.empty())
                    ids.insert(value);
            });
        }

        void rename(nlohmann::json &chain, const std::map<std::string, std::string> &from_to)
        {
            walk(chain, [&from_to](nlohmann::json &id) {
                const auto it = from_to.find(id.get<std::string>());
                if (it != from_to.end())
                    id = it->second;
            });
        }
    }
}
