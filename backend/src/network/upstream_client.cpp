#include "network/upstream_client.hpp"

#include <algorithm>
#include <span>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include <boost/asio/as_tuple.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/detached.hpp>
#include <boost/asio/experimental/awaitable_operators.hpp>
#include <boost/asio/experimental/concurrent_channel.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/strand.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/beast/core/flat_buffer.hpp>
#include <boost/beast/core/tcp_stream.hpp>
#include <boost/beast/http.hpp>

namespace cdn::network {

namespace asio = boost::asio;
namespace beast = boost::beast;
using tcp = asio::ip::tcp;
using boost::system::error_code;
using boost::system::system_error;
using Clock = std::chrono::steady_clock;
using Parser = http::response_parser<http::buffer_body>;

namespace {

constexpr auto kNoThrow = asio::as_tuple(asio::use_awaitable);
constexpr std::size_t kPieceBytes = 64 * 1024;
constexpr std::uint32_t kMaxHeaderBytes = 64 * 1024;
constexpr int kMaxInterimResponses = 8;
/// A server that moves to another address is found again after about this time.
constexpr std::chrono::seconds kLookupInterval{1};

std::vector<tcp::endpoint> workingFirst(std::vector<tcp::endpoint> all,
                                        const tcp::endpoint& working) {
    if (const auto it = std::ranges::find(all, working); it != all.end()) {
        std::rotate(all.begin(), it, it + 1);
    }
    return all;
}

/// Drops the source location Boost attaches, which would flood log messages.
template <class Error = system_error>
[[noreturn]] void fail(const error_code& error, const char* action) {
    throw Error(error_code(error.value(), error.category()), action);
}

}  // namespace

/// Every connection has its own strand, and all of its I/O runs there: a pooled
/// connection outlives the client session (and strand) that opened it.
struct UpstreamClient::Connection {
    explicit Connection(asio::io_context& context) : stream(asio::make_strand(context)) {}

    beast::tcp_stream stream;
    beast::flat_buffer buffer;
};

/// `error` and `endpoints` may be read once `done` is closed.
struct UpstreamClient::Lookup {
    explicit Lookup(asio::io_context& context) : done(context) {}

    asio::experimental::concurrent_channel<void(error_code)> done;
    error_code error;
    Endpoints endpoints;
};

struct UpstreamClient::Exchange {
    error_code error;
    std::unique_ptr<Parser> parser;
};

class UpstreamClient::ResponseBody final : public BodySource {
public:
    ResponseBody(std::shared_ptr<UpstreamClient> client, std::unique_ptr<Connection> connection,
                 std::unique_ptr<Parser> parser)
        : client_(std::move(client)),
          connection_(std::move(connection)),
          parser_(std::move(parser)),
          piece_(kPieceBytes) {}

    asio::awaitable<std::span<const char>> read() override {
        if (!connection_) {
            co_return std::span<const char>{};
        }
        const std::size_t size = co_await asio::co_spawn(connection_->stream.get_executor(),
                                                         readPiece(), asio::use_awaitable);
        if (parser_->is_done()) {
            auto connection = std::move(connection_);
            if (parser_->keep_alive()) {
                client_->putIdle(std::move(connection));
            }
        }
        co_return std::span<const char>(piece_.data(), size);
    }

private:
    /// Returns as soon as any bytes arrive, so slow streams are not held back.
    asio::awaitable<std::size_t> readPiece() {
        auto& body = parser_->get().body();
        while (!parser_->is_done()) {
            body.data = piece_.data();
            body.size = piece_.size();
            body.more = true;
            connection_->stream.expires_after(client_->config_.readTimeout);
            const auto [error, bytes] = co_await http::async_read_some(
                connection_->stream, connection_->buffer, *parser_, kNoThrow);
            if (error && error != http::error::need_buffer) {
                fail(error, "reading upstream body");
            }
            if (const auto produced = piece_.size() - body.size; produced > 0) {
                co_return produced;
            }
        }
        co_return 0;
    }

