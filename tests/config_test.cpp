#include "common/config.hpp"

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

namespace cdn::common {
namespace {

using nlohmann::json;

json minimal() { return {{"role", "edge"}, {"name", "edge-1"}}; }

std::string errorFor(const json& document) {
    try {
        static_cast<void>(parseNodeConfig(document));
    } catch (const ConfigError& error) {
        return error.what();
    }
    return "";
}

TEST(ConfigTest, AppliesDefaultsAndOverrides) {
    auto document = minimal();
    document["server"] = {{"port", 8081}, {"idle_timeout_ms", 1500}};
    const auto config = parseNodeConfig(document);
    EXPECT_EQ(config.role, Role::Edge);
    EXPECT_EQ(config.name, "edge-1");
    EXPECT_EQ(config.server.port, 8081);
    EXPECT_EQ(config.server.idleTimeout, std::chrono::milliseconds{1500});
    EXPECT_EQ(config.server.address, "127.0.0.1");
}

TEST(ConfigTest, RejectsUnknownKeyByFullPath) {
    auto document = minimal();
    document["server"] = {{"prot", 80}};
    EXPECT_NE(errorFor(document).find("server.prot"), std::string::npos);
}

TEST(ConfigTest, RejectsOutOfRangeAndMistypedNumbers) {
    for (const json& port : {json(0), json(65536), json(-1), json(80.5), json("80"),
                             json(18446744073709551615ULL)}) {
        auto document = minimal();
        document["server"] = {{"port", port}};
        EXPECT_NE(errorFor(document).find("server.port"), std::string::npos) << port;
    }
}

TEST(ConfigTest, RejectsMissingOrInvalidIdentity) {
    EXPECT_NE(errorFor({{"role", "edge"}}), "");
    EXPECT_NE(errorFor({{"role", "proxy"}, {"name", "x"}}), "");
    EXPECT_NE(errorFor(json::array()), "");
}

TEST(ConfigTest, RejectsUnknownLogLevel) {
    auto document = minimal();
    document["logging"] = {{"level", "loud"}};
    EXPECT_NE(errorFor(document).find("logging.level"), std::string::npos);
}

TEST(ConfigTest, ValidatesOriginSection) {
    auto document = minimal();
    document["origin"] = {{"root", "site"}};
    EXPECT_NE(errorFor(document), "");  // An edge has no origin section.
    document["role"] = "origin";
    EXPECT_EQ(parseNodeConfig(document).origin.root, "site");
    document["origin"]["cache_control"] = "public\r\nX: y";
    EXPECT_NE(errorFor(document).find("origin.cache_control"), std::string::npos);
}

TEST(ConfigTest, ValidatesUpstreamSection) {
    auto document = minimal();
    document["upstream"] = {{"host", "origin.internal"}, {"port", 9001}};
    EXPECT_EQ(parseNodeConfig(document).upstream.host, "origin.internal");
    EXPECT_EQ(parseNodeConfig(document).upstream.port, 9001);
    document["upstream"]["host"] = "";
    EXPECT_NE(errorFor(document).find("upstream.host"), std::string::npos);
    document["upstream"] = json::object();
    document["role"] = "origin";
    EXPECT_NE(errorFor(document), "");  // Only an edge has an upstream.
}

TEST(ConfigTest, ValidatesCacheSection) {
    auto document = minimal();
    document["cache"] = {{"memory_bytes", 1000}, {"directory", "d"}, {"stale_if_error_ms", 5000}};
    const auto config = parseNodeConfig(document);
    EXPECT_EQ(config.cache.memoryBytes, 1000U);
    EXPECT_EQ(config.cache.directory, "d");
    EXPECT_EQ(config.cache.staleIfError, std::chrono::milliseconds{5000});
    document["cache"]["disk_bytes"] = -1;
    EXPECT_NE(errorFor(document).find("cache.disk_bytes"), std::string::npos);
    document["cache"] = json::object();
    document["role"] = "router";
    EXPECT_NE(errorFor(document), "");  // Only an edge has a cache.
}

TEST(ConfigTest, ValidatesRouterSection) {
    json document{{"role", "router"}, {"name", "router"}};
    EXPECT_NE(errorFor(document), "");  // A router needs edges.
    const json edge{{"name", "a"}, {"host", "::1"}, {"port", 1}};
    document["router"] = {{"strategy", "least_connections"}, {"edges", {edge}}};
    const auto config = parseNodeConfig(document);
    EXPECT_EQ(config.router.strategy, BalancingStrategy::LeastConnections);
    ASSERT_EQ(config.router.edges.size(), 1U);
    EXPECT_EQ(config.router.edges[0].host, "::1");

    document["router"]["edges"] = {edge, edge};
    EXPECT_NE(errorFor(document).find("twice"), std::string::npos);
    document["router"]["edges"] = json::array();
    EXPECT_NE(errorFor(document).find("router.edges"), std::string::npos);
    document["router"]["edges"] = {{{"name", "a"}, {"host", "h"}}};
    EXPECT_NE(errorFor(document).find("router.edges[0].port"), std::string::npos);
    document["router"]["edges"] = {{{"name", "a"}, {"host", "h/\r\n"}, {"port", 1}}};
    EXPECT_NE(errorFor(document).find("router.edges[0]"), std::string::npos);
    document["router"] = {{"strategy", "random"}, {"edges", {edge}}};
    EXPECT_NE(errorFor(document).find("router.strategy"), std::string::npos);
}

TEST(ConfigTest, ValidatesTlsAndRateLimit) {
    auto document = minimal();
    document["server"] = {{"tls", {{"certificate", "c"}, {"private_key", "k"}}}};
    ASSERT_TRUE(parseNodeConfig(document).server.tls);
    EXPECT_EQ(parseNodeConfig(document).server.tls->port, 8443);
    document["server"]["port"] = 8443;
    EXPECT_NE(errorFor(document).find("server.tls.port"), std::string::npos);
    document["server"] = {{"tls", {{"certificate", "c"}}}};
    EXPECT_NE(errorFor(document).find("server.tls.private_key"), std::string::npos);

    json router{{"role", "router"}, {"name", "router"}};
    router["router"]["edges"] = {{{"name", "a"}, {"host", "h"}, {"port", 1}}};
    EXPECT_EQ(parseNodeConfig(router).router.rateLimit.requestsPerSecond, 0);
    router["router"]["rate_limit"] = {{"requests_per_second", 5}};
    EXPECT_EQ(parseNodeConfig(router).router.rateLimit.requestsPerSecond, 5);
    EXPECT_EQ(parseNodeConfig(router).router.rateLimit.burst, 5U);
}

TEST(ConfigTest, RejectsNameUnsafeInHeaders) {
    auto document = minimal();
    document["name"] = "edge\r\nX: y";
    EXPECT_NE(errorFor(document).find("'name'"), std::string::npos);
}

TEST(ConfigTest, ReportsMissingFile) {
    EXPECT_THROW(static_cast<void>(loadNodeConfig("does-not-exist.json")), ConfigError);
}

TEST(ConfigTest, ShippedConfigurationsAreValid) {
    const std::filesystem::path local = CDN_CONFIG_DIR;
    for (const auto& directory : {local, local.parent_path() / "docker" / "config"}) {
        SCOPED_TRACE(directory.string());
        EXPECT_EQ(loadNodeConfig(directory / "origin.json").role, Role::Origin);
        EXPECT_EQ(loadNodeConfig(directory / "edge1.json").role, Role::Edge);
        EXPECT_EQ(loadNodeConfig(directory / "edge2.json").role, Role::Edge);
        EXPECT_EQ(loadNodeConfig(directory / "router.json").role, Role::Router);
    }
}

}  // namespace
}  // namespace cdn::common
