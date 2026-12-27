#include "app.hpp"
#include "assets.hpp"
#include <algorithm>
#include <cctype>
#include <ctime>
#include <chrono>
#include <set>
#include <sstream>
#include <vector>

namespace gpo {
string escape(string_view input) {
    string s;
    for (char c : input) {
        switch (c) {
        case '\r':
            s += "&#13;";
            break;
        case '&':
            s += "&amp;";
            break;
        case '<':
            s += "&lt;";
            break;
        case '>':
            s += "&gt;";
            break;
        case '"':
            s += "&quot;";
            break;
        case '\'':
            s += "&#39;";
            break;
        default:
            s += c;
        }
    }
    return s;
}

namespace {
const string logo =
    R"(<svg xmlns="http://www.w3.org/2000/svg" width="36" height="36" viewBox="0 0 36 36" aria-hidden="true"><path fill="#482ca8" d="m2 22 16-9 16 9v4l-16 9-16-9z"/><path fill="#7655df" d="m2 15 16-9 16 9v4l-16 9-16-9z"/><path fill="#a294fa" d="M2 10 18 1l16 9v4l-16 9-16-9z"/><path fill="#613ddb" d="M2 10 18 1l16 9-16 9z"/><path fill="#f2edff" d="m11 10 7-4 7 4-7 4z"/></svg>)";

string icon(const string& key) {
    static const Params paths{
        {"search", "M19 11a8 8 0 1 1-16 0 8 8 0 0 1 16 0Zm-2 6 5 5"},
        {"filters", "M3 6h4m4 0h10M3 12h10m4 0h4M3 18h6m4 0h8M7 4h4v4H7zM13 10h4v4h-4zM9 16h4v4H9z"},
        {"clock", "M22 12a10 10 0 1 1-20 0 10 10 0 0 1 20 0ZM12 6v6l4 2"},
        {"repo", "m12 3 10 5-10 5L2 8l10-5ZM2 12l10 5 10-5M2 16l10 5 10-5"},
        {"code", "m8 6-6 6 6 6m8-12 6 6-6 6M14 4l-4 16"},
        {"sort", "M8 20V4m-5 5 5-5 5 5m3-5v16m5-5-5 5-5-5"},
        {"right", "m9 6 6 6-6 6"},
        {"down", "m6 9 6 6 6-6"},
        {"close", "M6 6l12 12M6 18 18 6"},
        {"arrow", "M4 12h16m-6-6 6 6-6 6"},
        {"external", "M5 19 19 5M6 5h13v13"},
        {"check", "m4 12 5 5L20 6"},
        {"download", "M12 3v12m-5-5 5 5 5-5M4 16v5h16v-5"}};
    return "<svg class=\"icon\" viewBox=\"0 0 24 24\" aria-hidden=\"true\"><path d=\"" + paths.at(key) +
           "\"/></svg>";
}

string count(int64_t n) {
    auto s = std::to_string(n);
    for (int i = int(s.size()) - 3; i > 0; i -= 3)
        s.insert(static_cast<size_t>(i), ",");
    return s;
}

string utc(time_t timestamp, const char* format) {
    std::tm time{};
    char out[48];
    if (timestamp <= 0 || !gmtime_r(&timestamp, &time) || !std::strftime(out, sizeof out, format, &time))
        return "Unknown";
    return out;
}

string date(int64_t timestamp) {
    return utc(timestamp, "%d %b %Y");
}

string index_time(int64_t timestamp) {
    if (timestamp <= 0)
        return "Unavailable";
    return "<time datetime=\"" + utc(timestamp, "%Y-%m-%dT%H:%M:%SZ") + "\">" +
           utc(timestamp, "%d %b %Y, %H:%M:%S UTC") + "</time>";
}

string href(const string& path, const Query& params = {}) {
    return escape(url(path, params));
}
string lower(string s) {
    for (auto& ch : s)
        ch = char(std::tolower(static_cast<unsigned char>(ch)));
    return s;
}
string category_url(const string& name) {
    auto path = category_path(name);
    return path.empty() ? href("/", {{"category", name}}) : path;
}

string package_url(const Package& j) {
    return "/" + encode(j.category) + "/" + encode(j.name);
}
constexpr auto new_tab = R"( target="_blank" rel="noopener noreferrer")";

bool has_userinfo(string_view url) {
    auto scheme = url.find("://");
    if (scheme == string_view::npos)
        return false;
    url.remove_prefix(scheme + 3);
    return url.substr(0, url.find_first_of("/?#")).contains('@');
}

string outside(const string& target, const string& label) {
    if ((!target.starts_with("https://") && !target.starts_with("http://") && !target.starts_with("git://") &&
         !target.starts_with("rsync://")) ||
        target.find_first_of("\\\r\n\t ") != string::npos || has_userinfo(target))
        return "";
    return "<a class=\"out\" href=\"" + escape(target) + "\"" + new_tab + ">" + escape(label) +
           icon("external") + "</a>";
}

string repository_url(const Registry& registry, const string& repo) {
    if (!registry.repos.contains(repo))
        return {};
    const auto& entry = registry.repos.at(repo);
    if (!entry.repository.empty())
        return entry.repository;
    if (!entry.homepage.empty())
        return entry.homepage;
    if (!entry.source_url.empty())
        return entry.source_url;
    for (const auto& source : entry.sources)
        if (source.url.starts_with("https://") || source.url.starts_with("http://"))
            return source.url;
    return {};
}

string overlay_link(const string& name, const string& label = "Links") {
    return "<a class=\"out\" href=\"" + href("/overlays", {{"repo", name}}) + "\">" + escape(label) + "</a>";
}

string date_label(const Package& item) {
    if (item.date_source == "mercurial")
        return "Added in Mercurial";
    if (item.date_source == "cvs")
        return "Modified via CVS";
    if (item.date_source == "rsync")
        return "Modified via rsync";
    return "Added in Git";
}

// Captured once per web process. Reindexing does not change this time.
const auto web_started_at = std::time(nullptr);

constexpr auto layman_url =
    "https://github.com/gentoo/api-gentoo-org/blob/master/files/overlays/repositories.xml";

string layout(const string& active, const string& title, const string& content, int64_t indexed_at,
              const string& metadata = R"(<meta name="robots" content="noindex, follow">)") {
    const string project = "https://github.com/g-dingo/gpo";
    const auto release = revision[0] ? outside(project + "/commit/" + revision,
                                               string(revision_date) + " · " + string(revision).substr(0, 8))
                                     : outside(project, string("Built ") + revision_date);
    string nav;
    for (const auto& [link, label] : std::vector<std::pair<string, string>>{{"/", "Packages"},
                                                                            {"/browse", "Categories"},
                                                                            {"/overlays", "Overlays"},
                                                                            {"/use", "USE flags"},
                                                                            {"/issues", "Issues"},
                                                                            {"/news", "Overlays' news"},
                                                                            {"/glsa", "GLSA"}}) {
        nav += "<a href=\"" + link + "\"" + (active == link ? " aria-current=\"page\"" : "") + ">" + label +
               "</a>";
    }
    return R"(<!doctype html><html lang="en"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width, initial-scale=1"><title>)" +
           escape(title) + R"( · Portage Index</title>)" + metadata +
           R"(<link rel="icon" href="/favicon.svg"><link rel="stylesheet" href="/style.css?v=6"><script defer src="/search.js"></script></head><body><a class="skip" href="#main">Skip to content</a><header><div class="wrap mast"><a class="brand" href="/">)" +
           logo + "Portage<span>Index</span></a><nav aria-label=\"Main\">" + nav + "</nav>" +
           R"(</div></header><main id="main">)" + content +
           R"(</main><footer><div class="wrap foot"><div><span>Unofficial Gentoo Portage indexer</span><a href="/about")" +
           (active == "/about" ? " aria-current=\"page\"" : "") + R"(>About</a>)" +
           outside("https://www.gentoo.org/", "Gentoo") + "</div>" + release +
           R"(<span>Last indexed <span id="index-time">)" + index_time(indexed_at) +
           "</span></span><span>Web started " + index_time(web_started_at) +
           "</span></div></footer></body></html>";
}

bool filter_visible(const Plan& p, const string& key) {
    if (key == "maintenance")
        return p.directory == "issues" || p.directory == "repo";
    if (p.directory.empty())
        return key == "arch" || key == "flag" || key == "dep" || key == "category" || key == "repo";
    if (p.directory == "issues")
        return key == "source" || key == "repo" || key == "kind" || key == "cause" ||
               key == "severity" || key == "outcome";
    if (p.directory == "news")
        return key == "repo";
    return p.directory == "repo" && (key == "source" || key == "status" || key == "repo");
}

string search_controls(const Plan& p, const string& placeholder) {
    string s = "<div class=\"search\">" + icon("search") +
               "<input name=\"q\" type=\"search\" maxlength=\"300\" aria-label=\"" + escape(placeholder) +
               "\" placeholder=\"" + escape(placeholder) + "\" value=\"" + escape(param(p.args, "q")) + "\">";
    // Package filters use native controls associated with this same form.
    // Other pages use links, so preserve their active selections as hidden fields.
    for (const auto& [key, value] : p.args) {
        const auto name = key.starts_with("exclude_") ? key.substr(8) : key;
        if (key == "sort" || (!p.directory.empty() && filter_visible(p, name)))
            s += "<input type=\"hidden\" name=\"" + escape(key) + "\" value=\"" + escape(value) + "\">";
    }
    return s + "<input type=\"submit\" class=\"submit\" value=\"Search\"></div>";
}

string hero(const Plan& p, const string& title, const string& placeholder) {
    return "<div class=\"hero\"><div class=\"wrap banner\"><h1>" + escape(title) + "</h1>" +
           search_controls(p, placeholder) + "</div></div>";
}

Reply search_page(const Plan& p, const string& title, const string& banner, string results) {
    if (p.live)
        return {200, json_live(std::move(results), title + " · Portage Index", index_time(p.indexed_at)),
                "application/json"};
    const auto metadata = p.category_path.empty()
                              ? page_metadata(p, p.path)
                              : page_metadata(p, p.category_path,
                                              "Browse Gentoo packages in " + param(p.args, "category") +
                                                  " across Portage and community overlays.");
    return {200, layout(p.path, title,
                        // Keep every control inside the actual GET form. Text browsers
                        // may ignore both external form associations and button elements.
                        R"(<form id="search" role="search" method="get" action=")" + escape(p.path) +
                            R"(" data-canonical=")" + (p.path == "/issues" ? "" : escape(p.origin + p.path)) +
                            R"(">)" + banner + R"(<div id="results">)" + results +
                            R"(</div></form><span class="sr" id="status" role="status"></span>)",
                        p.indexed_at, metadata)};
}

