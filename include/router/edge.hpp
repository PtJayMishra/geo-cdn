#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <vector>

#include "common/config.hpp"

namespace cdn::router {

/// One edge server as the router sees it.
class Edge {
public:
    Edge(common::EdgeConfig config, const common::HealthCheckConfig& thresholds)
        : config_(std::move(config)),
          unhealthyAfter_(thresholds.unhealthyAfter),
          healthyAfter_(thresholds.healthyAfter) {}

    [[nodiscard]] const common::EdgeConfig& config() const noexcept { return config_; }

    /// False until the first probe has succeeded. Thread-safe.
    [[nodiscard]] bool healthy() const noexcept { return healthy_; }

    /// Takes the result of one health probe, or of a failed attempt to connect,
    /// and returns true if that changed healthy(). The first one decides alone;
    /// afterwards it takes several equal results in a row. Thread-safe.
    bool recordProbe(bool succeeded);

    /// Requests in progress, maintained by LoadBalancer.
    std::atomic<std::size_t> activeRequests{0};
    /// Totals since the start, maintained by the proxy.
    std::atomic<std::uint64_t> requests{0};
    std::atomic<std::uint64_t> failures{0};  ///< Requests that brought no response.

private:
    const common::EdgeConfig config_;
    const unsigned unhealthyAfter_;
    const unsigned healthyAfter_;
    std::atomic<bool> healthy_{false};  ///< Written under mutex_ only.
    std::mutex mutex_;
    bool probed_ = false;
    unsigned contrary_ = 0;  ///< Results in a row that disagree with healthy_.
};

using EdgeList = std::vector<std::shared_ptr<Edge>>;

[[nodiscard]] EdgeList makeEdges(const common::RouterConfig& config);

}  // namespace cdn::router
