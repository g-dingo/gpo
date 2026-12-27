#include "app.hpp"
#include <algorithm>
#include <charconv>
#include <cctype>
#include <ctime>
#include <iterator>

namespace gpo {
bool selected(const Query& args, const string& key, const string& value) {
    auto [first, last] = args.equal_range(key);
    return std::any_of(first, last, [&](const auto& pair) { return pair.second == value; });
}

bool matches(const Query& args, const string& key, const string& value) {
    return (!args.contains(key) || selected(args, key, value)) && !selected(args, "exclude_" + key, value);
}

const Params issue_sources{{"pkgcheck", "pkgcheck"}, {"pkgcraft", "pkgcraft"}, {"internal", "Internal"}};
const Params issue_causes{{"qa-url", "Upstream URLs"},
                          {"qa-manifest", "Manifests"},
                          {"qa-style", "Ebuild style"},
                          {"qa-metadata", "Package metadata"},
                          {"qa-deps", "Package dependencies"},
                          {"qa-maintainers", "Maintainers"},
                          {"qa-license", "Licenses"},
                          {"qa-keywords", "Keywords and stabilization"},
                          {"qa-use", "USE flags"},
                          {"qa-eapi", "EAPI"},
                          {"qa-eclass", "Eclasses"},
                          {"qa-profiles", "Profiles"},
                          {"qa-fetch", "Source URIs and mirrors"},
                          {"qa-patches", "Patches and files"},
                          {"qa-language", "Language targets"},
                          {"qa-shell", "Shell and phases"},
                          {"qa-repo", "Repository layout"},
                          {"qa-security", "Vulnerable packages"},
                          {"qa-accounts", "System accounts"},
                          {"qa-git", "Git commits"},
                          {"qa-versions", "Versions and moves"},
                          {"qa-check", "Other QA checks"},
                          {"qa-scan", "QA scan failures"},
                          {"sync", "Sync failures"},
                          {"feed", "Feeds"},
                          {"history", "History and dates"},
                          {"empty", "Empty overlays"},
                          {"repository", "Repository setup"},
                          {"masters", "Missing masters"},
                          {"profile", "Profiles"},
                          {"missing-cache", "Missing cache"},
                          {"stale-cache", "Stale cache"},
                          {"path", "Invalid paths"},
                          {"read", "Unreadable ebuilds"},
                          {"keywords", "Other keyword issues"},
                          {"keyword-conflict", "Conflicting KEYWORDS"},
                          {"eapi", "EAPI"},
                          {"eclass", "Eclasses"},
                          {"dependencies", "Dependencies"},
                          {"python", "Python compatibility"},
                          {"metadata", "Metadata"},
                          {"generation", "Metadata generation"},
                          {"other", "Other"}};
const Params issue_outcomes{
    {"reported", "Reported"},     {"skipped", "Skipped"},     {"partial", "Partial"},
    {"indexed", "Indexed"},       {"adapted", "Adapted"},     {"reused", "Reused checkout"},
    {"feed", "Feed unavailable"}, {"cached", "Cached dates"}, {"undated", "No dates"},
    {"omitted", "Dates omitted"}, {"other", "Other"}};

string architecture(const string& keyword) {
    return keyword.starts_with('~') || keyword.starts_with('-') ? keyword.substr(1) : keyword;
}

static const Params fields{
    {"flag", "flags"}, {"repo", "repo"}, {"category", "category"}, {"arch", "arch"}, {"dep", "deps"}};

static bool filter_key(const string& key) {
    return fields.contains(key) || (key.starts_with("exclude_") && fields.contains(key.substr(8))) ||
           key == "maintenance" || key == "exclude_maintenance" || key == "exclude_kind" ||
           key == "exclude_source" || key == "exclude_cause" || key == "exclude_severity";
}

string encode(string_view v) {
    constexpr char digits[] = "0123456789ABCDEF";
    string out;
    for (char ch : v) {
        const auto c = static_cast<unsigned char>(ch);
        if (std::isalnum(c) || c == '-' || c == '.' || c == '_' || c == '~')
            out += ch;
        else {
            out += '%';
            out += digits[c >> 4];
            out += digits[c & 15];
        }
    }
    return out;
}

string url(const string& path, const Query& p) {
    string out = path;
    bool first = true;
    for (const auto& [key, val] : p) {
        if (val.empty())
            continue;
        out += first ? '?' : '&';
        first = false;
        out += encode(key) + '=' + encode(val);
    }
    return out;
}

// Only record public navigation parameters. Never copy arbitrary query strings,
// authorization headers, cookies, or credentials from absolute request URIs.
string access_target(string_view target) {
    if (!target.starts_with('/') || target.starts_with("//"))
        return "[invalid target]";
    const auto split = target.find('?');
    string out(target.substr(0, split));
    if (split != string_view::npos) {
        target.remove_prefix(split + 1);
        bool first = true;
        while (!target.empty()) {
            auto end = target.find('&');
            auto pair = target.substr(0, end);
            auto key = pair.substr(0, pair.find('='));
            if (filter_key(string(key)) || key == "q" || key == "sort" || key == "kind" || key == "page" ||
                key == "cause" || key == "outcome" || key == "severity" || key == "cycle_arch" || key == "atom" ||
                key == "download" || key == "source" || key == "status") {
                out += first ? '?' : '&';
                first = false;
                out += pair;
            }
            if (end == string_view::npos)
                break;
            target.remove_prefix(end + 1);
        }
    }
    if (out.size() > 1024) {
        out.resize(1024);
        out += "...";
    }
    for (char& ch : out)
        if (static_cast<unsigned char>(ch) < 32 || static_cast<unsigned char>(ch) >= 127 || ch == '"')
            ch = '_';
    return out;
}

static std::expected<string, ClientError> decode(string_view in, bool form = true) {
    string out;
    for (size_t i = 0; i < in.size(); ++i) {
        auto c = static_cast<unsigned char>(in[i]);
        if (c == '%') {
            if (i + 2 >= in.size() || !std::isxdigit(static_cast<unsigned char>(in[i + 1])) ||
                !std::isxdigit(static_cast<unsigned char>(in[i + 2])))
                return std::unexpected(ClientError(400, "Invalid URL encoding."));
            unsigned int n{};
            std::from_chars(in.data() + i + 1, in.data() + i + 3, n, 16);
            c = static_cast<unsigned char>(n);
            i += 2;
        } else if (form && c == '+')
            c = ' ';
        if (c < 32 || c == 127)
            return std::unexpected(ClientError(400, "Invalid control character."));
        out += static_cast<char>(c);
    }
    if (!valid_utf8(out))
        return std::unexpected(ClientError(400, "Invalid UTF-8."));
    return out;
}

static bool component(const string& s) {
    return !s.empty() && s.size() <= 150 && s != "." && s != ".." &&
           std::all_of(s.begin(), s.end(), [](unsigned char c) {
               return std::isalnum(c) || c == '+' || c == '-' || c == '_' || c == '.';
           });
}
// A three-component fallback cannot collide with a category/package URL.
static constexpr string_view category_prefix = "/browse/category/";

string category_path(const string& category) {
    if (!component(category))
        return {};
    static constexpr string_view reserved[] = {
        "about", "browse", "glsa", "healthz", "issues", "news", "newest", "overlays", "use",
        "blocks.svg", "color.woff2", "favicon.svg", "icons.woff2", "robots.txt", "search.js",
        "sitemap.xml", "style.css"};
    const bool collision = std::ranges::find(reserved, category) != std::end(reserved) ||
                           (category.starts_with("sitemap-") && category.ends_with(".xml"));
    return (collision ? string(category_prefix) : "/") + encode(category);
}

bool valid_atom(const string& s) {
    auto cut = s.find('/');
    return cut != string::npos && component(s.substr(0, cut)) && component(s.substr(cut + 1));
}

bool pkgcheck_result(string_view name) {
    return !name.empty() && name.size() <= 150 && std::isupper(static_cast<unsigned char>(name.front())) &&
           std::ranges::all_of(name, [](unsigned char ch) { return std::isalnum(ch) || ch == '_'; });
}

static bool valid_filter(const string& key, const string& value) {
    if (key == "dep")
        return valid_atom(value);
    if (key == "arch") {
        auto arch = architecture(value);
        return component(arch) && std::isalnum(static_cast<unsigned char>(arch.front()));
    }
    if (key == "maintenance")
        return value == "archived" || value == "unmaintained";
    if (key == "cause")
        return issue_causes.contains(value) || pkgcheck_result(value);
    if (key == "kind")
        return value == "invalid" || value == "unavailable" || value == "compatibility" || value == "qa";
    if (key == "source")
        return issue_sources.contains(value) || value == "layman" || value == "custom";
    return component(value);
}

static std::expected<void, ClientError> add_filters(Query& args, const string& key, string_view values,
                                                    size_t& count) {
    const auto name = key.starts_with("exclude_") ? key.substr(8) : key;
    // Accept repeated form controls and comma-separated lists in bookmarked URLs.
    for (;;) {
        const auto comma = values.find(',');
        auto part = values.substr(0, comma);
        while (part.starts_with(' '))
            part.remove_prefix(1);
        while (part.ends_with(' '))
            part.remove_suffix(1);
        string value(part);
        if (!valid_filter(name, value))
            return std::unexpected(ClientError(400, "Invalid filter value."));
        if (key == "exclude_arch")
            value = architecture(value);
        if (key == "arch" && !selected(args, key, value)) {
            // One state per architecture. The last positive choice wins.
            std::erase_if(args, [&](const auto& pair) {
                return pair.first == "arch" && architecture(pair.second) == architecture(value);
            });
        }
        if (!selected(args, key, value)) {
            if (++count > 48)
                return std::unexpected(ClientError(400, "Too many filter values."));
            args.emplace(key, value);
        }
        if (comma == string_view::npos)
            break;
        values.remove_prefix(comma + 1);
    }
    return {};
}

static string package_filters(const Query& args) {
    string filters;
    auto append = [&](const string& clause) {
        if (!filters.empty())
            filters += " && ";
        filters += clause;
    };
    for (const auto& [key, field] : fields) {
        for (bool exclude : {false, true}) {
            const auto [first, last] = args.equal_range(exclude ? "exclude_" + key : key);
            if (first == last)
                continue;
            // Each required array element must occur on the same ebuild.
            // Scalar fields accept alternatives. Exclusions reject any listed value.
            const bool all = !exclude && key != "repo" && key != "category";
            string list;
            for (auto it = first; it != last; ++it) {
                const auto quoted = "`" + it->second + "`";
                if (exclude && key == "arch") {
                    if (!list.empty())
                        list += ',';
                    list += quoted + ",`~" + it->second + "`,`-" + it->second + "`";
                    continue;
                }
                if (all) {
                    append(field + ":=" + quoted);
                } else {
                    if (!list.empty())
                        list += ',';
                    list += quoted;
                }
            }
            if (!list.empty()) {
                if ((exclude && key == "arch") || std::next(first) != last)
                    list = "[" + list + "]";
                append(field + (exclude ? ":!=" : ":=") + list);
            }
        }
    }
    return filters;
}

string package_sort(const Query& args) {
    return param(args, "sort", param(args, "q", "*") == "*" ? "first_seen" : "relevance");
}

// Parse pasted Gentoo ebuild identifiers separately from ordinary full-text queries.
static string ebuild_filter(string query) {
    if (query.starts_with('='))
        query.erase(0, 1);
    const auto separator = query.find("::");
    string repo;
    if (separator != string::npos) {
        repo = query.substr(separator + 2);
        if (!component(repo))
            return {};
        query.resize(separator);
    }
    if (!valid_atom(query))
        return {};
    string version;
    const auto slash = query.find('/');
    for (auto i = query.rfind('-'); i != string::npos && i > slash + 1; i = query.rfind('-', i - 1)) {
        if (query[i + 1] >= '0' && query[i + 1] <= '9') {
            version = query.substr(i + 1);
            query.resize(i);
            break;
        }
    }
    if (repo.empty() && version.empty())
        return {};
    string clause = "atom:=`" + query + "`";
    if (!version.empty())
        clause += " && version:=`" + version + "`";
    if (!repo.empty())
        clause += " && repo:=`" + repo + "`";
    return clause;
}

std::expected<Plan, ClientError> parse_request(string_view target, const string& collection) {
    if (target.empty() || target[0] != '/' || target.size() > 4096)
        return std::unexpected(ClientError(400, "Invalid request target."));
    Plan p;
    auto split = target.find('?');
    auto path = decode(target.substr(0, split), false);
    if (!path)
        return std::unexpected(path.error());
    p.path = std::move(*path);
    p.has_query = split != string_view::npos;
    if (p.path.size() > 1 && p.path.back() == '/')
        p.path.pop_back();
    p.now = std::time(nullptr);
    p.api = p.path.starts_with("/api/") || p.path == "/healthz";
    auto query = split == string_view::npos ? string_view() : target.substr(split + 1);
    size_t filter_count = 0;
    while (!query.empty()) {
        auto sep = query.find('&');
        auto pair = query.substr(0, sep);
        auto eq = pair.find('=');
        if (eq != string_view::npos) {
            auto key = decode(pair.substr(0, eq)), value = decode(pair.substr(eq + 1));
            if (!key)
                return std::unexpected(key.error());
            if (!value)
                return std::unexpected(value.error());
            auto& k = *key;
            auto& v = *value;
            if (v.size() > 300)
                return std::unexpected(ClientError(400, "Search parameter is too long."));
            if (v.empty()) {
                p.empty_filter |= filter_key(k);
            } else if (filter_key(k)) {
                if (auto result = add_filters(p.args, k, v, filter_count); !result)
                    return std::unexpected(result.error());
            } else {
                p.args.erase(k);
                p.args.emplace(k, v);
            }
        }
        if (sep == string_view::npos)
            break;
        query.remove_prefix(sep + 1);
    }
    // Exclusions win, including all three spellings of a keyword.
    std::erase_if(p.args, [&](const auto& arg) {
        if (arg.first == "arch")
            return selected(p.args, "exclude_arch", architecture(arg.second));
        return (fields.contains(arg.first) || arg.first == "cause" || arg.first == "severity" ||
                arg.first == "maintenance") &&
               selected(p.args, "exclude_" + arg.first, arg.second);
    });
    if (p.path == "/" && p.args.contains("cycle_arch")) {
        // A native submit button advances one row and preserves the other
        // controls. Redirect to a bookmarkable URL so reloading is idempotent.
        const string arch = param(p.args, "cycle_arch");
        if (!valid_filter("arch", arch) || architecture(arch) != arch)
            return std::unexpected(ClientError(400, "Invalid architecture."));
        const bool excluded = selected(p.args, "exclude_arch", arch);
        const bool testing = selected(p.args, "arch", "~" + arch);
        const bool stable = selected(p.args, "arch", arch);
        const bool disabled = selected(p.args, "arch", "-" + arch);
        std::erase_if(p.args, [&](const auto& item) {
            return (item.first == "arch" || item.first == "exclude_arch") &&
                   architecture(item.second) == arch;
        });
        if (!excluded) {
            if (filter_count >= 48 && !testing && !stable && !disabled)
                return std::unexpected(ClientError(400, "Too many filter values."));
            p.args.emplace(disabled ? "exclude_arch" : "arch", disabled || testing ? arch
                                                               : stable            ? "-" + arch
                                                                                   : "~" + arch);
        }
        p.args.erase("page");
        p.args.erase("cycle_arch");
        p.empty_filter = true;
    }
    if (p.path == "/search.js" || p.path == "/style.css" || p.path == "/blocks.svg" ||
        p.path == "/favicon.svg" || p.path == "/icons.woff2" || p.path == "/color.woff2") {
        p.asset = true;
        return p;
    }
    if (p.path == "/newest") {
        p.args.erase("sort");
        p.args.emplace("sort", "updated");
        return p;
    }
    if (p.path.starts_with("/news/"))
        return p;
    if (p.path == "/about" || p.path == "/api/filters")
        return p;
    const auto base = "/collections/" + collection;
    if (p.path == "/healthz") {
        p.target = base;
        return p;
    }
    if (p.path.starts_with("/ebuild/")) {
        auto id = p.path.substr(8);
        if (id.size() != 64 || id.find_first_not_of("0123456789abcdef") != string::npos)
            return std::unexpected(ClientError(404, "Ebuild not found."));
        p.source = true;
        p.target = base + "/documents/" + id;
        return p;
    }
    if (auto page = param(p.args, "page"); !page.empty()) {
        auto [end, ec] = std::from_chars(page.data(), page.data() + page.size(), p.page);
        if (ec != std::errc{} || end != page.data() + page.size() || p.page < 1 || p.page > 100000)
            return std::unexpected(ClientError(400, "Invalid page."));
    }
    if (p.path == "/issues" || p.path == "/overlays") {
        for (const auto& [key, value] : p.args)
            if ((key == "source" || key == "exclude_source") &&
                !(p.path == "/issues" ? issue_sources.contains(value)
                                      : value == "custom" || value == "layman"))
                return std::unexpected(ClientError(400, "Invalid source."));
    }
    if (p.path == "/news" || p.path == "/glsa" || p.path == "/issues") {
        if (p.path == "/issues") {
            auto k = param(p.args, "kind");
            if (!k.empty() && !valid_filter("kind", k))
                return std::unexpected(ClientError(400, "Invalid issue type."));
            if (p.args.contains("cause") && !valid_filter("cause", param(p.args, "cause")))
                return std::unexpected(ClientError(400, "Invalid issue cause."));
            if (p.args.contains("severity") && !valid_filter("severity", param(p.args, "severity")))
                return std::unexpected(ClientError(400, "Invalid issue severity."));
            if (p.args.contains("outcome") && !issue_outcomes.contains(param(p.args, "outcome")))
                return std::unexpected(ClientError(400, "Invalid issue outcome."));
        }
        p.directory = p.path.substr(1);
        p.limit = 25;
        return p;
    }
    if (p.path == "/browse")
        p.directory = "category";
    else if (p.path == "/use")
        p.directory = "flags";
    else if (p.path == "/overlays") {
        auto status = param(p.args, "status");
        if (!status.empty() && status != "listed" && status != "indexed")
            return std::unexpected(ClientError(400, "Invalid overlay status."));
        p.directory = "repo";
    } else if (p.path == "/api/package" || (!p.api && valid_atom(p.path.substr(1)))) {
        auto key = p.api ? param(p.args, "atom") : p.path.substr(1);
        if (!valid_atom(key))
            return std::unexpected(ClientError(400, "Expected category/package."));
        p.detail = true;
        p.args.erase("atom");
        p.args.emplace("atom", key);
        p.limit = 50;
    } else if (p.path != "/" && p.path != "/api/search") {
        const bool prefixed = p.path.starts_with(category_prefix);
        auto category = p.path.substr(prefixed ? category_prefix.size() : 1);
        p.category_path = category_path(category);
        if (!p.api && !p.category_path.empty() && prefixed == p.category_path.starts_with(category_prefix)) {
            p.args.erase("category");
            p.args.emplace("category", category);
            p.path = "/";
        } else
            return std::unexpected(ClientError(404, "Page not found."));
    }
    string q = param(p.args, "q", "*");
    Params ts{{"q", q},
              {"query_by", "name,atom,description"},
              {"query_by_weights", "9,6,1"},
              {"page", std::to_string(p.page)},
              {"per_page", std::to_string(p.limit)},
              {"highlight_fields", "none"},
              {"drop_tokens_threshold", "0"}};
    p.grouped = p.directory.empty() && !p.detail;
    if (p.grouped) {
        ts["group_by"] = "atom";
        ts["group_limit"] = "1";
    }
    if (p.detail) {
        ts["q"] = "*";
        ts["filter_by"] = "atom:=`" + param(p.args, "atom") + "`";
        ts["sort_by"] = "rank:desc,added:desc";
        ts["exclude_fields"] = "source";
    } else if (!p.directory.empty()) {
        ts["q"] = "*";
        ts["page"] = "1";
        ts["per_page"] = "0";
        ts["facet_by"] = p.directory;
        ts["max_facet_values"] = "30000";
        ts["facet_strategy"] = "exhaustive";
        p.limit = 60;
    } else {
        const auto ebuild = ebuild_filter(q);
        if (!ebuild.empty())
            ts["q"] = "*";
        auto filters_for = [&](const Query& args) {
            auto filters = package_filters(args);
            if (!ebuild.empty())
                filters += (filters.empty() ? "" : " && ") + ebuild;
            return filters;
        };
        string filters = filters_for(p.args);
        if (!filters.empty())
            ts["filter_by"] = filters;
        if (!p.api) {
            p.provider_params = ts;
            p.provider_params.erase("group_by");
            p.provider_params.erase("group_limit");
        }
        ts["include_fields"] = "id,name,atom,category,repo,description,keywords,version,added,updated,"
                               "first_seen,last_updated,date_source,live,masked,partial,keyword_conflict";
        ts["facet_by"] = "repo,category,arch,flags,atom";
        ts["max_facet_values"] = "64";
        ts["facet_strategy"] = "exhaustive";
        // An ebuild has a single category and overlay. When either has
        // been selected, retrieve the other available options for that
        // control with every *other* filter still applied.
        auto choices = [&](const string& key) -> string {
            if (p.api || !p.args.contains(key))
                return {};
            auto other = p.args;
            other.erase(key);
            auto counts = ts;
            counts["page"] = "1";
            counts["per_page"] = "0";
            counts["facet_by"] = key;
            counts["filter_by"] = filters_for(other);
            return url(base + "/documents/search", Query(counts.begin(), counts.end()));
        };
        p.category_choices = choices("category");
        p.repo_choices = choices("repo");
        auto sort = package_sort(p.args);
        const bool oldest = sort == "first_seen_asc" || sort == "updated_asc";
        if (sort == "first_seen" || sort == "updated" || oldest) {
            // All versions share both package dates. Rank future timestamps
            // last before grouping and paging, even on a filtered search.
            const string field = sort.starts_with("first_seen") ? "first_seen" : "last_updated";
            ts["sort_by"] =
                "_eval(" + field + ":<=" + std::to_string(p.now) + " && " + field +
                ":>0):desc," + field +
                (oldest ? ":asc,rank:desc" : ":desc,rank:desc");
        } else if (sort == "name")
            ts["sort_by"] = "alpha:asc,rank:desc,added:desc";
        else if (sort == "name_desc")
            ts["sort_by"] = "alpha:desc,rank:desc,added:desc";
        else if (sort == "relevance" || sort == "relevance_asc") {
            const string order = sort == "relevance" ? ":desc" : ":asc";
            if (!ebuild.empty())
                ts["sort_by"] = "rank" + order + ",added:desc";
            else if (component(q) || valid_atom(q)) {
                const string field = valid_atom(q) ? "atom" : "name";
                ts["sort_by"] = "_eval(" + field + ":=`" + q + "`)" + order +
                                ",_text_match" + order + ",rank:desc";
            } else
                ts["sort_by"] = "_text_match" + order + ",added:desc,rank:desc";
        } else
            return std::unexpected(ClientError(400, "Unknown sort order."));
    }
    p.target = url(base + "/documents/search", Query(ts.begin(), ts.end()));
    return p;
}

} // namespace gpo
