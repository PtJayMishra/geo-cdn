#pragma once

#include <atomic>
#include <cstdint>
#include <string_view>

namespace cdn::edge {

/// How an edge has answered its requests. Thread-safe.
struct EdgeStats {
    using Counter = std::atomic<std::uint64_t>;

    Counter hits{0};
    Counter misses{0};
    Counter revalidated{0};
    Counter stale{0};
    Counter bypassed{0};
    Counter originRequests{0};
    Counter originFailures{0};  ///< Requests that brought no response.

    /// `state` is an X-Cache value.
    void count(std::string_view state) {
        ++(state == "HIT"           ? hits
           : state == "MISS"        ? misses
           : state == "REVALIDATED" ? revalidated
           : state == "STALE"       ? stale
                                    : bypassed);
    }
};

}  // namespace cdn::edge
