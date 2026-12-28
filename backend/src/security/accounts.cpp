#include "security/accounts.hpp"

#include <algorithm>
#include <utility>

#include <nlohmann/json.hpp>

#include "security/secrets.hpp"

namespace cdn::security {
namespace {

using nlohmann::json;

constexpr std::chrono::minutes kLoginWindow{15};
constexpr int kMaxPerAccount = 5;
constexpr int kMaxPerAddress = 20;

std::string sessionKey(const std::string& token) { return "session:" + fingerprint(token); }

std::int64_t now() {
    return std::chrono::duration_cast<std::chrono::seconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

bool isOver(const json& session) {
    return now() - session.at("started").get<std::int64_t>() >=
           std::chrono::seconds{Accounts::kTotalLimit}.count();
}

std::string accountKey(const std::string& email) {
    // Lower case for ASCII only, which at worst counts two spellings separately.
    std::string name = email;
    std::ranges::transform(name, name.begin(), [](char c) {
        return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
    });
    return "login:account:" + fingerprint(name);
}

std::string addressKey(const std::string& address) { return "login:address:" + address; }

}  // namespace

std::string Accounts::startSession(std::int64_t userId) {
    const auto epoch = database_.transact([&](pqxx::work& tx) {
        return tx
            .exec("UPDATE users SET last_login_at = now() WHERE id = $1 RETURNING session_epoch",
                  pqxx::params{userId})
            .one_row()[0]
            .as<int>();
    });
    const auto token = randomToken();
    redis_.set(sessionKey(token),
               json{{"user", userId}, {"epoch", epoch}, {"started", now()}}.dump(), kIdleLimit);
    return token;
}

std::string Accounts::renewSession(const std::string& token) {
    const auto session = redis_.get(sessionKey(token));
    if (!session) {
        throw api::unauthenticated("the session has ended");
    }
    const auto fresh = randomToken();
    redis_.set(sessionKey(fresh), *session, kIdleLimit);
    redis_.remove(sessionKey(token));
    return fresh;
}

void Accounts::endSession(const std::string& token) { redis_.remove(sessionKey(token)); }

std::optional<Principal> Accounts::bySession(const std::string& token) {
    const auto stored = redis_.get(sessionKey(token), kIdleLimit);
    if (!stored) {
        return std::nullopt;
    }
    const auto session = json::parse(*stored);
    if (isOver(session)) {
        redis_.remove(sessionKey(token));
        return std::nullopt;
    }
    return database_.transact([&](pqxx::work& tx) -> std::optional<Principal> {
        const auto rows = tx.exec(
            "SELECT u.email, rp.permission FROM users u "
            "LEFT JOIN role_permissions rp ON rp.role_id = u.role_id "
            "WHERE u.id = $1 AND u.enabled AND u.session_epoch = $2",
            pqxx::params{session.at("user").get<std::int64_t>(), session.at("epoch").get<int>()});
        if (rows.empty()) {
            return std::nullopt;
        }
        Principal principal;
        principal.userId = session.at("user").get<std::int64_t>();
        principal.email = rows[0][0].as<std::string>();
        principal.sessionToken = token;
        for (const auto& row : rows) {
            if (!row[1].is_null()) {
                principal.permissions.insert(row[1].as<std::string>());
            }
        }
        return principal;
    });
}

std::optional<Principal> Accounts::byApiKey(const std::string& key) {
    return database_.transact([&](pqxx::work& tx) -> std::optional<Principal> {
        // A key never allows more than its user may do now.
        const auto rows = tx.exec(
            "SELECT k.id, u.id, u.email, rp.permission FROM api_keys k "
            "JOIN users u ON u.id = k.user_id "
            "LEFT JOIN role_permissions rp "
            "  ON rp.role_id = u.role_id AND rp.permission = ANY (k.permissions) "
            "WHERE k.key_hash = decode($1, 'hex') AND k.revoked_at IS NULL AND u.enabled "
            "  AND (k.expires_at IS NULL OR k.expires_at > now())",
            pqxx::params{fingerprint(key)});
        if (rows.empty()) {
            return std::nullopt;
        }
        Principal principal;
        principal.apiKeyId = rows[0][0].as<std::int64_t>();
        principal.userId = rows[0][1].as<std::int64_t>();
        principal.email = rows[0][2].as<std::string>();
        for (const auto& row : rows) {
            if (!row[3].is_null()) {
                principal.permissions.insert(row[3].as<std::string>());
            }
        }
        // Once a minute is exact enough and saves a write for most requests.
        tx.exec("UPDATE api_keys SET last_used_at = now() WHERE id = $1 AND "
                "(last_used_at IS NULL OR last_used_at < now() - interval '1 minute')",
                pqxx::params{*principal.apiKeyId});
        return principal;
    });
}

// Counting before the password is checked: otherwise many attempts at the same time
// would all see a low number.
void LoginLimiter::admit(const std::string& email, const std::string& address) {
    const auto perAddress = redis_.increment(addressKey(address), kLoginWindow);
    const auto perAccount = redis_.increment(accountKey(email), kLoginWindow);
    if (perAddress > kMaxPerAddress || perAccount > kMaxPerAccount) {
        throw api::ApiError(network::http::status::too_many_requests, "rate_limited",
                            "too many failed logins; try again in 15 minutes");
    }
}

void LoginLimiter::succeeded(const std::string& email, const std::string& address) {
    redis_.remove(accountKey(email));
    redis_.decrement(addressKey(address));
}

}  // namespace cdn::security
