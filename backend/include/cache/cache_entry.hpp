#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <boost/beast/http/fields.hpp>

#include "cache/memory_budget.hpp"
#include "network/http_reply.hpp"

namespace cdn::cache {

/// One stored response. Immutable once shared, so readers need no lock.
struct CacheEntry {
    std::string url;  ///< As cacheUrl() gives it.
    unsigned status = 200;
    std::string reason;
    /// End-to-end headers without Content-Length and Age, which are computed.
    network::http::fields head;
    /// Shared so that renewing an entry does not copy its body.
    std::shared_ptr<const std::string> body = std::make_shared<const std::string>();
    std::shared_ptr<const std::string> gzip;    ///< Compressed body, or null.
    std::shared_ptr<const std::string> brotli;  ///< Compressed body, or null.
    /// Accounts for the memory of the bodies above; copies of the entry share it.
    std::shared_ptr<const MemoryBudget::Share> memory;
    /// Header names listed in Vary, with the values the stored request had.
    std::vector<std::pair<std::string, std::string>> vary;
    std::chrono::sys_seconds storedAt{};  ///< Or last confirmed by the origin.
    std::chrono::sys_seconds savedAt{};   ///< When it was last written to disk.
    std::chrono::seconds initialAge{0};  ///< Age the response had on arrival.
    std::chrono::seconds lifetime{0};
    bool mustRevalidate = false;  ///< Never serve stale, even if the origin is down.

    [[nodiscard]] std::chrono::seconds age(std::chrono::sys_seconds now) const;
    [[nodiscard]] bool isFresh(std::chrono::sys_seconds now) const { return age(now) < lifetime; }
    /// Approximate memory use.
    [[nodiscard]] std::size_t size() const;
};

using EntryPtr = std::shared_ptr<const CacheEntry>;

/// What administrators see of an entry.
struct ObjectInfo {
    std::string url;
    unsigned status = 0;
    std::string contentType;
    std::chrono::sys_seconds storedAt{};
    std::chrono::sys_seconds expiresAt{};
    std::uint64_t bodyBytes = 0;  ///< Uncompressed.
    bool inMemory = false;
};

[[nodiscard]] ObjectInfo describe(const CacheEntry& entry);

[[nodiscard]] std::chrono::sys_seconds currentTime();

/// Host, in lower case, and target, such as "example.com/a?b". The scheme is left
/// out because the cache does not distinguish by it.
[[nodiscard]] std::string cacheUrl(const network::Request& request);

/// True if the part of `url` after the host begins with `path`.
[[nodiscard]] bool hasPath(std::string_view url, std::string_view path);

/// SHA-256, in hex, of host, path and query. GET and HEAD share a key. Hashing
/// keeps request text out of file names.
[[nodiscard]] std::string cacheKey(const network::Request& request);

/// The key under which requests for this http or https URL are stored, or nothing
/// if it is not a complete URL.
[[nodiscard]] std::optional<std::string> cacheKeyForUrl(std::string_view url);

[[nodiscard]] std::string sha256(std::string_view data);  ///< 32 raw bytes.

}  // namespace cdn::cache
