#include "edge/edge_handler.hpp"

#include <atomic>
#include <chrono>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <random>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include <boost/asio/steady_timer.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <gtest/gtest.h>
#include <spdlog/sinks/null_sink.h>
#include <zlib.h>

#include "network/conditional.hpp"
#include "network/http_server.hpp"
#include "network/io_thread_pool.hpp"
#include "scripted_server.hpp"
#include "test_client.hpp"

namespace cdn::edge {
namespace {

namespace asio = boost::asio;
using namespace std::chrono_literals;
using asio::ip::tcp;
using test::always;
using test::Client;
using test::once;
using test::ScriptedServer;
using test::http::field;
using test::http::status;
using test::http::verb;

class EdgeTest : public ::testing::Test {
protected:
    void SetUp() override {
        logger_ = std::make_shared<spdlog::logger>(
            "test", std::make_shared<spdlog::sinks::null_sink_mt>());
        pool_ = std::make_unique<network::IoThreadPool>(4, logger_);
    }

    void TearDown() override {
        stopNodes();
        std::error_code ignored;
        std::filesystem::remove_all(directory_, ignored);
    }

    void stopNodes() {
        pool_->stop();
        pool_->join();
        if (store_) {
            store_->close();
        }
        edge_.reset();
        control_.reset();  // Its connections must not outlive the pool.
        origin_.reset();
        store_.reset();
        pool_.reset();
    }

    void restartPool() {
        stopNodes();
        pool_ = std::make_unique<network::IoThreadPool>(4, logger_);
    }

    /// An origin whose response headers and body the test can change. Counts
    /// requests and answers conditional ones itself.
    std::uint16_t startOrigin() {
        origin_ = serve([this](const network::Request& request, const network::RequestContext&)
                            -> asio::awaitable<network::Reply> {
            ++requests_;
            if (delay_ > 0ms) {
                asio::steady_timer timer(co_await asio::this_coro::executor, delay_);
                co_await timer.async_wait(asio::use_awaitable);
            }
            const std::scoped_lock lock(mutex_);
            lastRequest_ = request;
            auto response = network::makeResponse(request, status_, "text/plain", body_);
            for (const auto& [name, value] : headers_) {
                response.insert(name, value);
            }
            if (status_ == status::ok && network::isNotModified(request, response)) {
                response.result(status::not_modified);
                response.body().clear();
                response.erase(field::content_length);
            }
            co_return response;
        });
        return origin_->port();
    }

    void setOrigin(std::string body, std::vector<std::pair<std::string, std::string>> headers,
                   status code = status::ok) {
        const std::scoped_lock lock(mutex_);
        body_ = std::move(body);
        headers_ = std::move(headers);
        status_ = code;
    }

    template <class Condition>
    static bool waitUntil(Condition condition) {
        const auto deadline = std::chrono::steady_clock::now() + 5s;
        while (!condition() && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(1ms);
        }
        return condition();
    }

    std::shared_ptr<network::HttpServer> serve(network::Handler handler) {
        common::ServerConfig config;
        config.port = 0;
        auto server =
            network::HttpServer::create(pool_->context(), config, std::move(handler), logger_);
        server->start();
        return server;
    }

    /// Starts an edge in front of `originPort` and returns the edge's port.
    std::uint16_t startEdge(std::uint16_t originPort) {
        if (store_) {
            store_->close();
        }
        upstream_.port = originPort;
        store_ = std::make_shared<cache::CacheStore>(cache_, logger_);
        settings_.origins = {{"origin", upstream_}};
        settings_.cache = cache_;
        control_ = std::make_shared<EdgeControl>(pool_->context(), settings_, logger_);
        edge_ = serve(makeEdgeHandler("edge-test", control_, store_, stats_, logger_));
        return edge_->port();
    }

    std::mutex mutex_;
    std::string body_ = "v1";
    std::vector<std::pair<std::string, std::string>> headers_;
    status status_ = status::ok;
    network::Request lastRequest_;
    std::atomic<int> requests_{0};
    std::chrono::milliseconds delay_{0};
    std::filesystem::path directory_ =
        std::filesystem::temp_directory_path() / ("cdn-edge-" + std::to_string(std::random_device{}()));

