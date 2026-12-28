#include "monitoring/admin.hpp"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <utility>

#include <boost/beast/core/string.hpp>
#include <boost/beast/http/empty_body.hpp>
#include <nlohmann/json.hpp>
#include <openssl/crypto.h>
#include <spdlog/fmt/fmt.h>

#include "monitoring/edge_clients.hpp"
#include "monitoring/process_usage.hpp"

namespace cdn::monitoring {
namespace {

namespace asio = boost::asio;
namespace http = network::http;
using network::Reply;
using network::Request;
using network::RequestContext;
using nlohmann::json;

constexpr std::size_t kMinTokenLength = 16;

std::size_t connectionsOf(const MonitoredNode& node) {
    std::size_t total = 0;
    for (const auto& weak : node.httpServers) {
        if (const auto server = weak.lock()) {
            total += server->activeConnections();
        }
    }
    return total;
}

double uptimeOf(const MonitoredNode& node) {
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - node.started).count();
}

std::array<std::pair<const char*, std::uint64_t>, 5> cacheResults(const edge::EdgeStats& stats) {
    return {{{"hit", stats.hits},
             {"miss", stats.misses},
             {"revalidated", stats.revalidated},
             {"stale", stats.stale},
             {"bypass", stats.bypassed}}};
}

/// Writes the Prometheus text format. Label values are node names and fixed
/// words, none of which need escaping.
class MetricsText {
public:
    void begin(std::string_view name, std::string_view type, std::string_view help) {
        name_ = name;
        text_ += fmt::format("# HELP {0} {1}\n# TYPE {0} {2}\n", name, help, type);
    }
    template <class Number>
    void value(std::string_view labels, Number number, std::string_view suffix = "") {
        text_ += labels.empty() ? fmt::format("{}{} {}\n", name_, suffix, number)
                                : fmt::format("{}{}{{{}}} {}\n", name_, suffix, labels, number);
    }
    template <class Number>
    void single(std::string_view name, std::string_view type, std::string_view help,
                Number number) {
        begin(name, type, help);
        value("", number);
    }
    [[nodiscard]] std::string take() { return std::move(text_); }

private:
    std::string name_;
    std::string text_;
};

void writeServer(MetricsText& out, const MonitoredNode& node) {
    const auto stats = node.server.snapshot();
    out.single("cdn_uptime_seconds", "gauge", "Time since the node started.", uptimeOf(node));
    const auto process = processUsage();
    if (process.cpuSeconds) {
        out.single("process_cpu_seconds_total", "counter", "Processor time used.",
                   *process.cpuSeconds);
    }
    if (process.memoryBytes) {
        out.single("process_resident_memory_bytes", "gauge", "Physical memory used.",
                   *process.memoryBytes);
    }
    out.single("cdn_connections", "gauge", "Open client connections.", connectionsOf(node));
    out.begin("cdn_requests_total", "counter", "Requests answered, by status class.");
    for (std::size_t i = 0; i < stats.byClass.size(); ++i) {
        out.value(fmt::format("status=\"{}xx\"", i + 1), stats.byClass[i]);
    }
    out.single("cdn_sent_bytes_total", "counter", "Bytes sent to clients.", stats.bytes);
    out.begin("cdn_request_duration_seconds", "histogram",
              "Time from a complete request to the last byte of its response.");
    std::uint64_t cumulative = 0;
    for (std::size_t i = 0; i < ServerStats::kBounds.size(); ++i) {
        cumulative += stats.buckets[i];
        out.value(fmt::format("le=\"{}\"", ServerStats::kBounds[i]), cumulative, "_bucket");
    }
    out.value("le=\"+Inf\"", stats.requests, "_bucket");
    out.value("", stats.seconds, "_sum");
    out.value("", stats.requests, "_count");
}

void writeCache(MetricsText& out, const MonitoredNode& node) {
    const auto& stats = *node.edgeStats;
    out.begin("cdn_cache_results_total", "counter", "Responses by X-Cache value.");
    for (const auto& [name, count] : cacheResults(stats)) {
        out.value(fmt::format("result=\"{}\"", name), count);
    }
    out.single("cdn_origin_requests_total", "counter", "Requests sent to the origin.",
               stats.originRequests.load());
    out.single("cdn_origin_failures_total", "counter", "Origin requests without a response.",
               stats.originFailures.load());
    const auto usage = node.store->usage();
    out.begin("cdn_cache_bytes", "gauge", "Size of the cache.");
    out.value("tier=\"memory\"", usage.memoryBytes);
    out.value("tier=\"disk\"", usage.diskBytes);
    out.begin("cdn_cache_entries", "gauge", "Responses in the cache.");
    out.value("tier=\"memory\"", usage.memoryEntries);
    out.value("tier=\"disk\"", usage.diskEntries);
}

void writeEdges(MetricsText& out, const router::EdgeList& edges) {
    const auto each = [&](std::string_view name, std::string_view type, std::string_view help,
                          auto read) {
        out.begin(name, type, help);
        for (const auto& edge : edges) {
            out.value(fmt::format("edge=\"{}\"", edge->config().name), read(*edge));
        }
    };
    using router::Edge;
    each("cdn_edge_healthy", "gauge", "1 if the edge is in rotation.",
         [](const Edge& edge) { return edge.healthy() ? 1 : 0; });
    each("cdn_edge_active_requests", "gauge", "Requests in progress on the edge.",
         [](const Edge& edge) { return edge.activeRequests.load(); });
    each("cdn_edge_requests_total", "counter", "Requests sent to the edge.",
         [](const Edge& edge) { return edge.requests.load(); });
    each("cdn_edge_failures_total", "counter", "Edge requests without a response.",
         [](const Edge& edge) { return edge.failures.load(); });
}

json describe(const MonitoredNode& node) {
    const auto stats = node.server.snapshot();
    const auto process = processUsage();
    const auto milliseconds = [](double seconds) {
        return static_cast<double>(static_cast<std::int64_t>(seconds * 1e6)) / 1e3;
    };
    json status{
        {"name", node.name},
        {"role", common::toString(node.role)},
        {"start_id", node.startId},
        {"uptime_seconds", static_cast<std::int64_t>(uptimeOf(node))},
        {"connections", connectionsOf(node)},
        {"requests", stats.requests},
        {"server_errors", stats.byClass[4]},
        {"sent_bytes", stats.bytes},
        // The figures below are counters since the start, for whoever computes rates.
        {"responses", stats.byClass},
        {"latency",
         {{"bounds_seconds", ServerStats::kBounds},
          {"counts", stats.buckets},
          {"sum_seconds", stats.seconds}}},
        {"process",
         {{"cpu_seconds", process.cpuSeconds ? json(*process.cpuSeconds) : json(nullptr)},
          {"memory_bytes", process.memoryBytes ? json(*process.memoryBytes) : json(nullptr)}}},
        {"latency_ms",
         {{"average", milliseconds(stats.requests == 0
                                       ? 0
                                       : stats.seconds / static_cast<double>(stats.requests))},
          {"p50", milliseconds(stats.quantile(0.5))},
          {"p95", milliseconds(stats.quantile(0.95))},
          {"p99", milliseconds(stats.quantile(0.99))}}},
    };
    if (node.edgeStats && node.store) {
        json cache = json::object();
        for (const auto& [name, count] : cacheResults(*node.edgeStats)) {
            cache[name] = count;
        }
        // Answered without the origin, out of all requests that could have been.
        const std::uint64_t served = node.edgeStats->hits + node.edgeStats->stale;
        const std::uint64_t eligible =
            served + node.edgeStats->misses + node.edgeStats->revalidated;
        cache["hit_rate"] =
            eligible == 0 ? json(nullptr)
                          : json(static_cast<double>(served) / static_cast<double>(eligible));
        const auto usage = node.store->usage();
        cache["memory_bytes"] = usage.memoryBytes;
        cache["memory_entries"] = usage.memoryEntries;
        cache["memory_limit_bytes"] = usage.memoryLimit;
        cache["disk_bytes"] = usage.diskBytes;
        cache["disk_limit_bytes"] = usage.diskLimit;
        cache["disk_entries"] = usage.diskEntries;
        status["cache"] = std::move(cache);
        status["origin"] = {{"requests", node.edgeStats->originRequests.load()},
                            {"failures", node.edgeStats->originFailures.load()}};
    }
    if (node.edgeControl) {
        json origins = json::array();
        const auto current = node.edgeControl->snapshot();  // Keeps the list alive.
        for (const auto& origin : current->origins) {
            origins.push_back({{"name", origin->config.name},
                               {"working", !origin->avoided()},
                               {"requests", origin->requests.load()},
                               {"failures", origin->failures.load()}});
        }
        status["origins"] = std::move(origins);
    }
    if (node.runtime) {
        status["config_version"] = node.runtime->version();
    }
    if (node.rateLimiter) {
        status["rate_limited"] = node.rateLimiter->rejected();
    }
    return status;
}

class StatusHandler {
public:
    StatusHandler(std::shared_ptr<const MonitoredNode> node, asio::io_context& context,
                  const std::string& token)
        : clients_(context, token), node_(std::move(node)) {}

