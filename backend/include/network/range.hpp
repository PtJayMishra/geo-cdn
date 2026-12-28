#pragma once

#include <cstdint>
#include <string>

#include "network/http_reply.hpp"

namespace cdn::network {

/// Which part of a body to send.
struct RangeDecision {
    enum class Kind { Whole, Part, Unsatisfiable };
    Kind kind = Kind::Whole;
    std::uint64_t first = 0;
    std::uint64_t last = 0;  ///< Inclusive.

    [[nodiscard]] std::uint64_t length() const noexcept { return last - first + 1; }
};

/// Evaluates Range and If-Range for a body of `size` bytes with the headers
/// `head`. Requests for several ranges at once are answered with the whole body,
/// which HTTP allows.
[[nodiscard]] RangeDecision evaluateRange(const Request& request, const http::fields& head,
                                          std::uint64_t size);

/// The Content-Range value for a part or an unsatisfiable range.
[[nodiscard]] std::string contentRange(const RangeDecision& range, std::uint64_t size);

/// 416, telling the client the actual size.
[[nodiscard]] Reply makeUnsatisfiableReply(const Request& request, std::uint64_t size);

}  // namespace cdn::network
