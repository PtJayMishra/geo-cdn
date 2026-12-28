#include "network/http_server.hpp"

#include <array>
#include <chrono>
#include <exception>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>

#include <boost/asio/as_tuple.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/detached.hpp>
#include <boost/asio/dispatch.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/ssl/stream.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/strand.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/beast/websocket/rfc6455.hpp>
#include <boost/beast/core/flat_buffer.hpp>
#include <boost/beast/core/read_size.hpp>
#include <boost/beast/core/string.hpp>
#include <boost/beast/core/tcp_stream.hpp>
#include <boost/beast/http.hpp>

#include "common/log_category.hpp"
#include "network/client_address.hpp"
#include "network/endpoint_dispatcher.hpp"

namespace cdn::network {

namespace asio = boost::asio;
namespace beast = boost::beast;
using tcp = asio::ip::tcp;
using boost::system::error_code;
using Clock = std::chrono::steady_clock;

namespace {

// Return errors as values: a client hanging up is routine, not exceptional.
constexpr auto kNoThrow = asio::as_tuple(asio::use_awaitable);

/// Error and number of bytes transferred.
using IoResult = std::tuple<error_code, std::size_t>;
using RequestParser = http::request_parser<http::string_body>;

constexpr std::size_t kFirstReadBytes = 4096;
constexpr std::size_t kMaxReadBytes = 64 * 1024;
constexpr std::chrono::milliseconds kAcceptRetryDelay{100};
constexpr std::chrono::milliseconds kDrainPollInterval{10};
constexpr std::chrono::seconds kLingerTimeout{1};
constexpr std::size_t kLingerBytes = 256 * 1024;

/// The status to send for a request the parser refused, or nothing when the
/// connection itself failed and there is nobody left to answer.
std::optional<http::status> statusForReadError(const error_code& error) {
    if (error == http::error::body_limit) {
        return http::status::payload_too_large;
    }
    if (error == http::error::header_limit) {
        return http::status::request_header_fields_too_large;
    }
    if (error == http::error::end_of_stream || error == http::error::partial_message) {
        return std::nullopt;
    }
    if (error.category() == make_error_code(http::error::bad_method).category()) {
        return http::status::bad_request;
    }
    return std::nullopt;
}

/// HTTP/1.1 requires exactly one Host header; ambiguity here enables cache
/// poisoning once the host becomes part of a cache key.
bool hasValidHost(const Request& request) {
    const auto count = request.count(http::field::host);
    return count == 1 || (count == 0 && request.version() == 10);
}

}  // namespace

/// One client connection. Touched only from its own strand, apart from
/// construction.
struct HttpServer::Session {
    Session(tcp::socket&& socket, asio::ssl::context* context) : stream(std::move(socket)) {
        if (context) {
            tls.emplace(stream, *context);
        }
    }

    /// Receives one request, the beginning of which may already be in `buffer`.
    asio::awaitable<error_code> read(RequestParser& parser);

    /// Sends a reply piece by piece. The timeout restarts after every piece, so a
    /// large file may take as long as it needs while a stalled client is dropped.
    asio::awaitable<IoResult> write(Reply& reply, std::chrono::milliseconds timeout);

    // Only these two know whether the connection is encrypted. Beast's own
    // operations would be compiled separately for either kind of stream, which
    // takes the compiler minutes.
    asio::awaitable<IoResult> readSome(asio::mutable_buffer target) {
        if (tls) {
            co_return co_await tls->async_read_some(target, kNoThrow);
        }
        co_return co_await stream.async_read_some(target, kNoThrow);
    }
    asio::awaitable<IoResult> writeSome(std::span<const asio::const_buffer> buffers) {
        if (tls) {
            co_return co_await tls->async_write_some(buffers, kNoThrow);
        }
        co_return co_await stream.async_write_some(buffers, kNoThrow);
    }

