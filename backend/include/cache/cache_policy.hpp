#pragma once

#include <chrono>
#include <optional>

#include "cache/cache_entry.hpp"

namespace cdn::cache {

struct Policy {
    bool storable = false;
    std::chrono::seconds lifetime{0};
    std::chrono::seconds age{0};
    bool mustRevalidate = false;
    bool forbidden = false;     ///< No setting may make a cache store it.
    bool stated = false;        ///< The response says how long it may be kept.
    bool hasValidator = false;  ///< The origin can tell later whether it has changed.
};

/// Decides whether a shared cache may store a response, and for how long
/// (RFC 9111). Only responses that state their own lifetime are stored.
[[nodiscard]] Policy evaluatePolicy(unsigned status, const network::http::fields& head,
                                    std::chrono::sys_seconds now);

/// `policy` with the lifetime an administrator wants. Error pages keep the one the
/// origin gave them, so that a passing error does not stay for a year.
[[nodiscard]] Policy overridePolicy(Policy policy, unsigned status,
                                    std::optional<std::chrono::seconds> ttl,
                                    std::optional<std::chrono::seconds> defaultTtl);

/// The request's values for the headers the response varies on.
[[nodiscard]] std::vector<std::pair<std::string, std::string>> varyValues(
    const network::http::fields& responseHead, const network::Request& request);

/// True if the entry was stored for a request equivalent to this one.
[[nodiscard]] bool matchesVary(const CacheEntry& entry, const network::Request& request);

}  // namespace cdn::cache
