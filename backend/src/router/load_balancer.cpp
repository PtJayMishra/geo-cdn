#include "router/load_balancer.hpp"

#include <algorithm>
#include <cstdint>

namespace cdn::router {

EdgeLease LoadBalancer::pick(std::span<const Edge* const> excluded) {
    const auto pool = pool_->snapshot();
    // Rotating over available edges only: skipping others in the full list would
    // give their share to whichever edge comes next.
    EdgeList healthy;
    healthy.reserve(pool->edges.size());
    for (const auto& edge : pool->edges) {
        if (edge->available() && std::ranges::find(excluded, edge.get()) == excluded.end()) {
            healthy.push_back(edge);
        }
    }
    if (healthy.empty()) {
        return {};
    }

    if (pool->strategy == common::BalancingStrategy::Weighted) {
        // Everyone gains its weight, the highest is chosen and pays the sum. Weights 3
        // and 1 give a a b a, not a a a b, which spreads the load evenly over time.
        const std::scoped_lock lock(weightsMutex_);
        std::int64_t total = 0;
        for (const auto& edge : healthy) {
            const std::int64_t weight = edge->weight();
            edge->currentWeight += weight;
            total += weight;
        }
        auto best = *std::ranges::max_element(
            healthy, {}, [](const auto& edge) { return edge->currentWeight; });
        best->currentWeight -= total;
        return EdgeLease(std::move(best));
    }

    const std::size_t first = next_++;
    auto chosen = healthy[first % healthy.size()];
    if (pool->strategy == common::BalancingStrategy::LeastConnections) {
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
