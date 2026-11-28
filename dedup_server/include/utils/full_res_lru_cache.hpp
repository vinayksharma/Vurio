#pragma once

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <list>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace MediaDedup
{
    // ADJ-1: render_revision is part of the identity — an edited file must
    // never be served its pre-edit native render.
    struct FullResEntry {
        std::string temp_path; int64_t source_mtime; std::size_t bytes = 0; int render_revision = 0;
        // FULLRES-1: the RAW could not be developed; this is (or was rendered
        // on) the camera's embedded preview. The client is told.
        bool develop_fallback = false;
    };

    /**
     * @brief MP-4: bounded LRU for the viewer's full-resolution temp renders.
     *
     * The previous unbounded map never deleted its quality-95 native-res
     * temp JPEGs during the process lifetime (macOS only clears /var/folders
     * on reboot) — scrolling the viewer through 500 photos leaked ~5 GB
     * invisible to every cache limit. Entry + byte caps; eviction, staleness
     * replacement, clear(), and destruction all unlink the temp file.
     */
    class FullResLruCache {
    public:
        static constexpr std::size_t kMaxEntries = 32;
        static constexpr std::size_t kMaxBytes = 512ULL * 1024 * 1024;

        // FULLRES-1: one entry per (file, revision). The original (0) and each
        // look of a file coexist, so switching between them evicts nothing.
        static std::string revisionKey(const std::string& file_path, int render_revision) {
            return file_path + "#r" + std::to_string(render_revision);
        }

        // FULLRES-1: the on-disk store (cache.fullres.*). A render's file is
        // named after what it is — <hash of the source path>_r<revision>
        // _m<source mtime>.jpg — so a restart finds it again (adoptDirectory)
        // without a table: the name gives the key, the revision and the
        // freshness check.
        static std::string storeKey(const std::string& file_path, int render_revision) {
            uint64_t h = 1469598103934665603ULL; // FNV-1a 64
            for (unsigned char c : file_path) { h ^= c; h *= 1099511628211ULL; }
            static const char* digits = "0123456789abcdef";
            std::string hex(16, '0');
            for (int i = 15; i >= 0; --i) { hex[i] = digits[h & 0xf]; h >>= 4; }
            return hex + "_r" + std::to_string(render_revision);
        }

        // A trailing "f" marks a render made on the embedded-preview fallback.
        static std::string fileName(const std::string& store_key, int64_t source_mtime, bool develop_fallback = false) {
            return store_key + "_m" + std::to_string(source_mtime) + (develop_fallback ? "f" : "") + ".jpg";
        }

        // The inverse of fileName(storeKey(...), mtime). False for any other name.
        static bool parseFileName(const std::string& name, std::string& store_key, int& render_revision,
                                  int64_t& source_mtime, bool* develop_fallback = nullptr) {
            const std::string ext = ".jpg";
            if (name.size() <= ext.size() || name.compare(name.size() - ext.size(), ext.size(), ext) != 0)
                return false;
            const std::string stem = name.substr(0, name.size() - ext.size());
            const auto m = stem.rfind("_m");
            const auto r = stem.find("_r");
            if (r != 16 || m == std::string::npos || m <= r + 2)
                return false;
            const std::string rev = stem.substr(r + 2, m - (r + 2));
            std::string mt = stem.substr(m + 2);
            const bool fallback = !mt.empty() && mt.back() == 'f';
            if (fallback)
                mt.pop_back();
            auto digits = [](const std::string& t) {
                return !t.empty() && t.size() <= 18 && std::all_of(t.begin(), t.end(), [](unsigned char c) { return c >= '0' && c <= '9'; });
            };
            if (!digits(rev) || !digits(mt) || rev.size() > 10)
                return false;
            if (!std::all_of(stem.begin(), stem.begin() + 16, [](unsigned char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); }))
                return false;
            const long long rev_value = std::stoll(rev);
            if (rev_value > 2147483647LL)
                return false;
            store_key = stem.substr(0, m);
            render_revision = static_cast<int>(rev_value);
            source_mtime = std::stoll(mt);
            if (develop_fallback)
                *develop_fallback = fallback;
            return true;
        }

        explicit FullResLruCache(std::size_t max_entries = kMaxEntries,
                                 std::size_t max_bytes = kMaxBytes)
            : max_entries_(max_entries), max_bytes_(max_bytes) {}

        // Fresh hit: file still on disk and mtime matches (or unknown). Touches
        // LRU recency. A stale entry is dropped AND its temp file unlinked (the
        // old code leaked the file on staleness).
        std::optional<FullResEntry> getFresh(const std::string& key, int64_t current_mtime, int render_revision = 0) {
            std::lock_guard<std::mutex> lock(mutex_);
            auto it = map_.find(key);
            if (it == map_.end())
                return std::nullopt;
            const FullResEntry& e = it->second.first;
            if (e.render_revision == render_revision && std::filesystem::exists(e.temp_path) &&
                (current_mtime == 0 || e.source_mtime == 0 || e.source_mtime == current_mtime)) {
                lru_.splice(lru_.begin(), lru_, it->second.second); // touch
                return e;
            }
            eraseLocked(it, /*unlink=*/true);
            return std::nullopt;
        }

        void put(const std::string& key, FullResEntry entry) {
            std::error_code ec;
            auto sz = std::filesystem::file_size(entry.temp_path, ec);
            entry.bytes = ec ? 0 : static_cast<std::size_t>(sz);

            std::lock_guard<std::mutex> lock(mutex_);
            auto it = map_.find(key);
            if (it != map_.end()) // replacing: drop the old render (unless rewritten in place)
                eraseLocked(it, /*unlink=*/it->second.first.temp_path != entry.temp_path);
            lru_.push_front(key);
            total_bytes_ += entry.bytes;
            map_.emplace(key, std::make_pair(std::move(entry), lru_.begin()));

            evictLocked(key);
        }

        // FULLRES-1: runtime limits (cache.fullres.size_limit_mb). Shrinking
        // evicts at once, least recently used first.
        void setLimits(std::size_t max_entries, std::size_t max_bytes) {
            std::lock_guard<std::mutex> lock(mutex_);
            max_entries_ = std::max<std::size_t>(max_entries, 1);
            max_bytes_ = max_bytes;
            evictLocked(/*keep=*/"");
        }

        std::size_t maxBytes() const { std::lock_guard<std::mutex> lock(mutex_); return max_bytes_; }
        std::size_t totalBytes() const { std::lock_guard<std::mutex> lock(mutex_); return total_bytes_; }
        std::size_t size() const { std::lock_guard<std::mutex> lock(mutex_); return map_.size(); }

        // FULLRES-1: a persistent store keeps its files when the process
        // ends (the default, a session cache of temp files, unlinks them).
        void setPersistent(bool persistent) { std::lock_guard<std::mutex> lock(mutex_); persistent_ = persistent; }

        // FULLRES-1: index the renders a previous run left in `dir`, oldest
        // first so the newest are the last to be evicted. Files that are not
        // renders (a half-written ".tmp" from a crash) are removed. Returns
        // how many were adopted.
        std::size_t adoptDirectory(const std::string& dir) {
            struct Found { std::filesystem::path path; std::filesystem::file_time_type written; };
            std::vector<Found> found;
            std::error_code ec;
            for (std::filesystem::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
                if (!it->is_regular_file(ec))
                    continue;
                std::string key; int rev = 0; int64_t mtime = 0;
                if (!parseFileName(it->path().filename().string(), key, rev, mtime)) {
                    if (it->path().extension() == ".tmp") {
                        std::error_code rm;
                        std::filesystem::remove(it->path(), rm);
                    }
                    continue;
                }
                std::error_code tec;
                found.push_back({it->path(), std::filesystem::last_write_time(it->path(), tec)});
            }
            std::sort(found.begin(), found.end(), [](const Found& a, const Found& b) { return a.written < b.written; });
            for (const auto& f : found) {
                std::string key; int rev = 0; int64_t mtime = 0; bool fallback = false;
                parseFileName(f.path.filename().string(), key, rev, mtime, &fallback);
                FullResEntry entry{f.path.string(), mtime};
                entry.render_revision = rev;
                entry.develop_fallback = fallback;
                put(key, entry);
            }
            return found.size();
        }

        // ADJ-1: drop one file's render (its edits changed).
        void erase(const std::string& key) {
            std::lock_guard<std::mutex> lock(mutex_);
            auto it = map_.find(key);
            if (it != map_.end())
                eraseLocked(it, /*unlink=*/true);
        }

        // Deletes all temp renders and empties the index (QW-9 clear-caches).
        void clear() {
            std::lock_guard<std::mutex> lock(mutex_);
            for (const auto& [key, value] : map_) {
                std::error_code ec;
                std::filesystem::remove(value.first.temp_path, ec);
            }
            map_.clear();
            lru_.clear();
            total_bytes_ = 0;
        }

        // Empties the index and leaves the files (a store being closed).
        void forgetAll() {
            std::lock_guard<std::mutex> lock(mutex_);
            map_.clear();
            lru_.clear();
            total_bytes_ = 0;
        }

        // Shutdown: no native-res temp litter. A persistent store keeps its
        // files for the next run.
        ~FullResLruCache() { if (!persistent_) clear(); }

    private:
        using MapValue = std::pair<FullResEntry, std::list<std::string>::iterator>;

        // Least recently used first. The entry just stored (`keep`) is the
        // last to go: one render larger than the whole budget is still served.
        void evictLocked(const std::string& keep) {
            while ((map_.size() > max_entries_ || total_bytes_ > max_bytes_) && !lru_.empty()) {
                if (lru_.back() == keep && map_.size() == 1)
                    break;
                auto victim = map_.find(lru_.back());
                if (victim == map_.end()) { lru_.pop_back(); continue; }
                eraseLocked(victim, /*unlink=*/true);
            }
        }

                void eraseLocked(std::unordered_map<std::string, MapValue>::iterator it, bool unlink) {
            if (unlink) {
                std::error_code ec;
                std::filesystem::remove(it->second.first.temp_path, ec);
            }
            total_bytes_ -= std::min(total_bytes_, it->second.first.bytes);
            lru_.erase(it->second.second);
            map_.erase(it);
        }

        mutable std::mutex mutex_;
        bool persistent_ = false;
        std::size_t max_entries_;
        std::size_t max_bytes_;
        std::list<std::string> lru_; // most recent at front
        std::unordered_map<std::string, MapValue> map_;
        std::size_t total_bytes_ = 0;
    };

} // namespace MediaDedup
