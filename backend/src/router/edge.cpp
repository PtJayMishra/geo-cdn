#include "router/edge.hpp"

namespace cdn::router {

void Edge::update(const common::EdgeConfig& config, const common::HealthCheckConfig& thresholds) {
    const std::scoped_lock lock(mutex_);
    weight_ = config.weight;
    state_ = config.state;
    checked_ = thresholds.enabled;
    unhealthyAfter_ = thresholds.unhealthyAfter;
    healthyAfter_ = thresholds.healthyAfter;
}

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

}  // namespace cdn::router
