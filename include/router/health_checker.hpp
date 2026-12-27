#pragma once

#include <boost/asio/io_context.hpp>

#include "common/config.hpp"
#include "common/logger.hpp"
#include "router/edge.hpp"

namespace cdn::router {

/// Probes GET /health on every edge until the io_context stops, each edge on its
/// own schedule so that a slow one does not delay the others.
void startHealthChecks(boost::asio::io_context& context, const EdgeList& edges,
                       const common::HealthCheckConfig& config, const common::LoggerPtr& logger);

}  // namespace cdn::router