string change(const Plan& p, const string& key, const string& value) {
    auto args = p.args;
    args.erase("page");
    if (p.detail)
        args.erase("atom");
    args.erase(key);
    if (key == "kind" || key == "source")
        args.erase("exclude_" + key);
    if (!value.empty())
        args.emplace(key, value);
    return href(p.path, args);
}
string pager(const Plan& p, int total) {
    int pages = std::max(1, (total + p.limit - 1) / p.limit);
    if (pages == 1 && p.page == 1)
        return "";
    auto page_link = [&](int n, const string& label) {
        if (p.page == n)
            return "<span aria-current=\"page\">" + label + "</span>";
        return "<a href=\"" + change(p, "page", n > 1 ? std::to_string(n) : "") + "\">" + label + "</a>";
    };
    string out = "<nav aria-label=\"Pages\" class=\"pager\">";
    out += p.page > 1 ? page_link(std::min(pages, p.page - 1), "Previous")
                      : "<span aria-disabled=\"true\">Previous</span>";
    const int center = std::min(pages, p.page);
    const int first = std::max(2, center - 5), last = std::min(pages - 1, center + 5);
    out += page_link(1, "1");
    if (first > 2)
        out += "<span>…</span>";
    for (int i = first; i <= last; ++i)
        out += page_link(i, std::to_string(i));
    if (last < pages - 1)
        out += "<span>…</span>";
    if (pages > 1)
        out += page_link(pages, std::to_string(pages));
    out += p.page < pages ? page_link(p.page + 1, "Next") : "<span aria-disabled=\"true\">Next</span>";
    return out + "</nav>";
}

const Params labels{
    {"repo", "Overlay"},   {"arch", "Architecture"}, {"flag", "USE flag"},           {"category", "Category"},
    {"dep", "Dependency"}, {"kind", "Issue type"},   {"maintenance", "Maintenance"}, {"source", "Source"},
    {"cause", "Cause"},    {"outcome", "Outcome"}, {"severity", "Severity"}};

Query without_filter(const Plan& p, const string& key, const string& value) {
    auto args = p.args;
    args.erase("page");
    std::erase_if(args, [&](const auto& pair) { return pair.first == key && pair.second == value; });
    return args;
}

// Directory filters are regular links. Each minus removes just its own
// value from the list, retaining the search query and other exclusions.
string omit_link(const Plan& p, const string& key, const string& value) {
    auto args = without_filter(p, key, value);
    args.emplace("exclude_" + key, value);
    const auto text = "Exclude " + labels.at(key) + " " +
                      escape(key == "cause" ? param(issue_causes, value, value) : value);
    return "<a class=\"minus\" href=\"" + href(p.path, args) + "\" title=\"" + text + "\" aria-label=\"" +
           text + "\">−</a>";
}

string chips(const Plan& p) {
    string out;
    for (const auto& [key, value] : p.args) {
        const bool exclude = key.starts_with("exclude_");
        const auto name = exclude ? key.substr(8) : key;
        if (key == "status" || !filter_visible(p, name) ||
            (!exclude && (key == "kind" || key == "source" || key == "severity" || key == "outcome")))
            continue;
        const auto text =
            labels.at(name) + " · " + escape(name == "cause" ? param(issue_causes, value, value) : value);
        out += "<a class=\"chip" + string(exclude ? " excluded" : "") + "\" href=\"" +
               href(p.path, without_filter(p, key, value)) + "\" aria-label=\"Remove " +
               (exclude ? "exclusion for " : "filter for ") + text + "\">" + (exclude ? "Exclude " : "") +
               text + icon("close") + "</a>";
    }
    return out.empty() ? "" : "<div class=\"chips\">" + out + "</div>";
}

string choice(const Plan& p, const string& key, const string& value, int total = -1) {
    const auto text = escape(value);
    const auto name = labels.at(key) + " " + text;
    auto box = [&](bool exclude) {
        const string field = exclude ? "exclude_" + key : key;
        return "<input type=\"checkbox\" form=\"search\" name=\"" + field + "\" value=\"" + text +
               "\" aria-label=\"" + (exclude ? "Exclude " : "Include ") + name + "\"" +
               (selected(p.args, field, value) ? " checked" : "") + ">";
    };
    return "<div class=\"choice\" data-count=\"" + std::to_string(total) +
           "\"><label class=\"filter\" title=\"" + name + "\">" + box(false) + "<span class=\"value\">" +
           text + "</span>" + (total >= 0 ? "<small>" + count(total) + "</small>" : "") +
           "</label><label class=\"omit\" title=\"Exclude " + name + "\">" + box(true) +
           "<span aria-hidden=\"true\">−</span></label></div>";
}

// Keep selected values visible even when the current query has zero matches.
std::set<string> active_values(const Plan& p, const string& key) {
    std::set<string> values;
    for (const auto& [k, v] : p.args)
        if (k == key || k == "exclude_" + key)
            values.insert(v);
    return values;
}

string architectures(const Plan& p, const std::vector<Count>& counts) {
    std::set<string> active, names;
    std::map<string, int> totals;
    for (const auto& value : active_values(p, "arch"))
        active.insert(architecture(value));
    names = active;
    for (const auto& item : counts) {
        names.insert(architecture(item.value));
        totals[architecture(item.value)] += item.count;
    }

    string out =
        R"(<p class="hint arch-help">Click a row to cycle through testing, stable, disabled, excluded and any. Excluding an architecture hides all three keywords.</p>)";
    auto row = [&](const string& arch) {
        string state = "any", label = "Any", keyword = arch;
        if (selected(p.args, "exclude_arch", arch)) {
            state = "excluded";
            label = "Excluded";
        } else if (selected(p.args, "arch", "~" + arch)) {
            state = "testing";
            label = "Testing";
            keyword = "~" + arch;
        } else if (selected(p.args, "arch", arch)) {
            state = "stable";
            label = "Stable";
        } else if (selected(p.args, "arch", "-" + arch)) {
            state = "disabled";
            label = "Disabled";
            keyword = "-" + arch;
        }
        // A real submit input works in w3m. CSS extends its hit area over
        // the coloured label. Only active filters need a hidden value.
        string field;
        if (state != "any")
            field = "<input type=\"hidden\" name=\"" + string(state == "excluded" ? "exclude_arch" : "arch") +
                    "\" value=\"" + escape(keyword) + "\">";
        return "<div class=\"arch-row\" data-count=\"" + std::to_string(totals[arch]) + "\">" + field +
               "<input type=\"submit\" name=\"cycle_arch\" value=\"" + escape(arch) + "\" data-state=\"" +
               state + "\" aria-label=\"" + escape(arch) + " · " + label +
               "\"> <span class=\"arch-face\" aria-hidden=\"true\"><code>" + escape(keyword) +
               "</code> <span>" + label + "</span></span></div>";
    };
    for (const auto& arch : {"amd64", "arm64", "x86"}) {
        out += row(arch);
        names.erase(arch);
    }
    string more;
    for (const auto& arch : names)
        (active.contains(arch) ? out : more) += row(arch);
    if (!more.empty())
        out += "<details class=\"more\" id=\"more-arch\"><summary>More architectures" + icon("down") +
               "</summary>" + more + "</details>";
    return out;
}

string more_choices(const string& key, const string& more) {
    if (!more.empty()) {
        const string plural = key == "category" ? "categories" : key == "repo" ? "overlays" : "USE flags";
        return "<details class=\"more\" id=\"more-" + key + "\"><summary>More " + plural + icon("down") +
               "</summary><div class=\"choices\">" + more + "</div></details>";
    }
    return {};
}

string facet_choices(const Plan& p, const string& key, const std::vector<Count>& counts) {
    auto active = active_values(p, key);
    string first, more;
    int n = 0;
    for (const auto& row : counts) {
        const bool on = active.erase(row.value) != 0;
        ++n;
        auto& section = n <= 6 || on ? first : more;
        section += choice(p, key, row.value, row.count);
    }
    for (const auto& value : active)
        first += choice(p, key, value);
    return first + more_choices(key, more);
}

string exact_names(const string& key) {
    string s;
    if (key != "dep")
        s += "<details class=\"more\" id=\"name-" + key + "\"><summary>Filter by name" + icon("down") +
             "</summary>";
    s += "<p class=\"hint\">Separate multiple names with commas.</p>";
    const string placeholder = key == "dep" ? "category/name" : lower(labels.at(key));
    for (const bool exclude : {false, true}) {
        const string label = exclude ? "Exclude" : "Include";
        s += "<label class=\"by-name\">" + label + "<input type=\"text\" form=\"search\" name=\"" +
             (exclude ? "exclude_" : "") + key + "\" placeholder=\"" + placeholder +
             "\" maxlength=\"300\" aria-label=\"" + label + " " + placeholder + " by name\"></label>";
    }
    if (key != "dep") {
        const string path = key == "repo" ? "/overlays" : key == "category" ? "/browse" : "/use";
        const string name = key == "repo" ? "overlays" : key == "category" ? "categories" : "USE flags";
        s += "<a class=\"more\" href=\"" + path + "\"" + new_tab + ">All " + name + icon("arrow") +
             "</a></details>";
    }
    return s;
}

string filter_panel() {
    return "<aside><input type=\"checkbox\" class=\"toggle\" id=\"filters\">"
           "<label for=\"filters\">" +
           icon("filters") + "Filters" + icon("down") + "</label><div class=\"line\"><h2>" + icon("filters") +
           "Filters</h2></div><div class=\"panel filters\">";
}

