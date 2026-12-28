#pragma once

#include <functional>
#include <memory>
#include <mutex>
#include <unordered_map>

#include <boost/asio/io_context.hpp>

#include "common/config.hpp"
#include "network/upstream_client.hpp"
#include "router/edge.hpp"

namespace cdn::router {

/// The edges of a router and the settings that go with them. Both can be replaced
/// while requests are being served: whoever took a snapshot keeps using it.
/// Thread-safe.
class EdgePool {
public:
    struct Snapshot {
        EdgeList edges;
        common::BalancingStrategy strategy;
        common::HealthCheckConfig healthCheck;
        common::DeliveryConfig delivery;
    };

    explicit EdgePool(const common::RouterConfig& config) { apply(config); }

    [[nodiscard]] std::shared_ptr<const Snapshot> snapshot() const;

    /// Uses these settings for all new requests. Edges whose name and address stay the
    /// same keep their health, counters and connections. The proxy and rate limit
    /// sections are not used here.
    void apply(const common::RouterConfig& config);

    /// Calls `added` for every edge, now and whenever one is added.
    void onAdded(std::function<void(const std::shared_ptr<Edge>&)> added);

private:
    std::mutex applyMutex_;  ///< Held during apply() and onAdded().
    std::function<void(const std::shared_ptr<Edge>&)> added_;
    mutable std::mutex mutex_;
    std::shared_ptr<const Snapshot> current_;
};

/// One HTTP client for each edge, made when it is first needed. Thread-safe.
class EdgeConnections {
public:
    /// `settings` applies to all of them, except for host and port.
    EdgeConnections(boost::asio::io_context& context, common::UpstreamConfig settings)
        : context_(context), settings_(std::move(settings)) {}

    [[nodiscard]] std::shared_ptr<network::UpstreamClient> to(const std::shared_ptr<Edge>& edge);

private:
    struct Entry {
        std::weak_ptr<Edge> edge;
        std::shared_ptr<network::UpstreamClient> client;
    };

    boost::asio::io_context& context_;
    const common::UpstreamConfig settings_;
    std::mutex mutex_;
    std::unordered_map<const Edge*, Entry> entries_;
};

}  // namespace cdn::router
