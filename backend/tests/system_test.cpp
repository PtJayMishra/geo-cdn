// Tests of the finished program: real processes, the shipped configuration
// files, and events that cannot be staged inside one process, such as crashes.

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include <boost/asio/ssl/context.hpp>
#include <boost/asio/ssl/stream.hpp>
#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include "cluster.hpp"
#include "test_client.hpp"

namespace cdn::test {
namespace {

namespace fs = std::filesystem;
using namespace std::chrono_literals;
using http::field;
using http::status;
using http::verb;
using nlohmann::json;

/// Bytes without a pattern that a mix-up of positions could preserve.
std::string noise(std::size_t size, std::uint64_t seed) {
    std::string bytes(size, '\0');
    for (auto& c : bytes) {
        seed = seed * 6364136223846793005U + 1442695040888963407U;
        c = static_cast<char>(seed >> 56);
    }
    return bytes;
}

class SystemTest : public ::testing::Test {
protected:
    void SetUp() override { cluster_.publish("index.html", home_); }

    [[nodiscard]] Client connect(const std::string& node) const {
        return Client(cluster_.port(node));
    }

    static json statusOf(Client& client) {
        const auto authorization = std::string("Bearer ") + Cluster::kToken;
        return json::parse(
            client.get("/cdn/status", {{field::authorization, authorization}}).body());
    }

