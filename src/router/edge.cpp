#include "router/edge.hpp"

namespace cdn::router {

bool Edge::recordProbe(bool succeeded) {
    const std::scoped_lock lock(mutex_);
    const bool first = !probed_;
    probed_ = true;
    if (succeeded == healthy_) {
        contrary_ = 0;
        return false;
    }
    ++contrary_;
    if (!first && contrary_ < (healthy_ ? unhealthyAfter_ : healthyAfter_)) {
        return false;
    }
    contrary_ = 0;
    healthy_ = succeeded;
    return true;
}

EdgeList makeEdges(const common::RouterConfig& config) {
    EdgeList edges;
    for (const auto& edge : config.edges) {
        edges.push_back(std::make_shared<Edge>(edge, config.healthCheck));
    }
    return edges;
}

}  // namespace cdn::router
