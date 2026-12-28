#pragma once

#include <cstdint>
#include <optional>

namespace cdn::monitoring {

/// What this process uses. Values the system does not reveal are empty.
struct ProcessUsage {
    std::optional<double> cpuSeconds;  ///< Since the start, on all processors together.
    std::optional<std::uint64_t> memoryBytes;  ///< In physical memory now.
};

[[nodiscard]] ProcessUsage processUsage();

}  // namespace cdn::monitoring
