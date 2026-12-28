#pragma once

#include <atomic>
#include <cstdlib>
#include <memory>
#include <random>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>
#include <spdlog/sinks/null_sink.h>

#include "api/live_hub.hpp"
#include "api/routes.hpp"
#include "control/node_client.hpp"
#include "database/migrations.hpp"
#include "network/http_server.hpp"
#include "network/io_thread_pool.hpp"
#include "test_client.hpp"

namespace cdn::api {

using nlohmann::json;
using test::http::field;
using test::http::status;
using test::http::verb;

inline const std::string kAdmin = "admin@example.com";
inline const std::string kPassword = "correct horse battery";

/// A browser: remembers the session cookie and sends the header of the dashboard.
class Browser {
public:
    explicit Browser(std::uint16_t port, std::string address = "203.0.113.1")
        : port_(port), address_(std::move(address)) {}

    struct Result {
        status code;
        json body;
        test::Response raw;
    };

    Result send(verb method, const std::string& path, const json& body = nullptr) {
        test::asio::io_context io;
        test::asio::ip::tcp::socket socket(io);
        socket.connect({test::asio::ip::address_v4::loopback(), port_});
        network::Request request{method, path, 11};
        request.set(field::host, "dashboard");
        request.set("X-Forwarded-For", "6.6.6.6, " + address_);
        if (withHeader) {
            request.set("X-CDN-Request", "1");
        }
        if (!key.empty()) {
            request.set(field::authorization, "Bearer " + key);
        } else if (!cookie.empty()) {
            request.set(field::cookie, "other=1; cdn_session=" + cookie);
        }
        if (!body.is_null()) {
            request.body() = body.is_string() ? body.get<std::string>() : body.dump();
        }
        request.prepare_payload();
        test::http::write(socket, request);
        boost::beast::flat_buffer buffer;
        test::Response response;
        test::http::read(socket, buffer, response);
        const std::string set{std::string_view{response[field::set_cookie]}};
        if (!set.empty()) {
            EXPECT_TRUE(set.find("; Path=/api; HttpOnly; Secure; SameSite=Strict") !=
                        std::string::npos)
                << set;
            cookie = set.substr(12, set.find(';') - 12);
        }
        return {response.result(), json::parse(response.body(), nullptr, false), response};
    }
    Result get(const std::string& path) { return send(verb::get, path); }

    Result login(const std::string& email = kAdmin, const std::string& password = kPassword) {
        return send(verb::post, "/api/auth/login", {{"email", email}, {"password", password}});
    }

    std::string cookie;
    std::string key;
    bool withHeader = true;

private:
    std::uint16_t port_;
    std::string address_;
};

class ApiTest : public ::testing::Test {
protected:
    void SetUp() override {
        const char* const url = std::getenv("TEST_DATABASE_URL");
        const char* const redisHost = std::getenv("TEST_REDIS_HOST");
        if (!url || !redisHost) {
            GTEST_SKIP() << "needs PostgreSQL and Redis; run scripts/api-test.ps1";
        }
        // A database of its own for every test.
        serverUrl_ = url;
        name_ = "test_" + std::to_string(std::random_device{}());
        pqxx::connection server(serverUrl_);
        pqxx::nontransaction(server).exec("CREATE DATABASE " + name_);
        database_ = std::make_unique<database::Pool>(serverUrl_ + "/" + name_);
        EXPECT_FALSE(database::migrate(*database_, CDN_MIGRATIONS_DIR).empty());
        redis_ = std::make_unique<database::Redis>(database::Redis::Address{redisHost, 6379, ""});
        // Tests share Redis; each uses addresses and accounts of its own.
        // The letter avoids leading zeros, which the server would leave out.
        address_ = "2001:db8::a" + name_.substr(name_.size() - 3);
        accounts_ = std::make_unique<security::Accounts>(*database_, *redis_);
        createFirstUser(*database_, admin(), kPassword);
        logger_ = std::make_shared<spdlog::logger>("test",
                                                   std::make_shared<spdlog::sinks::null_sink_mt>());
        start({"https://cdn.example", true});
    }

