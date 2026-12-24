#include <gpo/trace.hpp>
#include <boost/stacktrace/stacktrace.hpp>
#include <cstdio>
#include <exception>

namespace gpo {
void log_exception(std::source_location where) noexcept {
    // stderr also works during logger setup and teardown. Keep diagnostic
    // frames separate from access logs and public sync error excerpts.
    const auto exception = std::current_exception();
    const char* message = "non-standard exception";
    if (exception) {
        try {
            std::rethrow_exception(exception);
        } catch (const std::exception& error) {
            message = error.what();
        } catch (...) {
        }
    }
    try {
        auto trace = boost::stacktrace::stacktrace::from_current_exception();
        const bool fallback = trace.empty();
        if (fallback)
            trace = boost::stacktrace::stacktrace(1, 48);
        std::fprintf(stderr, "Exception handled in %s:%u (%s stacktrace): %s\n%s\n", where.function_name(),
                     where.line(), fallback ? "catch-site" : "throw-site", message,
                     boost::stacktrace::to_string(trace).c_str());
    } catch (...) {
        std::fprintf(stderr, "Exception stacktrace unavailable: %s\n", message);
    }
}
} // namespace gpo
