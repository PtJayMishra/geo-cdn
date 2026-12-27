#pragma once

#include <atomic>
#include <cstddef>
#include <memory>
#include <span>
#include <utility>

#include "router/edge.hpp"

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

private:
    std::shared_ptr<Edge> edge_;
};

/// Chooses among the healthy edges. Thread-safe.
class LoadBalancer {
public:
    LoadBalancer(common::BalancingStrategy strategy, EdgeList edges)
        : strategy_(strategy), edges_(std::move(edges)) {}

    /// Leaves out the edges in `excluded`, which already failed this request.
    [[nodiscard]] EdgeLease pick(std::span<const Edge* const> excluded = {});

private:
    const common::BalancingStrategy strategy_;
    const EdgeList edges_;
    std::atomic<std::size_t> next_{0};
};

}  // namespace cdn::router
