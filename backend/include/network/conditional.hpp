#pragma once

#include "network/http_reply.hpp"

namespace cdn::network {

/// True if the client already holds the version described by the ETag and
/// Last-Modified headers in `head`, so that 304 is the right answer.
[[nodiscard]] bool isNotModified(const Request& request, const http::fields& head);

}  // namespace cdn::network
