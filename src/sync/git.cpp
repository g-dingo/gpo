#include <gpo/trace.hpp>
#include "sync.hpp"

namespace gpo::syncer {
namespace {
// Only trees created by this full-clone implementation can be reset in place.
// Never follow a symlink to another checkout or use a legacy shallow clone.
bool directory(const fs::path& path) {
    std::error_code ec;
    return fs::is_directory(fs::symlink_status(path, ec));
}

Task<string> git_line(Client& client, const fs::path& dir, Names command) {
    string result;
    co_await client.run(dir, std::move(command), [&](string_view data) {
        if (result.size() + data.size() > 4096)
            throw runtime_error("Unexpected Git response");
        result += data;
    });
    if (result.ends_with('\n'))
        result.pop_back();
    co_return result;
}
} // namespace

bool full_clone(const fs::path& dir, const string& url) {
    const auto git = dir / ".git", identity = git / "gpo-source";
    return directory(dir) && directory(git) && fs::is_regular_file(fs::symlink_status(identity)) &&
           !fs::exists(git / "shallow") && read_file(identity) == url;
}

Task<void> clone_git(Client& client, const fs::path& dir, const string& url) {
    co_await client.run(dir, args("git", "clone", "--quiet", "--no-recurse-submodules", "--", url, "."));
    if (!directory(dir / ".git") || !directory(dir / "profiles") || fs::exists(dir / ".git/shallow"))
        throw runtime_error("Expected a complete overlay checkout");
    publish(dir / ".git/gpo-source", url);
}

// Return false only if a fresh clone must negotiate a different object format.
Task<bool> refresh_git(Client& client, const fs::path& dir, const string& url) {
    if (!full_clone(dir, url))
        throw runtime_error("Not a managed full Git clone");
    const auto previous = co_await git_line(client, dir, args("git", "rev-parse", "--verify", "HEAD"));
    try {
        // Fetch HEAD explicitly so renaming the remote default branch also works.
        // Use the registry URL even if someone changed the local remote config.
        co_await client.run(dir, args("git", "fetch", "--quiet", "--force", "--prune", "--prune-tags",
                                      "--no-recurse-submodules", "--", url, "+HEAD:refs/gpo/upstream",
                                      "+refs/heads/*:refs/remotes/origin/*"));
    } catch (const std::exception& e) {
        string_view why = e.what();
        if (why.contains("mismatched algorithms") || why.contains("object format mismatch") ||
            why.contains("incompatible object format")) {
            gpo::log_exception();
            co_return false;
        }
        throw;
    }
    const auto kind =
        co_await git_line(client, dir, args("git", "cat-file", "-t", "refs/gpo/upstream:profiles"));
    if (kind != "tree")
        throw runtime_error("Upstream has no overlay profiles directory");
    // Discard any changes in the indexer's own disposable worktree only. Never
    // merge local commits into a remote overlay. Roll back checkout failures.
    std::exception_ptr failure;
    try {
        co_await client.run(dir, args("git", "reset", "--quiet", "--hard", "refs/gpo/upstream"));
        co_await client.run(dir, args("git", "clean", "-ffdxq"));
        if (!directory(dir / "profiles"))
            throw runtime_error("Invalid overlay checkout after update");
    } catch (...) {
        failure = std::current_exception();
    }
    if (failure) {
        co_await client.run(dir, args("git", "reset", "--quiet", "--hard", previous));
        std::rethrow_exception(failure);
    }
    co_return true;
}
} // namespace gpo::syncer
