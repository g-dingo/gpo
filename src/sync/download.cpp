#include "sync.hpp"
#include <boost/asio/ssl.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/http.hpp>
#include <boost/url.hpp>
#include <algorithm>
#include <cstdlib>
#include <sstream>

namespace gpo::syncer {
namespace beast = boost::beast;
namespace http = beast::http;
namespace urls = boost::urls;
using tcp = asio::ip::tcp;
using corral::asio_awaitable;

Client::Client(asio::io_context& loop, const Settings& settings) : io(loop), cfg(settings) {
    ssl.set_verify_mode(asio::ssl::verify_peer);
    ssl.set_default_verify_paths();
    if (!SSL_CTX_set_min_proto_version(ssl.native_handle(), TLS1_2_VERSION))
        throw runtime_error("Cannot configure TLS");
}

namespace {
// Use a conventional unauthenticated forward proxy when configured. The
// certificate and hostname are still verified end-to-end inside CONNECT.
std::optional<urls::url> proxy_for(const string& host, bool secure) {
    auto env = [](const char* lower, const char* upper) {
        if (auto v = std::getenv(lower))
            return v;
        return std::getenv(upper);
    };
    auto proxy = secure ? env("https_proxy", "HTTPS_PROXY") : env("http_proxy", "HTTP_PROXY");
    if (!proxy || !*proxy)
        return {};
    if (auto exclude = env("no_proxy", "NO_PROXY")) {
        std::istringstream entries(exclude);
        for (string rule; std::getline(entries, rule, ',');) {
            if (rule.empty())
                continue;
            if (rule.front() == '.')
                rule.erase(0, 1);
            if (rule == "*" || host == rule || host.ends_with("." + rule))
                return {};
        }
    }
    urls::url url(urls::parse_uri(proxy).value());
    if (url.scheme() != "http" || url.has_userinfo() || url.host().empty())
        throw runtime_error("Expected an HTTP proxy without credentials");
    return url;
}

Task<void> tunnel(beast::tcp_stream& socket, const string& target) {
    http::request<http::empty_body> req{http::verb::connect, target, 11};
    req.set(http::field::host, target);
    co_await http::async_write(socket, req, asio_awaitable);
    beast::flat_buffer buffer;
    http::response_parser<http::empty_body> parser;
    parser.skip(true);
    co_await http::async_read_header(socket, buffer, parser, asio_awaitable);
    if (parser.get().result_int() != 200)
        throw runtime_error("Proxy CONNECT failed, HTTP " + std::to_string(parser.get().result_int()));
}

template <class Stream>
Task<string> get(Stream& stream, const urls::url& url, const fs::path& file, uint64_t limit,
                 bool forward = false) {
    string path(url.encoded_target());
    if (path.empty() || path.front() == '?')
        path.insert(0, "/");
    if (forward)
        path = "http://" + string(url.encoded_authority()) + path;
    http::request<http::empty_body> req{http::verb::get, path, 11};
    req.set(http::field::host, string(url.encoded_authority()));
    req.set(http::field::user_agent, "Portage-Index/1");
    req.keep_alive(false);
    co_await http::async_write(stream, req, asio_awaitable);
    beast::flat_buffer buffer;
    http::response_parser<http::file_body> parser;
    parser.body_limit(limit);
    co_await http::async_read_header(stream, buffer, parser, asio_awaitable);
    const auto status = parser.get().result_int();
    if (status == 301 || status == 302 || status == 303 || status == 307 || status == 308) {
        auto location = parser.get()[http::field::location];
        if (location.empty())
            throw runtime_error("HTTP redirect without Location");
        urls::url next(url);
        next.resolve(urls::parse_uri_reference(location).value()).value();
        if (url.scheme() == "https" && next.scheme() != "https")
            throw runtime_error("Refused HTTPS downgrade");
        co_return string(next.buffer());
    }
    if (status != 200)
        throw runtime_error("HTTP " + std::to_string(status) + " " + string(parser.get().reason()));
    boost::system::error_code ec;
    parser.get().body().open(file.c_str(), beast::file_mode::write, ec);
    if (ec)
        throw boost::system::system_error(ec);
    co_await http::async_read(stream, buffer, parser, asio_awaitable);
    co_return string{};
}

// A public feed (including every redirect) must never point at services
// on the sync host or the internal Compose network.
bool public_address(asio::ip::address ip) {
    if (ip.is_loopback() || ip.is_unspecified() || ip.is_multicast())
        return false;
    if (ip.is_v6()) {
        auto a = ip.to_v6();
        if (a.is_v4_mapped())
            return public_address(asio::ip::make_address_v4(asio::ip::v4_mapped, a));
        return (a.to_bytes()[0] & 0xe0) == 0x20;
    }
    const auto b = ip.to_v4().to_bytes();
    return b[0] != 0 && b[0] != 10 && b[0] < 224 && !(b[0] == 100 && (b[1] & 0xc0) == 64) &&
           !(b[0] == 169 && b[1] == 254) && !(b[0] == 172 && (b[1] & 0xf0) == 16) &&
           !(b[0] == 192 && b[1] == 168) && !(b[0] == 198 && (b[1] == 18 || b[1] == 19));
}

Task<void> follow(Client& client, string uri, const fs::path& file, uint64_t limit, bool feed) {
    for (int redirects = 0; redirects <= 5; ++redirects) {
        urls::url url(urls::parse_uri(uri).value());
        bool secure = url.scheme() == "https";
        if ((!secure && url.scheme() != "http") || url.has_userinfo() || url.host().empty())
            throw runtime_error("Expected a public HTTP or HTTPS URL");
        auto host = url.host_address();
        auto port = url.has_port() ? string(url.port()) : secure ? "443" : "80";
        tcp::resolver resolver(client.io);
        auto proxy = proxy_for(host, secure);
        auto destination = host;
        auto service = port;
        if (proxy) {
            destination = proxy->host_address();
            service = proxy->has_port() ? string(proxy->port()) : "80";
        }
        auto endpoints = co_await resolver.async_resolve(destination, service, asio_awaitable);
        if (feed) {
            // A local HTTP test registry may serve feeds on its own origin.
            auto manifest = urls::parse_uri(client.cfg.xml);
            const bool local = manifest && manifest->scheme() == url.scheme() &&
                               manifest->encoded_authority() == url.encoded_authority() &&
                               (host == "127.0.0.1" || host == "::1");
            auto targets = endpoints;
            if (proxy)
                targets = co_await resolver.async_resolve(host, port, asio_awaitable);
            if (!local && std::ranges::any_of(targets, [](const auto& ep) {
                    return !public_address(ep.endpoint().address());
                }))
                throw runtime_error("Non-public feed address");
        }
        beast::tcp_stream socket(client.io);
        std::optional<asio::ssl::stream<beast::tcp_stream>> tls;
        auto connect = [&]() -> Task<void> {
            co_await socket.async_connect(endpoints, asio_awaitable);
            if (!secure)
                co_return;
            if (proxy)
                co_await tunnel(socket, string(url.encoded_host()) + ":" + port);
            auto& stream = tls.emplace(std::move(socket), client.ssl);
            if (!SSL_set_tlsext_host_name(stream.native_handle(), host.c_str()))
                throw runtime_error("Unable to set TLS server name");
            stream.set_verify_callback(asio::ssl::host_name_verification(host));
            co_await stream.async_handshake(asio::ssl::stream_base::client, asio_awaitable);
        };
        auto [connected, expired] = co_await corral::anyOf(
            connect(), corral::sleepFor(client.io, std::chrono::seconds(client.cfg.connect)));
        if (!connected)
            throw runtime_error("HTTP connection timed out");
        if (tls)
            uri = co_await get(*tls, url, file, limit);
        else
            uri = co_await get(socket, url, file, limit, bool(proxy));
        if (uri.empty())
            co_return;
    }
    throw runtime_error("Too many HTTP redirects");
}
} // namespace

Task<void> Client::download(string uri, fs::path file, uint64_t limit, bool feed) {
    const auto seconds = feed ? std::min(cfg.timeout, cfg.feed_timeout) : cfg.timeout;
    auto [finished, timeout] = co_await corral::anyOf(follow(*this, uri, file, limit, feed),
                                                      corral::sleepFor(io, std::chrono::seconds(seconds)));
    if (!finished)
        throw runtime_error("HTTP download timed out");
}
} // namespace gpo::syncer
