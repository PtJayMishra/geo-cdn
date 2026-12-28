#pragma once

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>

namespace cdn::monitoring {

/// Counts what a node has answered. Thread-safe and lock-free, because every
/// request passes through here.
class ServerStats {
public:
    /// Upper bounds in seconds; slower responses go into one more bucket.
    static constexpr std::array<double, 14> kBounds{0.0005, 0.001, 0.0025, 0.005, 0.01, 0.025, 0.05,
                                                    0.1,    0.25,  0.5,    1,     2.5,  5,     10};

    struct Snapshot {
        std::array<std::uint64_t, 5> byClass{};  ///< 1xx to 5xx.
        std::array<std::uint64_t, kBounds.size() + 1> buckets{};
        std::uint64_t requests = 0;
        std::uint64_t bytes = 0;
        double seconds = 0;  ///< Sum over all requests.

        /// Estimated time in seconds within which the fraction `q` of all
        /// requests was answered.
        [[nodiscard]] double quantile(double q) const;
    };

    void record(unsigned status, std::size_t bytes, std::chrono::duration<double> elapsed);
    [[nodiscard]] Snapshot snapshot() const;

private:
    std::array<std::atomic<std::uint64_t>, 5> byClass_{};
    std::array<std::atomic<std::uint64_t>, kBounds.size() + 1> buckets_{};
    std::atomic<std::uint64_t> bytes_{0};
    std::atomic<std::uint64_t> nanoseconds_{0};
};

}  // namespace cdn::monitoring
