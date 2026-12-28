// Tests of the API server against a real PostgreSQL and Redis. They need
// TEST_DATABASE_URL (a server on which databases may be created) and TEST_REDIS_HOST;
// scripts/api-test.ps1 provides both. Without them the tests are skipped.

#include <atomic>
#include <cstdlib>
#include <memory>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>
#include <spdlog/sinks/null_sink.h>

#include "api/input.hpp"
#include "api_fixture.hpp"
#include "security/secrets.hpp"

namespace cdn::api {
namespace {

using namespace std::chrono_literals;

TEST(SecretsTest, HashesPasswords) {
    const auto hash = security::hashPassword(kPassword);
    EXPECT_TRUE(hash.starts_with("$argon2id$v=19$m=19456,t=2,p=1$")) << hash;
    EXPECT_NE(security::hashPassword(kPassword), hash);  // Another salt.
    EXPECT_TRUE(security::verifyPassword(kPassword, hash));
    EXPECT_FALSE(security::verifyPassword(kPassword + " ", hash));
    EXPECT_FALSE(security::verifyPassword("", hash));
    for (const std::string& damaged :
         {std::string{}, std::string{"$argon2id$"}, std::string{"$argon2id$v=19$m=19456,t=2,p=1$AAAA$"},
          std::string{"$argon2id$v=19$m=19456,t=2,p=1$AAAAAAAAAAAAAAAAAAAAAA$AAAA"},
          std::string{"$argon2id$v=19$m=4294967295,t=2,p=1$AAAA$AAAAAAAAAAAAAAAAAAAAAAAA"},
          hash.substr(0, hash.size() - 8)}) {
        EXPECT_FALSE(security::verifyPassword(kPassword, damaged)) << damaged;
    }
    // From the tests of the reference implementation.
    EXPECT_TRUE(security::verifyPassword(
        "password", "$argon2id$v=19$m=65536,t=2,p=1$c29tZXNhbHQ$"
                    "CTFhFdXPJO1aFaMaO6Mm5c8y7cJHAph8ArZWb2GRPPc"));
    EXPECT_EQ(security::randomToken().size(), 64U);
    EXPECT_NE(security::randomToken(), security::randomToken());
}

TEST(InputTest, CollectsAllProblems) {
    EXPECT_THROW(Input("[]", {}), ApiError);
    EXPECT_THROW(Input("{", {}), ApiError);
    Input input(R"({"a": " x ", "mail": "a@b@c", "role": "king", "flag": 1, "extra": 1,
                    "list": ["x", "z"], "zero": "a\u0000b"})",
                {"a", "mail", "role", "flag", "list", "zero", "missing"});
    EXPECT_EQ(input.text("a", 1, 5), "x");
    EXPECT_EQ(input.email("mail"), "");
    EXPECT_EQ(input.oneOf("role", {"admin", "viewer"}), "");
    EXPECT_FALSE(input.boolean("flag"));
    EXPECT_TRUE(input.subsetOf("list", {"x", "y"}).empty());
    EXPECT_EQ(input.secret("zero", 1, 9), "");
    EXPECT_EQ(input.text("missing", 1, 9), "");
    try {
        input.finish();
        FAIL();
    } catch (const ApiError& error) {
        EXPECT_EQ(error.status, status::unprocessable_entity);
        EXPECT_EQ(error.fields.size(), 7U);
        EXPECT_EQ(error.fields.at("role"), "must be one of: admin, viewer");
        EXPECT_EQ(error.fields.at("extra"), "is not known");
    }
}