string sidebar(const Plan& p, const Facets& facets) {
    string s = filter_panel();
    auto reset = href(p.path, {{"q", param(p.args, "q")}, {"sort", param(p.args, "sort")}});
    s += "<div class=\"filter-head\"><div class=\"filter-actions\"><input type=\"submit\" class=\"submit\" "
         "value=\"Apply filters\">"
         "<a class=\"reset\" href=\"" +
         reset +
         "\">Reset</a></div>"
         "<p class=\"hint\">Use <strong>−</strong> to exclude categories, overlays, USE flags or "
         "dependencies.</p></div>";
    for (const string key : {"arch", "category", "repo", "flag", "dep"}) {
        const string field = key == "flag" ? "flags" : key;
        static const std::vector<Count> empty;
        const auto& counts = facets.contains(field) ? facets.at(field) : empty;
        string choices = key == "arch" ? architectures(p, counts) : facet_choices(p, key, counts);
        // Exact-name controls also work when the current results have no facets.
        s += "<details id=\"facet-" + key + "\"" + (choices.empty() ? "" : " open") + "><summary>" +
             labels.at(key) + icon("down") + "</summary>" + choices;
        if (key != "arch")
            s += exact_names(key);
        s += "</details>";
    }
    return s + "<input type=\"submit\" class=\"submit apply\" value=\"Apply filters\"></div></aside>";
}

string sort_menu(const Plan& p) {
    auto key = package_sort(p.args);
    const Params sorts{{"first_seen", "First appearance ↓"},
                       {"first_seen_asc", "First appearance ↑"},
                       {"updated", "Last updated ↓"},
                       {"updated_asc", "Last updated ↑"},
                       {"name", "Name A–Z"},
                       {"name_desc", "Name Z–A"},
                       {"relevance", "Relevance ↓"},
                       {"relevance_asc", "Relevance ↑"}};
    string s =
        "<details class=\"sort\"><summary>" + icon("sort") + sorts.at(key) + icon("down") + "</summary><div>";
    for (const auto& [k, v] : sorts) {
        if (k == key || (k.starts_with("relevance") && !p.args.contains("q")))
            continue;
        string label = v;
        if (k.starts_with("first_seen") || k.starts_with("updated"))
            label = v.substr(0, v.rfind(' ')) + (k.ends_with("_asc") ? " · Oldest first" : " · Newest first");
        else if (k.starts_with("relevance"))
            label = k.ends_with("_asc") ? "Least relevant first" : "Most relevant first";
        s += "<a href=\"" + change(p, "sort", k) + "\">" + label + "</a>";
    }
    return s + "</div></details>";
}
string category_icon(const string& category) {
    // Match exact category names before falling back to the family before the first dash.
    static const Params tiles{{"Slicer", "medkit"},
                              {"Slicer-Extension", "plug"},
                              {"Slicer-Scripted", "code"},
                              {"acct", "user"},
                              {"acct-group", "users"},
                              {"app", "cubes"},
                              {"app-accessibility", "universal-access"},
                              {"app-admin", "sliders"},
                              {"app-ai", "brain"},
                              {"app-alternatives", "exchange"},
                              {"app-antivirus", "shield"},
                              {"app-arch", "archive"},
                              {"app-backup", "history"},
                              {"app-benchmarks", "tachometer"},
                              {"app-cdr", "compact-disc"},
                              {"app-containers", "docker"},
                              {"app-crypt", "lock"},
                              {"app-dicts", "book-open"},
                              {"app-doc", "book"},
                              {"app-editors", "editor"},
                              {"app-emacs", "emacs"},
                              {"app-emulation", "clone"},
                              {"app-eselect", "sliders"},
                              {"app-exploits", "bug"},
                              {"app-fm", "folder-open"},
                              {"app-forensics", "search"},
                              {"app-fuzz", "random"},
                              {"app-homeassistant", "home"},
                              {"app-i18n", "language"},
                              {"app-laptop", "laptop"},
                              {"app-metrics", "line-chart"},
                              {"app-mobilephone", "mobile-phone"},
                              {"app-oam", "sliders"},
                              {"app-office", "file-word"},
                              {"app-officeext", "puzzle-piece"},
                              {"app-pda", "mobile-phone"},
                              {"app-portage", "gentoo"},
                              {"app-shells", "terminal"},
                              {"app-sports", "futbol-o"},
                              {"app-text", "text"},
                              {"app-util", "wrench"},
                              {"app-vim", "vim"},
                              {"app-voices", "microphone"},
                              {"app-xemacs", "emacs"},
                              {"arcade", "ghost"},
                              {"ayatana-indicators", "bell"},
                              {"budgie", "leaf"},
                              {"cli", "terminal"},
                              {"cli-arch", "archive"},
                              {"cli-grc", "paint-brush"},
                              {"cli-icam", "camera"},
                              {"cli-screen", "columns"},
                              {"cln-plugins", "bolt"},
                              {"cross", "chip"},
                              {"data-biology", "dna"},
                              {"dev", "code"},
                              {"dev-build", "hammer"},
                              {"dev-cmake", "cmake"},
                              {"dev-cpp", "cplusplus"},
                              {"dev-crystal", "crystal"},
                              {"dev-db", "database"},
                              {"dev-debug", "bug"},
                              {"dev-dotnet", "dotnet"},
                              {"dev-elisp", "emacs"},
                              {"dev-elixir", "elixir"},
                              {"dev-embedded", "chip"},
                              {"dev-erlang", "erlang"},
                              {"dev-fasmg", "chip"},
                              {"dev-gaclibs", "dotnet"},
                              {"dev-games", "gamepad"},
                              {"dev-gap", "square-root-variable"},
                              {"dev-go", "go"},
                              {"dev-haskell", "haskell"},
                              {"dev-java", "java"},
                              {"dev-javascript", "js"},
                              {"dev-js", "js"},
                              {"dev-lua", "lua"},
                              {"dev-ml", "ocaml"},
                              {"dev-mono", "dotnet"},
                              {"dev-nim", "nim"},
                              {"dev-node", "nodejs"},
                              {"dev-nodejs", "nodejs"},
                              {"dev-octave", "matlab"},
                              {"dev-perl", "perl"},
                              {"dev-php", "php"},
                              {"dev-python", "python"},
                              {"dev-qt", "qt"},
                              {"dev-ruby", "ruby"},
                              {"dev-rust", "rust"},
                              {"dev-tex", "tex"},
                              {"dev-texlive", "tex"},
                              {"dev-util", "wrench"},
                              {"dev-vcs", "git"},
                              {"dev-zig", "zig"},
                              {"dux", "desktop"},
                              {"fnf-engines", "cogs"},
                              {"funkin", "music"},
                              {"games", "gamepad"},
                              {"games-action", "bomb"},
                              {"games-arcade", "ghost"},
                              {"games-board", "dice"},
                              {"games-engines", "cogs"},
                              {"games-fps", "crosshairs"},
                              {"games-kids", "child"},
                              {"games-mud", "dungeon"},
                              {"games-puzzle", "puzzle-piece"},
                              {"games-racing", "flag-checkered"},
                              {"games-roguelike", "dungeon"},
                              {"games-rpg", "dragon"},
                              {"games-server", "server"},
                              {"games-simulation", "plane"},
                              {"games-sports", "futbol-o"},
                              {"games-strategy", "chess-knight"},
                              {"games-util", "wrench"},
                              {"games-vn", "comments"},
                              {"gnome", "paw"},
                              {"gnustep", "desktop"},
                              {"gui", "desktop"},
                              {"gui-apps", "window-maximize"},
                              {"gui-browser", "firefox"},
                              {"gui-capture", "camera"},
                              {"gui-libs", "layer-group"},
                              {"gui-office", "file-word"},
                              {"gui-terms", "terminal"},
                              {"gui-wm", "columns"},
                              {"hal-input", "keyboard-o"},
                              {"hal-light", "lightbulb-o"},
                              {"hyprland", "plug"},
                              {"intel", "chip"},
                              {"kde", "kdeneon"},
                              {"lab", "atom"},
                              {"llvm", "llvm"},
                              {"localai", "brain"},
                              {"lomiri", "mobile-phone"},
                              {"lomiri-indicators", "bell"},
                              {"lomiri-themes", "paint-brush"},
                              {"lxde", "snowflake-o"},
                              {"lxqt", "snowflake-o"},
                              {"mail", "mail"},
                              {"mail-filter", "filter"},
                              {"mail-mta", "paper-plane"},
                              {"mate", "leaf"},
                              {"maui", "desktop"},
                              {"media", "film"},
                              {"media-fonts", "font"},
                              {"media-gfx", "image"},
                              {"media-libs", "layer-group"},
                              {"media-plugins", "plug"},
                              {"media-radio", "tower-broadcast"},
                              {"media-sound", "music"},
                              {"media-tv", "tv"},
                              {"mpv", "film"},
                              {"mpv-plugin", "plug"},
                              {"mpv-shader", "magic"},
                              {"myruntime", "play-circle"},
                              {"net", "network"},
                              {"net-analyzer", "heartbeat"},
                              {"net-dialup", "phone"},
                              {"net-dns", "sitemap"},
                              {"net-firewall", "fire"},
                              {"net-fs", "folder"},
                              {"net-ftp", "download"},
                              {"net-im", "comments"},
                              {"net-irc", "hashtag"},
                              {"net-libs", "layer-group"},
                              {"net-mail", "mail"},
                              {"net-matrix", "comment"},
                              {"net-nds", "sitemap"},
                              {"net-news", "newspaper-o"},
                              {"net-nntp", "newspaper-o"},
                              {"net-p2p", "share-alt"},
                              {"net-print", "printer"},
                              {"net-proxy", "route"},
                              {"net-voip", "phone"},
                              {"net-vpn", "user-secret"},
                              {"net-wireless", "wifi"},
                              {"pantheon", "sun-o"},
                              {"pentoo", "bug"},
                              {"perl", "perl"},
                              {"phosh", "mobile-phone"},
                              {"plasma-theme", "paint-brush"},
                              {"platform", "desktop"},
                              {"plover-plugin", "keyboard-o"},
                              {"power", "bolt"},
                              {"prosody", "comment"},
                              {"res-cursors", "mouse-pointer"},
                              {"res-eclass", "file-code"},
                              {"res-fonts", "font"},
                              {"res-group", "users"},
                              {"res-ml", "brain"},
                              {"res-openpgp", "key"},
                              {"res-user", "user"},
                              {"ros", "robot"},
                              {"runit", "play-circle"},
                              {"sci", "flask"},
                              {"sci-astronomy", "moon-o"},
                              {"sci-biology", "dna"},
                              {"sci-calculators", "calculator"},
                              {"sci-electronics", "bolt"},
                              {"sci-geosciences", "earth-americas"},
                              {"sci-libs", "layer-group"},
                              {"sci-mathematics", "square-root-variable"},
                              {"sci-medical", "medkit"},
                              {"sci-ml", "brain"},
                              {"sci-physics", "atom"},
                              {"sci-visualization", "bar-chart"},
                              {"sdk", "code"},
                              {"sdk-cc", "c"},
                              {"sdk-ebuild", "gentoo"},
                              {"sdk-python", "python"},
                              {"sec-keys", "key"},
                              {"sec-policy", "shield"},
                              {"src-elisp", "emacs"},
                              {"sys", "terminal"},
                              {"sys-auth", "fingerprint"},
                              {"sys-block", "disk"},
                              {"sys-boot", "rocket"},
                              {"sys-cluster", "diagram-project"},
                              {"sys-devel", "hammer"},
                              {"sys-fabric", "network"},
                              {"sys-firmware", "chip"},
                              {"sys-fs", "disk"},
                              {"sys-kernel", "linux"},
                              {"sys-libs", "layer-group"},
                              {"sys-power", "power-off"},
                              {"sys-process", "tasks"},
                              {"tgbugs", "cubes"},
                              {"tower-defence", "chess-knight"},
                              {"ukui", "desktop"},
                              {"unity", "unity"},
                              {"unity-indicators", "bell"},
                              {"unity-lens", "th-large"},
                              {"vayerx", "cubes"},
                              {"vgs-sim", "plane"},
                              {"virtual", "clone"},
                              {"www", "globe"},
                              {"www-apache", "apache"},
                              {"www-apps", "th-large"},
                              {"www-client", "firefox"},
                              {"www-nginx", "nginx"},
                              {"www-plugins", "plug"},
                              {"www-servers", "server"},
                              {"x11", "desktop"},
                              {"x11-apps", "window-maximize"},
                              {"x11-drivers", "chip"},
                              {"x11-libs", "layer-group"},
                              {"x11-plugins", "plug"},
                              {"x11-terms", "terminal"},
                              {"x11-themes", "paint-brush"},
                              {"x11-wm", "columns"},
                              {"xfce", "feather"}};
    auto tile = tiles.find(category);
    if (tile == tiles.end())
        tile = tiles.find(category.substr(0, category.find('-')));
    const string kind = tile == tiles.end() ? "box" : tile->second;
    return "<span class=\"tile nf-" + kind + "\" aria-hidden=\"true\"></span>";
}
const Params maintenance_labels{{"archived", "Archived"}, {"unmaintained", "Probably unmaintained"}};

