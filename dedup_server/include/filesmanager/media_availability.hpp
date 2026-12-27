#pragma once

#include <chrono>
#include <cstdint>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace MediaDedup
{
    // Lightweight, non-blocking media availability detection based on the OS
    // mount table. It never stats individual file paths, so it cannot hang on a
    // disconnected network mount and is cheap regardless of how many files are
    // tracked. Availability is determined per *volume*: a file is available iff
    // the volume it resides on is currently mounted.
    class MediaAvailability
    {
    public:
        // Mount points of all currently-mounted filesystems (e.g. "/",
        // "/Volumes/USB"), separator-normalized with trailing slashes stripped
        // (MP-5: normalized once here instead of per lookup). Reads the
        // in-memory mount table only; safe to call concurrently from multiple
        // threads.
        static std::vector<std::string> mountedFilesystems();

        // Derives the "volume root" a path depends on: the removable mount point
        // under which the path lives ("/Volumes/<name>" on macOS, "/media/<user>/
        // <vol>" or "/mnt/<vol>" on Linux), or "/" when the path is on the boot
        // volume. Pure string analysis; no filesystem access.
        static std::string deriveVolumeRoot(const std::string &path);

        // True if the volume `path` resides on is currently mounted. Paths on the
        // boot volume are always available. `mounts` should come from
        // mountedFilesystems(); pass it in to compute availability for many paths
        // without re-reading the mount table each time.
        static bool isPathAvailable(const std::string &path,
                                    const std::vector<std::string> &mounts);

        // OFFLINE-1, part 2: is a volume that has just been mounted the
        // one a disconnected location lived on, back under another name?
        // The location's path is tried under the new volume root with its
        // own volume root taken off ("/Volumes/Old/Photos/2019" on
        // "/Volumes/New" gives "/Volumes/New/Photos/2019"), and each
        // sampled file is looked for there with its stored size (a size of
        // 0 = not known: existing is enough).
        struct RelinkSample
        {
            std::string file_path; // as stored, under the location's old path
            uint64_t size = 0;
        };
        struct RelinkProbe
        {
            std::string old_path;
            std::string new_path; // "" when the location was not on a removable volume
            int sampled = 0;
            int matched = 0;
            // At least 80 % of a sample of at least one file (the remap's
            // own rule).
            bool offer() const { return sampled > 0 && matched * 5 >= sampled * 4; }
        };
        static RelinkProbe probeRelink(const std::string &location_path, const std::string &new_volume_root,
                                       const std::vector<RelinkSample> &samples);
    };

    // OFFLINE-1, part 1: watches the mount table and reports a volume that
    // came or went. It reads the in-memory mount table only (never a file:
    // a hung network mount must not block), every `interval`, and reports
    // a change once two polls in a row agree on it, so a volume that
    // flickers during a remount is not reported twice.
    class VolumeWatcher
    {
    public:
        struct Change
        {
            std::string volume_root; // "/Volumes/USB"
            bool mounted = false;
        };
        using Listener = std::function<void(const Change &)>;
        using MountReader = std::function<std::vector<std::string>()>;

        static VolumeWatcher &instance();

        // The changes between two readings of the mount table, removable
        // volume roots only (a mount whose volume root is itself and not
        // "/"), sorted by root. Pure.
        static std::vector<Change> diff(const std::vector<std::string> &before, const std::vector<std::string> &after);

        // One poll: `now` is the mount table as read. Returns the changes
        // that are now settled (seen by two polls in a row) against what
        // was last reported. For tests and for the thread.
        std::vector<Change> poll(const std::vector<std::string> &now);

        // Starts the thread; a second start is ignored. `reader` defaults
        // to MediaAvailability::mountedFilesystems.
        void start(Listener listener, std::chrono::milliseconds interval = std::chrono::seconds(3),
                   MountReader reader = nullptr);
        // Stops and joins; returns promptly whatever the interval.
        void stop();

    private:
        std::mutex mutex_;
        std::condition_variable cv_;
        std::thread thread_;
        bool running_ = false;
        bool primed_ = false;
        std::vector<std::string> reported_; // the table the listener knows
        std::vector<std::string> pending_;  // the last reading, awaiting a second
    };
}
