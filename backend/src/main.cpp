#include <chrono>
#include <csignal>
#include <exception>
#include <filesystem>
#include <iostream>
#include <memory>
#include <optional>
#include <span>
#include <string_view>

#include <boost/asio/awaitable.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/detached.hpp>
#include <boost/asio/experimental/awaitable_operators.hpp>
#include <boost/asio/signal_set.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/strand.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <nlohmann/json.hpp>

#include "cache/cache_store.hpp"
#include "common/config.hpp"
#include "common/logger.hpp"
#include "control/runtime_config.hpp"
#include "edge/edge_control.hpp"
#include "edge/edge_handler.hpp"
#include "monitoring/admin.hpp"
#include "monitoring/health.hpp"
#include "monitoring/log_buffer.hpp"
#include "monitoring/objects.hpp"
#include "monitoring/purge.hpp"
#include "network/endpoint_dispatcher.hpp"
#include "network/http_server.hpp"
#include "network/io_thread_pool.hpp"
#include "network/upstream_client.hpp"
#include "network/tls.hpp"
#include "origin/static_file_handler.hpp"
#include "proxy/proxy_handler.hpp"
#include "router/delivery.hpp"
#include "router/health_checker.hpp"
#include "router/edge_pool.hpp"
#include "router/rate_limiter.hpp"

