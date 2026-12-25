#include "sync.hpp"
#include <gpo/log.hpp>
#include <quill/Frontend.h>
#include <boost/process/v2/process.hpp>
#include <boost/process/v2/stdio.hpp>
#include <boost/process/v2/start_dir.hpp>
#include <boost/process/v2/environment.hpp>
#include <boost/asio/readable_pipe.hpp>
#include <algorithm>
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

Task<bp::error_code> drain(asio::readable_pipe& pipe, std::function<void(string_view)> consume,
                           const GroupGuard& group, quill::Logger* logger, const char* stream) {
    std::array<char, 32768> buf;
    for (;;) {
        auto [ec, n] = co_await pipe.async_read_some(asio::buffer(buf), corral::asio_nothrow_awaitable);
        QUILL_LOG_TRACE_L2(logger, "pid {} {}: {} bytes, {}", group.pid, stream, n, ec.message());
        if (n && consume)
            consume(string_view(buf.data(), n));
        if (ec == asio::error::eof)
            co_return bp::error_code{};
        if (ec) {
            // The producer may otherwise block forever on the failed pipe.
            group.signal(SIGKILL);
            co_return ec;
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

Task<Status> Client::run(fs::path cwd, Names words, std::function<void(string_view)> receive, int timeout) {
    // Only use program and subcommand, never arbitrary arguments or remote URLs.
    string operation = words.front();
    if (operation == "git" || operation == "hg") {
        size_t i = 1;
        while (i < words.size() && words[i] == "-c")
            i += 2;
        if (i < words.size())
            operation += " " + words[i];
    } else if (operation == "rsync")
        operation += words[1] == "--list-only" ? " list" : " sync";
    else if (operation == "cvs")
        operation += std::ranges::find(words, "rlog") != words.end() ? " rlog" : " checkout";
    auto* logger = quill::Frontend::create_or_get_logger("sync." + operation, app_logger);
    logger->set_log_level(app_logger->get_log_level());
    const bool retry = words.front() == "git" && !receive && timeout == 0;
    if (words.front() == "git")
        words.insert(words.begin() + 1, {"-c", "core.hooksPath=/dev/null", "-c", "submodule.recurse=false"});
    if (timeout == 0)
        timeout = cfg.timeout;
    const auto command = bp::environment::find_executable(words.front());
    if (command.empty())
        co_return std::unexpected("Missing program " + words.front());
    words.erase(words.begin());
    for (int attempt = 0;; ++attempt) {
        asio::readable_pipe out(io), err(io);
        string error;
        bp::error_code ec;
        auto child = bp::posix::default_launcher{}(io, ec, command, words, OwnGroup{},
                                                   bp::process_start_dir(cwd.string()),
                                                   bp::process_stdio{nullptr, out, err});
        if (ec)
            co_return std::unexpected(operation + " (launch failed: " + ec.message() + ")");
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
        Result<int> status;
        auto finish = [&]() -> Task<void> {
            auto [stdout_ec, stderr_ec] = co_await corral::allOf(
                drain(out, consume, group, logger, "stdout"), drain(err, collect, group, logger, "stderr"));
            auto [wait_ec, code] = co_await child.async_wait(corral::asio_nothrow_awaitable);
            if (stdout_ec)
                status = std::unexpected(operation + " stdout: " + stdout_ec.message());
            else if (stderr_ec)
                status = std::unexpected(operation + " stderr: " + stderr_ec.message());
            else if (wait_ec)
                status = std::unexpected(operation + " wait: " + wait_ec.message());
            else
                status = code;
        };
        auto [finished, expired] =
            co_await corral::anyOf(finish(), corral::sleepFor(io, std::chrono::seconds(timeout)));
        if (!finished) {
            // Cancelling a pipe read or async_wait does not stop the program.
            // anyOf has joined the cancelled operation. Never start a second
            // wait while the first one or either pipe read is outstanding.
            group.signal(SIGTERM);
            out.close(ec);
            err.close(ec);
            auto [exited, grace] = co_await corral::anyOf(child.async_wait(corral::asio_nothrow_awaitable),
                                                          corral::sleepFor(io, std::chrono::seconds(10)));
            // The leader may have exited while a helper was ignoring SIGTERM.
            group.signal(SIGKILL);
            if (!exited)
                co_await child.async_wait(corral::asio_nothrow_awaitable);
            group.pid = 0;
            if (failure)
                std::rethrow_exception(failure);
            co_return std::unexpected(operation + " (timed out)\n" + error);
        }
        group.pid = 0;
        if (failure)
            std::rethrow_exception(failure);
        if (!status)
            co_return std::unexpected(status.error());
        if (*status == 0)
            co_return Status{};
        if (!attempt && retry && transient(error)) {
            QUILL_LOG_WARNING(app_logger, "Retrying {} in 2 seconds in {}", operation, cwd.string());
            co_await corral::sleepFor(io, std::chrono::seconds(2));
            continue;
        }
        co_return std::unexpected(operation + " (exit status " + std::to_string(*status) + ")\n" + error);
    }
}
} // namespace gpo::syncer
