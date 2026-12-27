#include "router/load_balancer.hpp"

#include <algorithm>

namespace cdn::router {

EdgeLease LoadBalancer::pick(std::span<const Edge* const> excluded) {
    // Rotating over healthy edges only: skipping unhealthy ones in the full list
    // would give their share to whichever edge comes next.
    EdgeList healthy;
    healthy.reserve(edges_.size());
    for (const auto& edge : edges_) {
        if (edge->healthy() && std::ranges::find(excluded, edge.get()) == excluded.end()) {
            healthy.push_back(edge);
        }
    }
    if (healthy.empty()) {
        return {};
    }

    const std::size_t first = next_++;
    auto chosen = healthy[first % healthy.size()];
    if (strategy_ == common::BalancingStrategy::LeastConnections) {
        // Starting at a rotating position spreads requests between equals.
        for (std::size_t i = 1; i < healthy.size(); ++i) {
            const auto& candidate = healthy[(first + i) % healthy.size()];
            if (candidate->activeRequests < chosen->activeRequests) {
                chosen = candidate;
            }
        }
    }
    return EdgeLease(std::move(chosen));
}

}  // namespace cdn::router
