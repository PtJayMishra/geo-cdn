#pragma once

#include "common/config.hpp"
#include "network/http_reply.hpp"

namespace cdn::origin {

/// Serves GET and HEAD from config.root with ETag and Last-Modified
/// validation. Files are streamed, never loaded whole. Throws
/// common::ConfigError if the root is not an existing directory.
[[nodiscard]] network::Handler makeStaticFileHandler(const common::OriginConfig& config);

}  // namespace cdn::origin
