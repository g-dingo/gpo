#include "app.hpp"
#include "codec.hpp"
#include <boost/url.hpp>
#include <set>

namespace gpo {
namespace {
const Params descriptions{
    {"/", "Find Gentoo packages across Portage and community overlays. Compare ebuild versions, architecture "
          "keywords, USE flags and dependencies."},
    {"/browse", "Browse Gentoo package categories and find ebuilds in the main tree and community overlays."},
    {"/overlays", "Explore Gentoo overlays, repository links, synchronization status and news feeds."},
    {"/use", "Look up Gentoo USE flags, read their descriptions and find packages that support them."},
    {"/news", "Read news and migration instructions from Gentoo and community overlay maintainers."},
    {"/glsa", "Browse Gentoo Linux Security Advisories and check affected and unaffected package versions."},
    {"/about", "Learn how Portage Index collects Gentoo repositories and calculates package dates."},
};
struct ExportRow {
    string atom;
};
} // namespace

// Use the configured deployment origin. Host and forwarded headers are
// request input and must never influence cached or canonical URLs.
string public_origin(const string& raw) {
    auto u = boost::urls::parse_uri(raw);
    if (!u || (u->scheme() != "http" && u->scheme() != "https") || u->host().empty() || u->has_userinfo() ||
        u->has_query() || u->has_fragment() || (u->has_port() && !u->port_number()) ||
        (!u->encoded_path().empty() && u->encoded_path() != "/") || raw.size() > 300 ||
        raw.find_first_of("&<>\"'\\") != string::npos)
        throw std::runtime_error("GPO_PUBLIC_URL must be an HTTP(S) origin without a path");
    return raw.ends_with('/') ? raw.substr(0, raw.size() - 1) : raw;
}

string page_metadata(const Plan& p, const string& path, const string& description) {
    const string text = description.empty() ? param(descriptions, path) : description;
    const bool index = !p.has_query && !text.empty();
    string head =
        "<meta name=\"robots\" content=\"" + string(index ? "index, follow" : "noindex, follow") + "\">";
    if (text.empty())
        return head;
    head += "<meta name=\"description\" content=\"" + escape(text) + "\">";
    if (index)
        head += "<link rel=\"canonical\" href=\"" + escape(p.origin + path) + "\">";
    return head;
}

Names sitemap_pages(const string& origin, string_view exported) {
    std::set<string> paths;
    for (const auto& [path, _] : descriptions)
        paths.insert(path);
    while (!exported.empty()) {
        const auto end = exported.find('\n');
        auto line = exported.substr(0, end);
        exported.remove_prefix(end == string_view::npos ? exported.size() : end + 1);
        if (line.empty())
            continue;
        const auto atom = read_json<ExportRow>(line).atom;
        if (!valid_atom(atom))
            throw std::runtime_error("Invalid package in Typesense export");
        const auto slash = atom.find('/');
        const auto category = atom.substr(0, slash);
        if (auto path = category_path(category); !path.empty())
            paths.insert(std::move(path));
        paths.insert("/" + encode(category) + "/" + encode(atom.substr(slash + 1)));
    }

    // Both sitemap limits apply independently. Count bytes after escaping.
    constexpr size_t max_urls = 50000, max_bytes = 50 * 1024 * 1024;
    constexpr auto xml = R"(<?xml version="1.0" encoding="UTF-8"?>)";
    constexpr auto ns = R"( xmlns="http://www.sitemaps.org/schemas/sitemap/0.9">)";
    const auto start = string(xml) + "<urlset" + ns + "\n";
    constexpr string_view finish = "</urlset>\n";
    Names pages;
    string page = start;
    size_t count = 0;
    for (const auto& path : paths) {
        auto entry = "<url><loc>" + escape(origin + path) + "</loc></url>\n";
        if (count == max_urls || page.size() + entry.size() + finish.size() > max_bytes) {
            page += finish;
            pages.push_back(std::move(page));
            page = start;
            count = 0;
        }
        page += entry;
        ++count;
    }
    page += finish;
    pages.push_back(std::move(page));
    if (pages.size() > 1) {
        string index = string(xml) + "<sitemapindex" + ns + "\n";
        for (size_t i = 1; i <= pages.size(); ++i)
            index += "<sitemap><loc>" + escape(origin) + "/sitemap-" + std::to_string(i) +
                     ".xml</loc></sitemap>\n";
        pages.insert(pages.begin(), index + "</sitemapindex>\n");
    }
    return pages;
}
} // namespace gpo