bool tagged(const Registry& registry, const string& name, const string& tag, int64_t now) {
    using namespace std::chrono;
    auto it = registry.repos.find(name);
    if (it == registry.repos.end())
        return false;
    const auto& repo = it->second;
    if (tag == "archived")
        return repo.archived;
    if (repo.last_change <= 0)
        return false;
    auto change = sys_seconds{seconds{repo.last_change}};
    auto day = floor<days>(change);
    return sys_days{year_month_day{day} + years{1}} + (change - day) <= sys_seconds{seconds{now}};
}

string maintenance_tags(const Registry& registry, const string& name, int64_t now) {
    string tags;
    for (const auto& [key, label] : maintenance_labels)
        if (tagged(registry, name, key, now))
            tags += "<span class=\"maintenance " + key + "\">" + label + "</span>";
    return tags;
}

bool maintenance_matches(const Plan& p, const Registry& registry, const string& name) {
    for (const auto& [key, label] : maintenance_labels) {
        if (selected(p.args, "maintenance", key) && !tagged(registry, name, key, p.now))
            return false;
        if (selected(p.args, "exclude_maintenance", key) && tagged(registry, name, key, p.now))
            return false;
    }
    return true;
}

string maintenance_filters(const Plan& p) {
    string bar =
        "<nav class=\"chips directory-filters filter-group\" aria-label=\"Maintenance\"><b>Maintenance</b>";
    for (const auto& [key, label] : maintenance_labels) {
        if (selected(p.args, "exclude_maintenance", key))
            continue;
        auto args = without_filter(p, "maintenance", key);
        bool active = selected(p.args, "maintenance", key);
        if (!active)
            args.emplace("maintenance", key);
        bar += "<span class=\"filter-link\"><a class=\"chip\" href=\"" + href(p.path, args) + "\"" +
               (active ? " aria-current=\"page\"" : "") + ">" + label + "</a>" +
               omit_link(p, "maintenance", key) + "</span>";
    }
    return bar + "</nav>";
}

string package_row(const Registry& registry, const Package& item, const Names& names, int64_t now) {
    string origins;
    for (size_t i = 0; i < std::min(names.size(), size_t{2}); ++i) {
        const auto& repo = names[i];
        origins += "<span class=\"provider\"><a href=\"" + href("/", {{"repo", repo}}) + "\">" +
                   icon("repo") + escape(repo) + "</a>" + overlay_link(repo) +
                   maintenance_tags(registry, repo, now) + "</span>";
    }
    if (names.size() > 2) {
        string rest;
        for (size_t i = 2; i < names.size(); ++i)
            rest += (i == 2 ? "" : ", ") + escape(names[i]);
        origins += "<span class=\"extra-repos\" tabindex=\"0\" title=\"" + rest +
                   "\" aria-label=\"Other overlays: " + rest + "\">+" + std::to_string(names.size() - 2) +
                   "<span role=\"tooltip\">" + rest + "</span></span>";
    }

    const auto atom = package_url(item);
    string s =
        "<article class=\"row\">" + category_icon(item.category) + "<div class=\"primary\"><h3><a href=\"" +
        atom + "\"><span>" + escape(item.category) + "/</span>" + escape(item.name) + "</a>" +
        "<code class=\"version\">" + escape(item.version) + "</code>" +
        (item.keyword_conflict ? "<span class=\"version invalid\">Conflicting KEYWORDS</span>" : "") +
        "</h3><p>" + (item.description.empty() ? "Description unavailable" : escape(item.description)) +
        "</p></div><div class=\"meta\"><span class=\"origin\">" + origins + "</span><small>";
    const int n = item.ebuilds.value_or(1);
    s += count(n) + (n == 1 ? " ebuild" : " ebuilds");
    s += " · First seen " + date(item.first_seen);
    s += "</small><small>Last updated " + date(item.last_updated);
    if (item.first_seen > now || item.last_updated > now)
        s += "<span class=\"future\">This package has a timestamp in the future.</span>";
    return s + "</small></div>" + icon("right") + "</article>";
}

Reply listing(const Plan& p, const Data& data, const Registry& registry) {
    string title =
        p.category_path.empty() ? "Gentoo package search" : param(p.args, "category") + " packages";
    int total = data.found;
    string q = param(p.args, "q");
    string label = q.empty() ? "Packages" : "Results for “" + escape(q) + "”";
    string s = "<div class=\"wrap columns\">" + sidebar(p, data.facets) +
               "<section class=\"results\"><div class=\"line\"><h2>" + label + "<span class=\"counter\">" +
               count(total) + "</span></h2>" + sort_menu(p) + "</div>" + "<p class=\"totals\">" +
               count(data.total_ebuilds) + (data.total_ebuilds == 1 ? " ebuild" : " ebuilds") +
               " in the full index</p>" + chips(p);
    auto sort = package_sort(p.args);
    if (sort == "first_seen" || sort == "first_seen_asc") {
        s += sort == "first_seen" ? "<p class=\"note\">Newest" : "<p class=\"note\">Oldest";
        s += " packages first, by the earliest known appearance of each "
             "<code>category/name</code> across all indexed overlays. New versions keep the original "
             "date.</p>";
    } else if (sort == "updated" || sort == "updated_asc")
        s += "<p class=\"note\">Sorted by the latest addition or edit of a current ebuild across all "
             "indexed overlays. Future dates appear last.</p>";
    s += "<div class=\"panel\">";
    for (const auto& row : data.items)
        s += package_row(registry, row,
                         data.providers.contains(row.atom) ? data.providers.at(row.atom) : Names{row.repo},
                         p.now);
    if (data.items.empty())
        s += "<div class=\"empty\"><h3>No matching packages</h3><p>Try a shorter query or clear a "
             "filter.</p><a href=\"/\">Browse all packages</a></div>";
    s += "</div>" + pager(p, total) + "</section></div>";
    return search_page(p, q.empty() ? title : q, hero(p, title, "Search packages"), std::move(s));
}
string overlay_sidebar(const Plan& p, const std::map<string, int>& counts) {
    std::vector<Count> overlays;
    for (const auto& [name, total] : counts)
        if (!selected(p.args, "exclude_repo", name))
            overlays.push_back({name, total});
    std::ranges::stable_sort(overlays, std::greater{}, &Count::count);
    string panel = "<div class=\"wrap columns\">" + filter_panel() +
                   "<details id=\"facet-repo\" open><summary>Overlay" + icon("down") + "</summary>";
    if (p.args.contains("repo"))
        panel += "<a class=\"reset\" href=\"" + change(p, "repo", "") + "\">All overlays</a>";
    string more;
    int index = 0;
    for (const auto& [name, total] : overlays) {
        const bool active = selected(p.args, "repo", name);
        auto& section = ++index <= 6 || active ? panel : more;
        section += "<div class=\"choice\" data-count=\"" + std::to_string(total) +
                   "\"><a class=\"filter\" href=\"" + change(p, "repo", active ? "" : name) + "\"" +
                   (active ? " aria-current=\"page\"" : "") + "><span class=\"value\" title=\"" +
                   escape(name) + "\">" + escape(name) + "</span><small>" + count(total) + "</small></a>" +
                   omit_link(p, "repo", name) + "</div>";
    }
    panel += more_choices("repo", more);
    if (p.path == "/issues")
        panel += exact_names("repo") + R"(<input type="submit" class="submit apply" value="Apply filters">)";
    return panel + "</details></div></aside>";
}

