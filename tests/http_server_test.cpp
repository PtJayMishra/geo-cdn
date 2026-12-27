#include "network/http_server.hpp"

#include <atomic>
#include <chrono>
#include <future>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include <boost/asio/co_spawn.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/asio/use_future.hpp>
#include <gtest/gtest.h>
#include <nlohmann/json.hpp>
#include <spdlog/sinks/null_sink.h>

#include "monitoring/health.hpp"
#include "network/endpoint_dispatcher.hpp"
#include "network/io_thread_pool.hpp"
#include "test_client.hpp"

namespace cdn::network {
namespace {

namespace asio = boost::asio;
using namespace std::chrono_literals;
using test::Client;
using test::Response;

class HttpServerTest : public ::testing::Test {
protected:
    void SetUp() override {
        logger_ = std::make_shared<spdlog::logger>(
            "test", std::make_shared<spdlog::sinks::null_sink_mt>());
        config_.port = 0;
        config_.threads = 4;
    }

    void startServer() {
        common::NodeConfig node;
        node.role = common::Role::Edge;
        node.name = "edge-test";
        dispatcher_.add(http::verb::get, "/health", monitoring::makeHealthHandler(node));
        dispatcher_.add(http::verb::get, "/throw",
                        [](const Request&, const RequestContext&) -> asio::awaitable<Reply> {
                            throw std::runtime_error("secret detail");
                            co_return Response{};
                        });
        dispatcher_.add(
            http::verb::get, "/slow",
            [this](const Request& request, const RequestContext&) -> asio::awaitable<Reply> {
                slowStarted_ = true;
                asio::steady_timer timer(co_await asio::this_coro::executor, 300ms);
                co_await timer.async_wait(asio::use_awaitable);
                co_return makeErrorReply(request, http::status::ok, "done");
            });
        pool_ = std::make_unique<IoThreadPool>(config_.threads, logger_);
        server_ = HttpServer::create(
            pool_->context(), config_,
            [this](const Request& request, const RequestContext& context) {
                return dispatcher_.dispatch(request, context);
            },
            logger_);
        server_->start();
    }

    std::future<void> beginShutdown() {
        return asio::co_spawn(pool_->context(), server_->shutdown(), asio::use_future);
    }

    void waitUntilSlowStarted() const {
        while (!slowStarted_) {
            std::this_thread::sleep_for(1ms);
        }
    }

