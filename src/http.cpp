#include <gpo/trace.hpp>
#include "io.hpp"
#include <boost/beast/core.hpp>
#include <boost/beast/http.hpp>
#include <gpo/log.hpp>

namespace gpo {
namespace beast = boost::beast;
namespace http = beast::http;
using corral::asio_awaitable;
using namespace std::chrono_literals;

// Each exchange owns its socket and all buffers across suspension points.
static Task<Wire> exchange(Backend& backend, string method, string target, string body) {
    auto& cfg = backend.config;
    tcp::resolver resolver(backend.io);
    auto endpoints = co_await resolver.async_resolve(cfg.host, cfg.port, asio_awaitable);
    tcp::socket sock(backend.io);
    co_await asio::async_connect(sock, endpoints, asio_awaitable);
    http::request<http::string_body> req{http::string_to_verb(method), target, 11};
    req.set(http::field::host, cfg.host + ":" + cfg.port);
    req.set("X-TYPESENSE-API-KEY", cfg.key);
    req.keep_alive(false);
    if (!body.empty()) {
        req.set(http::field::content_type,
                target.find("/import?") == string::npos ? "application/json" : "text/plain");
        req.body() = std::move(body);
        req.prepare_payload();
    }
    co_await http::async_write(sock, req, asio_awaitable);
    beast::flat_buffer buf;
    http::response_parser<http::string_body> parser;
    parser.body_limit(32 * 1024 * 1024);
    co_await http::async_read(sock, buf, parser, asio_awaitable);
    co_return Wire{static_cast<int>(parser.get().result_int()), std::move(parser.get().body())};
}

Task<Wire> Backend::request(string method, string target, string body) {
    auto deadline = method == "GET" ? 10s : 120s;
    auto [result, timeout] =
        co_await corral::anyOf(exchange(*this, std::move(method), std::move(target), std::move(body)),
                               corral::sleepFor(io, deadline));
    if (!result)
        throw std::runtime_error("Typesense request timed out");
    co_return std::move(*result);
}

static Task<void> respond(Backend& backend, tcp::socket& sock) {
    const auto start = std::chrono::steady_clock::now();
    const auto peer = sock.remote_endpoint().address().to_string();
    beast::flat_buffer buffer;
    http::request_parser<http::empty_body> parser;
    parser.header_limit(16384);
    parser.body_limit(0);
    co_await http::async_read(sock, buffer, parser, asio_awaitable);
    const auto& req = parser.get();
    const bool head = req.method() == http::verb::head;
    Reply reply;
    if (head || req.method() == http::verb::get) {
        reply = co_await backend.handle(string(req.target()),
                                        req[http::field::accept] == "application/vnd.portage-index+json");
    } else {
        reply = error_page(405, "Only GET and HEAD are supported.", false, backend.last_indexed_at);
    }
    http::response<http::string_body> res{static_cast<http::status>(reply.status), 11};
    res.keep_alive(false);
    res.set(http::field::content_type, reply.mime);
    res.set(http::field::vary, "Accept");
    // Crawlers need access to filtered pages in order to see this directive.
    if (req.target().find('?') != beast::string_view::npos || reply.status != 200 ||
        reply.mime.starts_with("application/json") || req.target().starts_with("/ebuild/") ||
        req.target() == "/issues" || req.target() == "/issues/")
        res.set("X-Robots-Tag", "noindex, follow");
    res.set("Content-Security-Policy",
            "default-src 'none'; style-src 'self'; font-src 'self'; img-src 'self'; base-uri 'none'; "
            "frame-ancestors 'none'; form-action 'self'; script-src 'self'; connect-src 'self'");
    res.set("X-Content-Type-Options", "nosniff");
    res.set("Referrer-Policy", "no-referrer");
    res.set(http::field::cache_control, reply.mime == "font/woff2" || reply.mime.starts_with("text/css") ||
                                                reply.mime.starts_with("image/")
                                            ? "public, max-age=3600"
                                            : "no-cache");
    if (!reply.location.empty())
        res.set(http::field::location, reply.location);
    if (!reply.download.empty())
        res.set(http::field::content_disposition, "attachment; filename=\"" + reply.download + "\"");
    if (reply.status == 405)
        res.set(http::field::allow, "GET, HEAD");
    res.content_length(reply.body.size());
    if (!head)
        res.body() = std::move(reply.body);
    co_await http::async_write(sock, res, asio_awaitable);
    const auto elapsed =
        std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - start);
    QUILL_LOG_INFO(app_logger, "{} \"{} {}\" {} {}B {}us", peer, string(req.method_string()),
                   access_target(req.target()), reply.status, res.body().size(), elapsed.count());
}

static Task<void> session(Backend& backend, tcp::socket sock, unsigned& count) {
    struct Guard {
        unsigned& n;
        ~Guard() { --n; }
    } guard{count};
    try {
        auto [done, timeout] =
            co_await corral::anyOf(respond(backend, sock), corral::sleepFor(backend.io, 20s));
        if (!done)
            QUILL_LOG_WARNING(app_logger, "HTTP session timed out");
    } catch (const boost::system::system_error& e) {
        gpo::log_exception();
        QUILL_LOG_WARNING(app_logger, "Incomplete HTTP exchange: {}", e.code().message());
    } catch (const std::exception& e) {
        gpo::log_exception();
        QUILL_LOG_ERROR(app_logger, "Session failed: {}", e.what());
    }
}

Task<void> Backend::serve() {
    tcp::endpoint ep(asio::ip::make_address(config.listen), config.http_port);
    tcp::acceptor acceptor(io, ep);
    unsigned active = 0;
    QUILL_LOG_INFO(app_logger, "Listening on {}:{}", config.listen, config.http_port);
    CORRAL_WITH_NURSERY(clients) {
        for (;;) {
            auto sock = co_await acceptor.async_accept(io, asio_awaitable);
            if (active >= 256)
                continue;
            ++active;
            clients.start(session, std::ref(*this), std::move(sock), std::ref(active));
        }
    };
}
} // namespace gpo