Reply issues(const Plan& p, const Registry& registry) {
    const auto banner = hero(p, "Indexing issues", "Search issues");
    string s = "<section class=\"wrap catalog\">";
    if (!registry.report)
        return search_page(
            p, "Issues", banner,
            s + "<div class=\"panel empty\">No scan report has been published yet.</div></section>");
    const auto& report = *registry.report;
    const auto q = lower(param(p.args, "q")), kind = param(p.args, "kind"), cause = param(p.args, "cause"),
               outcome = param(p.args, "outcome");
    const Params types{{"qa", "QA"},
                       {"invalid", "Invalid data"},
                       {"unavailable", "Unavailable"},
                       {"compatibility", "Compatibility"}};
    const auto severity = param(p.args, "severity");
    std::map<string, int> by_type, by_outcome, by_source, by_overlay, by_severity;
    std::map<string, std::map<string, int>> by_cause;
    Params pkgcheck_labels;
    auto cause_link = [&](const string& origin, const string& value) {
        auto args = p.args;
        args.erase("page");
        args.erase("cause");
        args.erase("source");
        args.emplace("source", origin);
        if (!value.empty())
            args.emplace("cause", value);
        return href(p.path, args);
    };
    const auto source = param(p.args, "source");
    int total = 0, offset = (p.page - 1) * p.limit;
    string entries;
    for (const auto& issue : report.issues) {
        const auto& origin = issue.repo;
        const auto& type = issue.kind;
        // Old snapshots and network caches also use "ResultName: diagnostic".
        // Retain broad cause values for existing bookmarks and scan failures.
        const string bucket = issue_causes.contains(issue.cause) ? issue.cause : "other";
        string reason = bucket;
        if (issue.source == "pkgcheck" && type == "qa") {
            const auto colon = issue.message.find(": ");
            if (colon != string::npos && pkgcheck_result(string_view(issue.message).substr(0, colon)))
                reason = issue.message.substr(0, colon);
        }
        if (!maintenance_matches(p, registry, origin) || selected(p.args, "exclude_repo", origin) ||
            selected(p.args, "exclude_source", issue.source) || selected(p.args, "exclude_kind", type) ||
            selected(p.args, "exclude_severity", issue.severity) ||
            selected(p.args, "exclude_cause", reason) || selected(p.args, "exclude_cause", bucket))
            continue;
        if (!q.empty() &&
            !lower(origin + " " + issue.source + " " + issue.severity + " " + issue.subject + " " +
                   issue.message + " " + issue.action + " " + issue_causes.at(bucket) + " " + issue.log)
                 .contains(q))
            continue;
        const auto action = std::ranges::find_if(
            issue_outcomes, [&](const auto& field) { return field.second == issue.action; });
        const string result = action == issue_outcomes.end() ? "other" : action->first;
        const bool type_ok = kind.empty() || type == kind;
        const bool cause_ok = cause.empty() || reason == cause || bucket == cause;
        const bool outcome_ok = outcome.empty() || result == outcome;
        const bool source_ok = source.empty() || source == issue.source;
        const bool severity_ok = severity.empty() || severity == issue.severity;
        if (type_ok && cause_ok && outcome_ok && source_ok && severity_ok)
            ++by_overlay[origin];
        if (p.args.contains("repo") && !selected(p.args, "repo", origin))
            continue;
        if (type_ok && cause_ok && outcome_ok) {
            if (severity_ok) {
                ++by_source[""];
                ++by_source[issue.source];
            }
            if (source_ok) {
                ++by_severity[""];
                if (!issue.severity.empty())
                    ++by_severity[issue.severity];
            }
        }
        if (!source_ok || !severity_ok)
            continue;
        // Count alternatives with every other filter still applied.
        if (cause_ok && outcome_ok) {
            ++by_type[""];
            ++by_type[type];
        }
        if (type_ok && outcome_ok) {
            ++by_cause[issue.source][""];
            ++by_cause[issue.source][reason];
            if (issue.source == "pkgcheck" && !pkgcheck_labels.contains(reason)) {
                string caption = escape(param(issue_causes, reason, reason));
                if (!issue.severity.empty())
                    caption += " <span class=\"severity\">" + escape(issue.severity) + "</span>";
                pkgcheck_labels.emplace(reason, std::move(caption));
            }
        }
        if (type_ok && cause_ok) {
            ++by_outcome[""];
            ++by_outcome[result];
        }
        if (!type_ok || !cause_ok || !outcome_ok || ++total <= offset || total > offset + p.limit)
            continue;
        auto subject = escape(issue.subject);
        auto atom = issue.atom;
        if (!atom.empty()) {
            auto split = atom.find('/');
            subject = "<a href=\"/" + encode(atom.substr(0, split)) + "/" + encode(atom.substr(split + 1)) +
                      "\">" + subject + "</a>";
        }
        const string label = param(types, type, "Other");
        entries += "<article class=\"entry issue\"><div><div class=\"issue-title\"><strong>" + subject +
                   "</strong><a class=\"repo\" href=\"" + change(p, "repo", origin) + "\">" + icon("repo") +
                   escape(origin) + "</a>" + omit_link(p, "repo", origin) + overlay_link(origin) +
                   "</div><p>" + escape(issue.message) + "</p>";
        entries +=
            "<small>" + escape(issue.source) + (issue.severity.empty() ? "" : " · " + escape(issue.severity));
        if (issue.checked > 0)
            entries += " · checked " + date(issue.checked);
        entries += "</small>";
        if (auto log = issue.log; !log.empty())
            entries += "<details class=\"diagnostic\"><summary>Error log " + icon("down") +
                       "</summary><pre>" + escape(log) + "</pre></details>";
        entries += "</div><div class=\"outcome\"><span class=\"version " + escape(type) + "\">" + label +
                   "</span><a href=\"" + cause_link(issue.source, reason) + "\">" +
                   escape(param(issue_causes, reason, reason)) + "</a><small>" + escape(issue.action) + "</small></div></article>";
    }
    s = overlay_sidebar(p, by_overlay) + "<section class=\"catalog\">";
    s += "<div class=\"line issue-totals\"><h2>Issues<span class=\"counter\">" + count(total) +
         "</span></h2><span class=\"legend\">" + count(report.indexed) + " indexed · " +
         count(report.partial) + " partial · " + count(report.skipped) + " skipped</span></div>";
    auto facet = [&](const string& key, const Params& options, std::map<string, int>& totals, bool exclude,
                     const string& group = "") {
        const auto current = param(p.args, key);
        const auto title = group.empty() ? labels.at(key) : issue_sources.at(group) + " causes";
        string bar = "<nav class=\"chips directory-filters filter-group\" aria-label=\"" + title + "\"><b>" +
                     title + "</b>";
        auto add = [&](const string& value, const string& caption) {
            const auto link = group.empty() ? change(p, key, value) : cause_link(group, value);
            const bool active = current == value && (group.empty() || group == source);
            bar += "<span class=\"filter-link\"><a class=\"chip\" href=\"" + link + "\"" +
                   (active ? " aria-current=\"page\"" : "") + ">" + caption + " " + count(totals[value]) +
                   "</a>" + (value.empty() || !exclude ? "" : omit_link(p, key, value)) + "</span>";
        };
        add("", "All");
        for (const auto& [value, caption] : options)
            if ((totals[value] || (value == current && (group.empty() || group == source)) ||
                 key == "kind") &&
                !selected(p.args, "exclude_" + key, value))
                add(value, caption);
        return bar + "</nav>";
    };
    if (!report.qa_pending.empty())
        s += "<p class=\"note\">Offline pkgcheck results are pending. Refresh this page later to see them.</p>";
    s += maintenance_filters(p) + facet("source", issue_sources, by_source, true) +
         facet("kind", types, by_type, true);
    Params levels;
    for (const auto& [level, _] : by_severity)
        if (!level.empty())
            levels.emplace(level, escape(level));
    if (!severity.empty())
        levels.emplace(severity, escape(severity));
    if (!levels.empty())
        s += facet("severity", levels, by_severity, true);
    for (const string group : {"internal", "pkgcheck", "pkgcraft"})
        if (by_cause.contains(group) || group == source)
            s += facet("cause", group == "pkgcheck" ? pkgcheck_labels : issue_causes, by_cause[group],
                       true, group);
    s += facet("outcome", issue_outcomes, by_outcome, false) + chips(p) + "<div class=\"panel\">";
    if (entries.empty())
        entries = "<div class=\"empty\">No matching issues.</div>";
    return search_page(p, "Issues", banner, s + entries + "</div>" + pager(p, total) + "</section></div>");
}

string glsa_ranges(const std::vector<VersionRange>& rules, bool vulnerable) {
    if (rules.empty())
        return {};
    static const Params operators = {{"lt", "&lt;"}, {"le", "≤"}, {"eq", "="}, {"ge", "≥"}, {"gt", "&gt;"}};
    string ranges = vulnerable ? "<span class=\"vulnerable\"><b>Affected</b>"
                               : "<span class=\"unaffected\"><b>Unaffected</b>";
    for (const auto& rule : rules) {
        const bool revision = rule.range.starts_with("r") && operators.contains(rule.range.substr(1));
        const auto op = revision ? rule.range.substr(1) : rule.range;
        ranges +=
            "<code>" + (operators.contains(op) ? operators.at(op) : escape(op)) + " " + escape(rule.version);
        if (revision)
            ranges += " (same version, revisions only)";
        if (!rule.slot.empty())
            ranges += " · slot " + escape(rule.slot);
        ranges += "</code>";
    }
    return ranges + "</span>";
}

string glsa_packages(const Advisory& row) {
    auto link = [](const string& name) {
        return "<a class=\"tag\" href=\"" + href("/", {{"q", name}}) + "\">" + escape(name) + "</a>";
    };
    string out;
    // A package can appear more than once for different architectures.
    for (const auto& group : row.affected) {
        out += "<div class=\"ranges\"><span>" + link(group.name);
        if (!group.arch.empty() && group.arch != "*")
            out += " <small>" + escape(group.arch) + "</small>";
        out +=
            "</span>" + glsa_ranges(group.vulnerable, true) + glsa_ranges(group.unaffected, false) + "</div>";
    }
    if (row.affected.empty())
        for (const auto& name : row.packages)
            out += link(name);
    return out;
}

