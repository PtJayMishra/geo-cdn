#pragma once

#include <memory>
#include <string>

#include <boost/asio/io_context.hpp>

#include "common/config.hpp"
#include "common/logger.hpp"
#include "network/http_reply.hpp"
#include "router/edge_pool.hpp"

namespace cdn::proxy {

/// Passes requests to an available edge of `pool` and streams the response back. If that edge fails, another one is tried where repeating the request is
/// safe. `name` identifies this router in the Via header. Gives 503 without a
/// healthy edge, 502 if none could answer, and 504 if one was too slow.
[[nodiscard]] network::Handler makeProxyHandler(const std::string& name,
                                                boost::asio::io_context& context,
                                                std::shared_ptr<const router::EdgePool> pool,
                                                const common::ProxyConfig& config,
                                                common::LoggerPtr logger);

}  // namespace cdn::proxy
