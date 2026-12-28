#include "monitoring/log_buffer.hpp"

#include <algorithm>
#include <random>
#include <string_view>
#include <utility>

#include <nlohmann/json.hpp>
#include <spdlog/sinks/base_sink.h>

#include "common/log_category.hpp"
#include "network/query.hpp"

namespace cdn::monitoring {
namespace {

using nlohmann::json;

constexpr std::size_t kMaxTextBytes = 2048;
constexpr std::uint64_t kMaxLimit = 5000;

void shorten(std::string& text) {
    if (text.size() > kMaxTextBytes) {
        text.resize(kMaxTextBytes);
    }
}

std::int64_t randomId() {
    std::random_device random;
    // 53 bits, which every JSON reader represents exactly.
    return static_cast<std::int64_t>((std::uint64_t{random()} << 32 | random()) >> 11);
}

std::int64_t milliseconds(std::chrono::system_clock::time_point at) {
    return std::chrono::duration_cast<std::chrono::milliseconds>(at.time_since_epoch()).count();
}

json describe(const AccessRecord& record) {
    return {{"type", "access"},
            {"at_ms", milliseconds(record.at)},
            {"client", record.client},
            {"method", record.method},
            {"url", record.url},
            {"status", record.status},
            {"sent_bytes", record.bytes},
            {"duration_ms", record.milliseconds},
            {"cache_result", record.cacheResult.empty() ? json(nullptr) : json(record.cacheResult)}};
}

json describe(const EventRecord& record) {
    return {{"type", "event"},
            {"at_ms", milliseconds(record.at)},
            {"level", record.level},
            {"category", record.category},
            {"message", record.message}};
}

class LogBufferSink final : public spdlog::sinks::base_sink<std::mutex> {
public:
    explicit LogBufferSink(std::shared_ptr<LogBuffer> buffer) : buffer_(std::move(buffer)) {}

private:
    void sink_it_(const spdlog::details::log_msg& message) override {
        const std::string_view category =
            message.source.funcname ? message.source.funcname : "server";
        if (category == common::kAccessLog.funcname || message.level < spdlog::level::info) {
            return;
        }
        const auto* const level = message.level == spdlog::level::info    ? "info"
                                  : message.level == spdlog::level::warn  ? "warning"
                                  : message.level == spdlog::level::err ? "error"
                                                                          : "critical";
        buffer_->add(EventRecord{message.time, level, std::string{category},
                                 std::string{message.payload.data(), message.payload.size()}});
    }
    void flush_() override {}

    std::shared_ptr<LogBuffer> buffer_;
};

}  // namespace

LogBuffer::LogBuffer(std::size_t capacity) : capacity_(capacity), startId_(randomId()) {}

void LogBuffer::add(AccessRecord record) {
    shorten(record.url);
    append(std::move(record));
}

void LogBuffer::add(EventRecord record) {
    shorten(record.message);
    append(std::move(record));
}

void LogBuffer::append(Record record) {
    const std::scoped_lock lock(mutex_);
    records_.push_back(std::move(record));
    ++last_;
    if (records_.size() > capacity_) {
        records_.pop_front();
    }
}

json LogBuffer::collect(std::int64_t startId, std::uint64_t after, std::size_t limit) const {
    std::deque<Record> found;
    std::uint64_t next = 0;
    std::uint64_t last = 0;
    {
        const std::scoped_lock lock(mutex_);
        last = last_;
        if (startId != startId_ || after > last) {
            after = 0;
        }
        const auto first = last - records_.size() + 1;
        next = std::max(after + 1, first);
        const auto begin = records_.begin() + static_cast<std::ptrdiff_t>(next - first);
        const auto count = std::min<std::uint64_t>(limit, last + 1 - next);
        found.assign(begin, begin + static_cast<std::ptrdiff_t>(count));
    }
    json entries = json::array();
    auto number = next;
    for (const auto& record : found) {
        auto entry = std::visit([](const auto& r) { return describe(r); }, record);
        entry["seq"] = number++;
        entries.push_back(std::move(entry));
    }
    return {{"start_id", startId_},
            {"last_seq", last},
            {"lost", next - after - 1},
            {"entries", std::move(entries)}};
}

spdlog::sink_ptr makeLogBufferSink(std::shared_ptr<LogBuffer> buffer) {
    return std::make_shared<LogBufferSink>(std::move(buffer));
}

network::Handler makeLogsHandler(std::shared_ptr<const LogBuffer> buffer) {
    return [buffer = std::move(buffer)](
               const network::Request& request,
               const network::RequestContext&) -> boost::asio::awaitable<network::Reply> {
        const network::Query query(request.target());
        const auto start = query.number("start", 0);
        const auto after = query.number("after", 0);
        const auto limit = query.number("limit", 1000);
        if (!start || !after || !limit || *limit < 1 || *limit > kMaxLimit) {
            co_return network::makeErrorReply(request, network::http::status::bad_request,
                                              "start, after and limit (1 to 5000) must be numbers");
        }
        co_return network::makeJsonReply(
            request, network::http::status::ok,
            buffer->collect(static_cast<std::int64_t>(*start), *after,
                            static_cast<std::size_t>(*limit)));
    };
}

}  // namespace cdn::monitoring
