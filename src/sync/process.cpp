#include "sync.hpp"
#include <gpo/log.hpp>
#include <boost/process/v2/process.hpp>
#include <boost/process/v2/stdio.hpp>
#include <boost/process/v2/start_dir.hpp>
#include <boost/process/v2/environment.hpp>
#include <boost/asio/readable_pipe.hpp>
#include <cerrno>
#include <csignal>
#include <unistd.h>

namespace gpo::syncer {
namespace bp = boost::process::v2;
namespace {
// Run before exec, so even helpers started immediately belong to this job.
// Only async-signal-safe operations are permitted in the forked child.
struct OwnGroup {
    bp::error_code on_exec_setup(bp::posix::default_launcher&, const bp::filesystem::path&,
                                 const char* const*) const {
        if (::setpgid(0, 0) == -1)
            return {errno, bp::system_category()};
        return {};
    }
};

struct GroupGuard {
    pid_t pid;
    void signal(int sig) const noexcept {
        if (pid > 0)
            ::kill(-pid, sig);
    }
    // Cover cancellation by the parent nursery and exceptions as well.
    // The Boost.Process owner outlives this guard and reaps the direct child.
    ~GroupGuard() { signal(SIGKILL); }
};

Task<void> drain(asio::readable_pipe& pipe, std::function<void(string_view)> consume) {
    std::array<char, 32768> buf;
    for (;;) {
        try {
            auto n = co_await pipe.async_read_some(asio::buffer(buf), corral::asio_awaitable);
            if (consume)
                consume(string_view(buf.data(), n));
        } catch (const boost::system::system_error& e) {
            if (e.code() == asio::error::eof)
                co_return;
            throw;
        }
    }
}

bool transient(const string& error) {
    for (auto part : {"Failed to connect", "Could not connect to server", "Connection reset",
                      "Connection timed out", "Operation too slow", "early EOF", "error: 502", "error: 504"})
        if (error.contains(part))
            return true;
    return false;
}
} // namespace

Task<void> Client::run(fs::path cwd, Names words, std::function<void(string_view)> receive, int timeout) {
    const auto operation = words.front() + (words.size() > 1 ? " " + words[1] : "");
    const bool retry = words.front() == "git" && !receive && timeout == 0;
    if (words.front() == "git")
        words.insert(words.begin() + 1, {"-c", "core.hooksPath=/dev/null", "-c", "submodule.recurse=false"});
    if (timeout == 0)
        timeout = cfg.timeout;
    const auto command = bp::environment::find_executable(words.front());
    if (command.empty())
        throw runtime_error("Missing program " + words.front());
    words.erase(words.begin());
    for (int attempt = 0;; ++attempt) {
        asio::readable_pipe out(io), err(io);
        string error;
        bp::process child(io, command, words, OwnGroup{}, bp::process_start_dir(cwd.string()),
                          bp::process_stdio{nullptr, out, err});
        GroupGuard group{child.id()};
        auto collect = [&](string_view bytes) { error.append(bytes.substr(0, 16384 - error.size())); };
        // Waiting for the process concurrently with the pipes can lose output
        // in Boost.Process. Drain both to EOF first, then reap the child.
        std::exception_ptr failure;
        auto consume = [&](string_view bytes) {
            // A malformed log must not strand a child blocked on a full pipe.
            if (receive && !failure) {
                try {
                    receive(bytes);
                } catch (...) {
                    failure = std::current_exception();
                }
            }
        };
        auto finish = [&]() -> Task<int> {
            co_await corral::allOf(drain(out, consume), drain(err, collect));
            co_return co_await child.async_wait(corral::asio_awaitable);
        };
        auto [status, expired] =
            co_await corral::anyOf(finish(), corral::sleepFor(io, std::chrono::seconds(timeout)));
        if (!status) {
            // Cancelling a pipe read or async_wait does not stop the program.
            // anyOf has joined the cancelled operation. Never start a second
            // wait while the first one or either pipe read is outstanding.
            group.signal(SIGTERM);
            out.close();
            err.close();
            auto [exited, grace] = co_await corral::anyOf(child.async_wait(corral::asio_awaitable),
                                                          corral::sleepFor(io, std::chrono::seconds(10)));
            // The leader may have exited while a helper was ignoring SIGTERM.
            group.signal(SIGKILL);
            if (!exited)
                co_await child.async_wait(corral::asio_awaitable);
            group.pid = 0;
            throw runtime_error(operation + " (timed out)\n" + error);
        }
        group.pid = 0;
        if (failure)
            std::rethrow_exception(failure);
        if (*status == 0)
            co_return;
        if (!attempt && retry && transient(error)) {
            QUILL_LOG_WARNING(app_logger, "Retrying {} in 2 seconds in {}", operation, cwd.string());
            co_await corral::sleepFor(io, std::chrono::seconds(2));
            continue;
        }
        throw runtime_error(operation + " (exit status " + std::to_string(*status) + ")\n" + error);
    }
}
} // namespace gpo::syncer
