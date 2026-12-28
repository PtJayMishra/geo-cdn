// The API server of the management platform. All settings come from the environment;
// .env.example lists them.

#include <algorithm>
#include <cstdlib>
#include <exception>
#include <future>
#include <iostream>
#include <iterator>
#include <memory>
#include <string>
#include <vector>

#include <boost/asio/co_spawn.hpp>
#include <boost/asio/detached.hpp>
#include <boost/asio/signal_set.hpp>
#include <boost/asio/strand.hpp>
#include <boost/asio/thread_pool.hpp>
#include <boost/asio/use_awaitable.hpp>

#include "api/live_hub.hpp"
#include "api/routes.hpp"
#include "common/config.hpp"
#include "common/logger.hpp"
#include "control/collector.hpp"
#include "control/reconciler.hpp"
#include "database/migrations.hpp"
#include "monitoring/admin.hpp"
#include "network/http_server.hpp"
#include "network/io_thread_pool.hpp"

namespace {

namespace asio = boost::asio;
using namespace cdn;

/// PostgreSQL and Redis answer in about a millisecond, so a few threads are enough.
constexpr std::size_t kWorkers = 8;

std::string setting(const char* name, const std::string& fallback) {
    const char* const value = std::getenv(name);
    return value && *value ? value : fallback;
}

std::string requiredSetting(const char* name) {
    auto value = setting(name, "");
    if (value.empty()) {
        throw common::ConfigError(std::string(name) + " is not set");
    }
    return value;
}

bool flag(const char* name) {
    const auto value = setting(name, "false");
    if (value != "true" && value != "false") {
        throw common::ConfigError(std::string(name) + " must be true or false");
    }
    return value == "true";
}

std::uint16_t portSetting(const char* name, const std::string& fallback) {
    const auto text = setting(name, fallback);
    if (text.size() > 5 || text.find_first_not_of("0123456789") != std::string::npos ||
        std::stoi(text) < 1 || std::stoi(text) > 65'535) {
        throw common::ConfigError(std::string(name) + " must be a number from 1 to 65535");
    }
    return static_cast<std::uint16_t>(std::stoi(text));
}

asio::awaitable<void> stopOnSignal(std::shared_ptr<network::HttpServer> server,
                                   std::promise<void>& stopped) {
    asio::signal_set signals(co_await asio::this_coro::executor, SIGINT, SIGTERM);
    co_await signals.async_wait(asio::use_awaitable);
    co_await server->shutdown();
    stopped.set_value();
}

void runServer() {
    common::LoggingConfig logging;
    logging.level = setting("LOG_LEVEL", "info");
    const auto logger = common::createLogger("api", logging);

    database::Pool database(requiredSetting("DATABASE_URL"));
    for (const auto& name : database::migrate(database, setting("MIGRATIONS_DIR", "database/migrations"))) {
        logger->info("ran migration {}", name);
    }
    if (const auto email = setting("CDN_ADMIN_EMAIL", ""); !email.empty()) {
        api::createFirstUser(database, email, requiredSetting("CDN_ADMIN_PASSWORD"));
    }
    database::Redis redis({setting("REDIS_HOST", "127.0.0.1"), portSetting("REDIS_PORT", "6379"),
                           setting("REDIS_PASSWORD", "")});
    security::Accounts accounts(database, redis);

    // Nodes that belong to the installation. The admin token is sent to them and to the
    // registered edges only.
    auto nodes = control::parseNodes(setting("CDN_ROUTER_NODES", ""), "router");
    for (auto& node : control::parseNodes(setting("CDN_ORIGIN_NODES", ""), "origin")) {
        nodes.push_back(std::move(node));
    }
    control::registerFirstNodes(
        database, control::parseNodes(setting("CDN_FIRST_EDGES", ""), "edge"),
        control::parseNodes(setting("CDN_FIRST_ORIGINS", ""), "origin"));
    const auto token = monitoring::adminTokenFromEnvironment();
    if (token.empty()) {
        throw common::ConfigError("CDN_ADMIN_TOKEN is not set");
    }
    const int keepLogDays = std::atoi(setting("LOG_KEEP_DAYS", "7").c_str());
    if (keepLogDays < 1 || keepLogDays > 365) {
        throw common::ConfigError("LOG_KEEP_DAYS must be a number from 1 to 365");
    }

    asio::thread_pool workers(kWorkers);
    network::IoThreadPool pool(2, logger);
    control::NodeClient nodeClient(pool.context(), token);
    control::Collector collector(database, redis, nodeClient, nodes, keepLogDays, logger);
    std::vector<control::FixedNode> routers;
    std::ranges::copy_if(nodes, std::back_inserter(routers),
                         [](const auto& node) { return node.role == "router"; });
    control::Reconciler reconciler(database, redis, nodeClient, routers, logger);
    api::Router router(accounts, workers, logger, {flag("BEHIND_PROXY")});
    const api::Services services{
        database, redis, accounts,
        {setting("PUBLIC_URL", "https://localhost:8090"), flag("REGISTRATION_ENABLED")},
        &nodeClient, [&reconciler] { reconciler.wake(); }, nodes};
    api::addAccountRoutes(router, services);
    api::addAdministrationRoutes(router, services);
    api::addInfrastructureRoutes(router, services);
    api::addCacheRoutes(router, services);
    api::addAnalyticsRoutes(router, services);
    api::addLogRoutes(router, services);
    api::addSystemRoutes(router, services);

    common::ServerConfig config;
    config.address = setting("API_ADDRESS", "127.0.0.1");
    config.port = portSetting("API_PORT", "8070");
    config.maxConnections = 1000;
    const auto server = network::HttpServer::create(
        pool.context(), config,
        [&router](const network::Request& request, const network::RequestContext& context) {
            return router.handle(request, context);
        },
        logger);
    api::LiveHub live(router, services, logger);
    server->setUpgrade([&live](const network::Request& request,
                               const network::RequestContext& context,
                               boost::beast::tcp_stream& stream) {
        return live.serve(request, context, stream);
    });
    server->start();
    collector.start(std::chrono::seconds{5}, [&live] { live.publishState(); });
    reconciler.start(std::chrono::seconds{5});
    std::promise<void> stopped;
    asio::co_spawn(asio::make_strand(pool.context()), stopOnSignal(server, stopped),
                   asio::detached);
    logger->flush_on(spdlog::level::info);
    stopped.get_future().wait();
    // Both wait for answers that the pool delivers, so they have to end first.
    reconciler.stop();
    collector.stop();
    workers.join();
    pool.stop();
    pool.join();
    logger->info("stopped");
}

}  // namespace

int main() {
    try {
        runServer();
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "fatal: " << error.what() << '\n';
        return 1;
    }
}
