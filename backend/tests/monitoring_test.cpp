#include <chrono>
#include <memory>
#include <string>

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>
#include <spdlog/sinks/null_sink.h>

#include "common/log_category.hpp"
#include "monitoring/admin.hpp"
#include "monitoring/log_buffer.hpp"
#include "monitoring/objects.hpp"
#include "monitoring/purge.hpp"
#include "network/endpoint_dispatcher.hpp"
#include "network/io_thread_pool.hpp"
#include "network/query.hpp"
#include "test_client.hpp"

namespace cdn::monitoring {
namespace {

using namespace std::chrono_literals;
using test::Client;
using test::http::field;
using test::http::status;
using test::http::verb;

const std::string kToken = "0123456789abcdef";

TEST(ServerStatsTest, SumsAndEstimatesQuantiles) {
    ServerStats stats;
    EXPECT_EQ(stats.snapshot().quantile(0.5), 0);
    for (int i = 0; i < 90; ++i) {
        stats.record(200, 10, 2ms);
    }
    for (int i = 0; i < 10; ++i) {
        stats.record(503, 0, 200ms);
    }
    auto snapshot = stats.snapshot();
    EXPECT_EQ(snapshot.requests, 100U);
    EXPECT_EQ(snapshot.byClass[1], 90U);
    EXPECT_EQ(snapshot.byClass[4], 10U);
    EXPECT_EQ(snapshot.bytes, 900U);
    EXPECT_NEAR(snapshot.seconds, 2.18, 1e-6);
    // Within the bucket that holds the true value.
    EXPECT_GT(snapshot.quantile(0.5), 0.001);
    EXPECT_LE(snapshot.quantile(0.5), 0.0025);
    EXPECT_GT(snapshot.quantile(0.99), 0.1);
    EXPECT_LE(snapshot.quantile(0.99), 0.25);

    stats.record(200, 0, 1h);
    EXPECT_EQ(stats.snapshot().quantile(1), 10);
}

class AdminTest : public ::testing::Test {
protected:
    void SetUp() override {
        logger_ = std::make_shared<spdlog::logger>(
            "test", std::make_shared<spdlog::sinks::null_sink_mt>());
        pool_ = std::make_unique<network::IoThreadPool>(2, logger_);
    }
    void TearDown() override {
        pool_->stop();
        pool_->join();
    }

    std::uint16_t serve(const std::shared_ptr<MonitoredNode>& node, const std::string& token) {
        const auto dispatcher = std::make_shared<network::EndpointDispatcher>();
        dispatcher->add(verb::get, "/metrics", requireToken(token, makeMetricsHandler(node)));
        dispatcher->add(verb::get, "/cdn/status",
                        requireToken(token, makeStatusHandler(node, pool_->context(), token)));
        if (node->store) {
            dispatcher->add(verb::get, "/cdn/cache/objects",
                            requireToken(token, makeObjectsHandler(node->store)));
        }
        dispatcher->add(verb::post, "/cache/purge",
                        requireToken(token, node->store ? makePurgeHandler(node->store)
                                                        : makePurgeFanOutHandler(
                                                              node->pool, pool_->context(), token)));
        common::ServerConfig config;
        config.port = 0;
        const auto server = network::HttpServer::create(
            pool_->context(), config,
            [dispatcher](const network::Request& request, const network::RequestContext& context) {
                return dispatcher->dispatch(request, context);
            },
            logger_);
        node->httpServers.push_back(server);
        server->start();
        return server->port();
    }

    std::shared_ptr<MonitoredNode> edgeNode() {
        auto node = std::make_shared<MonitoredNode>();
        node->role = common::Role::Edge;
        node->name = "edge-1";
        node->edgeStats = std::make_shared<edge::EdgeStats>();
        node->edgeStats->hits = 3;
        node->edgeStats->misses = 1;
        node->store = std::make_shared<cache::CacheStore>(common::CacheConfig{}, logger_);
        node->server.record(200, 100, 2ms);
        return node;
    }

