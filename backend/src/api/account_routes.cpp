#include <utility>

#include "api/input.hpp"
#include "api/routes.hpp"
#include "security/secrets.hpp"

namespace cdn::api {
namespace {

using network::http::status;
using network::http::verb;
using nlohmann::json;

constexpr std::size_t kMinPassword = 12;
constexpr std::size_t kMaxPassword = 256;

/// Not readable for scripts, only over HTTPS, and not sent from other websites.
std::string sessionCookie(const std::string& token) {
    return std::string(kSessionCookie) + "=" + token +
           "; Path=/api; HttpOnly; Secure; SameSite=Strict";
}

std::string endedCookie() { return sessionCookie("") + "; Max-Age=0"; }

json withDefaults(const json& stored) {
    json preferences{{"theme", "system"},
                     {"notify_node_failure", true},
                     {"notify_origin_failure", true},
                     {"notify_error_rate", true}};
    preferences.update(stored);
    return preferences;
}

json describeMe(database::Pool& database, std::int64_t userId) {
    return database.transact([&](pqxx::work& tx) {
        const auto row =
            tx.exec(std::string("SELECT ") + kUserJson +
                        ", u.preferences, (SELECT coalesce(json_agg(permission ORDER BY permission),"
                        " '[]') FROM role_permissions WHERE role_id = u.role_id) "
                        "FROM users u JOIN roles r ON r.id = u.role_id WHERE u.id = $1",
                    pqxx::params{userId})
                .one_row();
        return json{{"user", json::parse(row[0].view())},
                    {"preferences", withDefaults(json::parse(row[1].view()))},
                    {"permissions", json::parse(row[2].view())}};
    });
}

class AccountRoutes {
public:
    explicit AccountRoutes(const Services& services)
        : services_(services), limiter_(services.redis) {}

    Answer login(Call& call) {
        Input input(call.request.body(), {"email", "password"});
        const auto email = input.text("email", 1, 254);
        const auto password = input.secret("password", 1, kMaxPassword);
        input.finish();
        limiter_.admit(email, call.client);

        struct Account {
            std::int64_t id = 0;
            std::string hash;
            bool enabled = false;
        };
        const auto account =
            services_.database.transact([&](pqxx::work& tx) -> std::optional<Account> {
                const auto rows = tx.exec(
                    "SELECT id, password_hash, enabled FROM users WHERE lower(email) = lower($1)",
                    pqxx::params{email});
                if (rows.empty()) {
                    return std::nullopt;
                }
                return Account{rows[0][0].as<std::int64_t>(), rows[0][1].as<std::string>(),
                               rows[0][2].as<bool>()};
            });
        bool correct = false;
        if (account) {
            correct = security::verifyPassword(password, account->hash) && account->enabled;
        } else {
            security::pretendToVerify(password);
        }
        services_.database.transact([&](pqxx::work& tx) {
            // Not what was typed: people enter their password in the wrong field.
            audit(tx, call, "auth.login", account ? "user " + std::to_string(account->id) : "",
                  correct);
        });
        if (!correct) {
            throw unauthenticated("wrong e-mail address or password");
        }
        limiter_.succeeded(email, call.client);
        return welcome(account->id, status::ok);
    }

    Answer registerUser(Call& call) {
        if (!services_.settings.registrationEnabled) {
            throw forbidden("registration is disabled");
        }
        Input input(call.request.body(), {"email", "display_name", "password"});
        const auto email = input.email("email");
        const auto name = input.text("display_name", 1, 100);
        const auto password = input.secret("password", kMinPassword, kMaxPassword);
        input.finish();
        // Hashing costs time and memory, so nobody may order it without limit.
        if (services_.redis.increment("register:" + call.client, std::chrono::hours{1}) > 10) {
            throw ApiError(status::too_many_requests, "rate_limited",
                           "too many registrations; try again in an hour");
        }
        const auto hash = security::hashPassword(password);
        std::int64_t id = 0;
        try {
            id = services_.database.transact([&](pqxx::work& tx) {
                const auto created =
                    tx.exec("INSERT INTO users (email, display_name, password_hash, role_id) "
                            "SELECT $1, $2, $3, id FROM roles WHERE name = 'viewer' RETURNING id",
                            pqxx::params{email, name, hash})
                        .one_row()[0]
                        .as<std::int64_t>();
                audit(tx, call, "auth.register", "user " + std::to_string(created));
                return created;
            });
        } catch (const pqxx::unique_violation&) {
            throw conflict("there is already an account with this address");
        }
        return welcome(id, status::created);
    }

