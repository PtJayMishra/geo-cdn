#include "network/io_thread_pool.hpp"

#include <exception>
#include <utility>

namespace cdn::network {

IoThreadPool::IoThreadPool(std::size_t threadCount, common::LoggerPtr logger)
    : logger_(std::move(logger)),
      context_(static_cast<int>(threadCount)),
      workGuard_(boost::asio::make_work_guard(context_)) {
    threads_.reserve(threadCount);
    try {
        for (std::size_t i = 0; i < threadCount; ++i) {
            threads_.emplace_back([this] { run(); });
        }
    } catch (...) {
        // Threads already started would otherwise block their own join forever.
        context_.stop();
        throw;
    }
}

IoThreadPool::~IoThreadPool() {
    stop();
    join();
}

void IoThreadPool::stop() { context_.stop(); }

void IoThreadPool::join() {
    for (auto& thread : threads_) {
        if (thread.joinable()) {
            thread.join();
        }
    }
}

void IoThreadPool::run() {
    // One faulty completion handler must not take a worker thread down.
    while (true) {
        try {
            context_.run();
            return;
        } catch (const std::exception& error) {
            logger_->error("unhandled exception on I/O thread: {}", error.what());
        }
    }
}

}  // namespace cdn::network
