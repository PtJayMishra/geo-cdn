// Tests of the operations for running the CDN: edges, origins, routing, cache,
// configuration, analytics and logs, and of the reconciler that brings changes to the
// nodes. See api_test.cpp for how to run them.

#include <mutex>
#include <set>

#include <boost/asio/co_spawn.hpp>
#include <boost/asio/use_future.hpp>
#include <boost/beast/core/buffers_to_string.hpp>
#include <boost/beast/websocket.hpp>

#include "api_fixture.hpp"
#include "common/config.hpp"
#include "control/reconciler.hpp"

namespace cdn::api {
namespace {

using namespace std::chrono_literals;

json edgeForm(const std::string& name, int port, const std::string& state = "enabled") {
    return {{"name", name}, {"host", "127.0.0.1"}, {"port", port}, {"region", "test"},
            {"weight", 1}, {"desired_state", state}};
}

json originForm(const std::string& name, int port, int priority = 100) {
    return {{"name", name}, {"host", "127.0.0.1"}, {"port", port}, {"priority", priority},
            {"enabled", true}, {"connect_timeout_ms", 1000}, {"read_timeout_ms", 1000},
            {"stale_if_error_ms", 5000}};
}

/// Takes settings and purges like a real node, checking them with the same code.
class StandIn {
public:
    StandIn(std::string role, common::LoggerPtr logger) : role_(std::move(role)), pool_(1, logger) {
        common::ServerConfig config;
        config.port = 0;
        server_ = network::HttpServer::create(
            pool_.context(), config,
            [this](const network::Request& request, const network::RequestContext&)
                -> boost::asio::awaitable<network::Reply> { co_return answer(request); },
            std::move(logger));
        server_->start();
    }
    ~StandIn() {
        pool_.stop();
        pool_.join();
    }

    [[nodiscard]] int port() const { return server_->port(); }
    [[nodiscard]] json settings() const {
        const std::scoped_lock lock(mutex_);
        return settings_;
    }
    [[nodiscard]] std::vector<std::string> purges() const {
        const std::scoped_lock lock(mutex_);
        return purges_;
    }