TEST_F(ApiTest, LogsInAndOut) {
    auto user = browser();
    EXPECT_EQ(user.get("/api/auth/me").code, status::unauthorized);
    const auto welcome = user.login(admin());
    ASSERT_EQ(welcome.code, status::ok) << welcome.body;
    EXPECT_EQ(welcome.raw[field::cache_control], "no-store");
    const auto& me = welcome.body["data"];
    EXPECT_EQ(me["user"]["email"], admin());
    EXPECT_EQ(me["user"]["role"], "admin");
    EXPECT_EQ(me["permissions"].size(), 10U);
    EXPECT_EQ(me["preferences"]["theme"], "system");
    EXPECT_EQ(welcome.raw.body().find("argon2"), std::string::npos);
    EXPECT_EQ(user.get("/api/auth/me").body["data"]["user"]["id"], me["user"]["id"]);
    EXPECT_FALSE(user.get("/api/auth/me").body["data"]["user"]["last_login_at"].is_null());

    const auto old = user.cookie;
    EXPECT_EQ(user.send(verb::post, "/api/auth/refresh").code, status::ok);
    EXPECT_NE(user.cookie, old);
    auto thief = browser();
    thief.cookie = old;
    EXPECT_EQ(thief.get("/api/auth/me").code, status::unauthorized);
    thief.cookie = user.cookie;
    EXPECT_EQ(user.send(verb::post, "/api/auth/logout").code, status::no_content);
    EXPECT_EQ(user.cookie, "");
    EXPECT_EQ(thief.get("/api/auth/me").code, status::unauthorized);
}

TEST_F(ApiTest, RefusesWrongLoginsAndThenAllOfThem) {
    auto user = browser();
    const auto wrong = user.login(admin(), "wrong password");
    const auto unknown = user.login("nobody-" + admin(), "wrong password");
    EXPECT_EQ(wrong.code, status::unauthorized);
    EXPECT_EQ(wrong.body, unknown.body);  // Does not reveal which accounts exist.
    EXPECT_EQ(user.login(admin()).code, status::ok);  // Starts the count anew.

    // At the same time, so that all of them could see a low count.
    std::atomic<int> refused{0};
    {
        std::vector<std::jthread> guesses;
        for (int i = 0; i < 9; ++i) {
            guesses.emplace_back([&] {
                refused += browser().login(admin(), "guess").code == status::too_many_requests;
            });
        }
    }
    EXPECT_EQ(refused, 4);
    EXPECT_EQ(browser().login(admin()).code, status::too_many_requests);  // Even the right one.
    EXPECT_EQ(sqlNumber("SELECT count(*) FROM audit_logs WHERE action = 'auth.login' "
                        "AND NOT succeeded"), 7);
}

TEST_F(ApiTest, ProtectsAgainstRequestsFromOtherWebsites) {
    auto user = loggedIn();
    user.withHeader = false;
    EXPECT_EQ(user.get("/api/auth/me").code, status::ok);
    EXPECT_EQ(user.send(verb::post, "/api/auth/logout").code, status::forbidden);
    EXPECT_EQ(browser().get("/api/auth/options").code, status::ok);
    auto foreign = browser();
    foreign.withHeader = false;
    EXPECT_EQ(foreign.login(admin()).code, status::forbidden);
}

TEST_F(ApiTest, ChangingThePasswordEndsOtherSessions) {
    auto here = loggedIn();
    auto elsewhere = loggedIn();
    const auto change = [&](const std::string& current, const std::string& wanted) {
        return here.send(verb::put, "/api/auth/password", {{"current", current}, {"new", wanted}});
    };
    EXPECT_EQ(change("wrong", "another long one").body["error"]["fields"].count("current"), 1U);
    EXPECT_EQ(change(kPassword, "short").body["error"]["fields"].count("new"), 1U);
    EXPECT_EQ(change(kPassword, "another long one").code, status::no_content);
    EXPECT_EQ(here.get("/api/auth/me").code, status::ok);
    EXPECT_EQ(elsewhere.get("/api/auth/me").code, status::unauthorized);
    EXPECT_EQ(browser().login(admin()).code, status::unauthorized);
    EXPECT_EQ(browser().login(admin(), "another long one").code, status::ok);
}

TEST_F(ApiTest, ChangesTheProfile) {
    auto user = loggedIn();
    json profile{{"display_name", "Zoë"},
                 {"preferences", {{"theme", "dark"}, {"notify_node_failure", false},
                                  {"notify_origin_failure", true}, {"notify_error_rate", true}}}};
    const auto changed = user.send(verb::put, "/api/auth/me", profile);
    EXPECT_EQ(changed.code, status::ok) << changed.body;
    EXPECT_EQ(user.get("/api/auth/me").body["data"]["preferences"], profile["preferences"]);
    EXPECT_EQ(user.get("/api/auth/me").body["data"]["user"]["display_name"], "Zoë");
    profile["preferences"]["theme"] = "pink";
    EXPECT_EQ(user.send(verb::put, "/api/auth/me", profile).code, status::unprocessable_entity);
    profile["preferences"].erase("theme");
    EXPECT_EQ(user.send(verb::put, "/api/auth/me", profile).code, status::unprocessable_entity);
}

