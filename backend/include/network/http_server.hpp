#pragma once

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>

#include <boost/asio/awaitable.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/ssl/context.hpp>
#include <boost/beast/core/tcp_stream.hpp>

#include "common/config.hpp"
#include "common/logger.hpp"
#include "network/http_reply.hpp"

namespace cdn::network {

/// Asynchronous HTTP/1.1 server used by every CDN role.
///
/// Each connection is one coroutine on its own strand, so per-connection state
/// needs no locking even though several threads run the io_context. The server
/// is shared-owned because those coroutines keep it alive while they run.
class HttpServer : public std::enable_shared_from_this<HttpServer> {
    struct PrivateTag {};

public:
    struct Served {
        const Request& request;
        const RequestContext& context;
        unsigned status;
        std::size_t bytes;  ///< Sent, including the headers.
        std::chrono::duration<double> elapsed;
        const std::string& cacheResult;  ///< As in Reply.
    };
    /// Called after every response to a well-formed request, from many threads.
    using Observer = std::function<void(const Served&)>;

    /// Takes over a connection whose client asks for a WebSocket. Returns once it is
    /// finished, or a reply if the request is refused. Only for plain HTTP.
    using Upgrade = std::function<boost::asio::awaitable<std::optional<Reply>>(
        const Request&, const RequestContext&, boost::beast::tcp_stream&)>;

    /// With a TLS context the server speaks HTTPS, otherwise plain HTTP.
    using TlsContext = std::shared_ptr<boost::asio::ssl::context>;

    [[nodiscard]] static std::shared_ptr<HttpServer> create(boost::asio::io_context& context,
                                                            common::ServerConfig config,
                                                            Handler handler,
                                                            common::LoggerPtr logger,
                                                            Observer observer = {},
                                                            TlsContext tls = nullptr);

    HttpServer(PrivateTag, boost::asio::io_context& context, common::ServerConfig config,
               Handler handler, common::LoggerPtr logger, Observer observer, TlsContext tls);
    ~HttpServer();

    HttpServer(const HttpServer&) = delete;
    HttpServer& operator=(const HttpServer&) = delete;

    /// Call before start(). Without it such requests are treated like any other.
    void setUpgrade(Upgrade upgrade) { upgrade_ = std::move(upgrade); }

    /// Binds and begins accepting. Throws boost::system::system_error if the
    /// address is invalid or in use.
    void start();

    /// Stops accepting, closes idle connections and waits up to drainTimeout
    /// for in-flight requests before closing whatever is left.
    [[nodiscard]] boost::asio::awaitable<void> shutdown();

    /// The bound port; useful when the configuration asked for port 0.
    [[nodiscard]] std::uint16_t port() const noexcept { return port_; }

    [[nodiscard]] std::size_t activeConnections() const;

private:
    struct Session;
    class SessionRegistration;
    using SessionPtr = std::shared_ptr<Session>;

    [[nodiscard]] boost::asio::awaitable<void> acceptLoop();
    [[nodiscard]] boost::asio::awaitable<void> serve(
        std::unique_ptr<SessionRegistration> registration);
    /// Serves requests until the connection should close.
    [[nodiscard]] boost::asio::awaitable<void> serveRequests(Session& session,
                                                             const RequestContext& context);
    [[nodiscard]] boost::asio::awaitable<Reply> respond(const Request& request,
                                                        const RequestContext& context);
    [[nodiscard]] boost::asio::awaitable<void> reject(Session& session, http::status status);
    [[nodiscard]] bool hasRoomFor(const std::string& client) const;
    void closeSessions(bool onlyIdle);

    boost::asio::io_context& context_;
    const common::ServerConfig config_;
    const Handler handler_;
    const common::LoggerPtr logger_;
    const Observer observer_;
    const TlsContext tls_;
    Upgrade upgrade_;
    boost::asio::ip::tcp::acceptor acceptor_;
    std::uint16_t port_ = 0;
    std::atomic<bool> stopping_{false};

    mutable std::mutex sessionsMutex_;
    std::unordered_set<SessionPtr> sessions_;
    std::unordered_map<std::string, std::size_t> connectionsByClient_;
};

}  // namespace cdn::network
