#pragma once

#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_set>

#include <boost/asio/any_io_executor.hpp>
#include <boost/asio/awaitable.hpp>
#include <boost/asio/experimental/concurrent_channel.hpp>
#include <boost/beast/core/tcp_stream.hpp>

#include "api/router.hpp"
#include "api/routes.hpp"

namespace cdn::api {

/// The WebSocket connections of open dashboards, GET /api/live. Everybody gets the same
/// messages. Thread-safe.
class LiveHub {
public:
    LiveHub(const Router& router, Services services, common::LoggerPtr logger)
        : router_(router), services_(std::move(services)), logger_(std::move(logger)) {}

    /// For HttpServer::setUpgrade(). Admits only sessions with the permission
    /// metrics.read, and only pages from the same address as the API.
    [[nodiscard]] boost::asio::awaitable<std::optional<network::Reply>> serve(
        const network::Request& request, const network::RequestContext& context,
        boost::beast::tcp_stream& stream);

    /// Call after every visit of the collector: tells what has changed since the last
    /// time, and records when an edge or origin gets problems or recovers. Blocks.
    void publishState();

    [[nodiscard]] std::size_t connections() const;

private:
    using Message = std::shared_ptr<const std::string>;
    using Channel = boost::asio::experimental::concurrent_channel<void(boost::system::error_code,
                                                                       Message)>;

    void send(const nlohmann::json& message);

    const Router& router_;
    const Services services_;
    const common::LoggerPtr logger_;
    mutable std::mutex mutex_;
    std::unordered_set<std::shared_ptr<Channel>> channels_;
    // Used by publishState() only.
    std::map<std::string, std::string> states_;
    std::optional<std::int64_t> lastEvent_;
};

}  // namespace cdn::api
