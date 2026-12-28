#pragma once

#include <chrono>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

struct redisContext;

namespace cdn::database {

/// The few Redis commands that the API server needs. Calls block. If Redis cannot be
/// reached, they throw an api::ApiError with 503. Thread-safe.
class Redis {
public:
    struct Address {
        std::string host = "127.0.0.1";
        std::uint16_t port = 6379;
        std::string password;  ///< Empty: none.
    };

    explicit Redis(Address address);
    ~Redis();

    Redis(const Redis&) = delete;
    Redis& operator=(const Redis&) = delete;

    void set(const std::string& key, const std::string& value, std::chrono::seconds lifetime);
    /// Also starts the lifetime anew if one is given.
    [[nodiscard]] std::optional<std::string> get(const std::string& key,
                                                 std::optional<std::chrono::seconds> lifetime = {});
    void remove(const std::string& key);
    /// Counts up and returns the new value. The lifetime starts with the first.
    std::int64_t increment(const std::string& key, std::chrono::seconds lifetime);
    void decrement(const std::string& key);
    void ping();

private:
    struct Disconnect {
        void operator()(redisContext* context) const;
    };
    using Connection = std::unique_ptr<redisContext, Disconnect>;
    struct Reply {
        std::optional<std::string> text;
        std::int64_t number = 0;
    };

    [[nodiscard]] Connection open() const;
    /// `repeatable`: may be sent again if an idle connection turns out to be dead.
    Reply command(const std::vector<std::string>& words, bool repeatable = true);

    const Address address_;
    std::mutex mutex_;
    std::vector<Connection> idle_;
};

}  // namespace cdn::database
