#include "common/config.hpp"

#include <algorithm>
#include <array>
#include <fstream>
#include <initializer_list>
#include <concepts>
#include <limits>
#include <optional>

#include <nlohmann/json.hpp>

namespace cdn::common {
namespace {

using nlohmann::json;

constexpr std::int64_t kMaxTimeoutMs = 3'600'000;

/// Reads typed values from one JSON object, reporting errors by full key path.
class ObjectReader {
public:
    ObjectReader(const json& object, std::string path, std::initializer_list<std::string_view> known)
        : object_(object), path_(std::move(path)) {
        if (!object_.is_object()) {
            throw ConfigError((path_.empty() ? "configuration" : path_) + " must be a JSON object");
        }
        for (const auto& item : object_.items()) {
            if (std::ranges::find(known, std::string_view{item.key()}) == known.end()) {
                throw ConfigError("unknown configuration key '" + qualified(item.key()) + "'");
            }
        }
    }

    [[nodiscard]] std::string requiredString(const char* key) const {
        const auto it = object_.find(key);
        if (it == object_.end()) {
            throw ConfigError("missing configuration key '" + qualified(key) + "'");
        }
        auto value = asString(*it, key);
        if (value.empty()) {
            throw ConfigError("'" + qualified(key) + "' must not be empty");
        }
        return value;
    }

    void read(const char* key, std::string& target) const {
        if (const auto it = object_.find(key); it != object_.end()) {
            target = asString(*it, key);
        }
    }

    void read(const char* key, bool& target) const {
        if (const auto it = object_.find(key); it != object_.end()) {
            if (!it->is_boolean()) {
                throw ConfigError("'" + qualified(key) + "' must be true or false");
            }
            target = it->get<bool>();
        }
    }

    template <std::integral T>
    void read(const char* key, T& target, std::int64_t min, std::int64_t max) const {
        if (const auto value = integer(key, min, max)) {
            target = static_cast<T>(*value);
        }
    }

    void read(const char* key, std::chrono::milliseconds& target) const {
        if (const auto value = integer(key, 1, kMaxTimeoutMs)) {
            target = std::chrono::milliseconds{*value};
        }
    }

private:
    [[nodiscard]] std::string qualified(std::string_view key) const {
        return path_.empty() ? std::string{key} : path_ + "." + std::string{key};
    }

    [[nodiscard]] std::string asString(const json& value, const char* key) const {
        if (!value.is_string()) {
            throw ConfigError("'" + qualified(key) + "' must be a string");
        }
        return value.get<std::string>();
    }

    [[nodiscard]] std::optional<std::int64_t> integer(const char* key, std::int64_t min,
                                                      std::int64_t max) const {
        const auto it = object_.find(key);
        if (it == object_.end()) {
            return std::nullopt;
        }
        // json::get<T>() truncates silently, so range-check before narrowing.
        const bool representable =
            it->is_number_integer() &&
            (!it->is_number_unsigned() ||
             it->get<std::uint64_t>() <=
                 static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()));
        if (representable) {
            const auto value = it->get<std::int64_t>();
            if (value >= min && value <= max) {
                return value;
            }
        }
        throw ConfigError("'" + qualified(key) + "' must be an integer from " +
                          std::to_string(min) + " to " + std::to_string(max));
    }

