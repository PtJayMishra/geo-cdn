#pragma once

#include <memory>

#include "cache/cache_store.hpp"
#include "network/http_reply.hpp"

namespace cdn::monitoring {

/// GET /cdn/cache/objects?prefix=<beginning of URL>&after=<URL>&limit=<1 to 1000>
/// lists cached objects by URL. "more" tells whether others follow the last one.
[[nodiscard]] network::Handler makeObjectsHandler(std::shared_ptr<cache::CacheStore> store);

}  // namespace cdn::monitoring
