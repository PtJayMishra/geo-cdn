#include "network/http_reply.hpp"

#include <boost/beast/http/serializer.hpp>
#include <boost/beast/http/empty_body.hpp>
#include <nlohmann/json.hpp>

namespace cdn::network {
namespace {

http::response<http::empty_body> withoutBody(const http::response<http::string_body>& full) {
    http::response<http::empty_body> head;
    head.base() = full.base();
    return head;
}

Reply finish(const Request& request, http::response<http::string_body>&& response) {
    if (request.method() == http::verb::head) {
        return withoutBody(response);
    }
    return std::move(response);
}

}  // namespace

bool Reply::keepAlive() const {
    if (const auto* streamed = std::get_if<StreamedResponse>(&message)) {
        return streamed->head.keep_alive();
    }
    return std::get<http::message_generator>(message).keep_alive();
}

http::response<http::string_body> makeResponse(const Request& request, http::status status,
                                               std::string_view contentType, std::string body) {
    http::response<http::string_body> response{status, request.version()};
    response.set(http::field::server, "cdn");
    response.set(http::field::content_type, contentType);
    response.keep_alive(request.keep_alive());
    response.body() = std::move(body);
    response.prepare_payload();
    return response;
}

Reply makeTextReply(const Request& request, http::status status, std::string_view contentType,
                    std::string body) {
    return finish(request, makeResponse(request, status, contentType, std::move(body)));
}

Reply makeJsonReply(const Request& request, http::status status, const nlohmann::json& body) {
    return makeTextReply(request, status, "application/json",
                         // Bytes that are not UTF-8, for example from a URL, are replaced.
                         body.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace));
}

Reply makeErrorReply(const Request& request, http::status status, std::string_view message) {
    return makeJsonReply(request, status, {{"error", message}});
}

}  // namespace cdn::network