    const json& object_;
    std::string path_;
};

Role parseRole(const std::string& text) {
    for (const Role role : {Role::Origin, Role::Edge, Role::Router}) {
        if (text == toString(role)) {
            return role;
        }
    }
    throw ConfigError("'role' must be origin, edge or router");
}

TlsConfig parseTls(const json& object) {
    const ObjectReader reader(object, "server.tls", {"port", "certificate", "private_key"});
    TlsConfig config;
    reader.read("port", config.port, 1, 65'535);
    config.certificate = reader.requiredString("certificate");
    config.privateKey = reader.requiredString("private_key");
    return config;
}

ServerConfig parseServer(const json& object) {
    const ObjectReader reader(object, "server",
                              {"address", "port", "threads", "max_connections",
                               "max_connections_per_client", "max_header_bytes", "max_body_bytes",
                               "idle_timeout_ms", "request_timeout_ms",
                               "write_timeout_ms", "drain_timeout_ms", "tls"});
    ServerConfig config;
    reader.read("address", config.address);
    reader.read("port", config.port, 1, 65'535);
    reader.read("threads", config.threads, 1, 256);
    reader.read("max_connections", config.maxConnections, 1, 1'000'000);
    reader.read("max_connections_per_client", config.maxConnectionsPerClient, 0, 1'000'000);
    reader.read("max_header_bytes", config.maxHeaderBytes, 256, 1024 * 1024);
    reader.read("max_body_bytes", config.maxBodyBytes, 0, 1024LL * 1024 * 1024);
    reader.read("idle_timeout_ms", config.idleTimeout);
    reader.read("request_timeout_ms", config.requestTimeout);
    reader.read("write_timeout_ms", config.writeTimeout);
    reader.read("drain_timeout_ms", config.drainTimeout);
    if (const auto it = object.find("tls"); it != object.end()) {
        config.tls = parseTls(*it);
        if (config.tls->port == config.port) {
            throw ConfigError("'server.tls.port' must differ from 'server.port'");
        }
    }
    return config;
}

LoggingConfig parseLogging(const json& object) {
    const ObjectReader reader(object, "logging", {"level", "file", "max_file_bytes", "max_files"});
    LoggingConfig config;
    reader.read("level", config.level);
    reader.read("file", config.file);
    reader.read("max_file_bytes", config.maxFileBytes, 1024, 1024LL * 1024 * 1024);
    reader.read("max_files", config.maxFiles, 1, 1000);

    constexpr std::array<std::string_view, 7> levels{"trace", "debug",    "info", "warn",
                                                     "error", "critical", "off"};
    if (std::ranges::find(levels, config.level) == levels.end()) {
        throw ConfigError(
            "'logging.level' must be trace, debug, info, warn, error, critical or off");
    }
    return config;
}

OriginConfig parseOrigin(const json& object) {
    const ObjectReader reader(object, "origin", {"root", "cache_control"});
    OriginConfig config;
    reader.read("root", config.root);
    reader.read("cache_control", config.cacheControl);
    if (config.root.empty()) {
        throw ConfigError("'origin.root' must not be empty");
    }
    // A line break here would inject headers into every response.
    if (std::ranges::any_of(config.cacheControl, [](char c) { return c < 0x20 || c > 0x7E; })) {
        throw ConfigError("'origin.cache_control' must be printable ASCII");
    }
    return config;
}

UpstreamConfig parseUpstream(const json& object) {
    const ObjectReader reader(object, "upstream",
                              {"host", "port", "connect_timeout_ms", "read_timeout_ms",
                               "idle_timeout_ms", "max_idle_connections"});
    UpstreamConfig config;
    reader.read("host", config.host);
    reader.read("port", config.port, 1, 65'535);
    reader.read("connect_timeout_ms", config.connectTimeout);
    reader.read("read_timeout_ms", config.readTimeout);
    reader.read("idle_timeout_ms", config.idleTimeout);
    reader.read("max_idle_connections", config.maxIdleConnections, 0, 10'000);
    if (config.host.empty()) {
        throw ConfigError("'upstream.host' must not be empty");
    }
    return config;
}

CacheConfig parseCache(const json& object) {
    constexpr std::int64_t maxTierBytes = 1LL << 40;
    const ObjectReader reader(object, "cache",
                              {"memory_bytes", "directory", "disk_bytes", "max_object_bytes",
                               "stale_if_error_ms"});
    CacheConfig config;
    reader.read("memory_bytes", config.memoryBytes, 0, maxTierBytes);
    reader.read("directory", config.directory);
    reader.read("disk_bytes", config.diskBytes, 0, maxTierBytes);
    // Objects are held in memory while they are fetched, hence the lower limit.
    reader.read("max_object_bytes", config.maxObjectBytes, 0, 1LL << 30);
    reader.read("stale_if_error_ms", config.staleIfError);
    return config;
}

/// The name is sent in the Via header, which allows only these characters.
bool isValidName(std::string_view name) {
    return std::ranges::all_of(name, [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
               c == '-' || c == '_' || c == '.';
    });
}

/// A host name or an IP address, without port or brackets.
bool isValidHost(std::string_view host) {
    return std::ranges::all_of(host, [](char c) { return c == ':' || isValidName({&c, 1}); });
}

HealthCheckConfig parseHealthCheck(const json& object) {
    const ObjectReader reader(object, "router.health_check",
                              {"interval_ms", "timeout_ms", "unhealthy_after", "healthy_after",
                               "enabled"});
    HealthCheckConfig config;
    reader.read("interval_ms", config.interval);
    reader.read("timeout_ms", config.timeout);
    reader.read("unhealthy_after", config.unhealthyAfter, 1, 1000);
    reader.read("healthy_after", config.healthyAfter, 1, 1000);
    reader.read("enabled", config.enabled);
    return config;
}

ProxyConfig parseProxy(const json& object) {
    const ObjectReader reader(
        object, "router.proxy",
        {"connect_timeout_ms", "read_timeout_ms", "idle_timeout_ms", "max_idle_connections"});
    ProxyConfig config;
    reader.read("connect_timeout_ms", config.connectTimeout);
    reader.read("read_timeout_ms", config.readTimeout);
    reader.read("idle_timeout_ms", config.idleTimeout);
    reader.read("max_idle_connections", config.maxIdleConnections, 0, 10'000);
    return config;
}

RateLimitConfig parseRateLimit(const json& object) {
    const ObjectReader reader(object, "router.rate_limit", {"requests_per_second", "burst"});
    RateLimitConfig config;
    unsigned rate = 0;
    reader.read("requests_per_second", rate, 0, 1'000'000);
    config.requestsPerSecond = rate;
    config.burst = std::max(rate, 1U);
    reader.read("burst", config.burst, 1, 1'000'000);
    return config;
}

/// Characters allowed in a method or a header name (RFC 9110).
bool isToken(std::string_view text) {
    return !text.empty() && std::ranges::all_of(text, [](char c) {
        return isValidName({&c, 1}) || std::string_view{"!#$%&'*+^`|~"}.find(c) !=
                                           std::string_view::npos;
    });
}

std::string inLowerCase(std::string text) {
    std::ranges::transform(text, text.begin(), [](char c) {
        return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
    });
    return text;
}

/// The strings of the array `key`, or none if it is absent.
std::vector<std::string> readStrings(const json& object, const char* key,
                                     const std::string& path) {
    std::vector<std::string> strings;
    const auto it = object.find(key);
    if (it == object.end()) {
        return strings;
    }
    if (!it->is_array() ||
        !std::ranges::all_of(*it, [](const json& item) { return item.is_string(); })) {
        throw ConfigError("'" + path + "." + key + "' must be a list of strings");
    }
    return it->get<std::vector<std::string>>();
}

/// These describe the message or the connection; changing them would break it.
bool isReservedHeader(const std::string& name) {
    constexpr std::array<std::string_view, 14> reserved{
        "connection", "content-encoding", "content-length", "content-range", "date",
        "host", "keep-alive", "te", "trailer", "transfer-encoding", "upgrade", "vary", "via",
        "x-cache"};
    return std::ranges::find(reserved, inLowerCase(name)) != reserved.end();
}

DeliveryConfig parseDelivery(const json& object) {
    const std::string path = "router.delivery";
    const ObjectReader reader(object, path, {"domains", "allowed_methods", "response_headers",
                                             "redirect_to_https"});
    DeliveryConfig config;
    for (auto& domain : readStrings(object, "domains", path)) {
        if (domain.empty() || !isValidHost(domain)) {
            throw ConfigError("'router.delivery.domains' contains an invalid host name");
        }
        config.domains.push_back(inLowerCase(std::move(domain)));
    }
    config.allowedMethods = readStrings(object, "allowed_methods", path);
    if (!std::ranges::all_of(config.allowedMethods, isToken)) {
        throw ConfigError("'router.delivery.allowed_methods' contains an invalid method");
    }
    if (const auto it = object.find("response_headers"); it != object.end()) {
        if (!it->is_array() || it->size() > 50) {
            throw ConfigError("'router.delivery.response_headers' must be a list of up to 50");
        }
        for (const auto& item : *it) {
            const ObjectReader header(item, path + ".response_headers", {"name", "value"});
            auto name = header.requiredString("name");
            std::string value;
            header.read("value", value);
            // A line break in the value would allow to add any other header.
            if (!isToken(name) || isReservedHeader(name) || value.size() > 1024 ||
                std::ranges::any_of(value, [](char c) { return c < 0x20 || c > 0x7E; })) {
                throw ConfigError("'router.delivery.response_headers' cannot set " + name);
            }
            config.responseHeaders.emplace_back(std::move(name), std::move(value));
        }
    }
    reader.read("redirect_to_https", config.redirectToHttps);
    return config;
}

EdgeState parseEdgeState(const std::string& text, const std::string& path) {
    for (const auto state : {EdgeState::Enabled, EdgeState::Disabled, EdgeState::Maintenance}) {
        if (text == toString(state)) {
            return state;
        }
    }
    throw ConfigError("'" + path + ".state' must be enabled, disabled or maintenance");
}

RouterConfig parseRouter(const json& object) {
    const ObjectReader reader(object, "router", {"strategy", "edges", "health_check", "proxy",
                                                "rate_limit", "delivery"});
    RouterConfig config;
    std::string strategy = "round_robin";
    reader.read("strategy", strategy);
    if (strategy == "least_connections") {
        config.strategy = BalancingStrategy::LeastConnections;
    } else if (strategy == "weighted") {
        config.strategy = BalancingStrategy::Weighted;
    } else if (strategy != "round_robin") {
        throw ConfigError("'router.strategy' must be round_robin, least_connections or weighted");
    }
    if (const auto it = object.find("health_check"); it != object.end()) {
        config.healthCheck = parseHealthCheck(*it);
    }
    if (const auto it = object.find("proxy"); it != object.end()) {
        config.proxy = parseProxy(*it);
    }
    if (const auto it = object.find("rate_limit"); it != object.end()) {
        config.rateLimit = parseRateLimit(*it);
    }
    if (const auto it = object.find("delivery"); it != object.end()) {
        config.delivery = parseDelivery(*it);
    }

    const auto edges = object.find("edges");
    if (edges == object.end() || !edges->is_array() || edges->empty()) {
        throw ConfigError("'router.edges' must list at least one edge");
    }
    for (const auto& item : *edges) {
        const auto path = "router.edges[" + std::to_string(config.edges.size()) + "]";
        const ObjectReader edgeReader(item, path, {"name", "host", "port", "weight", "state"});
        EdgeConfig edge;
        edge.name = edgeReader.requiredString("name");
        edge.host = edgeReader.requiredString("host");
        edgeReader.read("port", edge.port, 1, 65'535);
        edgeReader.read("weight", edge.weight, 1, 100);
        std::string state{toString(EdgeState::Enabled)};
        edgeReader.read("state", state);
        edge.state = parseEdgeState(state, path);
        if (edge.port == 0) {
            throw ConfigError("missing configuration key '" + path + ".port'");
        }
        if (!isValidName(edge.name) || !isValidHost(edge.host)) {
            throw ConfigError("'" + path + "' has an invalid name or host");
        }
        if (std::ranges::find(config.edges, edge.name, &EdgeConfig::name) != config.edges.end()) {
            throw ConfigError("'router.edges' contains the name " + edge.name + " twice");
        }
        config.edges.push_back(std::move(edge));
    }
    return config;
}

}  // namespace

std::string_view toString(Role role) noexcept {
    switch (role) {
        case Role::Origin: return "origin";
        case Role::Edge: return "edge";
        case Role::Router: return "router";
    }
    return "unknown";
}

std::string_view toString(EdgeState state) noexcept {
    switch (state) {
        case EdgeState::Enabled: return "enabled";
        case EdgeState::Disabled: return "disabled";
        case EdgeState::Maintenance: return "maintenance";
    }
    return "unknown";
}

RouterConfig parseRouterSettings(const json& section) {
    if (section.is_object() && section.contains("proxy")) {
        throw ConfigError("'router.proxy' can only be set in the configuration file");
    }
    return parseRouter(section);
}

EdgeSettings edgeSettingsFrom(const NodeConfig& config) {
    EdgeSettings settings;
    settings.origins.push_back({"origin", config.upstream});
    settings.cache = config.cache;
    return settings;
}

EdgeSettings parseEdgeSettings(const json& section, const EdgeSettings& defaults) {
    constexpr std::int64_t year = 31'536'000;
    const ObjectReader reader(section, "edge", {"origins", "cache", "compression"});
    EdgeSettings settings = defaults;
    if (const auto it = section.find("origins"); it != section.end()) {
        if (!it->is_array() || it->empty() || it->size() > 100) {
            throw ConfigError("'edge.origins' must be a list of 1 to 100 origins");
        }
        settings.origins.clear();
        for (const auto& item : *it) {
            const auto path = "edge.origins[" + std::to_string(settings.origins.size()) + "]";
            const ObjectReader origin(item, path, {"name", "host", "port", "connect_timeout_ms",
                                                   "read_timeout_ms"});
            EdgeSettings::Origin parsed{origin.requiredString("name"),
                                        defaults.origins.front().upstream};
            parsed.upstream.host = origin.requiredString("host");
            parsed.upstream.port = 0;
            origin.read("port", parsed.upstream.port, 1, 65'535);
            origin.read("connect_timeout_ms", parsed.upstream.connectTimeout);
            origin.read("read_timeout_ms", parsed.upstream.readTimeout);
            if (parsed.upstream.port == 0) {
                throw ConfigError("missing configuration key '" + path + ".port'");
            }
            if (!isValidName(parsed.name) || !isValidHost(parsed.upstream.host)) {
                throw ConfigError("'" + path + "' has an invalid name or host");
            }
            if (std::ranges::find(settings.origins, parsed.name, &EdgeSettings::Origin::name) !=
                settings.origins.end()) {
                throw ConfigError("'edge.origins' contains the name " + parsed.name + " twice");
            }
            settings.origins.push_back(std::move(parsed));
        }
    }
    const auto seconds = [](const ObjectReader& from, const json& object, const char* key,
                            std::optional<std::chrono::seconds>& target) {
        if (const auto it = object.find(key); it != object.end()) {
            target.reset();
            if (!it->is_null()) {
                std::int64_t value = 0;
                from.read(key, value, 0, year);
                target = std::chrono::seconds{value};
            }
        }
    };
    if (const auto it = section.find("cache"); it != section.end()) {
        constexpr std::int64_t maxTierBytes = 1LL << 40;
        const ObjectReader cache(*it, "edge.cache",
                                 {"memory_bytes", "disk_bytes", "max_object_bytes",
                                  "stale_if_error_ms", "default_ttl_seconds", "rules"});
        cache.read("memory_bytes", settings.cache.memoryBytes, 0, maxTierBytes);
        cache.read("disk_bytes", settings.cache.diskBytes, 0, maxTierBytes);
        cache.read("max_object_bytes", settings.cache.maxObjectBytes, 0, 1LL << 30);
        cache.read("stale_if_error_ms", settings.cache.staleIfError);
        seconds(cache, *it, "default_ttl_seconds", settings.defaultTtl);
        if (const auto rules = it->find("rules"); rules != it->end()) {
            if (!rules->is_array() || rules->size() > 100) {
                throw ConfigError("'edge.cache.rules' must be a list of up to 100 rules");
            }
            settings.rules.clear();
            for (const auto& item : *rules) {
                const auto path =
                    "edge.cache.rules[" + std::to_string(settings.rules.size()) + "]";
                const ObjectReader rule(item, path, {"path_prefix", "edge_ttl_seconds",
                                                     "browser_ttl_seconds", "bypass"});
                CacheRule parsed;
                parsed.pathPrefix = rule.requiredString("path_prefix");
                if (!parsed.pathPrefix.starts_with('/')) {
                    throw ConfigError("'" + path + ".path_prefix' must begin with /");
                }
                seconds(rule, item, "edge_ttl_seconds", parsed.edgeTtl);
                seconds(rule, item, "browser_ttl_seconds", parsed.browserTtl);
                rule.read("bypass", parsed.bypass);
                settings.rules.push_back(std::move(parsed));
            }
        }
    }
    if (const auto it = section.find("compression"); it != section.end()) {
        const ObjectReader compression(*it, "edge.compression", {"gzip", "brotli", "min_bytes"});
        compression.read("gzip", settings.compression.gzip);
        compression.read("brotli", settings.compression.brotli);
        compression.read("min_bytes", settings.compression.minBytes, 1, 4 * 1024 * 1024);
    }
    return settings;
}

NodeConfig parseNodeConfig(const json& document) {
    const ObjectReader reader(document, "", {"role", "name", "server", "logging", "origin", "upstream", "cache", "router",
                                             "state_file"});
    NodeConfig config;
    reader.read("state_file", config.stateFile);
    config.role = parseRole(reader.requiredString("role"));
    config.name = reader.requiredString("name");
    if (!isValidName(config.name)) {
        throw ConfigError("'name' may contain only letters, digits, '-', '_' and '.'");
    }
    if (const auto it = document.find("server"); it != document.end()) {
        config.server = parseServer(*it);
    }
    if (const auto it = document.find("logging"); it != document.end()) {
        config.logging = parseLogging(*it);
    }
    if (const auto it = document.find("origin"); it != document.end()) {
        if (config.role != Role::Origin) {
            throw ConfigError("'origin' settings are only valid when role is origin");
        }
        config.origin = parseOrigin(*it);
    }
    if (const auto it = document.find("upstream"); it != document.end()) {
        if (config.role != Role::Edge) {
            throw ConfigError("'upstream' settings are only valid when role is edge");
        }
        config.upstream = parseUpstream(*it);
    }
    if (const auto it = document.find("cache"); it != document.end()) {
        if (config.role != Role::Edge) {
            throw ConfigError("'cache' settings are only valid when role is edge");
        }
        config.cache = parseCache(*it);
    }
    if (const auto it = document.find("router"); it != document.end()) {
        if (config.role != Role::Router) {
            throw ConfigError("'router' settings are only valid when role is router");
        }
        config.router = parseRouter(*it);
    } else if (config.role == Role::Router) {
        throw ConfigError("missing configuration key 'router'");
    }
    return config;
}

NodeConfig loadNodeConfig(const std::filesystem::path& path) {
    std::ifstream file(path);
    if (!file) {
        throw ConfigError("cannot open configuration file " + path.string());
    }
    try {
        return parseNodeConfig(json::parse(file));
    } catch (const json::exception& error) {
        throw ConfigError(path.string() + ": " + error.what());
    } catch (const ConfigError& error) {
        throw ConfigError(path.string() + ": " + error.what());
    }
}

}  // namespace cdn::common
