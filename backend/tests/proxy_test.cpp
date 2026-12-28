#include "proxy/proxy_handler.hpp"

#include <atomic>
#include <chrono>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>
#include <spdlog/sinks/null_sink.h>

#include "network/http_server.hpp"
#include "network/io_thread_pool.hpp"
#include "scripted_server.hpp"
#include "test_client.hpp"

namespace cdn::proxy {
namespace {

using namespace std::chrono_literals;
using test::always;
using test::Client;
using test::once;
using test::ScriptedServer;
using test::http::field;
using test::http::status;
using test::http::verb;

std::string reply(const std::string& body) {
    return "HTTP/1.1 200 OK\r\nContent-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body;
}

/// A port on which nothing listens.
std::uint16_t freePort() {
    test::asio::io_context io;
    return test::tcp::acceptor(io, {test::asio::ip::address_v4::loopback(), 0})
        .local_endpoint()
        .port();
}

class ProxyTest : public ::testing::Test {
protected:
    void SetUp() override {
        logger_ = std::make_shared<spdlog::logger>(
            "test", std::make_shared<spdlog::sinks::null_sink_mt>());
        pool_ = std::make_unique<network::IoThreadPool>(2, logger_);
        config_.proxy.connectTimeout = 200ms;
    }

    void TearDown() override {
        pool_->stop();
        pool_->join();
    }

    /// Starts a router in front of these ports, all taken to be healthy.
    std::uint16_t startRouter(std::initializer_list<std::uint16_t> ports,
                              const std::string& host = "127.0.0.1") {
        for (const auto port : ports) {
            config_.edges.push_back(
                {"edge-" + std::to_string(config_.edges.size()), host, port});
        }
        edgePool_ = std::make_shared<router::EdgePool>(config_);
        edges_ = edgePool_->snapshot()->edges;
        for (const auto& edge : edges_) {
            edge->recordProbe(true);
        }
        common::ServerConfig server;
        server.port = 0;
        router_ = network::HttpServer::create(
            pool_->context(), server,
            makeProxyHandler("router-test", pool_->context(), edgePool_, config_.proxy, logger_),
            logger_);
        router_->start();
        return router_->port();
    }

