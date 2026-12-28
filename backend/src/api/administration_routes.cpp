#include <algorithm>
#include <utility>

#include "api/input.hpp"
#include "api/lists.hpp"
#include "api/routes.hpp"
#include "security/secrets.hpp"

namespace cdn::api {
namespace {

using network::http::status;
using network::http::verb;
using nlohmann::json;

constexpr const char* kKeyJson =
    "json_build_object('id', id, 'name', name, 'prefix', prefix, 'permissions', permissions, "
    "'created_at', created_at, 'expires_at', expires_at, 'last_used_at', last_used_at)";

std::string named(const char* kind, std::int64_t id) { return std::string(kind) + " " + std::to_string(id); }

struct UserInput {
    std::string email;
    std::string name;
    std::string role;
    bool enabled = false;
};

UserInput readUser(const Call& call) {
    Input input(call.request.body(), {"email", "display_name", "role", "enabled"});
    UserInput user{input.email("email"), input.text("display_name", 1, 100),
                   input.oneOf("role", {"admin", "operator", "viewer"}), input.boolean("enabled")};
    input.finish();
    return user;
}

json readUserJson(pqxx::work& tx, std::int64_t id) {
    const auto rows = tx.exec(std::string("SELECT ") + kUserJson +
                                  " FROM users u JOIN roles r ON r.id = u.role_id WHERE u.id = $1",
                              pqxx::params{id});
    if (rows.empty()) {
        throw notFound("this user");
    }
    return json::parse(rows[0][0].view());
}

/// Call before changing users. Makes others who do the same wait, so that two
/// administrators cannot remove each other at the same time.
void lockAdministrators(pqxx::work& tx) {
    tx.exec("SELECT pg_advisory_xact_lock(7236423765)");
}

void requireAdministrator(pqxx::work& tx) {
    const auto count = tx.exec("SELECT count(*) FROM users u JOIN roles r ON r.id = u.role_id "
                               "WHERE r.name = 'admin' AND u.enabled")
                           .one_row()[0]
                           .as<int>();
    if (count == 0) {
        throw conflict("there must be at least one enabled administrator");
    }
}

json makeResetLink(pqxx::work& tx, const Services& services, std::int64_t userId) {
    const auto user = readUserJson(tx, userId);
    const auto token = security::randomToken();
    const auto expires = json::parse(
        tx.exec("INSERT INTO password_resets (token_hash, user_id, expires_at) "
                "VALUES (decode($1, 'hex'), $2, now() + interval '24 hours') "
                "RETURNING to_json(expires_at)",
                pqxx::params{security::fingerprint(token), userId})
            .one_row()[0]
            .view());
    // After '#', so that browsers do not send the token to servers and into their logs.
    return {{"user", user},
            {"url", services.settings.publicUrl + "/reset-password#" + token},
            {"expires_at", expires}};
}

Answer createUser(const Services& services, Call& call) {
    const auto user = readUser(call);
    // Nobody knows this password; the link lets the user choose one.
    const auto hash = security::hashPassword(security::randomToken());
    try {
        return services.database.transact([&](pqxx::work& tx) {
            const auto id =
                tx.exec("INSERT INTO users (email, display_name, password_hash, role_id, enabled) "
                        "SELECT $1, $2, $3, id, $5 FROM roles WHERE name = $4 RETURNING id",
                        pqxx::params{user.email, user.name, hash, user.role, user.enabled})
                    .one_row()[0]
                    .as<std::int64_t>();
            audit(tx, call, "user.create", named("user", id), true,
                  {{"email", user.email}, {"role", user.role}, {"enabled", user.enabled}});
            return Answer{status::created, makeResetLink(tx, services, id)};
        });
    } catch (const pqxx::unique_violation&) {
        throw conflict("there is already an account with this address");
    }
}

Answer changeUser(const Services& services, Call& call) {
    const auto id = call.id();
    const auto user = readUser(call);
    try {
        return services.database.transact([&](pqxx::work& tx) {
            lockAdministrators(tx);
            const auto before = readUserJson(tx, id);
            tx.exec("UPDATE users SET email = $2, display_name = $3, enabled = $5, "
                    "role_id = (SELECT id FROM roles WHERE name = $4), "
                    // Whoever is disabled has to log in again when enabled later.
                    "session_epoch = session_epoch + CASE WHEN $5 THEN 0 ELSE 1 END "
                    "WHERE id = $1",
                    pqxx::params{id, user.email, user.name, user.role, user.enabled});
            requireAdministrator(tx);
            const auto after = readUserJson(tx, id);
            audit(tx, call, "user.update", named("user", id), true,
                  {{"before", before}, {"after", after}});
            return Answer{status::ok, after};
        });
    } catch (const pqxx::unique_violation&) {
        throw conflict("there is already an account with this address");
    }
}

Answer deleteUser(const Services& services, Call& call) {
    const auto id = call.id();
    services.database.transact([&](pqxx::work& tx) {
        lockAdministrators(tx);
        const auto before = readUserJson(tx, id);
        tx.exec("DELETE FROM users WHERE id = $1", pqxx::params{id});
        requireAdministrator(tx);
        audit(tx, call, "user.delete", named("user", id), true, {{"before", before}});
    });
    return {status::no_content, nullptr};
}

Answer createKey(const Services& services, Call& call) {
    Input input(call.request.body(), {"name", "permissions", "expires_at"});
    const auto name = input.text("name", 1, 100);
    const auto& own = call.user().permissions;
    const auto permissions = input.subsetOf("permissions", {own.begin(), own.end()});
    std::optional<std::string> expires;
    if (!input.raw("expires_at").is_null()) {
        expires = input.text("expires_at", 1, 40);
    }
    input.finish();
    const auto secret = "cdn_" + security::randomToken();
    try {
        return services.database.transact([&](pqxx::work& tx) {
            const auto key = json::parse(
                tx.exec(std::string("INSERT INTO api_keys (user_id, name, prefix, key_hash, "
                                    "permissions, expires_at) VALUES ($1, $2, $3, "
                                    "decode($4, 'hex'), ARRAY(SELECT jsonb_array_elements_text("
                                    "$5::jsonb)), $6::timestamptz) RETURNING ") +
                            kKeyJson,
                        pqxx::params{call.user().userId, name, secret.substr(0, 12),
                                     security::fingerprint(secret), json(permissions).dump(),
                                     expires})
                    .one_row()[0]
                    .view());
            audit(tx, call, "api_key.create", named("key", key["id"].get<std::int64_t>()), true,
                  {{"name", name}, {"permissions", permissions}});
            return Answer{status::created, {{"key", key}, {"secret", secret}}};
        });
    } catch (const pqxx::data_exception&) {
        throw invalid({{"expires_at", "is not a valid time"}});
    }
}

Answer revokeKey(const Services& services, Call& call) {
    const auto id = call.id();
    services.database.transact([&](pqxx::work& tx) {
        const auto rows = tx.exec("UPDATE api_keys SET revoked_at = now() WHERE id = $1 AND "
                                  "user_id = $2 AND revoked_at IS NULL RETURNING name",
                                  pqxx::params{id, call.user().userId});
        if (rows.empty()) {
            throw notFound("this key");
        }
        audit(tx, call, "api_key.revoke", named("key", id), true,
              {{"name", rows[0][0].as<std::string>()}});
    });
    return {status::no_content, nullptr};
}

Answer listAudit(const Services& services, Call& call) {
    ApiError::Fields problems;
    const auto limit = readLimit(call, problems);
    const auto cursor = call.query.number("cursor", 0);
    if (!cursor) {
        problems.emplace("cursor", "is not valid");
    }
    const auto search = readSearch(call, problems);
    if (!problems.empty()) {
        throw invalid(std::move(problems));
    }
    const auto optional = [&](const char* name) { return readOptional(call, name); };
    try {
        return services.database.transact([&](pqxx::work& tx) {
            const auto rows = tx.exec(
                "SELECT id, json_build_object('id', id, 'at', at, 'user_email', user_email, "
                "'client', host(client), 'action', action, 'target', target, 'succeeded', "
                "succeeded, 'detail', detail) FROM audit_logs "
                "WHERE ($1 = 0 OR id < $1) AND ($2::timestamptz IS NULL OR at >= $2) "
                "AND ($3::timestamptz IS NULL OR at < $3) "
                "AND (user_email ILIKE $4 OR action ILIKE $4 OR target ILIKE $4) "
                "ORDER BY id DESC LIMIT $5",
                pqxx::params{static_cast<std::int64_t>(*cursor), optional("from"), optional("to"),
                             search, limit + 1});
            Answer answer{status::ok, json::array(), std::optional<std::string>{}};
            for (const auto& row : rows) {
                if (std::cmp_equal(answer.data.size(), limit)) {
                    // One more row than asked for shows that the list goes on.
                    answer.nextCursor = answer.data.back()["id"].dump();
                    break;
                }
                answer.data.push_back(json::parse(row[1].view()));
            }
            return answer;
        });
    } catch (const pqxx::data_exception&) {
        throw invalid({{"from", "from and to must be times such as 2026-12-31T12:00:00Z"}});
    }
}

}  // namespace

void addAdministrationRoutes(Router& router, const Services& services) {
    const auto with = [&](Answer (*route)(const Services&, Call&)) {
        return [services, route](Call& call) { return route(services, call); };
    };
    /// A query without parameters whose only value is a JSON list.
    const auto query = [&](std::string sql) {
        return [services, sql = std::move(sql)](Call&) {
            return services.database.transact([&](pqxx::work& tx) {
                return Answer{status::ok, json::parse(tx.exec(sql).one_row()[0].view())};
            });
        };
    };
    const auto manage = Access::needs("users.manage");
    router.add(verb::get, "/api/users", manage,
               query(std::string("SELECT coalesce(json_agg(") + kUserJson +
                     " ORDER BY lower(u.email)), '[]') FROM users u JOIN roles r ON r.id = u.role_id"));
    router.add(verb::post, "/api/users", manage, with(createUser));
    router.add(verb::put, "/api/users/{id}", manage, with(changeUser));
    router.add(verb::delete_, "/api/users/{id}", manage, with(deleteUser));
    router.add(verb::post, "/api/users/{id}/reset-link", manage, [services](Call& call) {
        return services.database.transact([&](pqxx::work& tx) {
            const auto id = call.id();
            Answer answer{status::created, makeResetLink(tx, services, id)};
            audit(tx, call, "user.reset_link", named("user", id));
            return answer;
        });
    });
    router.add(verb::get, "/api/roles", manage,
               query("SELECT json_agg(json_build_object('name', r.name, 'description', "
                     "r.description, 'permissions', (SELECT coalesce(json_agg(permission ORDER BY "
                     "permission), '[]') FROM role_permissions WHERE role_id = r.id)) ORDER BY r.id) "
                     "FROM roles r"));
    router.add(verb::get, "/api/api-keys", Access::loggedIn(), [services](Call& call) {
        return services.database.transact([&](pqxx::work& tx) {
            return Answer{status::ok,
                          json::parse(tx.exec(std::string("SELECT coalesce(json_agg(") + kKeyJson +
                                                  " ORDER BY id), '[]') FROM api_keys "
                                                  "WHERE user_id = $1 AND revoked_at IS NULL",
                                              pqxx::params{call.user().userId})
                                          .one_row()[0]
                                          .view())};
        });
    });
    router.add(verb::post, "/api/api-keys", Access::session(), with(createKey));
    router.add(verb::delete_, "/api/api-keys/{id}", Access::loggedIn(), with(revokeKey));
    router.add(verb::get, "/api/audit-logs", Access::needs("audit.read"), with(listAudit));
}

}  // namespace cdn::api
