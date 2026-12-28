// Feeds damaged input to everything that parses data from outside. Most inputs
// are valid ones with a few random changes, because purely random bytes would be
// refused at the first check and never reach the code behind it.
//
// The inputs are the same in every run. Environment variables ask for others:
//   CDN_FUZZ_SEED=<number>    different inputs
//   CDN_FUZZ_ROUNDS=<number>  this many times as many

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <random>
#include <span>
#include <string>
#include <thread>
#include <vector>

#include <boost/asio/read_until.hpp>
#include <gtest/gtest.h>
#include <nlohmann/json.hpp>
#include <spdlog/sinks/null_sink.h>

#include "cache/cache_policy.hpp"
#include "cache/compression.hpp"
#include "cache/disk_cache.hpp"
#include "common/config.hpp"
#include "common/http_date.hpp"
#include "edge/edge_handler.hpp"
#include "network/conditional.hpp"
#include "network/endpoint_dispatcher.hpp"
#include "network/http_server.hpp"
#include "network/io_thread_pool.hpp"
#include "network/range.hpp"
#include "origin/static_file_handler.hpp"
#include "origin/url_path.hpp"
#include "test_client.hpp"

namespace cdn {
namespace {

namespace fs = std::filesystem;
namespace http = network::http;
using http::field;
using Samples = std::vector<std::string>;

unsigned fromEnvironment(const char* name, unsigned fallback) {
    const char* const value = std::getenv(name);
    return value ? static_cast<unsigned>(std::strtoul(value, nullptr, 10)) : fallback;
}

int rounds(int normal) { return normal * static_cast<int>(fromEnvironment("CDN_FUZZ_ROUNDS", 1)); }

/// Damages valid samples in ways that tend to confuse parsers.
class Mutator {
public:
    explicit Mutator(Samples samples)
        : samples_(std::move(samples)), random_(fromEnvironment("CDN_FUZZ_SEED", 1)) {}

    std::string next() {
        std::string text = pick(samples_);
        for (auto changes = below(4) + 1; changes > 0; --changes) {
            change(text);
        }
        return text;
    }

    std::size_t below(std::size_t limit) { return random_() % limit; }

private:
    const std::string& pick(const Samples& from) { return from[below(from.size())]; }

    void change(std::string& text) {
        static const Samples fragments{
            "\r\n",    "\n",     "\r",   " ",    "\t",  ",",   ";",       "=",    "\"",   ":",
            "-",       "/",      "//",   "..",   ".",   "%",   "%00",     "%2e",  "%2f",  "%5c",
            "%0d%0a",  "\\",     "*",    "0",    "-1",  "1",   "00",      "\x7f", "\xff", "\xc0\xae",
            "\xed\xa0\x80",      "4294967296",   "9223372036854775808",   "18446744073709551616",
            "99999999999999999999999999",        std::string(1, '\0'),    std::string(300, 'A'),
            std::string(5000, '9')};
        const auto at = below(text.size() + 1);
        const auto length = below(std::min<std::size_t>(text.size() - at, 12) + 1);
        switch (below(8)) {
            case 0:
                if (at < text.size()) {
                    text[at] = static_cast<char>(text[at] ^ (1 << below(8)));
                }
                break;
            case 1:
                if (at < text.size()) {
                    text[at] = static_cast<char>(below(256));
                }
                break;
            case 2: text.insert(at, pick(fragments)); break;
            case 3: text.replace(at, length, pick(fragments)); break;
            case 4: text.erase(at, length); break;
            case 5: text.insert(at, text.substr(at, length)); break;
            case 6: text.resize(at); break;
            default: {
                const auto& other = pick(samples_);
                text = text.substr(0, at) + other.substr(below(other.size() + 1));
                break;
            }
        }
    }