    common::LoggerPtr logger_;
    std::unique_ptr<network::IoThreadPool> pool_;
};

TEST_F(AdminTest, RequiresTheExactToken) {
    Client client(serve(edgeNode(), kToken));
    for (const std::string path : {"/metrics", "/cdn/status"}) {
        const auto anonymous = client.get(path);
        EXPECT_EQ(anonymous.result(), status::unauthorized);
        EXPECT_EQ(anonymous[field::www_authenticate], "Bearer");
        for (const std::string wrong :
             {"Bearer", "Bearer ", "Bearer 0123456789abcdeX", "Bearer 0123456789abcde",
              "Bearer 0123456789abcdef0", "Basic 0123456789abcdef", "0123456789abcdef"}) {
            EXPECT_EQ(client.get(path, {{field::authorization, wrong}}).result(),
                      status::unauthorized)
                << wrong;
        }
        EXPECT_EQ(client.get(path, {{field::authorization, "bearer " + kToken}}).result(),
                  status::ok);
        const auto head =
            client.send(verb::head, path, true, {{field::authorization, "Bearer " + kToken}});
        EXPECT_EQ(head.result(), status::ok);
    }
}

TEST_F(AdminTest, IsDisabledWithoutToken) {
    Client client(serve(edgeNode(), ""));
    EXPECT_EQ(client.get("/metrics").result(), status::forbidden);
    EXPECT_EQ(client.get("/metrics", {{field::authorization, "Bearer "}}).result(),
              status::forbidden);
}

TEST_F(AdminTest, MetricsUsePrometheusFormat) {
    Client client(serve(edgeNode(), kToken));
    const auto text = client.get("/metrics", {{field::authorization, "Bearer " + kToken}}).body();
    for (const std::string line :
         {"# TYPE cdn_requests_total counter\n", "cdn_requests_total{status=\"2xx\"} 1\n",
          "cdn_request_duration_seconds_bucket{le=\"0.001\"} 0\n",
          "cdn_request_duration_seconds_bucket{le=\"0.0025\"} 1\n",
          "cdn_request_duration_seconds_bucket{le=\"+Inf\"} 1\n",
          "cdn_request_duration_seconds_count 1\n", "cdn_cache_results_total{result=\"hit\"} 3\n",
          "cdn_cache_entries{tier=\"memory\"} 0\n", "cdn_connections 1\n"}) {
        EXPECT_NE(text.find(line), std::string::npos) << line << text;
    }
}

TEST_F(AdminTest, RouterStatusIncludesItsEdges) {
    const auto edgePort = serve(edgeNode(), kToken);
    common::RouterConfig config;
    config.edges = {{"edge-1", "127.0.0.1", edgePort}, {"edge-2", "127.0.0.1", 1}};
    auto node = std::make_shared<MonitoredNode>();
    node->role = common::Role::Router;
    node->name = "router";
    config.edges[1].state = common::EdgeState::Maintenance;
    node->pool = std::make_shared<router::EdgePool>(config);
    node->pool->snapshot()->edges[0]->recordProbe(true);
    node->pool->snapshot()->edges[0]->requests = 7;
    Client client(serve(node, kToken));

    const auto body = nlohmann::json::parse(
        client.get("/cdn/status", {{field::authorization, "Bearer " + kToken}}).body());
    EXPECT_EQ(body["role"], "router");
    EXPECT_FALSE(body.contains("cache"));
    ASSERT_EQ(body["edges"].size(), 2U);
    EXPECT_EQ(body["edges"][0]["healthy"], true);
    EXPECT_EQ(body["edges"][0]["requests"], 7);
    EXPECT_EQ(body["edges"][0]["status"]["cache"]["hit_rate"], 0.75);
    EXPECT_EQ(body["edges"][0]["status"]["requests"], 1);
    EXPECT_EQ(body["edges"][0]["available"], true);
    EXPECT_EQ(body["edges"][1]["state"], "maintenance");
    EXPECT_EQ(body["edges"][1]["healthy"], false);
    EXPECT_TRUE(body["edges"][1]["status"].is_null());

    const auto metrics =
        client.get("/metrics", {{field::authorization, "Bearer " + kToken}}).body();
    for (const std::string line :
         {"cdn_edge_healthy{edge=\"edge-1\"} 1\n", "cdn_edge_healthy{edge=\"edge-2\"} 0\n",
          "cdn_edge_requests_total{edge=\"edge-1\"} 7\n",
          "# TYPE cdn_edge_failures_total counter\n"}) {
        EXPECT_NE(metrics.find(line), std::string::npos) << line << metrics;
    }
}

TEST_F(AdminTest, PurgeReachesEveryEdge) {
    const auto stored = [&](const std::shared_ptr<MonitoredNode>& node, const std::string& url) {
        return node->store->findInMemory(*cache::cacheKeyForUrl(url)) != nullptr;
    };
    const auto a = edgeNode();
    const auto b = edgeNode();
    for (const auto& node : {a, b}) {
        for (const auto* url : {"http://site/1", "http://site/2"}) {
            node->store->put(*cache::cacheKeyForUrl(url), std::make_shared<cache::CacheEntry>(),
                             node->store->generation());
        }
    }
    common::RouterConfig config;
    config.edges = {{"a", "127.0.0.1", serve(a, kToken)}, {"b", "127.0.0.1", serve(b, kToken)}};
    auto router = std::make_shared<MonitoredNode>();
    router->role = common::Role::Router;
    router->pool = std::make_shared<router::EdgePool>(config);
    const auto port = serve(router, kToken);
    const auto purge = [&](std::uint16_t to, std::string body, const std::string& token) {
        test::asio::io_context io;
        test::asio::ip::tcp::socket socket(io);
        socket.connect({test::asio::ip::address_v4::loopback(), to});
        network::Request request{verb::post, "/cache/purge", 11};
        request.set(field::host, "t");
        request.set(field::authorization, "Bearer " + token);
        request.body() = std::move(body);
        request.prepare_payload();
        test::http::write(socket, request);
        boost::beast::flat_buffer buffer;
        test::Response response;
        test::http::read(socket, buffer, response);
        return response;
    };

    EXPECT_EQ(purge(port, R"({"all": true})", "wrong-token-0000").result(), status::unauthorized);
    for (const auto* bad : {"", "[]", "{}", R"({"all": false})", R"({"url": "/1"})", R"({"url": 1})",
                            R"({"path": "x"})", R"({"path": 1})", R"({"path": ""})",
                            R"({"all": true, "url": "http://site/1"})"}) {
        EXPECT_EQ(purge(port, bad, kToken).result(), status::bad_request) << bad;
    }
    EXPECT_TRUE(stored(a, "http://site/1"));

    EXPECT_EQ(purge(port, R"({"url": "http://site/1"})", kToken).result(), status::ok);
    for (const auto& node : {a, b}) {
        EXPECT_FALSE(stored(node, "http://site/1"));
        EXPECT_TRUE(stored(node, "http://site/2"));
    }
    for (const auto& node : {a, b}) {
        auto entry = std::make_shared<cache::CacheEntry>();
        entry->url = "site/dir/3";
        node->store->put(*cache::cacheKeyForUrl("http://site/dir/3"), entry,
                         node->store->generation());
    }
    EXPECT_EQ(purge(port, R"({"path": "/dir/"})", kToken).result(), status::ok);
    EXPECT_FALSE(stored(a, "http://site/dir/3"));
    EXPECT_FALSE(stored(b, "http://site/dir/3"));
    EXPECT_TRUE(stored(a, "http://site/2"));
    EXPECT_EQ(purge(port, R"({"all": true})", kToken).result(), status::ok);
    EXPECT_FALSE(stored(a, "http://site/2"));
    EXPECT_FALSE(stored(b, "http://site/2"));

    config.edges.push_back({"c", "127.0.0.1", 1});
    auto partial = std::make_shared<MonitoredNode>();
    partial->pool = std::make_shared<router::EdgePool>(config);
    const auto response = purge(serve(partial, kToken), R"({"all": true})", kToken);
    EXPECT_EQ(response.result(), status::bad_gateway);
    const auto body = nlohmann::json::parse(response.body());
    EXPECT_EQ(body["edges"][0]["purged"], true);
    EXPECT_EQ(body["edges"][2]["purged"], false);
}

TEST_F(AdminTest, StatusHasCountersForRates) {
    Client client(serve(edgeNode(), kToken));
    const auto body = nlohmann::json::parse(
        client.get("/cdn/status", {{field::authorization, "Bearer " + kToken}}).body());
    EXPECT_EQ(body["responses"], nlohmann::json::parse("[0, 1, 0, 0, 0]"));
    EXPECT_EQ(body["latency"]["bounds_seconds"].size() + 1, body["latency"]["counts"].size());
    EXPECT_EQ(body["latency"]["counts"][2], 1);  // 2 ms.
    EXPECT_NEAR(body["latency"]["sum_seconds"].get<double>(), 0.002, 1e-9);
    EXPECT_GE(body["process"]["cpu_seconds"].get<double>(), 0);
    EXPECT_GT(body["process"]["memory_bytes"].get<std::uint64_t>(), 1'000'000U);
    EXPECT_EQ(body["cache"]["memory_limit_bytes"], common::CacheConfig{}.memoryBytes);
    EXPECT_EQ(body["cache"]["disk_limit_bytes"], 0);
    EXPECT_TRUE(body["start_id"].is_number_unsigned());
}

TEST_F(AdminTest, ListsCachedObjects) {
    const auto node = edgeNode();
    for (const std::string url : {"site/a", "site/b", "site/c", "other/a"}) {
        auto entry = std::make_shared<cache::CacheEntry>();
        entry->url = url;
        entry->head.set(field::content_type, "text/css");
        node->store->put(*cache::cacheKeyForUrl("http://" + url), entry,
                         node->store->generation());
    }
    Client client(serve(node, kToken));
    EXPECT_EQ(client.get("/cdn/cache/objects").result(), status::unauthorized);
    const auto list = [&](const std::string& query) {
        return nlohmann::json::parse(client
                                         .get("/cdn/cache/objects?" + query,
                                              {{field::authorization, "Bearer " + kToken}})
                                         .body());
    };
    const auto first = list("prefix=https%3A%2F%2FSITE%2F&limit=2");
    ASSERT_EQ(first["objects"].size(), 2U);
    EXPECT_EQ(first["objects"][1]["url"], "site/b");
    EXPECT_EQ(first["objects"][1]["content_type"], "text/css");
    EXPECT_EQ(first["objects"][1]["in_memory"], true);
    EXPECT_EQ(first["more"], true);
    const auto second = list("prefix=site/&limit=2&after=site/b");
    ASSERT_EQ(second["objects"].size(), 1U);
    EXPECT_EQ(second["more"], false);
    for (const auto* bad : {"limit=0", "limit=1001", "limit=x", "limit=-1"}) {
        EXPECT_TRUE(list(bad).contains("error")) << bad;
    }
}

TEST(LogBufferTest, GivesOutWhatIsNew) {
    LogBuffer buffer(3);
    const auto add = [&](const std::string& message) {
        buffer.add(EventRecord{std::chrono::system_clock::now(), "info", "server", message});
    };
    const auto empty = buffer.collect(0, 0, 10);
    EXPECT_EQ(empty["entries"].size(), 0U);
    EXPECT_EQ(empty["lost"], 0);
    const auto id = empty["start_id"].get<std::int64_t>();
    add("1");
    add("2");
    auto part = buffer.collect(id, 0, 1);
    ASSERT_EQ(part["entries"].size(), 1U);
    EXPECT_EQ(part["entries"][0]["message"], "1");
    EXPECT_EQ(part["entries"][0]["seq"], 1);
    EXPECT_EQ(part["last_seq"], 2);
    EXPECT_EQ(buffer.collect(id, 2, 10)["entries"].size(), 0U);

    for (const auto* message : {"3", "4", "5"}) {
        add(message);
    }
    part = buffer.collect(id, 1, 10);  // Number 2 has been dropped.
    EXPECT_EQ(part["lost"], 1);
    ASSERT_EQ(part["entries"].size(), 3U);
    EXPECT_EQ(part["entries"][0]["seq"], 3);
    // After a restart of the node, its old numbers mean nothing.
    EXPECT_EQ(buffer.collect(id + 1, 5, 10)["entries"].size(), 3U);
    EXPECT_EQ(buffer.collect(id, 99, 10)["entries"].size(), 3U);
}

TEST(LogBufferTest, ReceivesMessagesWithTheirCategory) {
    const auto buffer = std::make_shared<LogBuffer>();
    spdlog::logger logger("test", makeLogBufferSink(buffer));
    logger.info("plain");
    logger.log(common::kOriginLog, spdlog::level::warn, "origin {}", "\xff");
    logger.log(common::kAccessLog, spdlog::level::info, "GET /");
    logger.debug("detail");
    buffer->add(AccessRecord{{}, "1.2.3.4", "GET", "h/" + std::string(5000, 'x'), 200, 5, 1.5, ""});
    const auto entries = buffer->collect(0, 0, 10)["entries"];
    ASSERT_EQ(entries.size(), 3U);
    EXPECT_EQ(entries[0]["category"], "server");
    EXPECT_EQ(entries[1]["category"], "origin");
    EXPECT_EQ(entries[1]["level"], "warning");
    EXPECT_EQ(entries[2]["type"], "access");
    EXPECT_EQ(entries[2]["url"].get<std::string>().size(), 2048U);
    EXPECT_TRUE(entries[2]["cache_result"].is_null());
}

TEST(QueryTest, DecodesParameters) {
    const network::Query query("/x?a=1&b=%2Fc+d%zz&a=2&flag&n=18446744073709551615&=e&bad=1x");
    EXPECT_EQ(query.text("a"), "1");
    EXPECT_EQ(query.text("b"), "/c d%zz");
    EXPECT_EQ(query.text("flag"), "");
    EXPECT_EQ(query.number("a", 7), 1U);
    EXPECT_EQ(query.number("absent", 7), 7U);
    for (const auto* invalid : {"n", "bad", "flag", "b"}) {
        EXPECT_FALSE(query.number(invalid, 7)) << invalid;
    }
    EXPECT_EQ(network::Query("/x").text("a"), "");
}

}  // namespace
}  // namespace cdn::monitoring
