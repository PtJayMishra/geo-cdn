#pragma once

#include <cstddef>
#include <thread>
#include <vector>

#include <boost/asio/executor_work_guard.hpp>
#include <boost/asio/io_context.hpp>

#include "common/logger.hpp"

namespace cdn::network {

/// Fixed set of threads that all run one io_context. Work is never blocking,
/// so a few threads serve many connections.
class IoThreadPool {
public:
    IoThreadPool(std::size_t threadCount, common::LoggerPtr logger);
    ~IoThreadPool();

    IoThreadPool(const IoThreadPool&) = delete;
    IoThreadPool& operator=(const IoThreadPool&) = delete;

    [[nodiscard]] boost::asio::io_context& context() noexcept { return context_; }

    /// Abandons outstanding work and makes the threads return. Thread-safe.
    void stop();

    /// Blocks until every thread has returned. Call from the owning thread.
    void join();

private:
    void run();

    common::LoggerPtr logger_;
    boost::asio::io_context context_;
    boost::asio::executor_work_guard<boost::asio::io_context::executor_type> workGuard_;
    std::vector<std::jthread> threads_;
};

}  // namespace cdn::network
