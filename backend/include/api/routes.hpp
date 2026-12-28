#pragma once

#include <functional>
#include <string>
#include <vector>

#include "api/router.hpp"
#include "control/collector.hpp"
#include "control/node_client.hpp"
#include "database/pool.hpp"
#include "database/redis.hpp"
#include "security/accounts.hpp"

namespace cdn::api {

struct Settings {
    std::string publicUrl = "https://localhost:8090";  ///< Of the dashboard, for links.
    bool registrationEnabled = false;
};

/// What the routes work with. Everything outlives the router.
struct Services {
    database::Pool& database;
    database::Redis& redis;
    security::Accounts& accounts;
    Settings settings;
    control::NodeClient* nodes = nullptr;
    /// Called after a change, so that nodes get it at once.
    std::function<void()> changed = [] {};
    std::vector<control::FixedNode> fixedNodes = {};
};

/// Login, own account, registration and password reset.
void addAccountRoutes(Router& router, const Services& services);
/// Users, roles, API keys and the audit log.
void addAdministrationRoutes(Router& router, const Services& services);
/// Edges, origins, load balancer, configuration.
void addInfrastructureRoutes(Router& router, const Services& services);
/// Cache contents, settings and purges.
void addCacheRoutes(Router& router, const Services& services);
/// Dashboard, analytics and figures of single edges.
void addAnalyticsRoutes(Router& router, const Services& services);
void addLogRoutes(Router& router, const Services& services);
/// Health of the server itself and state of everything.
void addSystemRoutes(Router& router, const Services& services);

/// Records who did what. `detail` must not contain secrets.
void audit(pqxx::work& tx, const Call& call, const std::string& action, const std::string& target,
           bool succeeded = true, const nlohmann::json& detail = nlohmann::json::object());

/// Creates an administrator if there is no user at all.
void createFirstUser(database::Pool& database, const std::string& email,
                     const std::string& password);

/// All edges as the API describes them.
[[nodiscard]] nlohmann::json describeEdges(const Services& services, pqxx::work& tx);

/// Unix time as 2026-12-31T12:00:00Z.
[[nodiscard]] std::string isoTime(std::int64_t seconds);

/// SQL that gives a user as JSON; needs users u and roles r.
inline constexpr const char* kUserJson =
    "json_build_object('id', u.id, 'email', u.email, 'display_name', u.display_name, "
    "'role', r.name, 'enabled', u.enabled, 'created_at', u.created_at, "
    "'last_login_at', u.last_login_at)";

}  // namespace cdn::api
