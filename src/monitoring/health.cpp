#include "monitoring/health.hpp"

#include <chrono>
#include <string>

#include <nlohmann/json.hpp>

namespace cdn::monitoring {

network::Handler makeHealthHandler(const common::NodeConfig& config) {
    using Clock = std::chrono::steady_clock;
    return [name = config.name, role = std::string{common::toString(config.role)},
            started = Clock::now()](const network::Request& request, const network::RequestContext&)
               -> boost::asio::awaitable<network::Reply> {
        const auto uptime =
            std::chrono::duration_cast<std::chrono::seconds>(Clock::now() - started).count();
        const nlohmann::json body{
            {"status", "ok"}, {"name", name}, {"role", role}, {"uptime_seconds", uptime}};
        co_return network::makeJsonReply(request, network::http::status::ok, body);
    };
}

}  // namespace cdn::monitoring
