#include "router/health_checker.hpp"

#include <exception>
#include <string>

#include <boost/asio/co_spawn.hpp>
#include <boost/asio/detached.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/strand.hpp>
#include <boost/asio/use_awaitable.hpp>

#include "network/upstream_client.hpp"

namespace cdn::router {
namespace {

namespace asio = boost::asio;
namespace http = network::http;

/// More than any health report; keeps a wrong address from sending us a file.
constexpr int kMaxBodyPieces = 16;

/// Empty if the edge is well, otherwise the reason why not.
asio::awaitable<std::string> probe(network::UpstreamClient& client) {
    try {
        network::Request request{http::verb::get, "/health", 11};
        request.set(http::field::host, "health-check");
        const auto response = co_await client.send(std::move(request));
        // Reading to the end lets the next probe reuse the connection.
        for (int i = 0; response.body && i < kMaxBodyPieces; ++i) {
            if ((co_await response.body->read()).empty()) {
                break;
            }
        }
        const auto status = response.head.result_int();
        co_return status == 200 ? "" : "status " + std::to_string(status);
    } catch (const std::exception& error) {
        co_return error.what();
    }
}

asio::awaitable<void> watch(std::shared_ptr<Edge> edge,
                            std::shared_ptr<network::UpstreamClient> client,
                            common::HealthCheckConfig config, common::LoggerPtr logger) {
    asio::steady_timer timer(co_await asio::this_coro::executor);
    bool first = true;
    while (true) {
        const std::string problem = co_await probe(*client);
        const bool changed = edge->recordProbe(problem.empty());
        if (changed && problem.empty()) {
            logger->info("edge {} is healthy", edge->config().name);
        } else if (changed || (first && !problem.empty())) {
            logger->warn("edge {} is unhealthy: {}", edge->config().name, problem);
        }
        first = false;
        timer.expires_after(config.interval);
        co_await timer.async_wait(asio::use_awaitable);
    }
}

}  // namespace

void startHealthChecks(asio::io_context& context, const EdgeList& edges,
                       const common::HealthCheckConfig& config, const common::LoggerPtr& logger) {
    for (const auto& edge : edges) {
        common::UpstreamConfig upstream;
        upstream.host = edge->config().host;
        upstream.port = edge->config().port;
        upstream.connectTimeout = config.timeout;
        upstream.readTimeout = config.timeout;
        upstream.maxIdleConnections = 1;
        asio::co_spawn(asio::make_strand(context),
                       watch(edge, network::UpstreamClient::create(context, upstream), config,
                             logger),
                       asio::detached);
    }
}

}  // namespace cdn::router
