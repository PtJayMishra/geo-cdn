#include "monitoring/server_stats.hpp"

#include <algorithm>

namespace cdn::monitoring {

void ServerStats::record(unsigned status, std::size_t bytes,
                         std::chrono::duration<double> elapsed) {
    constexpr auto relaxed = std::memory_order_relaxed;
    byClass_[std::clamp(status / 100, 1U, 5U) - 1].fetch_add(1, relaxed);
    const auto bucket = std::ranges::lower_bound(kBounds, elapsed.count()) - kBounds.begin();
    buckets_[static_cast<std::size_t>(bucket)].fetch_add(1, relaxed);
    bytes_.fetch_add(bytes, relaxed);
    nanoseconds_.fetch_add(
        static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(elapsed).count()),
        relaxed);
}

ServerStats::Snapshot ServerStats::snapshot() const {
    Snapshot result;
    std::ranges::transform(byClass_, result.byClass.begin(), [](const auto& n) { return n.load(); });
    std::ranges::transform(buckets_, result.buckets.begin(), [](const auto& n) { return n.load(); });
    // Summed from the buckets, so that the two always agree.
    for (const auto count : result.buckets) {
        result.requests += count;
    }
    result.bytes = bytes_;
    result.seconds = static_cast<double>(nanoseconds_.load()) / 1e9;
    return result;
}

double ServerStats::Snapshot::quantile(double q) const {
    const double rank = q * static_cast<double>(requests);
    double below = 0;
    for (std::size_t i = 0; i < kBounds.size(); ++i) {
        const auto inside = static_cast<double>(buckets[i]);
        if (inside > 0 && below + inside >= rank) {
            const double low = i == 0 ? 0 : kBounds[i - 1];
            return low + (kBounds[i] - low) * (rank - below) / inside;
        }
        below += inside;
    }
    return requests == 0 ? 0 : kBounds.back();
}

}  // namespace cdn::monitoring
