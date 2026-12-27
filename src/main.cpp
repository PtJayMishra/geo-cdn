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

#include "cache/cache_store.hpp"
#include "common/config.hpp"
#include "common/logger.hpp"
#include "edge/edge_handler.hpp"
#include "monitoring/admin.hpp"
#include "monitoring/health.hpp"
#include "monitoring/purge.hpp"
#include "network/endpoint_dispatcher.hpp"
#include "network/http_server.hpp"
#include "network/io_thread_pool.hpp"
#include "network/upstream_client.hpp"
#include "network/tls.hpp"
#include "origin/static_file_handler.hpp"
#include "proxy/proxy_handler.hpp"
#include "router/health_checker.hpp"
#include "router/load_balancer.hpp"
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
    logger->info("starting {} node with {} I/O thread(s)", common::toString(config.role),
                 config.server.threads);

    // Declared first so that it is destroyed last: handlers may own connections.
    network::IoThreadPool pool(config.server.threads, logger);
    const auto node = std::make_shared<monitoring::MonitoredNode>();
    node->role = config.role;
    node->name = config.name;
    const auto dispatcher = std::make_shared<network::EndpointDispatcher>();
    dispatcher->add(network::http::verb::get, "/health", monitoring::makeHealthHandler(config));
    if (config.role == common::Role::Origin) {
        dispatcher->setFallback(origin::makeStaticFileHandler(config.origin));
        logger->info("serving files from {}", config.origin.root);
    } else if (config.role == common::Role::Edge) {
        node->store = std::make_shared<cache::CacheStore>(config.cache, logger);
        node->edgeStats = std::make_shared<edge::EdgeStats>();
        dispatcher->setFallback(edge::makeEdgeHandler(
            config.name, network::UpstreamClient::create(pool.context(), config.upstream),
            node->store, config.cache, node->edgeStats, logger));
        logger->info("fetching from origin {}:{}", config.upstream.host, config.upstream.port);
    } else if (config.role == common::Role::Router) {
        node->edges = router::makeEdges(config.router);
        node->rateLimiter = std::make_shared<router::RateLimiter>(config.router.rateLimit);
        auto proxy = proxy::makeProxyHandler(
            config.name, pool.context(), node->edges,
            std::make_shared<router::LoadBalancer>(config.router.strategy, node->edges),
            config.router.proxy, logger);
        dispatcher->setFallback(router::limitRate(node->rateLimiter, std::move(proxy)));
        router::startHealthChecks(pool.context(), node->edges, config.router.healthCheck,
                                   logger);
    }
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
    if (node->store || !node->edges.empty()) {
        auto purge = node->store ? monitoring::makePurgeHandler(node->store)
                                 : monitoring::makePurgeFanOutHandler(node->edges, pool.context(),
                                                                      token);
        dispatcher->add(network::http::verb::post, "/cache/purge",
                        monitoring::requireToken(token, std::move(purge)));
    }

    const network::Handler handler =
        [dispatcher](const network::Request& request, const network::RequestContext& context) {
            return dispatcher->dispatch(request, context);
        };
    const network::HttpServer::Observer observer =
        [node](const network::Request& request, unsigned status, std::size_t bytes,
               std::chrono::duration<double> elapsed) {
            // Probes and monitoring would distort the picture of real traffic.
            if (!monitoring::isInternalPath(network::pathOf(request.target()))) {
                node->server.record(status, bytes, elapsed);
            }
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
