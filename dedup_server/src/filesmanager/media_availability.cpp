#include "filesmanager/media_availability.hpp"

#include <algorithm>
#include <filesystem>
#include <system_error>

#ifdef __APPLE__
#include <sys/param.h>
#include <sys/ucred.h>
#include <sys/mount.h>
#else
#include <fstream>
#include <sstream>
#endif

namespace MediaDedup
{
    namespace
    {
        // Normalize separators to '/' and strip a single trailing slash (keeping
        // the root "/" intact). Mirrors the normalization used elsewhere for
        // path-prefix comparisons.
        std::string normalize(const std::string &path)
        {
            std::string p = path;
            std::replace(p.begin(), p.end(), '\\', '/');
            while (p.length() > 1 && p.back() == '/')
                p.pop_back();
            return p;
        }

        // Returns the substring of `path` up to and including the Nth '/'-segment
        // after `prefix`, or empty if there are not enough segments.
        // e.g. takeSegments("/Volumes/USB/a/b", "/Volumes/", 1) -> "/Volumes/USB".
        std::string takeSegments(const std::string &path, const std::string &prefix, int segments)
        {
            size_t pos = prefix.length();
            std::string result = prefix;
            if (!result.empty() && result.back() == '/')
                result.pop_back();
            for (int i = 0; i < segments; ++i)
            {
                size_t next = path.find('/', pos);
                std::string seg = (next == std::string::npos)
                                      ? path.substr(pos)
                                      : path.substr(pos, next - pos);
                if (seg.empty())
                    return ""; // not enough segments
                result += "/" + seg;
                if (next == std::string::npos)
                {
                    pos = path.length();
                    // Fewer segments than requested but we consumed the last one.
                    return (i + 1 == segments) ? result : "";
                }
                pos = next + 1;
            }
            return result;
        }
    }

    std::vector<std::string> MediaAvailability::mountedFilesystems()
    {
        std::vector<std::string> result;
#ifdef __APPLE__
        // MNT_NOWAIT: return cached info without contacting the filesystem, so a
        // hung network mount cannot block us.
        int count = getfsstat(nullptr, 0, MNT_NOWAIT);
        if (count <= 0)
            return result;
        std::vector<struct statfs> buf(static_cast<size_t>(count));
        int n = getfsstat(buf.data(), static_cast<int>(buf.size() * sizeof(struct statfs)), MNT_NOWAIT);
        if (n <= 0)
            return result;
        result.reserve(static_cast<size_t>(n));
        // MP-5: normalize at collection — isPathAvailable used to re-normalize
        // every mount for EVERY file of a list RPC (mounts × 17k files).
        for (int i = 0; i < n; ++i)
            result.emplace_back(normalize(buf[static_cast<size_t>(i)].f_mntonname));
#else
        std::ifstream mounts("/proc/self/mounts");
        std::string line;
        while (std::getline(mounts, line))
        {
            std::istringstream iss(line);
            std::string device, mountpoint;
            if (iss >> device >> mountpoint)
                result.push_back(normalize(mountpoint));
        }
#endif
        return result;
    }

    std::string MediaAvailability::deriveVolumeRoot(const std::string &path)
    {
        const std::string p = normalize(path);

        // macOS removable / external / network volumes: /Volumes/<name>
        if (p.rfind("/Volumes/", 0) == 0)
        {
            std::string vr = takeSegments(p, "/Volumes/", 1);
            return vr.empty() ? std::string("/") : vr;
        }
        // Linux removable media typically: /media/<user>/<label> or /media/<label>
        if (p.rfind("/media/", 0) == 0)
        {
            std::string vr = takeSegments(p, "/media/", 2);
            if (vr.empty())
                vr = takeSegments(p, "/media/", 1);
            return vr.empty() ? std::string("/") : vr;
        }
        // Linux explicit mounts: /mnt/<vol>
        if (p.rfind("/mnt/", 0) == 0)
        {
            std::string vr = takeSegments(p, "/mnt/", 1);
            return vr.empty() ? std::string("/") : vr;
        }
        // Boot volume (or any path we don't treat as removable) -> always available.
        return "/";
    }

    bool MediaAvailability::isPathAvailable(const std::string &path,
                                            const std::vector<std::string> &mounts)
    {
        const std::string volume_root = deriveVolumeRoot(path);
        if (volume_root == "/")
            return true; // boot volume is always mounted

        // MP-5: mounts from mountedFilesystems() arrive normalized; comparing
        // directly avoids re-normalizing every mount per file (this runs once
        // per file in the list RPCs). normalize() is idempotent, so callers
        // holding already-normalized paths lose nothing.
        for (const auto &m : mounts)
        {
            if (m == volume_root)
                return true;
        }
        return false;
    }

