#include "router/edge_pool.hpp"

#include <algorithm>
#include <utility>

namespace cdn::router {

std::shared_ptr<const EdgePool::Snapshot> EdgePool::snapshot() const {
    const std::scoped_lock lock(mutex_);
    return current_;
}

void EdgePool::apply(const common::RouterConfig& config) {
    const std::scoped_lock applying(applyMutex_);
    const auto old = snapshot();
    auto next = std::make_shared<Snapshot>();
    next->strategy = config.strategy;
    next->healthCheck = config.healthCheck;
    next->delivery = config.delivery;
    EdgeList added;
    for (const auto& wanted : config.edges) {
        std::shared_ptr<Edge> edge;
        if (old) {
            const auto it = std::ranges::find_if(old->edges, [&](const auto& candidate) {
                const auto& known = candidate->config();
                return known.name == wanted.name && known.host == wanted.host &&
                       known.port == wanted.port;
            });
            if (it != old->edges.end()) {
                edge = *it;
                edge->update(wanted, config.healthCheck);
            }
        }
        if (!edge) {
            edge = std::make_shared<Edge>(wanted, config.healthCheck);
            added.push_back(edge);
        }
        next->edges.push_back(std::move(edge));
    }
    {
        const std::scoped_lock lock(mutex_);
        current_ = std::move(next);
    }
    if (added_) {
        std::ranges::for_each(added, added_);
    }
}

void EdgePool::onAdded(std::function<void(const std::shared_ptr<Edge>&)> added) {
    const std::scoped_lock applying(applyMutex_);
    added_ = std::move(added);
    std::ranges::for_each(snapshot()->edges, added_);
}

std::shared_ptr<network::UpstreamClient> EdgeConnections::to(const std::shared_ptr<Edge>& edge) {
    const std::scoped_lock lock(mutex_);
    const auto it = entries_.find(edge.get());
    // A new edge can have the address in memory of one that is gone.
    if (it != entries_.end() && it->second.edge.lock() == edge) {
        return it->second.client;
    }
    std::erase_if(entries_, [](const auto& entry) { return entry.second.edge.expired(); });
    auto upstream = settings_;
    upstream.host = edge->config().host;
    upstream.port = edge->config().port;
    auto client = network::UpstreamClient::create(context_, std::move(upstream));
    entries_.insert_or_assign(edge.get(), Entry{edge, client});
    return client;
}

}  // namespace cdn::router
