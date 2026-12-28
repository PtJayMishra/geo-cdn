#pragma once

#include <chrono>
#include <cstdint>
#include <memory>
#include <random>
#include <string>
#include <string_view>
#include <vector>

#include <boost/asio/io_context.hpp>

#include "cache/cache_store.hpp"
#include "common/config.hpp"
#include "control/runtime_config.hpp"
#include "edge/edge_control.hpp"
#include "edge/edge_stats.hpp"
#include "monitoring/server_stats.hpp"
#include "network/http_reply.hpp"
#include "network/http_server.hpp"
#include "router/edge_pool.hpp"
#include "router/rate_limiter.hpp"

namespace cdn::monitoring {

/// Everything there is to report about this node. Parts that do not apply to
/// its role stay empty.
struct MonitoredNode {
    common::Role role = common::Role::Origin;
    std::string name;
    std::chrono::steady_clock::time_point started = std::chrono::steady_clock::now();
    /// Different after every start, so that others notice that all counters began anew.
    std::uint32_t startId = std::random_device{}();
    ServerStats server;
    /// Weak, because the servers own the handlers that own this.
    std::vector<std::weak_ptr<network::HttpServer>> httpServers;
    std::shared_ptr<edge::EdgeStats> edgeStats;
    std::shared_ptr<const edge::EdgeControl> edgeControl;
    std::shared_ptr<cache::CacheStore> store;
    std::shared_ptr<const router::EdgePool> pool;  ///< On a router only.
    std::shared_ptr<const control::RuntimeConfig> runtime;
    std::shared_ptr<router::RateLimiter> rateLimiter;
};

/// GET /metrics in the Prometheus text format.
[[nodiscard]] network::Handler makeMetricsHandler(std::shared_ptr<const MonitoredNode> node);

/// GET /cdn/status as JSON. A router also asks every healthy edge for its own
/// status, using `token`, and includes the answers.
[[nodiscard]] network::Handler makeStatusHandler(std::shared_ptr<const MonitoredNode> node,
                                                 boost::asio::io_context& context,
                                                 const std::string& token);

/// Admits only requests with "Authorization: Bearer <token>"; others get 401. An
/// empty token means that administration is switched off, which gives 403.
[[nodiscard]] network::Handler requireToken(std::string token, network::Handler handler);

/// The admin token from the environment variable CDN_ADMIN_TOKEN, or "" if it is
/// not set. Throws common::ConfigError if it is too short to be safe.
[[nodiscard]] std::string adminTokenFromEnvironment();

/// Nodes keep all paths that begin like this for themselves.
inline constexpr std::string_view kInternalPrefix = "/cdn/";

/// True for paths that serve operation rather than visitors.
[[nodiscard]] bool isInternalPath(std::string_view path);

}  // namespace cdn::monitoring