TEST_F(ApiTest, RegistersOnlyIfEnabled) {
    const json form{{"email", "new-" + admin()}, {"display_name", "New"}, {"password", kPassword}};
    auto user = browser();
    EXPECT_EQ(user.get("/api/auth/options").body["data"]["registration"], true);
    const auto created = user.send(verb::post, "/api/auth/register", form);
    EXPECT_EQ(created.code, status::created) << created.body;
    EXPECT_EQ(created.body["data"]["user"]["role"], "viewer");
    EXPECT_EQ(user.get("/api/auth/me").code, status::ok);
    EXPECT_EQ(user.get("/api/users").code, status::forbidden);
    EXPECT_EQ(browser().send(verb::post, "/api/auth/register", form).code, status::conflict);
    EXPECT_EQ(browser().send(verb::post, "/api/auth/password/forgot", {{"email", admin()}}).code,
              status::service_unavailable);

    start({"https://cdn.example", false});
    auto other = form;
    other["email"] = "other-" + admin();
    EXPECT_EQ(browser().send(verb::post, "/api/auth/register", other).code, status::forbidden);
}

TEST_F(ApiTest, ManagesUsers) {
    auto administrator = loggedIn();
    auto viewer = userWithRole(administrator, "viewer");
    EXPECT_EQ(viewer.get("/api/users").code, status::forbidden);
    EXPECT_EQ(viewer.get("/api/audit-logs").code, status::forbidden);

    const auto users = administrator.get("/api/users").body["data"];
    ASSERT_EQ(users.size(), 2U);
    json user;
    json self;
    for (const auto& each : users) {
        (each["role"] == "viewer" ? user : self) = each;
    }
    const auto path = "/api/users/" + user["id"].dump();
    const auto ownPath = "/api/users/" + self["id"].dump();
    json form{{"email", user["email"]}, {"display_name", "V"}, {"role", "admin"}, {"enabled", true}};
    EXPECT_EQ(administrator.send(verb::put, path, form).code, status::ok);
    EXPECT_EQ(viewer.get("/api/users").code, status::ok);  // The new right works at once.
    form["role"] = "viewer";
    form["enabled"] = false;
    EXPECT_EQ(administrator.send(verb::put, path, form).code, status::ok);
    EXPECT_EQ(viewer.get("/api/auth/me").code, status::unauthorized);
    EXPECT_EQ(viewer.login(user["email"].get<std::string>()).code, status::unauthorized);
    form["enabled"] = true;
    EXPECT_EQ(administrator.send(verb::put, path, form).code, status::ok);

    // The last administrator can neither leave nor lose the role.
    EXPECT_EQ(administrator.send(verb::delete_, ownPath).code, status::conflict);
    const json demoted{{"email", self["email"]}, {"display_name", "A"}, {"role", "viewer"},
                       {"enabled", true}};
    EXPECT_EQ(administrator.send(verb::put, ownPath, demoted).code, status::conflict);
    EXPECT_EQ(administrator.get("/api/users").code, status::ok);

    form["email"] = self["email"];
    EXPECT_EQ(administrator.send(verb::put, path, form).code, status::conflict);
    form["email"] = "nonsense";
    form["role"] = "king";
    const auto invalid = administrator.send(verb::put, path, form);
    EXPECT_EQ(invalid.body["error"]["code"], "validation_failed");
    EXPECT_EQ(invalid.body["error"]["fields"].size(), 2U);

    EXPECT_EQ(administrator.send(verb::delete_, path).code, status::no_content);
    EXPECT_EQ(administrator.send(verb::delete_, path).code, status::not_found);
    EXPECT_EQ(administrator.send(verb::delete_, "/api/users/x").code, status::not_found);
    EXPECT_EQ(administrator.get("/api/roles").body["data"].size(), 3U);
}