    static Response purge(Client& client, const json& order) {
        const auto body = order.dump();
        client.sendRaw("POST /cache/purge HTTP/1.1\r\nHost: t\r\nAuthorization: Bearer " +
                       std::string(Cluster::kToken) +
                       "\r\nContent-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body);
        return client.receive();
    }

    [[nodiscard]] Response configure(const std::string& node, const json& document,
                                     const std::string& token = Cluster::kToken) const {
        auto client = connect(node);
        const auto body = document.dump();
        client.sendRaw("PUT /cdn/config HTTP/1.1\r\nHost: t\r\nAuthorization: Bearer " + token +
                       "\r\nContent-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body);
        return client.receive();
    }

    [[nodiscard]] std::size_t countOfHealthy() const {
        const auto text = cluster_.output("router");
        std::size_t count = 0;
        for (auto at = text.find("is healthy"); at != std::string::npos;
             at = text.find("is healthy", at + 1)) {
            ++count;
        }
        return count;
    }

    /// Number of responses that an edge has completely written to its disk.
    [[nodiscard]] int savedFiles(const std::string& edge) const {
        std::error_code ignored;  // The directory may not exist yet.
        int count = 0;
        for (fs::directory_iterator file(cluster_.directory() / ("cache-" + edge), ignored), end;
             file != end; file.increment(ignored)) {
            count += file->path().extension().empty() ? 1 : 0;  // Others are unfinished.
        }
        return count;
    }

    /// Runs the program with `arguments` until it ends by itself.
    std::pair<std::optional<int>, std::string> run(const std::vector<std::string>& arguments) {
        const auto output = cluster_.directory() / "run.out";
        NodeProcess process(arguments, output);
        const auto code = process.waitForExit(20s);
        return {code, readFile(output)};
    }

    std::string home_ = "<!doctype html><title>home</title>";
    Cluster cluster_;
};

TEST_F(SystemTest, DeliversTheWebsiteThroughBothEdges) {
    const std::string text(20'000, 't');
    const std::string video = noise(17 * 1024 * 1024 + 3, 1);  // Too large to be cached.
    cluster_.publish("docs/page.txt", text);
    cluster_.publish("video.mp4", video);
    cluster_.publish("../secret.txt", "SECRET");
    cluster_.startAll();
    auto client = connect("router");

    bool used[2]{};
    for (int round = 0; round < 4; ++round) {
        const auto response = client.get("/");
        EXPECT_EQ(response.body(), home_);
        // Turns alternate, so the third and fourth request find a filled cache.
        EXPECT_EQ(response["X-Cache"], round < 2 ? "MISS" : "HIT");
        used[contains(response[field::via], "edge-2") ? 1 : 0] = true;
    }
    EXPECT_TRUE(used[0] && used[1]);

    EXPECT_TRUE(client.get("/video.mp4").body() == video);
    const auto part = client.get("/video.mp4", {{field::range, "bytes=9000000-9999999"}});
    EXPECT_EQ(part.result(), status::partial_content);
    EXPECT_TRUE(part.body() == video.substr(9'000'000, 1'000'000));
    const auto packed = client.get("/docs/page.txt", {{field::accept_encoding, "br"}});
    EXPECT_EQ(packed[field::content_encoding], "br");
    EXPECT_LT(packed.body().size(), 1000U);

    EXPECT_EQ(client.send(verb::head, "/")[field::content_length], std::to_string(home_.size()));
    EXPECT_EQ(client.get("/docs")[field::location], "/docs/");
    EXPECT_EQ(client.get("/missing").result(), status::not_found);
    for (const auto* target : {"/../secret.txt", "/%2e%2e/secret.txt", "/..%5csecret.txt"}) {
        const auto response = client.get(target);
        EXPECT_GE(response.result_int(), 400U) << target;
        EXPECT_FALSE(contains(response.body(), "SECRET")) << target;
    }
}

TEST_F(SystemTest, VisitorsDoNotNoticeACrashedEdge) {
    cluster_.startAll();
    std::atomic<bool> stop{false};
    std::atomic<int> good{0};
    std::atomic<int> bad{0};
    {
        std::vector<std::jthread> visitors;
        for (int i = 0; i < 4; ++i) {
            visitors.emplace_back([&] {
                while (!stop) {
                    try {
                        auto client = connect("router");
                        for (int j = 0; j < 20 && !stop; ++j) {
                            ++(client.get("/").body() == home_ ? good : bad);
                        }
                    } catch (const std::exception&) {
                        ++bad;
                    }
                }
            });
        }
        std::this_thread::sleep_for(200ms);
        cluster_.process("edge1").kill();
        EXPECT_TRUE(waitUntil(
            [&] { return contains(cluster_.output("router"), "edge edge-1 is unhealthy"); }));
        cluster_.start("edge1");
        auto client = connect("router");
        EXPECT_TRUE(waitUntil([&] { return contains(client.get("/")[field::via], "edge-1"); }));
        stop = true;
    }
    EXPECT_EQ(bad, 0);
    EXPECT_GT(good, 100);
}

TEST_F(SystemTest, FinishesDownloadsBeforeStopping) {
    const std::string video = noise(48 * 1024 * 1024, 2);
    cluster_.publish("video.mp4", video);
    cluster_.startAll();
    auto client = connect("router");
    client.sendRaw("GET /video.mp4 HTTP/1.1\r\nHost: t\r\n\r\n");
    std::string received = client.readAtLeast(1024 * 1024);

    // All at once: every node is still needed for this one download.
    for (const auto* node : {"origin", "edge1", "edge2", "router"}) {
        cluster_.process(node).requestStop();
    }
    EXPECT_TRUE(waitUntil([&] { return contains(cluster_.output("router"), "shutting down"); }));
    EXPECT_FALSE(cluster_.process("router").waitForExit(100ms));
    const auto body = received.find("\r\n\r\n") + 4;
    received += client.readAtLeast(body + video.size() - received.size());
    EXPECT_TRUE(received.substr(body) == video);
    for (const auto* node : {"origin", "edge1", "edge2", "router"}) {
        EXPECT_EQ(cluster_.process(node).waitForExit(10s), 0) << cluster_.output(node);
        EXPECT_TRUE(contains(cluster_.output(node), "stopped")) << node;
    }
}

TEST_F(SystemTest, CacheSurvivesACrashAndAnOriginOutage) {
    cluster_.start("origin");
    cluster_.start("edge1");
    {
        auto client = connect("edge1");
        EXPECT_EQ(client.get("/")["X-Cache"], "MISS");
        EXPECT_TRUE(waitUntil([&] { return savedFiles("edge1") == 1; }));
        EXPECT_EQ(statusOf(client)["cache"]["disk_entries"], 1);
    }
    cluster_.process("edge1").kill();
    cluster_.process("origin").kill();
    cluster_.start("edge1");
    const auto response = connect("edge1").get("/");
    EXPECT_EQ(response["X-Cache"], "HIT");
    EXPECT_EQ(response.body(), home_);
}

TEST_F(SystemTest, CrashWhileWritingNeverDamagesTheCache) {
    const std::string page = noise(200'000, 3);
    cluster_.publish("page.bin", page);
    cluster_.start("origin");
    cluster_.start("edge1");
    constexpr int kUrls = 120;
    const auto target = [](int i) { return "/page.bin?" + std::to_string(i); };
    std::jthread visitor([&] {
        try {
            auto client = connect("edge1");
            for (int i = 0; i < kUrls; ++i) {
                client.get(target(i));
            }
        } catch (const std::exception&) {
            // Expected: the edge crashes in the middle of this.
        }
    });
    EXPECT_TRUE(waitUntil([&] { return savedFiles("edge1") >= 20; }));
    cluster_.process("edge1").kill();
    visitor.join();

    cluster_.start("edge1");
    auto client = connect("edge1");
    int hits = 0;
    for (int i = 0; i < kUrls; ++i) {
        const auto response = client.get(target(i));
        EXPECT_TRUE(response.body() == page) << i;
        hits += response["X-Cache"] == "HIT" ? 1 : 0;
    }
    EXPECT_GE(hits, 20);
    EXPECT_LT(hits, kUrls);  // Otherwise the crash came too late to prove anything.
}

TEST_F(SystemTest, AdministrationCoversAllNodes) {
    cluster_.startAll();
    auto client = connect("router");
    for (int i = 0; i < 10; ++i) {
        client.get("/");
    }
    // An edge counts a request just after its response has left.
    json state;
    EXPECT_TRUE(waitUntil([&] {
        state = statusOf(client);
        return state["edges"][0]["status"]["requests"] == 5 &&
               state["edges"][1]["status"]["requests"] == 5;
    }));
    EXPECT_EQ(state["requests"], 10);
    ASSERT_EQ(state["edges"].size(), 2U);
    for (const auto& edge : state["edges"]) {
        EXPECT_EQ(edge["requests"], 5);
        EXPECT_EQ(edge["failures"], 0);
        EXPECT_EQ(edge["status"]["cache"]["hit"], 4);
        EXPECT_EQ(edge["status"]["cache"]["miss"], 1);
    }

    cluster_.publish("index.html", "new version");
    EXPECT_EQ(client.get("/").body(), home_);
    const auto url = "http://test/";  // The Host that the test client sends.
    EXPECT_EQ(purge(client, {{"url", url}}).result(), status::ok);
    for (int i = 0; i < 2; ++i) {
        const auto response = client.get("/");
        EXPECT_EQ(response["X-Cache"], "MISS");
        EXPECT_EQ(response.body(), "new version");
    }

    // One edge misses the purge, and the administrator must learn about it.
    cluster_.process("edge2").kill();
    const auto partial = purge(client, {{"all", true}});
    EXPECT_EQ(partial.result(), status::bad_gateway);
    EXPECT_EQ(json::parse(partial.body())["edges"][0]["purged"], true);
    EXPECT_EQ(json::parse(partial.body())["edges"][1]["purged"], false);
    for (const auto* path : {"/metrics", "/cdn/status"}) {
        for (const auto* node : {"origin", "edge1", "router"}) {
            EXPECT_EQ(connect(node).get(path).result(), status::unauthorized) << node << path;
        }
    }
}

TEST_F(SystemTest, ServesHttpsAndStopsWithOpenConnections) {
    cluster_.startAll();
    asio::io_context io;
    asio::ssl::context tls(asio::ssl::context::tls_client);
    asio::ssl::stream<asio::ip::tcp::socket> stream(io, tls);
    stream.next_layer().connect({asio::ip::address_v4::loopback(), cluster_.httpsPort()});
    stream.handshake(asio::ssl::stream_base::client);
    network::Request request{verb::get, "/", 11};
    request.set(field::host, "t");
    http::write(stream, request);
    boost::beast::flat_buffer buffer;
    Response response;
    http::read(stream, buffer, response);
    EXPECT_EQ(response.body(), home_);
    EXPECT_EQ(connect("router").get("/").body(), home_);

    const auto idle = connect("router");
    cluster_.process("router").requestStop();
    EXPECT_EQ(cluster_.process("router").waitForExit(5s), 0);
}

TEST_F(SystemTest, StaysResponsiveUnderStalledConnections) {
    cluster_.startAll();
    std::vector<std::unique_ptr<Client>> stalled;
    for (int i = 0; i < 300; ++i) {
        stalled.push_back(std::make_unique<Client>(cluster_.port("router")));
        if (i % 2 == 0) {
            stalled.back()->sendRaw("GET / HTTP/1.1\r\nHost: t\r\nX-Slow: ");
        }
    }
    auto client = connect("router");
    const auto started = std::chrono::steady_clock::now();
    for (int i = 0; i < 100; ++i) {
        ASSERT_EQ(client.get("/").body(), home_);
    }
    EXPECT_LT(std::chrono::steady_clock::now() - started, 5s);
}

TEST_F(SystemTest, AdministrationIsOffWithoutToken) {
    Cluster::setToken("");
    cluster_.start("origin");
    EXPECT_TRUE(contains(cluster_.output("origin"), "CDN_ADMIN_TOKEN is not set"));
    auto client = connect("origin");
    EXPECT_EQ(client.get("/metrics").result(), status::forbidden);
    EXPECT_EQ(client.get("/metrics", {{field::authorization, "Bearer "}}).result(),
              status::forbidden);
    EXPECT_EQ(client.get("/").body(), home_);

    Cluster::setToken("too-short");
    EXPECT_THROW(cluster_.start("origin"), std::runtime_error);
    EXPECT_TRUE(contains(cluster_.output("origin"), "at least 16"));
}

TEST_F(SystemTest, ExplainsWhyItCannotStart) {
    EXPECT_EQ(run({}).first, 2);
    EXPECT_EQ(run({"--help"}).first, 0);

    const auto path = (cluster_.directory() / "bad.json").string();
    const auto expectFailure = [&](const std::string& content, std::string_view reason) {
        std::ofstream(path, std::ios::trunc) << content;
        const auto [code, output] = run({"--config", path});
        EXPECT_EQ(code, 1) << content;
        EXPECT_TRUE(contains(output, "fatal: ")) << output;
        EXPECT_TRUE(contains(output, reason)) << output;
    };
    expectFailure("{", "parse error");
    expectFailure(R"({"role": "edge", "name": "e", "sever": {}})", "'sever'");
    auto config = cluster_.config("origin");
    config["origin"]["root"] = "does-not-exist";
    expectFailure(config.dump(), "origin.root");
    config = cluster_.config("router");
    config["server"]["tls"]["certificate"] = "does-not-exist.crt";
    expectFailure(config.dump(), "cannot use certificate");

    cluster_.start("origin");  // Now its port is taken.
    expectFailure(cluster_.config("origin").dump(), "bind");
    const auto [code, output] = run({"--config", "does-not-exist.json"});
    EXPECT_EQ(code, 1);
    EXPECT_TRUE(contains(output, "cannot open")) << output;
}

TEST_F(SystemTest, NodesExplainWhatTheyDid) {
    cluster_.publish("images/a.txt", "a");
    cluster_.startAll();
    const auto authorization = std::string("Bearer ") + Cluster::kToken;
    const auto ask = [&](Client& client, const std::string& target) {
        const auto response = client.get(target, {{field::authorization, authorization}});
        EXPECT_EQ(response.result(), status::ok) << target;
        return json::parse(response.body());
    };
    auto router = connect("router");
    auto edge = connect("edge1");
    router.get("/images/a.txt?\xff");
    router.get("/images/a.txt");
    router.get("/images/a.txt");
    router.get("/images/a.txt");

    const auto logs = ask(router, "/cdn/logs?limit=5000");
    std::vector<json> requests;
    bool sawEdge = false;
    for (const auto& entry : logs["entries"]) {
        if (entry["type"] == "access") {
            requests.push_back(entry);
        }
        sawEdge = sawEdge || entry["category"] == "edge";
    }
    EXPECT_TRUE(sawEdge);
    ASSERT_EQ(requests.size(), 4U);  // Neither probes nor the request for the logs.
    EXPECT_EQ(requests[3]["url"], "test/images/a.txt");
    EXPECT_EQ(requests[3]["client"], "127.0.0.1");
    EXPECT_EQ(requests[3]["cache_result"], "HIT");
    EXPECT_EQ(requests[3]["status"], 200);
    const auto newer = ask(router, "/cdn/logs?start=" + logs["start_id"].dump() +
                                       "&after=" + logs["last_seq"].dump());
    EXPECT_EQ(newer["entries"].size(), 0U);
    EXPECT_EQ(newer["lost"], 0);

    const auto objects = [&] { return ask(edge, "/cdn/cache/objects?prefix=test/images/"); };
    EXPECT_GE(objects()["objects"].size(), 1U);
    // Visitors cannot reach the internal addresses of an edge through the router.
    EXPECT_EQ(router.get("/cdn/cache/objects", {{field::authorization, authorization}}).result(),
              status::not_found);
    EXPECT_EQ(router.get("/cdn/anything").result(), status::not_found);

    EXPECT_EQ(purge(router, {{"path", "/images/"}}).result(), status::ok);
    EXPECT_EQ(objects()["objects"].size(), 0U);
}

TEST_F(SystemTest, RouterTakesNewSettingsWhileRunning) {
    cluster_.startAll();
    const auto put = [&](const json& document, const std::string& token = Cluster::kToken) {
        return configure("router", document, token);
    };
    auto section = cluster_.config("router")["router"];
    section.erase("proxy");
    section["edges"][0]["state"] = "maintenance";
    section["delivery"] = {{"response_headers", {{{"name", "X-Site"}, {"value", "mine"}}}},
                           {"allowed_methods", {"GET"}}};
    EXPECT_EQ(put({{"version", 1}, {"router", section}}, "wrong-token-0000000").result(),
              status::unauthorized);
    auto wrong = section;
    wrong["edges"][0]["weight"] = 1000;
    const auto refused = put({{"version", 1}, {"router", wrong}});
    EXPECT_EQ(refused.result(), status::unprocessable_entity);
    EXPECT_TRUE(contains(refused.body(), "router.edges[0].weight")) << refused.body();

    EXPECT_EQ(put({{"version", 2}, {"router", section}}).result(), status::ok);
    EXPECT_EQ(put({{"version", 1}, {"router", section}}).result(), status::conflict);
    const auto check = [&] {
        auto client = connect("router");
        for (int i = 0; i < 6; ++i) {
            const auto response = client.get("/");
            EXPECT_EQ(response.body(), home_);
            EXPECT_TRUE(contains(response[field::via], "edge-2"));
            EXPECT_EQ(response["X-Site"], "mine");
        }
        EXPECT_EQ(client.send(verb::delete_, "/").result(), status::method_not_allowed);
        EXPECT_EQ(statusOf(client)["config_version"], 2);
    };
    check();
    // Still so after a crash, although the configuration file says otherwise.
    cluster_.process("router").kill();
    cluster_.start("router");
    EXPECT_TRUE(waitUntil([&] { return countOfHealthy() == 2; }));
    check();
}

TEST_F(SystemTest, EdgeTakesNewSettingsWhileRunning) {
    cluster_.publish("api/data", "data");
    cluster_.start("origin");
    cluster_.start("edge1");
    // The real origin is the second choice, behind one that does not exist.
    const json section{
        {"origins",
         {{{"name", "gone"}, {"host", "127.0.0.1"}, {"port", 1}, {"connect_timeout_ms", 200}},
          {{"name", "real"}, {"host", "localhost"}, {"port", cluster_.port("origin")}}}},
        {"cache", {{"memory_bytes", 1000000},
                   {"rules", {{{"path_prefix", "/api/"}, {"bypass", true}}}}}}};
    EXPECT_EQ(configure("edge1", {{"version", 1}, {"router", section}}).result(),
              status::unprocessable_entity);
    EXPECT_EQ(configure("edge1", {{"version", 1}, {"edge", section}}).result(), status::ok);
    const auto check = [&] {
        auto client = connect("edge1");
        EXPECT_EQ(client.get("/api/data").body(), "data");
        EXPECT_EQ(client.get("/api/data")["X-Cache"], "BYPASS");
        EXPECT_EQ(client.get("/").body(), home_);
        const auto state = statusOf(client);
        EXPECT_EQ(state["config_version"], 1);
        EXPECT_EQ(state["cache"]["memory_limit_bytes"], 1000000);
        EXPECT_EQ(state["origins"][0]["name"], "gone");
        EXPECT_EQ(state["origins"][0]["working"], false);
        EXPECT_GE(state["origins"][1]["requests"], 2);
    };
    check();
    cluster_.process("edge1").kill();
    cluster_.start("edge1");
    check();
}

}  // namespace
}  // namespace cdn::test
