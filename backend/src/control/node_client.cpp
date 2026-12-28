#include "control/node_client.hpp"

#include <chrono>
#include <exception>
#include <utility>

#include <boost/asio/co_spawn.hpp>
#include <boost/asio/strand.hpp>
#include <boost/asio/use_future.hpp>

namespace cdn::control {
namespace {

namespace http = network::http;

constexpr std::chrono::seconds kTimeout{3};
constexpr std::size_t kMaxAnswerBytes = 32 * 1024 * 1024;

boost::asio::awaitable<NodeClient::Answer> exchange(
    std::shared_ptr<network::UpstreamClient> client, network::Request request) {
    NodeClient::Answer answer;
    try {
        const auto response = co_await client->send(std::move(request));
        while (response.body) {
            const auto piece = co_await response.body->read();
            if (piece.empty()) {
                break;
            }
            if (answer.body.size() + piece.size() > kMaxAnswerBytes) {
                throw std::runtime_error("the answer is too long");
            }
            answer.body.append(piece.data(), piece.size());
        }
        answer.status = response.head.result_int();
    } catch (const std::exception& error) {
        answer.body = error.what();
    }
    co_return answer;
}

}  // namespace

std::shared_ptr<network::UpstreamClient> NodeClient::clientFor(const NodeAddress& node) {
    const std::scoped_lock lock(mutex_);
    auto& client = clients_[node];
    if (!client) {
        common::UpstreamConfig upstream;
        upstream.host = node.host;
        upstream.port = node.port;
        upstream.connectTimeout = kTimeout;
        upstream.readTimeout = kTimeout;
        upstream.maxIdleConnections = 2;
        client = network::UpstreamClient::create(context_, upstream);
    }
    return client;
}

std::future<NodeClient::Answer> NodeClient::send(const NodeAddress& node, http::verb method,
                                                 std::string path, std::string body) {
    network::Request request{method, path, 11};
    request.set(http::field::host, "cdn-api");
    request.set(http::field::authorization, authorization_);
    request.body() = std::move(body);
    request.prepare_payload();
    return boost::asio::co_spawn(boost::asio::make_strand(context_),
                                 exchange(clientFor(node), std::move(request)),
                                 boost::asio::use_future);
}

}  // namespace cdn::control
