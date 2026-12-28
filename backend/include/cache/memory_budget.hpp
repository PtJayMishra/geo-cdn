#pragma once

#include <atomic>
#include <cstddef>
#include <memory>
#include <utility>

namespace cdn::cache {

/// Limits the memory taken by response bodies, no matter whether they are being
/// received, are stored, wait to be written to disk, or are being sent to a slow
/// client. Without it, requests for many different URLs at once could use up all
/// memory, however small the cache is. Thread-safe.
class MemoryBudget {
    struct State {
        explicit State(std::size_t bytes) : limit(bytes) {}
        std::atomic<std::size_t> limit;
        std::atomic<std::size_t> used{0};
    };

public:
    /// Part of the budget, given back on destruction. Has a single owner.
    class Share {
    public:
        Share(Share&& other) noexcept
            : state_(std::move(other.state_)), bytes_(std::exchange(other.bytes_, 0)) {}
        Share& operator=(Share&&) = delete;
        ~Share() {
            if (state_) {
                state_->used -= bytes_;
            }
        }

        /// Takes `bytes` more, or returns false if that much is not available.
        [[nodiscard]] bool grow(std::size_t bytes) {
            if (state_->used.fetch_add(bytes) + bytes > state_->limit) {
                state_->used -= bytes;
                return false;
            }
            bytes_ += bytes;
            return true;
        }

    private:
        friend class MemoryBudget;
        explicit Share(std::shared_ptr<State> state) : state_(std::move(state)) {}

        std::shared_ptr<State> state_;  ///< Shares may outlive the budget.
        std::size_t bytes_ = 0;
    };

    explicit MemoryBudget(std::size_t limit) : state_(std::make_shared<State>(limit)) {}

    /// A share of nothing yet.
    [[nodiscard]] Share share() const { return Share(state_); }
    /// Shares that exist stay as they are, even if they exceed the new limit.
    void setLimit(std::size_t bytes) { state_->limit = bytes; }
    [[nodiscard]] std::size_t used() const noexcept { return state_->used; }

private:
    std::shared_ptr<State> state_;
};

}  // namespace cdn::cache