    common::RouterConfig config_;
    std::shared_ptr<router::EdgePool> edgePool_;
    router::EdgeList edges_;
    common::LoggerPtr logger_;
    std::unique_ptr<network::IoThreadPool> pool_;
    std::shared_ptr<network::HttpServer> router_;
};

TEST_F(ProxyTest, PassesRequestsToEdgesInTurn) {
    std::string seen;
    ScriptedServer a([&](ScriptedServer& self, test::tcp::socket& socket) {
        seen = self.readRequest(socket);
        ScriptedServer::send(socket,
                             "HTTP/1.1 200 OK\r\nX-Cache: HIT\r\nVia: 1.1 edge\r\n"
                             "Content-Length: 1\r\n\r\na");
    });
    ScriptedServer b(always(reply("b")));
    Client client(startRouter({a.port(), b.port()}));
    const auto response = client.get("/x%20y?z=1", {{field::host, "site.example"}});
    EXPECT_EQ(response.body(), "a");
    EXPECT_EQ(response["X-Cache"], "HIT");
    EXPECT_EQ(response[field::via], "1.1 edge, 1.1 router-test");
    EXPECT_EQ(client.get("/").body(), "b");
    EXPECT_TRUE(seen.starts_with("GET /x%20y?z=1 HTTP/1.1\r\n")) << seen;
    EXPECT_NE(seen.find("Host: site.example\r\n"), std::string::npos);
    EXPECT_NE(seen.find("X-Forwarded-For: 127.0.0.1\r\n"), std::string::npos);
    EXPECT_NE(seen.find("Via: 1.1 router-test\r\n"), std::string::npos);
}

TEST_F(ProxyTest, FindsEdgesByName) {
    // Closing each connection makes every request look up the address or reuse it.
    ScriptedServer edge(always("HTTP/1.1 200 OK\r\nConnection: close\r\nContent-Length: 2\r\n\r\nok"));
    const auto port = startRouter({edge.port()}, "localhost");
    std::vector<std::jthread> visitors;
    for (int i = 0; i < 4; ++i) {
        visitors.emplace_back([port] {
            Client client(port);
            for (int j = 0; j < 25; ++j) {
                EXPECT_EQ(client.get("/").body(), "ok");
            }
        });
    }
}

TEST_F(ProxyTest, DoesNotWaitLongForUnknownNames) {
    Client client(startRouter({80}, "no-such-edge.invalid"));
    const auto started = std::chrono::steady_clock::now();
    EXPECT_EQ(client.get("/").result(), status::bad_gateway);
    EXPECT_LT(std::chrono::steady_clock::now() - started, 1s);  // The limit is 200 ms.
}

TEST_F(ProxyTest, RefusesUnsupportedRequests) {
    ScriptedServer edge(always(reply("x")));
    Client client(startRouter({edge.port()}));
    EXPECT_EQ(client.send(verb::trace, "/").result(), status::not_implemented);
    EXPECT_EQ(client.get("http://evil.example/").result(), status::bad_request);
    EXPECT_EQ(edge.connections(), 0);
}

TEST_F(ProxyTest, UnreachableEdgeIsReplacedForAnyMethodAndTakenOut) {
    // Closes each time: the server is serial, and POST never reuses connections.
    ScriptedServer good(once(reply("good")));
    Client client(startRouter({freePort(), good.port()}));
    for (int i = 0; i < 8; ++i) {
        const auto response = client.send(i % 2 == 0 ? verb::get : verb::post, "/");
        EXPECT_EQ(response.result(), status::ok);
        EXPECT_EQ(response.body(), "good");
    }
    // Without a single health probe.
    EXPECT_FALSE(edges_[0]->healthy());
    EXPECT_TRUE(edges_[1]->healthy());
}

TEST_F(ProxyTest, RepeatsOnlySafeMethodsAfterSending) {
    ScriptedServer crashing(once(""));
    // Closes each time: the server is serial, and POST never reuses connections.
    ScriptedServer good(once(reply("good")));
    Client client(startRouter({crashing.port(), good.port()}));
    EXPECT_EQ(client.get("/").body(), "good");  // Edge 0 fails, edge 1 answers.
    EXPECT_EQ(client.send(verb::post, "/").result(), status::bad_gateway);
    EXPECT_EQ(client.send(verb::post, "/").body(), "good");
    EXPECT_TRUE(edges_[0]->healthy());  // One bad exchange is not an outage.
}

TEST_F(ProxyTest, ReportsWhyNoEdgeAnswered) {
    config_.healthCheck.unhealthyAfter = 1;
    Client client(startRouter({freePort(), freePort()}));
    EXPECT_EQ(client.get("/").result(), status::bad_gateway);
    const auto response = client.get("/");  // Both are out of rotation now.
    EXPECT_EQ(response.result(), status::service_unavailable);
    EXPECT_NE(response[field::retry_after], "");
}

TEST_F(ProxyTest, SlowEdgeGivesTimeoutWithoutSecondAttempt) {
    config_.proxy.readTimeout = 100ms;
    ScriptedServer slow([](ScriptedServer& self, test::tcp::socket& socket) {
        self.readRequest(socket);
        self.readRequest(socket);  // Silent until the router hangs up.
    });
    ScriptedServer good(always(reply("good")));
    Client client(startRouter({slow.port(), good.port()}));
    EXPECT_EQ(client.get("/").result(), status::gateway_timeout);
    EXPECT_EQ(good.connections(), 0);
}

TEST_F(ProxyTest, RequestCountsAsActiveUntilBodyIsSent) {
    config_.strategy = common::BalancingStrategy::LeastConnections;
    std::atomic<bool> release{false};
    ScriptedServer busy([&](ScriptedServer& self, test::tcp::socket& socket) {
        self.readRequest(socket);
        ScriptedServer::send(socket, "HTTP/1.1 200 OK\r\nContent-Length: 4\r\n\r\nab");
        const auto deadline = std::chrono::steady_clock::now() + 5s;
        while (!release && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(1ms);
        }
        ScriptedServer::send(socket, "cd");
    });
    ScriptedServer idle(always(reply("idle")));
    const auto port = startRouter({busy.port(), idle.port()});
    Client downloading(port);
    downloading.sendRaw("GET / HTTP/1.1\r\nHost: t\r\n\r\n");
    std::string received;
    while (!received.ends_with("ab")) {
        received += downloading.readAtLeast(1);
    }
    EXPECT_EQ(edges_[0]->activeRequests, 1U);
    for (int i = 0; i < 4; ++i) {
        EXPECT_EQ(Client(port).get("/").body(), "idle");
    }
    release = true;
    EXPECT_EQ(downloading.readAtLeast(2), "cd");
    const auto deadline = std::chrono::steady_clock::now() + 5s;
    while (edges_[0]->activeRequests > 0 && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(1ms);
    }
    EXPECT_EQ(edges_[0]->activeRequests, 0U);
}

TEST_F(ProxyTest, SettingsChangeUnderLoad) {
    // Two edges whose place is taken by two others again and again.
    std::vector<std::unique_ptr<ScriptedServer>> servers;
    std::vector<common::EdgeConfig> all;
    for (int i = 0; i < 4; ++i) {
        servers.push_back(std::make_unique<ScriptedServer>(once(reply("ok"))));
        all.push_back({"edge-" + std::to_string(i), "127.0.0.1", servers.back()->port()});
    }
    config_.delivery.responseHeaders = {{"X-Round", "1"}};
    config_.healthCheck.enabled = false;  // Nobody probes the new edges here.
    const auto port = startRouter({all[0].port, all[1].port});
    std::atomic<bool> stop{false};
    std::atomic<int> bad{0};
    std::atomic<int> good{0};
    {
        std::vector<std::jthread> visitors;
        for (int i = 0; i < 3; ++i) {
            visitors.emplace_back([&] {
                Client client(port);
                while (!stop) {
                    const auto response = client.get("/");
                    ++(response.body() == "ok" && response["X-Round"] != "" ? good : bad);
                }
            });
        }
        for (int round = 0; round < 40; ++round) {
            config_.edges = round % 2 == 0 ? std::vector{all[2], all[3]} : std::vector{all[0], all[1]};
            config_.strategy = round % 3 == 0 ? common::BalancingStrategy::Weighted
                                              : common::BalancingStrategy::LeastConnections;
            edgePool_->apply(config_);
            std::this_thread::sleep_for(5ms);
        }
        stop = true;
    }
    EXPECT_GT(good, 40);
    EXPECT_EQ(bad, 0);
}

}  // namespace
}  // namespace cdn::proxy
