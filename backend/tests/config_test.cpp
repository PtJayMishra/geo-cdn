#include "common/config.hpp"

#include <chrono>
#include <string>
#include <tuple>
#include <vector>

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

TEST(ConfigTest, ValidatesRouterSettings) {
    const auto errorOf = [](const json& section) -> std::string {
        try {
            static_cast<void>(parseRouterSettings(section));
        } catch (const ConfigError& error) {
            return error.what();
        }
        return "";
    };
    json section;
    section["edges"] = {{{"name", "a"}, {"host", "h"}, {"port", 1}, {"weight", 3},
                         {"state", "maintenance"}}};
    section["strategy"] = "weighted";
    section["health_check"] = {{"enabled", false}};
    section["delivery"] = {{"domains", {"Site.Example"}},
                           {"allowed_methods", {"GET"}},
                           {"response_headers", {{{"name", "X-A"}, {"value", "b c"}}}},
                           {"redirect_to_https", true}};
    const auto config = parseRouterSettings(section);
    EXPECT_EQ(config.strategy, BalancingStrategy::Weighted);
    EXPECT_EQ(config.edges[0].weight, 3U);
    EXPECT_EQ(config.edges[0].state, EdgeState::Maintenance);
    EXPECT_FALSE(config.healthCheck.enabled);
    EXPECT_EQ(config.delivery.domains, std::vector<std::string>{"site.example"});
    EXPECT_EQ(config.delivery.responseHeaders[0].second, "b c");
    EXPECT_TRUE(config.delivery.redirectToHttps);

    const auto with = [&](const char* pointer, const json& value) {
        auto changed = section;
        changed[json::json_pointer(pointer)] = value;
        return errorOf(changed);
    };
    EXPECT_NE(with("/proxy", json::object()).find("router.proxy"), std::string::npos);
    EXPECT_NE(with("/edges/0/weight", 0).find("weight"), std::string::npos);
    EXPECT_NE(with("/edges/0/state", "off").find("state"), std::string::npos);
    EXPECT_NE(with("/delivery/domains", {"a b"}).find("domains"), std::string::npos);
    EXPECT_NE(with("/delivery/domains", "a").find("list of strings"), std::string::npos);
    EXPECT_NE(with("/delivery/allowed_methods", {"GET /"}).find("method"), std::string::npos);
    EXPECT_NE(with("/delivery/redirect_to_https", 1).find("true or false"), std::string::npos);
    for (const auto* name : {"Content-Length", "transfer-encoding", "Via", "A B", "X\r\nY", ""}) {
        EXPECT_NE(with("/delivery/response_headers/0/name", name), "") << name;
    }
    EXPECT_NE(with("/delivery/response_headers/0/value", "a\r\nSet-Cookie: x"), "");
}

TEST(ConfigTest, ValidatesEdgeSettings) {
    auto document = minimal();
    document["upstream"] = {{"host", "o"}, {"port", 9000}, {"read_timeout_ms", 777}};
    document["cache"] = {{"memory_bytes", 5}, {"directory", "d"}};
    const auto defaults = edgeSettingsFrom(parseNodeConfig(document));
    EXPECT_EQ(parseEdgeSettings(json::object(), defaults).origins[0].upstream.host, "o");

    json section;
    section["origins"] = {{{"name", "a"}, {"host", "h"}, {"port", 1}},
                          {{"name", "b"}, {"host", "::1"}, {"port", 2}, {"read_timeout_ms", 9}}};
    section["cache"] = {{"disk_bytes", 6},
                        {"default_ttl_seconds", 60},
                        {"rules", {{{"path_prefix", "/a"}, {"edge_ttl_seconds", 0},
                                    {"browser_ttl_seconds", nullptr}, {"bypass", true}}}}};
    section["compression"] = {{"brotli", false}, {"min_bytes", 100}};
    const auto settings = parseEdgeSettings(section, defaults);
    ASSERT_EQ(settings.origins.size(), 2U);
    EXPECT_EQ(settings.origins[0].upstream.readTimeout, std::chrono::milliseconds{777});
    EXPECT_EQ(settings.origins[1].upstream.readTimeout, std::chrono::milliseconds{9});
    EXPECT_EQ(settings.cache.memoryBytes, 5U);
    EXPECT_EQ(settings.cache.diskBytes, 6U);
    EXPECT_EQ(settings.defaultTtl, std::chrono::seconds{60});
    EXPECT_EQ(settings.rules.at(0).edgeTtl, std::chrono::seconds{0});
    EXPECT_FALSE(settings.rules.at(0).browserTtl);
    EXPECT_TRUE(settings.rules.at(0).bypass);
    EXPECT_FALSE(settings.compression.brotli);
    EXPECT_TRUE(settings.compression.gzip);

    const auto errorWith = [&](const char* pointer, const json& value) -> std::string {
        auto changed = section;
        changed[json::json_pointer(pointer)] = value;
        try {
            static_cast<void>(parseEdgeSettings(changed, defaults));
        } catch (const ConfigError& error) {
            return error.what();
        }
        return "";
    };
    for (const auto& [pointer, value, expected] :
         std::vector<std::tuple<const char*, json, std::string>>{
             {"/origins", json::array(), "edge.origins"},
             {"/origins/1/name", "a", "twice"},
             {"/origins/0/host", "a b", "edge.origins[0]"},
             {"/origins/0/port", 0, "port"},
             {"/cache/directory", "x", "edge.cache.directory"},
             {"/cache/default_ttl_seconds", -1, "default_ttl_seconds"},
             {"/cache/rules/0/path_prefix", "a", "path_prefix"},
             {"/cache/rules/0/edge_ttl_seconds", 31536001, "edge_ttl_seconds"},
             {"/compression/min_bytes", 0, "min_bytes"},
             {"/proxy", 1, "edge.proxy"}}) {
        EXPECT_NE(errorWith(pointer, value).find(expected), std::string::npos)
            << pointer << ": " << errorWith(pointer, value);
    }
}

}  // namespace
}  // namespace cdn::common