    asio::awaitable<Reply> handle(const Request& request) {
        json status = describe(*node_);
        const auto pool = node_->pool ? node_->pool->snapshot() : nullptr;
        for (const auto& edge : pool ? pool->edges : router::EdgeList{}) {
            const bool healthy = edge->healthy();
            json item{{"name", edge->config().name},
                      {"healthy", healthy},
                      {"state", common::toString(edge->state())},
                      {"weight", edge->weight()},
                      {"available", edge->available()},
                      {"active_requests", edge->activeRequests.load()},
                      {"requests", edge->requests.load()},
                      {"failures", edge->failures.load()},
                      {"status", nullptr}};
            if (healthy) {
                const auto answer =
                    co_await clients_.send(edge, http::verb::get, "/cdn/status");
                if (answer.status == 200) {
                    // Null rather than an exception if the edge sent nonsense.
                    auto parsed = json::parse(answer.body, nullptr, false);
                    item["status"] = parsed.is_discarded() ? json(nullptr) : std::move(parsed);
                }
            }
            status["edges"].push_back(std::move(item));
        }
        co_return network::makeJsonReply(request, http::status::ok, status);
    }

private:
    EdgeClients clients_;
    std::shared_ptr<const MonitoredNode> node_;
};

bool isAuthorized(const Request& request, std::string_view token) {
    constexpr std::string_view scheme = "Bearer ";
    std::string_view given = request[http::field::authorization];
    if (request.count(http::field::authorization) != 1 || given.size() < scheme.size() ||
        !boost::beast::iequals(given.substr(0, scheme.size()), scheme)) {
        return false;
    }
    given.remove_prefix(scheme.size());
    // An ordinary comparison would reveal by its duration how much was right.
    return given.size() == token.size() &&
           CRYPTO_memcmp(given.data(), token.data(), token.size()) == 0;
}

}  // namespace

