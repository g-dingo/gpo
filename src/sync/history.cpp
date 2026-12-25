#include <gpo/trace.hpp>
#include "sync.hpp"
#include "codec.hpp"
#include <charconv>
#include <algorithm>
#include <fstream>

namespace gpo::syncer {
namespace {
struct History {
    string url, head;
    bool merge_aware = false;
    bool tracks_updates = false;
    std::map<string, int64_t> added, updated;
    void record(string_view path, int64_t timestamp, bool addition) {
        if (timestamp <= 0 || !path.ends_with(".ebuild") || std::ranges::count(path, '/') != 2 ||
            !glz::validate_utf8(path.data(), path.size()))
            return;
        auto& latest = updated[string(path)];
        latest = std::max(latest, timestamp);
        if (!addition)
            return;
        auto [it, inserted] = added.try_emplace(string(path), timestamp);
        if (!inserted)
            it->second = std::min(it->second, timestamp);
    }
};

struct Revision {
    std::array<double, 2> date{};
    Names added, modified;
};

// Log output for a large repository can be many gigabytes. Retain at most
// one partial record between reads, including when a delimiter splits chunks.
struct Records {
    char separator;
    std::function<void(string_view)> emit;
    string pending;
    void consume(string_view data) {
        while (!data.empty()) {
            auto split = data.find(separator);
            pending.append(data.substr(0, split));
            if (pending.size() > 64 * 1024 * 1024)
                throw runtime_error("Oversized history record");
            if (split == string_view::npos)
                return;
            if (!pending.empty())
                emit(pending);
            pending.clear();
            data.remove_prefix(split + 1);
        }
    }
};

bool oid(string_view s) {
    return (s.size() == 40 || s.size() == 64) &&
           std::ranges::all_of(s, [](unsigned char c) { return std::isxdigit(c); });
}
Task<Result<string>> revision(Client& client, const fs::path& dir, Names words) {
    string response;
    auto status = co_await client.run(dir, std::move(words), [&](string_view bytes) {
        response.append(bytes.substr(0, 256 - response.size()));
    });
    if (!status)
        co_return std::unexpected(status.error());
    while (!response.empty() && std::isspace(static_cast<unsigned char>(response.back())))
        response.pop_back();
    if (!oid(response))
        throw runtime_error("Invalid history revision");
    co_return response;
}

Task<Status> git_dates(Client& client, const fs::path& dir, const string& ref, History& history) {
    auto rev = co_await revision(client, dir, args("git", "rev-parse", "--verify", ref));
    if (!rev)
        co_return std::unexpected(rev.error());
    const auto& head = *rev;
    bool complete = history.merge_aware && history.tracks_updates;
    if (history.head == head && complete)
        co_return Status{};
    bool incremental = false;
    if (complete && oid(history.head)) {
        auto ancestor =
            co_await client.run(dir, args("git", "merge-base", "--is-ancestor", history.head, head));
        incremental = ancestor.has_value();
    }
    if (!incremental) {
        history.added.clear();
        history.updated.clear();
    }
    int64_t time = 0;
    bool awaiting_path = false, addition = false;
    Records fields{'\0',
                   [&](string_view field) {
                       if (awaiting_path) {
                           history.record(field, time, addition);
                           awaiting_path = false;
                       } else if (field.starts_with('/')) {
                           auto end = field.data() + field.size();
                           auto parsed = std::from_chars(field.data() + 1, end, time);
                           if (parsed.ec != std::errc{} || parsed.ptr != end)
                               throw runtime_error("Invalid Git timestamp");
                       } else {
                           if (field.starts_with('\n'))
                               field.remove_prefix(1);
                           // Combined merges have one status per parent.
                           addition = field.find_first_not_of('A') == string_view::npos;
                           awaiting_path = true;
                       }
                   },
                   {}};
    // A Git path cannot start with '/'. NUL-delimited paths can contain newlines.
    auto words =
        args("git", "-c", "log.showSignature=false", "log", "--root", "--no-renames", "--no-ext-diff",
             "--no-textconv", "--diff-filter=AM", "--diff-merges=combined", "--format=%x00/%ct",
             "--name-status", "-z", incremental ? history.head + ".." + head : head, "--");
    auto status = co_await client.run(dir, std::move(words), [&](string_view data) { fields.consume(data); });
    if (!status)
        co_return status;
    if (awaiting_path || !fields.pending.empty())
        throw runtime_error("Incomplete Git log");
    history.head = head;
    history.merge_aware = true;
    history.tracks_updates = true;
    co_return Status{};
}

// Gentoo's generated sync mirrors include the metadata cache but do not
// preserve the original commit dates. Only those mirrors need a second tree.
Task<Status> development_tree(Client& client, const fs::path& dir, const string& url) {
    if (full_clone(dir, url)) {
        auto refreshed = co_await refresh_git(client, dir, url);
        if (!refreshed)
            co_return std::unexpected(refreshed.error());
        if (*refreshed)
            co_return Status{};
    }
    const auto temp = fs::path(dir.string() + ".incoming"), old = fs::path(dir.string() + ".previous");
    fs::remove_all(temp);
    fs::create_directory(temp);
    try {
        auto cloned = co_await clone_git(client, temp, url);
        if (!cloned) {
            fs::remove_all(temp);
            co_return cloned;
        }
        fs::remove_all(old);
        if (fs::exists(dir))
            fs::rename(dir, old);
        try {
            fs::rename(temp, dir);
        } catch (...) {
            if (fs::exists(old))
                fs::rename(old, dir);
            throw;
        }
        fs::remove_all(old);
        co_return Status{};
    } catch (...) {
        fs::remove_all(temp);
        throw;
    }
}

Task<Status> hg_history(Client& client, const fs::path& dir, History& history) {
    auto revision_result = co_await revision(client, dir, args("hg", "log", "-r", ".", "-T", "{node}"));
    if (!revision_result)
        co_return std::unexpected(revision_result.error());
    const auto& head = *revision_result;
    if (head == history.head && history.tracks_updates)
        co_return Status{};
    history.added.clear();
    history.updated.clear();
    Records lines{'\n',
                  [&](string_view row) {
                      auto rev = read_json<Revision>(row);
                      for (const auto& file : rev.added)
                          history.record(file, static_cast<int64_t>(rev.date[0]), true);
                      for (const auto& file : rev.modified)
                          history.record(file, static_cast<int64_t>(rev.date[0]), false);
                  },
                  {}};
    auto status = co_await client.run(dir,
                                      args("hg", "log", "-r", "ancestors(.)", "-T",
                                           "{dict(date=date, added=file_adds, modified=file_mods)|json}\\n"),
                                      [&](string_view data) { lines.consume(data); });
    if (!status)
        co_return status;
    if (!lines.pending.empty())
        throw runtime_error("Incomplete Mercurial log");
    history.head = head;
    history.tracks_updates = true;
    co_return Status{};
}
} // namespace

Task<Status> update_history(Client& client, const string& name, Overlay& entry) {
    if (entry.transport == "rsync" || entry.transport == "cvs")
        co_return Status{};
    auto base = client.cfg.state / "history", file = base / (name + ".json");
    auto generated = [](const string& url) {
        return url.contains("/gentoo-mirror/") || url.contains("/repo/sync/");
    };
    const bool mirror = entry.transport == "git" && generated(entry.source_url);
    const auto dir = mirror ? base / (name + ".upstream") : client.cfg.state / "repos" / name;
    std::vector<Source*> candidates;
    for (auto& source : entry.sources) {
        if (source.type != entry.transport)
            continue;
        if (mirror ? allowed_url(source.url, "git") && !generated(source.url)
                   : source.url == entry.source_url)
            candidates.push_back(&source);
    }
    if (mirror)
        std::stable_partition(candidates.begin(), candidates.end(),
                              [&](const auto* source) { return full_clone(dir, source->url); });
    string errors;
    for (auto* source : candidates) {
        const auto& url = source->url;
        try {
            History history;
            if (fs::is_regular_file(file)) {
                try {
                    history = read_json<History>(read_file(file));
                } catch (const std::exception&) { /* Rebuild an unreadable cache. */
                    gpo::log_exception();
                }
            }
            if (history.url != url) {
                history = {};
                history.url = url;
            }
            const auto previous = history.head;
            bool upgrade = !history.tracks_updates || (entry.transport == "git" && !history.merge_aware);
            Status status;
            if (entry.transport == "mercurial")
                status = co_await hg_history(client, dir, history);
            else {
                if (mirror) {
                    status = co_await development_tree(client, dir, url);
                    // A complete development checkout also verifies this URL.
                    if (status)
                        source->check = Check{true, {}};
                }
                if (status)
                    status = co_await git_dates(client, dir, "HEAD", history);
            }
            if (!status) {
                errors += url + "\n" + status.error() + "\n";
                continue;
            }
            if (upgrade || history.head != previous)
                publish(file, write_json(history));
            co_return Status{};
        } catch (const std::exception& e) {
            gpo::log_exception();
            errors += url + "\n" + e.what() + "\n";
        }
    }
    co_return std::unexpected(errors.empty() ? "No upstream history source." : errors);
}
} // namespace gpo::syncer
