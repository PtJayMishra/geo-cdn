#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <vector>

#include "common/config.hpp"

namespace cdn::router {

/// One edge server as the router sees it. Name, host and port never change: an edge
/// with another address is another Edge.
class Edge {
public:
    Edge(common::EdgeConfig config, const common::HealthCheckConfig& thresholds)
        : config_(std::move(config)) {
        update(config_, thresholds);
    }

    /// Takes over weight, state and thresholds. Thread-safe.
    void update(const common::EdgeConfig& config, const common::HealthCheckConfig& thresholds);

    /// As the edge was created; weight() and state() may have changed since.
    [[nodiscard]] const common::EdgeConfig& config() const noexcept { return config_; }
    [[nodiscard]] unsigned weight() const noexcept { return weight_; }
    [[nodiscard]] common::EdgeState state() const noexcept { return state_; }

    /// True if new requests may be sent here. Thread-safe.
    [[nodiscard]] bool available() const noexcept {
        return state_ == common::EdgeState::Enabled && (healthy_ || !checked_);
    }

    /// False until the first probe has succeeded. Thread-safe.
    [[nodiscard]] bool healthy() const noexcept { return healthy_; }

    /// Takes the result of one health probe, or of a failed attempt to connect,
    /// and returns true if that changed healthy(). The first one decides alone;
    /// afterwards it takes several equal results in a row. Thread-safe.
    bool recordProbe(bool succeeded);

    /// Requests in progress, maintained by LoadBalancer.
    std::atomic<std::size_t> activeRequests{0};
    std::int64_t currentWeight = 0;  ///< Belongs to LoadBalancer.
    /// Totals since the start, maintained by the proxy.
    std::atomic<std::uint64_t> requests{0};
    std::atomic<std::uint64_t> failures{0};  ///< Requests that brought no response.

private:
    const common::EdgeConfig config_;
    std::atomic<unsigned> weight_{1};
    std::atomic<common::EdgeState> state_{common::EdgeState::Enabled};
    std::atomic<bool> checked_{true};  ///< Whether health decides about requests.
    std::atomic<bool> healthy_{false};  ///< Written under mutex_ only.
    std::mutex mutex_;
    unsigned unhealthyAfter_ = 1;
    unsigned healthyAfter_ = 1;
    bool probed_ = false;
    unsigned contrary_ = 0;  ///< Results in a row that disagree with healthy_.
};

using EdgeList = std::vector<std::shared_ptr<Edge>>;

}  // namespace cdn::router
