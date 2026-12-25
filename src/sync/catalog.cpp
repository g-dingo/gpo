#include <gpo/trace.hpp>
#include "sync.hpp"
#include <gpo/log.hpp>
#include "codec.hpp"
#include <boost/url.hpp>
#include <pugixml.hpp>
#include <algorithm>
#include <fstream>
#include <sstream>

namespace gpo::syncer {
string read_file(const fs::path& path) {
    std::ifstream input(path, std::ios::binary);
    if (!input)
        throw runtime_error("Cannot read " + path.string());
    return string(std::istreambuf_iterator<char>(input), {});
}

void publish(const fs::path& path, const string& data) {
    auto tmp = path.parent_path() / ("." + path.filename().string() + ".next");
    std::ofstream out;
    out.exceptions(std::ios::badbit | std::ios::failbit);
    out.open(tmp, std::ios::binary);
    out << data;
    out.close();
    fs::rename(tmp, path);
}

bool component(string_view name) {
    return !name.empty() && name.size() <= 150 && name.front() != '.' && name.front() != '-' &&
           std::ranges::all_of(name, [](unsigned char c) {
               return std::isalnum(c) || string_view("_.+-").contains(char(c));
           });
}

bool allowed_url(const string& raw, const string& type) {
    auto url = boost::urls::parse_uri(raw);
    if (!url || url->has_userinfo() || url->host().empty() || url->has_query() || url->has_fragment() ||
        raw.contains('\\') || raw.contains('@') || url->encoded_path().empty())
        return false;
    auto scheme = url->scheme();
    if (type == "rsync")
        return scheme == "rsync";
    if (type == "git" && scheme == "git")
        return true;
    return (type == "git" || type == "mercurial" || type == "homepage") &&
           (scheme == "https" || scheme == "http");
}

static string clean(string text) {
    std::istringstream input(text);
    string result, word;
    while (input >> word) {
        if (!result.empty())
            result += " ";
        result += word;
    }
    return result;
}

static string field(pugi::xml_node node, const char* key) {
    return clean(node.child(key).child_value());
}

static bool module_path(string_view path) {
    if (path.empty())
        return false;
    for (;;) {
        auto sep = path.find('/');
        if (!component(path.substr(0, sep)))
            return false;
        if (sep == string_view::npos)
            return true;
        path.remove_prefix(sep + 1);
    }
}

Names cvs_command(const Source& source, const fs::path& stage) {
    // Layman uses user@host:/path/to/CVSROOT/module. A custom entry can
    // also specify a pserver root, optional port and a separate module.
    string root = source.url, module = source.module;
    if (root.starts_with(":pserver:"))
        root.erase(0, 9);
    auto at = root.find('@'), colon = root.find(':');
    auto slash = root.find('/');
    if (at == string::npos || colon == string::npos || slash == string::npos ||
        !(at < colon && colon < slash) || !component(root.substr(0, at)) ||
        !component(root.substr(at + 1, colon - at - 1)))
        throw runtime_error("Expected anonymous CVS user@host:/root/module");
    string port = root.substr(colon + 1, slash - colon - 1);
    if (port.size() > 5 || port.find_first_not_of("0123456789") != string::npos)
        throw runtime_error("Invalid CVS port");
    if (module.empty()) {
        auto last = root.rfind('/');
        module = root.substr(last + 1);
        root.resize(last);
    }
    if (root.size() <= slash || !module_path(string_view(root).substr(slash + 1)) || !module_path(module))
        throw runtime_error("Invalid CVS root or module");
    return args("cvs", "-f", "-q", "-d", ":pserver:" + root, "checkout", "-P", "-d",
                stage.filename().string(), module);
}

string browse(const Overlay& entry, const Source& s) {
    if (!s.url.starts_with("https://") && !s.url.starts_with("http://"))
        return entry.homepage;
    constexpr string_view prefix = "https://anongit.gentoo.org/git/";
    if (s.url.starts_with(prefix))
        return "https://cgit.gentoo.org/" + s.url.substr(prefix.size()) + "/";
    auto plain = s.url;
    if (plain.ends_with('/'))
        plain.pop_back();
    if (plain.ends_with(".git"))
        plain.resize(plain.size() - 4);
    if (entry.homepage == plain || entry.homepage == plain + "/")
        return entry.homepage;
    for (auto host :
         {"https://github.com/", "https://gitlab.com/", "https://codeberg.org/", "https://bitbucket.org/"})
        if (s.url.starts_with(host))
            return plain;
    return s.url;
}

struct CustomSource {
    string type, url, module;
};
struct Custom {
    string name, url, description, homepage, type, module;
    Names feeds;
    std::vector<CustomSource> url_sync;
    string url_homepage, url_feed;
    std::vector<OverlayOwner> owners;
};

Registry catalog(const string& xml, const fs::path& custom) {
    pugi::xml_document doc;
    if (xml.contains("<!ENTITY") || !doc.load_buffer(xml.data(), xml.size()) || !doc.child("repositories"))
        throw runtime_error("Invalid Layman registry");
    Registry data;
    for (auto node : doc.child("repositories").children("repo")) {
        auto name = field(node, "name");
        if (!component(name) || data.repos.contains(name))
            throw runtime_error("Invalid or duplicate overlay " + name);
        auto& entry = data.repos[name];
        for (auto owner : node.children("owner"))
            entry.owners.push_back({field(owner, "name"), field(owner, "email"), {}, {}, {}});
        const auto offset = node.offset_debug();
        if (offset > 0) {
            const auto start = static_cast<size_t>(offset - 1);
            const auto stop = xml.find("</repo>", start);
            if (stop != string::npos)
                entry.definition = xml.substr(start, stop + 7 - start);
        }
        entry.official = string_view(node.attribute("status").value()) == "official";
        entry.homepage = field(node, "homepage");
        entry.description = field(node, "description");
        for (auto desc : node.children("description"))
            if (string_view(desc.attribute("lang").value()) == "en") {
                entry.description = clean(desc.child_value());
                break;
            }
        for (auto feed : node.children("feed"))
            entry.feeds.push_back({clean(feed.child_value())});
        for (auto src : node.children("source")) {
            Source s{src.attribute("type").value(), clean(src.child_value()),
                     src.attribute("module").value()};
            if (s.type == "hg")
                s.type = "mercurial";
            entry.sources.push_back(s);
        }
        constexpr string_view old = "git://anongit.gentoo.org/";
        if (std::ranges::none_of(entry.sources, [](const Source& s) {
                return s.type == "git" && s.url.starts_with("https://");
            })) {
            for (const auto& src : entry.sources)
                if (src.type == "git" && src.url.starts_with(old)) {
                    auto path = src.url.substr(old.size());
                    if (module_path(path)) {
                        entry.sources.insert(entry.sources.begin(),
                                             Source{"git", "https://anongit.gentoo.org/git/" + path, {}});
                        entry.derived_https = true;
                    }
                    break;
                }
        }
    }
    if (data.repos.empty())
        throw runtime_error("Empty Layman registry");
    if (custom.empty())
        return data;
    std::vector<glz::raw_json> extra;
    try {
        extra = read_json<std::vector<glz::raw_json>, true>(read_file(custom));
    } catch (const std::exception&) {
        gpo::log_exception();
        throw runtime_error("Cannot read custom overlays. Expected a JSON array with name and url.");
    }
    for (const auto& raw : extra) {
        auto row = read_json<Custom, true>(raw.str);
        if (!row.url.empty())
            row.url_sync.insert(row.url_sync.begin(), CustomSource{row.type, row.url, row.module});
        if (row.url_sync.empty())
            throw runtime_error("Missing custom overlay URL");
        if (row.homepage.empty())
            row.homepage = row.url_homepage;
        if (!row.url_feed.empty())
            row.feeds.push_back(row.url_feed);
        if (!component(row.name) || row.name == "all" || row.name == "layman.xml" ||
            row.name == "registry.json")
            throw runtime_error("Invalid or reserved custom overlay name");
        if (data.repos.contains(row.name))
            throw runtime_error("Duplicate overlay " + row.name + " in the custom list or Layman");
        if (!row.homepage.empty()) {
            auto home = boost::urls::parse_uri(row.homepage);
            if (!home || home->has_userinfo() || home->host().empty() || home->has_query() ||
                home->has_fragment() || (home->scheme() != "https" && home->scheme() != "http"))
                throw runtime_error("Invalid custom homepage");
        }
        auto& entry = data.repos[row.name];
        entry.custom = true;
        entry.description = clean(row.description);
        entry.homepage = row.homepage;
        for (const auto& feed : row.feeds)
            entry.feeds.push_back({feed});
        entry.definition = raw.str;
        entry.owners = std::move(row.owners);
        for (const auto& target : row.url_sync) {
            const auto& url = target.url;
            auto kind = target.type;
            if (kind.empty())
                kind = url.starts_with("rsync://") ? "rsync" : "git";
            if (kind == "hg")
                kind = "mercurial";
            Source source{kind, url, target.module};
            if (kind == "cvs")
                cvs_command(source, "checkout");
            else if ((kind != "git" && kind != "rsync" && kind != "mercurial") || !allowed_url(url, kind) ||
                     !target.module.empty())
                throw runtime_error("Invalid custom overlay transport or URL for " + row.name);
            entry.sources.push_back(std::move(source));
        }
    }
    return data;
}

namespace {
bool is_feed(const string& body) {
    pugi::xml_document doc;
    if (body.contains("<!ENTITY") || !doc.load_buffer(body.data(), body.size()))
        return false;
    const auto root = doc.document_element();
    const string_view tag = root.name();
    if (tag == "rss" || tag == "rdf:RDF")
        return bool(root.child("channel"));
    if (tag == "feed")
        return string_view(root.attribute("xmlns").value()) == "http://www.w3.org/2005/Atom" ||
               root.child("title") || root.child("entry");
    return tag == "atom:feed" &&
           string_view(root.attribute("xmlns:atom").value()) == "http://www.w3.org/2005/Atom";
}

// Do not expose remote response bodies, redirect URLs or exception details.
string feed_error(string_view error) {
    if (error.starts_with("HTTP ") && error.size() >= 8 &&
        error.substr(5, 3).find_first_not_of("0123456789") == string_view::npos)
        return string(error.substr(0, 8));
    for (auto message :
         {"HTTP download timed out", "HTTP connection timed out", "Invalid HTTP redirect location",
          "Too many HTTP redirects", "Refused HTTPS downgrade", "Non-public feed address",
          "HTTP redirect without Location"})
        if (error == message)
            return message;
    if (error.contains("body limit"))
        return "Feed exceeds 4 MiB";
    return "Could not retrieve the feed over HTTP or HTTPS";
}

// Probe only public transports that the sync service can actually use.
// No check downloads another tree or tries SSH credentials.
Task<void> check_source(Client& client, const string& name, Source& source) {
    if (source.check)
        co_return;
    const auto& url = source.url;
    Names words;
    if (source.type == "cvs") {
        try {
            auto command = cvs_command(source, "probe");
            words = args("cvs", "-f", "-q", "-d", command.at(4), "rlog", "-h",
                         command.back() + "/profiles/repo_name");
        } catch (const std::exception&) {
            gpo::log_exception();
            source.check = Check{false, "Invalid CVS source"};
            co_return;
        }
    } else if (!allowed_url(url, source.type)) {
        const bool ssh = url.starts_with("git+ssh:") || url.starts_with("ssh:") ||
                         (url.contains('@') && !url.contains("://"));
        source.check =
            Check{false, ssh ? "SSH is disabled for anonymous sync" : "Unsupported or invalid source", ssh};
        co_return;
    } else if (source.type == "git") {
        words = args("git", "ls-remote", "--quiet", "--exit-code", "--", url, "HEAD");
    } else if (source.type == "mercurial") {
        words = args("hg", "identify", "--noninteractive", "-i", "--", url);
    } else if (source.type == "rsync") {
        words = args("rsync", "--list-only", "--", url.ends_with('/') ? url : url + "/");
    } else {
        source.check = Check{false, "Unsupported transport"};
        co_return;
    }
    auto started = Clock::now();
    QUILL_LOG_INFO(app_logger, "Probing {} via {} {}", name, source.type, source.url);
    try {
        bool output = false;
        auto status = co_await client.run(
            client.cfg.state / "work", std::move(words), [&](string_view bytes) { output |= !bytes.empty(); },
            std::min(client.cfg.timeout, client.cfg.check_timeout));
        if (!status)
            source.check =
                Check{false, status.error().contains("timed out") ? "Check timed out"
                                                                  : "Anonymous access check failed"};
        else
            source.check = output ? Check{true, {}} : Check{false, "Empty response"};
    } catch (const std::exception& e) {
        gpo::log_exception();
        // Never expose a raw remote message, credentials or a local path.
        source.check =
            Check{false, string_view(e.what()).contains("timed out") ? "Check timed out"
                                                                     : "Anonymous access check failed"};
    }
    QUILL_LOG_INFO(app_logger, "Probe {} via {} {} in {} ms: {}", name, source.type, source.url,
                   elapsed_ms(started), source.check->ok ? "OK" : source.check->error);
}

struct SourceQueue {
    std::vector<std::pair<string, Source*>> items;
    size_t cursor = 0;
};
Task<void> source_worker(Client& client, SourceQueue& q) {
    while (q.cursor < q.items.size()) {
        auto& [name, source] = q.items.at(q.cursor++);
        co_await check_source(client, name, *source);
    }
}

struct FeedQueue {
    std::vector<Feed*> items;
    size_t cursor = 0;
};

Task<void> feed_worker(Client& client, FeedQueue& queue, int worker) {
    const auto file = client.cfg.state / "work" / (".feed-" + std::to_string(worker));
    while (queue.cursor < queue.items.size()) {
        auto& feed = *queue.items.at(queue.cursor++);
        auto url = boost::urls::parse_uri(feed.url);
        if (!url || url->has_userinfo() || url->host().empty() ||
            (url->scheme() != "https" && url->scheme() != "http")) {
            feed.error = "Invalid feed URL";
            continue;
        }
        try {
            auto result = co_await client.download(feed.url, file, 4 * 1024 * 1024, true);
            feed.ok = result && is_feed(read_file(file));
            if (!result)
                feed.error = feed_error(result.error());
            else if (feed.ok == false)
                feed.error = "Response is not a valid RSS or Atom feed";
        } catch (const std::exception& e) {
            gpo::log_exception();
            feed.error = feed_error(e.what());
        }
        std::error_code ec;
        fs::remove(file, ec);
    }
}
} // namespace

Task<void> check_sources(Client& client, Registry& data, const std::set<string>& names) {
    SourceQueue queue;
    for (const auto& name : names)
        for (auto& source : data.repos.at(name).sources)
            if (!source.check)
                queue.items.emplace_back(name, &source);
    if (queue.items.empty())
        co_return;
    CORRAL_WITH_NURSERY(workers) {
        for (int i = 0; i < client.cfg.jobs && size_t(i) < queue.items.size(); ++i)
            workers.start(source_worker, std::ref(client), std::ref(queue));
        co_return corral::join;
    };
}

Task<void> check_feeds(Client& client, Registry& data, const std::set<string>& names) {
    FeedQueue queue;
    for (const auto& name : names)
        for (auto& feed : data.repos.at(name).feeds) {
            feed.ok = false;
            queue.items.push_back(&feed);
        }
    if (queue.items.empty())
        co_return;
    CORRAL_WITH_NURSERY(workers) {
        for (int i = 0; i < client.cfg.jobs && size_t(i) < queue.items.size(); ++i)
            workers.start(feed_worker, std::ref(client), std::ref(queue), i);
        co_return corral::join;
    };
}

static std::vector<fs::path> children(const fs::path& path) {
    std::vector<fs::path> files;
    std::error_code ec;
    if (fs::is_directory(fs::symlink_status(path, ec))) {
        for (auto& child : fs::directory_iterator(path, fs::directory_options::skip_permission_denied, ec))
            if (!child.is_symlink(ec))
                files.push_back(child.path());
    }
    return files;
}
static string feed_text(const fs::path& path) {
    std::error_code ec;
    if (!fs::is_regular_file(fs::symlink_status(path, ec)) || fs::file_size(path, ec) > 1024 * 1024)
        return {};
    std::ifstream in(path);
    string data(std::istreambuf_iterator<char>(in), {});
    if (!glz::validate_utf8(data.data(), data.size()))
        return {};
    return data;
}

std::vector<News> read_news(const fs::path& directory, const string& name) {
    std::vector<News> news;
    for (auto& folder : children(directory)) {
        auto id = folder.filename().string();
        if (!component(id))
            continue;
        auto files = children(folder);
        auto en = folder / (id + ".en.txt");
        std::ranges::sort(files, [&](const auto& a, const auto& b) {
            return std::pair{a != en, a} < std::pair{b != en, b};
        });
        News preferred;
        for (auto& translation : files) {
            string file = translation.filename().string();
            if (!file.starts_with(id + ".") || !file.ends_with(".txt") || file.size() <= id.size() + 5)
                continue;
            News item;
            item.id = id;
            item.repo = name;
            item.lang = file.substr(id.size() + 1, file.size() - id.size() - 5);
            if (!component(item.lang))
                continue;
            item.body = feed_text(translation);
            std::istringstream lines(item.body);
            for (string line; std::getline(lines, line) && !clean(line).empty();) {
                if (line.starts_with("\xef\xbb\xbf"))
                    line.erase(0, 3);
                if (line.starts_with("Author:"))
                    item.authors.push_back(clean(line.substr(7)));
                if (line.starts_with("Display-If-"))
                    item.conditions.push_back(clean(line.substr(11)));
                if (line.starts_with("Posted:"))
                    item.date = clean(line.substr(7));
                if (line.starts_with("Title:"))
                    item.title = clean(line.substr(6));
            }
            if (item.date.empty() && id.size() >= 10 && id[4] == '-' && id[7] == '-')
                item.date = id.substr(0, 10);
            if (item.title.empty() || item.date.empty())
                continue;
            if (preferred.id.empty())
                preferred = std::move(item);
            else
                preferred.translations[item.lang] = std::move(item.body);
        }
        if (!preferred.id.empty())
            news.push_back(std::move(preferred));
    }
    return news;
}

std::vector<Advisory> read_glsa(const fs::path& directory) {
    std::vector<Advisory> items;
    for (auto& path : children(directory)) {
        if (path.extension() != ".xml")
            continue;
        auto xml = feed_text(path);
        pugi::xml_document doc;
        if (xml.contains("<!ENTITY") || !doc.load_buffer(xml.data(), xml.size()))
            continue;
        auto node = doc.child("glsa");
        Advisory item{node.attribute("id").value(),
                      field(node, "announced"),
                      field(node, "title"),
                      field(node, "synopsis"),
                      {}};
        if (!component(item.id) || item.title.empty() || item.date.empty())
            continue;
        std::set<string> packages;
        for (auto package : node.child("affected").children("package")) {
            Affected affected{package.attribute("name").value(), package.attribute("arch").value()};
            if (affected.name.empty())
                continue;
            packages.insert(affected.name);
            for (auto rule : package.children()) {
                auto tag = string_view(rule.name());
                if (tag != "vulnerable" && tag != "unaffected")
                    continue;
                VersionRange range{rule.attribute("range").value(), clean(rule.child_value()),
                                   rule.attribute("slot").value()};
                if (!range.version.empty())
                    (tag == "vulnerable" ? affected.vulnerable : affected.unaffected)
                        .push_back(std::move(range));
            }
            item.affected.push_back(std::move(affected));
        }
        item.packages.assign(packages.begin(), packages.end());
        items.push_back(std::move(item));
    }
    return items;
}

void read_metadata(const fs::path& repos, Registry& data) {
    for (const auto& name : data.selected) {
        auto repo = repos / name;
        std::error_code ec;
        if (!fs::is_symlink(repo / "profiles", ec)) {
            std::istringstream desc(feed_text(repo / "profiles/use.desc"));
            for (string line; std::getline(desc, line);) {
                auto sep = line.find(" - ");
                if (sep != string::npos && !line.starts_with('#'))
                    data.flags.try_emplace(clean(line.substr(0, sep)), clean(line.substr(sep + 3)));
            }
        }
        auto meta = repo / "metadata";
        if (fs::is_symlink(meta, ec))
            continue;
        for (auto& item : read_news(meta / "news", name))
            data.news.push_back(std::move(item));
        if (name != "gentoo")
            continue;
        data.glsa = read_glsa(meta / "glsa");
    }
    auto recent = [](const auto& a, const auto& b) {
        return std::tie(a.date, a.id) > std::tie(b.date, b.id);
    };
    std::stable_sort(data.news.begin(), data.news.end(), recent);
    std::stable_sort(data.glsa.begin(), data.glsa.end(), recent);
}
} // namespace gpo::syncer
