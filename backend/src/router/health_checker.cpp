#include "router/health_checker.hpp"

#include <algorithm>
#include <exception>
#include <string>

#include <boost/asio/co_spawn.hpp>
#include <boost/asio/detached.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/strand.hpp>
#include <boost/asio/use_awaitable.hpp>

#include "common/log_category.hpp"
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

std::shared_ptr<network::UpstreamClient> clientFor(asio::io_context& context, const Edge& edge,
                                                   std::chrono::milliseconds timeout) {
    common::UpstreamConfig upstream;
    upstream.host = edge.config().host;
    upstream.port = edge.config().port;
    upstream.connectTimeout = timeout;
    upstream.readTimeout = timeout;
    upstream.maxIdleConnections = 1;
    return network::UpstreamClient::create(context, upstream);
}

asio::awaitable<void> watch(asio::io_context& context, std::weak_ptr<const EdgePool> pool,
                            std::weak_ptr<Edge> watched, common::LoggerPtr logger) {
    asio::steady_timer timer(co_await asio::this_coro::executor);
    std::shared_ptr<network::UpstreamClient> client;
    std::chrono::milliseconds timeout{0};
    bool first = true;
    while (true) {
        std::chrono::milliseconds interval{0};
        const auto edge = watched.lock();
        {
            const auto owner = pool.lock();
            const auto settings = owner ? owner->snapshot() : nullptr;
            // It may live on for a while in requests that are still being answered.
            if (!edge || !settings ||
                std::ranges::find(settings->edges, edge) == settings->edges.end()) {
                co_return;
            }
            interval = settings->healthCheck.interval;
            if (!client || timeout != settings->healthCheck.timeout) {
                timeout = settings->healthCheck.timeout;
                client = clientFor(context, *edge, timeout);
            }
        }
        const std::string problem = co_await probe(*client);
        const bool changed = edge->recordProbe(problem.empty());
        if (changed && problem.empty()) {
            logger->log(common::kEdgeLog, spdlog::level::info, "edge {} is healthy",
                        edge->config().name);
        } else if (changed || (first && !problem.empty())) {
            logger->log(common::kEdgeLog, spdlog::level::warn, "edge {} is unhealthy: {}",
                        edge->config().name, problem);
        }
        first = false;
        timer.expires_after(interval);
        co_await timer.async_wait(asio::use_awaitable);
    }
}

}  // namespace

void startHealthChecks(asio::io_context& context, const std::shared_ptr<EdgePool>& pool,
                       const common::LoggerPtr& logger) {
    // Weak, because the pool owns this function.
    pool->onAdded([&context, owner = std::weak_ptr<const EdgePool>(pool),
                   logger](const std::shared_ptr<Edge>& edge) {
        asio::co_spawn(asio::make_strand(context), watch(context, owner, edge, logger),
                       asio::detached);
    });
}

}  // namespace cdn::router
