#include "network/endpoint_dispatcher.hpp"

#include <boost/asio/co_spawn.hpp>
#include <boost/asio/detached.hpp>
#include <boost/asio/io_context.hpp>
#include <gtest/gtest.h>

namespace cdn::network {
namespace {

Handler replying(http::status status) {
    return [status](const Request& request, const RequestContext&) -> boost::asio::awaitable<Reply> {
        co_return makeErrorReply(request, status, "test");
    };
}

unsigned statusOf(const EndpointDispatcher& dispatcher, http::verb method, std::string_view target) {
    const Request request{method, target, 11};
    const RequestContext context;
    boost::asio::io_context io;
    unsigned status = 0;
    boost::asio::co_spawn(
        io,
        [&]() -> boost::asio::awaitable<void> {
            status = (co_await dispatcher.dispatch(request, context)).status;
        },
        boost::asio::detached);
    io.run();
    return status;
}

TEST(EndpointDispatcherTest, MatchesMethodAndPathIgnoringQuery) {
    EndpointDispatcher dispatcher;
    dispatcher.add(http::verb::get, "/a", replying(http::status::ok));
    dispatcher.add(http::verb::post, "/a", replying(http::status::created));
    EXPECT_EQ(statusOf(dispatcher, http::verb::get, "/a"), 200U);
    EXPECT_EQ(statusOf(dispatcher, http::verb::get, "/a?x=1"), 200U);
    EXPECT_EQ(statusOf(dispatcher, http::verb::head, "/a"), 200U);
    EXPECT_EQ(statusOf(dispatcher, http::verb::post, "/a"), 201U);
    EXPECT_EQ(statusOf(dispatcher, http::verb::delete_, "/a"), 405U);
}

TEST(EndpointDispatcherTest, UnmatchedPathsUseFallback) {
    EndpointDispatcher dispatcher;
    dispatcher.add(http::verb::get, "/a", replying(http::status::ok));
    EXPECT_EQ(statusOf(dispatcher, http::verb::get, "/a/"), 404U);
    dispatcher.setFallback(replying(http::status::accepted));
    EXPECT_EQ(statusOf(dispatcher, http::verb::get, "/b"), 202U);
}

}  // namespace
}  // namespace cdn::network
