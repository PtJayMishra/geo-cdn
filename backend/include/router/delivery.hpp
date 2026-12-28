#pragma once

#include <cstdint>
#include <memory>
#include <optional>

#include "network/http_reply.hpp"
#include "router/edge_pool.hpp"

namespace cdn::router {

/// Applies the delivery settings of `pool` before calling `handler`: 421 for a host
/// that is not served here, 308 to HTTPS on `tlsPort`, and 405 for a method that is
/// not allowed.
[[nodiscard]] network::Handler applyDeliveryRules(std::shared_ptr<const EdgePool> pool,
                                                  std::optional<std::uint16_t> tlsPort,
                                                  network::Handler handler);

}  // namespace cdn::router
