#pragma once

#include <memory>
#include <string>

#include <boost/asio/io_context.hpp>

#include "cache/cache_store.hpp"
#include "network/http_reply.hpp"
#include "router/edge_pool.hpp"

namespace cdn::monitoring {

/// POST /cache/purge on an edge. The body is {"url": "http://host/path"} for one
/// URL as visitors use it, or {"all": true}.
[[nodiscard]] network::Handler makePurgeHandler(std::shared_ptr<cache::CacheStore> store);

/// The same on a router: passes the request to every edge, healthy or not, and
/// answers 502 unless all of them confirmed.
[[nodiscard]] network::Handler makePurgeFanOutHandler(std::shared_ptr<const router::EdgePool> pool,
                                                      boost::asio::io_context& context,
                                                      const std::string& token);

}  // namespace cdn::monitoring
