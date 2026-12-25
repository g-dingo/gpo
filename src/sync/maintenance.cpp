#include "archive_limits.hpp"
#include <gpo/trace.hpp>
#include "sync.hpp"
#include "codec.hpp"
#include <algorithm>
#include <charconv>
#include <gpo/log.hpp>

namespace gpo::syncer {
using namespace std::chrono;
Task<void> last_change(Client& client, const string& name, Overlay& repo) {
    auto root = client.cfg.state / "repos" / name;
    if (repo.transport == "git" || repo.transport == "hg" || repo.transport == "mercurial") {
        try {
            string output;
            auto command = repo.transport == "git" ? args("git", "log", "-1", "--format=%ct", "HEAD")
                                                   : args("hg", "log", "-r", ".", "-T", "{date|hgdate}");
            auto status =
                co_await client.run(root, std::move(command), [&](string_view part) { output += part; });
            if (!status)
                QUILL_LOG_WARNING(app_logger, "{}: commit time unavailable: {}", name, status.error());
            else if (std::from_chars(output.data(), output.data() + output.size(), repo.last_change).ec ==
                     std::errc{})
                co_return;
        } catch (const std::exception& e) {
            gpo::log_exception();
            QUILL_LOG_WARNING(app_logger, "{}: commit time unavailable: {}", name, e.what());
        }
    }
    std::error_code ec;
    for (fs::recursive_directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
        auto file = it->path().filename();
        if (file == ".git" || file == ".hg" || file == "CVS") {
            it.disable_recursion_pending();
            continue;
        }
        if (!fs::is_regular_file(it->symlink_status(ec)))
            continue;
        auto t = it->last_write_time(ec);
        if (!ec)
            repo.last_change =
                std::max(repo.last_change, floor<seconds>(file_clock::to_sys(t)).time_since_epoch().count());
    }
    if (ec)
        repo.last_change = 0;
}

namespace {
struct ArchiveStatus {
    bool archived = false;
    int64_t next = 0;
};
struct Cache {
    std::map<string, ArchiveStatus> projects;
    std::map<string, Budget> hosts;
};
struct Response {
    std::optional<bool> archived;
};
string endpoint(const Overlay& repo) {
    string url = repo.source_url;
    if (url.empty() && !repo.sources.empty())
        url = repo.sources.front().url;
    if (!url.starts_with("https://") && !url.starts_with("git://") && !url.starts_with("http://"))
        return {};
    url.erase(0, url.find("://") + 3);
    auto slash = url.find('/');
    if (slash == string::npos)
        return {};
    auto host = url.substr(0, slash);
    auto path = url.substr(slash + 1);
    if (path.ends_with('/'))
        path.pop_back();
    if (path.ends_with(".git"))
        path.resize(path.size() - 4);
    if (!path.contains('/'))
        return {};
    for (size_t i = 0;;) {
        auto j = path.find('/', i);
        if (!component(path.substr(i, j - i)))
            return {};
        if (j == string::npos)
            break;
        i = j + 1;
    }
    if (host == "gitlab.com") {
        string encoded;
        for (char c : path)
            encoded += c == '/' ? "%2F" : string(1, c);
        return "https://gitlab.com/api/v4/projects/" + encoded;
    }
    if (std::ranges::count(path, '/') != 1)
        return {};
    if (host == "github.com")
        return "https://api.github.com/repos/" + path;
    if (host == "codeberg.org")
        return "https://codeberg.org/api/v1/repos/" + path;
    return {};
}
} // namespace

Task<void> check_archives(Client& client, Registry& data, const std::set<string>& requested) {
    if (!client.cfg.xml.empty())
        co_return;
    auto file = client.cfg.state / "archives.json";
    Cache state;
    auto& cache = state.projects;
    if (fs::exists(file)) {
        try {
            state = read_json<Cache>(read_file(file));
        } catch (const std::exception&) {
            gpo::log_exception();
            QUILL_LOG_WARNING(app_logger, "Ignoring invalid archive cache");
        }
    }
    std::map<string, Names> projects;
    for (const auto& name : requested)
        if (auto key = endpoint(data.repos.at(name)); !key.empty())
            projects[key].push_back(name);
    Names order;
    for (const auto& [key, _] : projects) {
        cache.try_emplace(key);
        order.push_back(key);
    }
    std::ranges::sort(order, {}, [&](const string& key) { return cache.at(key).next; });
    auto timestamp = [] { return duration_cast<seconds>(system_clock::now().time_since_epoch()).count(); };
    Clock::time_point next_gitlab{};
    auto temp = client.cfg.state / "archive-response.json";
    for (const auto& key : order) {
        auto& status = cache.at(key);
        const auto now = timestamp();
        if (status.next > now)
            continue;
        auto host = key.substr(0, key.find('/', 8));
        auto& budget = state.hosts[host];
        if (!budget.reserve(now))
            continue;
        if (host == "https://gitlab.com") {
            const auto delay = next_gitlab - Clock::now();
            if (delay > Clock::duration::zero())
                co_await corral::sleepFor(client.io, delay);
            next_gitlab = Clock::now() + seconds(1);
        }
        status.next = now + 86400;
        try {
            RateLimit limit;
            auto download = co_await client.download(key, temp, 1024 * 1024, true, &limit);
            const auto received = timestamp();
            if (budget.pause(limit, received)) {
                if (limit.status == 429)
                    status.next = budget.reset;
                QUILL_LOG_WARNING(
                    app_logger, "Pausing archive checks for {} for {} seconds (HTTP {}, quota exhausted: {})",
                    host, budget.reset - received, limit.status, limit.exhausted);
                publish(file, write_json(state));
            }
            if (!download) {
                if (limit.status != 429)
                    QUILL_LOG_WARNING(app_logger, "Archive status unavailable for {}: {}", key,
                                      download.error());
                continue;
            }
            auto result = read_json<Response>(read_file(temp));
            if (result.archived) {
                status.archived = *result.archived;
                status.next = now + 7 * 86400;
            }
        } catch (const std::exception& e) {
            gpo::log_exception();
            QUILL_LOG_WARNING(app_logger, "Archive status unavailable for {}: {}", key, e.what());
        }
    }
    for (const auto& [key, names] : projects)
        for (const auto& name : names)
            data.repos.at(name).archived = cache.at(key).archived;
    publish(file, write_json(state));
}
} // namespace gpo::syncer