    Answer logout(Call& call) {
        services_.accounts.endSession(call.user().sessionToken);
        return {status::no_content, nullptr, {}, endedCookie()};
    }

    Answer refresh(Call& call) {
        const auto token = services_.accounts.renewSession(call.user().sessionToken);
        return {status::ok, describeMe(services_.database, call.user().userId), {},
                sessionCookie(token)};
    }

    Answer me(Call& call) { return {status::ok, describeMe(services_.database, call.user().userId)}; }

    Answer changeMe(Call& call) {
        Input input(call.request.body(), {"display_name", "preferences"});
        const auto name = input.text("display_name", 1, 100);
        const json defaults = withDefaults(json::object());
        const auto& preferences = input.raw("preferences");
        bool valid = preferences.is_object() && preferences.size() == defaults.size();
        for (const auto& [key, value] : defaults.items()) {
            valid = valid && preferences.contains(key) && preferences[key].type() == value.type();
        }
        if (!valid || (preferences["theme"] != "system" && preferences["theme"] != "light" &&
                       preferences["theme"] != "dark")) {
            input.problem("preferences", "is not complete or not valid");
        }
        input.finish();
        services_.database.transact([&](pqxx::work& tx) {
            tx.exec("UPDATE users SET display_name = $2, preferences = $3::jsonb WHERE id = $1",
                    pqxx::params{call.user().userId, name, preferences.dump()});
        });
        return me(call);
    }

    Answer changePassword(Call& call) {
        Input input(call.request.body(), {"current", "new"});
        const auto current = input.secret("current", 1, kMaxPassword);
        const auto wanted = input.secret("new", kMinPassword, kMaxPassword);
        input.finish();
        const auto& user = call.user();
        // An unattended browser must not become a way to guess the password.
        limiter_.admit(user.email, call.client);
        const auto hash = services_.database.transact([&](pqxx::work& tx) {
            return tx.exec("SELECT password_hash FROM users WHERE id = $1",
                           pqxx::params{user.userId})
                .one_row()[0]
                .as<std::string>();
        });
        if (!security::verifyPassword(current, hash)) {
            throw invalid({{"current", "is not your current password"}});
        }
        limiter_.succeeded(user.email, call.client);
        storePassword(call, user.userId, wanted, "auth.password.change");
        // The epoch has changed, which ended this session too.
        const auto token = services_.accounts.startSession(user.userId);
        return {status::no_content, nullptr, {}, sessionCookie(token)};
    }

    Answer forgotPassword(Call& call) {
        Input input(call.request.body(), {"email"});
        static_cast<void>(input.email("email"));
        input.finish();
        throw unavailable("no mail server is set up; ask an administrator for a reset link");
    }

    Answer resetPassword(Call& call) {
        Input input(call.request.body(), {"token", "new"});
        const auto token = input.secret("token", 1, 200);
        const auto wanted = input.secret("new", kMinPassword, kMaxPassword);
        input.finish();
        const auto user = services_.database.transact([&](pqxx::work& tx) {
            // In one step, so that a link cannot be used twice at the same time.
            const auto rows = tx.exec(
                "UPDATE password_resets SET used_at = now() WHERE token_hash = decode($1, 'hex') "
                "AND used_at IS NULL AND expires_at > now() RETURNING user_id",
                pqxx::params{security::fingerprint(token)});
            return rows.empty() ? std::int64_t{0} : rows[0][0].as<std::int64_t>();
        });
        if (user == 0) {
            throw invalid({{"token", "has expired or was used already"}});
        }
        storePassword(call, user, wanted, "auth.password.reset");
        return {status::no_content, nullptr};
    }

private:
    Answer welcome(std::int64_t userId, status code) {
        const auto token = services_.accounts.startSession(userId);
        return {code, describeMe(services_.database, userId), {}, sessionCookie(token)};
    }