TEST_F(ApiTest, AdministratorsCannotRemoveEachOtherAtOnce) {
    auto a = loggedIn();
    auto b = userWithRole(a, "admin");
    const auto idOf = [](Browser& user) {
        return user.get("/api/auth/me").body["data"]["user"]["id"].dump();
    };
    const auto idA = idOf(a);
    const auto idB = idOf(b);
    {
        std::jthread first([&] { a.send(verb::delete_, "/api/users/" + idB); });
        std::jthread second([&] { b.send(verb::delete_, "/api/users/" + idA); });
    }
    EXPECT_EQ(sqlNumber("SELECT count(*) FROM users"), 1);
}

TEST_F(ApiTest, ResetLinksWorkOnce) {
    auto administrator = loggedIn();
    auto user = userWithRole(administrator, "operator");
    const auto id = user.get("/api/auth/me").body["data"]["user"]["id"].dump();
    const auto link =
        administrator.send(verb::post, "/api/users/" + id + "/reset-link").body["data"];
    const auto url = link["url"].get<std::string>();
    EXPECT_TRUE(url.starts_with("https://cdn.example/reset-password#")) << url;
    const auto use = [&](const std::string& token) {
        return browser()
            .send(verb::post, "/api/auth/password/reset", {{"token", token}, {"new", "a new password"}})
            .code;
    };
    const auto token = url.substr(url.find('#') + 1);
    EXPECT_EQ(use("wrong"), status::unprocessable_entity);
    EXPECT_EQ(use(token), status::no_content);
    EXPECT_EQ(use(token), status::unprocessable_entity);
    EXPECT_EQ(user.get("/api/auth/me").code, status::unauthorized);
    EXPECT_EQ(browser().login(link["user"]["email"], "a new password").code, status::ok);
    // Neither the link nor a password is in the audit log.
    EXPECT_EQ(sqlNumber("SELECT count(*) FROM audit_logs WHERE detail::text LIKE '%" + token +
                        "%' OR detail::text LIKE '%argon2%'"), 0);
}

TEST_F(ApiTest, ApiKeysHaveLimitedRights) {
    auto administrator = loggedIn();
    const auto create = [&](const json& permissions, const json& expires = nullptr) {
        return administrator.send(
            verb::post, "/api/api-keys",
            {{"name", "script"}, {"permissions", permissions}, {"expires_at", expires}});
    };
    const auto created = create({"audit.read"});
    ASSERT_EQ(created.code, status::created) << created.body;
    auto script = browser();
    script.withHeader = false;  // Programs need no protection against other websites.
    script.key = created.body["data"]["secret"];
    EXPECT_EQ(script.get("/api/audit-logs").code, status::ok);
    EXPECT_EQ(script.get("/api/users").code, status::forbidden);
    EXPECT_EQ(script.send(verb::post, "/api/api-keys", {{"name", "x"}}).code, status::forbidden);
    EXPECT_EQ(script.get("/api/auth/me").code, status::ok);

    const auto keys = administrator.get("/api/api-keys").body["data"];
    ASSERT_EQ(keys.size(), 1U);
    EXPECT_FALSE(keys[0]["last_used_at"].is_null());
    EXPECT_TRUE(script.key.starts_with(keys[0]["prefix"].get<std::string>()));
    EXPECT_EQ(keys.dump().find(script.key), std::string::npos);

    EXPECT_EQ(create({"nonsense"}).code, status::unprocessable_entity);
    EXPECT_EQ(create(json::array()).code, status::unprocessable_entity);
    EXPECT_EQ(create({"audit.read"}, "yesterdayish").code, status::unprocessable_entity);
    script.key = create({"audit.read"}, "2020-01-01T00:00:00Z").body["data"]["secret"];
    EXPECT_EQ(script.get("/api/audit-logs").code, status::unauthorized);

    // Nobody can give away or revoke what is not theirs.
    auto viewer = userWithRole(administrator, "viewer");
    EXPECT_EQ(viewer.send(verb::post, "/api/api-keys",
                          {{"name", "x"}, {"permissions", {"users.manage"}}})
                  .code,
              status::unprocessable_entity);
    const auto path = "/api/api-keys/" + keys[0]["id"].dump();
    EXPECT_EQ(viewer.send(verb::delete_, path).code, status::not_found);
    script.key = created.body["data"]["secret"];
    EXPECT_EQ(administrator.send(verb::delete_, path).code, status::no_content);
    EXPECT_EQ(script.get("/api/audit-logs").code, status::unauthorized);
}