namespace {

namespace asio = boost::asio;
using namespace cdn;

constexpr std::chrono::seconds kLogFlushInterval{1};
constexpr std::string_view kUsage = "Usage: cdn_node --config <file.json>\n";

std::optional<std::filesystem::path> parseArguments(std::span<char*> arguments) {
    if (arguments.size() == 3 && std::string_view{arguments[1]} == "--config") {
        return std::filesystem::path{arguments[2]};
    }
    return std::nullopt;
}

/// Writes buffered log lines out regularly. Flushing on every line would cost a
/// system call per request; never flushing would hide recent activity.
asio::awaitable<void> flushLogs(common::LoggerPtr logger) {
    asio::steady_timer timer(co_await asio::this_coro::executor);
    while (true) {
        timer.expires_after(kLogFlushInterval);
        co_await timer.async_wait(asio::use_awaitable);
        logger->flush();
    }
}

/// First signal: drain and exit. Second signal: exit at once.
asio::awaitable<void> stopOnSignal(std::shared_ptr<network::HttpServer> server,
                                   std::shared_ptr<network::HttpServer> tlsServer,
                                   network::IoThreadPool& pool) {
    using namespace asio::experimental::awaitable_operators;
    asio::signal_set signals(co_await asio::this_coro::executor, SIGINT, SIGTERM);
#ifdef SIGBREAK
    signals.add(SIGBREAK);
#endif
    co_await signals.async_wait(asio::use_awaitable);
    if (tlsServer) {
        co_await ((server->shutdown() && tlsServer->shutdown()) ||
                  signals.async_wait(asio::use_awaitable));
    } else {
        co_await (server->shutdown() || signals.async_wait(asio::use_awaitable));
    }
    pool.stop();
}

void runNode(const common::NodeConfig& config) {
    const auto logger = common::createLogger(config.name, config.logging);
    const auto logs = std::make_shared<monitoring::LogBuffer>();
    logger->sinks().push_back(monitoring::makeLogBufferSink(logs));
    logger->info("starting {} node with {} I/O thread(s)", common::toString(config.role),
                 config.server.threads);

    // Declared first so that it is destroyed last: handlers may own connections.
    network::IoThreadPool pool(config.server.threads, logger);
    const auto node = std::make_shared<monitoring::MonitoredNode>();
    std::shared_ptr<control::RuntimeConfig> runtime;
    node->role = config.role;
    node->name = config.name;
    const auto dispatcher = std::make_shared<network::EndpointDispatcher>();
    dispatcher->add(network::http::verb::get, "/health", monitoring::makeHealthHandler(config));
    // On a router this also keeps visitors away from these addresses of the edges.
    dispatcher->reserve(std::string{monitoring::kInternalPrefix});
    if (config.role == common::Role::Origin) {
        dispatcher->setFallback(origin::makeStaticFileHandler(config.origin));
        logger->info("serving files from {}", config.origin.root);
    } else if (config.role == common::Role::Edge) {
        node->store = std::make_shared<cache::CacheStore>(config.cache, logger);
        node->edgeStats = std::make_shared<edge::EdgeStats>();
        const auto defaults = common::edgeSettingsFrom(config);
        const auto edgeControl = std::make_shared<edge::EdgeControl>(pool.context(), defaults, logger);
        node->edgeControl = edgeControl;
        runtime = std::make_shared<control::RuntimeConfig>(
            "edge", config.stateFile,
            [edgeControl, store = node->store, defaults](const nlohmann::json& section) {
                const auto settings = common::parseEdgeSettings(section, defaults);
                store->configure(settings.cache);
                edgeControl->apply(settings);
            },
            logger);
        runtime->restore();
        dispatcher->setFallback(
            edge::makeEdgeHandler(config.name, edgeControl, node->store, node->edgeStats, logger));
        const auto current = edgeControl->snapshot();
        for (const auto& origin : current->origins) {
            logger->info("fetching from {} at {}:{}", origin->config.name,
                         origin->config.upstream.host, origin->config.upstream.port);
        }
    } else if (config.role == common::Role::Router) {
        const auto edges = std::make_shared<router::EdgePool>(config.router);
        node->pool = edges;
        node->rateLimiter = std::make_shared<router::RateLimiter>(config.router.rateLimit);
        const auto tlsPort = config.server.tls ? std::optional(config.server.tls->port)
                                               : std::nullopt;
        runtime = std::make_shared<control::RuntimeConfig>(
            "router", config.stateFile,
            [edges, limiter = node->rateLimiter, tlsPort](const nlohmann::json& section) {
                const auto settings = common::parseRouterSettings(section);
                if (settings.delivery.redirectToHttps && !tlsPort) {
                    throw common::ConfigError(
                        "'router.delivery.redirect_to_https' needs 'server.tls'");
                }
                edges->apply(settings);
                limiter->configure(settings.rateLimit);
            },
            logger);
        runtime->restore();
        auto proxy = proxy::makeProxyHandler(config.name, pool.context(), edges,
                                             config.router.proxy, logger);
        dispatcher->setFallback(router::limitRate(
            node->rateLimiter, router::applyDeliveryRules(edges, tlsPort, std::move(proxy))));
        router::startHealthChecks(pool.context(), edges, logger);
    }
    node->runtime = runtime;
    const auto token = monitoring::adminTokenFromEnvironment();
    if (token.empty()) {
        logger->warn("CDN_ADMIN_TOKEN is not set; /metrics, /cdn/status and /cache/purge are disabled");
    }
    dispatcher->add(network::http::verb::get, "/metrics",
                    monitoring::requireToken(token, monitoring::makeMetricsHandler(node)));
    dispatcher->add(
        network::http::verb::get, "/cdn/status",
        monitoring::requireToken(token,
                                 monitoring::makeStatusHandler(node, pool.context(), token)));
    dispatcher->add(network::http::verb::get, "/cdn/logs",
                    monitoring::requireToken(token, monitoring::makeLogsHandler(logs)));
    if (node->store) {
        dispatcher->add(
            network::http::verb::get, "/cdn/cache/objects",
            monitoring::requireToken(token, monitoring::makeObjectsHandler(node->store)));
    }
    if (runtime) {
        dispatcher->add(network::http::verb::put, "/cdn/config",
                        monitoring::requireToken(token, control::makeConfigHandler(runtime)));
    }
    if (node->store || node->pool) {
        auto purge = node->store ? monitoring::makePurgeHandler(node->store)
                                 : monitoring::makePurgeFanOutHandler(node->pool, pool.context(),
                                                                      token);
        dispatcher->add(network::http::verb::post, "/cache/purge",
                        monitoring::requireToken(token, std::move(purge)));
    }

    const network::Handler handler =
        [dispatcher](const network::Request& request, const network::RequestContext& context) {
            return dispatcher->dispatch(request, context);
        };
    const network::HttpServer::Observer observer =
        [node, logs](const network::HttpServer::Served& served) {
            const auto& request = served.request;
            // Probes and monitoring would distort the picture of real traffic.
            if (monitoring::isInternalPath(network::pathOf(request.target()))) {
                return;
            }
            node->server.record(served.status, served.bytes, served.elapsed);
            logs->add(monitoring::AccessRecord{
                std::chrono::system_clock::now(),
                served.context.remote.address().to_string(),
                std::string{std::string_view{request.method_string()}},
                cache::cacheUrl(request),
                served.status,
                served.bytes,
                std::chrono::duration<double, std::milli>(served.elapsed).count(),
                served.cacheResult});
        };
    const auto server =
        network::HttpServer::create(pool.context(), config.server, handler, logger, observer);
    node->httpServers.push_back(server);
    std::shared_ptr<network::HttpServer> tlsServer;
    if (const auto& tls = config.server.tls) {
        auto secure = config.server;
        secure.port = tls->port;
        tlsServer = network::HttpServer::create(pool.context(), secure, handler, logger, observer,
                                                network::makeTlsContext(*tls));
        node->httpServers.push_back(tlsServer);
    }
    server->start();
    if (tlsServer) {
        tlsServer->start();
    }
    asio::co_spawn(asio::make_strand(pool.context()), stopOnSignal(server, tlsServer, pool),
                   asio::detached);
    asio::co_spawn(pool.context(), flushLogs(logger), asio::detached);
    pool.join();
    if (node->store) {
        node->store->close();  // Its results are delivered through the pool's context.
    }
    logger->info("stopped");
}

}  // namespace

int main(int argc, char* argv[]) {
    const std::span arguments(argv, static_cast<std::size_t>(argc));
    if (argc == 2 && std::string_view{arguments[1]} == "--help") {
        std::cout << kUsage;
        return 0;
    }
    const auto configPath = parseArguments(arguments);
    if (!configPath) {
        std::cerr << kUsage;
        return 2;
    }
    try {
        runNode(common::loadNodeConfig(*configPath));
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "fatal: " << error.what() << '\n';
        return 1;
    }
}
