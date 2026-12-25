#include "app.hpp"
#include "codec.hpp"
#include "sync/archive_limits.hpp"
#include <algorithm>
#include <iostream>

using namespace gpo;
namespace {
int checks = 0;
struct Precise {
    int64_t n;
};
void check(bool ok, const string& reason) {
    ++checks;
    if (!ok)
        throw std::runtime_error(reason);
}
template <class F> void rejected(F fn, const string& reason) {
    try {
        fn();
    } catch (const std::exception&) {
        check(true, reason);
        return;
    }
    check(false, reason);
}

void archive_limits() {
    using syncer::Budget;
    using syncer::RateLimit;
    struct Headers {
        Params values;
        string operator[](const string& key) const { return param(values, key); }
    };
    RateLimit limit;
    Budget gitlab, github;
    check(gitlab.reserve(100), "first archive request");
    limit.read(429, Headers{{{"Retry-After", "7200"}, {"RateLimit-Reset", "8000"}}});
    check(gitlab.pause(limit, 105) && gitlab.reset == 8000, "respect later GitLab reset");
    auto saved = read_json<Budget>(write_json(gitlab));
    check(!saved.reserve(7999) && saved.reserve(8000), "persist and expire archive cooldown");
    check(github.reserve(106), "other hosts still eligible");
    limit.read(200, Headers{{{"RateLimit-Remaining", "0"}, {"RateLimit-Reset", "18000"}}});
    check(saved.pause(limit, 8001) && !saved.reserve(17999), "stop before another HTTP 429");
    limit.read(200, Headers{});
    check(!github.pause(limit, 110), "missing headers do not imply exhausted quota");
    limit.read(429, Headers{{{"Retry-After", "invalid"}}});
    check(github.pause(limit, 150) && github.reset == 3750, "fallback cooldown without retry hint");
    limit.read(429, Headers{{{"Retry-After", "8000"}}});
    check(github.pause(limit, 150) && github.reset == 8150, "relative retry delay");
    auto old = read_json<Budget>(R"({"reset":9999,"requests":39})");
    check(old.reserve(10) && !old.reserve(11), "existing 40 request window survives upgrade");
}

void logging() {
    check(access_target("/?token=hidden&q=cmake&repo=guru&secret=abc") == "/?q=cmake&repo=guru",
          "only public query parameters in log");
    check(access_target("/news?repo=example\nforged").find('\n') == string::npos, "one line per request");
    check(access_target("https://user:password@host/") == "[invalid target]", "absolute URLs excluded");
    check(access_target("/" + string(5000, 'a')).size() < 1100, "bounded access log target");
}
Plan plan(string_view target, const string& collection) {
    return parse_request(target, collection).value();
}
void routes() {
    auto p = plan("/?q=c%2B%2B+tools&flag=gtk%2B&repo=guru&arch=arm64&page=2", "demo");
    check(p.grouped && p.page == 2, "grouped pagination");
    check(param(p.args, "q") == "c++ tools", "form decoding");
    check(p.target.starts_with("/collections/demo/documents/search?"), "fixed upstream collection");
    check(p.target.find("flags%3A%3D%60gtk%2B%60") != string::npos, "quoted facet");
    check(p.target.find("%26%26") != string::npos, "conjunctive filters");
    check(plan("/api/package?atom=dev-cpp%2Ffoo%2B%2B", "demo").detail, "package with plus signs");
    check(param(plan("/dev-cpp/foo++", "demo").args, "atom") == "dev-cpp/foo++", "raw path signs");
    auto legacy = plan("/newest?repo=guru", "demo");
    check(legacy.target.empty() && param(legacy.args, "repo") == "guru" &&
              param(legacy.args, "sort") == "updated",
          "legacy link redirects with its filters");
    for (auto route : {"/", "/?q=cmake&sort=first_seen", "/?sort=first_seen"}) {
        auto search = plan(route, "demo");
        check(search.target.contains("sort_by=_eval%28first_seen%3A%3C%3D") &&
                  search.target.contains("first_seen%3Adesc"),
              "package age independent of query");
    }
    check(plan("/?q=x&sort=relevance", "demo").target.contains("_text_match%3Adesc"), "explicit relevance");
    check(plan("/?q=cmake", "demo").target.contains("_eval%28name%3A%3D%60cmake%60"), "exact name first");
    auto cpv = plan("/?q=media-libs/gst-plugins-base-1.28.10::gentoo", "demo");
    check(cpv.provider_params.at("filter_by") ==
              "atom:=`media-libs/gst-plugins-base` && version:=`1.28.10` && repo:=`gentoo`", "qualified ebuild");
    check(plan("/about", "demo").target.empty(), "About is local");
    auto latest = plan("/?sort=updated&repo=guru", "demo");
    check(latest.grouped && latest.target.contains("sort_by=_eval%28last_updated%3A%3C%3D") &&
              latest.target.contains("last_updated%3Adesc"),
          "future dates sorted last");
    check(latest.target.find("repo%3A%3D%60guru%60") != string::npos, "update sort preserves filters");
    check(plan("/issues", "demo").target.empty(), "local diagnostics page");
    check(plan("/issues?cause=generation&outcome=partial", "demo").target.empty(), "generation issue filter");
    rejected([] { plan("/issues?kind=madeup", "demo"); }, "unknown issue filter");
    check(plan("/use", "demo").directory == "flags", "USE directory");
    check(plan("/?filter_by=other", "demo").target.find("other") == string::npos, "no passthrough");
    for (auto bad :
         {"/?flag=x%60%20%7C%7C%20repo%3Afoo", "/?page=2x", "/?page=0", "/?q=%00", "/?q=%ff", "/?q=%xx",
          "/api/package?atom=x/y/z", "/ebuild/../../etc/passwd", "/?sort=invalid", "/?repo=foo%2Fbar"})
        rejected([&] { plan(bad, "demo"); }, bad);
}
void seo() {
    const string origin = "https://packages.example.org";
    check(public_origin(origin + "/") == origin, "normalize trailing slash");
    check(public_origin("http://[::1]:8080") == "http://[::1]:8080", "local IPv6 origin");
    for (auto bad : {"", "file:///tmp", "https://user@example.org", "https://x:70000", "https://x/a",
                     "https://x?a", "https://x#b", "https://x\n"})
        rejected([&] { public_origin(bad); }, "invalid public URL");
    check(plan("/?", "demo").has_query && !plan("/dev-cpp/foo++", "demo").has_query,
          "distinguish query strings from implicit filters");
    check(plan("/virtual", "demo").category_path == "/virtual", "virtual category URL");
    for (const string name : {"any", "acct-group", "pentoo", "about", "news", "style.css", "sitemap-1.xml"}) {
        const auto path = category_path(name);
        const auto category = plan(path, "demo");
        check(category.category_path == path && param(category.args, "category") == name && category.grouped,
              "category URL round trip " + name);
    }
    check(category_path("any") == "/any" && category_path("acct-group") == "/acct-group" &&
              category_path("news") == "/browse/category/news" && plan("/news", "demo").directory == "news",
          "category routes preserve site navigation");
    rejected([] { plan("/browse/category/any", "demo"); }, "no duplicate category URL");
    const auto categories = sitemap_pages(origin, "{\"atom\":\"any/foo\"}\n{\"atom\":\"news/foo\"}\n");
    check(categories.at(0).contains(origin + "/any</loc>") &&
              categories.at(0).contains(origin + "/browse/category/news</loc>"), "category sitemap links");
    string rows = "{\"atom\":\"dev-cpp/foo++\"}\n{\"atom\":\"dev-cpp/foo++\"}\n";
    auto pages = sitemap_pages(origin, rows);
    const auto& xml = pages.at(0);
    check(pages.size() == 1 && xml.contains("<urlset ") &&
              xml.contains("<loc>https://packages.example.org/dev-cpp/foo%2B%2B</loc>") &&
              xml.find("foo%2B%2B") == xml.rfind("foo%2B%2B") && !xml.contains("/issues"),
          "sitemap uses unique encoded canonical URLs");
    for (int i = 0; i < 50000; ++i)
        rows += "{\"atom\":\"dev-libs/pkg" + std::to_string(i) + "\"}\n";
    auto split = sitemap_pages(origin, rows);
    check(split.size() == 3 && split[0].contains("<sitemapindex ") &&
              split[0].contains(origin + "/sitemap-1.xml") && split[0].contains(origin + "/sitemap-2.xml") &&
              std::count(split[1].begin(), split[1].end(), '\n') == 50002 &&
              split[1].ends_with("</urlset>\n") && split[2].ends_with("</urlset>\n"),
          "split sitemap after 50,000 URLs");
    rejected([&] { sitemap_pages(origin, R"({"atom":"../bad"})"); }, "malformed export is not cached");
}

void filters() {
    auto p = plan("/?q=pihole&arch=amd64&arch=%7Earm64&arch=amd64&exclude_category=acct-user,+"
                  "acct-group&flag=gtk%2B&sort=name&page=2",
                  "demo");
    check(p.args.count("arch") == 2 && selected(p.args, "arch", "~arm64"), "distinct exact keywords");
    check(p.args.count("exclude_category") == 2, "multiple exclusions");
    check(p.target.contains("arch%3A%3D%60amd64%60%20%26%26%20arch%3A%3D%60~arm64%60"),
          "all keywords on one ebuild");
    check(p.target.contains("category%3A%21%3D%5B%60acct-user%60%2C%60acct-group%60%5D"),
          "exclude either category before grouping");
    auto html = render(p, {}, {}).body;
    check(html.contains("arch=amd64&amp;arch=~arm64&amp;exclude_category=acct-group&amp;flag=gtk%2B"
                        "&amp;q=pihole&amp;sort=name\" aria-label=\"Remove exclusion"),
          "removing one exclusion retains siblings and resets the page");
    check(html.contains("class=\"reset\" href=\"/?q=pihole&amp;sort=name\""),
          "reset keeps search and sorting");
    check(html.contains("name=\"cycle_arch\" value=\"arm64\" data-state=\"testing\"") &&
              html.contains("name=\"arch\" value=\"~arm64\""),
          "even an empty result keeps the selected keyword");
    auto arch = plan("/?exclude_arch=-amd64&arch=~amd64&arch=-x86&exclude_arch=~amd64", "demo");
    check(arch.args.count("exclude_arch") == 1 && selected(arch.args, "exclude_arch", "amd64") &&
              arch.args.count("arch") == 1 && selected(arch.args, "arch", "-x86"),
          "exclusion overrides and normalizes all states of that architecture");
    check(arch.target.contains("arch%3A%21%3D%5B%60amd64%60%2C%60~amd64%60%2C%60-amd64%60%5D") &&
              arch.target.contains("arch%3A%3D%60-x86%60"),
          "exclude all mentions while requiring a disabled keyword on another architecture");
    check(html.contains("name=\"exclude_category\" value=\"acct-group\""), "excluded choice is reversible");
    auto conflict = plan("/?flag=gtk&flag=spell&exclude_flag=gtk", "demo");
    check(!selected(conflict.args, "flag", "gtk") && selected(conflict.args, "flag", "spell") &&
              selected(conflict.args, "exclude_flag", "gtk"),
          "exclusion wins for the same value");
    auto alternatives = plan("/?sort=updated&category=dev-libs&repo=gentoo&arch=~amd64", "demo");
    check(alternatives.repo_choices.contains("dev-libs") && alternatives.repo_choices.contains("~amd64") &&
              !alternatives.repo_choices.contains("gentoo"),
          "overlay alternatives respect other filters");
    check(alternatives.category_choices.contains("gentoo") &&
              !alternatives.category_choices.contains("dev-libs"),
          "category alternatives respect other filters");
    check(plan("/api/search?category=dev-libs", "demo").category_choices.empty(),
          "API uses only the requested search");
    check(access_target("/?arch=amd64&arch=~arm64&exclude_flag=gtk&token=secret") ==
              "/?arch=amd64&arch=~arm64&exclude_flag=gtk",
          "log repeated public filters only");
    for (auto path :
         {"/?arch=~~amd64", "/?arch=%60", "/?exclude_arch=--amd64", "/?cycle_arch=~amd64",
          "/?exclude_flag=x,,y", "/?exclude_dep=dev-libs/foo%60", "/?exclude_repo=a&exclude_repo=b%7C%7C",
          "/?arch=amd64&arch=bad%2Fvalue", "/?exclude_category=acct-user,%60"})
        rejected([&] { plan(path, "demo"); }, path);
}

void imports() {
    check(check_import("{\"success\":true}\n{\"success\":true}", 2) == 2, "bulk success");
    rejected([] { check_import("{\"success\":false,\"error\":\"bad\"}", 1); }, "per-row failure in 200");
    rejected([] { check_import("{\"success\":true}", 2); }, "truncated bulk result");
    rejected([] { check_import("not json", 1); }, "non-JSON result");
    rejected([] { check_import(R"({"success":true} trailing)", 1); }, "trailing junk in import response");
    rejected([] { read_json<string>(string("\"") + char(0xff) + "\""); }, "invalid UTF-8 in JSON");

    auto big = read_json<Precise>(R"({"n":9007199254740993})");
    check(write_json(big) == R"({"n":9007199254740993})", "integer JSON precision");
    auto fields = write_json(schema("abc").fields);
    check(fields.contains("last_updated"), "package update date indexed");
    check(fields.contains("first_seen"), "package first appearance indexed");
    check(fields.find("added") != string::npos, "Git date indexed");
    check(fields.find("source") == string::npos, "source not searchable");
}
void diagnostics() {
    Registry grouped;
    auto& rows = grouped.report.emplace().issues;
    for (const string source : {"internal", "pkgcraft", "pkgcheck"})
        rows.push_back(Issue{"example", "invalid", "subject", "", "Message", "Skipped", "",
                             source == "pkgcheck" ? "qa-eapi" : "eapi", source});
    const auto groups = render(plan("/issues", "demo"), {}, grouped).body;
    for (const string origin : {"Internal", "pkgcraft", "pkgcheck"})
        check(groups.contains(origin + " causes"), "cause group " + origin);
    check(groups.contains("cause=qa-eapi&amp;source=pkgcheck") &&
              groups.contains("cause=eapi&amp;source=pkgcraft"), "source-specific cause links");
    const auto scoped = render(plan("/issues?source=pkgcraft&cause=eapi", "demo"), {}, grouped).body;
    check(scoped.contains("pkgcraft causes") && !scoped.contains("Internal causes"), "scoped cause counts");

    Registry report;
    report.repos["example"].homepage = "https://example.com/overlay";
    auto& issues = report.report.emplace();
    issues.indexed = 10;
    issues.partial = 2;
    issues.skipped = 1;
    for (int i = 0; i < 27; ++i)
        issues.issues.push_back(Issue{"example", "invalid", "item-" + std::to_string(i), "",
                                      "<script>test</script>", "Skipped", "fatal: <script>log</script>"});
    auto first = render(plan("/issues?repo=example&kind=invalid", "demo"), {}, report).body;
    check(first.find("<script>") == string::npos && first.find("&lt;script&gt;") != string::npos,
          "escaped issues");
    check(first.contains("href=\"/overlays?repo=example\""), "issue links to overlay");
    check(first.find("fatal: &lt;script&gt;log&lt;/script&gt;") != string::npos, "escaped error details");
    check(first.find("item-25") == string::npos && first.find("item-24") != string::npos, "issue page size");
    check(first.find("kind=invalid&amp;page=2&amp;repo=example") != string::npos,
          "issue links retain filters");
    auto narrowed =
        render(plan("/issues?outcome=skipped&exclude_cause=missing-cache&repo=example", "demo"), {}, report)
            .body;
    check(narrowed.contains("exclude_cause=missing-cache&amp;outcome=skipped&amp;page=2&amp;repo=example"),
          "outcome and excluded cause survive pagination");
    auto next = render(plan("/issues?page=2", "demo"), {}, report).body;
    check(next.find("item-26") != string::npos && next.find("item-24") == string::npos, "issue pagination");
    auto& example = report.repos["example"];
    example.archived = true;
    example.last_change = 1609459200; // 2021-01-01 UTC
    auto tags = plan("/overlays?maintenance=archived,unmaintained", "demo");
    tags.now = 1640995200;
    auto tagged = render(tags, {}, report).body;
    check(tagged.contains("maintenance archived") && tagged.contains("maintenance unmaintained"),
          "both tags at the anniversary");
    --tags.now;
    check(!render(tags, {}, report).body.contains("maintenance archived"), "both filters required");
    check(!render(plan("/issues?exclude_maintenance=archived", "demo"), {}, report).body.contains("item-0"),
          "exclude archived issues");
    report.repos["broken"].feeds.push_back({"https://example.org/feed", {}, true});
    report.repos["empty"].sources.push_back({"git", "https://user:password@example.org/repo", {}});
    report.selected = {"broken", "empty"};
    issues.empty_repos.push_back("empty");
    auto list = render(plan("/overlays?status=listed", "demo"), {}, report).body;
    check(list.contains("Failed to parse") && list.contains("Empty · no ebuilds") &&
              list.contains("Not selected"),
          "distinct listed reasons");
    check(list.contains("✅") && list.contains("https://example.org/feed"), "working feed link");
    check(list.contains("https://user:password@example.org/repo"), "preserve rejected source text");
    auto& linked = report.repos["linked"];
    linked.definition = "<repo><feed>https://example.org?q=@dev&amp;page=2#news</feed></repo>";
    linked.feeds.push_back({"https://example.org?q=@dev&page=2#news", {}, true});
    linked.sources.push_back({"git", "https://example.org/repo?ref=main#head", {}});
    auto page = render(plan("/overlays?repo=linked", "demo"), {}, report).body;
    check(page.contains(R"(href="https://example.org?q=@dev&amp;page=2#news")") &&
          page.contains("https://example.org?q=@dev&amp;amp;page=2#news</a>"), "preserve XML URL and link");
    linked.custom = true;
    linked.definition = R"({"url":"https://example.org/repo?ref=main#head"})";
    page = render(plan("/overlays?repo=linked", "demo"), {}, report).body;
    check(page.contains("https://example.org/repo?ref=main#head</a>"), "preserve JSON URL");
    linked.definition = R"({"url":"git+ssh://git@example.org/overlay.git"})";
    page = render(plan("/overlays?repo=linked", "demo"), {}, report).body;
    check(page.contains("git+ssh://git@example.org/overlay.git"), "preserve SSH user");
    linked.definition.clear();
    page = render(plan("/overlays?repo=linked", "demo"), {}, report).body;
    check(page.contains("https://example.org/repo?ref=main#head"), "preserve fallback URL");
}
void html() {
    Data categories;
    categories.facets["category"] = {{"dev-rust", 1}, {"games-racing", 1}, {"games-custom", 1},
                                     {"Slicer-CLI", 1}, {"unknown-overlay", 1}, {"any", 1}, {"news", 1}};
    const auto directory = render(plan("/browse", "demo"), categories, {}).body;
    check(directory.contains("href=\"/any\"") && directory.contains("href=\"/browse/category/news\"") &&
              !directory.contains("?category=any"), "directory uses canonical category links");
    for (const string glyph : {"rust", "flag-checkered", "gamepad", "medkit", "box"})
        check(directory.contains("tile nf-" + glyph + "\""), "category icon " + glyph);

    check(escape("\"<&'>") == "&quot;&lt;&amp;&#39;&gt;", "HTML encoding");
    auto p = plan("/?q=%3Cimg%3E", "demo");
    auto raw = string(R"({"found":99,"search_time_ms":4,"grouped_hits":[
      {"found":2,"hits":[{"document":{"atom":"app-test/foo","category":"app-test",
       "repo":"guru","description":"<script>alert(1)</script>","version":"1","name":"foo"}}]}],
      "facet_counts":[{"field_name":"atom","stats":{"total_values":1},"counts":[]}]})");
    auto data = normalize(p, raw);
    check(data.found == 1 && data.items.at(0).ebuilds == 2, "exact grouped count");
    auto unsafe = read_json<Registry>(R"json({"repos":{"guru":{"repository":"javascript:alert(1)"}}})json");
    auto s = render(p, data, unsafe).body;
    check(s.find("javascript:") == string::npos, "unsafe repository URL excluded");
    check(s.find("<script>") == string::npos && s.find("&lt;script&gt;") != string::npos, "escaped metadata");
    check(s.find("&lt;img&gt;") != string::npos, "escaped query");
    check(s.find("method=\"get\"") != string::npos, "native search form");
    data.providers["app-test/foo"] = {"gentoo", "guru", "extra", "more"};
    auto many = render(p, data, unsafe).body;
    check(many.contains("title=\"extra, more\"") && many.contains(">+2<"), "additional overlay tooltip");
    auto about = plan("/about", "demo");
    about.indexed_at = 1630000000;
    auto info = render(about, {}, {}).body;
    check(info.contains("26 Aug 2021, 17:46:40 UTC") && info.contains("2021-08-26T17:46:40Z"),
          "UTC publication time");
    check(render(plan("/about", "demo"), {}, {}).body.contains("Unavailable"), "missing publication date");
    auto page = plan("/?sort=updated&page=11&repo=guru", "demo");
    data.found = 600;
    data.items[0].last_updated = page.now + 3600;
    auto paged = render(page, data, {}).body;
    check(paged.contains(R"(<span aria-current="page">11</span>)") && !paged.contains(">11</a>"),
          "current page is marked without a link");
    for (int i : {1, 6, 7, 8, 9, 10, 12, 13, 14, 15, 16, 30})
        check(paged.contains(">" + std::to_string(i) + "</a>"),
              "pager endpoint or neighbour " + std::to_string(i));
    check(paged.contains("Previous") && paged.contains("Next") && paged.contains("page=16&amp;repo=guru"),
          "pager navigation and filters");
    check(paged.contains("timestamp in the future") && paged.contains("Last updated"), "future date notice");
    Registry unavailable;
    unavailable.failed.push_back("offline");
    unavailable.repos["offline"].sources.push_back({"git", "git://example.org/a.git", {}});
    unavailable.report.emplace().issues.push_back(
        {"offline", "unavailable", "Sync", {}, "Could not sync", "Skipped", "HTTP 404 <missing>"});
    auto why = render(plan("/overlays", "demo"), {}, unavailable).body;
    check(why.contains("Listed only") && why.contains("HTTP 404 &lt;missing&gt;"), "inline reason");
    check(why.contains("href=\"git://example.org/a.git\"") && render(plan("/issues", "demo"), {}, unavailable).body.contains("href=\"/overlays?repo=offline\""),
          "clone URL fallback");
    auto& previous = unavailable.repos["offline"];
    previous.source_url = previous.sources.front().url;
    previous.transport = "git";
    Data cached;
    cached.facets["repo"].push_back({"offline", 1});
    auto stale = render(plan("/overlays?status=indexed", "demo"), cached, unavailable).body;
    check(stale.contains("← previous checkout") && !stale.contains("synced via this"),
          "stale checkout is labelled");
    check(s.find("/app-test/foo") != string::npos, "direct package links");
}
} // namespace
int main() {
    try {
        archive_limits();
        logging();
        routes();
        seo();
        filters();
        imports();
        html();
        diagnostics();
    } catch (const std::exception& e) {
        std::cerr << "FAILED: " << e.what() << '\n';
        return 1;
    }
    std::cout << checks << " checks passed\n";
}