string news_path(const News& item) {
    return "/news/" + encode(item.repo) + "/" + encode(item.id);
}

Reply news_article(const Plan& p, const Registry& registry) {
    for (const auto& item : registry.news) {
        if (p.path != "/news/" + item.repo + "/" + item.id)
            continue;
        string body = "<article class=\"wrap detail bulletin\"><a href=\"/news\">Overlays' news</a> · " +
                      overlay_link(item.repo, item.repo) + "<h1>" + escape(item.title) + "</h1><p>" +
                      escape(item.date) + " · " + escape(item.lang) + "</p>";
        for (const auto& author : item.authors)
            body += "<p>Author: " + escape(author) + "</p>";
        if (!item.conditions.empty()) {
            body += "<h2>Applies to</h2><ul>";
            for (const auto& rule : item.conditions)
                body += "<li>" + escape(rule) + "</li>";
            body += "</ul>";
        }
        body += "<pre lang=\"" + escape(item.lang) + "\">" + escape(item.body) + "</pre>";
        for (const auto& [lang, text] : item.translations)
            body += "<details><summary>Translation · " + escape(lang) + "</summary><pre lang=\"" +
                    escape(lang) + "\">" + escape(text) + "</pre></details>";
        if (item.repo == "gentoo")
            body += outside("https://github.com/gentoo/gentoo-news/blob/master/README",
                            "News credits and license");
        return {200, layout("/news", item.title, body + "</article>", p.indexed_at)};
    }
    throw ClientError(404, "News item not found.");
}

string news_sidebar(const Plan& p, const Registry& registry, const string& q) {
    std::map<string, int> counts;
    for (const auto& item : registry.news)
        if (q.empty() || lower(item.title + " " + item.date + " " + item.repo).contains(q))
            ++counts[item.repo];
    return overlay_sidebar(p, counts);
}

Reply feed(const Plan& p, const Registry& registry) {
    const bool news = p.path == "/news";
    const auto& warning = news ? registry.news_warning : registry.glsa_warning;
    const string title = news ? "Overlays' news" : "Security advisories";
    const string q = lower(param(p.args, "q"));
    string entries;
    int total = 0, offset = (p.page - 1) * p.limit;
    auto include = [&](const string& fields, const string& date) {
        if (!q.empty() && !lower(fields).contains(q))
            return false;
        if (total++ < offset || total > offset + p.limit)
            return false;
        entries += "<div class=\"entry bulletin\"><small>" + escape(date) + "</small>";
        return true;
    };
    if (news) {
        for (const auto& row : registry.news) {
            if (!matches(p.args, "repo", row.repo))
                continue;
            if (!include(row.title + " " + row.date + " " + row.repo, row.date))
                continue;
            entries += "<div><a class=\"repo\" href=\"" + change(p, "repo", row.repo) + "\">" + icon("repo") +
                       escape(row.repo) + "</a>" + omit_link(p, "repo", row.repo) + overlay_link(row.repo) +
                       "<h3><a href=\"" + news_path(row) + "\">" + escape(row.title) +
                       "</a></h3><details><summary>Read here" + icon("down") + "</summary><pre>" +
                       escape(row.body) + "</pre></details></div></div>";
        }
    } else {
        for (const auto& row : registry.glsa) {
            string fields = row.title + " " + row.date + " " + row.id;
            if (!q.empty()) {
                for (const auto& name : row.packages)
                    fields += " " + name;
                for (const auto& group : row.affected)
                    for (auto rules : {&group.vulnerable, &group.unaffected})
                        for (const auto& rule : *rules)
                            fields += " " + rule.version;
            }
            if (!include(fields, row.date))
                continue;
            entries += "<div>" +
                       outside("https://security.gentoo.org/glsa/" + encode(row.id),
                               "GLSA " + row.id + " · " + row.title) +
                       "<p>" + escape(row.summary) + "</p>";
            entries += glsa_packages(row);
            entries += "</div></div>";
        }
    }
    if (entries.empty())
        entries = "<div class=\"empty\">No entries found.</div>";
    return search_page(
        p, title,
        hero(p, title, news ? "Filter by title, overlay or date" : "Filter by package, title or GLSA ID"),
        (news ? news_sidebar(p, registry, q) : string{}) + "<section class=\"wrap catalog\">" +
            (!warning.empty() ? "<p class=\"note\">" + escape(warning) + "</p>" : string{}) +
            "<div class=\"line\"><h2>" + string(news ? "News" : "GLSAs") + "<span class=\"counter\">" +
            count(total) + "</span></h2>" +
            outside(news ? "https://www.gentoo.org/support/news-items/" : "https://security.gentoo.org/glsa/",
                    "Gentoo archive") +
            "</div>" + (news ? chips(p) : "") + "<div class=\"panel\">" + entries + "</div>" +
            pager(p, total) + "</section>" + (news ? "</div>" : ""));
}

struct Listing {
    string reason, detail, log;
};

bool contains(const Names& names, const string& name) {
    return std::ranges::find(names, name) != names.end();
}

Listing listed_only(const Registry& registry, const string& name) {
    if (!contains(registry.failed, name) && !contains(registry.selected, name))
        return {"Not selected", "This overlay was not selected for the last refresh."};
    Listing listing;
    if (contains(registry.failed, name))
        listing = {"Failed to sync", "No enabled source could be synchronized."};
    else if (registry.report && contains(registry.report->empty_repos, name))
        listing = {"Empty · no ebuilds", "No ebuild files found."};
    else
        listing = {"Failed to parse", "The scan produced no indexable ebuilds for this overlay."};
    // Only the scanner's redacted public excerpts may appear in the UI.
    if (registry.report) {
        for (const auto& issue : registry.report->issues) {
            if (issue.repo != name || issue.action != "Skipped")
                continue;
            if (issue.subject == "Sync" || issue.subject == "Repository")
                listing.detail = issue.message;
            if (listing.log.empty() && !issue.log.empty())
                listing.log = issue.log;
            if (issue.subject == "Sync")
                break;
        }
    }
    return listing;
}

string source_line(const Source& source) {
    // Sources that are unsuitable for checkout (including SSH) are still useful to readers.
    const auto& url = source.url;
    string xml = "<source type=\"" + escape(source.type) + "\"";
    if (!source.module.empty())
        xml += " module=\"" + escape(source.module) + "\"";
    xml += ">";
    auto link = outside(url, escape(url));
    return escape(xml) + (link.empty() ? escape(escape(url)) : link) + "&lt;/source&gt;";
}

string check_icon(const string& label, const std::optional<Check>& check) {
    const auto title = escape(label + " · " +
                              (!check      ? "Not checked"
                               : check->ok ? "Available"
                                           : check->error));
    return "<span role=\"img\" title=\"" + title + "\" aria-label=\"" + title + "\">" +
           (!check                                                                   ? "–"
            : check->ok                                                              ? "✅"
            : check->skipped || check->error == "SSH is disabled for anonymous sync" ? "⭕️"
                                                                                     : "❌") +
           "</span>";
}

// Annotations are separate nodes. Removing them restores the public definition verbatim.
string definition_html(const Overlay& overlay, bool failed) {
    string_view input = overlay.definition;
    string html = "<pre class=\"definition\"><code>";
    const bool json = overlay.custom;
    string key, suffix;
    size_t source = 0, feed = 0;
    bool marked = false;
    auto annotate = [&](bool sync) {
        string label;
        std::optional<Check> check;
        if (sync && source < overlay.sources.size()) {
            const auto& src = overlay.sources[source++];
            label = "Sync URL " + std::to_string(source);
            check = src.check;
            if (!marked && !overlay.source_url.empty() && src.url == overlay.source_url &&
                src.type == overlay.transport && src.module == overlay.source_module) {
                marked = true;
                suffix = "<span data-annotation class=\"synced\">" +
                         string(failed ? " (← previous checkout)" : " (← synced via this)") + "</span>";
            }
        } else if (!sync && feed < overlay.feeds.size()) {
            const auto& item = overlay.feeds[feed++];
            label = "Feed " + std::to_string(feed);
            check = item.check();
        } else
            return;
        html += "<span data-annotation>" + check_icon(label, check) + " </span>";
        if (check && !check->ok)
            suffix += "<span data-annotation class=\"source-error\"> (" + escape(check->error) + ")</span>";
    };
    if (!overlay.sources.empty() && overlay.derived_https) {
        html += "<span data-annotation>";
        annotate(true);
        html += source_line(overlay.sources.front()) + " (derived HTTPS URL)";
        html += suffix + "\n</span>";
        suffix.clear();
    }
    auto value = [&](string_view text) {
        const auto start = text.find_first_not_of(" \r\n\t");
        if (start == string_view::npos)
            return string(text);
        const auto end = text.find_last_not_of(" \r\n\t") + 1;
        string address(text.substr(start, end - start)), label = escape(address);
        if (key == "email" || key == "emails")
            label = "<a href=\"mailto:" + encode(address) + "\">" + label + "</a>";
        else if (key == "url" || key == "source" || key == "feed" || key == "feeds" || key == "url_feed" ||
                 key == "url_homepage" || key == "homepage") {
            if (key == "url_homepage" || key == "homepage")
                address = overlay.homepage;
            // Link the parsed URL but keep the original escaping for display and Copy.
            else if (!json && key == "source" && source)
                address = overlay.sources[source - 1].url;
            else if (!json && key == "feed" && feed)
                address = overlay.feeds[feed - 1].url;
            if (!outside(address, address).empty())
                label = "<a href=\"" + escape(address) + "\"" + new_tab + ">" + label + "</a>";
        }
        return string(text.substr(0, start)) + label + string(text.substr(end));
    };
    auto finish = [&] {
        html += suffix;
        suffix.clear();
    };
    while (!input.empty()) {
        size_t length = 1;
        if (json && input.front() == '"') {
            size_t end = 1;
            for (; end < input.size() && input[end] != '"'; ++end)
                if (input[end] == '\\')
                    ++end;
            if (end >= input.size()) {
                html += escape(input);
                break;
            }
            length = end + 1;
            auto next = input.find_first_not_of(" \t\r\n", length);
            auto text = input.substr(1, end - 1);
            if (next < input.size() && input[next] == ':') {
                key = text;
                if (key == "url" || key == "url_feed")
                    annotate(key == "url");
                html += "<span class=\"syntax\">" + escape(input.substr(0, length)) + "</span>";
            } else {
                if (key == "feeds")
                    annotate(false);
                html += "&quot;" + value(text) + "&quot;";
                finish();
            }
        } else if (!json && input.front() == '<') {
            auto end = input.find('>');
            if (end == string_view::npos) {
                html += escape(input);
                break;
            }
            length = end + 1;
            auto tag = input.substr(1, end - 1);
            key = tag.substr(0, tag.find_first_of(" \t\r\n/"));
            if (key == "source" || key == "feed")
                annotate(key == "source");
            html += "<span class=\"syntax\">" + escape(input.substr(0, length)) + "</span>";
            if (tag == "/source" || tag == "/feed" || tag.ends_with('/'))
                finish();
        } else if (!json) {
            length = std::min(input.size(), input.find('<'));
            html += value(input.substr(0, length));
        } else
            html += escape(input.substr(0, 1));
        input.remove_prefix(length);
    }
    return html + "</code></pre>";
}

