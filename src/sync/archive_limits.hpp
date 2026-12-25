#pragma once
#include <algorithm>
#include <charconv>
#include <cstdint>
#include <string_view>

namespace gpo::syncer {
struct RateLimit {
    unsigned status = 0;
    int64_t retry_after = 0, reset = 0;
    bool exhausted = false;

    static int64_t number(std::string_view value, int64_t fallback = 0) {
        if (value.empty())
            return fallback;
        int64_t n = 0;
        auto end = value.data() + value.size();
        auto parsed = std::from_chars(value.data(), end, n);
        return parsed.ec == std::errc{} && parsed.ptr == end && n >= 0 ? n : fallback;
    }

    void read(unsigned code, const auto& headers) {
        status = code;
        retry_after = number(headers["Retry-After"]);
        reset = std::max(number(headers["RateLimit-Reset"]), number(headers["X-RateLimit-Reset"]));
        exhausted = number(headers["RateLimit-Remaining"], -1) == 0 ||
                    number(headers["X-RateLimit-Remaining"], -1) == 0;
    }
};

// Stored per API origin in archives.json. An exhausted window also represents
// a server cooldown, so older cache files retain their meaning.
struct Budget {
    int64_t reset = 0;
    int requests = 0;
    static constexpr int hourly_limit = 40;

    bool reserve(int64_t now) {
        if (reset <= now)
            *this = {now + 3600, 0};
        if (requests >= hourly_limit)
            return false;
        ++requests;
        return true;
    }

    bool pause(const RateLimit& limit, int64_t now) {
        if (limit.status != 429 && limit.status != 403 && !limit.exhausted)
            return false;
        // Bound untrusted headers, and never shorten the existing local window.
        constexpr int64_t week = 7 * 86400;
        auto until = std::max(now + std::min(limit.retry_after, week), std::min(limit.reset, now + week));
        reset = std::max(reset, until > now ? until : now + 3600);
        requests = hourly_limit;
        return true;
    }
};
} // namespace gpo::syncer
