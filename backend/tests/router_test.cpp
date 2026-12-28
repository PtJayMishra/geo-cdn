#include <atomic>
#include <chrono>
#include <map>
#include <string>
#include <thread>

#include <gtest/gtest.h>
#include <spdlog/sinks/null_sink.h>

#include "network/http_server.hpp"
#include "network/io_thread_pool.hpp"
#include "router/delivery.hpp"
#include "router/edge_pool.hpp"
#include "router/health_checker.hpp"
#include "router/load_balancer.hpp"
#include "router/rate_limiter.hpp"
#include "test_client.hpp"

namespace cdn::router {
namespace {

using namespace std::chrono_literals;
using common::BalancingStrategy;
using test::http::status;

common::RouterConfig configWith(int edges) {
    common::RouterConfig config;
    for (int i = 0; i < edges; ++i) {
        config.edges.push_back({std::string(1, static_cast<char>('a' + i)), "127.0.0.1",
                                static_cast<std::uint16_t>(1000 + i)});
    }
    return config;
}

std::shared_ptr<EdgePool> healthyPool(const common::RouterConfig& config) {
    auto pool = std::make_shared<EdgePool>(config);
    const auto current = pool->snapshot();
    for (const auto& edge : current->edges) {
        edge->recordProbe(true);
    }
    return pool;
}

std::map<std::string, int> countPicks(LoadBalancer& balancer, int rounds) {
    std::map<std::string, int> picks;
    for (int i = 0; i < rounds; ++i) {
        const auto lease = balancer.pick();
        ++picks[lease ? lease->config().name : "none"];
    }
    return picks;
}

TEST(EdgeHealthTest, FirstProbeDecidesThenThresholdsApply) {
    Edge edge({"a", "h", 1}, {1s, 1s, 3, 2});
    EXPECT_FALSE(edge.healthy());
    EXPECT_TRUE(edge.recordProbe(true));
    EXPECT_TRUE(edge.healthy());

    edge.recordProbe(false);
    edge.recordProbe(false);
    edge.recordProbe(true);  // Interrupts the series.
    edge.recordProbe(false);
    EXPECT_FALSE(edge.recordProbe(false));
    EXPECT_TRUE(edge.healthy());
    EXPECT_TRUE(edge.recordProbe(false));
    EXPECT_FALSE(edge.healthy());

    EXPECT_FALSE(edge.recordProbe(true));
    EXPECT_TRUE(edge.recordProbe(true));
    EXPECT_TRUE(edge.healthy());
}

TEST(LoadBalancerTest, RoundRobinSpreadsEvenlyOverHealthyEdges) {
    auto config = configWith(3);
    config.healthCheck.unhealthyAfter = 1;
    const auto pool = std::make_shared<EdgePool>(config);
    const auto edges = pool->snapshot()->edges;
    LoadBalancer balancer(pool);
    EXPECT_FALSE(balancer.pick());
    for (const auto& edge : edges) {
        edge->recordProbe(true);
    }
    std::map<std::string, int> picks;
    for (int i = 0; i < 300; ++i) {
        ++picks[balancer.pick()->config().name];
    }
    EXPECT_EQ(picks, (std::map<std::string, int>{{"a", 100}, {"b", 100}, {"c", 100}}));

    edges[0]->recordProbe(false);
    picks.clear();
    for (int i = 0; i < 300; ++i) {
        ++picks[balancer.pick()->config().name];
    }
    EXPECT_EQ(picks, (std::map<std::string, int>{{"b", 150}, {"c", 150}}));
}

TEST(LoadBalancerTest, LeastConnectionsPrefersIdleEdges) {
    auto config = configWith(2);
    config.strategy = BalancingStrategy::LeastConnections;
    const auto pool = healthyPool(config);
    const auto edges = pool->snapshot()->edges;
    LoadBalancer balancer(pool);
    const auto first = balancer.pick();
    {
        const auto second = balancer.pick();
        EXPECT_NE(second->config().name, first->config().name);
    }
    for (int i = 0; i < 5; ++i) {
        EXPECT_NE(balancer.pick()->config().name, first->config().name);
    }
    EXPECT_EQ(edges[0]->activeRequests + edges[1]->activeRequests, 1U);
}

TEST(LoadBalancerTest, LeavesOutExcludedEdges) {
    const auto pool = healthyPool(configWith(2));
    const auto edges = pool->snapshot()->edges;
    LoadBalancer balancer(pool);
    const Edge* const one[]{edges[0].get()};
    for (int i = 0; i < 4; ++i) {
        EXPECT_EQ(&*balancer.pick(one), edges[1].get());
    }
    const Edge* const both[]{edges[0].get(), edges[1].get()};
    EXPECT_FALSE(balancer.pick(both));
}

TEST(LoadBalancerTest, WeightsShareAndSpreadRequests) {
    auto config = configWith(3);
    config.strategy = BalancingStrategy::Weighted;
    config.edges[0].weight = 5;
    config.edges[1].weight = 1;
    config.edges[2].weight = 2;
    const auto pool = healthyPool(config);
    LoadBalancer balancer(pool);
    std::string order;
    for (int i = 0; i < 8; ++i) {
        order += balancer.pick()->config().name;
    }
    EXPECT_EQ(order, "acaabaca");
    EXPECT_EQ(countPicks(balancer, 800),
              (std::map<std::string, int>{{"a", 500}, {"b", 100}, {"c", 200}}));
}

TEST(EdgePoolTest, ChangesStateWithoutLosingWhatIsKnown) {
    auto config = configWith(3);
    const auto pool = healthyPool(config);
    LoadBalancer balancer(pool);
    const auto before = pool->snapshot()->edges;
    before[0]->requests = 7;

    config.edges[1].state = common::EdgeState::Maintenance;
    config.edges[2].state = common::EdgeState::Disabled;
    pool->apply(config);
    EXPECT_EQ(countPicks(balancer, 10), (std::map<std::string, int>{{"a", 10}}));
    EXPECT_TRUE(before[1]->healthy());

    config.edges[1].state = common::EdgeState::Enabled;
    config.edges.pop_back();
    pool->apply(config);
    const auto after = pool->snapshot()->edges;
    ASSERT_EQ(after.size(), 2U);
    EXPECT_EQ(after[0], before[0]);
    EXPECT_EQ(after[0]->requests, 7U);
    EXPECT_EQ(countPicks(balancer, 10), (std::map<std::string, int>{{"a", 5}, {"b", 5}}));

    // The same name with another address is another server, of which nothing is known.
    config.edges[1].port = 2000;
    pool->apply(config);
    EXPECT_NE(pool->snapshot()->edges[1], before[1]);
    EXPECT_EQ(countPicks(balancer, 10), (std::map<std::string, int>{{"a", 10}}));

    config.healthCheck.enabled = false;
    pool->apply(config);
    EXPECT_EQ(countPicks(balancer, 10), (std::map<std::string, int>{{"a", 5}, {"b", 5}}));
}

TEST(RateLimiterTest, CanBeReconfigured) {
    RateLimiter limiter({0, 1});
    const auto client = test::asio::ip::make_address("10.0.0.1");
    const auto now = RateLimiter::Clock::now();
    EXPECT_TRUE(limiter.allow(client, now));
    limiter.configure({1, 1});
    EXPECT_TRUE(limiter.allow(client, now));
    EXPECT_FALSE(limiter.allow(client, now));
    limiter.configure({0, 1});
    EXPECT_TRUE(limiter.allow(client, now));
}

TEST(RateLimiterTest, AllowsBurstThenSteadyRatePerClient) {
    RateLimiter limiter({10, 3});
    const auto address = [](const char* text) { return test::asio::ip::make_address(text); };
    const auto start = RateLimiter::Clock::now();
    const auto count = [&](const char* client, std::chrono::milliseconds at) {
        int allowed = 0;
        for (int i = 0; i < 20; ++i) {
            allowed += limiter.allow(address(client), start + at) ? 1 : 0;
        }
        return allowed;
    };
    EXPECT_EQ(count("10.0.0.1", 0ms), 3);
    EXPECT_EQ(count("10.0.0.2", 0ms), 3);
    EXPECT_EQ(count("10.0.0.1", 50ms), 0);
    EXPECT_EQ(count("10.0.0.1", 210ms), 2);
    EXPECT_EQ(count("10.0.0.1", 1h), 3);  // Never more than the burst.
    EXPECT_EQ(count("::ffff:10.0.0.1", 1h), 0);  // The same client.
    EXPECT_EQ(count("2001:db8::1", 0ms), 3);
    EXPECT_EQ(count("2001:db8::ffff", 0ms), 0);  // Same /64.
    EXPECT_EQ(count("2001:db8:0:1::1", 0ms), 3);
    EXPECT_GT(limiter.rejected(), 0U);

    RateLimiter off({0, 1});
    for (int i = 0; i < 1000; ++i) {
        ASSERT_TRUE(off.allow(address("10.0.0.1")));
    }
}

class RouterTest : public ::testing::Test {
protected:
    void SetUp() override {
        logger_ = std::make_shared<spdlog::logger>(
            "test", std::make_shared<spdlog::sinks::null_sink_mt>());
        pool_ = std::make_unique<network::IoThreadPool>(2, logger_);
    }