string overlay_row(const Registry& registry, const string& name, const Overlay& repo, int n, bool expanded,
                   int64_t now) {
    const auto listing = n ? Listing{} : listed_only(registry, name);
    const bool failed = contains(registry.failed, name);
    string row = string("<details class=\"overlay\"") + (expanded ? " open" : "") +
                 "><summary><span class=\"overlay-info\"><span "
                 "class=\"overlay-title\"><strong>" +
                 escape(name) + "</strong>";
    row += maintenance_tags(registry, name, now);
    if (repo.custom || repo.official)
        row += "<span class=\"version\">" + string(repo.custom ? "Custom" : "Official") + "</span>";
    const auto link = repository_url(registry, name);
    row += outside(link, link == repo.homepage ? "Homepage" : "Repository");
    if (link != repo.homepage)
        row += outside(repo.homepage, "Homepage");
    row += "</span>";
    if (!repo.description.empty())
        row += "<span class=\"description\">" + escape(repo.description) + "</span>";
    row += "<span class=\"link-checks\"><span>Sync URLs";
    if (repo.sources.empty())
        row += " —";
    for (size_t i = 0; i < repo.sources.size(); ++i)
        row += " " + check_icon("Sync URL " + std::to_string(i + 1), repo.sources[i].check);
    row += "</span>";
    if (!repo.feeds.empty()) {
        row += "<span>Feed";
        for (size_t i = 0; i < repo.feeds.size(); ++i) {
            const auto& feed = repo.feeds[i];
            row += " " + check_icon("Feed " + std::to_string(i + 1), feed.check());
        }
        row += "</span>";
    }
    row += "</span>";
    row += "</span><span class=\"overlay-status\">";
    if (n)
        row += "<a href=\"" + href("/", {{"repo", name}}) + "\">" + count(n) +
               (n == 1 ? " ebuild" : " ebuilds") + "</a>";
    else
        row += "<small>Listed only</small><strong>" + escape(listing.reason) + "</strong>";
    row += "</span>" + icon("down") + "</summary><div class=\"overlay-detail diagnostic\">";
    if (!listing.detail.empty())
        row += "<p>" + escape(listing.detail) + "</p>";
    if (!listing.log.empty())
        row += "<pre>" + escape(listing.log) + "</pre>";
    if (n && failed)
        row += "<p>Sync failed. The index uses a previous checkout.</p>";
    if (!repo.definition.empty())
        row += definition_html(repo, failed);
    bool feed_error = false;
    for (const auto& feed : repo.feeds) {
        if (repo.definition.empty()) {
            const auto anchor = outside(feed.url, feed.url);
            row += "<span class=\"feed-link\">" + check_icon("Feed", feed.check()) +
                   (anchor.empty() ? "Invalid feed URL" : anchor) + "</span>";
        }
        if (feed.ok == false) {
            feed_error = true;
            if (repo.definition.empty())
                row += "<small class=\"feed-error\">Feed check failed. " + escape(feed.error) + "</small>";
        }
    }
    if (failed || feed_error || (!n && contains(registry.selected, name)))
        row += "<a href=\"" + href("/issues", {{"repo", name}}) + "\">View overlay issues</a>";
    if (repo.sources.empty())
        row += "<p>No sources listed.</p>";
    else if (repo.definition.empty()) {
        row += "<pre class=\"sources\"><code>";
        bool marked = false;
        for (size_t i = 0; i < repo.sources.size(); ++i) {
            const auto& source = repo.sources[i];
            if (i)
                row += "\n";
            row += check_icon("Sync URL " + std::to_string(i + 1), source.check) + " ";
            if (!marked && !repo.source_url.empty() && source.url == repo.source_url &&
                source.type == repo.transport && source.module == repo.source_module) {
                marked = true;
                row += "<span class=\"synced\">" + source_line(source) +
                       (failed ? " (← previous checkout)" : " (← synced via this)") + "</span>";
            } else
                row += source_line(source);
            if (source.check && !source.check->ok)
                row += " <span class=\"source-error\">(" + escape(source.check->error) + ")</span>";
        }
        row += "</code></pre>";
    }
    return row + "</div></details>";
}

string localized(const Params& texts, const string& english = {}) {
    if (texts.empty() && english.empty())
        return {};
    string first = !english.empty() || texts.contains("en") ? "en" : texts.begin()->first;
    string result = "<p lang=\"" + escape(first) + "\">" + (first == "en" ? "" : "[" + escape(first) + "] ") +
                    escape(english.empty() ? texts.at(first) : english) + "</p>";
    string more;
    for (const auto& [language, text] : texts) {
        if (language != first)
            more += "<p lang=\"" + escape(language) + "\"><b>" + escape(language) + "</b> · " + escape(text) +
                    "</p>";
    }
    if (!more.empty())
        result += "<details><summary>Translations</summary>" + more + "</details>";
    return result;
}

Reply directory(const Plan& p, const Data& data, const Registry& registry) {
    const bool overlays = p.directory == "repo", flags = p.directory == "flags";
    string title = overlays ? "Overlays" : flags ? "USE flags" : "Categories";
    string key = flags ? "flag" : p.directory;
    const auto& facets = data.facets;
    std::map<string, int> values;
    if (facets.contains(p.directory))
        for (auto& f : facets.at(p.directory))
            values[f.value] = f.count;
    const auto& entries = registry.repos;
    const auto& descriptions = registry.flags;
    const auto translations = [&](const string& name) -> const Params& {
        static const Params empty;
        const auto id = key + ":" + name;
        if (registry.report && registry.report->descriptions.contains(id))
            return registry.report->descriptions.at(id);
        return empty;
    };
    int indexed = 0, listed = 0;
    if (overlays)
        for (auto& [k, v] : entries)
            values.try_emplace(k, 0);
    std::vector<string> keys;
    string q = lower(param(p.args, "q"));
    auto description = [&](const string& name) -> string {
        if (overlays && entries.contains(name))
            return entries.at(name).description;
        string words = flags ? param(descriptions, name) : "";
        for (const auto& [_, text] : translations(name))
            words += " " + text;
        return words;
    };
    const auto status = param(p.args, "status");
    int customCount = 0, laymanCount = 0;
    for (auto& [name, n] : values) {
        if (!q.empty() && lower(name + " " + description(name)).find(q) == string::npos)
            continue;
        if (overlays) {
            if (!maintenance_matches(p, registry, name) || !matches(p.args, "repo", name))
                continue;
            const bool custom = entries.contains(name) && entries.at(name).custom;
            const bool status_matches = status.empty() || status == (n ? "indexed" : "listed");
            if (status_matches)
                ++(custom ? customCount : laymanCount);
            if (!matches(p.args, "source", custom ? "custom" : "layman"))
                continue;
            ++(n ? indexed : listed);
            if (!status_matches)
                continue;
        }
        keys.push_back(name);
    }
    std::sort(keys.begin(), keys.end(), [&](const string& a, const string& b) {
        if (bool(values.at(a)) != bool(values.at(b)))
            return values.at(a) > 0;
        return lower(a) < lower(b);
    });
    string s = "<section class=\"wrap catalog\"><div class=\"line directory-heading\"><h2>" + title +
               "<span class=\"counter\">" + count(keys.size()) + "</span></h2>";
    if (overlays) {
        auto link = [&](const string& filter, const string& value, const string& label, int n) {
            return "<a class=\"chip\" href=\"" + change(p, filter, value) + "\"" +
                   (param(p.args, filter) == value ? " aria-current=\"page\"" : "") + ">" + label + " " +
                   count(n) + "</a>";
        };
        s += "<nav class=\"chips directory-filters overlay-statuses\" aria-label=\"Overlay status\">" +
             link("status", "", "All", indexed + listed) + link("status", "indexed", "Indexed", indexed) +
             link("status", "listed", "Listed only", listed) + "</nav></div>";
        s += "<nav class=\"chips directory-filters overlay-sources\" aria-label=\"Overlay source\">" +
             link("source", "", "All", laymanCount + customCount) + "<span class=\"layman-filter\">" +
             link("source", "layman", "Layman", laymanCount) + "<a class=\"registry-link\" href=\"" +
             layman_url +
             "\" aria-label=\"Open the Layman registry on GitHub\" title=\"Open the Layman registry on "
             "GitHub\"" +
             new_tab + ">" + icon("external") + "</a></span>" +
             link("source", "custom", "Custom", customCount) + "</nav>";
    } else
        s += "<span class=\"legend\">Packages</span></div>";
    if (overlays)
        s += maintenance_filters(p);
    s += chips(p) + "<div class=\"panel\">";
    int start = (p.page - 1) * p.limit;
    for (int i = start; i < std::min(int(keys.size()), start + p.limit); i++) {
        const auto& name = keys.at(i);
        int n = values.at(name);
        if (overlays) {
            static const Overlay unknown;
            s += overlay_row(registry, name, entries.contains(name) ? entries.at(name) : unknown, n,
                             p.args.contains("repo") && keys.size() == 1, p.now);
            continue;
        }
        s += "<div class=\"entry\">";
        if (!flags)
            s += category_icon(name);
        s += "<div class=\"primary\"><a href=\"" + (flags ? href("/", {{key, name}}) : category_url(name)) +
             "\">" + escape(name) + "</a>";
        s += localized(translations(name), flags ? param(descriptions, name) : "");
        s += "</div><small>" + count(n) + "</small></div>";
    }
    if (start >= int(keys.size()))
        s += "<p class=\"empty\">No entries found.</p>";
    return search_page(p, title, hero(p, title, "Filter " + lower(title)),
                       s + "</div>" + pager(p, int(keys.size())) + "</section>");
}