    common::ServerConfig config_;
    common::LoggerPtr logger_;
    EndpointDispatcher dispatcher_;
    std::atomic<bool> slowStarted_{false};
    std::unique_ptr<IoThreadPool> pool_;
    std::shared_ptr<HttpServer> server_;
};

TEST_F(HttpServerTest, HealthReportsIdentity) {
    startServer();
    const auto response = Client(server_->port()).send(http::verb::get, "/health");
    EXPECT_EQ(response.result(), http::status::ok);
    EXPECT_EQ(response[http::field::content_type], "application/json");
    const auto body = nlohmann::json::parse(response.body());
    EXPECT_EQ(body["status"], "ok");
    EXPECT_EQ(body["name"], "edge-test");
    EXPECT_EQ(body["role"], "edge");
}

TEST_F(HttpServerTest, HeadKeepsLengthButOmitsBody) {
    startServer();
    Client client(server_->port());
    const auto head = client.send(http::verb::head, "/health");
    EXPECT_NE(head[http::field::content_length], "");
    EXPECT_NE(head[http::field::content_length], "0");
    // A stray body would corrupt the next response on this connection.
    EXPECT_EQ(client.send(http::verb::get, "/health").result(), http::status::ok);
}

TEST_F(HttpServerTest, UnknownPathAndMethod) {
    startServer();
    Client client(server_->port());
    EXPECT_EQ(client.send(http::verb::get, "/missing").result(), http::status::not_found);
    const auto response = client.send(http::verb::delete_, "/health");
    EXPECT_EQ(response.result(), http::status::method_not_allowed);
    EXPECT_EQ(response[http::field::allow], "GET, HEAD");
}

TEST_F(HttpServerTest, HonoursConnectionClose) {
    startServer();
    Client client(server_->port());
    EXPECT_FALSE(client.send(http::verb::get, "/health", false).keep_alive());
    EXPECT_EQ(client.waitForClose(), asio::error::eof);
}

TEST_F(HttpServerTest, AnswersPipelinedRequestsInOrder) {
    startServer();
    Client client(server_->port());
    client.sendRaw("GET /health HTTP/1.1\r\nHost: t\r\n\r\nGET /missing HTTP/1.1\r\nHost: t\r\n\r\n");
    EXPECT_EQ(client.receive().result(), http::status::ok);
    EXPECT_EQ(client.receive().result(), http::status::not_found);
}

TEST_F(HttpServerTest, HandlerExceptionBecomesOpaque500) {
    startServer();
    Client client(server_->port());
    const auto response = client.send(http::verb::get, "/throw");
    EXPECT_EQ(response.result(), http::status::internal_server_error);
    EXPECT_EQ(response.body().find("secret"), std::string::npos);
    EXPECT_EQ(client.send(http::verb::get, "/health").result(), http::status::ok);
}

TEST_F(HttpServerTest, RejectsMalformedRequests) {
    startServer();
    for (const std::string_view raw : {
             "NOT HTTP\r\n\r\n",
             "GET /health HTTP/1.1\r\n\r\n",
             "GET /health HTTP/1.1\r\nHost: a\r\nHost: b\r\n\r\n",
             "GET /health HTTP/1.1\r\nHost: a\r\nContent-Length: x\r\n\r\n",
             "POST /health HTTP/1.1\r\nHost: a\r\nContent-Length: 1\r\nContent-Length: 2\r\n\r\nab",
             "POST /health HTTP/1.1\r\nHost: a\r\nContent-Length: 5\r\n"
             "Transfer-Encoding: chunked\r\n\r\n0\r\n\r\n",
         }) {
        Client client(server_->port());
        client.sendRaw(raw);
        const auto response = client.receive();
        EXPECT_EQ(response.result(), http::status::bad_request) << raw;
        EXPECT_FALSE(response.keep_alive()) << raw;
    }
}

TEST_F(HttpServerTest, EnforcesHeaderAndBodyLimits) {
    config_.maxHeaderBytes = 1024;
    config_.maxBodyBytes = 100;
    startServer();

    Client large(server_->port());
    large.sendRaw("GET / HTTP/1.1\r\nHost: a\r\nX: " + std::string(5000, 'x') + "\r\n\r\n");
    EXPECT_EQ(large.receive().result(), http::status::request_header_fields_too_large);

    Client body(server_->port());
    body.sendRaw("POST / HTTP/1.1\r\nHost: a\r\nContent-Length: 101\r\n\r\n" + std::string(101, 'x'));
    EXPECT_EQ(body.receive().result(), http::status::payload_too_large);
}

TEST_F(HttpServerTest, InvitesBodyOfWaitingClient) {
    config_.maxBodyBytes = 100;
    dispatcher_.add(http::verb::post, "/echo",
                    [](const Request& request, const RequestContext&) -> asio::awaitable<Reply> {
                        co_return makeResponse(request, http::status::ok, "text/plain",
                                               request.body());
                    });
    startServer();
    const std::string head = "POST /echo HTTP/1.1\r\nHost: a\r\nExpect: 100-continue\r\n";
    Client client(server_->port());
    client.sendRaw(head + "Content-Length: 4\r\n\r\n");
    EXPECT_EQ(client.receive().result(), http::status::continue_);
    client.sendRaw("data");
    EXPECT_EQ(client.receive().body(), "data");
    // Without a body there is nothing to invite.
    client.sendRaw(head + "Content-Length: 0\r\n\r\n");
    EXPECT_EQ(client.receive().result(), http::status::ok);
    Client old(server_->port());
    old.sendRaw("POST /echo HTTP/1.0\r\nExpect: 100-continue\r\nContent-Length: 4\r\n\r\nda");
    old.sendRaw("ta");
    EXPECT_EQ(old.receive().body(), "data");
    // Refused before the client has sent anything in vain.
    client.sendRaw(head + "Content-Length: 101\r\n\r\n");
    EXPECT_EQ(client.receive().result(), http::status::payload_too_large);
}

TEST_F(HttpServerTest, ReceivesRequestsInAnyPieces) {
    config_.requestTimeout = 5s;
    dispatcher_.add(http::verb::post, "/echo",
                    [](const Request& request, const RequestContext&) -> asio::awaitable<Reply> {
                        co_return makeResponse(request, http::status::ok, "text/plain",
                                               request.body());
                    });
    startServer();
    const std::string request =
        "POST /echo HTTP/1.1\r\nHost: a\r\nTransfer-Encoding: chunked\r\n\r\n"
        "3\r\nabc\r\n2;x=y\r\nde\r\n0\r\nTrailer: z\r\n\r\n";
    Client client(server_->port());
    client.socket().set_option(asio::ip::tcp::no_delay(true));
    for (const char c : request) {
        client.sendRaw({&c, 1});
    }
    EXPECT_EQ(client.receive().body(), "abcde");
    // Two at once, the second cut in the middle.
    client.sendRaw(request + request.substr(0, 70));
    EXPECT_EQ(client.receive().body(), "abcde");
    client.sendRaw(request.substr(70));
    EXPECT_EQ(client.receive().body(), "abcde");
}

TEST_F(HttpServerTest, IncompleteRequestTimesOut) {
    config_.requestTimeout = 100ms;
    config_.idleTimeout = 30s;
    startServer();
    Client client(server_->port());
    client.sendRaw("GET /health HT");
    const auto started = std::chrono::steady_clock::now();
    EXPECT_TRUE(client.waitForClose());
    EXPECT_LT(std::chrono::steady_clock::now() - started, 5s);
}

TEST_F(HttpServerTest, IdleConnectionTimesOut) {
    config_.idleTimeout = 100ms;
    startServer();
    Client client(server_->port());
    const auto started = std::chrono::steady_clock::now();
    EXPECT_TRUE(client.waitForClose());
    EXPECT_LT(std::chrono::steady_clock::now() - started, 5s);
}

TEST_F(HttpServerTest, RefusesConnectionsOverLimit) {
    config_.maxConnections = 1;
    startServer();
    Client first(server_->port());
    EXPECT_EQ(first.send(http::verb::get, "/health").result(), http::status::ok);
    Client second(server_->port());
    EXPECT_TRUE(second.waitForClose());
    EXPECT_EQ(first.send(http::verb::get, "/health").result(), http::status::ok);
}

TEST_F(HttpServerTest, LimitsConnectionsOfOneClient) {
    config_.maxConnectionsPerClient = 2;
    startServer();
    const auto isServed = [](Client& client) {
        try {
            return client.get("/health").result() == http::status::ok;
        } catch (const boost::system::system_error&) {
            return false;
        }
    };
    Client first(server_->port());
    EXPECT_TRUE(isServed(first));
    {
        Client second(server_->port());
        EXPECT_TRUE(isServed(second));
        Client third(server_->port());
        EXPECT_FALSE(isServed(third));
    }
    // Closing a connection makes room again, once the server has noticed.
    const auto deadline = std::chrono::steady_clock::now() + 5s;
    bool served = false;
    while (!served && std::chrono::steady_clock::now() < deadline) {
        Client again(server_->port());
        served = isServed(again);
    }
    EXPECT_TRUE(served);
    EXPECT_TRUE(isServed(first));
}

TEST_F(HttpServerTest, ServesConcurrentKeepAliveClients) {
    startServer();
    std::atomic<int> succeeded{0};
    {
        std::vector<std::jthread> clients;
        for (int i = 0; i < 32; ++i) {
            clients.emplace_back([&] {
                Client client(server_->port());
                for (int j = 0; j < 50; ++j) {
                    if (client.send(http::verb::get, "/health").result() == http::status::ok) {
                        ++succeeded;
                    }
                }
            });
        }
    }
    EXPECT_EQ(succeeded, 32 * 50);
}

TEST_F(HttpServerTest, SlowHandlersDoNotBlockThreads) {
    config_.threads = 1;
    startServer();
    const auto started = std::chrono::steady_clock::now();
    {
        std::vector<std::jthread> clients;
        for (int i = 0; i < 10; ++i) {
            clients.emplace_back([&] { Client(server_->port()).send(http::verb::get, "/slow"); });
        }
    }
    // Serially these would need 3 s on the single I/O thread.
    EXPECT_LT(std::chrono::steady_clock::now() - started, 2s);
}

TEST_F(HttpServerTest, ShutdownFinishesInFlightRequestAndClosesIdle) {
    startServer();
    Client idle(server_->port());
    EXPECT_EQ(idle.send(http::verb::get, "/health").result(), http::status::ok);
    auto inFlight = std::async(std::launch::async, [port = server_->port()] {
        return Client(port).send(http::verb::get, "/slow");
    });
    waitUntilSlowStarted();

    auto stopped = beginShutdown();
    EXPECT_TRUE(idle.waitForClose());
    EXPECT_EQ(inFlight.get().result(), http::status::ok);
    ASSERT_EQ(stopped.wait_for(5s), std::future_status::ready);
    EXPECT_EQ(server_->activeConnections(), 0U);
    EXPECT_THROW(Client{server_->port()}, boost::system::system_error);
}

TEST_F(HttpServerTest, ShutdownGivesUpAfterDrainTimeout) {
    config_.drainTimeout = 50ms;
    startServer();
    Client client(server_->port());
    client.sendRaw("GET /slow HTTP/1.1\r\nHost: t\r\n\r\n");
    waitUntilSlowStarted();
    EXPECT_EQ(beginShutdown().wait_for(250ms), std::future_status::ready);
}

TEST_F(HttpServerTest, StartFailsWhenPortIsTaken) {
    startServer();
    auto config = config_;
    config.port = server_->port();
    const auto second = HttpServer::create(pool_->context(), config, nullptr, logger_);
    EXPECT_THROW(second->start(), boost::system::system_error);
}

}  // namespace
}  // namespace cdn::network
