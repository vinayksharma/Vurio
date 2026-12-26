#pragma once

#include <map>
#include <atomic>
#include <memory>
#include <string>
#include <vector>

namespace MediaDedup
{
    struct SubprocessResult
    {
        int exit_code = -1;
        bool timed_out = false;
        /// Killed because its SubprocessCancelScope was cancelled: nobody
        /// wants the result any more. Not a failure of the file.
        bool cancelled = false;

        bool ok() const { return !timed_out && exit_code == 0; }
    };

    /**
     * @brief Launch an external process and wait for it with a hard timeout.
     *
     * The child is placed in its OWN process group, and on timeout the whole
     * group is killed (SIGKILL) and the child reaped; the result has
     * timed_out = true. Killing the group (not just the child pid) means a
     * grandchild the tool shells out to (e.g. an ImageMagick delegate) cannot
     * survive the timeout as an orphan. A timeout_ms <= 0 waits without a
     * limit.
     *
     * `extra_env` entries are ADDED to the child's inherited environment
     * (overriding same-named inherited variables). Every magick launch must
     * pass ToolPaths::magickResourceEnv() here so the child runs
     * resource-limited (QW-4).
     *
     * When `capture_stdout` is non-null the child's stdout is redirected to a
     * pipe and accumulated into that string (drained concurrently with the
     * wait, so a chatty child cannot deadlock on a full pipe buffer).
     *
     * This is the ONLY sanctioned way to run the external `magick` binary —
     * a RAW file that stalls the decoder must never pin a pool thread forever.
     */
    SubprocessResult runProcessWithTimeout(const std::string &command,
                                           const std::vector<std::string> &args,
                                           int timeout_ms,
                                           const std::map<std::string, std::string> &extra_env = {},
                                           std::string *capture_stdout = nullptr);

    /**
     * @brief Makes the work of the current thread abandonable by key.
     *
     * While a scope is alive on a thread, every runProcessWithTimeout call
     * on that thread watches it: SubprocessCancelScope::cancel(key), from
     * any thread, kills the running child (its whole group) within one
     * poll, and any child started after it at once. The viewer uses it so
     * a preview nobody is looking at any more gives its slot back instead
     * of running a RAW decode to the end.
     *
     * Scopes do not nest: an inner scope replaces the outer one for its
     * lifetime. A key with several live scopes cancels all of them.
     */
    class SubprocessCancelScope
    {
    public:
        explicit SubprocessCancelScope(std::string key);
        ~SubprocessCancelScope();
        SubprocessCancelScope(const SubprocessCancelScope &) = delete;
        SubprocessCancelScope &operator=(const SubprocessCancelScope &) = delete;

        bool cancelled() const { return flag_->load(); }

        /// True when a live scope had this key.
        static bool cancel(const std::string &key);

    private:
        std::string key_;
        std::shared_ptr<std::atomic<bool>> flag_;
        std::shared_ptr<std::atomic<bool>> previous_;
    };

} // namespace MediaDedup
