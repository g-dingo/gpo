#pragma once
#include "catalog.hpp"
#include <corral/asio.h>
#include <corral/corral.h>
#include <boost/asio/ssl/context.hpp>
#include <chrono>
#include <expected>
#include <filesystem>
#include <functional>
#include <set>

namespace gpo::syncer {
namespace fs = std::filesystem;
namespace asio = boost::asio;
using corral::Task;
using std::runtime_error;

using Clock = std::chrono::steady_clock;
inline auto elapsed_ms(Clock::time_point start) {
    return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start).count();
}
inline string log_url(const Source& source) {
    auto url = source.url.substr(0, source.url.find_first_of("?#"));
    if (url.contains('@') || url.find_first_of("\r\n") != string::npos)
        return "[redacted]";
    return url;
}

struct Settings {
    fs::path state = "state", custom;
    string xml;
    bool rsync = false, keep = false, all = false, history = true, list = false;
    int jobs = 4, timeout = 900, connect = 45, stall = 240, feed_timeout = 15, check_timeout = 15;
    std::set<string> names;
};
template <class T> using Result = std::expected<T, string>;
using Status = Result<void>;
struct Client {
    asio::io_context& io;
    const Settings& cfg;
    asio::ssl::context ssl{asio::ssl::context::tls_client};
    explicit Client(asio::io_context& loop, const Settings& settings);
    Task<void> download(string url, fs::path file, uint64_t limit, bool feed = false);
    // Each callback consumes a view into a pipe buffer before the next read.
    Task<Status> run(fs::path cwd, Names args, std::function<void(string_view)> receive = {},
                     int timeout = 0);
};

template <class... T> Names args(T&&... words) {
    return Names{std::forward<T>(words)...};
}
string read_file(const fs::path& path);
void publish(const fs::path& path, const string& data);
bool component(string_view name);
bool allowed_url(const string& url, const string& type);
string browse(const Overlay&, const Source&);
bool full_clone(const fs::path& dir, const string& url);
Task<Status> clone_git(Client&, const fs::path& dir, const string& url);
Task<Result<bool>> refresh_git(Client&, const fs::path& dir, const string& url);
Names cvs_command(const Source& source, const fs::path& stage);
Registry catalog(const string& xml, const fs::path& custom);
std::vector<News> read_news(const fs::path& directory, const string& name);
void read_metadata(const fs::path& repos, Registry& registry);
Task<void> check_sources(Client&, Registry&, const std::set<string>& names);
Task<void> check_feeds(Client&, Registry&, const std::set<string>& names);
Task<void> check_archives(Client&, Registry&, const std::set<string>& names);
Task<void> last_change(Client&, const string&, Overlay&);
Task<Status> update_history(Client&, const string& name, Overlay&);
} // namespace gpo::syncer