    beast::tcp_stream stream;
    std::optional<asio::ssl::stream<beast::tcp_stream&>> tls;
    beast::flat_buffer buffer;
    bool idle = true;

private:
    asio::awaitable<error_code> allowBody(const http::request_header<>& head);
    asio::awaitable<IoResult> writeMessage(http::message_generator& message,
                                           std::chrono::milliseconds timeout);
    asio::awaitable<IoResult> writeStreamed(StreamedResponse& response,
                                            std::chrono::milliseconds timeout);
};

asio::awaitable<error_code> HttpServer::Session::read(RequestParser& parser) {
    parser.eager(true);  // Parse as much as there is, not one element at a time.
    bool bodyAllowed = false;
    while (true) {
        if (buffer.size() > 0) {
            error_code error;
            buffer.consume(parser.put(buffer.data(), error));
            if (error && error != http::error::need_more) {
                co_return error;
            }
            if (parser.is_done()) {
                co_return error_code{};
            }
        }
        if (parser.is_header_done() && !bodyAllowed) {
            bodyAllowed = true;
            if (const auto error = co_await allowBody(parser.get())) {
                co_return error;
            }
        }
        const auto [error, bytes] =
            co_await readSome(buffer.prepare(beast::read_size(buffer, kMaxReadBytes)));
        if (error) {
            co_return error;
        }
        buffer.commit(bytes);
    }
}

/// A client that sends "Expect: 100-continue" holds its body back until told that
/// the headers are acceptable. HTTP/1.0 does not know that answer.
asio::awaitable<error_code> HttpServer::Session::allowBody(const http::request_header<>& head) {
    std::string_view rest = "HTTP/1.1 100 Continue\r\n\r\n";
    if (head.version() < 11 || !beast::iequals(head[http::field::expect], "100-continue")) {
        rest = {};
    }
    while (!rest.empty()) {
        const asio::const_buffer data(rest.data(), rest.size());
        const auto [error, bytes] = co_await writeSome({&data, 1});
        if (error) {
            co_return error;
        }
        rest.remove_prefix(bytes);
    }
    co_return error_code{};
}

asio::awaitable<IoResult> HttpServer::Session::write(Reply& reply,
                                                     std::chrono::milliseconds timeout) {
    if (auto* streamed = std::get_if<StreamedResponse>(&reply.message)) {
        co_return co_await writeStreamed(*streamed, timeout);
    }
    co_return co_await writeMessage(std::get<http::message_generator>(reply.message), timeout);
}

asio::awaitable<IoResult> HttpServer::Session::writeMessage(http::message_generator& message,
                                                            std::chrono::milliseconds timeout) {
    std::size_t total = 0;
    while (!message.is_done()) {
        error_code prepareError;
        const auto buffers = message.prepare(prepareError);
        if (prepareError) {
            co_return IoResult{prepareError, total};
        }
        stream.expires_after(timeout);
        const auto [error, bytes] = co_await writeSome(buffers);
        total += bytes;
        if (error) {
            co_return IoResult{error, total};
        }
        message.consume(bytes);
    }
    co_return IoResult{error_code{}, total};
}

/// Relays a body as it arrives. The next piece is only fetched once the client
/// took the last one, so a slow client slows the source instead of using memory.
/// A failing source ends the response early; the caller must then close, which
/// is how the client learns that the body is incomplete.
asio::awaitable<IoResult> HttpServer::Session::writeStreamed(StreamedResponse& response,
                                                             std::chrono::milliseconds timeout) {
    std::size_t total = 0;
    http::response_serializer<http::buffer_body> serializer(response.head);
    auto& body = response.head.body();
    while (true) {
        std::span<const char> piece;
        try {
            piece = co_await response.body->read();
        } catch (const boost::system::system_error& error) {
            co_return IoResult{error.code(), total};
        }
        body.data = piece.empty() ? nullptr : const_cast<char*>(piece.data());  // Only read.
        body.size = piece.size();
        body.more = !piece.empty();

        while (true) {
            // The headers are one buffer per field; what does not fit follows in
            // the next round.
            std::array<asio::const_buffer, 16> buffers;
            std::size_t count = 0;
            error_code error;
            serializer.next(error, [&](error_code&, const auto& sequence) {
                for (auto it = asio::buffer_sequence_begin(sequence);
                     it != asio::buffer_sequence_end(sequence) && count < buffers.size(); ++it) {
                    buffers[count++] = *it;
                }
            });
            if (error == http::error::need_buffer) {
                break;
            }
            if (error || serializer.is_done()) {
                co_return IoResult{error, total};
            }
            stream.expires_after(timeout);
            const auto [writeError, bytes] =
                co_await writeSome(std::span(buffers).first(count));
            total += bytes;
            if (writeError) {
                co_return IoResult{writeError, total};
            }
            serializer.consume(bytes);
            if (serializer.is_done()) {
                co_return IoResult{error_code{}, total};
            }
        }
        stream.expires_never();
    }
}

/// Keeps a session listed from accept until its coroutine frame is destroyed.
/// Shares ownership of the server, whose session list it must still reach then.
class HttpServer::SessionRegistration {
public:
    SessionRegistration(std::shared_ptr<HttpServer> server, SessionPtr session, std::string client)
        : server_(std::move(server)), session_(std::move(session)), client_(std::move(client)) {
        const std::scoped_lock lock(server_->sessionsMutex_);
        server_->sessions_.insert(session_);
        ++server_->connectionsByClient_[client_];
    }
    ~SessionRegistration() {
        const std::scoped_lock lock(server_->sessionsMutex_);
        server_->sessions_.erase(session_);
        const auto count = server_->connectionsByClient_.find(client_);
        if (--count->second == 0) {
            server_->connectionsByClient_.erase(count);
        }
    }
    SessionRegistration(const SessionRegistration&) = delete;
    SessionRegistration& operator=(const SessionRegistration&) = delete;