    /// Also ends all sessions of the user and makes other reset links useless.
    void storePassword(const Call& call, std::int64_t userId, const std::string& password,
                       const std::string& action) {
        const auto hash = security::hashPassword(password);
        services_.database.transact([&](pqxx::work& tx) {
            tx.exec("UPDATE users SET password_hash = $2, session_epoch = session_epoch + 1 "
                    "WHERE id = $1",
                    pqxx::params{userId, hash});
            tx.exec("DELETE FROM password_resets WHERE user_id = $1", pqxx::params{userId});
            audit(tx, call, action, "user " + std::to_string(userId));
        });
    }

    Services services_;
    security::LoginLimiter limiter_;
};

}  // namespace

void audit(pqxx::work& tx, const Call& call, const std::string& action, const std::string& target,
           bool succeeded, const json& detail) {
    const auto& who = call.principal;
    tx.exec("INSERT INTO audit_logs (user_id, user_email, api_key_id, client, action, target, "
            "succeeded, detail) VALUES ($1, $2, $3, $4::inet, $5, $6, $7, $8::jsonb)",
            pqxx::params{who ? std::optional(who->userId) : std::nullopt, who ? who->email : "",
                         who ? who->apiKeyId : std::nullopt, call.client, action, target,
                         succeeded, detail.dump()});
}

void addAccountRoutes(Router& router, const Services& services) {
    const auto routes = std::make_shared<AccountRoutes>(services);
    const auto to = [&](Answer (AccountRoutes::*method)(Call&)) {
        return [routes, method](Call& call) { return ((*routes).*method)(call); };
    };
    const bool registration = services.settings.registrationEnabled;
    router.add(verb::get, "/api/auth/options", Access::open(), [registration](Call&) {
        return Answer{status::ok, {{"registration", registration}, {"password_mail", false}}};
    });
    router.add(verb::post, "/api/auth/login", Access::open(), to(&AccountRoutes::login));
    router.add(verb::post, "/api/auth/register", Access::open(), to(&AccountRoutes::registerUser));
    router.add(verb::post, "/api/auth/logout", Access::session(), to(&AccountRoutes::logout));
    router.add(verb::post, "/api/auth/refresh", Access::session(), to(&AccountRoutes::refresh));
    router.add(verb::get, "/api/auth/me", Access::loggedIn(), to(&AccountRoutes::me));
    router.add(verb::put, "/api/auth/me", Access::session(), to(&AccountRoutes::changeMe));
    router.add(verb::put, "/api/auth/password", Access::session(),
               to(&AccountRoutes::changePassword));
    router.add(verb::post, "/api/auth/password/forgot", Access::open(),
               to(&AccountRoutes::forgotPassword));
    router.add(verb::post, "/api/auth/password/reset", Access::open(),
               to(&AccountRoutes::resetPassword));
}

void createFirstUser(database::Pool& database, const std::string& email,
                     const std::string& password) {
    if (password.size() < kMinPassword || password.size() > kMaxPassword) {
        throw std::runtime_error("CDN_ADMIN_PASSWORD must have 12 to 256 characters");
    }
    const auto hash = security::hashPassword(password);
    database.transact([&](pqxx::work& tx) {
        tx.exec("LOCK TABLE users IN EXCLUSIVE MODE");  // Several servers may start at once.
        tx.exec("INSERT INTO users (email, display_name, password_hash, role_id) "
                "SELECT $1, 'Administrator', $2, id FROM roles WHERE name = 'admin' "
                "AND NOT EXISTS (SELECT FROM users)",
                pqxx::params{email, hash});
    });
}

}  // namespace cdn::api