    // ---- OFFLINE-1, part 2: the relink probe

    MediaAvailability::RelinkProbe MediaAvailability::probeRelink(const std::string &location_path,
                                                                  const std::string &new_volume_root,
                                                                  const std::vector<RelinkSample> &samples)
    {
        RelinkProbe probe;
        probe.old_path = normalize(location_path);
        const std::string old_root = deriveVolumeRoot(probe.old_path);
        const std::string new_root = normalize(new_volume_root);
        if (old_root == "/" || new_root == "/" || new_root.empty() || old_root == new_root)
            return probe;
        probe.new_path = new_root + probe.old_path.substr(old_root.size());
        for (const auto &sample : samples)
        {
            const std::string stored = normalize(sample.file_path);
            if (stored.size() <= probe.old_path.size() || stored.compare(0, probe.old_path.size(), probe.old_path) != 0 ||
                stored[probe.old_path.size()] != '/')
                continue; // not under this location
            ++probe.sampled;
            std::error_code ec;
            const std::filesystem::path candidate = probe.new_path + stored.substr(probe.old_path.size());
            if (!std::filesystem::is_regular_file(candidate, ec) || ec)
                continue;
            if (sample.size > 0)
            {
                const auto size = std::filesystem::file_size(candidate, ec);
                if (ec || size != sample.size)
                    continue;
            }
            ++probe.matched;
        }
        return probe;
    }

    // ---- OFFLINE-1, part 1: the volume watcher

    namespace
    {
        std::vector<std::string> removableRoots(const std::vector<std::string> &mounts)
        {
            std::vector<std::string> roots;
            for (const auto &m : mounts)
            {
                const std::string n = normalize(m);
                if (n != "/" && MediaAvailability::deriveVolumeRoot(n) == n)
                    roots.push_back(n);
            }
            std::sort(roots.begin(), roots.end());
            roots.erase(std::unique(roots.begin(), roots.end()), roots.end());
            return roots;
        }
    }

    VolumeWatcher &VolumeWatcher::instance()
    {
        static VolumeWatcher watcher;
        return watcher;
    }

    std::vector<VolumeWatcher::Change> VolumeWatcher::diff(const std::vector<std::string> &before,
                                                           const std::vector<std::string> &after)
    {
        const auto was = removableRoots(before), is = removableRoots(after);
        std::vector<Change> changes;
        for (const auto &root : was)
            if (!std::binary_search(is.begin(), is.end(), root))
                changes.push_back({root, false});
        for (const auto &root : is)
            if (!std::binary_search(was.begin(), was.end(), root))
                changes.push_back({root, true});
        std::sort(changes.begin(), changes.end(),
                  [](const Change &a, const Change &b) { return a.volume_root < b.volume_root; });
        return changes;
    }

    std::vector<VolumeWatcher::Change> VolumeWatcher::poll(const std::vector<std::string> &now)
    {
        const auto roots = removableRoots(now);
        if (!primed_)
        {
            // What is mounted when the watcher starts is not news.
            primed_ = true;
            reported_ = roots;
            pending_ = roots;
            return {};
        }
        std::vector<Change> settled;
        if (roots == pending_ && roots != reported_)
        {
            settled = diff(reported_, roots);
            reported_ = roots;
        }
        pending_ = roots;
        return settled;
    }

    void VolumeWatcher::start(Listener listener, std::chrono::milliseconds interval, MountReader reader)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (running_)
            return;
        running_ = true;
        primed_ = false;
        if (!reader)
            reader = [] { return MediaAvailability::mountedFilesystems(); };
        thread_ = std::thread([this, listener = std::move(listener), interval, reader = std::move(reader)] {
            std::unique_lock<std::mutex> lock(mutex_);
            while (running_)
            {
                lock.unlock();
                std::vector<Change> changes;
                try
                {
                    changes = poll(reader());
                    for (const auto &change : changes)
                        if (listener)
                            listener(change);
                }
                catch (...)
                {
                    // A listener or a reader that throws must not end the watch.
                }
                lock.lock();
                cv_.wait_for(lock, interval, [this] { return !running_; });
            }
        });
    }

    void VolumeWatcher::stop()
    {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (!running_)
                return;
            running_ = false;
        }
        cv_.notify_all();
        if (thread_.joinable())
            thread_.join();
    }
}
