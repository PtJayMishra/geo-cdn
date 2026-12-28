#pragma once

#include <atomic>
#include <cstddef>
#include <memory>
#include <mutex>
#include <span>
#include <utility>

#include "router/edge.hpp"
#include "router/edge_pool.hpp"

namespace cdn::router {

/// An edge chosen for one request, which counts as active on that edge for as
/// long as this object lives. Empty if no edge was available.
class EdgeLease {
public:
    EdgeLease() = default;
    explicit EdgeLease(std::shared_ptr<Edge> edge) : edge_(std::move(edge)) {
        ++edge_->activeRequests;
    }
    ~EdgeLease() {
        if (edge_) {
            --edge_->activeRequests;
        }
    }
    EdgeLease(EdgeLease&& other) noexcept : edge_(std::exchange(other.edge_, nullptr)) {}
    EdgeLease& operator=(EdgeLease&& other) noexcept {
        std::swap(edge_, other.edge_);
        return *this;
    }

    explicit operator bool() const noexcept { return edge_ != nullptr; }
    Edge& operator*() const noexcept { return *edge_; }
    Edge* operator->() const noexcept { return edge_.get(); }
    [[nodiscard]] const std::shared_ptr<Edge>& edge() const noexcept { return edge_; }

private:
    std::shared_ptr<Edge> edge_;
};

/// Chooses among the available edges. Thread-safe.
class LoadBalancer {
public:
    explicit LoadBalancer(std::shared_ptr<const EdgePool> pool) : pool_(std::move(pool)) {}

    /// Leaves out the edges in `excluded`, which already failed this request.
    [[nodiscard]] EdgeLease pick(std::span<const Edge* const> excluded = {});

private:
    const std::shared_ptr<const EdgePool> pool_;
    std::atomic<std::size_t> next_{0};
    std::mutex weightsMutex_;  ///< Protects Edge::currentWeight.
};

}  // namespace cdn::router