    common::UpstreamConfig upstream_;
    common::CacheConfig cache_;
    common::EdgeSettings settings_;  ///< Origins and cache are set by startEdge().
    std::shared_ptr<EdgeControl> control_;
    std::shared_ptr<cache::CacheStore> store_;
    std::shared_ptr<EdgeStats> stats_ = std::make_shared<EdgeStats>();
    common::LoggerPtr logger_;
    std::unique_ptr<network::IoThreadPool> pool_;
    std::shared_ptr<network::HttpServer> origin_;
    std::shared_ptr<network::HttpServer> edge_;
};

TEST_F(EdgeTest, ForwardsRequestAndResponse) {
    network::Request seen;
    origin_ = serve([&](const network::Request& request, const network::RequestContext&)
                        -> asio::awaitable<network::Reply> {
        seen = request;
        auto response = network::makeResponse(request, status::created, "text/plain", "hello");
        response.set(field::etag, "\"v1\"");
        response.insert(field::set_cookie, "a=1");
        response.insert(field::set_cookie, "b=2");
        co_return response;
    });
    Client client(startEdge(origin_->port()));
    client.sendRaw(
        "POST /a%20b?x=1 HTTP/1.1\r\nHost: site.example\r\nConnection: keep-alive, X-Private\r\n"
        "X-Private: 1\r\nTE: trailers\r\nX-Custom: yes\r\nX-Forwarded-For: 10.0.0.1\r\n"
        "Transfer-Encoding: chunked\r\n\r\n4\r\ndata\r\n0\r\n\r\n");
    const auto response = client.receive();

    EXPECT_EQ(response.result(), status::created);
    EXPECT_EQ(response.body(), "hello");
    EXPECT_EQ(response[field::etag], "\"v1\"");
    EXPECT_EQ(response[field::content_type], "text/plain");
    EXPECT_EQ(response[field::via], "1.1 edge-test");
    EXPECT_EQ(response.count(field::set_cookie), 2U);

    EXPECT_EQ(seen.method(), verb::post);
    EXPECT_EQ(seen.target(), "/a%20b?x=1");
    EXPECT_EQ(seen.body(), "data");
    EXPECT_EQ(seen[field::host], "site.example");
    EXPECT_EQ(seen["X-Custom"], "yes");
    EXPECT_EQ(seen["X-Forwarded-For"], "10.0.0.1, 127.0.0.1");
    EXPECT_EQ(seen[field::via], "1.1 edge-test");
    EXPECT_EQ(seen.count("X-Private"), 0U);
    EXPECT_EQ(seen.count(field::te), 0U);
}

TEST_F(EdgeTest, PassesResponsesWithoutBody) {
    origin_ = serve([](const network::Request& request, const network::RequestContext&)
                        -> asio::awaitable<network::Reply> {
        if (request.count(field::if_none_match) > 0) {
            test::http::response<test::http::string_body> response{status::not_modified, 11};
            response.set(field::etag, "\"v1\"");
            co_return response;
        }
        auto response = network::makeResponse(request, status::ok, "application/json", "\"x\"");
        response.set(field::etag, "\"v1\"");
        if (request.method() == verb::head) {
            test::http::response<test::http::empty_body> head;
            head.base() = response.base();
            co_return head;
        }
        co_return response;
    });
    Client client(startEdge(origin_->port()));
    const auto head = client.send(verb::head, "/");
    EXPECT_EQ(head.result(), status::ok);
    EXPECT_EQ(head[field::content_length], "3");
    const auto notModified = client.get("/", {{field::if_none_match, "\"v1\""}});
    EXPECT_EQ(notModified.result(), status::not_modified);
    EXPECT_EQ(notModified[field::etag], "\"v1\"");
    // The connection must still be in step.
    EXPECT_EQ(client.get("/").body(), "\"x\"");
}

TEST_F(EdgeTest, RefusesUnsupportedRequests) {
    ScriptedServer origin(always("HTTP/1.1 200 OK\r\nContent-Length: 0\r\n\r\n"));
    Client client(startEdge(origin.port()));
    EXPECT_EQ(client.send(verb::trace, "/").result(), status::not_implemented);
    EXPECT_EQ(client.get("http://other.example/").result(), status::bad_request);
    EXPECT_EQ(origin.connections(), 0);
}

TEST_F(EdgeTest, ReusesOriginConnections) {
    ScriptedServer origin(always("HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\nok"));
    const auto port = startEdge(origin.port());
    for (int i = 0; i < 5; ++i) {
        EXPECT_EQ(Client(port).get("/").body(), "ok");
    }
    EXPECT_EQ(origin.connections(), 1);
}

TEST_F(EdgeTest, KeepsAConnectionForEachSimultaneousRequest) {
    std::mutex mutex;
    std::set<tcp::endpoint> connections;
    origin_ = serve([&](const network::Request& request, const network::RequestContext& context)
                        -> asio::awaitable<network::Reply> {
        {
            const std::scoped_lock lock(mutex);
            connections.insert(context.remote);
        }
        asio::steady_timer timer(co_await asio::this_coro::executor, 50ms);
        co_await timer.async_wait(asio::use_awaitable);
        co_return network::makeResponse(request, status::ok, "text/plain", "x");
    });
    const auto port = startEdge(origin_->port());
    constexpr std::size_t visitors = 100;
    {
        std::vector<std::jthread> threads;
        for (std::size_t i = 0; i < visitors; ++i) {
            threads.emplace_back([&] {
                Client client(port);
                for (int j = 0; j < 5; ++j) {
                    EXPECT_EQ(client.get("/").body(), "x");
                }
            });
        }
    }
    // Without a large enough pool there would be new ones in every round.
    EXPECT_LE(connections.size(), visitors);
}

TEST_F(EdgeTest, RetriesWhenReusedConnectionWasClosed) {
    // Promises keep-alive but closes, as a restarting origin would.
    ScriptedServer origin(once("HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\nok"));
    Client client(startEdge(origin.port()));
    for (int i = 0; i < 5; ++i) {
        const auto response = client.get("/");
        EXPECT_EQ(response.result(), status::ok);
        EXPECT_EQ(response.body(), "ok");
    }
    EXPECT_EQ(origin.connections(), 5);
}

TEST_F(EdgeTest, RelaysEveryBodyFraming) {
    for (const auto& [raw, body] : std::vector<std::pair<std::string, std::string>>{
             {"HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n3\r\nabc\r\n2\r\nde\r\n0\r\n\r\n",
              "abcde"},
             {"HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n0\r\n\r\n", ""},
             {"HTTP/1.1 200 OK\r\n\r\nuntil close", "until close"},
             {"HTTP/1.1 200 OK\r\nContent-Length: 0\r\n\r\n", ""},
             {"HTTP/1.1 103 Early Hints\r\nLink: </a>\r\n\r\n"
              "HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\nok",
              "ok"},
         }) {
        ScriptedServer origin(once(raw));
        const auto port = startEdge(origin.port());
        Client modern(port);
        EXPECT_EQ(modern.get("/").body(), body) << raw;
        EXPECT_EQ(modern.get("/").body(), body) << raw;

        // HTTP/1.0 has no chunked encoding.
        Client old(port);
        old.sendRaw("GET / HTTP/1.0\r\n\r\n");
        const auto response = old.receive();
        EXPECT_EQ(response.body(), body) << raw;
        EXPECT_FALSE(response.chunked()) << raw;
    }
}

TEST_F(EdgeTest, TruncatedBodyIsNeverPassedOffAsComplete) {
    for (const std::string raw : {"HTTP/1.1 200 OK\r\nContent-Length: 10\r\n\r\nabc",
                                  "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n3\r\nabc\r\n"}) {
        ScriptedServer origin(once(raw));
        Client client(startEdge(origin.port()));
        EXPECT_THROW(client.get("/"), boost::system::system_error) << raw;
    }
}

TEST_F(EdgeTest, OriginFailuresBecomeGatewayErrors) {
    {
        ScriptedServer origin(once("this is not HTTP\r\n\r\n"));
        EXPECT_EQ(Client(startEdge(origin.port())).get("/").result(), status::bad_gateway);
    }
    {
        ScriptedServer origin(once(""));
        EXPECT_EQ(Client(startEdge(origin.port())).get("/").result(), status::bad_gateway);
    }
    {
        // Nothing listens here any more.
        std::uint16_t port = 0;
        {
            asio::io_context io;
            port = tcp::acceptor(io, {asio::ip::address_v4::loopback(), 0}).local_endpoint().port();
        }
        Client client(startEdge(port));
        EXPECT_EQ(client.get("/").result(), status::bad_gateway);
        EXPECT_EQ(client.get("/").result(), status::bad_gateway);  // Still usable.
    }
}

TEST_F(EdgeTest, SlowOriginTimesOut) {
    upstream_.readTimeout = 100ms;
    ScriptedServer origin([](ScriptedServer& self, tcp::socket& socket) {
        self.readRequest(socket);
        self.readRequest(socket);  // Silent until the edge hangs up.
    });
    EXPECT_EQ(Client(startEdge(origin.port())).get("/").result(), status::gateway_timeout);
}

TEST_F(EdgeTest, StreamsWithoutWaitingForTheWholeBody) {
    std::atomic<bool> release{false};
    ScriptedServer origin([&](ScriptedServer& self, tcp::socket& socket) {
        self.readRequest(socket);
        ScriptedServer::send(socket, "HTTP/1.1 200 OK\r\nContent-Length: 10\r\n\r\nfirst");
        const auto deadline = std::chrono::steady_clock::now() + 5s;
        while (!release && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(1ms);
        }
        ScriptedServer::send(socket, release ? "later" : "stuck");
    });
    Client client(startEdge(origin.port()));
    client.sendRaw("GET / HTTP/1.1\r\nHost: t\r\n\r\n");
    std::string received;
    while (!received.ends_with("first")) {
        received += client.readAtLeast(1);
    }
    release = true;
    EXPECT_EQ(client.readAtLeast(5), "later");
}

TEST_F(EdgeTest, LargeBodiesReachConcurrentClientsIntact) {
    std::string content(8 * 1024 * 1024 + 7, '\0');
    for (std::size_t i = 0; i < content.size(); ++i) {
        content[i] = static_cast<char>(i * 31 + i / 997);
    }
    origin_ = serve([&](const network::Request& request, const network::RequestContext&)
                        -> asio::awaitable<network::Reply> {
        co_return network::makeResponse(request, status::ok, "video/mp4", content);
    });
    const auto port = startEdge(origin_->port());
    std::atomic<int> intact{0};
    {
        std::vector<std::jthread> clients;
        for (int i = 0; i < 8; ++i) {
            clients.emplace_back([&] {
                Client client(port);
                for (int j = 0; j < 3; ++j) {
                    if (client.get("/v").body() == content) {
                        ++intact;
                    }
                }
            });
        }
    }
    EXPECT_EQ(intact, 24);
}

TEST_F(EdgeTest, ServesRepeatRequestsFromCache) {
    setOrigin("v1", {{"Cache-Control", "max-age=60"}, {"ETag", "\"1\""}});
    Client client(startEdge(startOrigin()));
    const auto miss = client.get("/a?x=1");
    EXPECT_EQ(miss["X-Cache"], "MISS");
    for (int i = 0; i < 3; ++i) {
        const auto hit = client.get("/a?x=1");
        EXPECT_EQ(hit["X-Cache"], "HIT");
        EXPECT_EQ(hit.body(), "v1");
        EXPECT_EQ(hit[field::content_type], "text/plain");
        EXPECT_EQ(hit[field::etag], "\"1\"");
        EXPECT_EQ(hit[field::via], "1.1 edge-test");
        EXPECT_NE(hit[field::age], "");
    }
    const auto head = client.send(verb::head, "/a?x=1");
    EXPECT_EQ(head["X-Cache"], "HIT");
    EXPECT_EQ(head[field::content_length], "2");
    const auto conditional = client.get("/a?x=1", {{field::if_none_match, "\"1\""}});
    EXPECT_EQ(conditional.result(), status::not_modified);
    EXPECT_EQ(conditional["X-Cache"], "HIT");
    EXPECT_EQ(client.get("/a?x=1", {{field::if_none_match, "\"0\""}}).body(), "v1");
    EXPECT_EQ(requests_, 1);
    EXPECT_EQ(client.get("/a?x=2")["X-Cache"], "MISS");
    EXPECT_EQ(client.get("/a?x=1", {{field::host, "other"}})["X-Cache"], "MISS");
}

TEST_F(EdgeTest, ConditionalMissStillFillsCache) {
    setOrigin("v1", {{"Cache-Control", "max-age=60"}, {"ETag", "\"1\""}});
    Client client(startEdge(startOrigin()));
    EXPECT_EQ(client.get("/", {{field::if_none_match, "\"1\""}}).result(), status::not_modified);
    const auto hit = client.get("/");
    EXPECT_EQ(hit["X-Cache"], "HIT");
    EXPECT_EQ(hit.body(), "v1");
}

TEST_F(EdgeTest, NeverStoresWhatIsNotShareable) {
    Client client(startEdge(startOrigin()));
    const std::vector<std::vector<std::pair<std::string, std::string>>> cases{
        {},
        {{"Cache-Control", "no-store, max-age=60"}},
        {{"Cache-Control", "private, max-age=60"}},
        {{"Cache-Control", "max-age=60"}, {"Set-Cookie", "session=1"}},
        {{"Cache-Control", "max-age=60"}, {"Vary", "*"}},
    };
    for (const auto& headers : cases) {
        setOrigin("v1", headers);
        const int before = requests_;
        EXPECT_EQ(client.get("/")["X-Cache"], "MISS");
        EXPECT_EQ(client.get("/")["X-Cache"], "MISS");
        EXPECT_EQ(requests_ - before, 2);
    }
    setOrigin("v1", {{"Cache-Control", "max-age=60"}});
    EXPECT_EQ(client.get("/", {{field::authorization, "Bearer x"}})["X-Cache"], "BYPASS");
    EXPECT_EQ(client.get("/")["X-Cache"], "MISS");
}

// "Age" equal to max-age makes a response stale on arrival, without sleeping.
TEST_F(EdgeTest, RevalidatesStaleEntries) {
    setOrigin("v1", {{"Cache-Control", "max-age=60"}, {"Age", "60"}, {"ETag", "\"1\""}});
    Client client(startEdge(startOrigin()));
    EXPECT_EQ(client.get("/")["X-Cache"], "MISS");

    setOrigin("v1", {{"Cache-Control", "max-age=60"}, {"ETag", "\"1\""}, {"X-New", "yes"}});
    const auto renewed = client.get("/");
    EXPECT_EQ(renewed["X-Cache"], "REVALIDATED");
    EXPECT_EQ(renewed.result(), status::ok);
    EXPECT_EQ(renewed.body(), "v1");
    EXPECT_EQ(renewed[field::content_type], "text/plain");
    EXPECT_EQ(renewed["X-New"], "yes");
    EXPECT_EQ(lastRequest_[field::if_none_match], "\"1\"");
    EXPECT_EQ(client.get("/")["X-Cache"], "HIT");
}

TEST_F(EdgeTest, RenewalSparesTheDisk) {
    cache_.directory = directory_.string();
    const auto withRules = [&](std::string rules) {
        setOrigin("v1", {{"Cache-Control", std::move(rules)}, {"ETag", "\"1\""}});
    };
    withRules("no-cache");
    Client client(startEdge(startOrigin()));
    client.get("/");
    const auto file = directory_ / *cache::cacheKeyForUrl("http://test/");
    ASSERT_TRUE(waitUntil([&] { return std::filesystem::exists(file); }));
    const std::filesystem::file_time_type longAgo{};
    std::filesystem::last_write_time(file, longAgo);
    for (int i = 0; i < 3; ++i) {
        EXPECT_EQ(client.get("/")["X-Cache"], "REVALIDATED");
    }
    // The disk thread works in order, so once this file is there, everything that
    // was queued before it has been done as well.
    client.get("/later");
    const auto later = directory_ / *cache::cacheKeyForUrl("http://test/later");
    ASSERT_TRUE(waitUntil([&] { return std::filesystem::exists(later); }));
    EXPECT_EQ(std::filesystem::last_write_time(file), longAgo);
    withRules("max-age=60");
    EXPECT_EQ(client.get("/")["X-Cache"], "REVALIDATED");
    EXPECT_TRUE(waitUntil([&] { return std::filesystem::last_write_time(file) != longAgo; }));
}

TEST_F(EdgeTest, ReplacesStaleEntriesThatChanged) {
    setOrigin("v1", {{"Cache-Control", "no-cache"}, {"ETag", "\"1\""}});
    Client client(startEdge(startOrigin()));
    EXPECT_EQ(client.get("/").body(), "v1");
    EXPECT_EQ(client.get("/")["X-Cache"], "REVALIDATED");
    setOrigin("v2", {{"Cache-Control", "max-age=60"}, {"ETag", "\"2\""}});
    EXPECT_EQ(client.get("/").body(), "v2");
    const auto hit = client.get("/");
    EXPECT_EQ(hit["X-Cache"], "HIT");
    EXPECT_EQ(hit.body(), "v2");
}

TEST_F(EdgeTest, ForgetsEntriesThatMayNoLongerBeStored) {
    setOrigin("v1", {{"Cache-Control", "no-cache"}, {"ETag", "\"1\""}});
    Client client(startEdge(startOrigin()));
    client.get("/");
    setOrigin("v1", {{"Cache-Control", "no-store"}, {"ETag", "\"1\""}});
    EXPECT_EQ(client.get("/")["X-Cache"], "REVALIDATED");
    EXPECT_EQ(client.get("/")["X-Cache"], "MISS");
    EXPECT_EQ(client.get("/")["X-Cache"], "MISS");
}

TEST_F(EdgeTest, ServesStaleOnlyWhenOriginFailsAndRulesAllow) {
    setOrigin("v1", {{"Cache-Control", "max-age=60"}, {"Age", "60"}, {"ETag", "\"1\""}});
    Client client(startEdge(startOrigin()));
    client.get("/");
    setOrigin("broken", {}, status::service_unavailable);
    const auto stale = client.get("/");
    EXPECT_EQ(stale["X-Cache"], "STALE");
    EXPECT_EQ(stale.result(), status::ok);
    EXPECT_EQ(stale.body(), "v1");
    EXPECT_EQ(stats_->misses, 1U);
    EXPECT_EQ(stats_->stale, 1U);
    EXPECT_EQ(stats_->originRequests, 2U);
    EXPECT_EQ(stats_->originFailures, 0U);  // It did answer, if only with 503.

    setOrigin("v1",
              {{"Cache-Control", "max-age=60, must-revalidate"}, {"Age", "60"}, {"ETag", "\"1\""}});
    client.get("/");
    setOrigin("broken", {}, status::service_unavailable);
    EXPECT_EQ(client.get("/").result(), status::service_unavailable);
}

TEST_F(EdgeTest, KeepsVariantsApart) {
    setOrigin("english", {{"Cache-Control", "max-age=60"}, {"Vary", "Accept-Language"}});
    Client client(startEdge(startOrigin()));
    client.get("/", {{field::accept_language, "en"}});
    EXPECT_EQ(client.get("/", {{field::accept_language, "en"}})["X-Cache"], "HIT");
    setOrigin("deutsch", {{"Cache-Control", "max-age=60"}, {"Vary", "Accept-Language"}});
    const auto german = client.get("/", {{field::accept_language, "de"}});
    EXPECT_EQ(german["X-Cache"], "MISS");
    EXPECT_EQ(german.body(), "deutsch");
}

TEST_F(EdgeTest, SuccessfulWriteInvalidates) {
    setOrigin("v1", {{"Cache-Control", "max-age=60"}});
    Client client(startEdge(startOrigin()));
    client.get("/");
    EXPECT_EQ(client.send(verb::post, "/")["X-Cache"], "BYPASS");
    EXPECT_EQ(client.get("/")["X-Cache"], "MISS");
}

TEST_F(EdgeTest, SimultaneousMissesShareOneFetch) {
    setOrigin("v1", {{"Cache-Control", "max-age=60"}});
    delay_ = 300ms;
    const auto port = startEdge(startOrigin());
    std::atomic<int> intact{0};
    {
        std::vector<std::jthread> clients;
        for (int i = 0; i < 20; ++i) {
            clients.emplace_back([&] {
                if (Client(port).get("/").body() == "v1") {
                    ++intact;
                }
            });
        }
    }
    EXPECT_EQ(intact, 20);
    EXPECT_EQ(requests_, 1);
}

TEST_F(EdgeTest, SimultaneousUncacheableRequestsAllSucceed) {
    delay_ = 50ms;
    const auto port = startEdge(startOrigin());
    std::atomic<int> intact{0};
    {
        std::vector<std::jthread> clients;
        for (int i = 0; i < 20; ++i) {
            clients.emplace_back([&] {
                if (Client(port).get("/").body() == "v1") {
                    ++intact;
                }
            });
        }
    }
    EXPECT_EQ(intact, 20);
    EXPECT_EQ(requests_, 20);
}

TEST_F(EdgeTest, OversizedBodiesPassThroughIntact) {
    cache_.maxObjectBytes = 100'000;
    setOrigin(std::string(300'000, 'x'), {{"Cache-Control", "max-age=60"}});
    {
        Client client(startEdge(startOrigin()));
        EXPECT_EQ(client.get("/").body(), body_);
        EXPECT_EQ(client.get("/")["X-Cache"], "MISS");
    }
    // Length unknown in advance.
    ScriptedServer origin(
        once("HTTP/1.1 200 OK\r\nCache-Control: max-age=60\r\n\r\n" + body_));
    Client client(startEdge(origin.port()));
    for (int i = 0; i < 2; ++i) {
        const auto response = client.get("/");
        EXPECT_EQ(response.body(), body_);
        EXPECT_EQ(response["X-Cache"], "MISS");
    }
}

TEST_F(EdgeTest, RequestWithBodyNeverFillsTheCache) {
    // An origin may answer to the body, which is not part of the cache key.
    setOrigin("for everyone", {{"Cache-Control", "max-age=60"}});
    Client client(startEdge(startOrigin()));
    client.sendRaw("GET / HTTP/1.1\r\nHost: test\r\nContent-Length: 4\r\n\r\nevil");
    EXPECT_EQ(client.receive()["X-Cache"], "BYPASS");
    EXPECT_EQ(lastRequest_.body(), "evil");
    EXPECT_EQ(client.get("/")["X-Cache"], "MISS");
    EXPECT_EQ(client.get("/")["X-Cache"], "HIT");
}

TEST_F(EdgeTest, PassesThroughWhenMemoryIsShort) {
    setOrigin(std::string(300'000, 'x'), {{"Cache-Control", "max-age=60"}, {"ETag", "\"1\""}});
    Client client(startEdge(startOrigin()));
    {
        // As if many other responses were on their way.
        auto others = store_->memoryBudget().share();
        while (others.grow(100'000)) {
        }
        for (int i = 0; i < 2; ++i) {
            const auto response = client.get("/");
            EXPECT_EQ(response["X-Cache"], "MISS");
            EXPECT_TRUE(response.body() == body_);
        }
        client.get("/", {{field::range, "bytes=1-2"}});
        EXPECT_EQ(lastRequest_[field::range], "bytes=1-2");  // Left to the origin.
    }
    // Nothing is remembered against the URL.
    EXPECT_EQ(client.get("/")["X-Cache"], "MISS");
    EXPECT_EQ(client.get("/")["X-Cache"], "HIT");
    EXPECT_GT(store_->memoryBudget().used(), 300'000U);
    store_->purgeAll();
    EXPECT_TRUE(waitUntil([&] { return store_->memoryBudget().used() == 0; }));
}

TEST_F(EdgeTest, SlowClientsCountAgainstTheMemoryLimit) {
    setOrigin(std::string(10'000'000, 'x'), {{"Cache-Control", "max-age=60"}});
    const auto port = startEdge(startOrigin());
    Client slow(port);
    slow.sendRaw("GET / HTTP/1.1\r\nHost: test\r\n\r\n");
    const auto received = slow.readAtLeast(1).size();
    store_->purgeAll();  // Now only the unfinished response needs the body.
    EXPECT_GE(store_->memoryBudget().used(), 10'000'000U);
    slow.readAtLeast(10'000'000 - received);
    EXPECT_TRUE(waitUntil([&] { return store_->memoryBudget().used() == 0; }));
}

TEST_F(EdgeTest, TruncatedCacheableBodyIsNotStored) {
    ScriptedServer origin(
        once("HTTP/1.1 200 OK\r\nCache-Control: max-age=60\r\nContent-Length: 10\r\n\r\nabc"));
    Client client(startEdge(origin.port()));
    EXPECT_EQ(client.get("/").result(), status::bad_gateway);
    EXPECT_EQ(client.get("/").result(), status::bad_gateway);
    EXPECT_EQ(stats_->originFailures, 2U);
}

TEST_F(EdgeTest, DiskCopySurvivesRestartAndOriginOutage) {
    cache_.directory = directory_.string();
    setOrigin("v1", {{"Cache-Control", "max-age=60"}, {"ETag", "\"1\""}});
    const auto originPort = startOrigin();
    EXPECT_EQ(Client(startEdge(originPort)).get("/")["X-Cache"], "MISS");
    restartPool();  // Stops the origin too.
    Client client(startEdge(originPort));
    for (int i = 0; i < 2; ++i) {
        const auto hit = client.get("/");
        EXPECT_EQ(hit["X-Cache"], "HIT");
        EXPECT_EQ(hit.body(), "v1");
        EXPECT_EQ(hit[field::etag], "\"1\"");
    }
}

TEST_F(EdgeTest, CompressesText) {
    std::string text;
    for (int i = 0; i < 2000; ++i) {
        text += "line " + std::to_string(i) + "\n";
    }
    setOrigin(text, {{"Cache-Control", "max-age=60"}, {"ETag", "\"1\""}});
    Client client(startEdge(startOrigin()));
    const auto miss = client.get("/", {{field::accept_encoding, "gzip, br"}});
    EXPECT_EQ(miss["X-Cache"], "MISS");
    EXPECT_EQ(miss[field::content_encoding], "br");
    EXPECT_EQ(lastRequest_[field::accept_encoding], "identity");

    const auto gzip = client.get("/", {{field::accept_encoding, "gzip"}});
    EXPECT_EQ(gzip["X-Cache"], "HIT");
    EXPECT_EQ(gzip[field::content_encoding], "gzip");
    EXPECT_EQ(gzip[field::vary], "Accept-Encoding");
    EXPECT_EQ(gzip[field::etag], "W/\"1\"");
    EXPECT_LT(gzip.body().size(), text.size() / 2);
    std::string unpacked(text.size() + 1, '\0');
    z_stream stream{};
    ASSERT_EQ(inflateInit2(&stream, 15 + 16), Z_OK);
    stream.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(gzip.body().data()));
    stream.avail_in = static_cast<uInt>(gzip.body().size());
    stream.next_out = reinterpret_cast<Bytef*>(unpacked.data());
    stream.avail_out = static_cast<uInt>(unpacked.size());
    EXPECT_EQ(inflate(&stream, Z_FINISH), Z_STREAM_END);
    unpacked.resize(stream.total_out);
    inflateEnd(&stream);
    EXPECT_TRUE(unpacked == text);

    EXPECT_EQ(client.get("/", {{field::accept_encoding, "gzip"}, {field::if_none_match, "W/\"1\""}})
                  .result(),
              status::not_modified);
    const auto plain = client.get("/");
    EXPECT_EQ(plain.count(field::content_encoding), 0U);
    EXPECT_EQ(plain[field::vary], "Accept-Encoding");
    EXPECT_EQ(plain[field::etag], "\"1\"");
    EXPECT_TRUE(plain.body() == text);
    const auto part =
        client.get("/", {{field::accept_encoding, "gzip"}, {field::range, "bytes=0-5"}});
    EXPECT_EQ(part.body(), "line 0");
    EXPECT_EQ(part.count(field::content_encoding), 0U);
    EXPECT_EQ(requests_, 1);
}

TEST_F(EdgeTest, ServesRangesFromCache) {
    setOrigin("0123456789", {{"Cache-Control", "max-age=60"}, {"ETag", "\"1\""}});
    Client client(startEdge(startOrigin()));
    // Even the first request brings the whole body into the cache.
    const auto first = client.get("/", {{field::range, "bytes=2-4"}});
    EXPECT_EQ(first.result(), status::partial_content);
    EXPECT_EQ(first.body(), "234");
    EXPECT_EQ(first[field::content_range], "bytes 2-4/10");
    const auto second = client.get("/", {{field::range, "bytes=-1"}});
    EXPECT_EQ(second["X-Cache"], "HIT");
    EXPECT_EQ(second.body(), "9");
    EXPECT_EQ(client.get("/", {{field::range, "bytes=10-"}}).result(),
              status::range_not_satisfiable);
    EXPECT_EQ(client.get("/").body(), "0123456789");
    EXPECT_EQ(requests_, 1);
}

TEST_F(EdgeTest, PassesRangesOfUncacheableBodiesToOrigin) {
    setOrigin("0123456789", {});
    Client client(startEdge(startOrigin()));
    client.get("/", {{field::range, "bytes=2-4"}});
    EXPECT_EQ(requests_, 2);  // One to find out, one for the range itself.
    client.get("/", {{field::range, "bytes=2-4"}});
    EXPECT_EQ(requests_, 3);  // Remembered.
    EXPECT_EQ(lastRequest_[field::range], "bytes=2-4");
}

TEST_F(EdgeTest, PurgeRemovesStoredAndArrivingResponses) {
    cache_.directory = directory_.string();
    setOrigin("v1", {{"Cache-Control", "max-age=60"}});
    const auto port = startEdge(startOrigin());
    Client client(port);
    client.get("/a");
    client.get("/b");
    store_->purge(*cache::cacheKeyForUrl("http://test/a"));
    EXPECT_EQ(client.get("/b")["X-Cache"], "HIT");
    EXPECT_EQ(client.get("/a")["X-Cache"], "MISS");
    store_->purgeAll();
    EXPECT_EQ(client.get("/a")["X-Cache"], "MISS");
    EXPECT_EQ(client.get("/b")["X-Cache"], "MISS");

    // A response requested before the purge must not be stored after it.
    delay_ = 200ms;
    const int before = requests_;
    std::jthread slow([&] { Client(port).get("/c"); });
    while (requests_ == before) {
        std::this_thread::sleep_for(1ms);
    }
    store_->purgeAll();
    slow.join();
    EXPECT_EQ(client.get("/c")["X-Cache"], "MISS");
    EXPECT_EQ(client.get("/c")["X-Cache"], "HIT");
}

/// A port on which nothing listens.
std::uint16_t closedPort() {
    asio::io_context io;
    return tcp::acceptor(io, {asio::ip::address_v4::loopback(), 0}).local_endpoint().port();
}

TEST_F(EdgeTest, FallsBackToTheNextOrigin) {
    setOrigin("backup", {});  // Not cacheable, so every request needs an origin.
    const auto backup = startOrigin();
    Client client(startEdge(closedPort()));
    EXPECT_EQ(client.get("/").result(), status::bad_gateway);

    settings_.origins.push_back({"backup", upstream_});
    settings_.origins[1].upstream.port = backup;
    control_->apply(settings_);
    for (int i = 0; i < 5; ++i) {
        const auto response = client.send(i % 2 == 0 ? verb::get : verb::post, "/");
        EXPECT_EQ(response.body(), "backup");
    }
    // The first is not tried again for each request.
    const auto origins = control_->snapshot()->origins;
    EXPECT_EQ(origins[0]->requests, 1U);
    EXPECT_EQ(origins[1]->requests, 5U);
    EXPECT_TRUE(origins[0]->avoided());

    // Only one origin that is known to have failed: it is tried all the same.
    settings_.origins.pop_back();
    control_->apply(settings_);
    EXPECT_EQ(control_->snapshot()->origins[0], origins[0]);
    EXPECT_EQ(client.get("/").result(), status::bad_gateway);
    EXPECT_EQ(origins[0]->requests, 2U);
}

TEST_F(EdgeTest, FallsBackWhenAnOriginReportsAnOutage) {
    std::atomic<int> asked{0};
    std::atomic<unsigned> answer{503};
    const auto failing = serve([&](const network::Request& request, const network::RequestContext&)
                                   -> asio::awaitable<network::Reply> {
        ++asked;
        co_return network::makeResponse(request, static_cast<status>(answer.load()), "text/plain",
                                        "primary");
    });
    setOrigin("backup", {});
    const auto backup = startOrigin();
    Client client(startEdge(failing->port()));
    settings_.origins.push_back({"backup", upstream_});
    settings_.origins[1].upstream.port = backup;
    control_->apply(settings_);
    EXPECT_EQ(client.get("/").body(), "backup");
    EXPECT_EQ(asked, 1);

    // If all report an outage, the visitor gets the answer of the first one asked.
    setOrigin("also down", {}, status::bad_gateway);
    const auto response = client.get("/");
    EXPECT_EQ(response.result(), status::bad_gateway);
    EXPECT_EQ(response.body(), "also down");

    // Other errors are the answer, not an outage. A new object: nothing is avoided.
    settings_.origins[0].name = "renamed";
    control_->apply(settings_);
    answer = 500;
    EXPECT_EQ(client.get("/").body(), "primary");
    // A POST may have had an effect, so it is not repeated.
    answer = 503;
    EXPECT_EQ(client.send(verb::post, "/").body(), "primary");
}

TEST_F(EdgeTest, CacheRulesOverrideTheOrigin) {
    settings_.rules = {{"/api/", {}, {}, true},
                       {"/long/", 1h, 5s, false},
                       {"/never/", 0s, {}, false}};
    settings_.defaultTtl = 1min;
    setOrigin("x", {{"Cache-Control", "max-age=0"}, {"Expires", "0"}});
    Client client(startEdge(startOrigin()));
    const auto second = [&](const std::string& target) {
        client.get(target);
        return client.get(target);
    };
    const auto kept = second("/long/a?b");
    EXPECT_EQ(kept["X-Cache"], "HIT");
    EXPECT_EQ(kept[field::cache_control], "max-age=5");
    EXPECT_EQ(kept.count(field::expires), 0U);
    EXPECT_EQ(kept.count(field::age), 0U);
    EXPECT_EQ(second("/a?/long/")["X-Cache"], "MISS");  // The path decides, not the query.
    EXPECT_EQ(second("/a?/long/")[field::cache_control], "max-age=0");

    setOrigin("x", {{"Cache-Control", "max-age=60"}});
    EXPECT_EQ(second("/api/a")["X-Cache"], "BYPASS");
    EXPECT_EQ(second("/never/a")["X-Cache"], "MISS");
    EXPECT_EQ(second("/b")["X-Cache"], "HIT");

    setOrigin("x", {});
    EXPECT_EQ(second("/c")["X-Cache"], "HIT");  // By the default lifetime.
    settings_.defaultTtl.reset();
    control_->apply(settings_);
    EXPECT_EQ(second("/d")["X-Cache"], "MISS");

    // What is meant for one visitor is never kept, and errors do not stay for an hour.
    for (const auto& header : std::vector<std::pair<std::string, std::string>>{
             {"Cache-Control", "private"}, {"Cache-Control", "no-store"}, {"Set-Cookie", "a=1"}}) {
        setOrigin("x", {header});
        EXPECT_EQ(second("/long/" + header.second)["X-Cache"], "MISS") << header.second;
    }
    setOrigin("gone", {}, status::not_found);
    EXPECT_EQ(second("/long/404")["X-Cache"], "MISS");
}

TEST_F(EdgeTest, CompressionFollowsTheSettings) {
    setOrigin(std::string(2000, 'x'), {{"Cache-Control", "max-age=60"}});
    settings_.compression = {true, false, 1000};
    Client client(startEdge(startOrigin()));
    const auto encodingOf = [&](const std::string& target) {
        return std::string{std::string_view{
            client.get(target, {{field::accept_encoding, "br, gzip"}})[field::content_encoding]}};
    };
    EXPECT_EQ(encodingOf("/1"), "gzip");
    settings_.compression = {true, true, 1000};
    control_->apply(settings_);
    EXPECT_EQ(encodingOf("/2"), "br");
    settings_.compression.minBytes = 3000;
    control_->apply(settings_);
    EXPECT_EQ(encodingOf("/3"), "");
    settings_.compression = {false, false, 1};
    control_->apply(settings_);
    EXPECT_EQ(encodingOf("/4"), "");
}

}  // namespace
}  // namespace cdn::edge