TEST_F(ApiTest, AuditLogIsPagedAndSearched) {
    auto administrator = loggedIn();
    for (int i = 0; i < 5; ++i) {
        administrator.send(verb::post, "/api/api-keys",
                           {{"name", "key 100%"}, {"permissions", {"logs.read"}}});
    }
    std::string cursor;
    std::vector<std::int64_t> ids;
    int pages = 0;
    do {
        const auto page =
            administrator.get("/api/audit-logs?limit=2&search=api_key" + cursor).body;
        for (const auto& entry : page["data"]) {
            ids.push_back(entry["id"]);
            EXPECT_EQ(entry["action"], "api_key.create");
            EXPECT_EQ(entry["client"], address_);  // Not what the client claimed itself.
        }
        cursor = page["next_cursor"].is_null()
                     ? ""
                     : "&cursor=" + page["next_cursor"].get<std::string>();
        ++pages;
    } while (!cursor.empty() && pages < 10);
    EXPECT_EQ(pages, 3);
    EXPECT_EQ(ids.size(), 5U);
    EXPECT_TRUE(std::is_sorted(ids.rbegin(), ids.rend()));
    const auto count = [&](const std::string& query) {
        return administrator.get("/api/audit-logs?" + query).body["data"].size();
    };
    EXPECT_EQ(count("search=%25"), 0U);  // A percent sign, not "anything".
    EXPECT_EQ(count("to=2020-01-01T00:00:00Z"), 0U);
    EXPECT_EQ(administrator.get("/api/audit-logs?from=x").code, status::unprocessable_entity);
    EXPECT_EQ(administrator.get("/api/audit-logs?limit=0").code, status::unprocessable_entity);
}

TEST_F(ApiTest, SurvivesInjectionAndNonsense) {
    auto user = browser();
    for (const std::string text : {"' OR '1'='1", "x'; DROP TABLE users; --", "\\"}) {
        EXPECT_EQ(user.login(text + admin(), text).code, status::unauthorized) << text;
    }
    EXPECT_EQ(sqlNumber("SELECT count(*) FROM users"), 1);
    EXPECT_EQ(user.send(verb::post, "/api/auth/login", "not json").code, status::bad_request);
    EXPECT_EQ(user.get("/api/nothing").code, status::not_found);
    EXPECT_EQ(user.send(verb::delete_, "/api/auth/me").code, status::method_not_allowed);
    user.cookie = "' OR 1=1";
    EXPECT_EQ(user.get("/api/auth/me").code, status::unauthorized);
    EXPECT_EQ(user.get("/api/system/health").code, status::ok);
}

TEST_F(ApiTest, ReportsAnOutageAndRecovers) {
    auto user = loggedIn();
    // Ends all idle connections, as a restart of the database would.
    pqxx::connection server(serverUrl_);
    pqxx::nontransaction(server).exec("SELECT pg_terminate_backend(pid) FROM pg_stat_activity "
                                      "WHERE datname = '" + name_ + "'");
    EXPECT_EQ(user.get("/api/auth/me").code, status::ok);

    database::Pool gone("postgresql://nobody@127.0.0.1:1/none");
    EXPECT_THROW(gone.transact([](pqxx::work&) {}), ApiError);
    database::Redis noRedis({"127.0.0.1", 1, ""});
    EXPECT_THROW(noRedis.ping(), ApiError);
}

TEST_F(ApiTest, MigratesOnceAndNoticesChanges) {
    EXPECT_TRUE(database::migrate(*database_, CDN_MIGRATIONS_DIR).empty());
    createFirstUser(*database_, "second@example.com", kPassword);  // There is one already.
    EXPECT_EQ(sqlNumber("SELECT count(*) FROM users"), 1);
    database_->transact([](pqxx::work& tx) { tx.exec("UPDATE schema_migrations SET checksum = 'x'"); });
    EXPECT_THROW(database::migrate(*database_, CDN_MIGRATIONS_DIR), std::runtime_error);
}

}  // namespace
}  // namespace cdn::api
