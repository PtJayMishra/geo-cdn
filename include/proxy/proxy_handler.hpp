#pragma once

#include <memory>
#include <string>

#include <boost/asio/io_context.hpp>

#include "common/config.hpp"
#include "common/logger.hpp"
#include "network/http_reply.hpp"
#include "router/edge.hpp"
#include "router/load_balancer.hpp"

namespace cdn::proxy {

/// Passes requests to an edge chosen by `balancer` and streams the response
/// back. If that edge fails, another one is tried where repeating the request is
/// safe. `name` identifies this router in the Via header. Gives 503 without a
/// healthy edge, 502 if none could answer, and 504 if one was too slow.
[[nodiscard]] network::Handler makeProxyHandler(const std::string& name,
                                                boost::asio::io_context& context,
                                                const router::EdgeList& edges,
                                                std::shared_ptr<router::LoadBalancer> balancer,
                                                const common::ProxyConfig& config,
                                                common::LoggerPtr logger);

}  // namespace cdn::proxy