    std::atomic<std::int64_t> version{0};
    std::atomic<bool> refuse{false};
    std::atomic<int> puts{0};

private:
    network::Reply answer(const network::Request& request) {
        const std::scoped_lock lock(mutex_);
        const std::string_view target = request.target();
        if (target == "/") {  // As an origin, asked by a test of the connection.
            EXPECT_EQ(request.count(field::authorization), 0U);
            return network::makeTextReply(request, status::ok, "text/plain", "home");
        }
        EXPECT_EQ(request[field::authorization], "Bearer secret-token");
        if (target == "/cdn/status") {
            return network::makeJsonReply(request, status::ok, {{"config_version", version.load()}});
        }
        if (target.starts_with("/cdn/cache/objects")) {
            objectsQuery = std::string{target};
            return network::makeJsonReply(
                request, status::ok,
                {{"objects", {{{"url", "site/a b"}, {"status", 200}, {"content_type", "text/css"},
                               {"size_bytes", 5}, {"stored_at", 1'800'000'000},
                               {"expires_at", 1'800'000'060}, {"in_memory", true}}}},
                 {"more", true}});
        }
        const auto body = json::parse(request.body());
        if (target == "/cache/purge") {
            purges_.push_back(request.body());
            return network::makeJsonReply(request, status::ok, {{"purged", true}});
        }
        EXPECT_EQ(target, "/cdn/config");
        ++puts;
        try {
            if (refuse) {
                throw common::ConfigError("not today");
            }
            if (role_ == "router") {
                static_cast<void>(common::parseRouterSettings(body.at("router")));
            } else {
                common::EdgeSettings defaults;
                defaults.origins.emplace_back();
                static_cast<void>(common::parseEdgeSettings(body.at("edge"), defaults));
            }
        } catch (const common::ConfigError& error) {
            return network::makeErrorReply(request, status::unprocessable_entity, error.what());
        }
        settings_ = body.at(role_);
        version = body.at("version").get<std::int64_t>();
        return network::makeJsonReply(request, status::ok, {{"version", version.load()}});
    }

public:
    std::string objectsQuery;

private:
    const std::string role_;
    mutable std::mutex mutex_;
    json settings_;
    std::vector<std::string> purges_;
    network::IoThreadPool pool_;
    std::shared_ptr<network::HttpServer> server_;
};

class OperationTest : public ApiTest {
protected:
    void SetUp() override {
        ApiTest::SetUp();
        if (IsSkipped()) {
            return;
        }
        user_ = std::make_unique<Browser>(loggedIn());
    }

    /// Fails the test unless the answer has this status; returns its data.
    json expect(status code, const Browser::Result& result) {
        EXPECT_EQ(result.code, code) << result.body;
        return result.body.is_object() ? result.body.value("data", json(nullptr)) : json(nullptr);
    }
    json get(const std::string& path) { return expect(status::ok, user_->get(path)); }
    /// The names of the fields that were refused.
    std::set<std::string> problems(verb method, const std::string& path, const json& body) {
        const auto result = user_->send(method, path, body);
        EXPECT_EQ(result.code, status::unprocessable_entity) << result.body;
        std::set<std::string> names;
        for (const auto& item : result.body["error"]["fields"].items()) {
            names.insert(item.key());
        }
        return names;
    }
    void sql(const std::string& statement) {
        database_->transact([&](pqxx::work& tx) { tx.exec(statement); });
    }
    /// What the collector would have stored about a node.
    void setLive(const std::string& node, json live) {
        live["status"].update({{"uptime_seconds", 5}, {"process", {{"memory_bytes", 1000}}}});
        redis_->set("node:" + node, live.dump(), 30s);
    }

    std::unique_ptr<Browser> user_;
};

TEST_F(OperationTest, ManagesEdges) {
    EXPECT_EQ(get("/api/edges"), json::array());
    const auto version = get("/api/config")["version"].get<int>();
    const auto a = expect(status::created, user_->send(verb::post, "/api/edges", edgeForm("a", 1)));
    EXPECT_EQ(a["state"], "offline");
    EXPECT_EQ(a["reasons"].size(), 1U);
    EXPECT_TRUE(a["current"].is_null());
    EXPECT_EQ(changes_, 1);
    EXPECT_GT(get("/api/config")["version"].get<int>(), version);
    const auto path = "/api/edges/" + a["id"].dump();
    EXPECT_EQ(get(path), a);
    expect(status::conflict, user_->send(verb::post, "/api/edges", edgeForm("a", 2)));
    expect(status::conflict, user_->send(verb::post, "/api/edges", edgeForm("b", 1)));

    // The only edge has to stay.
    expect(status::conflict, user_->send(verb::delete_, path));
    expect(status::conflict, user_->send(verb::put, path, edgeForm("a", 1, "maintenance")));
    expect(status::created, user_->send(verb::post, "/api/edges", edgeForm("b", 2)));
    const auto changed =
        expect(status::ok, user_->send(verb::put, path, edgeForm("a", 1, "maintenance")));
    EXPECT_EQ(changed["state"], "maintenance");
    expect(status::no_content, user_->send(verb::delete_, path));
    expect(status::not_found, user_->get(path));
    expect(status::not_found, user_->get("/api/edges/abc"));

    auto wrong = edgeForm("a b", 0);
    wrong["weight"] = 101;
    wrong["desired_state"] = "off";
    wrong["extra"] = 1;
    wrong["region"] = 5;
    EXPECT_EQ(problems(verb::post, "/api/edges", wrong),
              (std::set<std::string>{"name", "port", "weight", "desired_state", "extra", "region"}));
    for (const std::string host : {"169.254.169.254", "::ffff:169.254.1.1", "fe80::1", "0.0.0.0",
                                   "a b", "http://x", ""}) {
        auto form = edgeForm("c", 3);
        form["host"] = host;
        EXPECT_EQ(problems(verb::post, "/api/edges", form), (std::set<std::string>{"host"})) << host;
    }
    EXPECT_EQ(sqlNumber("SELECT count(*) FROM audit_logs WHERE action LIKE 'edge.%'"), 4);
}

TEST_F(OperationTest, ManagesOrigins) {
    StandIn server("origin", logger_);
    const auto main = expect(status::created, user_->send(verb::post, "/api/origins",
                                                          originForm("main", server.port())));
    const auto backup =
        expect(status::created, user_->send(verb::post, "/api/origins", originForm("backup", 1, 50)));
    EXPECT_EQ(get("/api/origins")[0]["name"], "backup");  // By priority.
    const auto path = [](const json& origin) { return "/api/origins/" + origin["id"].dump(); };
    const auto reached = expect(status::ok, user_->send(verb::post, path(main) + "/test"));
    EXPECT_EQ(reached["reachable"], true) << reached;
    EXPECT_EQ(reached["status"], 200);
    const auto refused = expect(status::ok, user_->send(verb::post, path(backup) + "/test"));
    EXPECT_EQ(refused["reachable"], false);
    EXPECT_TRUE(refused["status"].is_null());
    EXPECT_FALSE(refused["error"].get<std::string>().empty());

    auto form = originForm("backup", 1, 50);
    form["enabled"] = false;
    EXPECT_EQ(expect(status::ok, user_->send(verb::put, path(backup), form))["state"], "disabled");
    expect(status::conflict, user_->send(verb::delete_, path(main)));
    expect(status::no_content, user_->send(verb::delete_, path(backup)));
    expect(status::not_found, user_->send(verb::put, path(backup), form));
    form["port"] = "80";
    form["priority"] = -1;
    form["read_timeout_ms"] = 1e30;
    EXPECT_EQ(problems(verb::post, "/api/origins", form),
              (std::set<std::string>{"port", "priority", "read_timeout_ms"}));
}

TEST_F(OperationTest, BringsSettingsToTheNodes) {
    StandIn router("router", logger_);
    StandIn edge("edge", logger_);
    const auto name = "edge-" + name_;
    const std::vector<control::FixedNode> routers{
        {"router-" + name_, "router", {"127.0.0.1", static_cast<std::uint16_t>(router.port())}}};
    fixedNodes_ = routers;
    start({"https://cdn.example", false});
    user_ = std::make_unique<Browser>(loggedIn());
    control::Reconciler reconciler(*database_, *redis_, *nodes_, routers, logger_);
    reconciler.reconcile();
    EXPECT_EQ(router.puts, 0);  // Without an edge there is nothing to tell.

    const auto created =
        expect(status::created, user_->send(verb::post, "/api/edges", edgeForm(name, edge.port())));
    expect(status::created, user_->send(verb::post, "/api/origins", originForm("second", 2, 20)));
    expect(status::created, user_->send(verb::post, "/api/origins", originForm("first", 1, 10)));
    reconciler.reconcile();
    EXPECT_EQ(router.settings()["edges"][0]["name"], name);
    EXPECT_EQ(router.settings()["rate_limit"]["requests_per_second"], 200);
    EXPECT_EQ(edge.settings()["origins"][0]["name"], "first");
    EXPECT_EQ(edge.settings()["origins"][1]["name"], "second");
    EXPECT_EQ(edge.settings()["cache"]["stale_if_error_ms"], 5000);

    // Every kind of setting arrives.
    auto balancer = get("/api/loadbalancer/config");
    balancer["algorithm"] = "weighted";
    balancer["weights"][0]["weight"] = 7;
    const auto old = balancer;
    balancer = expect(status::ok, user_->send(verb::put, "/api/loadbalancer/config", balancer));
    auto delivery = get("/api/config");
    delivery["domains"] = {"Site.example"};
    delivery["response_headers"] = {{{"name", "X-A"}, {"value", "b"}}};
    delivery["compression"]["brotli"] = false;
    expect(status::ok, user_->send(verb::put, "/api/config", delivery));
    auto cache = get("/api/cache/config");
    cache["default_ttl_seconds"] = 60;
    const auto policy = [](const std::string& label, const std::string& prefix, bool enabled) {
        return json{{"name", label}, {"path_prefix", prefix}, {"edge_ttl_seconds", 5},
                    {"browser_ttl_seconds", nullptr}, {"bypass", false}, {"enabled", enabled}};
    };
    cache["policies"] = {policy("z", "/z", true), policy("off", "/off", false), policy("a", "/a", true)};
    cache = expect(status::ok, user_->send(verb::put, "/api/cache/config", cache));
    EXPECT_EQ(cache["policies"][0]["name"], "z");
    reconciler.reconcile();
    EXPECT_EQ(router.settings()["strategy"], "weighted");
    EXPECT_EQ(router.settings()["edges"][0]["weight"], 7);
    EXPECT_EQ(router.settings()["delivery"]["domains"], json({"Site.example"}));
    EXPECT_EQ(edge.settings()["compression"]["brotli"], false);
    EXPECT_EQ(edge.settings()["cache"]["default_ttl_seconds"], 60);
    ASSERT_EQ(edge.settings()["cache"]["rules"].size(), 2U);
    EXPECT_EQ(edge.settings()["cache"]["rules"][1]["path_prefix"], "/a");

    // Based on settings that somebody else has replaced in the meantime.
    expect(status::conflict, user_->send(verb::put, "/api/loadbalancer/config", old));

    const int before = router.puts;
    reconciler.reconcile();
    EXPECT_EQ(router.puts, before);  // Nothing has changed.
    router.version = 0;              // It lost its settings.
    reconciler.reconcile();
    EXPECT_EQ(router.puts, before + 1);

    // A refusal is reported, but not repeated for ever.
    edge.refuse = true;
    expect(status::ok, user_->send(verb::put, "/api/edges/" + created["id"].dump(),
                                   edgeForm(name, edge.port())));
    const int asked = edge.puts;
    reconciler.reconcile();
    reconciler.reconcile();
    EXPECT_EQ(edge.puts, asked + 1);
    const auto rollout = get("/api/config/rollout");
    EXPECT_EQ(rollout["nodes"][1]["name"], name);
    EXPECT_EQ(rollout["nodes"][1]["error"], "not today");
    const auto health = get("/api/edges/" + created["id"].dump() + "/health");
    EXPECT_EQ(health["events"][0]["kind"], "config_rejected");
    EXPECT_FALSE(get("/api/loadbalancer/events").empty());

    // The database was lost and has begun anew, while the nodes know version 500.
    edge.refuse = false;
    router.version = 500;
    reconciler.reconcile();
    EXPECT_GT(router.version, 500);
    EXPECT_EQ(router.version, edge.version);
}

TEST_F(OperationTest, DeliversPurgesAlsoLater) {
    StandIn edge("edge", logger_);
    expect(status::created, user_->send(verb::post, "/api/edges", edgeForm("here-" + name_, edge.port())));
    const auto away = expect(status::created,
                             user_->send(verb::post, "/api/edges", edgeForm("away-" + name_, 1)));
    control::Reconciler reconciler(*database_, *redis_, *nodes_, {}, logger_);
    const auto order = expect(status::accepted, user_->send(verb::post, "/api/cache/purge/url",
                                                            {{"url", "http://site/a"}}));
    EXPECT_EQ(order["deliveries"].size(), 2U);
    EXPECT_EQ(order["requested_by"], admin());
    expect(status::accepted, user_->send(verb::post, "/api/cache/purge/path", {{"path", "/img/"}}));
    expect(status::accepted, user_->send(verb::post, "/api/cache/purge/all", {{"confirm", true}}));
    reconciler.reconcile();
    reconciler.reconcile();
    EXPECT_EQ(edge.purges(), (std::vector<std::string>{R"({"url":"http://site/a"})",
                                                       R"({"path":"/img/"})", R"({"all":true})"}));
    const auto latest = get("/api/cache/purges?limit=1");
    ASSERT_EQ(latest.size(), 1U);
    EXPECT_FALSE(latest[0]["deliveries"][0]["delivered_at"].is_null());
    EXPECT_TRUE(latest[0]["deliveries"][1]["delivered_at"].is_null());

    StandIn back("edge", logger_);
    expect(status::ok, user_->send(verb::put, "/api/edges/" + away["id"].dump(),
                                   edgeForm("away-" + name_, back.port())));
    reconciler.reconcile();
    EXPECT_EQ(back.purges().size(), 3U);

    for (const std::string url : {"/a", "ftp://x/", "http://", ""}) {
        EXPECT_EQ(problems(verb::post, "/api/cache/purge/url", {{"url", url}}).size(), 1U) << url;
    }
    problems(verb::post, "/api/cache/purge/path", {{"path", "img"}});
    problems(verb::post, "/api/cache/purge/all", {{"confirm", false}});
    problems(verb::post, "/api/cache/purge/all", json::object());

    const auto objects = user_->get("/api/cache/objects?limit=1&prefix=a%26b&edge_id=" +
                                    get("/api/edges")[0]["id"].dump());
    EXPECT_EQ(objects.body["data"][0]["stored_at"], "2027-01-15T08:00:00Z") << objects.body;
    EXPECT_EQ(objects.body["next_cursor"], "site/a b");
    EXPECT_EQ(edge.objectsQuery, "/cdn/cache/objects?limit=1&prefix=a%26b&after=");
    expect(status::not_found, user_->get("/api/cache/objects?edge_id=999"));
}

TEST_F(OperationTest, RefusesInvalidSettings) {
    auto balancer = get("/api/loadbalancer/config");
    balancer["algorithm"] = "random";
    balancer["health_check"]["interval_ms"] = 1;
    balancer["health_check"].erase("enabled");
    EXPECT_EQ(problems(verb::put, "/api/loadbalancer/config", balancer),
              (std::set<std::string>{"algorithm", "health_check.interval_ms", "health_check.enabled"}));
    balancer = get("/api/loadbalancer/config");
    balancer["weights"] = {{{"edge_id", 999}, {"weight", 1}}};
    EXPECT_EQ(problems(verb::put, "/api/loadbalancer/config", balancer),
              (std::set<std::string>{"weights"}));

    const auto delivery = get("/api/config");
    const auto with = [&](const char* pointer, const json& value) {
        auto changed = delivery;
        changed[json::json_pointer(pointer)] = value;
        return problems(verb::put, "/api/config", changed);
    };
    using Names = std::set<std::string>;
    EXPECT_EQ(with("/domains", {"a b"}), Names{"domains"});
    EXPECT_EQ(with("/domains", "x"), Names{"domains"});
    EXPECT_EQ(with("/response_headers", {{{"name", "Via"}, {"value", "x"}}}), Names{"response_headers"});
    EXPECT_EQ(with("/response_headers", {{{"name", "X"}, {"value", "a\r\nSet-Cookie: b"}}}),
              Names{"response_headers"});
    EXPECT_EQ(with("/allowed_methods", {"TRACE"}), Names{"allowed_methods"});
    EXPECT_EQ(with("/rate_limit/burst", 0), Names{"rate_limit.burst"});
    EXPECT_EQ(with("/compression", nullptr).size(), 3U);

    auto cache = get("/api/cache/config");
    const json policy{{"name", "p"}, {"path_prefix", "x"}, {"edge_ttl_seconds", -1},
                      {"browser_ttl_seconds", 1.5}, {"bypass", false}, {"enabled", true}};
    cache["policies"] = {policy};
    EXPECT_EQ(problems(verb::put, "/api/cache/config", cache),
              (Names{"policies[0].path_prefix", "policies[0].edge_ttl_seconds",
                     "policies[0].browser_ttl_seconds"}));
    EXPECT_EQ(get("/api/config"), delivery);  // Nothing of all this was saved.
}

TEST_F(OperationTest, ShowsTheStateOfNodes) {
    const auto name = "edge-" + name_;
    const auto routerName = "router-" + name_;
    fixedNodes_ = {{routerName, "router", {"127.0.0.1", 1}}};
    start({"https://cdn.example", false});
    user_ = std::make_unique<Browser>(loggedIn());
    const auto edge = expect(status::created, user_->send(verb::post, "/api/edges", edgeForm(name, 1)));
    expect(status::created, user_->send(verb::post, "/api/origins", originForm("main", 1)));
    const auto version = get("/api/config")["version"];
    const auto live = [&](bool working, const json& used) {
        setLive(name, {{"rates", {{"requests_per_second", 2.5}, {"sent_bytes_per_second", 10.0},
                                  {"cpu_percent", 12.5}}},
                       {"status", {{"config_version", used},
                                   {"cache", {{"hit", 3}, {"miss", 1}, {"disk_entries", 4}}},
                                   {"origins", {{{"name", "main"}, {"working", working}}}}}}});
    };
    const auto router = [&](bool healthy) {
        setLive(routerName, {{"status", {{"edges", {{{"name", name}, {"healthy", healthy}}}}}}});
    };
    const auto state = [&] { return get("/api/edges")[0]["state"]; };
    live(true, version);
    router(true);
    EXPECT_EQ(state(), "online");
    EXPECT_EQ(get("/api/edges")[0]["current"]["cpu_percent"], 12.5);
    EXPECT_EQ(get("/api/origins")[0]["state"], "online");
    EXPECT_EQ(get("/api/cache/stats")["total"]["hit_ratio"], 0.75);
    EXPECT_EQ(get("/api/dashboard/overview")["edges_online"], 1);
    router(false);
    EXPECT_EQ(state(), "offline");
    router(true);
    live(false, version);
    EXPECT_EQ(state(), "degraded");
    EXPECT_EQ(get("/api/origins")[0]["state"], "offline");
    live(true, 0);
    EXPECT_EQ(state(), "online");  // The settings are only just new.
    sql("UPDATE cdn_configurations SET created_at = now() - interval '1 minute'");
    EXPECT_EQ(state(), "degraded");
    live(true, version);
    sql("INSERT INTO traffic_metrics VALUES (10, '" + name + "', now(), 'edge', 100, "
        "'{0,90,0,0,10}', 1, '{100}')");
    EXPECT_EQ(state(), "degraded");
    EXPECT_EQ(get("/api/edges")[0]["reasons"].size(), 1U);
    std::map<std::string, json> parts;
    for (const auto& part : get("/api/system/status")) {
        parts[part["kind"]] = part;
    }
    EXPECT_EQ(parts.size(), 6U);
    EXPECT_EQ(parts["edge"]["state"], "degraded");
    EXPECT_EQ(parts["router"]["state"], "online");
    EXPECT_EQ(get("/api/system/metrics")[1]["memory_bytes"], 1000);
}

TEST_F(OperationTest, ComputesAnalytics) {
    expect(status::created, user_->send(verb::post, "/api/edges", edgeForm("a", 1)));
    expect(status::created, user_->send(verb::post, "/api/edges", edgeForm("b", 2)));
    const auto row = [&](const std::string& node, const std::string& role, const std::string& time,
                         int requests, int errors, const std::string& buckets, int hits, int misses) {
        sql("INSERT INTO traffic_metrics (resolution_s, node_name, bucket_start, node_role, requests, "
            "by_status_class, latency_sum_s, latency_buckets, cache_hits, cache_misses, "
            "origin_failures) VALUES (10, '" + node + "', " + time + ", '" + role + "', " +
            std::to_string(requests) + ", '{0," + std::to_string(requests - errors) + ",0,0," +
            std::to_string(errors) + "}', " + std::to_string(requests) + " * 0.002, '" + buckets +
            "', " + std::to_string(hits) + ", " + std::to_string(misses) + ", 1)");
        sql("INSERT INTO bandwidth_metrics VALUES (10, '" + node + "', " + time + ", '" + role +
            "', " + std::to_string(requests * 100) + ")");
    };
    // Two intervals with a gap of one between them.
    const std::string base = "date_trunc('hour', now()) - interval '2 hours'";
    const std::string later = base + " + interval '20 seconds'";
    row("r", "router", base, 100, 0, "{0,0,100}", 0, 0);
    row("r", "router", later, 100, 20, "{0,0,0,0,0,0,0,100}", 0, 0);
    row("a", "edge", base, 75, 0, "{75}", 60, 15);
    row("b", "edge", later, 25, 5, "{25}", 15, 10);
    const auto period = database_->transact([&](pqxx::work& tx) {
        const auto times = tx.exec("SELECT to_char(" + base + ", 'YYYY-MM-DD\"T\"HH24:MI:SS\"Z\"'), "
                                   "to_char(" + base + " + interval '1 minute', "
                                   "'YYYY-MM-DD\"T\"HH24:MI:SS\"Z\"')").one_row();
        return "?from=" + times[0].as<std::string>() + "&to=" + times[1].as<std::string>();
    });

    const auto requests = get("/api/analytics/requests" + period);
    EXPECT_EQ(requests["resolution_seconds"], 10);
    ASSERT_EQ(requests["times"].size(), 5U);
    EXPECT_EQ(requests["lines"][1]["name"], "2xx");
    EXPECT_EQ(requests["lines"][1]["values"], json::parse("[100, null, 80, null, null]"));
    EXPECT_EQ(requests["lines"][1]["total"], 180);
    EXPECT_EQ(get("/api/analytics/requests" + period + "&node=a")["lines"][1]["total"], 75);
    EXPECT_EQ(get("/api/dashboard/bandwidth" + period)["lines"][0]["total"], 20000);
    EXPECT_EQ(get("/api/dashboard/cache" + period)["lines"][0]["total"], 75);  // Both edges.
    const auto latency = get("/api/analytics/latency" + period);
    EXPECT_NEAR(latency["lines"][0]["total"].get<double>(), 2, 1e-6);
    // Percentiles of the whole period come from all requests, not from averages.
    EXPECT_LE(latency["lines"][1]["total"].get<double>(), 2.5);
    EXPECT_GT(latency["lines"][2]["total"].get<double>(), 50);
    const auto errors = get("/api/analytics/errors" + period);
    EXPECT_EQ(errors["lines"][1]["total"], 20);
    EXPECT_EQ(errors["lines"][2]["total"], 2);
    const auto shares = get("/api/analytics/edge-distribution" + period);
    EXPECT_EQ(shares[0]["share"], 0.75);
    EXPECT_EQ(shares[1]["failures"], 5);

    const auto overview = get("/api/dashboard/overview" + period);
    EXPECT_EQ(overview["requests"], 200);
    EXPECT_EQ(overview["error_ratio"], 0.1);
    EXPECT_EQ(overview["hit_ratio"], 0.75);
    EXPECT_EQ(overview["by_status_class"]["5xx"], 20);
    EXPECT_EQ(overview["edges_total"], 2);
    // Without any request there is no ratio, which is not the same as zero.
    const auto empty = get("/api/dashboard/overview?from=2020-01-01T00:00:00Z&to=2020-01-02T00:00:00Z");
    EXPECT_EQ(empty["requests"], 0);
    EXPECT_TRUE(empty["hit_ratio"].is_null());
    EXPECT_EQ(get("/api/analytics/requests?from=2020-01-01T00:00:00Z&to=2020-01-08T00:00:00Z")
                  ["resolution_seconds"], 3600);
    const auto edge = get("/api/edges/" + get("/api/edges")[0]["id"].dump() + "/metrics" + period);
    EXPECT_EQ(edge["lines"][0]["total"], 75);
    for (const std::string wrong : {"from=x", "from=2026-01-02T00:00:00Z&to=2026-01-01T00:00:00Z",
                                    "from=1990-01-01T00:00:00Z"}) {
        expect(status::unprocessable_entity, user_->get("/api/dashboard/traffic?" + wrong));
    }
}

TEST_F(OperationTest, ListsLogs) {
    sql("SELECT create_log_partitions(2, 7)");
    // All at the same moment: the time alone would not be enough to turn pages.
    sql("INSERT INTO access_logs SELECT date_trunc('second', now()) - interval '1 minute', "
        "CASE WHEN n % 2 = 0 THEN 'a' ELSE 'b' END, 1, n, 'edge', '10.0.0.1', 'GET', "
        "'site/100%/' || n, CASE WHEN n < 3 THEN 404 ELSE 200 END, 1, 1, "
        "CASE WHEN n = 5 THEN 'HIT' END FROM generate_series(1, 7) AS n");
    std::set<std::string> seen;
    std::string cursor;
    int pages = 0;
    do {
        const auto page = user_->get("/api/logs/access?limit=3" + cursor);
        ASSERT_EQ(page.code, status::ok) << page.body;
        for (const auto& entry : page.body["data"]) {
            EXPECT_TRUE(seen.insert(entry["url"].get<std::string>()).second);
        }
        const auto& next = page.body["next_cursor"];
        cursor = next.is_null() ? "" : "&cursor=" + next.get<std::string>();
    } while (!cursor.empty() && ++pages < 10);
    EXPECT_EQ(seen.size(), 7U);
    const auto count = [&](const std::string& query) {
        return get("/api/logs/access?" + query).size();
    };
    EXPECT_EQ(count("status=4xx"), 2U);
    EXPECT_EQ(count("status=200"), 5U);
    EXPECT_EQ(count("node=a"), 3U);
    EXPECT_EQ(count("cache_result=HIT"), 1U);
    EXPECT_EQ(count("search=100%25/7"), 1U);
    EXPECT_EQ(count("search=1_0"), 0U);
    EXPECT_EQ(count("to=2020-01-01T00:00:00Z"), 0U);
    for (const std::string wrong : {"status=6xx", "status=20", "cache_result=x", "cursor=1~2",
                                    "cursor=x~a~1~1", "limit=201", "from=x"}) {
        expect(status::unprocessable_entity, user_->get("/api/logs/access?" + wrong));
    }

    sql("INSERT INTO error_logs VALUES (now(), 'a', 1, 1, 'info', 'edge', 'edge x is healthy'), "
        "(now(), 'a', 1, 2, 'warning', 'origin', 'timeout'), (now(), 'a', 1, 3, 'error', 'cache', 'disk')");
    EXPECT_EQ(get("/api/logs/errors").size(), 3U);
    EXPECT_EQ(get("/api/logs/errors?level=error").size(), 1U);
    EXPECT_EQ(get("/api/logs/origin")[0]["message"], "timeout");
    EXPECT_EQ(get("/api/logs/cache").size(), 1U);
    EXPECT_EQ(get("/api/logs/edges?search=HEALTHY").size(), 1U);
    expect(status::unprocessable_entity, user_->get("/api/logs/errors?level=loud"));
}

TEST_F(OperationTest, EveryOperationChecksItsPermission) {
    auto anonymous = browser();
    auto viewer = userWithRole(*user_, "viewer");
    const std::set<std::string> allowed{"", "metrics.read", "nodes.read", "cache.read", "config.read"};
    int refused = 0;
    for (const auto& [route, permission] : router_->describe()) {
        const auto space = route.find(' ');
        const auto method = test::http::string_to_verb(route.substr(0, space));
        auto path = route.substr(space + 1);
        if (const auto id = path.find("{id}"); id != std::string::npos) {
            path.replace(id, 4, "1");
        }
        if (!permission.empty()) {
            EXPECT_EQ(anonymous.send(method, path, json::object()).code, status::unauthorized) << route;
        }
        if (!allowed.contains(permission)) {
            EXPECT_EQ(viewer.send(method, path, json::object()).code, status::forbidden) << route;
            ++refused;
        }
    }
    EXPECT_EQ(router_->describe().size(), 64U);
    EXPECT_GT(refused, 20);
}

/// An open dashboard.
class LiveClient {
public:
    /// The status with which the server answers the attempt to connect.
    status connect(std::uint16_t port, const std::string& cookie, const std::string& origin) {
        socket_.next_layer().connect({test::asio::ip::address_v4::loopback(), port});
        socket_.set_option(boost::beast::websocket::stream_base::decorator(
            [&](boost::beast::websocket::request_type& request) {
                request.set(field::cookie, "cdn_session=" + cookie);
                request.set(field::origin, origin);
            }));
        boost::beast::websocket::response_type response;
        boost::system::error_code error;
        socket_.handshake(response, "dashboard", "/api/live", error);
        return response.result();
    }
    json read() {
        boost::beast::flat_buffer buffer;
        socket_.read(buffer);
        return json::parse(boost::beast::buffers_to_string(buffer.data()));
    }

private:
    test::asio::io_context io_;
    boost::beast::websocket::stream<test::asio::ip::tcp::socket> socket_{io_};
};

TEST_F(OperationTest, SendsLiveUpdates) {
    const auto name = "edge-" + name_;
    expect(status::created, user_->send(verb::post, "/api/edges", edgeForm(name, 1)));
    expect(status::created, user_->send(verb::post, "/api/origins", originForm("main", 1)));
    const auto port = server_->port();
    const std::string own = "https://dashboard";
    EXPECT_EQ(LiveClient().connect(port, "", own), status::unauthorized);
    EXPECT_EQ(LiveClient().connect(port, user_->cookie, "https://evil.example"), status::forbidden);
    EXPECT_EQ(LiveClient().connect(port, user_->cookie, "null"), status::forbidden);
    LiveClient first;
    LiveClient second;
    ASSERT_EQ(first.connect(port, user_->cookie, own), status::switching_protocols);
    ASSERT_EQ(second.connect(port, user_->cookie, own), status::switching_protocols);
    EXPECT_EQ(live_->connections(), 2U);

    const auto live = [&](bool working) {
        setLive(name, {{"rates", {{"hits_per_second", 1.5}}},
                       {"status", {{"config_version", get("/api/config")["version"]},
                                   {"origins", {{{"name", "main"}, {"working", working}}}}}}});
    };
    live(true);
    live_->publishState();
    for (auto* client : {&first, &second}) {
        const auto message = client->read();
        EXPECT_EQ(message["type"], "metrics");
        EXPECT_EQ(message["hits_per_second"], 1.5);
        EXPECT_EQ(message["edges"][0]["state"], "online");
    }
    live(false);
    live_->publishState();
    std::set<std::string> ill;
    for (int i = 0; i < 2; ++i) {
        const auto message = first.read();
        ASSERT_EQ(message["type"], "event") << message;
        EXPECT_EQ(message["event"]["kind"], "degraded");
        ill.insert(message["event"]["node"].get<std::string>());
    }
    EXPECT_EQ(ill, (std::set<std::string>{name, "main"}));
    EXPECT_EQ(first.read()["edges"][0]["state"], "degraded");
    live_->publishState();
    EXPECT_EQ(first.read()["type"], "metrics");  // Nothing new, so no second event.
    live(true);
    live_->publishState();
    EXPECT_EQ(first.read()["event"]["kind"], "online");

    // An open dashboard does not hold up the end of the server.
    const auto started = std::chrono::steady_clock::now();
    test::asio::co_spawn(pool_->context(), server_->shutdown(), test::asio::use_future).get();
    EXPECT_LT(std::chrono::steady_clock::now() - started, 3s);
}

}  // namespace
}  // namespace cdn::api
