#include "archive_limits.hpp"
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
using corral::asio_nothrow_awaitable;

Client::Client(asio::io_context& loop, const Settings& settings) : io(loop), cfg(settings) {
    ssl.set_verify_mode(asio::ssl::verify_peer);
    ssl.set_default_verify_paths();
    if (!SSL_CTX_set_min_proto_version(ssl.native_handle(), TLS1_2_VERSION))
        throw runtime_error("Cannot configure TLS");
}

namespace {
// Use a conventional unauthenticated forward proxy when configured. The
// certificate and hostname are still verified end-to-end inside CONNECT.
Result<std::optional<urls::url>> proxy_for(const string& host, bool secure) {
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
    auto parsed = urls::parse_uri(proxy);
    if (!parsed || parsed->scheme() != "http" || parsed->has_userinfo() || parsed->host().empty())
        return std::unexpected("Expected an HTTP proxy without credentials");
    return urls::url(*parsed);
}

Task<Status> tunnel(beast::tcp_stream& socket, const string& target) {
    http::request<http::empty_body> req{http::verb::connect, target, 11};
    req.set(http::field::host, target);
    auto [sent_ec, sent] = co_await http::async_write(socket, req, asio_nothrow_awaitable);
    if (sent_ec)
        co_return std::unexpected("Proxy request: " + sent_ec.message());
    beast::flat_buffer buffer;
    http::response_parser<http::empty_body> parser;
    parser.skip(true);
    auto [received_ec, received] =
        co_await http::async_read_header(socket, buffer, parser, asio_nothrow_awaitable);
    if (received_ec)
        co_return std::unexpected("Proxy response: " + received_ec.message());
    if (parser.get().result_int() != 200)
        co_return std::unexpected("Proxy CONNECT failed, HTTP " + std::to_string(parser.get().result_int()));
    co_return Status{};
}

template <class Stream>
Task<Result<string>> get(Stream& stream, const urls::url& url, const fs::path& file, uint64_t limit,
                         RateLimit* limit_info, bool forward = false) {
    string path(url.encoded_target());
    if (path.empty() || path.front() == '?')
        path.insert(0, "/");
    if (forward)
        path = "http://" + string(url.encoded_authority()) + path;
    http::request<http::empty_body> req{http::verb::get, path, 11};
    req.set(http::field::host, string(url.encoded_authority()));
    req.set(http::field::user_agent, "Portage-Index/1");
    req.keep_alive(false);
    auto [sent_ec, sent] = co_await http::async_write(stream, req, asio_nothrow_awaitable);
    if (sent_ec)
        co_return std::unexpected("HTTP request: " + sent_ec.message());
    beast::flat_buffer buffer;
    http::response_parser<http::file_body> parser;
    parser.body_limit(limit);
    auto [received_ec, received] =
        co_await http::async_read_header(stream, buffer, parser, asio_nothrow_awaitable);
    if (received_ec)
        co_return std::unexpected("HTTP response: " + received_ec.message());
    const auto status = parser.get().result_int();
    if (status == 301 || status == 302 || status == 303 || status == 307 || status == 308) {
        auto location = parser.get()[http::field::location];
        if (location.empty())
            co_return std::unexpected("HTTP redirect without Location");
        urls::url next(url);
        auto reference = urls::parse_uri_reference(location);
        if (!reference || !next.resolve(*reference))
            co_return std::unexpected("Invalid HTTP redirect location");
        if (url.scheme() == "https" && next.scheme() != "https")
            co_return std::unexpected("Refused HTTPS downgrade");
        co_return string(next.buffer());
    }
    if (limit_info)
        limit_info->read(status, parser.get());
    if (status != 200)
        co_return std::unexpected("HTTP " + std::to_string(status) + " " + string(parser.get().reason()));
    boost::system::error_code ec;
    parser.get().body().open(file.c_str(), beast::file_mode::write, ec);
    if (ec)
        co_return std::unexpected("HTTP output file: " + ec.message());
    auto [body_ec, body] = co_await http::async_read(stream, buffer, parser, asio_nothrow_awaitable);
    if (body_ec)
        co_return std::unexpected("HTTP body: " + body_ec.message());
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

Task<Status> follow(Client& client, string uri, const fs::path& file, uint64_t limit, bool feed,
                    RateLimit* limit_info) {
    for (int redirects = 0; redirects <= 5; ++redirects) {
        auto parsed = urls::parse_uri(uri);
        if (!parsed)
            co_return std::unexpected("Invalid HTTP URL");
        urls::url url(*parsed);
        bool secure = url.scheme() == "https";
        if ((!secure && url.scheme() != "http") || url.has_userinfo() || url.host().empty())
            co_return std::unexpected("Expected a public HTTP or HTTPS URL");
        auto host = url.host_address();
        auto port = url.has_port() ? string(url.port()) : secure ? "443" : "80";
        tcp::resolver resolver(client.io);
        auto configured = proxy_for(host, secure);
        if (!configured)
            co_return std::unexpected(configured.error());
        const auto& proxy = *configured;
        auto destination = host;
        auto service = port;
        if (proxy) {
            destination = proxy->host_address();
            service = proxy->has_port() ? string(proxy->port()) : "80";
        }
        auto [resolve_ec, endpoints] =
            co_await resolver.async_resolve(destination, service, asio_nothrow_awaitable);
        if (resolve_ec)
            co_return std::unexpected("HTTP resolve: " + resolve_ec.message());
        if (feed) {
            // A local HTTP test registry may serve feeds on its own origin.
            auto manifest = urls::parse_uri(client.cfg.xml);
            const bool local = manifest && manifest->scheme() == url.scheme() &&
                               manifest->encoded_authority() == url.encoded_authority() &&
                               (host == "127.0.0.1" || host == "::1");
            auto targets = endpoints;
            if (proxy) {
                auto [ec, resolved] = co_await resolver.async_resolve(host, port, asio_nothrow_awaitable);
                if (ec)
                    co_return std::unexpected("Feed resolve: " + ec.message());
                targets = std::move(resolved);
            }
            if (!local && std::ranges::any_of(targets, [](const auto& ep) {
                    return !public_address(ep.endpoint().address());
                }))
                co_return std::unexpected("Non-public feed address");
        }
        beast::tcp_stream socket(client.io);
        std::optional<asio::ssl::stream<beast::tcp_stream>> tls;
        auto connect = [&]() -> Task<Status> {
            auto [connect_ec, endpoint] = co_await socket.async_connect(endpoints, asio_nothrow_awaitable);
            if (connect_ec)
                co_return std::unexpected("HTTP connect: " + connect_ec.message());
            if (!secure)
                co_return Status{};
            if (proxy) {
                auto result = co_await tunnel(socket, string(url.encoded_host()) + ":" + port);
                if (!result)
                    co_return result;
            }
            auto& stream = tls.emplace(std::move(socket), client.ssl);
            if (!SSL_set_tlsext_host_name(stream.native_handle(), host.c_str()))
                co_return std::unexpected("Unable to set TLS server name");
            boost::system::error_code ec;
            stream.set_verify_callback(asio::ssl::host_name_verification(host), ec);
            if (ec)
                co_return std::unexpected("TLS verification setup: " + ec.message());
            ec = co_await stream.async_handshake(asio::ssl::stream_base::client, asio_nothrow_awaitable);
            if (ec)
                co_return std::unexpected("TLS handshake: " + ec.message());
            co_return Status{};
        };
        auto [connected, expired] = co_await corral::anyOf(
            connect(), corral::sleepFor(client.io, std::chrono::seconds(client.cfg.connect)));
        if (!connected)
            co_return std::unexpected("HTTP connection timed out");
        if (!*connected)
            co_return std::move(*connected);
        Result<string> next;
        if (tls)
            next = co_await get(*tls, url, file, limit, limit_info);
        else
            next = co_await get(socket, url, file, limit, limit_info, bool(proxy));
        if (!next)
            co_return std::unexpected(next.error());
        if (next->empty())
            co_return Status{};
        uri = std::move(*next);
    }
    co_return std::unexpected("Too many HTTP redirects");
}
} // namespace

Task<Status> Client::download(string uri, fs::path file, uint64_t limit, bool feed, RateLimit* limit_info) {
    const auto seconds = feed ? std::min(cfg.timeout, cfg.feed_timeout) : cfg.timeout;
    auto [finished, timeout] = co_await corral::anyOf(follow(*this, uri, file, limit, feed, limit_info),
                                                      corral::sleepFor(io, std::chrono::seconds(seconds)));
    if (!finished)
        co_return std::unexpected("HTTP download timed out");
    co_return std::move(*finished);
}
} // namespace gpo::syncer
