#pragma once

#include <chrono>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <optional>
#include <vector>

#include <boost/asio/awaitable.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/system/system_error.hpp>

#include "common/config.hpp"
#include "network/http_reply.hpp"

namespace cdn::network {

/// No connection could be made, so the request was certainly not sent.
class ConnectError : public boost::system::system_error {
public:
    using system_error::system_error;
};

struct UpstreamResponse {
    http::response_header<> head;
    /// Absent when the body is chunked or ends with the connection.
    std::optional<std::uint64_t> contentLength;
    /// Null when the response has no body, for example to HEAD or with 304.
    std::unique_ptr<BodySource> body;
};

/// HTTP/1.1 client for one upstream server. Keeps finished connections open and
/// reuses them. Safe to call from any strand. Shared-owned because response
/// bodies hand their connection back after send() has returned.
class UpstreamClient : public std::enable_shared_from_this<UpstreamClient> {
    struct PrivateTag {};

public:
    [[nodiscard]] static std::shared_ptr<UpstreamClient> create(boost::asio::io_context& context,
                                                                common::UpstreamConfig config);

    UpstreamClient(PrivateTag, boost::asio::io_context& context, common::UpstreamConfig config);
    ~UpstreamClient();

    UpstreamClient(const UpstreamClient&) = delete;
    UpstreamClient& operator=(const UpstreamClient&) = delete;

    /// Sends a complete request and returns once the response headers arrive.
    /// Throws boost::system::system_error; the code is beast::error::timeout
    /// when the upstream was too slow, and the type ConnectError if the
    /// request never left.
    [[nodiscard]] boost::asio::awaitable<UpstreamResponse> send(Request request);

private:
    struct Connection;
    struct Exchange;
    struct Lookup;
    using Endpoints = std::vector<boost::asio::ip::tcp::endpoint>;
    class ResponseBody;
    struct IdleConnection {
        std::unique_ptr<Connection> connection;
        std::chrono::steady_clock::time_point since;
    };

    [[nodiscard]] boost::asio::awaitable<void> connect(Connection& connection);
    /// Where the upstream can be reached. Waits for a name lookup only if no
    /// address is known yet, and no longer than the connect timeout. The address
    /// that worked last comes first.
    [[nodiscard]] boost::asio::awaitable<Endpoints> addresses();
    [[nodiscard]] boost::asio::awaitable<void> lookUp(std::shared_ptr<Lookup> lookup);
    [[nodiscard]] boost::asio::awaitable<Exchange> exchange(Connection& connection,
                                                            const Request& request) const;
    [[nodiscard]] UpstreamResponse makeResponse(std::unique_ptr<Connection> connection,
                                                Exchange exchange);
    [[nodiscard]] std::unique_ptr<Connection> takeIdle();
    void putIdle(std::unique_ptr<Connection> connection);
    void dropIdle();
    void dropExpired();  ///< Call with idleMutex_ held.

    boost::asio::io_context& context_;
    const common::UpstreamConfig config_;
    std::mutex idleMutex_;
    std::deque<IdleConnection> idle_;  ///< Oldest first.

    std::mutex addressMutex_;
    Endpoints known_;  ///< Result of the last lookup; empty if it failed.
    boost::asio::ip::tcp::endpoint working_;  ///< The last one that accepted a connection.
    std::shared_ptr<Lookup> lookup_;  ///< Null unless one is running.
    std::chrono::steady_clock::time_point lookedUp_;
};

}  // namespace cdn::network
