#include "database/redis.hpp"

#include <stdexcept>
#include <utility>

#include <hiredis/hiredis.h>

#include "api/error.hpp"

namespace cdn::database {
namespace {

constexpr timeval kTimeout{2, 0};

struct FreeReply {
    void operator()(redisReply* reply) const { freeReplyObject(reply); }
};
using ReplyPtr = std::unique_ptr<redisReply, FreeReply>;

ReplyPtr send(redisContext& context, const std::vector<std::string>& words) {
    std::vector<const char*> texts;
    std::vector<std::size_t> sizes;
    for (const auto& word : words) {
        texts.push_back(word.data());
        sizes.push_back(word.size());
    }
    return ReplyPtr(static_cast<redisReply*>(redisCommandArgv(
        &context, static_cast<int>(words.size()), texts.data(), sizes.data())));
}

}  // namespace

void Redis::Disconnect::operator()(redisContext* context) const { redisFree(context); }

Redis::Redis(Address address) : address_(std::move(address)) {}
Redis::~Redis() = default;

Redis::Connection Redis::open() const {
    Connection connection(
        redisConnectWithTimeout(address_.host.c_str(), address_.port, kTimeout));
    if (!connection || connection->err != 0) {
        return nullptr;
    }
    redisSetTimeout(connection.get(), kTimeout);
    if (!address_.password.empty()) {
        const auto reply = send(*connection, {"AUTH", address_.password});
        if (!reply || reply->type == REDIS_REPLY_ERROR) {
            return nullptr;
        }
    }
    return connection;
}

Redis::Reply Redis::command(const std::vector<std::string>& words, bool repeatable) {
    while (true) {
        Connection connection;
        {
            const std::scoped_lock lock(mutex_);
            if (!idle_.empty()) {
                connection = std::move(idle_.back());
                idle_.pop_back();
            }
        }
        const bool reused = connection != nullptr;
        if (!connection && !(connection = open())) {
            throw api::unavailable("the session store cannot be reached");
        }
        const auto reply = send(*connection, words);
        if (!reply) {
            if (reused && repeatable) {
                continue;  // Redis has probably been restarted; try the next one.
            }
            throw api::unavailable("the session store does not answer");
        }
        if (reply->type == REDIS_REPLY_ERROR) {
            throw std::runtime_error("Redis: " + std::string(reply->str, reply->len));
        }
        Reply result;
        if (reply->type == REDIS_REPLY_STRING || reply->type == REDIS_REPLY_STATUS) {
            result.text.emplace(reply->str, reply->len);
        }
        result.number = reply->integer;
        const std::scoped_lock lock(mutex_);
        idle_.push_back(std::move(connection));
        return result;
    }
}

void Redis::set(const std::string& key, const std::string& value, std::chrono::seconds lifetime) {
    command({"SET", key, value, "EX", std::to_string(lifetime.count())});
}

std::optional<std::string> Redis::get(const std::string& key,
                                      std::optional<std::chrono::seconds> lifetime) {
    return lifetime ? command({"GETEX", key, "EX", std::to_string(lifetime->count())}).text
                    : command({"GET", key}).text;
}

void Redis::remove(const std::string& key) { command({"DEL", key}); }

std::int64_t Redis::increment(const std::string& key, std::chrono::seconds lifetime) {
    const auto value = command({"INCR", key}, false).number;
    command({"EXPIRE", key, std::to_string(lifetime.count()), "NX"});
    return value;
}

void Redis::decrement(const std::string& key) { command({"DECR", key}, false); }

void Redis::ping() { command({"PING"}); }

}  // namespace cdn::database
