#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>
#include <spdlog/sinks/null_sink.h>

#include "common/http_date.hpp"
#include "network/http_server.hpp"
#include "network/io_thread_pool.hpp"
#include "origin/mime_types.hpp"
#include "origin/static_file_handler.hpp"
#include "origin/url_path.hpp"
#include "test_client.hpp"

namespace cdn::origin {
namespace {

namespace fs = std::filesystem;
using namespace std::chrono_literals;
using test::Client;
using test::http::field;
using test::http::status;
using test::http::verb;

TEST(MimeTypeTest, DetectsKnownAndUnknownTypes) {
    EXPECT_EQ(mimeTypeFor(".html"), "text/html; charset=utf-8");
    EXPECT_EQ(mimeTypeFor(".PNG"), "image/png");
    EXPECT_EQ(mimeTypeFor(".mp4"), "video/mp4");
    EXPECT_EQ(mimeTypeFor(".exe"), "application/octet-stream");
    EXPECT_EQ(mimeTypeFor(""), "application/octet-stream");
}

TEST(HttpDateTest, RoundTripsAndRejectsInvalid) {
    const std::string text = "Sun, 06 Nov 1994 08:49:37 GMT";
    const auto time = common::parseHttpDate(text);
    ASSERT_TRUE(time);
    EXPECT_EQ(time->time_since_epoch().count(), 784111777);
    EXPECT_EQ(common::formatHttpDate(*time), text);
    for (const auto* bad : {"", "Mon, 06 Nov 1994 08:49:37 GMT", "Sun, 31 Feb 1994 08:49:37 GMT",
                            "Sun, 06 Nov 1994 25:49:37 GMT", "Sun, 06 Nov 1994 08:49:37 UTC",
                            "Sunday, 06-Nov-94 08:49:37 GMT"}) {
        EXPECT_FALSE(common::parseHttpDate(bad)) << bad;
    }
}

TEST(UrlPathTest, DecodesValidPaths) {
    EXPECT_EQ(std::get<fs::path>(toRelativePath("/")), fs::path());
    EXPECT_EQ(std::get<fs::path>(toRelativePath("/a/b%20c.txt")), fs::path("a") / "b c.txt");
    EXPECT_EQ(std::get<fs::path>(toRelativePath("/a/")), fs::path("a"));
}

TEST(UrlPathTest, RefusesUnsafePaths) {
    for (const auto* bad : {"", "a", "http://x/a", "/..", "/../a", "/a/../b", "/%2e%2e/a", "/./a",
                            "//a", "/a//b", "/a%2fb", "/a%5cb", "/a\\b", "/C:/a", "/a::$DATA",
                            "/a%00.txt", "/a%0d%0ab", "/%", "/%2", "/%zz", "/%+1"}) {
        const auto result = toRelativePath(bad);
        ASSERT_TRUE(std::holds_alternative<PathError>(result)) << bad;
        EXPECT_EQ(std::get<PathError>(result), PathError::Malformed) << bad;
    }
    EXPECT_EQ(std::get<PathError>(toRelativePath("/.git/config")), PathError::Hidden);
    // Decoded exactly once: this names a literal "%2e%2e", not a parent.
    EXPECT_EQ(std::get<fs::path>(toRelativePath("/%252e%252e")), fs::path("%2e%2e"));
}

class OriginTest : public ::testing::Test {
protected:
    void SetUp() override {
        base_ = fs::temp_directory_path() / ("cdn-origin-" + std::to_string(std::random_device{}()));
        root_ = base_ / "root";
        write("root/index.html", "<h1>home</h1>");
        write("root/docs/index.html", "docs");
        write("root/empty/file.txt", "x");
        write("root/zero.txt", "");
        write("root/.env", "SECRET");
        write("root-private/secret.txt", "SECRET");
        serverConfig_.port = 0;
        serverConfig_.threads = 4;
        logger_ = std::make_shared<spdlog::logger>(
            "test", std::make_shared<spdlog::sinks::null_sink_mt>());
    }

