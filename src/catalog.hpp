#pragma once
#include <map>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace gpo {
using std::string;
using std::string_view;
using Params = std::map<string, string>;
using Names = std::vector<string>;

struct Check {
    bool ok = false;
    string error;
    bool skipped = false;
};
struct Source {
    string type, url, module;
    std::optional<Check> check;
};
struct Feed {
    string url, error;
    std::optional<bool> ok;
    std::optional<Check> check() const {
        if (!ok.has_value())
            return std::nullopt;
        return Check{*ok, error};
    }
};
struct Owner {
    string name, email;
};
struct OverlayOwner {
    string name, email, nickname;
    Names emails, nicknames;
};
struct Overlay {
    string description, homepage;
    bool official = false, custom = false;
    std::vector<Source> sources;
    string repository, transport, source_url, source_module;
    std::vector<Feed> feeds;
    std::vector<OverlayOwner> owners;
    string definition;
    int64_t last_change = 0;
    bool archived = false;
    bool derived_https = false;
};
struct News {
    string id, date, title, body, repo = "gentoo", lang = "en";
    Names authors, conditions;
    Params translations;
};
struct VersionRange {
    string range, version, slot;
};
struct Affected {
    string name, arch;
    std::vector<VersionRange> vulnerable, unaffected;
};
struct Advisory {
    string id, date, title, summary;
    Names packages;
    std::vector<Affected> affected;
};
struct Issue {
    string repo, kind, subject, atom, message, action, log, cause;
    string source = "internal", severity;
    int64_t checked = 0;
};
struct Report {
    string qa_pending;
    std::vector<Issue> issues;
    int indexed = 0, partial = 0, skipped = 0, dated = 0;
    Names empty_repos;
    std::map<string, Names> filters;
    std::map<string, Params> descriptions;
};
struct Registry {
    std::map<string, Overlay> repos;
    Names selected, failed, missing_history;
    Params flags, sync_errors, history_errors;
    bool history = true;
    std::vector<News> news;
    string news_warning;
    std::vector<Advisory> glsa;
    string glsa_warning;
    std::optional<Report> report;
};
} // namespace gpo
