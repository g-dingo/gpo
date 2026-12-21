#include "app.hpp"
#include "codec.hpp"

namespace gpo {
namespace {
struct Collection {
    int num_documents = -1;
};
struct Hit {
    Package document;
};
struct Group {
    int found = 0;
    std::vector<Hit> hits;
};
struct Stats {
    int total_values = -1;
};
struct Facet {
    string field_name;
    std::vector<Count> counts;
    Stats stats;
};
struct SearchResponse {
    int found = -1, search_time_ms = 0, out_of = 0;
    std::vector<Hit> hits;
    std::vector<Group> grouped_hits;
    std::vector<Facet> facet_counts;
};

// Keep search responses compact. Details and ebuild source have separate routes.
struct Summary {
    string_view id, name, atom, category, repo, description, version, date_source;
    int64_t added, updated, first_seen, last_updated;
    Names keywords;
    std::optional<bool> live, masked;
    bool partial, keyword_conflict;
    int ebuilds;
};
struct SearchPage {
    int found, page, per_page, took_ms, total_ebuilds;
    std::vector<Summary> items;
    Facets facets;
};
} // namespace

bool valid_utf8(string_view text) {
    return glz::validate_utf8(text.data(), text.size());
}

int collection_size(string_view body) {
    auto n = read_json<Collection>(body).num_documents;
    if (n < 0)
        throw std::runtime_error("Missing Typesense document count");
    return n;
}

Data normalize(const Plan& p, string_view body) {
    Data data;
    if (p.path == "/healthz") {
        data.found = collection_size(body);
        return data;
    }
    if (p.source) {
        data.items.push_back(read_json<Package>(body));
        if (!data.items.front().source)
            throw std::runtime_error("Missing ebuild source");
        return data;
    }
    auto raw = read_json<SearchResponse>(body);
    if (raw.found < 0)
        throw std::runtime_error("Missing Typesense search result count");
    data.found = raw.found;
    data.total_ebuilds = raw.out_of;
    data.took_ms = raw.search_time_ms;
    data.page = p.page;
    data.per_page = p.limit;
    if (p.detail && !data.found)
        throw ClientError(404, "Package not found.");
    if (p.directory.empty()) {
        if (p.grouped) {
            for (auto& group : raw.grouped_hits) {
                auto& item = group.hits.at(0).document;
                item.ebuilds = group.found;
                data.items.push_back(std::move(item));
            }
        } else {
            for (auto& hit : raw.hits) {
                hit.document.source.reset();
                data.items.push_back(std::move(hit.document));
            }
        }
    }
    for (auto& facet : raw.facet_counts) {
        // Grouped found can be an estimate. Exhaustive atom facets give the
        // exact distinct package count, including groups beyond this page.
        if (facet.field_name == "atom") {
            if (p.grouped && facet.stats.total_values >= 0)
                data.found = facet.stats.total_values;
        } else
            data.facets[facet.field_name] = std::move(facet.counts);
    }
    return data;
}

string api_json(const Plan& p, const Data& data) {
    if (p.path == "/healthz")
        return write_json(Health{true, data.found});
    if (p.detail)
        return write_json(data);
    SearchPage page{data.found, data.page, data.per_page, data.took_ms, data.total_ebuilds, {}, data.facets};
    for (auto& item : data.items) {
        page.items.push_back({item.id, item.name, item.atom, item.category, item.repo, item.description,
                              item.version, item.date_source, item.added, item.updated, item.first_seen,
                              item.last_updated, item.keywords, item.live, item.masked, item.partial,
                              item.keyword_conflict, item.ebuilds.value_or(1)});
    }
    return write_json(page);
}

string json_error(const string& msg) {
    return write_json(Error{msg});
}
string json_live(string html, string title, string index_time) {
    return write_json(Live{std::move(html), std::move(title), std::move(index_time)});
}
} // namespace gpo
