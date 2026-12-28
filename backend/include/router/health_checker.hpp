#pragma once

#include <memory>

#include <boost/asio/io_context.hpp>

#include "common/config.hpp"
#include "common/logger.hpp"
#include "router/edge_pool.hpp"

namespace cdn::router {

/// Probes GET /health on every edge of the pool, also those added later, until the
/// edge is removed or the io_context stops. Each edge has its own schedule, so that a
/// slow one does not delay the others.
void startHealthChecks(boost::asio::io_context& context, const std::shared_ptr<EdgePool>& pool,
                       const common::LoggerPtr& logger);

}  // namespace cdn::router