    std::shared_ptr<network::HttpServer> serve(network::Handler handler) {
        common::ServerConfig config;
        config.port = 0;
        auto server =
            network::HttpServer::create(pool_->context(), config, std::move(handler), logger_);
        server->start();
        return server;
    }

    static bool waitUntil(const Edge& edge, bool healthy) {
        const auto deadline = std::chrono::steady_clock::now() + 5s;
        while (edge.healthy() != healthy && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(2ms);
        }
        return edge.healthy() == healthy;
    }

    common::LoggerPtr logger_;
    std::unique_ptr<network::IoThreadPool> pool_;
};

TEST_F(RouterTest, AnswersTooManyRequests) {
    const auto handler = limitRate(
        std::make_shared<RateLimiter>(common::RateLimitConfig{1, 2}),
        [](const network::Request& request, const network::RequestContext&)
            -> boost::asio::awaitable<network::Reply> {
            co_return network::makeErrorReply(request, status::ok, "x");
        });
    test::Client client(serve(handler)->port());
    EXPECT_EQ(client.get("/").result(), status::ok);
    EXPECT_EQ(client.get("/").result(), status::ok);
    const auto limited = client.get("/");
    EXPECT_EQ(limited.result(), status::too_many_requests);
    EXPECT_NE(limited[test::http::field::retry_after], "");
}

TEST_F(RouterTest, HealthChecksFollowTheEdge) {
    std::atomic<bool> well{true};
    std::atomic<int> probes{0};
    const auto server = serve([&](const network::Request& request, const network::RequestContext&)
                                  -> boost::asio::awaitable<network::Reply> {
        ++probes;
        EXPECT_EQ(request.target(), "/health");
        co_return network::makeErrorReply(
            request, well ? status::ok : status::internal_server_error, "x");
    });
    auto config = configWith(2);
    config.edges[0].port = server->port();
    {
        // The second edge's port is free, so nothing answers there.
        test::asio::io_context io;
        config.edges[1].port = test::asio::ip::tcp::acceptor(
                                   io, {test::asio::ip::address_v4::loopback(), 0})
                                   .local_endpoint()
                                   .port();
    }
    config.healthCheck = {5ms, 200ms, 3, 2};
    const auto pool = std::make_shared<EdgePool>(config);
    const auto edges = pool->snapshot()->edges;
    startHealthChecks(pool_->context(), pool, logger_);

    EXPECT_TRUE(waitUntil(*edges[0], true));
    well = false;
    EXPECT_TRUE(waitUntil(*edges[0], false));
    well = true;
    EXPECT_TRUE(waitUntil(*edges[0], true));
    EXPECT_GE(probes, 6);
    EXPECT_FALSE(edges[1]->healthy());

    // An edge that is added later is probed too, and one that is removed no longer.
    config.edges = {{"new", "127.0.0.1", server->port()}};
    pool->apply(config);
    const auto added = pool->snapshot()->edges.at(0);
    EXPECT_NE(added, edges[0]);
    EXPECT_TRUE(waitUntil(*added, true));
    config.edges.clear();
    pool->apply(config);
    std::this_thread::sleep_for(50ms);  // Probes in progress.
    const int before = probes;
    std::this_thread::sleep_for(50ms);
    EXPECT_EQ(probes, before);
    // The handler refers to locals of this test.
    pool_->stop();
    pool_->join();
}

TEST_F(RouterTest, AppliesDeliveryRules) {
    auto config = configWith(1);
    const auto pool = std::make_shared<EdgePool>(config);
    const auto port = serve(applyDeliveryRules(
                                pool, 8443,
                                [](const network::Request& request, const network::RequestContext&)
                                    -> boost::asio::awaitable<network::Reply> {
                                    co_return network::makeErrorReply(request, status::ok, "x");
                                }))
                          ->port();
    test::Client client(port);
    using test::http::field;
    using test::http::verb;
    EXPECT_EQ(client.send(verb::delete_, "/").result(), status::ok);  // Everything is allowed.

    config.delivery.domains = {"site.example", "::1"};
    config.delivery.allowedMethods = {"GET", "HEAD"};
    pool->apply(config);
    EXPECT_EQ(client.get("/").result(), status::misdirected_request);
    EXPECT_EQ(client.get("/", {{field::host, "SITE.example:8080"}}).result(), status::ok);
    const auto refused = client.send(verb::post, "/", true, {{field::host, "site.example"}});
    EXPECT_EQ(refused.result(), status::method_not_allowed);
    EXPECT_EQ(refused[field::allow], "GET, HEAD");

    config.delivery = {};
    config.delivery.redirectToHttps = true;
    pool->apply(config);
    const auto moved = client.get("/a?b=//c", {{field::host, "Site.example:8080"}});
    EXPECT_EQ(moved.result(), status::permanent_redirect);
    EXPECT_EQ(moved[field::location], "https://site.example:8443/a?b=//c");
}

}  // namespace
}  // namespace cdn::router
