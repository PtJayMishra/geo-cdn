#include "api/live_hub.hpp"

#include <algorithm>
#include <chrono>
#include <utility>
#include <vector>

#include <boost/asio/as_tuple.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/experimental/awaitable_operators.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/beast/core/flat_buffer.hpp>
#include <boost/beast/websocket.hpp>

#include "api/node_views.hpp"
#include "network/endpoint_dispatcher.hpp"

namespace cdn::api {
namespace {

namespace asio = boost::asio;
namespace beast = boost::beast;
namespace websocket = beast::websocket;
using nlohmann::json;
using WebSocket = websocket::stream<beast::tcp_stream&>;

constexpr auto kNoThrow = asio::as_tuple(asio::use_awaitable);
/// Messages that may wait for a slow browser before it is given up.
constexpr std::size_t kMaxWaiting = 32;
constexpr std::size_t kMaxConnections = 500;
constexpr std::chrono::seconds kCheckSessionEvery{30};

/// Browsers let any website open a WebSocket to us, with our cookie. The Origin header
/// says which page it was.
bool isOwnPage(const network::Request& request) {
    const std::string_view origin = request[network::http::field::origin];
    const std::string_view host = request[network::http::field::host];
    const auto start = origin.find("://");
    return start != std::string_view::npos && !host.empty() && origin.substr(start + 3) == host;
}

/// Ends when the browser leaves. Beast answers pings and closing meanwhile.
asio::awaitable<void> watch(WebSocket& socket) {
    beast::flat_buffer ignored;
    while (true) {
        const auto [error, bytes] = co_await socket.async_read(ignored, kNoThrow);
        if (error) {
            co_return;
        }
        ignored.clear();
    }
}

}  // namespace

std::size_t LiveHub::connections() const {
    const std::scoped_lock lock(mutex_);
    return channels_.size();
}

void LiveHub::send(const json& message) {
    const auto text = std::make_shared<const std::string>(
        message.dump(-1, ' ', false, json::error_handler_t::replace));
    const std::scoped_lock lock(mutex_);
    std::erase_if(channels_, [&](const auto& channel) {
        if (channel->try_send(boost::system::error_code{}, text)) {
            return false;
        }
        channel->close();  // Too slow; the browser connects again and loads everything.
        return true;
    });
}

asio::awaitable<std::optional<network::Reply>> LiveHub::serve(
    const network::Request& request, const network::RequestContext& context,
    beast::tcp_stream& stream) {
    using namespace asio::experimental::awaitable_operators;
    if (network::pathOf(request.target()) != "/api/live") {
        co_return network::makeErrorReply(request, network::http::status::not_found, "not found");
    }
    if (!isOwnPage(request)) {
        co_return router_.refuse(request, forbidden("this page may not connect here"));
    }
    if (auto refusal = co_await router_.admit(request, context, "metrics.read")) {
        co_return refusal;
    }
    const auto channel = std::make_shared<Channel>(co_await asio::this_coro::executor, kMaxWaiting);
    {
        const std::scoped_lock lock(mutex_);
        if (channels_.size() >= kMaxConnections) {
            co_return router_.refuse(request, unavailable("too many open dashboards"));
        }
        channels_.insert(channel);
    }

    WebSocket socket(stream);
    socket.set_option(websocket::stream_base::timeout::suggested(beast::role_type::server));
    socket.read_message_max(4096);
    socket.text(true);
    const auto write = [&]() -> asio::awaitable<void> {
        auto checked = std::chrono::steady_clock::now();
        while (true) {
            const auto [closed, message] = co_await channel->async_receive(kNoThrow);
            if (closed) {
                co_return;
            }
            // Somebody who was locked out must not go on watching.
            if (std::chrono::steady_clock::now() - checked > kCheckSessionEvery) {
                if (co_await router_.admit(request, context, "metrics.read")) {
                    static const std::string goodbye = R"({"type":"logged_out"})";
                    co_await socket.async_write(asio::buffer(goodbye), kNoThrow);
                    co_await socket.async_close(websocket::close_code::policy_error, kNoThrow);
                    co_return;
                }
                checked = std::chrono::steady_clock::now();
            }
            const auto [error, bytes] = co_await socket.async_write(asio::buffer(*message), kNoThrow);
            if (error) {
                co_return;
            }
        }
    };
    const auto [error] = co_await socket.async_accept(request, kNoThrow);
    if (!error) {
        co_await (watch(socket) || write());
    }
    const std::scoped_lock lock(mutex_);
    channels_.erase(channel);
    co_return std::nullopt;
}

void LiveHub::publishState() {
    struct State {
        json edges;
        std::vector<json> events;
    };
    const auto state = services_.database.transact([&](pqxx::work& tx) {
        const auto views = viewEdges(services_, tx);
        const auto note = [&](const std::string& key, const std::string& name, const NodeView& view,
                              bool offlineIsNews) {
            const bool ill = view.state == "degraded" || (offlineIsNews && view.state == "offline");
            const std::string now = ill ? "ill" : view.state == "online" ? "well" : "";
            const auto before = states_.find(key);
            if (!now.empty() && before != states_.end() && !before->second.empty() &&
                before->second != now) {
                std::string detail;
                for (const auto& reason : view.reasons) {
                    detail += (detail.empty() ? "" : "; ") + reason;
                }
                tx.exec("INSERT INTO node_events (node_name, kind, detail) VALUES ($1, $2, $3)",
                        pqxx::params{name, ill ? "degraded" : "online",
                                     ill ? detail : "no more problems"});
            }
            states_[key] = now;
        };
        for (const auto& [name, view] : views) {
            note("edge " + name, name, view, false);  // The collector notes that it is offline.
        }
        for (const auto& [name, view] : viewOrigins(tx, views)) {
            note("origin " + name, name, view, true);
        }
        State result;
        if (!lastEvent_) {
            // What happened before this server started is no news.
            lastEvent_ = tx.exec("SELECT coalesce(max(id), 0) FROM node_events").one_row()[0]
                             .as<std::int64_t>();
        }
        for (const auto& row :
             tx.exec("SELECT id, json_build_object('id', id, 'at', at, 'node', node_name, 'kind', "
                     "kind, 'detail', detail) FROM node_events WHERE id > $1 ORDER BY id LIMIT 100",
                     pqxx::params{*lastEvent_})) {
            lastEvent_ = row[0].as<std::int64_t>();
            result.events.push_back(json::parse(row[1].view()));
        }
        if (connections() > 0) {
            result.edges = describeEdges(services_, tx);
        }
        return result;
    });
    for (const auto& event : state.events) {
        send({{"type", "event"}, {"event", event}});
    }
    if (state.edges.is_null()) {
        return;
    }

    // Visitors are counted at the router, hits at the edges.
    double requests = 0;
    double bytes = 0;
    double errors = 0;
    double hits = 0;
    double misses = 0;
    const auto rateOf = [&](const std::string& node, const char* name) {
        const auto live = services_.redis.get("node:" + node);
        const auto rates = live ? json::parse(*live).value("rates", json::object()) : json::object();
        return rates.value(name, 0.0);
    };
    for (const auto& node : services_.fixedNodes) {
        if (node.role == "router") {
            requests += rateOf(node.name, "requests_per_second");
            bytes += rateOf(node.name, "sent_bytes_per_second");
            errors += rateOf(node.name, "errors_per_second");
        }
    }
    for (const auto& edge : state.edges) {
        hits += rateOf(edge["name"], "hits_per_second");
        misses += rateOf(edge["name"], "misses_per_second");
    }
    const auto now = std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now());
    send({{"type", "metrics"},
          {"at", isoTime(now.time_since_epoch().count())},
          {"requests_per_second", requests},
          {"sent_bytes_per_second", bytes},
          {"hits_per_second", hits},
          {"misses_per_second", misses},
          {"errors_per_second", errors},
          {"edges", state.edges}});
}

}  // namespace cdn::api
