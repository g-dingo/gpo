#pragma once
#include "app.hpp"
#include <corral/asio.h>
#include <corral/corral.h>
#include <corral/Semaphore.h>

namespace gpo {
using corral::Task;
namespace asio = boost::asio;
using tcp = asio::ip::tcp;
struct Settings {
    string host, port, key, collection, listen, registry;
    unsigned short http_port;
    string origin;
};
struct Wire {
    int status;
    string body;
};
struct Backend {
    asio::io_context& io;
    Settings config;
    Task<Wire> request(string method, string target, string body = "");
    Task<Reply> handle(string target, bool live = false);
    Task<Reply> sitemap(const string& path);
    Task<void> serve();
    Task<void> index(string file);
    Registry registry;
    int64_t last_indexed_at = 0;
    corral::Semaphore sitemap_lock{1};
    string sitemap_collection;
    Names sitemaps;
};
} // namespace gpo
