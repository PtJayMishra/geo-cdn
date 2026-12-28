// Tests of the collector with a real database and Redis, and with nodes that answer
// what the test wants. See api_test.cpp for how to run them.

#include <cstdlib>
#include <map>
#include <memory>
#include <mutex>
#include <random>
#include <string>

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>
#include <spdlog/sinks/null_sink.h>

#include "common/config.hpp"
#include "control/collector.hpp"
#include "database/migrations.hpp"
#include "network/http_server.hpp"
#include "network/io_thread_pool.hpp"
#include "network/query.hpp"
#include "test_client.hpp"

namespace cdn::control {
namespace {

using namespace std::chrono_literals;
using nlohmann::json;
using test::http::status;

TEST(ParseNodesTest, ReadsNamesAndAddresses) {
    const auto nodes = parseNodes("a=host:1,b=::1:65535", "edge");
    ASSERT_EQ(nodes.size(), 2U);
    EXPECT_EQ(nodes[0].name, "a");
    EXPECT_EQ(nodes[1].address.host, "::1");
    EXPECT_EQ(nodes[1].address.port, 65'535);
    EXPECT_TRUE(parseNodes("", "edge").empty());
    for (const auto* bad : {"a", "a=b", "=b:1", "a=:1", "a=b:0", "a=b:65536", "a=b:x", "a=b:1,,"}) {
        EXPECT_THROW(static_cast<void>(parseNodes(bad, "edge")), common::ConfigError) << bad;
    }
}

/// A node whose counters and logs the test sets.
class FakeNode {
public:
    explicit FakeNode(common::LoggerPtr logger) : pool_(1, logger) {
        common::ServerConfig config;
        config.port = 0;
        server_ = network::HttpServer::create(
            pool_.context(), config,
            [this](const network::Request& request, const network::RequestContext&)
                -> boost::asio::awaitable<network::Reply> { co_return answer(request); },
            std::move(logger));
        server_->start();
    }
    ~FakeNode() {
        pool_.stop();
        pool_.join();
    }

    /// A status with this many requests, all of them hits of 100 bytes in 1 ms.
    void count(int requests, int uptime, int startId = 1) {
        const std::scoped_lock lock(mutex_);
        status_ = {{"start_id", startId},
                   {"uptime_seconds", uptime},
                   {"requests", requests},
                   {"sent_bytes", requests * 100},
                   {"responses", {0, requests, 0, 0, 0}},
                   {"latency", {{"counts", {0, requests, 0}}, {"sum_seconds", requests / 1000.0}}},
                   {"process", {{"cpu_seconds", uptime / 2.0}, {"memory_bytes", 5000}}},
                   {"cache", {{"hit", requests}, {"miss", 0}}},
                   {"origin", {{"requests", 0}, {"failures", 0}}}};
    }
    void setRaw(std::string text) {
        const std::scoped_lock lock(mutex_);
        raw_ = std::move(text);
    }
    void log(json entry) {
        const std::scoped_lock lock(mutex_);
        entry["seq"] = ++seq_;
        entries_.push_back(std::move(entry));
    }
    void logRequest(const std::string& url, const json& client = "10.0.0.1", std::int64_t atMs = 0) {
        log({{"type", "access"}, {"at_ms", atMs == 0 ? now() : atMs}, {"client", client},
             {"method", "GET"}, {"url", url}, {"status", 200}, {"sent_bytes", 1},
             {"duration_ms", 0.5}, {"cache_result", "HIT"}});
    }
    /// Forgets the oldest entries, as a full buffer does.
    void forget(std::size_t count) {
        const std::scoped_lock lock(mutex_);
        entries_.erase(entries_.begin(), entries_.begin() + static_cast<std::ptrdiff_t>(count));
    }
    static std::int64_t now() {
        return std::chrono::duration_cast<std::chrono::milliseconds>(
                   std::chrono::system_clock::now().time_since_epoch()).count();
    }

    [[nodiscard]] NodeAddress address() const { return {"127.0.0.1", server_->port()}; }

private:
    network::Reply answer(const network::Request& request) {
        const std::scoped_lock lock(mutex_);
        EXPECT_EQ(request[test::http::field::authorization], "Bearer secret-token");
        if (request.target().starts_with("/cdn/status")) {
            return network::makeTextReply(request, status::ok, "application/json",
                                          raw_.empty() ? status_.dump() : raw_);
        }
        const network::Query query(request.target());
        const auto after = query.number("start", 0) == 77U ? *query.number("after", 0) : 0;
        const auto limit = *query.number("limit", 0);
        json page = json::array();
        const auto first = entries_.empty() ? seq_ + 1 : entries_.front()["seq"].get<std::uint64_t>();
        for (const auto& entry : entries_) {
            if (entry["seq"] > after && page.size() < limit) {
                page.push_back(entry);
            }
        }
        return network::makeJsonReply(request, status::ok,
                                      {{"start_id", 77},
                                       {"last_seq", seq_},
                                       {"lost", first > after + 1 ? first - after - 1 : 0},
                                       {"entries", page}});
    }

    std::mutex mutex_;
    json status_;
    std::string raw_;
    std::vector<json> entries_;
    std::uint64_t seq_ = 0;
    network::IoThreadPool pool_;
    std::shared_ptr<network::HttpServer> server_;
};

class CollectorTest : public ::testing::Test {
protected:
    void SetUp() override {
        const char* const url = std::getenv("TEST_DATABASE_URL");
        const char* const redisHost = std::getenv("TEST_REDIS_HOST");
        if (!url || !redisHost) {
            GTEST_SKIP() << "needs PostgreSQL and Redis; run scripts/api-test.ps1";
        }
        serverUrl_ = url;
        name_ = "test_" + std::to_string(std::random_device{}());
        pqxx::connection server(serverUrl_);
        pqxx::nontransaction(server).exec("CREATE DATABASE " + name_);
        database_ = std::make_unique<database::Pool>(serverUrl_ + "/" + name_);
        database::migrate(*database_, CDN_MIGRATIONS_DIR);
        redis_ = std::make_unique<database::Redis>(database::Redis::Address{redisHost, 6379, ""});
        logger_ = std::make_shared<spdlog::logger>("test",
                                                   std::make_shared<spdlog::sinks::null_sink_mt>());
        pool_ = std::make_unique<network::IoThreadPool>(2, logger_);
        client_ = std::make_unique<NodeClient>(pool_->context(), "secret-token");
        router_ = std::make_unique<FakeNode>(logger_);
        edge_ = std::make_unique<FakeNode>(logger_);
        registerFirstNodes(*database_, {{"edge-" + name_, "edge", edge_->address()}}, {});
        collector_ = newCollector();
        collector_->maintain();  // Creates the partitions.
    }
    void TearDown() override {
        collector_.reset();
        client_.reset();
        if (pool_) {
            pool_->stop();
            pool_->join();
        }
        pool_.reset();
        database_.reset();
        if (!name_.empty()) {
            pqxx::connection server(serverUrl_);
            pqxx::nontransaction(server).exec("DROP DATABASE IF EXISTS " + name_ + " WITH (FORCE)");
        }
    }

    std::unique_ptr<Collector> newCollector() {
        return std::make_unique<Collector>(
            *database_, *redis_, *client_,
            std::vector<FixedNode>{{"router-" + name_, "router", router_->address()}}, 7, logger_);
    }
    std::string sql(const std::string& query) {
        return database_->transact([&](pqxx::work& tx) {
            const auto value = tx.exec(query).one_row()[0];
            return value.is_null() ? "null" : value.as<std::string>();
        });
    }
    std::string routerSum(const std::string& column, int resolution = 10) {
        return sql("SELECT sum(" + column + ") FROM traffic_metrics WHERE node_role = 'router' AND "
                   "resolution_s = " + std::to_string(resolution));
    }

    std::string serverUrl_;
    std::string name_;
    common::LoggerPtr logger_;
    std::unique_ptr<database::Pool> database_;
    std::unique_ptr<database::Redis> redis_;
    std::unique_ptr<network::IoThreadPool> pool_;
    std::unique_ptr<NodeClient> client_;
    std::unique_ptr<FakeNode> router_;
    std::unique_ptr<FakeNode> edge_;
    std::unique_ptr<Collector> collector_;
};

TEST_F(CollectorTest, StoresDifferencesOfCounters) {
    // On a full ten seconds, so that it is certain which visits share a row.
    const auto start = std::chrono::floor<std::chrono::minutes>(std::chrono::system_clock::now()) - 1min;
    edge_->count(0, 1);
    router_->count(1000, 100);
    collector_->collect(start);
    EXPECT_EQ(routerSum("requests"), "null");  // Nobody knows when these happened.
    router_->count(1050, 105);
    collector_->collect(start + 5s);
    router_->count(1060, 109);
    collector_->collect(start + 9s);
    router_->count(1100, 114);
    collector_->collect(start + 14s);
    EXPECT_EQ(sql("SELECT string_agg(requests::text, ',' ORDER BY bucket_start) FROM "
                  "traffic_metrics WHERE node_role = 'router'"), "60,40");
    EXPECT_EQ(sql("SELECT sum_arrays(latency_buckets) FROM traffic_metrics WHERE node_role = 'router'"),
              "{0,100,0}");
    EXPECT_EQ(sql("SELECT sum(sent_bytes) FROM bandwidth_metrics WHERE node_role = 'router'"), "10000");
    EXPECT_EQ(routerSum("cache_hits"), "100");
    EXPECT_EQ(sql("SELECT round(max(cpu_percent)::numeric) FROM traffic_metrics "
                  "WHERE node_role = 'router'"), "50");

    // A restarted node begins at zero again; what it has counted since then is new.
    router_->count(7, 2, 2);
    collector_->collect(start + 19s);
    EXPECT_EQ(routerSum("requests"), "107");
    // A restart is also noticed if the new counters are higher than the old ones.
    router_->count(9, 3, 3);
    collector_->collect(start + 25s);
    EXPECT_EQ(routerSum("requests"), "116");
    // The computer slept for half an hour, and later its clock was set back.
    router_->count(10, 4, 3);
    collector_->collect(start + 30min);
    router_->count(11, 5, 3);
    collector_->collect(start + 26s);
    EXPECT_EQ(routerSum("requests"), "118");
    router_->count(20, 11, 3);
    collector_->collect(start + 32s);

    collector_->maintain();
    collector_->maintain();  // Must not count anything twice.
    EXPECT_EQ(routerSum("requests", 60), "127");
    EXPECT_EQ(routerSum("requests", 3600), "127");
    EXPECT_EQ(sql("SELECT latency_buckets FROM traffic_metrics WHERE node_role = 'router' "
                  "AND resolution_s = 60 ORDER BY bucket_start LIMIT 1"), "{0,126,0}");

    const auto state = json::parse(*redis_->get("node:router-" + name_));
    EXPECT_EQ(state["status"]["requests"], 20);
    EXPECT_NEAR(state["rates"]["requests_per_second"].get<double>(), 1.5, 0.01);
}

TEST_F(CollectorTest, StoresLogsOnce) {
    router_->count(1, 1);
    edge_->count(1, 1);
    router_->logRequest("site/a");
    router_->logRequest(std::string("site/\xff\0'", 8), "fe80::1%eth0");
    router_->logRequest("site/old", "10.0.0.1", FakeNode::now() - 5 * 86'400'000LL);
    router_->logRequest("site/future", "10.0.0.1", FakeNode::now() + 900 * 86'400'000LL);
    router_->log({{"type", "event"}, {"at_ms", FakeNode::now()}, {"level", "warning"},
                  {"category", "edge"}, {"message", "edge edge-1 is unhealthy"}});
    collector_->collect(std::chrono::system_clock::now());
    collector_->collect(std::chrono::system_clock::now());
    // A new API server does not know where the old one stopped.
    collector_ = newCollector();
    collector_->collect(std::chrono::system_clock::now());
    EXPECT_EQ(sql("SELECT count(*) FROM access_logs"), "2");  // Not those with a wrong time.
    EXPECT_EQ(sql("SELECT count(*) FROM access_logs WHERE client = '10.0.0.1'"), "1");
    EXPECT_EQ(sql("SELECT string_agg(category || level, ',') FROM error_logs"), "edgewarning");

    // More than one page, and then a buffer that has overflowed.
    for (int i = 0; i < 4500; ++i) {
        router_->logRequest("site/many");
    }
    collector_->collect(std::chrono::system_clock::now());
    EXPECT_EQ(sql("SELECT count(*) FROM access_logs WHERE url = 'site/many'"), "4500");
    for (int i = 0; i < 10; ++i) {
        router_->logRequest("site/lost");
    }
    router_->forget(4505 + 4);
    collector_->collect(std::chrono::system_clock::now());
    EXPECT_EQ(sql("SELECT count(*) FROM access_logs WHERE url = 'site/lost'"), "6");
    EXPECT_EQ(sql("SELECT count(*) FROM error_logs WHERE message LIKE '4 log entries were lost%'"), "1");
}

TEST_F(CollectorTest, NotesWhenNodesComeAndGo) {
    const auto events = [&] {
        return sql("SELECT string_agg(kind, ',' ORDER BY id) FROM node_events "
                   "WHERE node_name LIKE 'edge-%'");
    };
    const auto now = std::chrono::system_clock::now();
    router_->count(1, 1);
    edge_->count(1, 1);
    collector_->collect(now);
    collector_->collect(now + 5s);
    EXPECT_EQ(events(), "online");
    edge_.reset();
    router_->count(5, 6);
    collector_->collect(now + 10s);
    collector_->collect(now + 15s);
    EXPECT_EQ(events(), "online,offline");
    EXPECT_EQ(routerSum("requests"), "4");  // The others are still collected.
    collector_ = newCollector();
    collector_->collect(now + 20s);
    EXPECT_EQ(events(), "online,offline");  // Known from before.
}

TEST_F(CollectorTest, SurvivesNonsense) {
    const auto now = std::chrono::system_clock::now();
    router_->count(1, 1);
    collector_->collect(now);
    for (const auto* text : {"not json", "[]", "{}", R"({"uptime_seconds": "x"})", "null"}) {
        edge_->setRaw(text);
        router_->count(2, 6);
        EXPECT_NO_THROW(collector_->collect(now + 5s)) << text;
    }
    EXPECT_EQ(routerSum("requests"), "1");
}

TEST_F(CollectorTest, RunsAndStopsInTheBackground) {
    router_->count(1, 1);
    edge_->count(1, 1);
    router_->logRequest("site/a");
    collector_->start(10ms);
    const auto deadline = std::chrono::steady_clock::now() + 10s;
    while (sql("SELECT count(*) FROM access_logs") != "1" &&
           std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(10ms);
    }
    collector_->stop();
    EXPECT_EQ(sql("SELECT count(*) FROM access_logs"), "1");
    registerFirstNodes(*database_, {{"other", "edge", {"h", 1}}}, {{"o", "origin", {"h", 2}}});
    EXPECT_EQ(sql("SELECT count(*) FROM edge_nodes"), "1");  // There was one already.
    EXPECT_EQ(sql("SELECT host || port FROM origin_servers"), "h2");
}

}  // namespace
}  // namespace cdn::control
