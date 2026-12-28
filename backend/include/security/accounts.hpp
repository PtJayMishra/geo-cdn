#pragma once

#include <chrono>
#include <cstdint>
#include <optional>
#include <set>
#include <string>

#include "database/pool.hpp"
#include "database/redis.hpp"

namespace cdn::security {

/// Who sent a request, and what they may do. Read from the database for every request,
/// so that taking a right away works at once.
struct Principal {
    std::int64_t userId = 0;
    std::string email;
    std::set<std::string> permissions;
    std::optional<std::int64_t> apiKeyId;  ///< Set if an API key was used.
    std::string sessionToken;              ///< Set if a session was used.
};

/// Sessions live in Redis under the fingerprint of their token, so nobody who can read
/// Redis can take one over. They end after 30 minutes without use, 12 hours after the
/// login, and when the session epoch of the user changes.
class Accounts {
public:
    static constexpr std::chrono::minutes kIdleLimit{30};
    static constexpr std::chrono::hours kTotalLimit{12};

    Accounts(database::Pool& database, database::Redis& redis)
        : database_(database), redis_(redis) {}

    /// Returns the new token.
    [[nodiscard]] std::string startSession(std::int64_t userId);
    /// A new token for the same session, which still ends 12 hours after the login.
    [[nodiscard]] std::string renewSession(const std::string& token);
    void endSession(const std::string& token);

    /// Nothing if the token is not valid any more, or the user is disabled.
    [[nodiscard]] std::optional<Principal> bySession(const std::string& token);
    [[nodiscard]] std::optional<Principal> byApiKey(const std::string& key);

private:
    database::Pool& database_;
    database::Redis& redis_;
};

/// Slows down guessing: 5 failed logins per account and 20 per address in 15 minutes.
class LoginLimiter {
public:
    explicit LoginLimiter(database::Redis& redis) : redis_(redis) {}

    /// Call before checking a password. Throws a 429 if there were too many failures.
    void admit(const std::string& email, const std::string& address);
    /// Call after a successful login.
    void succeeded(const std::string& email, const std::string& address);

private:
    database::Redis& redis_;
};

}  // namespace cdn::security
