#include "app.hpp"
#include "codec.hpp"
#include <sstream>

namespace gpo {
Schema schema(const string& name) {
    // All other fields, including source code, remain stored but unindexed.
    Schema result{name, {}};
    auto add = [&](string key, string type, bool facet = false) {
        result.fields.push_back({std::move(key), std::move(type), facet});
    };
    add("atom", "string", true);
    add("name", "string");
    result.fields.push_back({"version", "string", true, Names{".", "_", "-"}, Names{"/"}});
    add("alpha", "int32");
    add("description", "string");
    add("category", "string", true);
    add("repo", "string", true);
    // The global tokenizer splits package names at hyphens. In KEYWORDS
    // the leading minus and the hyphen in amd64-linux are significant.
    result.fields.push_back({"arch", "string[]", true, Names{"+", "_", "~", "-"}, Names{"/"}});
    add("flags", "string[]", true);
    add("deps", "string[]", true);
    add("rank", "int32");
    add("added", "int64");
    add("first_seen", "int64");
    add("last_updated", "int64");
    return result;
}

struct ImportResult {
    bool success = false;
    string error = "unknown error";
};

size_t check_import(const string& body, size_t expected) {
    std::istringstream rows(body);
    string line;
    size_t count = 0;
    while (std::getline(rows, line)) {
        if (line.empty())
            continue;
        auto status = read_json<ImportResult>(line);
        if (!status.success)
            throw std::runtime_error("Typesense rejected a document: " + status.error);
        ++count;
    }
    if (count != expected)
        throw std::runtime_error("Incomplete Typesense import response");
    return count;
}
} // namespace gpo
