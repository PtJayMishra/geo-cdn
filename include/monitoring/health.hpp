#pragma once

#include "common/config.hpp"
#include "network/http_reply.hpp"

namespace cdn::monitoring {

/// Handler for GET /health: node identity and uptime. Deliberately public and
/// cheap, because the CDN router will probe it frequently.
[[nodiscard]] network::Handler makeHealthHandler(const common::NodeConfig& config);

}  // namespace cdn::monitoring