    void start(const Settings& settings) {
        stop();
        workers_ = std::make_unique<boost::asio::thread_pool>(8);
        pool_ = std::make_unique<network::IoThreadPool>(2, logger_);
        router_ = std::make_unique<Router>(*accounts_, *workers_, logger_, Router::Options{true});
        nodes_ = std::make_unique<control::NodeClient>(pool_->context(), "secret-token");
        const Services services{*database_, *redis_, *accounts_, settings, nodes_.get(),
                                [this] { ++changes_; }, fixedNodes_};
        addAccountRoutes(*router_, services);
        addAdministrationRoutes(*router_, services);
        addInfrastructureRoutes(*router_, services);
        addCacheRoutes(*router_, services);
        addAnalyticsRoutes(*router_, services);
        addLogRoutes(*router_, services);
        addSystemRoutes(*router_, services);
        common::ServerConfig config;
        config.port = 0;
        server_ = network::HttpServer::create(
            pool_->context(), config,
            [this](const network::Request& request, const network::RequestContext& context) {
                return router_->handle(request, context);
            },
            logger_);
        live_ = std::make_unique<LiveHub>(*router_, services, logger_);
        server_->setUpgrade([this](const network::Request& request,
                                   const network::RequestContext& context,
                                   boost::beast::tcp_stream& stream) {
            return live_->serve(request, context, stream);
        });
        server_->start();
    }

    void stop() {
        if (pool_) {
            workers_->join();
            pool_->stop();
            pool_->join();
            server_.reset();
            live_.reset();
            router_.reset();
            nodes_.reset();
            pool_.reset();
        }
    }

    void TearDown() override {
        stop();
        database_.reset();
        if (!name_.empty()) {
            pqxx::connection server(serverUrl_);
            pqxx::nontransaction(server).exec("DROP DATABASE IF EXISTS " + name_ + " WITH (FORCE)");
        }
    }

    [[nodiscard]] std::string admin() const { return name_ + "@example.com"; }
    [[nodiscard]] Browser browser() const { return Browser(server_->port(), address_); }
    [[nodiscard]] Browser loggedIn() const {
        auto result = browser();
        EXPECT_EQ(result.login(admin()).code, status::ok);
        return result;
    }
    /// Creates a user with a password and logs in.
    Browser userWithRole(Browser& administrator, const std::string& role) {
        const auto email = role + "-" + admin();
        const auto created = administrator.send(
            verb::post, "/api/users",
            {{"email", email}, {"display_name", role}, {"role", role}, {"enabled", true}});
        EXPECT_EQ(created.code, status::created) << created.body;
        const auto url = created.body["data"]["url"].get<std::string>();
        auto user = browser();
        EXPECT_EQ(user.send(verb::post, "/api/auth/password/reset",
                            {{"token", url.substr(url.find('#') + 1)}, {"new", kPassword}})
                      .code,
                  status::no_content);
        EXPECT_EQ(user.login(email).code, status::ok);
        return user;
    }
    int sqlNumber(const std::string& sql) {
        return database_->transact(
            [&](pqxx::work& tx) { return tx.exec(sql).one_row()[0].as<int>(); });
    }

    std::string serverUrl_;
    std::string name_;
    std::string address_;
    common::LoggerPtr logger_;
    std::unique_ptr<database::Pool> database_;
    std::unique_ptr<database::Redis> redis_;
    std::unique_ptr<security::Accounts> accounts_;
    std::unique_ptr<boost::asio::thread_pool> workers_;
    std::unique_ptr<network::IoThreadPool> pool_;
    std::unique_ptr<Router> router_;
    std::unique_ptr<control::NodeClient> nodes_;
    std::unique_ptr<LiveHub> live_;
    std::vector<control::FixedNode> fixedNodes_;
    std::atomic<int> changes_{0};  ///< How often nodes would have been told at once.
    std::shared_ptr<network::HttpServer> server_;
};

}  // namespace cdn::api
