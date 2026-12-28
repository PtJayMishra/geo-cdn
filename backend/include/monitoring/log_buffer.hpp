#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <variant>

#include <nlohmann/json_fwd.hpp>
#include <spdlog/common.h>

#include "network/http_reply.hpp"

namespace cdn::monitoring {

struct AccessRecord {
    std::chrono::system_clock::time_point at;
    std::string client;
    std::string method;
    std::string url;  ///< Host and path, without the scheme.
    unsigned status = 0;
    std::size_t bytes = 0;
    double milliseconds = 0;
    std::string cacheResult;  ///< X-Cache value, or "" if there was none.
};

struct EventRecord {
    std::chrono::system_clock::time_point at;
    std::string level;     ///< info, warning, error or critical
    std::string category;  ///< origin, cache, edge or server
    std::string message;
};

/// The latest log entries of this node, for the API server to collect. When it is
/// full the oldest are dropped, so logging never waits for anyone. Thread-safe.
class LogBuffer {
public:
    explicit LogBuffer(std::size_t capacity = 10'000);

    void add(AccessRecord record);
    void add(EventRecord record);

    /// Entries after number `after`, oldest first. Numbers start at 1 whenever the
    /// node starts, which also changes start_id; if `startId` is not the current one,
    /// `after` belongs to an earlier run and is ignored. "lost" is how many entries
    /// were dropped before they could be collected.
    [[nodiscard]] nlohmann::json collect(std::int64_t startId, std::uint64_t after,
                                         std::size_t limit) const;

private:
    using Record = std::variant<AccessRecord, EventRecord>;
    void append(Record record);

    const std::size_t capacity_;
    const std::int64_t startId_;
    mutable std::mutex mutex_;
    std::deque<Record> records_;
    std::uint64_t last_ = 0;  ///< Number of the newest record.
};

/// Passes everything the logger prints, except access lines, to `buffer`.
[[nodiscard]] spdlog::sink_ptr makeLogBufferSink(std::shared_ptr<LogBuffer> buffer);

/// GET /cdn/logs?start=<start_id>&after=<number>&limit=<1 to 5000>
[[nodiscard]] network::Handler makeLogsHandler(std::shared_ptr<const LogBuffer> buffer);

}  // namespace cdn::monitoring