    std::shared_ptr<UpstreamClient> client_;
    std::unique_ptr<Connection> connection_;  ///< Null once the body is complete.
    std::unique_ptr<Parser> parser_;
    std::vector<char> piece_;
};

std::shared_ptr<UpstreamClient> UpstreamClient::create(asio::io_context& context,
                                                       common::UpstreamConfig config) {
    return std::make_shared<UpstreamClient>(PrivateTag{}, context, std::move(config));
}

UpstreamClient::UpstreamClient(PrivateTag, asio::io_context& context,
                               common::UpstreamConfig config)
    : context_(context), config_(std::move(config)) {}

UpstreamClient::~UpstreamClient() = default;

asio::awaitable<UpstreamResponse> UpstreamClient::send(Request request) {
    // The upstream may close an idle connection just as we reuse it. Only a
    // request that is safe to repeat can take that chance.
    const bool repeatable =
        request.method() == http::verb::get || request.method() == http::verb::head;
    if (auto reused = repeatable ? takeIdle() : nullptr) {
        Exchange result = co_await asio::co_spawn(
            reused->stream.get_executor(), exchange(*reused, request), asio::use_awaitable);
        if (!result.error) {
            co_return makeResponse(std::move(reused), std::move(result));
        }
        if (result.error == beast::error::timeout) {
            fail(result.error, "waiting for upstream");
        }
        dropIdle();  // The upstream probably restarted, so the rest are dead too.
    }

    auto connection = std::make_unique<Connection>(context_);
    const auto executor = connection->stream.get_executor();
    co_await asio::co_spawn(executor, connect(*connection), asio::use_awaitable);
    Exchange result =
        co_await asio::co_spawn(executor, exchange(*connection, request), asio::use_awaitable);
    if (result.error) {
        fail(result.error, "waiting for upstream");
    }
    co_return makeResponse(std::move(connection), std::move(result));
}

// A lookup cannot be interrupted, and Asio runs all of them one after another on
// a single thread. Some name servers, such as Docker's, need many seconds to say
// that a name is gone. Hence nobody waits for a lookup who can do without it.
asio::awaitable<UpstreamClient::Endpoints> UpstreamClient::addresses() {
    using namespace asio::experimental::awaitable_operators;
    error_code notAnAddress;
    if (const auto address = asio::ip::make_address(config_.host, notAnAddress); !notAnAddress) {
        co_return Endpoints{{address, config_.port}};
    }
    std::shared_ptr<Lookup> lookup;
    {
        const std::scoped_lock lock(addressMutex_);
        if (!lookup_ && (known_.empty() || Clock::now() - lookedUp_ > kLookupInterval)) {
            lookup_ = std::make_shared<Lookup>(context_);
            asio::co_spawn(asio::make_strand(context_),
                           [self = shared_from_this(), running = lookup_] {
                               return self->lookUp(running);
                           },
                           asio::detached);
        }
        if (!known_.empty()) {
            co_return workingFirst(known_, working_);
        }
        lookup = lookup_;
    }
    asio::steady_timer timer(co_await asio::this_coro::executor, config_.connectTimeout);
    const auto finished =
        co_await (lookup->done.async_receive(kNoThrow) || timer.async_wait(kNoThrow));
    if (finished.index() == 1) {
        fail<ConnectError>(beast::error::timeout, "resolving upstream");
    }
    if (lookup->error) {
        fail<ConnectError>(lookup->error, "resolving upstream");
    }
    co_return lookup->endpoints;  // Never empty without an error.
}

asio::awaitable<void> UpstreamClient::lookUp(std::shared_ptr<Lookup> lookup) {
    tcp::resolver resolver(co_await asio::this_coro::executor);
    const auto [error, results] =
        co_await resolver.async_resolve(config_.host, std::to_string(config_.port), kNoThrow);
    lookup->error = error;
    for (const auto& result : results) {
        lookup->endpoints.push_back(result.endpoint());
    }
    {
        // After a failure the old address is forgotten: it may belong to another
        // server by now.
        const std::scoped_lock lock(addressMutex_);
        known_ = lookup->endpoints;
        lookedUp_ = Clock::now();
        lookup_.reset();
    }
    lookup->done.close();
}

asio::awaitable<void> UpstreamClient::connect(Connection& connection) {
    const auto endpoints = co_await addresses();
    // Each address gets its share of the time. Otherwise one that does not answer,
    // such as an IPv6 address on which nothing listens, would use up all of it.
    const auto share = config_.connectTimeout / static_cast<int>(endpoints.size());
    error_code error;
    for (const auto& endpoint : endpoints) {
        connection.stream.expires_after(share);
        std::tie(error) = co_await connection.stream.async_connect(endpoint, kNoThrow);
        if (!error) {
            const std::scoped_lock lock(addressMutex_);
            working_ = endpoint;
            break;
        }
        connection.stream.close();
    }
    if (error) {
        fail<ConnectError>(error, "connecting to upstream");
    }
    error_code ignored;
    connection.stream.socket().set_option(tcp::no_delay(true), ignored);
}

asio::awaitable<UpstreamClient::Exchange> UpstreamClient::exchange(Connection& connection,
                                                                   const Request& request) const {
    Exchange result;
    connection.buffer.reserve(kPieceBytes);  // Beast sizes its reads by the capacity.
    connection.stream.expires_after(config_.readTimeout);
    const auto [writeError, written] =
        co_await http::async_write(connection.stream, request, kNoThrow);
    if (writeError) {
        result.error = writeError;
        co_return result;
    }

    connection.stream.expires_after(config_.readTimeout);
    for (int i = 0; i < kMaxInterimResponses; ++i) {
        result.parser = std::make_unique<Parser>();
        result.parser->header_limit(kMaxHeaderBytes);
        result.parser->body_limit(boost::none);
        result.parser->skip(request.method() == http::verb::head);
        const auto [readError, bytes] = co_await http::async_read_header(
            connection.stream, connection.buffer, *result.parser, kNoThrow);
        if (readError) {
            result.error = readError;
            co_return result;
        }
        // 1xx responses only announce the real one. 101 would switch protocol,
        // which we never ask for.
        const auto status = result.parser->get().result_int();
        if (status >= 200) {
            co_return result;
        }
        if (status == 101) {
            break;
        }
    }
    result.error = http::error::bad_status;
    co_return result;
}

UpstreamResponse UpstreamClient::makeResponse(std::unique_ptr<Connection> connection,
                                              Exchange exchange) {
    UpstreamResponse response;
    response.head = exchange.parser->get().base();
    if (exchange.parser->is_done()) {
        if (exchange.parser->keep_alive()) {
            putIdle(std::move(connection));
        }
        return response;
    }
    if (const auto length = exchange.parser->content_length()) {
        response.contentLength = *length;
    }
    response.body = std::make_unique<ResponseBody>(shared_from_this(), std::move(connection),
                                                   std::move(exchange.parser));
    return response;
}

std::unique_ptr<UpstreamClient::Connection> UpstreamClient::takeIdle() {
    const std::scoped_lock lock(idleMutex_);
    dropExpired();
    if (idle_.empty()) {
        return nullptr;
    }
    auto connection = std::move(idle_.back().connection);
    idle_.pop_back();
    return connection;
}

void UpstreamClient::putIdle(std::unique_ptr<Connection> connection) {
    // Bytes beyond the response would be taken for the next answer.
    if (connection->buffer.size() > 0) {
        return;
    }
    connection->buffer = {};  // Many may be idle at once, so they give up their memory.
    const std::scoped_lock lock(idleMutex_);
    dropExpired();
    if (idle_.size() < config_.maxIdleConnections) {
        idle_.push_back({std::move(connection), Clock::now()});
    }
}

void UpstreamClient::dropExpired() {
    const auto oldestAllowed = Clock::now() - config_.idleTimeout;
    while (!idle_.empty() && idle_.front().since < oldestAllowed) {
        idle_.pop_front();
    }
}

void UpstreamClient::dropIdle() {
    const std::scoped_lock lock(idleMutex_);
    idle_.clear();
}

}  // namespace cdn::network
