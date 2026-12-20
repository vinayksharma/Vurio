#pragma once

// CAT-2 (docs/todo_catalogue.md §4): a server runs on one catalogue for its
// whole life, so switching catalogues means starting again. The server does
// that itself: it shuts down the usual way and then replaces its own process
// image, keeping its pid, its place in the launch group and its log.

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <fcntl.h>
#include <functional>
#include <mutex>
#include <string>
#include <unistd.h>
#include <vector>
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif

namespace MediaDedup::Core
{
    class ProcessRestart
    {
    public:
        // From main(), before anything else looks at the arguments.
        static void remember(int argc, char **argv)
        {
            auto &s = state();
            s.args.assign(argv, argv + argc);
        }

        // How to begin an orderly shutdown (the same path a quit takes).
        static void setTrigger(std::function<void()> trigger)
        {
            auto &s = state();
            std::lock_guard<std::mutex> lock(s.mutex);
            s.trigger = std::move(trigger);
        }

        // The restart is decided: whatever ends this run, it starts again.
        // Set before the client hears about it, because a client that
        // leaves at once ends the run by itself.
        static void arm() { state().requested.store(true); }

        static void request()
        {
            auto &s = state();
            std::function<void()> trigger;
            {
                std::lock_guard<std::mutex> lock(s.mutex);
                trigger = s.trigger;
            }
            s.requested.store(true);
            if (trigger)
                trigger();
        }

        static bool requested() { return state().requested.load(); }

        // The arguments a restarted server gets: everything it was started
        // with except the catalogue it was told to open then. The choice now
        // is the one recorded in the app database.
        static std::vector<std::string> restartArguments(const std::vector<std::string> &args)
        {
            std::vector<std::string> out;
            for (size_t i = 0; i < args.size(); ++i)
            {
                const std::string &a = args[i];
                if (i > 0 && a.rfind("--catalogue", 0) == 0)
                {
                    if (a == "--catalogue" && i + 1 < args.size())
                        ++i; // its value
                    continue;
                }
                out.push_back(a);
            }
            return out;
        }

        // Call last, when everything is shut down. Returns only if the
        // process could not be replaced.
        static void execNow()
        {
            auto &s = state();
            if (s.args.empty())
                return;
            std::vector<std::string> args = restartArguments(s.args);
            std::string path = args[0];
#ifdef __APPLE__
            char buffer[4096];
            uint32_t size = sizeof(buffer);
            if (_NSGetExecutablePath(buffer, &size) == 0)
                path = buffer;
#endif
            ::unsetenv("VURIO_CATALOGUE");
            std::vector<char *> argv;
            for (auto &a : args)
                argv.push_back(a.data());
            argv.push_back(nullptr);
            // Nothing of the old server's may leak into the new one. Marked,
            // not closed: the system guards some descriptors of its own and
            // kills a process that closes them.
            for (int fd = 3, max = ::getdtablesize(); fd < max; ++fd)
                ::fcntl(fd, F_SETFD, FD_CLOEXEC);
            ::execv(path.c_str(), argv.data());
            ::perror(("Could not restart " + path).c_str());
        }

    private:
        struct State
        {
            std::vector<std::string> args;
            std::mutex mutex;
            std::function<void()> trigger;
            std::atomic<bool> requested{false};
        };
        static State &state()
        {
            static State s;
            return s;
        }
    };
}
