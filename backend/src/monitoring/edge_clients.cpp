#include "monitoring/edge_clients.hpp"

#include <exception>
#include <utility>

namespace cdn::monitoring {
namespace {

namespace http = network::http;

constexpr std::chrono::seconds kTimeout{1};
constexpr std::size_t kMaxAnswerBytes = 256 * 1024;

common::UpstreamConfig settings() {
    common::UpstreamConfig upstream;
    upstream.connectTimeout = kTimeout;
    upstream.readTimeout = kTimeout;
    upstream.maxIdleConnections = 1;
    return upstream;
}

}  // namespace

EdgeClients::EdgeClients(boost::asio::io_context& context, const std::string& token)
    : authorization_("Bearer " + token), connections_(context, settings()) {}

boost::asio::awaitable<EdgeClients::Answer> EdgeClients::send(std::shared_ptr<router::Edge> edge,
                                                              http::verb method, std::string path,
                                                              std::string body) {
    Answer answer;
    try {
        network::Request request{method, path, 11};
        request.set(http::field::host, "router");
        request.set(http::field::authorization, authorization_);
        request.body() = std::move(body);
        request.prepare_payload();
        const auto response = co_await connections_.to(edge)->send(std::move(request));
        while (response.body && answer.body.size() < kMaxAnswerBytes) {
            const auto piece = co_await response.body->read();
            if (piece.empty()) {
                break;
            }
            answer.body.append(piece.data(), piece.size());
        }
        answer.status = response.head.result_int();
    } catch (const std::exception&) {
        // Left at zero; the health checks log what is wrong with the edge.
    }
    co_return answer;
}

}  // namespace cdn::monitoring
