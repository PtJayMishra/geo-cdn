#pragma once

#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include <boost/asio/as_tuple.hpp>
#include <boost/asio/awaitable.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/use_awaitable.hpp>

namespace cdn::cache {

/// Lets simultaneous requests for one key share a single piece of work. The
/// first caller of join() leads and must call finish(); the others wait().
template <class Result>
class SingleFlight {
    struct Flight {
        bool done = false;
        Result result;
        std::vector<std::shared_ptr<boost::asio::steady_timer>> waiting;
    };

public:
    using FlightPtr = std::shared_ptr<Flight>;

    /// Null means the caller leads.
    [[nodiscard]] FlightPtr join(const std::string& key) {
        const std::scoped_lock lock(mutex_);
        auto& flight = flights_[key];
        if (flight) {
            return flight;
        }
        flight = std::make_shared<Flight>();
        return nullptr;
    }

    void finish(const std::string& key, Result result) {
        const std::scoped_lock lock(mutex_);
        auto node = flights_.extract(key);
        Flight& flight = *node.mapped();
        flight.result = std::move(result);
        flight.done = true;
        for (auto& timer : flight.waiting) {
            // On the waiter's own strand, so never before its wait has begun.
            const auto executor = timer->get_executor();
            boost::asio::post(executor, [timer = std::move(timer)] { timer->cancel(); });
        }
        flight.waiting.clear();
    }

    /// Call from a strand.
    [[nodiscard]] boost::asio::awaitable<Result> wait(FlightPtr flight) {
        auto timer = std::make_shared<boost::asio::steady_timer>(
            co_await boost::asio::this_coro::executor,
            boost::asio::steady_timer::time_point::max());
        {
            const std::scoped_lock lock(mutex_);
            if (flight->done) {
                co_return flight->result;
            }
            flight->waiting.push_back(timer);
        }
        co_await timer->async_wait(boost::asio::as_tuple(boost::asio::use_awaitable));
        const std::scoped_lock lock(mutex_);
        co_return flight->result;
    }

private:
    std::mutex mutex_;
    std::unordered_map<std::string, FlightPtr> flights_;
};

}  // namespace cdn::cache
