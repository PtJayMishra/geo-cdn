#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <nlohmann/json_fwd.hpp>

namespace cdn::common {

/// Raised for any unreadable, malformed or out-of-range configuration.
class ConfigError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

enum class Role { Origin, Edge, Router };

[[nodiscard]] std::string_view toString(Role role) noexcept;

/// Files in PEM format.
struct TlsConfig {
    std::uint16_t port = 8443;
    std::string certificate;  ///< With any intermediate certificates after it.
    std::string privateKey;
};

struct ServerConfig {
    std::string address = "127.0.0.1";
    std::uint16_t port = 8080;
    std::size_t threads = 2;
    std::size_t maxConnections = 10'000;
    /// Zero means no limit, which suits nodes that only the router talks to.
    std::size_t maxConnectionsPerClient = 0;
    std::uint32_t maxHeaderBytes = 16 * 1024;
    std::uint64_t maxBodyBytes = 1024 * 1024;
    /// How long a keep-alive connection may sit between requests.
    std::chrono::milliseconds idleTimeout{30'000};
    /// Deadline for receiving one whole request once its first byte arrives.
    std::chrono::milliseconds requestTimeout{10'000};
    /// How long a response may make no progress because the client is not reading.
    std::chrono::milliseconds writeTimeout{30'000};
    /// How long shutdown waits for requests that are already being served.
    std::chrono::milliseconds drainTimeout{10'000};
    /// Offers HTTPS on a second port as well.
    std::optional<TlsConfig> tls;
};

struct LoggingConfig {
    std::string level = "info";
    std::string file;  ///< Empty means console only.
    std::size_t maxFileBytes = 10 * 1024 * 1024;
    std::size_t maxFiles = 3;
};

/// Used by the origin role only.
struct OriginConfig {
    std::string root = "content";  ///< Relative to the working directory.
    /// Sent with every file; tells edges and browsers how long to cache it.
    std::string cacheControl = "public, max-age=60";
};

/// Where an edge fetches content from. Used by the edge role only.
struct UpstreamConfig {
    std::string host = "127.0.0.1";
    std::uint16_t port = 9000;
    std::chrono::milliseconds connectTimeout{3'000};
    /// How long the upstream may send nothing before it is given up.
    std::chrono::milliseconds readTimeout{15'000};
    /// Keep below the upstream's own idle timeout, or it closes them first.
    std::chrono::milliseconds idleTimeout{15'000};
    /// Should exceed the number of simultaneous requests. Otherwise connections are
    /// closed and opened again all the time, and each time blocks a port for
    /// minutes. Those not needed any more are closed after idleTimeout.
    std::size_t maxIdleConnections = 1'000;
};

/// Used by the edge role only.
struct CacheConfig {
    std::size_t memoryBytes = 64 * 1024 * 1024;
    std::string directory;  ///< For the disk tier; empty means memory only.
    std::size_t diskBytes = 1024 * 1024 * 1024;
    /// Larger responses are passed through without being stored.
    std::uint64_t maxObjectBytes = 16 * 1024 * 1024;
    /// How long after expiry a copy may still be used while the origin is down.
    std::chrono::milliseconds staleIfError{3'600'000};
};

/// What applies to requests whose path begins with `pathPrefix`.
struct CacheRule {
    std::string pathPrefix;
    /// How long edges keep a response, whatever the origin says. It cannot make an edge
    /// keep what the origin marked no-store or private. Empty: as the origin says.
    std::optional<std::chrono::seconds> edgeTtl;
    /// Sent to browsers with cached responses. Empty: what the origin says.
    std::optional<std::chrono::seconds> browserTtl;
    bool bypass = false;  ///< Never cached.
};

struct CompressionConfig {
    bool gzip = true;
    bool brotli = true;
    std::size_t minBytes = 512;  ///< For less, the headers outweigh the savings.
};

/// Settings of an edge that can change while it runs.
struct EdgeSettings {
    struct Origin {
        std::string name;
        UpstreamConfig upstream;
    };
    std::vector<Origin> origins;  ///< Never empty. The first that works is used.
    CacheConfig cache;            ///< The directory is not used here.
    /// For responses that do not state a lifetime. Empty: they are not cached.
    std::optional<std::chrono::seconds> defaultTtl;
    std::vector<CacheRule> rules;  ///< The first that matches counts.
    CompressionConfig compression;
};

/// What the administrator wants. Whether an edge works is found out by health checks.
/// Disabled and Maintenance both finish their requests and get no new ones.
enum class EdgeState { Enabled, Disabled, Maintenance };

[[nodiscard]] std::string_view toString(EdgeState state) noexcept;

struct EdgeConfig {
    std::string name;
    std::string host;
    std::uint16_t port = 0;
    unsigned weight = 1;  ///< Share of the requests, for the strategy Weighted only.
    EdgeState state = EdgeState::Enabled;
};

enum class BalancingStrategy { RoundRobin, LeastConnections, Weighted };

struct HealthCheckConfig {
    std::chrono::milliseconds interval{1'000};  ///< Pause between two probes.
    std::chrono::milliseconds timeout{1'000};
    unsigned unhealthyAfter = 3;  ///< Failures in a row before an edge is taken out.
    unsigned healthyAfter = 2;    ///< Successes in a row before it is put back.
    bool enabled = true;  ///< Without it, edges get requests even if they are down.
};

/// How the router talks to the edges.
struct ProxyConfig {
    std::chrono::milliseconds connectTimeout{1'000};
    /// Must exceed the time an edge may take to give up on the origin.
    std::chrono::milliseconds readTimeout{30'000};
    std::chrono::milliseconds idleTimeout{15'000};  ///< Less than the edges' own.
    std::size_t maxIdleConnections = 1'000;         ///< Per edge.
};

/// Applies to each client address separately.
struct RateLimitConfig {
    double requestsPerSecond = 0;  ///< Zero means no limit.
    unsigned burst = 1;            ///< Requests allowed at once after a pause.
};

/// What the router accepts and how it answers.
struct DeliveryConfig {
    std::vector<std::string> domains;  ///< Host names to serve, in lower case. Empty: all.
    std::vector<std::string> allowedMethods;  ///< Empty: all.
    /// Set on every response from an edge, replacing headers of the same name.
    std::vector<std::pair<std::string, std::string>> responseHeaders;
    bool redirectToHttps = false;
};

/// Used by the router role only.
struct RouterConfig {
    BalancingStrategy strategy = BalancingStrategy::RoundRobin;
    std::vector<EdgeConfig> edges;
    HealthCheckConfig healthCheck;
    ProxyConfig proxy;
    RateLimitConfig rateLimit;
    DeliveryConfig delivery;
};

struct NodeConfig {
    Role role = Role::Origin;
    std::string name;
    ServerConfig server;
    LoggingConfig logging;
    /// Where settings received while running are kept for the next start. Empty:
    /// they are forgotten.
    std::string stateFile;
    OriginConfig origin;
    UpstreamConfig upstream;
    CacheConfig cache;
    RouterConfig router;
};

/// Validates a parsed document. Unknown keys are errors, so a typo cannot
/// silently leave a limit at its default.
[[nodiscard]] NodeConfig parseNodeConfig(const nlohmann::json& document);

/// Validates router settings received while running. They look like the "router"
/// section of the file, but without "proxy", which can only be set at the start.
[[nodiscard]] RouterConfig parseRouterSettings(const nlohmann::json& section);

/// The settings that follow from the configuration file.
[[nodiscard]] EdgeSettings edgeSettingsFrom(const NodeConfig& config);

/// Validates edge settings received while running:
/// {"origins": [...], "cache": {...}, "compression": {...}}. What is left out is taken
/// from `defaults`.
[[nodiscard]] EdgeSettings parseEdgeSettings(const nlohmann::json& section,
                                             const EdgeSettings& defaults);

[[nodiscard]] NodeConfig loadNodeConfig(const std::filesystem::path& path);

}  // namespace cdn::common
