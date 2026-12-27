#pragma once
#include <expected>
#include "catalog.hpp"
#include <cstdint>
#include <stdexcept>

namespace gpo {
bool valid_utf8(string_view);

struct Package {
    string id, atom, category, name, repo, description, version;
    string slot, eapi, required_use, license, date_source = "git";
    bool partial = false, keyword_conflict = false;
    std::optional<bool> masked, live;
    int alpha = 0, rank = 0;
    int64_t added = 0, updated = 0, first_seen = 0, last_updated = 0;
    Names keywords, iuse, deps, arch, flags, homepage;
    Params expressions, flag_help, longdescriptions;
    std::vector<Owner> maintainers;
    std::optional<int> ebuilds;
    std::optional<string> source;
};
struct Count {
    string value;
    int count = 0;
};
using Facets = std::map<string, std::vector<Count>>;
struct Data {
    int found = 0, page = 1, per_page = 20, took_ms = 0, total_ebuilds = 0;
    std::vector<Package> items;
    Facets facets;
    std::map<string, Names> providers;
};
struct Field {
    string name, type;
    bool facet = false;
    std::optional<Names> symbols_to_index, token_separators;
};
struct Schema {
    string name;
    std::vector<Field> fields;
    Names symbols_to_index{"+", "_", "~"}, token_separators{"/", "-"};
    string default_sorting_field = "added";
};
struct Alias {
    string collection_name;
};
struct Health {
    bool ok;
    int ebuilds;
};
struct Error {
    string error;
};
struct Live {
    string html, title, index_time;
};

struct ClientError : std::runtime_error {
    int status;
    ClientError(int n, const string& s) : std::runtime_error(s), status(n) {}
};
struct Reply {
    int status;
    string body;
    string mime = "text/html; charset=utf-8";
    string download{}, location{};
};
// Public GET forms may submit multiple values for the same facet.
using Query = std::multimap<string, string>;
struct Plan {
    string path;
    string origin, category_path;
    bool has_query = false;
    Query args;
    string target; // Empty for local assets.
    string category_choices, repo_choices;
    Params provider_params;
    bool empty_filter = false;
    string directory;
    int page = 1, limit = 20;
    int64_t now = 0, indexed_at = 0;
    bool asset = false;
    bool live = false, api = false, grouped = false, detail = false, source = false;
};
string param(const auto& params, const string& key, const string& fallback = "") {
    auto it = params.find(key);
    return it == params.end() ? fallback : it->second;
}
extern const Params issue_sources, issue_causes, issue_outcomes;
string architecture(const string& keyword);
bool selected(const Query&, const string& key, const string& value);
bool matches(const Query&, const string& key, const string& value);
string encode(string_view);
string package_sort(const Query& args);
bool pkgcheck_result(string_view);
bool valid_atom(const string&);
string category_path(const string&);
string public_origin(const string&);
string page_metadata(const Plan&, const string& path, const string& description = {});
Names sitemap_pages(const string& origin, string_view exported);
string access_target(string_view);
string url(const string& path, const Query&);
string escape(string_view);
std::expected<Plan, ClientError> parse_request(string_view target, const string& collection);
Data normalize(const Plan&, string_view raw);
string api_json(const Plan&, const Data&);
string json_error(const string&);
string json_live(string, string, string);
int collection_size(string_view);
Schema schema(const string& name);
size_t check_import(const string& body, size_t expected);
Reply render(const Plan&, const Data& data, const Registry& registry);
Reply error_page(int status, const string& message, bool api, int64_t indexed_at = 0);
} // namespace gpo
