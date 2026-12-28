#include "network/tls.hpp"

#include <chrono>
#include <filesystem>
#include <memory>
#include <random>
#include <string>

#include <boost/asio/ssl/stream.hpp>
#include <gtest/gtest.h>
#include <spdlog/sinks/null_sink.h>

#include "network/http_server.hpp"
#include "network/io_thread_pool.hpp"
#include "test_certificate.hpp"
#include "test_client.hpp"

namespace cdn::network {
namespace {

namespace asio = boost::asio;
namespace fs = std::filesystem;
namespace ssl = asio::ssl;
using namespace std::chrono_literals;
using test::makeCertificate;

class TlsTest : public ::testing::Test {
protected:
    using Stream = ssl::stream<asio::ip::tcp::socket>;

    void SetUp() override {
        logger_ = std::make_shared<spdlog::logger>(
            "test", std::make_shared<spdlog::sinks::null_sink_mt>());
        config_.port = 0;
        pool_ = std::make_unique<IoThreadPool>(2, logger_);
    }

    void TearDown() override {
        pool_->stop();
        pool_->join();
        std::error_code ignored;
        fs::remove_all(directory_, ignored);
    }

    std::uint16_t start() {
        const auto body = std::make_shared<const std::string>(3 * 1024 * 1024 + 1, 'x');
        server_ = HttpServer::create(
            pool_->context(), config_,
            [body](const Request& request, const RequestContext&) -> asio::awaitable<Reply> {
                co_return makeResponse(request, http::status::ok, "text/plain", *body);
            },
            logger_, {}, makeTlsContext(makeCertificate(directory_, "a")));
        server_->start();
        return server_->port();
    }

    std::unique_ptr<Stream> connect(std::uint16_t port) {
        auto stream = std::make_unique<Stream>(io_, clientContext_);
        stream->next_layer().connect({asio::ip::address_v4::loopback(), port});
        return stream;
    }

    static http::response<http::string_body> get(Stream& stream, bool keepAlive) {
        Request request{http::verb::get, "/", 11};
        request.set(http::field::host, "t");
        request.keep_alive(keepAlive);
        http::write(stream, request);
        boost::beast::flat_buffer buffer;
        http::response_parser<http::string_body> parser;
        parser.body_limit(boost::none);
        http::read(stream, buffer, parser);
        return parser.release();
    }

    asio::io_context io_;
    ssl::context clientContext_{ssl::context::tls_client};
    fs::path directory_ =
        fs::temp_directory_path() / ("cdn-tls-" + std::to_string(std::random_device{}()));
    common::ServerConfig config_;
    common::LoggerPtr logger_;
    std::unique_ptr<IoThreadPool> pool_;
    std::shared_ptr<HttpServer> server_;
};

TEST_F(TlsTest, ServesRequestsAndClosesProperly) {
    const auto stream = connect(start());
    stream->handshake(ssl::stream_base::client);
    EXPECT_EQ(get(*stream, true).body().size(), 3U * 1024 * 1024 + 1);
    EXPECT_EQ(get(*stream, false).body().size(), 3U * 1024 * 1024 + 1);
    char c = 0;
    boost::system::error_code error;
    stream->read_some(asio::buffer(&c, 1), error);
    EXPECT_EQ(error, asio::error::eof);  // Not stream_truncated.
}

TEST_F(TlsTest, RefusesOldVersionsAndPlainText) {
    const auto port = start();
    const auto old = connect(port);
    SSL_set_max_proto_version(old->native_handle(), TLS1_1_VERSION);
    boost::system::error_code error;
    old->handshake(ssl::stream_base::client, error);
    EXPECT_TRUE(error);

    test::Client plain(port);
    plain.sendRaw("GET / HTTP/1.1\r\nHost: t\r\n\r\n");
    EXPECT_THROW(plain.receive(), boost::system::system_error);
}

TEST_F(TlsTest, SilentClientIsDropped) {
    config_.requestTimeout = 100ms;
    test::Client client(start());
    const auto started = std::chrono::steady_clock::now();
    EXPECT_TRUE(client.waitForClose());
    EXPECT_LT(std::chrono::steady_clock::now() - started, 5s);
}

TEST_F(TlsTest, ReportsUnusableFiles) {
    auto a = makeCertificate(directory_, "a");
    const auto b = makeCertificate(directory_, "b");
    EXPECT_NO_THROW(static_cast<void>(makeTlsContext(a)));
    a.privateKey = b.privateKey;
    EXPECT_THROW(static_cast<void>(makeTlsContext(a)), common::ConfigError);
    a.certificate = "missing.crt";
    EXPECT_THROW(static_cast<void>(makeTlsContext(a)), common::ConfigError);
}

}  // namespace
}  // namespace cdn::network
