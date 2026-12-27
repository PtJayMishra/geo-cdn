#pragma once

#include <memory>
#include <string>

#include "cache/cache_store.hpp"
#include "common/config.hpp"
#include "common/logger.hpp"
#include "edge/edge_stats.hpp"
#include "network/http_reply.hpp"
#include "network/upstream_client.hpp"

namespace cdn::edge {

/// Answers requests from the cache, fetching from the origin when needed.
/// `name` identifies this edge in the Via header. X-Cache tells how a response
/// came about: HIT, MISS, REVALIDATED, STALE or BYPASS. Without a usable copy,
/// an unreachable or faulty origin gives 502 and a slow one 504.
[[nodiscard]] network::Handler makeEdgeHandler(std::string name,
                                               std::shared_ptr<network::UpstreamClient> origin,
                                               std::shared_ptr<cache::CacheStore> store,
                                               const common::CacheConfig& config,
                                               std::shared_ptr<EdgeStats> stats,
                                               common::LoggerPtr logger);

}  // namespace cdn::edge
