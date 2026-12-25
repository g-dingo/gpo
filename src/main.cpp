#include <gpo/trace.hpp>
#include "io.hpp"
#include "codec.hpp"
#include <gpo/log.hpp>
#include <algorithm>
#include <charconv>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <fstream>
#include <iostream>

namespace gpo {
static string env(const char* key, string fallback = "") {
    if (auto v = std::getenv(key); v && *v)
        return v;
    return fallback;
}
static Settings settings() {
    auto port = env("GPO_PORT", "8080");
    unsigned short http_port{};
    auto [end, ec] = std::from_chars(port.data(), port.data() + port.size(), http_port);
    if (ec != std::errc{} || end != port.data() + port.size() || !http_port)
        throw std::runtime_error("Invalid GPO_PORT");
    Settings cfg{env("TYPESENSE_HOST", "127.0.0.1"),
                 env("TYPESENSE_PORT", "8108"),
                 env("TYPESENSE_API_KEY"),
                 env("GPO_COLLECTION", "gpo_packages"),
                 env("GPO_LISTEN", "127.0.0.1"),
                 env("GPO_REGISTRY", "state/registry.json"),
                 http_port,
                 public_origin(env("GPO_PUBLIC_URL", "http://127.0.0.1:" + port))};
    if (cfg.key.empty())
        throw std::runtime_error("Set TYPESENSE_API_KEY");
    if (cfg.collection.find_first_not_of(
            "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") != string::npos)
        throw std::runtime_error("Invalid collection alias");
    return cfg;
}

template <class T> static T read_snapshot(std::ifstream& file) {
    string input{std::istreambuf_iterator<char>(file), {}};
    return read_json<T>(input);
}

static void require_success(const Wire& r) {
    if (r.status < 200 || r.status >= 300)
        throw std::runtime_error("Typesense HTTP " + std::to_string(r.status) + ": " + r.body.substr(0, 400));
}

// A recovering Typesense node can pass /health before it accepts collection
// operations. Only retry an explicit readiness rejection, never an ambiguous
// import or alias update. A retried create keeps the same unique name.
static Task<Wire> prepare(Backend& backend, string method, string target, string body = "") {
    for (int attempt = 0;; ++attempt) {
        auto response = co_await backend.request(method, target, body);
        if (response.status != 503 || !response.body.contains("Not Ready or Lagging") || attempt == 30)
            co_return response;
        if (!attempt)
            QUILL_LOG_WARNING(app_logger, "Waiting for Typesense to finish recovery");
        co_await corral::sleepFor(backend.io, std::chrono::seconds(2));
    }
}

struct IndexMetadata {
    int64_t indexed_at = 0;
};
struct Publication {
    IndexMetadata metadata;
};

Task<void> Backend::index(string file) {
    std::ifstream input(file);
    if (!input || input.peek() == EOF)
        throw std::runtime_error("Missing or empty snapshot");
    auto alias = "/aliases/" + config.collection;
    auto old = co_await prepare(*this, "GET", alias);
    if (old.status != 404)
        require_success(old);
    string previous;
    if (old.status == 200)
        previous = read_json<Alias>(old.body).collection_name;
    auto prefix = config.collection + "_build_";
    auto name = prefix + std::to_string(std::chrono::system_clock::now().time_since_epoch().count());
    require_success(co_await prepare(*this, "POST", "/collections", write_json(schema(name))));
    const auto collection = "/collections/" + name;
    size_t total = 0;
    std::exception_ptr failure;
    try {
        string row;
        while (input.peek() != EOF) {
            string batch;
            size_t n = 0;
            while (n < 250 && batch.size() < 4 * 1024 * 1024 && std::getline(input, row)) {
                if (row.empty())
                    continue;
                if (row.size() > 8 * 1024 * 1024)
                    throw std::runtime_error("Oversize ebuild record");
                batch += row;
                batch += '\n';
                ++n;
            }
            if (!n)
                break;
            auto resp =
                co_await request("POST", collection + "/documents/import?action=create", std::move(batch));
            require_success(resp);
            total += check_import(resp.body, n);
            if (total % 5000 == 0)
                QUILL_LOG_INFO(app_logger, "Imported {}", total);
        }
        if (!total || input.bad() || !input.eof())
            throw std::runtime_error("Incomplete snapshot read");
        auto stats = co_await request("GET", collection);
        require_success(stats);
        if (size_t(collection_size(stats.body)) != total)
            throw std::runtime_error("Typesense document count mismatch");
        // Publish the timestamp with the validated collection. An unsuccessful
        // import or alias swap leaves the active collection's timestamp intact.
        const auto now = std::chrono::system_clock::now().time_since_epoch();
        Publication publication{{std::chrono::duration_cast<std::chrono::seconds>(now).count()}};
        require_success(co_await request("PATCH", collection, write_json(publication)));
    } catch (...) {
        failure = std::current_exception();
    }
    if (failure) {
        try {
            co_await request("DELETE", collection);
        } catch (...) {
            gpo::log_exception();
            QUILL_LOG_WARNING(app_logger, "Check unused collection {}", name);
        }
        std::rethrow_exception(failure);
    }
    // Never delete the staged collection after an ambiguous alias write.
    Alias pointer{name};
    require_success(co_await request("PUT", alias, write_json(pointer)));
    QUILL_LOG_INFO(app_logger, "Published {} ebuilds to {}", total, config.collection);
    if (previous.starts_with(prefix) && previous.size() > prefix.size() &&
        previous.find_first_not_of("0123456789", prefix.size()) == string::npos) {
        try {
            require_success(co_await request("DELETE", "/collections/" + previous + "?compact_store=true"));
        } catch (const std::exception& e) {
            gpo::log_exception();
            QUILL_LOG_WARNING(app_logger, "Old collection retained: {}", e.what());
        }
    }
}

static Task<Data> lookup(Backend& backend, const Plan& p) {
    if (p.target.empty())
        co_return Data{};
    auto r = co_await backend.request("GET", p.target);
    if (r.status == 404 && p.source)
        throw ClientError(404, "Ebuild not found.");
    if (r.status != 200)
        throw std::runtime_error("Typesense HTTP " + std::to_string(r.status));
    co_return normalize(p, r.body);
}

// Fetch only the matching versions for this page. The first hit of a package
// group alone cannot tell us which other overlays satisfy the same filters.
static Task<void> providers(Backend& backend, const Plan& p, Data& data) {
    string atoms;
    for (const auto& item : data.items) {
        if (item.ebuilds.value_or(1) < 2 || !valid_atom(item.atom))
            continue;
        if (!atoms.empty())
            atoms += ',';
        atoms += "`" + item.atom + "`";
    }
    if (atoms.empty())
        co_return;
    auto params = p.provider_params;
    auto& filters = params["filter_by"];
    if (!filters.empty())
        filters += " && ";
    filters += "atom:=[" + atoms + "]";
    params["include_fields"] = "atom,repo,updated";
    params["per_page"] = "250";
    std::map<string, std::map<string, int64_t>> latest;
    for (int page = 1;; ++page) {
        params["page"] = std::to_string(page);
        Plan batch;
        batch.target = url("/collections/" + backend.config.collection + "/documents/search",
                           Query(params.begin(), params.end()));
        auto matches = co_await lookup(backend, batch);
        for (auto& match : matches.items) {
            auto& date = latest[match.atom][match.repo];
            date = std::max(date, match.updated);
        }
        if (matches.items.empty() || page * 250 >= matches.found)
            break;
    }
    for (const auto& [atom, dates] : latest) {
        auto& names = data.providers[atom];
        for (const auto& [repo, _] : dates)
            names.push_back(repo);
        std::ranges::sort(names, [&](const string& a, const string& b) {
            return dates.at(a) == dates.at(b) ? a < b : dates.at(a) > dates.at(b);
        });
    }
}

static Task<Facets> alternatives(Backend& backend, const string& target) {
    if (target.empty())
        co_return Facets{};
    Plan counts;
    counts.target = target;
    auto data = co_await lookup(backend, counts);
    co_return std::move(data.facets);
}

// Follow the live alias, including when a standalone index job publishes a
// new snapshot without restarting the web process. Keep local pages usable
// during a Typesense outage and avoid slowing down search for footer data.
static Task<int64_t> publication_time(Backend& backend) {
    try {
        auto [response, timeout] =
            co_await corral::anyOf(backend.request("GET", "/collections/" + backend.config.collection),
                                   corral::sleepFor(backend.io, std::chrono::milliseconds(750)));
        if (response && response->status == 200)
            backend.last_indexed_at = read_json<Publication>(response->body).metadata.indexed_at;
        else if (response && response->status == 404)
            backend.last_indexed_at = 0;
    } catch (const std::exception& e) {
        gpo::log_exception();
        QUILL_LOG_WARNING(app_logger, "Unable to read publication time: {}", e.what());
    }
    co_return backend.last_indexed_at;
}

Task<Reply> Backend::sitemap(const string& path) {
    size_t page = 0;
    if (path != "/sitemap.xml") {
        const auto first = path.data() + string_view("/sitemap-").size();
        const auto last = path.data() + path.size() - string_view(".xml").size();
        auto [end, ec] = std::from_chars(first, last, page);
        if (ec != std::errc{} || end != last || *first == '0')
            throw ClientError(404, "Sitemap not found.");
    }
    // Pin the export to the published collection. Concurrent readers share
    // one rebuild and a rejected import never changes the cache key.
    auto lock = co_await sitemap_lock.lock();
    auto alias = co_await request("GET", "/aliases/" + config.collection);
    require_success(alias);
    auto name = read_json<Alias>(alias.body).collection_name;
    if (name.empty())
        throw std::runtime_error("Missing collection name");
    if (name != sitemap_collection) {
        auto rows =
            co_await request("GET", "/collections/" + encode(name) + "/documents/export?include_fields=atom");
        require_success(rows);
        auto pages = sitemap_pages(config.origin, rows.body);
        sitemaps = std::move(pages);
        sitemap_collection = std::move(name);
    }
    if (page >= sitemaps.size())
        throw ClientError(404, "Sitemap not found.");
    co_return Reply{200, sitemaps[page], "application/xml; charset=utf-8"};
}

static std::expected<void, ClientError> validate_names(const Plan& p, const Registry& registry) {
    for (const auto& [key, value] : p.args) {
        const auto field = key.starts_with("exclude_") ? key.substr(8) : key;
        if (field == "repo" && !registry.repos.empty() && !registry.repos.contains(value))
            return std::unexpected(ClientError(400, "Unknown overlay: " + value));
        if (!p.grouped || !registry.report || (!p.category_path.empty() && field == "category"))
            continue;
        const auto& vocabulary = registry.report->filters;
        const auto it = vocabulary.find(field);
        if (it == vocabulary.end())
            continue;
        const auto name = field == "arch" ? architecture(value) : value;
        if (!std::ranges::binary_search(it->second, name)) {
            const auto label = field == "flag" ? "USE flag" : field == "dep" ? "dependency" :
                               field == "arch" ? "architecture" : field;
            return std::unexpected(ClientError(400, "Unknown " + label + ": " + name));
        }
    }
    return {};
}

static Reply suggestions(const Plan& p, const Registry& registry) {
    auto field = param(p.args, "field");
    Names names;
    if (registry.report && registry.report->filters.contains(field)) {
        auto prefix = param(p.args, "q");
        const auto& values = registry.report->filters.at(field);
        for (auto it = std::ranges::lower_bound(values, prefix); it != values.end() &&
             it->starts_with(prefix) && names.size() < 12; ++it)
            names.push_back(*it);
        if (names.size() < 12 && prefix.size() >= 2)
            for (const auto& name : values) {
                if (!name.starts_with(prefix) && name.contains(prefix))
                    names.push_back(name);
                if (names.size() == 12)
                    break;
            }
    }
    return {200, write_json(names), "application/json; charset=utf-8"};
}

// Offline QA publishes an atomic sidecar after the index is already live.
// Only consume results for this web process's snapshot, and only once.
static void include_pkgcheck(Registry& registry) {
    if (!registry.report || registry.report->qa_pending.empty())
        return;
    auto& report = *registry.report;
    std::ifstream input(env("GPO_ISSUES", "output/issues.json") + ".pkgcheck");
    string token;
    if (!std::getline(input, token) || token != report.qa_pending)
        return;
    auto results = read_snapshot<std::vector<Issue>>(input);
    report.issues.insert(report.issues.end(), std::make_move_iterator(results.begin()),
                         std::make_move_iterator(results.end()));
    report.qa_pending.clear();
}

Task<Reply> Backend::handle(string target, bool live) {
    bool api = target.starts_with("/api/") || target == "/healthz";
    try {
        const auto path = target.substr(0, target.find('?'));
        if (path == "/robots.txt")
            co_return Reply{200, "User-agent: *\nAllow: /\n\nSitemap: " + config.origin + "/sitemap.xml\n",
                            "text/plain; charset=utf-8"};
        if (path == "/sitemap.xml" ||
            (path.starts_with("/sitemap-") && path.ends_with(".xml") && path.find('/', 1) == string::npos))
            co_return co_await sitemap(path);
        auto request = parse_request(target, config.collection);
        if (!request)
            co_return error_page(request.error().status, request.error().what(), api, last_indexed_at);
        auto& p = *request;
        if (p.path == "/issues")
            include_pkgcheck(registry);
        if (p.path == "/api/filters")
            co_return suggestions(p, registry);
        if (auto result = validate_names(p, registry); !result)
            co_return error_page(result.error().status, result.error().what(), api, last_indexed_at);
        p.origin = config.origin;
        if (p.path == "/newest")
            co_return Reply{.status = 301, .body = {}, .location = url("/", p.args)};
        p.live = live && !p.api && (p.detail || !p.directory.empty() || p.path == "/");
        // Native GET forms send empty optional text fields. Redirect only
        // package pages to a compact, shareable URL with the selected values.
        if (p.empty_filter && !p.live && p.path == "/")
            co_return Reply{.status = 303, .body = {}, .location = url(p.path, p.args)};
        if (p.api || p.asset || (p.source && param(p.args, "download") == "1")) {
            auto data = co_await lookup(*this, p);
            co_return render(p, data, registry);
        }
        auto [data, stamp, categories, repos] = co_await corral::allOf(
            lookup(*this, p), publication_time(*this), alternatives(*this, p.category_choices),
            alternatives(*this, p.repo_choices));
        for (auto* options : {&categories, &repos})
            for (auto& [key, values] : *options)
                data.facets[key] = std::move(values);
        if (p.grouped)
            co_await providers(*this, p, data);
        p.indexed_at = stamp;
        if (!p.category_path.empty() && !p.has_query && !data.found)
            co_return error_page(404, "Category not found.", api, last_indexed_at);
        co_return render(p, data, registry);
    } catch (const ClientError& e) {
        gpo::log_exception();
        co_return error_page(e.status, e.what(), api, last_indexed_at);
    } catch (const std::exception& e) {
        gpo::log_exception();
        QUILL_LOG_ERROR(app_logger, "Request failed: {}", e.what());
        co_return error_page(503, "The package index is unavailable. Try again shortly.", api,
                             last_indexed_at);
    }
}
} // namespace gpo
int main(int argc, char** argv) {
    using namespace gpo;
    try {
        std::signal(SIGPIPE, SIG_IGN);
        asio::io_context io(1);
        const bool web = argc == 2 && string_view(argv[1]) == "serve";
        Logging logging(web ? "WEB" : "INDEX", web ? env("GPO_LOG_FILE", "logs.txt") : "");
        Backend backend{io, settings()};
        if (argc == 3 && string_view(argv[1]) == "index") {
            corral::run(io, backend.index(argv[2]));
        } else if (argc == 2 && string_view(argv[1]) == "serve") {
            if (std::ifstream catalog(backend.config.registry); catalog)
                backend.registry = read_snapshot<Registry>(catalog);
            if (std::ifstream report(env("GPO_ISSUES", "output/issues.json")); report)
                backend.registry.report = read_snapshot<Report>(report);
            asio::signal_set signals(io, SIGINT, SIGTERM);
            corral::run(io, corral::anyOf(backend.serve(), signals.async_wait(corral::asio_awaitable)));
        } else {
            std::cerr << "usage: gpo serve | gpo index SNAPSHOT.jsonl\n";
            return 2;
        }
    } catch (const std::exception& e) {
        gpo::log_exception();
        std::cerr << "gpo: " << e.what() << '\n';
        return 1;
    }
}