    [[nodiscard]] Session& session() const noexcept { return *session_; }

private:
    std::shared_ptr<HttpServer> server_;
    SessionPtr session_;
    std::string client_;
};

std::shared_ptr<HttpServer> HttpServer::create(asio::io_context& context,
                                               common::ServerConfig config, Handler handler,
                                               common::LoggerPtr logger, Observer observer,
                                               TlsContext tls) {
    return std::make_shared<HttpServer>(PrivateTag{}, context, std::move(config),
                                        std::move(handler), std::move(logger), std::move(observer),
                                        std::move(tls));
}

HttpServer::HttpServer(PrivateTag, asio::io_context& context, common::ServerConfig config,
                       Handler handler, common::LoggerPtr logger, Observer observer,
                       TlsContext tls)
    : context_(context),
      config_(std::move(config)),
      handler_(std::move(handler)),
      logger_(std::move(logger)),
      observer_(std::move(observer)),
      tls_(std::move(tls)),
      acceptor_(asio::make_strand(context)) {}

HttpServer::~HttpServer() = default;

void HttpServer::start() {
    const tcp::endpoint endpoint(asio::ip::make_address(config_.address), config_.port);
    acceptor_.open(endpoint.protocol());
#ifndef _WIN32
    // Lets a restart reuse a port in TIME_WAIT. On Windows the same option
    // would let a second process hijack a live port, so it is left off.
    acceptor_.set_option(asio::socket_base::reuse_address(true));
#endif
    acceptor_.bind(endpoint);
    acceptor_.listen(asio::socket_base::max_listen_connections);
    port_ = acceptor_.local_endpoint().port();

    // The completion handler owns a reference, keeping `this` valid in the loop.
    asio::co_spawn(acceptor_.get_executor(), acceptLoop(),
                   [self = shared_from_this()](const std::exception_ptr& error) {
                       if (error) {
                           self->logger_->critical("accept loop terminated unexpectedly");
                       }
                   });
    logger_->info("listening on {}://{}:{}", tls_ ? "https" : "http", config_.address, port_);
}

std::size_t HttpServer::activeConnections() const {
    const std::scoped_lock lock(sessionsMutex_);
    return sessions_.size();
}

bool HttpServer::hasRoomFor(const std::string& client) const {
    const std::scoped_lock lock(sessionsMutex_);
    if (sessions_.size() >= config_.maxConnections) {
        return false;
    }
    const auto count = connectionsByClient_.find(client);
    return config_.maxConnectionsPerClient == 0 || count == connectionsByClient_.end() ||
           count->second < config_.maxConnectionsPerClient;
}

asio::awaitable<void> HttpServer::acceptLoop() {
    asio::steady_timer retryTimer(co_await asio::this_coro::executor);
    while (!stopping_) {
        auto [error, socket] =
            co_await acceptor_.async_accept(asio::make_strand(context_), kNoThrow);
        if (stopping_ || error == asio::error::operation_aborted) {
            co_return;
        }
        if (error) {
            // Typically descriptor exhaustion: back off instead of spinning.
            logger_->warn("accept failed: {}", error.message());
            retryTimer.expires_after(kAcceptRetryDelay);
            co_await retryTimer.async_wait(kNoThrow);
            continue;
        }
        error_code ignored;
        auto client = clientKey(socket.remote_endpoint(ignored).address());
        if (!hasRoomFor(client)) {
            logger_->debug("connection limit reached, refusing client");
            continue;  // The socket closes as it goes out of scope.
        }
        socket.set_option(tcp::no_delay(true), ignored);
        const auto executor = socket.get_executor();
        auto registration = std::make_unique<SessionRegistration>(
            shared_from_this(), std::make_shared<Session>(std::move(socket), tls_.get()),
            std::move(client));
        asio::co_spawn(executor, serve(std::move(registration)),
                       [self = shared_from_this()](const std::exception_ptr& failure) {
                           if (!failure) {
                               return;
                           }
                           try {
                               std::rethrow_exception(failure);
                           } catch (const std::exception& e) {
                               self->logger_->error("session failed: {}", e.what());
                           }
                       });
    }
}

asio::awaitable<void> HttpServer::serve(std::unique_ptr<SessionRegistration> registration) {
    Session& session = registration->session();
    error_code endpointError;
    const RequestContext context{session.stream.socket().remote_endpoint(endpointError),
                                 session.tls.has_value()};
    if (endpointError) {
        co_return;  // The client left before we got here.
    }

    if (session.tls) {
        session.stream.expires_after(config_.requestTimeout);
        const auto [handshakeError] =
            co_await session.tls->async_handshake(asio::ssl::stream_base::server, kNoThrow);
        if (handshakeError) {
            logger_->debug("TLS handshake with {} failed: {}", context.remote.address().to_string(),
                           handshakeError.message());
            co_return;
        }
        co_await serveRequests(session, context);
        // Tells the client that the end is genuine and not an attacker's cut.
        session.stream.expires_after(kLingerTimeout);
        co_await session.tls->async_shutdown(kNoThrow);
    } else {
        co_await serveRequests(session, context);
    }

    error_code ignored;
    session.stream.socket().shutdown(tcp::socket::shutdown_send, ignored);
}

asio::awaitable<void> HttpServer::serveRequests(Session& session, const RequestContext& context) {
    auto& stream = session.stream;
    auto& buffer = session.buffer;
    while (true) {
        // Set `idle` before testing `stopping_`: shutdown() sets the flag first
        // and then posts to this strand, so one of the two always notices.
        session.idle = true;
        if (stopping_) {
            break;
        }

        // Waiting for a request and receiving one have separate deadlines, so a
        // client trickling bytes (slowloris) cannot use the longer idle one.
        if (buffer.size() == 0) {
            stream.expires_after(config_.idleTimeout);
            const auto [error, bytes] =
                co_await session.readSome(buffer.prepare(kFirstReadBytes));
            if (error) {
                break;
            }
            buffer.commit(bytes);
        }
        session.idle = false;

        RequestParser parser;
        parser.header_limit(config_.maxHeaderBytes);
        parser.body_limit(config_.maxBodyBytes);
        stream.expires_after(config_.requestTimeout);
        if (const auto readError = co_await session.read(parser)) {
            if (const auto status = statusForReadError(readError)) {
                logger_->debug("rejected request from {}: {}", context.remote.address().to_string(),
                               readError.message());
                co_await reject(session, *status);
            }
            break;
        }

        Request request = parser.release();
        if (!hasValidHost(request)) {
            co_await reject(session, http::status::bad_request);
            break;
        }
        if (stopping_) {
            request.keep_alive(false);  // Makes the reply announce the close.
        }

        if (upgrade_ && !session.tls && beast::websocket::is_upgrade(request)) {
            stream.expires_never();
            session.idle = true;  // A shutdown need not wait for it to end by itself.
            auto refusal = co_await upgrade_(request, context, stream);
            if (refusal) {
                static_cast<void>(co_await session.write(*refusal, config_.writeTimeout));
            }
            break;
        }

        const auto started = Clock::now();
        stream.expires_never();
        Reply reply = co_await respond(request, context);
        const unsigned status = reply.status;
        const bool keepAlive = reply.keepAlive();
        const std::string cacheResult = std::move(reply.cacheResult);

        const auto [writeError, written] = co_await session.write(reply, config_.writeTimeout);
        const std::chrono::duration<double, std::milli> elapsed = Clock::now() - started;
        if (observer_) {
            observer_({request, context, status, written, elapsed, cacheResult});
        }
        // Health probes and monitoring come all the time and would drown everything else.
        const auto path = pathOf(request.target());
        const bool routine = status == 200 && (path == "/health" || path == "/metrics" ||
                                               path.starts_with("/cdn/"));
        logger_->log(common::kAccessLog, routine ? spdlog::level::debug : spdlog::level::info,
                     "{} {} {} {} {}B {:.3f}ms", context.remote.address().to_string(),
                     std::string_view{request.method_string()},
                     std::string_view{request.target()}, status, written, elapsed.count());
        if (writeError) {
            logger_->debug("response for {} cut short: {}", std::string_view{request.target()},
                           writeError.message());
        }
        if (writeError || !keepAlive) {
            break;
        }
    }
}

asio::awaitable<Reply> HttpServer::respond(const Request& request, const RequestContext& context) {
    try {
        co_return co_await handler_(request, context);
    } catch (const std::exception& error) {
        // Logged in full, but the client learns nothing about internals.
        logger_->error("handler failed for {}: {}", std::string_view{request.target()},
                       error.what());
    }
    co_return makeErrorReply(request, http::status::internal_server_error,
                             "internal server error");
}

asio::awaitable<void> HttpServer::reject(Session& session, http::status status) {
    Request placeholder;
    placeholder.version(11);
    placeholder.keep_alive(false);
    Reply reply = makeErrorReply(placeholder, status, std::string{http::obsolete_reason(status)});

    const auto [writeError, written] = co_await session.write(reply, config_.writeTimeout);
    if (writeError) {
        co_return;
    }

    // Closing with unread input makes TCP send a reset, which can destroy the
    // reply before the client reads it. Discard a bounded amount first.
    error_code ignored;
    if (!session.tls) {  // TLS still has to send its own closing message.
        session.stream.socket().shutdown(tcp::socket::shutdown_send, ignored);
    }
    session.stream.expires_after(kLingerTimeout);
    std::array<char, 4096> discard{};
    for (std::size_t total = 0; total < kLingerBytes;) {
        const auto [error, bytes] = co_await session.readSome(asio::buffer(discard));
        if (error) {
            break;
        }
        total += bytes;
    }
}

void HttpServer::closeSessions(bool onlyIdle) {
    const std::scoped_lock lock(sessionsMutex_);
    for (const auto& session : sessions_) {
        asio::post(session->stream.get_executor(), [session, onlyIdle] {
            if (!onlyIdle || session->idle) {
                session->stream.close();
            }
        });
    }
}

asio::awaitable<void> HttpServer::shutdown() {
    const auto self = shared_from_this();
    if (stopping_.exchange(true)) {
        co_return;
    }
    logger_->info("shutting down, {} open connection(s)", activeConnections());
    asio::post(acceptor_.get_executor(), [self] {
        error_code ignored;
        self->acceptor_.close(ignored);
    });
    closeSessions(true);

    asio::steady_timer timer(co_await asio::this_coro::executor);
    const auto deadline = Clock::now() + config_.drainTimeout;
    while (activeConnections() > 0 && Clock::now() < deadline) {
        timer.expires_after(kDrainPollInterval);
        co_await timer.async_wait(asio::use_awaitable);
    }
    if (const auto remaining = activeConnections(); remaining > 0) {
        logger_->warn("drain timeout reached, closing {} connection(s)", remaining);
        closeSessions(false);
    }
}

}  // namespace cdn::network
