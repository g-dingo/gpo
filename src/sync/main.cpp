#include <gpo/trace.hpp>
#include "sync.hpp"
#include <gpo/log.hpp>
#include "codec.hpp"
#include <algorithm>
#include <charconv>
#include <csignal>
#include <cstdlib>
#include <iostream>
#include <optional>

namespace gpo::syncer {
namespace {
int number(string_view text, string_view option) {
    int value = 0;
    auto end = text.data() + text.size();
    auto result = std::from_chars(text.data(), end, value);
    if (result.ec != std::errc{} || result.ptr != end || value < 1)
        throw runtime_error("Expected a positive integer for " + string(option));
    return value;
}
Settings options(int argc, char** argv) {
    Settings cfg;
    // Keep direct gpo-sync invocations compatible with the environment.
    // Explicit arguments from gpo-job or the operator take precedence.
    struct Timeout {
        string_view flag;
        const char* key;
        int& seconds;
        std::optional<string> argument{};
    };
    Timeout timeouts[]{
        {"--sync-timeout", "GPO_SYNC_TIMEOUT", cfg.timeout},
        {"--connect-timeout", "GPO_CONNECT_TIMEOUT", cfg.connect},
        {"--stall-timeout", "GPO_STALL_TIMEOUT", cfg.stall},
        {"--feed-timeout", "GPO_FEED_TIMEOUT", cfg.feed_timeout},
        {"--check-timeout", "GPO_CHECK_TIMEOUT", cfg.check_timeout},
    };
    if (auto path = std::getenv("GPO_CUSTOM_OVERLAYS"))
        cfg.custom = path;
    for (int i = 1; i < argc; ++i) {
        string option = argv[i];
        auto next = [&]() {
            if (++i == argc)
                throw runtime_error("Missing value for " + option);
            return string(argv[i]);
        };
        if (option == "--state")
            cfg.state = next();
        else if (option == "--xml")
            cfg.xml = next();
        else if (option == "--custom-overlays")
            cfg.custom = next();
        else if (option == "--jobs") {
            cfg.jobs = number(next(), "--jobs (GPO_JOBS)");
            if (cfg.jobs > 16)
                throw runtime_error("--jobs (GPO_JOBS) must be between 1 and 16");
        } else if (auto t = std::ranges::find(timeouts, option, &Timeout::flag); t != std::end(timeouts))
            t->argument = next();
        else if (option == "--list")
            cfg.list = true;
        else if (option == "--no-history")
            cfg.history = false;
        else if (option == "--all" || option == "all")
            cfg.all = true;
        else if (option == "--keep-going")
            cfg.keep = true;
        else if (option == "--rsync")
            cfg.rsync = true;
        else if (component(option))
            cfg.names.insert(option);
        else
            throw runtime_error("Invalid argument " + option);
    }
    for (const auto& t : timeouts) {
        const char* value = t.argument ? t.argument->c_str() : std::getenv(t.key);
        if (!value || (!*value && !t.argument))
            continue;
        const auto label = string(t.flag) + " (" + t.key + ")";
        t.seconds = number(value, label);
        if (t.seconds > 86400)
            throw runtime_error(label + " may not exceed 86400 seconds");
    }
    cfg.state = fs::absolute(cfg.state);
    return cfg;
}

Task<Result<Registry>> registry(Client& client) {
    const auto& cfg = client.cfg;
    if (!cfg.xml.empty() && !cfg.xml.starts_with("https://") && !cfg.xml.starts_with("http://"))
        co_return catalog(read_file(cfg.xml), cfg.custom);
    Names urls{
        "https://raw.githubusercontent.com/gentoo/api-gentoo-org/master/files/overlays/repositories.xml",
        "https://api.gentoo.org/overlays/repositories.xml"};
    if (!cfg.xml.empty())
        urls.assign(1, cfg.xml);
    auto path = cfg.state / "work/.layman.xml";
    string errors;
    for (const auto& url : urls) {
        try {
            auto result = co_await client.download(url, path, 16 * 1024 * 1024);
            if (!result) {
                errors += url + " " + result.error() + "\n";
                continue;
            }
        } catch (const std::exception& e) {
            gpo::log_exception();
            errors += url + " " + e.what() + "\n";
            continue;
        }
        co_return catalog(read_file(path), cfg.custom);
    }
    co_return std::unexpected("Registry download failed\n" + errors);
}

bool valid_tree(const fs::path& path) {
    std::error_code ec;
    return fs::is_directory(fs::symlink_status(path, ec)) &&
           fs::is_directory(fs::symlink_status(path / "profiles", ec));
}

Task<Status> checkout(Client& client, const Source& s, const fs::path& stage) {
    const string& url = s.url;
    fs::remove_all(stage);
    Status status;
    if (s.type == "cvs") {
        status = co_await client.run(stage.parent_path(), cvs_command(s, stage));
    } else {
        fs::create_directory(stage);
        if (s.type == "git") {
            status = co_await clone_git(client, stage, url);
        } else if (s.type == "mercurial") {
            status =
                co_await client.run(stage, args("hg", "clone", "-q", "--noninteractive", "--", url, "."));
        } else if (s.type == "rsync") {
            const auto directory = url.ends_with('/') ? url : url + "/";
            status = co_await client.run(
                stage, args("rsync", "-rt", "--timeout=" + std::to_string(client.cfg.stall),
                            "--contimeout=" + std::to_string(client.cfg.connect), "--", directory, "."));
        } else
            throw runtime_error("Unknown transport");
    }
    if (!status)
        co_return status;
    if (!valid_tree(stage))
        co_return std::unexpected("Checkout has no overlay profiles directory");
    co_return Status{};
}

// Transient URL checks must never become part of the checkout identity.
string identity_of(const Source& s) {
    return write_json(Source{s.type, s.url, s.module});
}
void activate(Overlay& repo, const Source& s) {
    repo.source_url = s.url;
    repo.transport = s.type;
    repo.source_module = s.module;
    repo.repository = browse(repo, s);
}
bool reuse(const fs::path& base, const string& name, Overlay& repo) {
    const auto marker = base / "managed" / name;
    if (!fs::is_regular_file(marker) || !valid_tree(base / "repos" / name))
        return false;
    auto old = read_file(marker);
    for (const auto& s : repo.sources)
        if (s.url == old) {
            auto identity = base / "identities" / name;
            if (fs::exists(identity)) {
                if (read_file(identity) != identity_of(s))
                    continue;
            } else if (s.type != "git" && s.type != "rsync")
                continue;
            activate(repo, s);
            return true;
        }
    return false;
}

Task<Status> sync_one(Client& client, const string& name, Overlay& entry) {
    const auto& base = client.cfg.state;
    auto dest = base / "repos" / name, marker = base / "managed" / name, old = base / "previous" / name;
    if (fs::exists(dest) && !fs::is_regular_file(marker))
        throw runtime_error("Refusing to replace an unmanaged checkout");
    auto work = base / "work" / name, stage = work / "tree";
    fs::create_directories(work);
    std::vector<Source*> candidates;
    string errors;
    for (auto& s : entry.sources) {
        if (s.type == "rsync" && !client.cfg.rsync)
            errors += "Enable rsync with GPO_RSYNC=1.\n";
        else if (s.type == "cvs" || (s.type != "homepage" && allowed_url(s.url, s.type)))
            candidates.push_back(&s);
        else
            errors += "Unsupported or invalid " + s.type + " source.\n";
    }
    // Exhaust anonymous Git sources before checking out any other transport.
    // The remaining URLs get metadata-only probes in check_sources().
    const string last = fs::is_regular_file(marker) ? read_file(marker) : "";
    const bool reusable = !last.empty() && full_clone(dest, last);
    auto tier = [&](const Source* s) {
        if (s->type != "git")
            return s->type == "rsync" ? 6 : s->url.starts_with("https://") ? 4 : 5;
        if (reusable && s->url == last)
            return 0;
        if (s->url.starts_with("https://github.com/"))
            return 1;
        return s->url.starts_with("https://") ? 2 : 3;
    };
    std::stable_sort(candidates.begin(), candidates.end(), [&](auto a, auto b) { return tier(a) < tier(b); });
    for (auto src : candidates) {
        const auto started = Clock::now();
        QUILL_LOG_INFO(app_logger, "Syncing {} via {} {}", name, src->type, src->url);
        Status status;
        try {
            if (src->type == "git" && src->url == last && full_clone(dest, src->url)) {
                auto updated = co_await refresh_git(client, dest, src->url);
                if (!updated)
                    status = std::unexpected(updated.error());
                else if (*updated) {
                    src->check = Check{true, {}};
                    activate(entry, *src);
                    co_return Status{};
                }
            }
            if (status)
                status = co_await checkout(client, *src, stage);
        } catch (const std::exception& e) {
            gpo::log_exception();
            status = std::unexpected(e.what());
        }
        if (!status) {
            QUILL_LOG_WARNING(app_logger, "Syncing {} via {} {} failed after {} ms", name, src->type,
                              src->url, elapsed_ms(started));
            src->check = Check{false, "Checkout failed"};
            errors += src->url + "\n" + status.error() + "\n";
            fs::remove_all(stage);
            continue;
        }
        src->check = Check{true, {}};
        fs::remove_all(old);
        if (fs::exists(dest))
            fs::rename(dest, old);
        try {
            fs::rename(stage, dest);
            publish(base / "identities" / name, identity_of(*src));
            publish(marker, src->url);
        } catch (...) {
            if (fs::exists(dest))
                fs::rename(dest, stage);
            if (fs::exists(old))
                fs::rename(old, dest);
            throw;
        }
        fs::remove_all(old);
        activate(entry, *src);
        co_return Status{};
    }
    co_return std::unexpected(errors.empty() ? "No sources listed for this overlay." : errors);
}

struct Queue {
    Registry& data;
    Names pending;
    size_t cursor = 0;
};

string diagnostic(string message) {
    if (!glz::validate_utf8(message.data(), message.size()))
        for (char& c : message)
            if (static_cast<unsigned char>(c) > 127)
                c = '?';
    return message;
}

Task<void> worker(Client& client, Queue& q) {
    auto& data = q.data;
    // All workers run on the same io_context thread. No suspension between
    // checking the cursor and claiming a name.
    while (q.cursor < q.pending.size()) {
        const auto& name = q.pending[q.cursor++];
        auto& entry = data.repos.at(name);
        const auto started = Clock::now();
        Status result;
        try {
            result = co_await sync_one(client, name, entry);
        } catch (const std::exception& e) {
            gpo::log_exception();
            result = std::unexpected(e.what());
        }
        if (!result) {
            data.sync_errors[name] = diagnostic(result.error());
            QUILL_LOG_WARNING(app_logger, "Skipped {}: {}", name, data.sync_errors[name]);
            if (!client.cfg.keep || !reuse(client.cfg.state, name, entry))
                continue;
        } else if (data.history) {
            try {
                result = co_await update_history(client, name, entry);
            } catch (const std::exception& e) {
                gpo::log_exception();
                result = std::unexpected(e.what());
            }
            if (!result) {
                data.history_errors[name] = diagnostic(result.error());
                QUILL_LOG_WARNING(app_logger, "{}: history unavailable: {}", name, data.history_errors[name]);
            }
        }
        co_await last_change(client, name, entry);
        data.selected.push_back(name);
        QUILL_LOG_INFO(app_logger, "Synced {} via {} in {} ms", name, entry.transport, elapsed_ms(started));
    }
}

Task<void> pool(Client& client, Queue& q) {
    CORRAL_WITH_NURSERY(workers) {
        for (int i = 0; i < client.cfg.jobs && size_t(i) < q.pending.size(); ++i)
            workers.start(worker, std::ref(client), std::ref(q));
        co_return corral::join;
    };
}
} // namespace

template <class Item, class Reader>
Task<std::vector<Item>> fetch_archive(Client& client, string label, const char* setting_name, string url,
                                      string& warning, Reader reader) {
    std::vector<Item> archive;
    const auto* setting = std::getenv(setting_name);
    if (setting && *setting)
        url = setting;
    else if (!client.cfg.xml.empty())
        co_return archive;
    if (url == "off")
        co_return archive;
    if (!allowed_url(url, "git"))
        throw runtime_error(string("Invalid ") + setting_name);
    const auto cache = client.cfg.state / (label + ".json");
    const auto stage = client.cfg.state / "work" / (".gentoo-" + label);
    Status result;
    try {
        fs::remove_all(stage);
        QUILL_LOG_INFO(app_logger, "Syncing Gentoo {} via git {}", label, url);
        result = co_await client.run(stage.parent_path(),
                                     args("git", "clone", "--depth=1", "--quiet", "--no-recurse-submodules",
                                          "--", url, stage.filename().string()));
        if (result) {
            archive = reader(stage);
            if (archive.empty())
                result = std::unexpected("No readable archive entries");
            else
                publish(cache, write_json(archive));
        }
    } catch (const std::exception& e) {
        gpo::log_exception();
        result = std::unexpected(e.what());
    }
    if (!result) {
        QUILL_LOG_WARNING(app_logger, "Gentoo {} refresh failed: {}", label, result.error());
        if (fs::is_regular_file(fs::symlink_status(cache))) {
            try {
                archive = read_json<std::vector<Item>>(read_file(cache));
            } catch (const std::exception& error) {
                gpo::log_exception();
                QUILL_LOG_WARNING(app_logger, "Unreadable Gentoo {} cache: {}", label, error.what());
            }
        }
        const string title = label == "glsa" ? "GLSAs" : "news";
        warning = archive.empty() ? label == "glsa" ? "Gentoo GLSA archive unavailable."
                                                    : "Gentoo news archive unavailable."
                                  : "Showing cached Gentoo " + title + ".";
    }
    co_return archive;
}

Task<void> gentoo_news(Client& client, Registry& data) {
    auto archive = co_await fetch_archive<News>(
        client, "news", "GPO_NEWS_URL", "https://github.com/gentoo/gentoo-news.git", data.news_warning,
        [](const fs::path& path) { return read_news(path, "gentoo"); });
    for (auto& item : archive) {
        if (std::ranges::none_of(data.news,
                                 [&](const News& row) { return row.repo == "gentoo" && row.id == item.id; }))
            data.news.push_back(std::move(item));
    }
    std::ranges::stable_sort(data.news, [](const News& a, const News& b) {
        return std::tie(a.date, a.id) > std::tie(b.date, b.id);
    });
}

Task<void> gentoo_glsa(Client& client, Registry& data) {
    auto archive = co_await fetch_archive<Advisory>(client, "glsa", "GPO_GLSA_URL",
                                                    "https://anongit.gentoo.org/git/data/glsa.git",
                                                    data.glsa_warning, read_glsa);
    if (archive.empty())
        co_return;
    std::map<string, Advisory> items;
    for (auto& item : data.glsa)
        items.insert_or_assign(item.id, std::move(item));
    for (auto& item : archive)
        if (data.glsa_warning.empty())
            items.insert_or_assign(item.id, std::move(item));
        else
            items.try_emplace(item.id, std::move(item));
    data.glsa.clear();
    for (auto& [id, item] : items)
        data.glsa.push_back(std::move(item));
    std::ranges::sort(data.glsa, [](const Advisory& a, const Advisory& b) {
        return std::tie(a.date, a.id) > std::tie(b.date, b.id);
    });
}

Task<Status> synchronize(Client& client) {
    const auto& cfg = client.cfg;
    for (auto sub : {"repos", "managed", "identities", "work", "previous", "history"})
        fs::create_directories(cfg.state / sub);
    auto loaded = co_await registry(client);
    if (!loaded)
        co_return std::unexpected(loaded.error());
    auto& data = *loaded;
    data.history = cfg.history;
    if (cfg.list) {
        for (const auto& [name, entry] : data.repos)
            std::cout << name << '\t' << entry.description << '\n';
        co_return Status{};
    }
    auto names = cfg.names;
    if (!cfg.all && names.empty())
        names.insert("guru");
    names.insert("gentoo");
    if (cfg.all)
        for (const auto& [name, entry] : data.repos)
            names.insert(name);
    for (const auto& name : names)
        if (!data.repos.contains(name))
            co_return std::unexpected("Unknown overlay " + name);
    Queue q{data, {names.begin(), names.end()}};
    co_await pool(client, q);
    for (auto& [name, _] : data.sync_errors)
        data.failed.push_back(name);
    for (auto& [name, _] : data.history_errors)
        data.missing_history.push_back(name);
    if (std::ranges::find(data.selected, "gentoo") == data.selected.end() ||
        (!cfg.keep && !data.failed.empty()))
        co_return std::unexpected("Sync incomplete. " + std::to_string(data.failed.size()) + " failed.");
    std::ranges::sort(data.selected, {},
                      [](const string& name) { return std::pair{name != "gentoo", name}; });
    co_await check_sources(client, data, names);
    co_await check_feeds(client, data, names);
    co_await check_archives(client, data, names);
    read_metadata(cfg.state / "repos", data);
    co_await gentoo_news(client, data);
    co_await gentoo_glsa(client, data);
    publish(cfg.state / "registry.json", write_json(data));
    QUILL_LOG_INFO(app_logger, "{} selected, {} sync failures", data.selected.size(), data.failed.size());
    co_return Status{};
}
} // namespace gpo::syncer

