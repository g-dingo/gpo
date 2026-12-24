#include "sync.hpp"

namespace gpo::syncer {
namespace {
// Only trees created by this full-clone implementation can be reset in place.
// Never follow a symlink to another checkout or use a legacy shallow clone.
bool directory(const fs::path& path) {
    std::error_code ec;
    return fs::is_directory(fs::symlink_status(path, ec));
}

Task<Result<string>> git_line(Client& client, const fs::path& dir, Names command) {
    string result;
    auto status = co_await client.run(dir, std::move(command), [&](string_view data) {
        if (result.size() + data.size() > 4096)
            throw runtime_error("Unexpected Git response");
        result += data;
    });
    if (!status)
        co_return std::unexpected(status.error());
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

Task<Status> clone_git(Client& client, const fs::path& dir, const string& url) {
    auto status =
        co_await client.run(dir, args("git", "clone", "--quiet", "--no-recurse-submodules", "--", url, "."));
    if (!status)
        co_return status;
    if (!directory(dir / ".git") || !directory(dir / "profiles") || fs::exists(dir / ".git/shallow"))
        co_return std::unexpected("Expected a complete overlay checkout");
    publish(dir / ".git/gpo-source", url);
    co_return Status{};
}

// Return false only if a fresh clone must negotiate a different object format.
Task<Result<bool>> refresh_git(Client& client, const fs::path& dir, const string& url) {
    if (!full_clone(dir, url))
        throw runtime_error("Not a managed full Git clone");
    const auto previous = co_await git_line(client, dir, args("git", "rev-parse", "--verify", "HEAD"));
    if (!previous)
        co_return std::unexpected(previous.error());
    // Fetch HEAD explicitly so renaming the remote default branch also works.
    auto fetch = co_await client.run(
        dir, args("git", "fetch", "--quiet", "--force", "--prune", "--prune-tags", "--no-recurse-submodules",
                  "--", url, "+HEAD:refs/gpo/upstream", "+refs/heads/*:refs/remotes/origin/*"));
    if (!fetch) {
        const auto& why = fetch.error();
        if (why.contains("mismatched algorithms") || why.contains("object format mismatch") ||
            why.contains("incompatible object format"))
            co_return false;
        co_return std::unexpected(why);
    }
    const auto kind =
        co_await git_line(client, dir, args("git", "cat-file", "-t", "refs/gpo/upstream:profiles"));
    if (!kind)
        co_return std::unexpected(kind.error());
    if (*kind != "tree")
        co_return std::unexpected("Upstream has no overlay profiles directory");
    // Discard any changes in the indexer's own disposable worktree only. Never
    // merge local commits into a remote overlay. Roll back checkout failures.
    Status status;
    std::exception_ptr failure;
    try {
        status = co_await client.run(dir, args("git", "reset", "--quiet", "--hard", "refs/gpo/upstream"));
        if (status)
            status = co_await client.run(dir, args("git", "clean", "-ffdxq"));
        if (status && !directory(dir / "profiles"))
            status = std::unexpected("Invalid overlay checkout after update");
    } catch (...) {
        failure = std::current_exception();
    }
    if (!status || failure) {
        auto rollback = co_await client.run(dir, args("git", "reset", "--quiet", "--hard", *previous));
        if (failure)
            std::rethrow_exception(failure);
        if (!rollback)
            status.error() += "\nRollback failed: " + rollback.error();
        co_return std::unexpected(status.error());
    }
    co_return true;
}
} // namespace gpo::syncer