network::Handler makeMetricsHandler(std::shared_ptr<const MonitoredNode> node) {
    return [node = std::move(node)](const Request& request,
                                    const RequestContext&) -> asio::awaitable<Reply> {
        MetricsText out;
        writeServer(out, *node);
        if (node->edgeStats && node->store) {
            writeCache(out, *node);
        }
        if (node->pool) {
            writeEdges(out, node->pool->snapshot()->edges);
        }
        if (node->rateLimiter) {
            out.single("cdn_rate_limited_total", "counter", "Requests refused with 429.",
                       node->rateLimiter->rejected());
        }
        co_return network::makeTextReply(request, http::status::ok,
                                         "text/plain; version=0.0.4; charset=utf-8", out.take());
    };
}

network::Handler makeStatusHandler(std::shared_ptr<const MonitoredNode> node,
                                   asio::io_context& context, const std::string& token) {
    const auto handler = std::make_shared<StatusHandler>(std::move(node), context, token);
    return [handler](const Request& request, const RequestContext&) {
        return handler->handle(request);
    };
}

network::Handler requireToken(std::string token, network::Handler handler) {
    return [token = std::move(token), handler = std::move(handler)](
               const Request& request, const RequestContext& context) -> asio::awaitable<Reply> {
        if (token.empty()) {
            co_return network::makeErrorReply(request, http::status::forbidden,
                                              "administration is disabled");
        }
        if (isAuthorized(request, token)) {
            co_return co_await handler(request, context);
        }
        http::response<http::empty_body> response{http::status::unauthorized, request.version()};
        response.set(http::field::server, "cdn");
        response.set(http::field::www_authenticate, "Bearer");
        response.content_length(0);
        response.keep_alive(request.keep_alive());
        co_return response;
    };
}

std::string adminTokenFromEnvironment() {
    const char* const value = std::getenv("CDN_ADMIN_TOKEN");
    std::string token = value ? value : "";
    if (!token.empty() && (token.size() < kMinTokenLength ||
                           !std::ranges::all_of(token, [](char c) { return c > ' ' && c < 0x7F; }))) {
        throw common::ConfigError(
            "CDN_ADMIN_TOKEN must have at least 16 printable characters and no spaces");
    }
    return token;
}

bool isInternalPath(std::string_view path) {
    return path == "/health" || path == "/metrics" || path == "/cache/purge" ||
           path.starts_with(kInternalPrefix);
}

}  // namespace cdn::monitoring
