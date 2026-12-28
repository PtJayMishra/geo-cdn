#pragma once

#include <functional>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>

#include <boost/asio/awaitable.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/beast/http/buffer_body.hpp>
#include <boost/beast/http/message.hpp>
#include <boost/beast/http/message_generator.hpp>
#include <boost/beast/http/string_body.hpp>
#include <nlohmann/json_fwd.hpp>

namespace cdn::network {

namespace http = boost::beast::http;

using Request = http::request<http::string_body>;

struct RequestContext {
    boost::asio::ip::tcp::endpoint remote;
    bool secure = false;  ///< The client uses HTTPS.
};

/// A body that arrives over time, for example from another server.
class BodySource {
public:
    virtual ~BodySource() = default;
    /// The next bytes, valid until the next call; empty at the end of the body.
    /// Throws boost::system::system_error if the rest cannot be obtained.
    [[nodiscard]] virtual boost::asio::awaitable<std::span<const char>> read() = 0;
};

/// `head` must already say how the body ends: Content-Length, chunked, or
/// neither together with keep_alive(false).
struct StreamedResponse {
    http::response<http::buffer_body> head;
    std::unique_ptr<BodySource> body;
};

/// A response of any body type (string, file, empty, streamed). The body type is
/// erased so that handlers can stream content without buffering it in memory.
class Reply {
public:
    template <class Body, class Fields>
    Reply(http::response<Body, Fields>&& response)  // NOLINT: implicit by design
        : status(response.result_int()),
          cacheResult(std::string_view{response["X-Cache"]}),
          message(http::message_generator(std::move(response))) {}
    Reply(StreamedResponse&& response)  // NOLINT: implicit by design
        : status(response.head.result_int()),
          cacheResult(std::string_view{response.head["X-Cache"]}),
          message(std::move(response)) {}

    [[nodiscard]] bool keepAlive() const;

    unsigned status;
    std::string cacheResult;  ///< The X-Cache header, or "".
    std::variant<http::message_generator, StreamedResponse> message;
};

/// Handlers are coroutines: they may await other I/O without blocking a thread.
/// Both arguments outlive the returned awaitable.
using Handler =
    std::function<boost::asio::awaitable<Reply>(const Request&, const RequestContext&)>;

/// Builds a complete response, always with its body.
[[nodiscard]] http::response<http::string_body> makeResponse(const Request& request,
                                                             http::status status,
                                                             std::string_view contentType,
                                                             std::string body);

/// Like makeResponse, but correct for HEAD as well.
[[nodiscard]] Reply makeTextReply(const Request& request, http::status status,
                                  std::string_view contentType, std::string body);

[[nodiscard]] Reply makeJsonReply(const Request& request, http::status status,
                                  const nlohmann::json& body);

/// `{"error": "<message>"}` with the given status.
[[nodiscard]] Reply makeErrorReply(const Request& request, http::status status,
                                   std::string_view message);

}  // namespace cdn::network