int main(int argc, char** argv) {
    using namespace gpo::syncer;
    try {
        gpo::Logging logging("SYNC");
        auto cfg = options(argc, argv);
        std::signal(SIGPIPE, SIG_IGN);
        setenv("LC_ALL", "C.UTF-8", 1);
        setenv("GIT_ALLOW_PROTOCOL", "https:http:git", 1);
        setenv("GIT_TERMINAL_PROMPT", "0", 1);
        setenv("GIT_NO_LAZY_FETCH", "1", 1);
        setenv("GIT_NO_REPLACE_OBJECTS", "1", 1);
        setenv("GIT_HTTP_LOW_SPEED_LIMIT", "100", 1);
        setenv("GIT_HTTP_LOW_SPEED_TIME", std::to_string(cfg.stall).c_str(), 1);
        setenv("HGPLAIN", "1", 1);
        asio::io_context io;
        Client client(io, cfg);
        // Each client owns a separate process group. Cancel the nursery on
        // shutdown so every active job cleans up its own descendants.
        asio::signal_set signals(io, SIGINT, SIGTERM);
        auto [done, signal] =
            corral::run(io, corral::anyOf(synchronize(client), signals.async_wait(corral::asio_awaitable)));
        if (signal)
            return 128 + *signal;
        if (!*done) {
            std::cerr << "gpo-sync: " << done->error() << '\n';
            return 1;
        }
    } catch (const std::exception& e) {
        gpo::log_exception();
        std::cerr << "gpo-sync: " << e.what() << '\n';
        return 1;
    }
}
