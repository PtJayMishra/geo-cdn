#pragma once

#include <memory>

#include <boost/asio/ssl/context.hpp>

#include "common/config.hpp"

namespace cdn::network {

/// Server context for TLS 1.2 and later. Throws common::ConfigError if the
/// certificate or key cannot be read, or if they do not belong together.
[[nodiscard]] std::shared_ptr<boost::asio::ssl::context> makeTlsContext(
    const common::TlsConfig& config);

}  // namespace cdn::network