    Samples samples_;
    std::mt19937 random_;
};

/// `text` in a form that can be pasted into a new test.
std::string shown(std::string_view text) {
    return nlohmann::json(std::string(text)).dump(-1, ' ', true,
                                                  nlohmann::json::error_handler_t::replace);
}

network::Request requestWith(field name, std::string_view value) {
    network::Request request{http::verb::get, "/", 11};
    request.set(name, value);
    return request;
}

/// Real header values never contain these; Beast refuses them while parsing.
bool isPossibleHeader(std::string_view value) {
    return value.find_first_of(std::string_view("\r\n\0", 3)) == std::string_view::npos;
}

TEST(FuzzTest, UrlPathsNeverLeaveTheRoot) {
    Mutator mutator({"/", "/index.html", "/a/b%20c.txt", "/docs/../x", "/%2e%2e/a", "/.git/config",
                     "/a%c3%a9/", "/C:/x", "/a/./b", "/con.txt"});
    for (int i = 0; i < rounds(100'000); ++i) {
        const auto text = mutator.next();
        const auto result = origin::toRelativePath(text);
        if (const auto* path = std::get_if<fs::path>(&result)) {
            ASSERT_TRUE(path->is_relative() && !path->has_root_path()) << shown(text);
            for (const auto& part : *path) {
                const auto name = part.u8string();
                ASSERT_FALSE(name.empty() || name.starts_with(u8'.')) << shown(text);
                ASSERT_EQ(name.find_first_of(u8"/\\:"), std::u8string::npos) << shown(text);
            }
        }
    }
}

TEST(FuzzTest, RangesStayInsideTheBody) {
    Mutator mutator({"bytes=0-3", "bytes=4-", "bytes=-5", "bytes=0-1,3-4", "bytes=10-20"});
    const http::fields head;
    for (int i = 0; i < rounds(100'000); ++i) {
        const auto text = mutator.next();
        if (!isPossibleHeader(text)) {
            continue;
        }
        const std::uint64_t size = mutator.below(30);
        const auto range = network::evaluateRange(requestWith(field::range, text), head, size);
        if (range.kind == network::RangeDecision::Kind::Part) {
            ASSERT_LE(range.first, range.last) << shown(text) << size;
            ASSERT_LT(range.last, size) << shown(text) << size;
        }
    }
}

TEST(FuzzTest, CachePolicyHoldsForAnyHeaders) {
    Mutator mutator({"public, max-age=60", "max-age=\"60\", s-maxage=10", "no-cache", "private",
                     "ext=\"a, no-store\", max-age=5", "max-age=60, stale-while-revalidate=30"});
    const auto now = cache::currentTime();
    for (int i = 0; i < rounds(50'000); ++i) {
        const auto text = mutator.next();
        if (!isPossibleHeader(text)) {
            continue;
        }
        http::fields head;
        head.set(field::etag, "\"1\"");
        head.set(field::cache_control, text);
        head.set(field::age, mutator.next().substr(0, 20));
        head.set(field::vary, text);
        const auto policy = cache::evaluatePolicy(200, head, now);
        ASSERT_GE(policy.lifetime.count(), 0) << shown(text);
        ASSERT_GE(policy.age.count(), 0) << shown(text);
        static_cast<void>(cache::varyValues(head, requestWith(field::accept, text)));
        // Nothing in one header line can cancel what another one forbids.
        head.insert(field::cache_control, "no-store");
        ASSERT_FALSE(cache::evaluatePolicy(200, head, now).storable) << shown(text);
    }
}

TEST(FuzzTest, EncodingsAreOnlyUsedWhenAccepted) {
    Mutator mutator({"gzip, deflate, br", "gzip;q=0.5, br;q=1.0", "identity", "deflate", "x-gzip"});
    cache::CacheEntry entry;
    entry.gzip = entry.brotli = std::make_shared<const std::string>("x");
    for (int i = 0; i < rounds(100'000); ++i) {
        auto text = mutator.next();
        if (!isPossibleHeader(text)) {
            continue;
        }
        const auto encoding =
            cache::chooseEncoding(requestWith(field::accept_encoding, text), entry);
        std::ranges::transform(text, text.begin(),
                               [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        const bool any = text.find('*') != std::string::npos;
        if (encoding == cache::Encoding::Gzip) {
            ASSERT_TRUE(any || text.find("gzip") != std::string::npos) << shown(text);
        } else if (encoding == cache::Encoding::Brotli) {
            ASSERT_TRUE(any || text.find("br") != std::string::npos) << shown(text);
        }
    }
}

TEST(FuzzTest, SmallParsersAcceptOnlyWhatTheyUnderstand) {
    Mutator dates({"Sun, 06 Nov 1994 08:49:37 GMT", "Sat, 29 Feb 2020 23:59:60 GMT"});
    Mutator etags({"\"a\"", "W/\"a\", \"b\"", "*"});
    Mutator urls({"http://host/path?query#fragment", "https://h", "http://[::1]:80/a"});
    http::fields head;
    head.set(field::etag, "\"other\"");
    for (int i = 0; i < rounds(100'000); ++i) {
        const auto date = dates.next();
        if (const auto time = common::parseHttpDate(date)) {
            ASSERT_EQ(common::formatHttpDate(*time), date);
        }
        const auto etag = etags.next();
        if (isPossibleHeader(etag) && etag.find('*') == std::string::npos) {
            ASSERT_FALSE(network::isNotModified(requestWith(field::if_none_match, etag), head))
                << shown(etag);
        }
        const auto url = urls.next();
        if (const auto key = cache::cacheKeyForUrl(url)) {
            ASSERT_EQ(key->size(), 64U);
            ASSERT_TRUE(url.starts_with("http")) << shown(url);
        }
    }
}

TEST(FuzzTest, ConfigurationErrorsAreReported) {
    const fs::path directory = CDN_CONFIG_DIR;
    Samples samples;
    for (const auto* name : {"origin.json", "edge1.json", "router.json"}) {
        std::ifstream file(directory / name, std::ios::binary);
        samples.emplace_back(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
    }
    Mutator mutator(samples);
    int accepted = 0;
    for (int i = 0; i < rounds(5'000); ++i) {
        const auto text = mutator.next();
        try {
            static_cast<void>(common::parseNodeConfig(nlohmann::json::parse(text)));
            ++accepted;
        } catch (const common::ConfigError&) {
        } catch (const nlohmann::json::exception&) {
        }
    }
    EXPECT_GT(accepted, 0);
}

TEST(FuzzTest, DamagedCacheFilesAreDropped) {
    const auto directory =
        fs::temp_directory_path() / ("cdn-fuzz-" + std::to_string(std::random_device{}()));
    const std::string key(64, 'a');
    const auto path = directory / key;
    cache::DiskCache cache(directory, 1'000'000);
    cache::CacheEntry entry;
    entry.head.set(field::etag, "\"1\"");
    entry.head.set(field::content_type, "text/plain");
    entry.vary = {{"Accept", "x"}};
    entry.body = std::make_shared<const std::string>("some content");
    entry.gzip = std::make_shared<const std::string>("packed");
    cache.store(key, entry);
    std::string original;
    {
        std::ifstream file(path, std::ios::binary);
        original.assign(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
    }
    Mutator mutator({original.substr(32)});
    int readable = 0;
    for (int i = 0; i < rounds(200); ++i) {
        // A correct checksum lets the damage through to the code behind it.
        const auto content = mutator.next();
        cache.store(key, entry);  // Damaged files were removed.
        std::ofstream(path, std::ios::binary | std::ios::trunc) << cache::sha256(content) << content;
        readable += cache.load(key) ? 1 : 0;
    }
    EXPECT_GT(readable, 0);
    EXPECT_LT(readable, rounds(200));
    std::error_code ignored;
    fs::remove_all(directory, ignored);
}

class NetworkFuzzTest : public ::testing::Test {
protected:
    void SetUp() override {
        logger_ = std::make_shared<spdlog::logger>(
            "test", std::make_shared<spdlog::sinks::null_sink_mt>());
        pool_ = std::make_unique<network::IoThreadPool>(2, logger_);
        config_.port = 0;
        config_.maxHeaderBytes = 4096;
        config_.maxBodyBytes = 4096;
        fs::create_directories(directory_);
        std::ofstream(directory_ / "index.html") << "home";
    }

    void TearDown() override {
        pool_->stop();
        pool_->join();
        if (store_) {
            store_->close();
        }
        std::error_code ignored;
        fs::remove_all(directory_, ignored);
    }

    std::uint16_t serve(network::Handler handler) {
        server_ = network::HttpServer::create(pool_->context(), config_, std::move(handler),
                                              logger_);
        server_->start();
        return server_->port();
    }

    fs::path directory_ =
        fs::temp_directory_path() / ("cdn-fuzz-" + std::to_string(std::random_device{}()));
    common::ServerConfig config_;
    common::LoggerPtr logger_;
    std::unique_ptr<network::IoThreadPool> pool_;
    std::shared_ptr<network::HttpServer> server_;
    std::shared_ptr<cache::CacheStore> store_;
};

TEST_F(NetworkFuzzTest, ServerAnswersOrClosesWhateverArrives) {
    common::OriginConfig origin;
    origin.root = directory_.string();
    const auto port = serve(origin::makeStaticFileHandler(origin));
    // No HEAD: its responses announce a body that does not come, so reading them
    // would require knowing which request they belong to.
    Mutator mutator({
        "GET / HTTP/1.1\r\nHost: a\r\n\r\n",
        "GET /index.html?a=b HTTP/1.1\r\nHost: a\r\nRange: bytes=0-1\r\nIf-Range: \"x\"\r\n\r\n",
        "GET / HTTP/1.0\r\nConnection: keep-alive\r\n\r\nGET / HTTP/1.1\r\nHost: a\r\n\r\n",
        "POST / HTTP/1.1\r\nHost: a\r\nContent-Length: 5\r\nExpect: 100-continue\r\n\r\nhello",
        "POST /x HTTP/1.1\r\nHost: a\r\nTransfer-Encoding: chunked\r\n\r\n"
        "3;a=b\r\nabc\r\n0\r\nT: 1\r\n\r\nGET / HTTP/1.1\r\nHost: a\r\n\r\n",
        "GET / HTTP/1.1\r\nHost: a\r\nIf-None-Match: W/\"1\", \"2\"\r\n"
        "If-Modified-Since: Sun, 06 Nov 1994 08:49:37 GMT\r\n\r\n",
    });
    // More than the limits allow. Whatever the server still waits for, this
    // completes it or breaks it, so that the server closes the connection. That
    // matters because the side that closes first blocks its port for minutes, and
    // clients have only some thousand ports.
    const std::string filler(10'000, 'x');
    int answered = 0;
    for (int i = 0; i < rounds(3'000); ++i) {
        const auto text = mutator.next();
        test::Client client(port);
        boost::system::error_code error;
        if (i % 32 == 0) {  // Now and then the client gives up instead.
            test::asio::write(client.socket(), test::asio::buffer(text), error);
            client.socket().shutdown(test::asio::socket_base::shutdown_send, error);
        } else {
            test::asio::write(client.socket(), test::asio::buffer(text + filler), error);
        }
        std::string output;
        test::asio::read(client.socket(), test::asio::dynamic_buffer(output), error);

        // Everything that came back must be complete, valid responses.
        for (std::string_view rest = output; !rest.empty();) {
            http::response_parser<http::string_body> parser;
            parser.eager(true);
            boost::system::error_code parseError;
            const auto used =
                parser.put(test::asio::buffer(rest.data(), rest.size()), parseError);
            ASSERT_FALSE(parseError) << parseError.message() << shown(text) << shown(output);
            ASSERT_TRUE(parser.is_done()) << shown(text) << shown(output);
            ASSERT_NE(parser.get().result_int(), 500U) << shown(text);
            rest.remove_prefix(used);
            ++answered;
        }
    }
    EXPECT_GT(answered, rounds(3'000));
    EXPECT_EQ(test::Client(port).get("/").body(), "home");
}

TEST_F(NetworkFuzzTest, EdgeCopesWithABrokenOrigin) {
    // Answers every request with whatever `response` holds, then closes.
    test::asio::io_context io;
    test::asio::ip::tcp::acceptor acceptor(io, {test::asio::ip::address_v4::loopback(), 0});
    std::mutex mutex;
    std::string response;
    std::atomic<bool> stopping{false};
    std::jthread origin([&] {
        while (true) {
            auto socket = acceptor.accept();
            if (stopping) {
                return;
            }
            boost::system::error_code ignored;
            std::string request;
            test::asio::read_until(socket, test::asio::dynamic_buffer(request), "\r\n\r\n",
                                   ignored);
            const std::scoped_lock lock(mutex);
            test::asio::write(socket, test::asio::buffer(response), ignored);
        }
    });

    common::UpstreamConfig upstream;
    upstream.port = acceptor.local_endpoint().port();
    upstream.readTimeout = std::chrono::seconds{2};
    common::CacheConfig cacheConfig;
    cacheConfig.maxObjectBytes = 2000;  // So that some bodies turn out too large.
    store_ = std::make_shared<cache::CacheStore>(cacheConfig, logger_);
    const auto port = serve(edge::makeEdgeHandler(
        "edge",
        std::make_shared<edge::EdgeControl>(
            pool_->context(), common::EdgeSettings{{{"origin", upstream}}, cacheConfig, {}, {}, {}},
            logger_),
        store_, std::make_shared<edge::EdgeStats>(), logger_));

    Mutator mutator({
        "HTTP/1.1 200 OK\r\nContent-Length: 5\r\nCache-Control: max-age=60\r\n\r\nhello",
        "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\nCache-Control: max-age=60\r\n\r\n"
        "3\r\nabc\r\n2\r\nde\r\n0\r\n\r\n",
        "HTTP/1.1 200 OK\r\nCache-Control: max-age=60\r\nContent-Type: text/html\r\n\r\n" +
            std::string(1500, 'x'),
        "HTTP/1.1 103 Early Hints\r\n\r\nHTTP/1.1 304 Not Modified\r\nETag: \"1\"\r\n\r\n",
        "HTTP/1.1 206 Partial Content\r\nContent-Range: bytes 0-1/5\r\nContent-Length: 2\r\n\r\nhe",
        "HTTP/1.0 404 Not Found\r\nVary: a, b\r\nConnection: X-A, close\r\nX-A: 1\r\n\r\nno",
    });
    auto client = std::make_unique<test::Client>(port);
    int answered = 0;
    int hits = 0;
    for (int i = 0; i < rounds(1'000); ++i) {
        const auto text = mutator.next();
        {
            const std::scoped_lock lock(mutex);
            response = text;
        }
        const auto target = "/" + std::to_string(i);
        try {
            // Reading throws unless the edge sends a complete, valid response.
            const auto first = client->get(target);
            ASSERT_NE(first.result_int(), 500U) << shown(text);
            if (!first.keep_alive()) {
                client = std::make_unique<test::Client>(port);
            }
            const auto second = client->get(target);
            if (second["X-Cache"] == "HIT") {
                ASSERT_EQ(second.result_int(), first.result_int()) << shown(text);
                ASSERT_EQ(second.body(), first.body()) << shown(text);
                ++hits;
            }
            ++answered;
            if (second.keep_alive()) {
                continue;
            }
        } catch (const boost::system::system_error&) {
            // The body broke off after the edge had begun to pass it on.
        }
        client = std::make_unique<test::Client>(port);
    }
    EXPECT_GT(answered, rounds(1'000) / 2);
    EXPECT_GT(hits, rounds(1'000) / 20);

    stopping = true;
    test::Client wakeUp(upstream.port);
}

}  // namespace
}  // namespace cdn