string metadata(const string& label, const string& value) {
    if (value.empty())
        return "";
    return "<dt>" + label + "</dt><dd>" + value + "</dd>";
}
string version(const Package& item, const Registry& registry, int64_t now) {
    string id = escape(item.id), repo = item.repo, path = "/ebuild/" + id;
    string link = overlay_link(repo, repo) + maintenance_tags(registry, repo, now);
    const auto filter = href("/", {{"repo", repo}});
    string out =
        "<details id=\"v" + id +
        "\" class=\"panel release\"><summary class=\"release-head\">"
        "<code>=" +
        escape(item.atom) + "-" + escape(item.version) + "::" + link +
        "</code>"
        "<span class=\"date\">" +
        date_label(item) + " · " + date(item.added) + "</span>" + icon("down") +
        "</summary><div class=\"release-body\"><div class=\"release-flags\"><a class=\"repo\" href=\"" +
        filter + "\">" + icon("repo") + "All packages in " + escape(repo) + "</a>";
    if (item.masked.value_or(false))
        out += "<span class=\"warning\">Masked</span>";
    if (item.live.value_or(false))
        out += "<span class=\"version\">Live</span>";
    if (item.keyword_conflict)
        out += "<a class=\"warning\" href=\"" +
               href("/issues",
                    {{"repo", repo}, {"cause", "keyword-conflict"}, {"q", item.atom + "-" + item.version}}) +
               "\">Conflicting KEYWORDS</a>";
    bool partial = item.partial;
    if (partial)
        out += "<a class=\"warning partial\" href=\"" +
               href("/issues", {{"repo", repo}, {"q", item.atom + "-" + item.version}}) +
               "\">Partial metadata</a>";
    out += "</div><dl>";
    if (!item.longdescriptions.empty())
        out += metadata("Description", localized(item.longdescriptions));
    for (const auto& person : item.maintainers) {
        string contact = escape(person.name);
        if (!person.email.empty())
            contact += " <a href=\"mailto:" + encode(person.email) + "\">" + escape(person.email) + "</a>";
        out += metadata("Maintainer", contact);
    }
    string archs, flags, links;
    for (auto& v : item.keywords) {
        auto kw = v;
        auto status = kw.starts_with('~') ? "testing" : kw.starts_with('-') ? "disabled" : "stable";
        archs += "<code class=\"tag " + string(status) + "\">" + escape(kw) + "</code>";
    }
    for (auto& v : item.iuse) {
        string flag = v, name = flag;
        if (name.starts_with('+') || name.starts_with('-'))
            name.erase(0, 1);
        auto hint = param(item.flag_help, name);
        if (hint.empty())
            hint = param(registry.flags, name);
        flags += "<a class=\"tag\" title=\"" + escape(hint) + "\" href=\"" + href("/", {{"flag", name}}) +
                 "\">" + escape(flag) + "</a>";
    }
    for (auto& v : item.homepage)
        links += outside(v, v);
    out += metadata("Keywords", archs.empty() ? (partial ? "Unknown" : "Unkeyworded") : archs) +
           metadata("USE flags", flags) + metadata("Required USE", escape(item.required_use)) +
           metadata("License", escape(item.license)) +
           metadata("Slot / EAPI", (item.slot.empty() ? "Unknown" : escape(item.slot)) + string(" / ") +
                                       (item.eapi.empty() ? "Unknown" : escape(item.eapi))) +
           metadata("Homepage", links) + "</dl>";
    if (!item.expressions.empty()) {
        out += "<details class=\"deps\"><summary>Dependencies " + icon("down") + "</summary><dl>";
        for (auto& [key, expr] : item.expressions)
            out += metadata(escape(key), "<code>" + escape(expr) + "</code>");
        out += "</dl><div class=\"chips\">";
        for (const auto& dep : item.deps) {
            string name = dep;
            out += "<a class=\"tag\" href=\"" + href("/", {{"q", name}}) + "\">" + escape(name) + "</a>";
        }
        out += "</div></details>";
    }
    out += "<div class=\"actions\"><a href=\"" + path + "\">" + icon("code") + "View ebuild</a><a href=\"" +
           path + "?download=1\">" + icon("download") + "Download</a></div>";
    return out + "</div></details>";
}

Reply details_page(const Plan& p, const Data& data, const Registry& registry) {
    const auto& rows = data.items;
    if (rows.empty())
        throw ClientError(404, "Version page not found.");
    const auto& item = rows.at(0);
    string atom = item.atom;
    string s = string("<div class=\"wrap detail\"") + (data.found <= 2 ? " data-auto-expand" : "") +
               "><a href=\"/\">Packages</a> / <a href=\"" + category_url(item.category) + "\">" +
               escape(item.category) + "</a>" + "<h1>" + escape(item.name) + "</h1><p>" +
               escape(item.description) + "</p><div class=\"line\"><h2>Ebuilds <span class=\"counter\">" +
               count(data.found) + "</span></h2><a href=\"" + href("/", {{"dep", atom}}) + "\"" + new_tab +
               ">Reverse dependencies " + icon("arrow") + "</a></div>";
    for (auto& row : rows)
        s += version(row, registry, p.now);
    s += "<a href=\"" + href("/glsa", {{"q", atom}}) + "\"" + new_tab + ">Search security advisories " +
         icon("arrow") + "</a>";
    const string description =
        atom + " for Gentoo. " +
        (item.description.empty() ? "Compare ebuild versions, overlays, keywords and USE flags."
                                  : item.description);
    s += pager(p, data.found) + "</div>";
    if (p.live)
        return {200, json_live(std::move(s), atom + " · Portage Index", index_time(p.indexed_at)),
                "application/json"};
    return {200, layout("/", atom, "<div id=\"results\">" + s +
                                       R"(</div><span class="sr" id="status" role="status"></span>)",
                        p.indexed_at, page_metadata(p, package_url(item), description))};
}

Reply source(const Plan& p, const Package& d) {
    string filename = d.name + "-" + d.version + ".ebuild";
    if (filename.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.+_-") !=
        string::npos)
        throw ClientError(400, "Invalid ebuild filename.");
    if (param(p.args, "download") == "1")
        return {200, d.source.value(), "text/plain; charset=utf-8", filename};
    return {200, layout("/", filename,
                        "<div class=\"wrap detail\"><a href=\"" + package_url(d) + "\">" + escape(d.atom) +
                            "</a><div class=\"line\"><h2>" + escape(filename) + "</h2><a href=\"" +
                            href(p.path, {{"download", "1"}}) + "\">" + icon("download") +
                            "Download</a></div><pre class=\"panel\"><code>" + escape(d.source.value()) +
                            "</code></pre></div>",
                        p.indexed_at)};
}
Reply about(const Plan& p) {
    string body = R"(<article class="wrap about">
        <h1>About Portage Index</h1>
        <p>Portage Index is an unofficial search engine for Gentoo packages. It brings together
        ebuilds from the Gentoo tree, selected overlays in the )" +
                  outside(layman_url, "Layman registry") +
                  R"( and any custom overlays configured by the operator.</p>
        <h2>When did a package first appear?</h2>
        <p><a href="/">Packages</a> groups versions by <code>category/name</code> and shows the most
        recent arrivals first. The date comes from the earliest known ebuild in any indexed overlay,
        including versions that have since been removed. Filtering by overlay keeps that date.</p>
        <p><a href="/?sort=updated">Last updated</a> uses the latest addition or edit of any current
        ebuild across indexed overlays. Git and Mercurial supply commit dates. CVS and rsync use
        file modification times as an estimate. Dates are in UTC.
        Incomplete history can leave a date unknown.</p>
        <h2>What does the index cover?</h2>
        <p>Open <a href="/overlays">Overlays</a> to see which repositories contributed packages.
        Expand an overlay for its sources, feed checks and any sync or parsing errors. The <a href="/issues">Issues</a> page
        lists sync failures, skipped files and packages with partial metadata.</p>
        <p>The footer shows when the active Typesense index finished importing and when the current
        web process started. A failed refresh leaves the last successful index in place.</p>
    </article>)";
    return {200, layout("/about", "About", body, p.indexed_at, page_metadata(p, "/about"))};
}
} // namespace

Reply render(const Plan& p, const Data& data, const Registry& registry) {
    if (p.api)
        return {200, api_json(p, data), "application/json"};
    if (p.path == "/about")
        return about(p);
    if (p.path == "/search.js")
        return {200, search_js, "text/javascript; charset=utf-8"};
    if (p.path == "/color.woff2")
        return {200, string(reinterpret_cast<const char*>(color_icons), sizeof(color_icons)), "font/woff2"};
    if (p.path == "/icons.woff2")
        return {200, string(reinterpret_cast<const char*>(package_icons), sizeof(package_icons)),
                "font/woff2"};
    if (p.path == "/style.css")
        return {200, style, "text/css; charset=utf-8"};
    if (p.path == "/blocks.svg")
        return {200, blocks, "image/svg+xml"};
    if (p.path == "/favicon.svg")
        return {200, logo, "image/svg+xml"};
    if (p.source)
        return source(p, data.items.at(0));
    if (p.detail)
        return details_page(p, data, registry);
    if (p.path == "/issues")
        return issues(p, registry);
    if (p.path.starts_with("/news/"))
        return news_article(p, registry);
    if (p.path == "/news" || p.path == "/glsa")
        return feed(p, registry);
    if (!p.directory.empty())
        return directory(p, data, registry);
    return listing(p, data, registry);
}

Reply error_page(int status, const string& msg, bool api, int64_t indexed_at) {
    if (api)
        return {status, json_error(msg), "application/json"};
    return {status, layout("", msg,
                           "<div class=\"wrap empty\"><h1>" + escape(msg) +
                               "</h1><a href=\"/\">Back to package search</a></div>",
                           indexed_at)};
}
} // namespace gpo