    void TearDown() override {
        server_.reset();
        pool_.reset();
        std::error_code ignored;
        fs::remove(root_ / "link", ignored);  // The link itself, before recursing.
        fs::remove_all(base_, ignored);
    }

    void write(const fs::path& relative, std::string_view content) const {
        fs::create_directories((base_ / relative).parent_path());
        std::ofstream file(base_ / relative, std::ios::binary);
        file << content;
        file.close();
        ASSERT_TRUE(file) << "could not write " << relative;
    }

    std::uint16_t start() {
        common::OriginConfig config;
        config.root = root_.string();
        config.cacheControl = "public, max-age=60";
        pool_ = std::make_unique<network::IoThreadPool>(serverConfig_.threads, logger_);
        server_ = network::HttpServer::create(pool_->context(), serverConfig_,
                                              makeStaticFileHandler(config), logger_);
        server_->start();
        return server_->port();
    }

    fs::path base_;
    fs::path root_;
    common::ServerConfig serverConfig_;
    common::LoggerPtr logger_;
    std::unique_ptr<network::IoThreadPool> pool_;
    std::shared_ptr<network::HttpServer> server_;
};

TEST_F(OriginTest, ServesFileWithMetadata) {
    Client client(start());
    for (const auto* target : {"/", "/index.html", "/index.html?v=2"}) {
        const auto response = client.get(target);
        EXPECT_EQ(response.result(), status::ok);
        EXPECT_EQ(response.body(), "<h1>home</h1>");
        EXPECT_EQ(response[field::content_type], "text/html; charset=utf-8");
        EXPECT_EQ(response[field::cache_control], "public, max-age=60");
        EXPECT_NE(response[field::etag], "");
        EXPECT_TRUE(common::parseHttpDate(response[field::last_modified]));
    }
    EXPECT_EQ(client.get("/zero.txt").body(), "");
}

TEST_F(OriginTest, HeadMatchesGetWithoutBody) {
    Client client(start());
    const auto head = client.send(verb::head, "/index.html");
    const auto get = client.get("/index.html");
    EXPECT_EQ(head.result(), status::ok);
    EXPECT_EQ(head[field::content_length], "13");
    EXPECT_EQ(head[field::etag], get[field::etag]);
    EXPECT_EQ(get.body(), "<h1>home</h1>");
}

TEST_F(OriginTest, HandlesDirectoriesAndMissingFiles) {
    Client client(start());
    const auto redirect = client.get("/docs?a=1");
    EXPECT_EQ(redirect.result(), status::moved_permanently);
    EXPECT_EQ(redirect[field::location], "/docs/?a=1");
    EXPECT_EQ(client.get("/docs/").body(), "docs");
    for (const auto* target : {"/missing.txt", "/empty/", "/index.html/", "/nul", "/con.txt"}) {
        EXPECT_EQ(client.get(target).result(), status::not_found) << target;
    }
}

TEST_F(OriginTest, RefusesOtherMethods) {
    const auto response = Client(start()).send(verb::post, "/index.html");
    EXPECT_EQ(response.result(), status::method_not_allowed);
    EXPECT_EQ(response[field::allow], "GET, HEAD");
}

TEST_F(OriginTest, ValidatesConditionalRequests) {
    Client client(start());
    const auto original = client.get("/index.html");
    const std::string etag = original[field::etag];
    const std::string modified = original[field::last_modified];

    for (const auto& value : {etag, "W/" + etag, "\"other\", " + etag, std::string("*")}) {
        const auto response = client.get("/index.html", {{field::if_none_match, value}});
        EXPECT_EQ(response.result(), status::not_modified) << value;
        EXPECT_EQ(response[field::etag], etag);
        EXPECT_EQ(response.body(), "");
    }
    EXPECT_EQ(client.get("/index.html", {{field::if_modified_since, modified}}).result(),
              status::not_modified);
    EXPECT_EQ(client.get("/index.html", {{field::if_modified_since, "Sun, 06 Nov 1994 08:49:37 GMT"}})
                  .result(),
              status::ok);
    // If-None-Match wins when both are present.
    EXPECT_EQ(client.get("/index.html", {{field::if_none_match, "\"other\""},
                                         {field::if_modified_since, modified}})
                  .result(),
              status::ok);

    write("root/index.html", "changed content");
    const auto updated = client.get("/index.html", {{field::if_none_match, etag}});
    EXPECT_EQ(updated.result(), status::ok);
    EXPECT_EQ(updated.body(), "changed content");
}

TEST_F(OriginTest, ServesRanges) {
    Client client(start());  // The file is "<h1>home</h1>", 13 bytes.
    const std::string etag = client.get("/index.html")[field::etag];
    struct Case {
        std::string range, body, contentRange;
    };
    for (const auto& [range, body, contentRange] : std::vector<Case>{
             {"bytes=0-3", "<h1>", "bytes 0-3/13"},
             {"bytes=4-7", "home", "bytes 4-7/13"},
             {"bytes=8-", "</h1>", "bytes 8-12/13"},
             {"bytes=-5", "</h1>", "bytes 8-12/13"},
             {"bytes=-99", "<h1>home</h1>", "bytes 0-12/13"},
             {"bytes=12-99999999999999999999999", ">", "bytes 12-12/13"},
         }) {
        const auto response = client.get("/index.html", {{field::range, range}});
        EXPECT_EQ(response.result(), status::partial_content) << range;
        EXPECT_EQ(response.body(), body) << range;
        EXPECT_EQ(response[field::content_range], contentRange) << range;
        EXPECT_EQ(response[field::etag], etag);
    }
    for (const std::string outside : {"bytes=13-", "bytes=-0"}) {
        const auto response = client.get("/index.html", {{field::range, outside}});
        EXPECT_EQ(response.result(), status::range_not_satisfiable) << outside;
        EXPECT_EQ(response[field::content_range], "bytes */13");
    }
    for (const std::string ignored :
         {"bytes=0-1,3-4", "bytes=5-2", "bytes=a-b", "bytes=-", "lines=0-3", "bytes=1"}) {
        EXPECT_EQ(client.get("/index.html", {{field::range, ignored}}).result(), status::ok)
            << ignored;
    }
    const auto conditional = [&](std::string_view version) {
        return client.get("/index.html", {{field::range, "bytes=0-3"}, {field::if_range, version}})
            .result();
    };
    EXPECT_EQ(conditional(etag), status::partial_content);
    EXPECT_EQ(conditional("\"other\""), status::ok);
    EXPECT_EQ(conditional("W/" + etag), status::ok);
}

TEST_F(OriginTest, StreamsLargeRanges) {
    std::string content(3 * 1024 * 1024, '\0');
    for (std::size_t i = 0; i < content.size(); ++i) {
        content[i] = static_cast<char>(i * 7 + i / 251);
    }
    write("root/video.mp4", content);
    Client client(start());
    const auto response = client.get("/video.mp4", {{field::range, "bytes=1000001-2900000"}});
    EXPECT_TRUE(response.body() == content.substr(1000001, 1900000));
}

TEST_F(OriginTest, NeverServesOutsideRootOrHiddenFiles) {
#ifdef _WIN32
    const std::string command = "mklink /J \"" + (root_ / "link").string() + "\" \"" +
                                (base_ / "root-private").string() + "\" >nul";
    ASSERT_EQ(std::system(command.c_str()), 0);
#else
    fs::create_directory_symlink(base_ / "root-private", root_ / "link");
#endif
    ASSERT_TRUE(fs::exists(root_ / "link" / "secret.txt"));
    Client client(start());
    for (const auto* target :
         {"/../root-private/secret.txt", "/%2e%2e/root-private/secret.txt",
          "/..%5croot-private%5csecret.txt", "/link/secret.txt", "/.env", "/ENV~1", "/%2eenv",
          "/index.html::$DATA"}) {
        const auto response = client.get(target);
        EXPECT_GE(response.result_int(), 400U) << target;
        EXPECT_EQ(response.body().find("SECRET"), std::string::npos) << target;
    }
}

TEST_F(OriginTest, RejectsMissingRoot) {
    common::OriginConfig config;
    config.root = (base_ / "nowhere").string();
    EXPECT_THROW(static_cast<void>(makeStaticFileHandler(config)), common::ConfigError);
}

TEST_F(OriginTest, StreamsLargeFileToConcurrentClients) {
    std::string content(8 * 1024 * 1024 + 7, '\0');
    std::minstd_rand random(1);
    for (auto& c : content) {
        c = static_cast<char>(random());
    }
    write("root/video.mp4", content);
    const auto port = start();
    std::atomic<int> intact{0};
    {
        std::vector<std::jthread> clients;
        for (int i = 0; i < 8; ++i) {
            clients.emplace_back([&] {
                if (Client(port).get("/video.mp4").body() == content) {
                    ++intact;
                }
            });
        }
    }
    EXPECT_EQ(intact, 8);
}

TEST_F(OriginTest, FilesCanBeReplacedDuringDownload) {
    write("root/big.bin", std::string(32 * 1024 * 1024, 'x'));
    const auto port = start();
    Client downloading(port);
    downloading.sendRaw("GET /big.bin HTTP/1.1\r\nHost: t\r\n\r\n");
    char first = 0;  // Once a byte arrives the server has the file open.
    test::asio::read(downloading.socket(), test::asio::buffer(&first, 1));

    write("root/new.bin", "new version");
    std::error_code error;
    fs::rename(root_ / "big.bin", root_ / "old.bin", error);
    ASSERT_FALSE(error) << error.message();
    fs::rename(root_ / "new.bin", root_ / "big.bin", error);
    ASSERT_FALSE(error) << error.message();
    EXPECT_EQ(Client(port).get("/big.bin").body(), "new version");
    // The download in progress still receives the complete old version.
    const auto rest = downloading.readAtLeast(32 * 1024 * 1024);
    EXPECT_EQ(rest.find_first_not_of('x', rest.find("\r\n\r\n") + 4), std::string::npos);

    write("root/old.bin", "overwritten in place");
}

TEST_F(OriginTest, WriteTimeoutMeasuresProgressNotTotalDuration) {
    serverConfig_.writeTimeout = 400ms;
    constexpr std::size_t size = 32 * 1024 * 1024;
    write("root/big.bin", std::string(size, 'x'));
    const auto port = start();

    // Slow but steady: takes longer than the timeout, yet must complete.
    Client slow(port);
    slow.sendRaw("GET /big.bin HTTP/1.1\r\nHost: t\r\nConnection: close\r\n\r\n");
    const auto started = std::chrono::steady_clock::now();
    std::vector<char> chunk(1024 * 1024);
    std::size_t received = 0;
    boost::system::error_code error;
    while (!error) {
        received += test::asio::read(slow.socket(), test::asio::buffer(chunk), error);
        std::this_thread::sleep_for(30ms);
    }
    EXPECT_GT(received, size);
    EXPECT_GT(std::chrono::steady_clock::now() - started, 800ms);

    // A client that stops reading altogether must be disconnected.
    Client stalled(port);
    stalled.sendRaw("GET /big.bin HTTP/1.1\r\nHost: t\r\n\r\n");
    const auto deadline = std::chrono::steady_clock::now() + 5s;
    std::this_thread::sleep_for(100ms);
    while (server_->activeConnections() > 0 && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(10ms);
    }
    EXPECT_EQ(server_->activeConnections(), 0U);
}

}  // namespace
}  // namespace cdn::origin
