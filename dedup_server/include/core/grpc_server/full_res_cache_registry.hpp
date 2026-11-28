#pragma once

// AR-5: process-wide registry for the viewer's bounded full-resolution LRU
// (MP-4), shared by MediaServiceImpl (fills/serves) and
// AdvancedSettingsServiceImpl (clears on ClearAllCaches, QW-9).

#include "adjustments/render_plan.hpp"
#include "utils/full_res_lru_cache.hpp"

#include <algorithm>
#include <chrono>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>

namespace MediaDedup {
namespace Core {

// Session-lifetime index of generated full-resolution previews (temp files):
// path -> {temp jpeg, source mtime}. Mirrors the web endpoint's
// no-persistent-cache semantics while making repeat zooms instant within a
// server run. File-scope so both MediaServiceImpl (fills it) and
// AdvancedSettingsServiceImpl::ClearAllCaches (resets it, QW-9) can reach it.
//
// MP-4: bounded LRU (entry + byte caps) — the previous unbounded map never
// deleted its quality-95 native-resolution temp files during the process
// lifetime (macOS only clears /var/folders on reboot): scrolling the viewer
// through 500 photos leaked ~5 GB invisible to every cache limit. Eviction,
// staleness replacement, clear, and shutdown all unlink the temp render.
inline MediaDedup::FullResLruCache& fullResCache() {
    static MediaDedup::FullResLruCache c; return c;
}
inline void clearFullResCache() { fullResCache().clear(); }

// mtime of a source file, or 0 when unreadable (its volume may be
// disconnected). The store's freshness check: every writer and reader of the
// store must use this one clock conversion.
inline int64_t fullResSourceMtime(const std::string& path) {
    try {
        auto ftime = std::filesystem::last_write_time(path);
        auto sctp = std::chrono::time_point_cast<std::chrono::system_clock::duration>(
            ftime - std::filesystem::file_time_type::clock::now() + std::chrono::system_clock::now());
        return std::chrono::system_clock::to_time_t(sctp);
    } catch (...) {
        return 0;
    }
}

// FULLRES-1: where the full sizes live (cache.fullres.location) — a cache
// under data/ like the previews' and the thumbnails', kept across restarts
// and bounded by cache.fullres.size_limit_mb. Empty until configured (unit
// tests, a server without the setting): renders then go to temp files as
// they always did and die with the process.
struct FullResStoreState {
    std::mutex mutex;
    std::string directory;
};
inline FullResStoreState& fullResStoreState() {
    static FullResStoreState s; return s;
}
inline std::string fullResDirectory() {
    auto& st = fullResStoreState();
    std::lock_guard<std::mutex> lock(st.mutex);
    return st.directory;
}

// The entry cap is a count of files, generous on purpose: the byte budget
// is the limit a user sets.
inline constexpr std::size_t kFullResStoreMaxEntries = 4096;

inline void setFullResLimitMB(std::size_t limit_mb) {
    const std::size_t bytes = std::max<std::size_t>(limit_mb, 1) * 1024ULL * 1024ULL;
    if (fullResCache().maxBytes() != bytes)
        fullResCache().setLimits(kFullResStoreMaxEntries, bytes);
}

// Server start: create the directory, apply the budget, and index what the
// last run left (or empty it, cache.fullres.clearOnStartup). Returns the
// number of renders found. False when the directory cannot be made: the
// temp-file fallback stays in effect.
inline bool configureFullResStore(const std::string& directory, std::size_t limit_mb, bool clear_on_startup,
                                  std::size_t* adopted = nullptr) {
    std::error_code ec;
    std::filesystem::create_directories(directory, ec);
    if (ec || !std::filesystem::is_directory(directory, ec))
        return false;
    fullResCache().clear();
    fullResCache().setPersistent(true);
    fullResCache().setLimits(kFullResStoreMaxEntries, std::max<std::size_t>(limit_mb, 1) * 1024ULL * 1024ULL);
    if (clear_on_startup) {
        for (std::filesystem::directory_iterator it(directory, ec), end; !ec && it != end; it.increment(ec)) {
            std::error_code rm;
            if (it->is_regular_file(rm))
                std::filesystem::remove(it->path(), rm);
        }
    }
    const std::size_t n = fullResCache().adoptDirectory(directory);
    if (adopted)
        *adopted = n;
    auto& st = fullResStoreState();
    std::lock_guard<std::mutex> lock(st.mutex);
    st.directory = directory;
    return true;
}

// Tests: back to the unconfigured session cache (nothing is deleted from
// the directory that was configured).
inline void resetFullResStoreForTesting() {
    fullResCache().forgetAll();
    fullResCache().setPersistent(false);
    fullResCache().setLimits(MediaDedup::FullResLruCache::kMaxEntries, MediaDedup::FullResLruCache::kMaxBytes);
    auto& st = fullResStoreState();
    std::lock_guard<std::mutex> lock(st.mutex);
    st.directory.clear();
}

// Write one render into the store and index it. With no store configured
// the bytes go to a temp file (`temp_path_factory`). Empty on failure.
inline std::string storeFullRes(const std::string& file_path, int revision, int64_t source_mtime,
                                const void* data, std::size_t length,
                                const std::function<std::string()>& temp_path_factory,
                                bool develop_fallback = false) {
    const std::string key = MediaDedup::FullResLruCache::storeKey(file_path, revision);
    const std::string dir = fullResDirectory();
    std::string out_path;
    if (dir.empty()) {
        out_path = temp_path_factory();
        std::ofstream out(out_path, std::ios::binary);
        out.write(static_cast<const char*>(data), static_cast<std::streamsize>(length));
        out.close();
        if (out.fail())
            return {};
    } else {
        // Written beside its final name and renamed: a reader (or a crash)
        // never sees half a JPEG under a name the index would adopt.
        out_path = (std::filesystem::path(dir) / MediaDedup::FullResLruCache::fileName(key, source_mtime, develop_fallback)).string();
        const std::string tmp = out_path + ".tmp";
        std::ofstream out(tmp, std::ios::binary);
        out.write(static_cast<const char*>(data), static_cast<std::streamsize>(length));
        out.close();
        std::error_code ec;
        if (out.fail()) {
            std::filesystem::remove(tmp, ec);
            return {};
        }
        std::filesystem::rename(tmp, out_path, ec);
        if (ec) {
            std::filesystem::remove(tmp, ec);
            return {};
        }
    }
    MediaDedup::FullResEntry entry{out_path, source_mtime};
    entry.render_revision = revision;
    entry.develop_fallback = develop_fallback;
    fullResCache().put(key, entry);
    return out_path;
}

// FULLRES-1: the plans of the full-size renders requested this run, by
// revisionKey. A render, once asked for, is carried through to the end even
// if the chain moves on meanwhile (a mute, an undo, another edit): the
// client's later polls for that revision are answered from here instead of
// being refused as superseded. Bounded; oldest first out.
class RequestedRenderPlans {
public:
    static constexpr std::size_t kMaxPlans = 64;

    void remember(const std::string& key, const MediaDedup::Adjustments::RenderPlan& plan) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (plans_.find(key) == plans_.end())
            order_.push_back(key);
        plans_.insert_or_assign(key, plan);
        while (order_.size() > kMaxPlans) {
            plans_.erase(order_.front());
            order_.pop_front();
        }
    }

    std::optional<MediaDedup::Adjustments::RenderPlan> find(const std::string& key) const {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = plans_.find(key);
        if (it == plans_.end())
            return std::nullopt;
        return it->second;
    }

private:
    mutable std::mutex mutex_;
    std::deque<std::string> order_;
    std::unordered_map<std::string, MediaDedup::Adjustments::RenderPlan> plans_;
};

inline RequestedRenderPlans& requestedRenderPlans() {
    static RequestedRenderPlans p; return p;
}

} // namespace Core
} // namespace MediaDedup
