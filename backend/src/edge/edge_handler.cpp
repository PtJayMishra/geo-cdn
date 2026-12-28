#include "edge/edge_handler.hpp"

#include <exception>
#include <mutex>
#include <optional>
#include <span>
#include <string_view>
#include <utility>
#include <variant>

#include <boost/beast/core/error.hpp>
#include <boost/beast/http/empty_body.hpp>
#include <boost/system/system_error.hpp>

#include "cache/cache_policy.hpp"
#include "cache/compression.hpp"
#include "cache/lru_cache.hpp"
#include "cache/single_flight.hpp"
#include "common/log_category.hpp"
#include "network/conditional.hpp"
#include "network/forwarding.hpp"
#include "network/range.hpp"

namespace cdn::edge {
namespace {

namespace asio = boost::asio;
namespace http = network::http;
using boost::system::system_error;
using cache::CacheEntry;
using cache::EntryPtr;
using network::Reply;
using network::Request;
using network::RequestContext;

constexpr std::string_view kCacheHeader = "X-Cache";

/// Sends a cached body, or a part of it, straight from the cache's memory.
class CachedBody final : public network::BodySource {
public:
    CachedBody(EntryPtr entry, std::span<const char> part)
        : entry_(std::move(entry)), part_(part) {}

    asio::awaitable<std::span<const char>> read() override {
        co_return std::exchange(part_, {});
    }

private:
    EntryPtr entry_;  ///< Keeps the bytes of `part_` alive.
    std::span<const char> part_;
};

/// Bytes already received, followed by the rest of the body they came from.
class ResumedBody final : public network::BodySource {
public:
    ResumedBody(std::string received, std::unique_ptr<network::BodySource> rest)
        : received_(std::move(received)), rest_(std::move(rest)) {}

    asio::awaitable<std::span<const char>> read() override {
        if (!std::exchange(sent_, true)) {
            co_return std::span<const char>(received_);
        }
        std::string{}.swap(received_);  // No longer needed.
        co_return co_await rest_->read();
    }

private:
    std::string received_;
    std::unique_ptr<network::BodySource> rest_;
    bool sent_ = false;
};

/// What a fetch produced, in a form that every waiting request can use.
struct Outcome {
    EntryPtr entry;                       ///< Null if the response cannot be shared.
    std::string_view state;               ///< X-Cache value to go with the entry.
    std::optional<http::status> failure;  ///< Set if the origin gave no response.
};

struct Fetched {
    Outcome outcome;
    /// The response itself, when only the request that fetched it may have it.
    std::optional<Reply> reply;
};

class EdgeHandler {
public:
    EdgeHandler(const std::string& name, std::shared_ptr<EdgeControl> control,
                std::shared_ptr<cache::CacheStore> store, std::shared_ptr<EdgeStats> stats,
                common::LoggerPtr logger)
        : via_("1.1 " + name),
          control_(std::move(control)),
          store_(std::move(store)),
          stats_(std::move(stats)),
          logger_(std::move(logger)) {}

    asio::awaitable<Reply> handle(const Request& request, const RequestContext& context) {
        // Both would mean something other than fetching a resource.
        if (request.method() == http::verb::connect || request.method() == http::verb::trace) {
            co_return network::makeErrorReply(request, http::status::not_implemented,
                                              "method not supported");
        }
        // An absolute URL here could disagree with the Host header.
        if (!request.target().starts_with('/')) {
            co_return network::makeErrorReply(request, http::status::bad_request, "invalid path");
        }

        const std::string key = cache::cacheKey(request);
        const bool isGet = request.method() == http::verb::get;
        if (!isGet && request.method() != http::verb::head) {
            Reply reply = co_await passThrough(request, context, "BYPASS");
            if (reply.status < 400) {
                store_->remove(key);  // The request probably changed the resource.
            }
            co_return reply;
        }
        const auto current = control_->snapshot();
        const auto* const rule = current->ruleFor(request.target());
        // Answers to the others depend on more than the cache key.
        if ((rule && rule->bypass) || !request.body().empty() || request.count(http::field::authorization) > 0 ||
            request.count(http::field::if_match) > 0 ||
            request.count(http::field::if_unmodified_since) > 0) {
            co_return co_await passThrough(request, context, "BYPASS");
        }

        EntryPtr entry = co_await store_->find(key);
        if (isFreshFor(entry, request)) {
            co_return serve(request, std::move(entry), "HIT");
        }
        // The first brings no body to store. For the second, fetching the whole
        // body first would only repeat what an earlier request found out.
        if (!isGet || (wantsRange(request) && isKnownUncacheable(key))) {
            co_return co_await passThrough(request, context, "MISS");
        }

        if (auto flight = flights_.join(key)) {
            const Outcome outcome = co_await flights_.wait(std::move(flight));
            if (outcome.failure) {
                co_return failureReply(request, *outcome.failure);
            }
            if (outcome.entry && cache::matchesVary(*outcome.entry, request)) {
                co_return serve(request, outcome.entry, outcome.state);
            }
            co_return co_await passThrough(request, context, "MISS");
        }
        co_return co_await lead(request, context, key, std::move(entry));
    }

private:
    static bool wantsRange(const Request& request) {
        return request.count(http::field::range) > 0;
    }

    bool isKnownUncacheable(const std::string& key) {
        const auto current = control_->snapshot();
        const std::scoped_lock lock(uncacheableMutex_);
        if (uncacheableUnder_ != current) {
            uncacheableUnder_ = current;  // Other rules, so all of it may be wrong now.
            uncacheable_.clear();
        }
        return uncacheable_.get(key) != nullptr;
    }

    void noteCacheable(const std::string& key, bool cacheable) {
        const std::scoped_lock lock(uncacheableMutex_);
        if (cacheable) {
            uncacheable_.erase(key);
        } else {
            uncacheable_.put(key, {}, 1);
        }
    }

    static bool isFreshFor(const EntryPtr& entry, const Request& request) {
        return entry && entry->isFresh(cache::currentTime()) && cache::matchesVary(*entry, request);
    }

    /// Fetches on behalf of every request waiting for `key`.
    asio::awaitable<Reply> lead(const Request& request, const RequestContext& context,
                                const std::string& key, EntryPtr old) {
        // Another fetch may have ended between the lookup and taking the lead.
        if (auto latest = store_->findInMemory(key)) {
            old = std::move(latest);
        }
        if (isFreshFor(old, request)) {
            flights_.finish(key, {old, "HIT", {}});
            co_return serve(request, std::move(old), "HIT");
        }
        if (old && !cache::matchesVary(*old, request)) {
            old = nullptr;  // Describes another variant; cannot be revalidated.
        }

        std::optional<Fetched> fetched;
        std::exception_ptr unexpected;
        try {
            fetched.emplace(co_await fetch(request, context, key, old));
        } catch (...) {
            unexpected = std::current_exception();
        }
        // Always reached, or later requests for this key would wait forever.
        flights_.finish(key, fetched ? fetched->outcome : Outcome{});
        if (unexpected) {
            std::rethrow_exception(unexpected);
        }
        if (fetched->reply) {
            co_return std::move(*fetched->reply);
        }
        if (fetched->outcome.failure) {
            co_return failureReply(request, *fetched->outcome.failure);
        }
        if (!fetched->outcome.entry) {
            co_return co_await passThrough(request, context, "MISS");
        }
        co_return serve(request, fetched->outcome.entry, fetched->outcome.state);
    }

    asio::awaitable<Fetched> fetch(const Request& request, const RequestContext& context,
                                   const std::string& key, const EntryPtr& old) {
        Request forwarded = network::makeForwardedRequest(request, context, via_);
        // The client's conditions are checked here, against what is stored.
        forwarded.erase(http::field::if_none_match);
        forwarded.erase(http::field::if_modified_since);
        // The cache needs the whole, uncompressed body to make every form of it.
        forwarded.erase(http::field::range);
        forwarded.erase(http::field::if_range);
        forwarded.set(http::field::accept_encoding, "identity");
        if (old) {
            copyField(old->head, http::field::etag, forwarded, http::field::if_none_match);
            copyField(old->head, http::field::last_modified, forwarded,
                      http::field::if_modified_since);
        }

        const auto generation = store_->generation();
        Fetched result;
        try {
            ++stats_->originRequests;
            auto response = co_await control_->send(std::move(forwarded));
            const unsigned status = response.head.result_int();
            if (old && status == 304) {
                result.outcome = {renew(request, key, *old, response.head, generation),
                                  "REVALIDATED", {}};
            } else if (status >= 500 && mayServeStale(old)) {
                result.outcome = {old, "STALE", {}};
            } else {
                result = co_await receive(request, key, std::move(response), generation);
            }
        } catch (const system_error& error) {
            const auto failure = describeFailure(request, error);
            if (mayServeStale(old)) {
                result.outcome = {old, "STALE", {}};
            } else {
                result.outcome = {nullptr, "", failure};
            }
        }
        co_return result;
    }

    /// Stores the response if allowed; otherwise prepares it for one client.
    asio::awaitable<Fetched> receive(const Request& request, const std::string& key,
                                     network::UpstreamResponse response,
                                     std::uint64_t generation) {
        const auto now = cache::currentTime();
        const auto current = control_->snapshot();
        const auto maxObjectBytes = current->settings.cache.maxObjectBytes;
        const auto policy = policyFor(request, response.head.result_int(), response.head, now);
        const auto expected = static_cast<std::size_t>(response.contentLength.value_or(0));
        if (!policy.storable || expected > maxObjectBytes) {
            co_return passOn(request, key, std::move(response), true);
        }
        auto memory = store_->memoryBudget().share();
        if (!memory.grow(expected)) {
            co_return passOn(request, key, std::move(response), false);
        }

        std::string body;
        body.reserve(expected);
        while (response.body) {
            const auto piece = co_await response.body->read();
            if (piece.empty()) {
                break;
            }
            body.append(piece.data(), piece.size());
            const bool tooLarge = body.size() > maxObjectBytes;
            if (tooLarge || (!response.contentLength && !memory.grow(piece.size()))) {
                // Only now known not to fit; send what is here, then the rest.
                response.body =
                    std::make_unique<ResumedBody>(std::move(body), std::move(response.body));
                co_return passOn(request, key, std::move(response), tooLarge);
            }
        }

        auto entry = std::make_shared<CacheEntry>();
        entry->url = cache::cacheUrl(request);
        entry->status = response.head.result_int();
        entry->reason = std::string_view{response.head.reason()};
        network::copyEndToEndFields(response.head, entry->head);
        entry->body = std::make_shared<const std::string>(std::move(body));
        entry->vary = cache::varyValues(response.head, request);
        applyPolicy(*entry, policy, now);
        co_await store_->compress(*entry, current->settings.compression);
        if (!memory.grow((entry->gzip ? entry->gzip->size() : 0) +
                         (entry->brotli ? entry->brotli->size() : 0))) {
            entry->gzip = entry->brotli = nullptr;
        }
        entry->memory = std::make_shared<const cache::MemoryBudget::Share>(std::move(memory));
        store_->put(key, entry, generation);
        noteCacheable(key, true);
        co_return Fetched{{std::move(entry), "MISS", {}}, {}};
    }

    /// Hands a response that is not stored to the client that asked for it.
    /// `permanently` tells a response that must not be stored from one for which
    /// there is just no memory at the moment.
    Fetched passOn(const Request& request, const std::string& key,
                   network::UpstreamResponse&& response, bool permanently) {
        if (permanently) {
            store_->remove(key);
            noteCacheable(key, false);
        }
        Fetched result;
        // This is the whole body. For a part, the origin has to be asked again.
        if (!wantsRange(request)) {
            result.reply = makeReply(request, std::move(response), "MISS");
        }
        return result;
    }

    /// The stored response with the headers of a 304 merged in.
    EntryPtr renew(const Request& request, const std::string& key, const CacheEntry& old,
                   const http::response_header<>& notModified, std::uint64_t generation) {
        http::fields updates;
        network::copyEndToEndFields(notModified, updates);
        // These describe the empty 304 itself, or one particular visitor.
        for (const auto name : {http::field::content_length, http::field::content_type,
                                http::field::content_encoding, http::field::content_range,
                                http::field::set_cookie}) {
            updates.erase(name);
        }
        auto entry = std::make_shared<CacheEntry>(old);
        for (const auto& field : updates) {
            entry->head.erase(field.name_string());
        }
        for (const auto& field : updates) {
            entry->head.insert(field.name(), field.name_string(), field.value());
        }
        const auto now = cache::currentTime();
        const auto policy = policyFor(request, entry->status, entry->head, now);
        if (policy.lifetime != old.lifetime || policy.mustRevalidate != old.mustRevalidate) {
            entry->savedAt = {};  // The copy on disk must learn about new rules.
        }
        applyPolicy(*entry, policy, now);
        if (policy.storable) {
            store_->putRenewed(key, entry, generation);
        } else {
            store_->remove(key);
        }
        return entry;
    }

    /// What origin and administrator together say about storing a response.
    [[nodiscard]] cache::Policy policyFor(const Request& request, unsigned status,
                                          const http::fields& head,
                                          std::chrono::sys_seconds now) const {
        const auto current = control_->snapshot();
        const auto* const rule = current->ruleFor(request.target());
        return cache::overridePolicy(cache::evaluatePolicy(status, head, now), status,
                                     rule ? rule->edgeTtl : std::nullopt,
                                     current->settings.defaultTtl);
    }

    static void applyPolicy(CacheEntry& entry, const cache::Policy& policy,
                            std::chrono::sys_seconds now) {
        entry.head.erase(http::field::content_length);
        entry.head.erase(http::field::age);
        entry.storedAt = now;
        entry.initialAge = policy.age;
        entry.lifetime = policy.lifetime;
        entry.mustRevalidate = policy.mustRevalidate;
    }

    [[nodiscard]] bool mayServeStale(const EntryPtr& entry) const {
        const auto limit = std::chrono::floor<std::chrono::seconds>(
            control_->snapshot()->settings.cache.staleIfError);
        return entry && !entry->mustRevalidate &&
               entry->age(cache::currentTime()) < entry->lifetime + limit;
    }

    /// Forwards the request as it is and does not store the response.
    asio::awaitable<Reply> passThrough(const Request& request, const RequestContext& context,
                                       std::string_view state) {
        http::status failure{};
        try {
            ++stats_->originRequests;
            auto response = co_await control_->send(
                network::makeForwardedRequest(request, context, via_));
            co_return makeReply(request, std::move(response), state);
        } catch (const system_error& error) {
            failure = describeFailure(request, error);
        }
        co_return failureReply(request, failure);
    }

    http::status describeFailure(const Request& request, const system_error& error) const {
        ++stats_->originFailures;
        logger_->log(common::kOriginLog, spdlog::level::warn, "origin request for {} failed: {}",
                     std::string_view{request.target()}, error.what());
        return error.code() == boost::beast::error::timeout ? http::status::gateway_timeout
                                                            : http::status::bad_gateway;
    }

    static Reply failureReply(const Request& request, http::status status) {
        return network::makeErrorReply(request, status,
                                       status == http::status::gateway_timeout
                                           ? "origin timed out"
                                           : "origin unavailable");
    }

    static void copyField(const http::fields& from, http::field source, http::fields& to,
                          http::field target) {
        if (const auto it = from.find(source); it != from.end()) {
            to.set(target, it->value());
        }
    }

    template <class Response>
    void fillHead(Response& response, const Request& request, unsigned status,
                  std::string_view reason, const http::fields& fields,
                  std::string_view state) const {
        response.version(request.version());
        response.result(status);
        response.reason(reason);
        network::copyEndToEndFields(fields, response);
        network::appendToList(response, http::field::via, via_);
        response.set(kCacheHeader, state);
        response.keep_alive(request.keep_alive());
    }

    /// 304 for a response with status 200 that the client already has.
    [[nodiscard]] Reply notModifiedReply(const Request& request, const http::fields& fields,
                                         std::string_view state) const {
        http::response<http::empty_body> response;
        fillHead(response, request, 304, "Not Modified", fields, state);
        response.erase(http::field::content_length);
        response.erase(http::field::content_type);
        response.erase(http::field::content_encoding);
        return response;
    }

    [[nodiscard]] Reply serve(const Request& request, EntryPtr stored,
                              std::string_view state) const {
        const CacheEntry& entry = *stored;
        stats_->count(state);
        http::fields fields = entry.head;
        fields.set(http::field::age, std::to_string(entry.age(cache::currentTime()).count()));
        const auto current = control_->snapshot();
        if (const auto* const rule = current->ruleFor(request.target());
            rule && rule->browserTtl && entry.status < 400) {
            // Without Age, or browsers would subtract the time spent in this cache.
            fields.set(http::field::cache_control,
                       "max-age=" + std::to_string(rule->browserTtl->count()));
            fields.erase(http::field::expires);
            fields.erase(http::field::age);
        }
        const std::string* body = entry.body.get();
        if (entry.gzip || entry.brotli) {
            network::appendToList(fields, http::field::vary, "Accept-Encoding");
            const auto encoding =
                wantsRange(request) ? cache::Encoding::Identity : cache::chooseEncoding(request, entry);
            if (encoding != cache::Encoding::Identity) {
                const bool isBrotli = encoding == cache::Encoding::Brotli;
                body = isBrotli ? entry.brotli.get() : entry.gzip.get();
                fields.set(http::field::content_encoding, isBrotli ? "br" : "gzip");
                // The same content, but not the same bytes.
                if (const std::string etag{std::string_view{fields[http::field::etag]}};
                    !etag.empty() && !etag.starts_with("W/")) {
                    fields.set(http::field::etag, "W/" + etag);
                }
            }
        }
        if (entry.status == 200 && network::isNotModified(request, fields)) {
            return notModifiedReply(request, fields, state);
        }
        if (request.method() == http::verb::head) {
            http::response<http::empty_body> response;
            fillHead(response, request, entry.status, entry.reason, fields, state);
            response.content_length(body->size());
            return response;
        }
        network::StreamedResponse response;
        if (entry.status == 200) {
            fields.set(http::field::accept_ranges, "bytes");
            const auto range = network::evaluateRange(request, fields, body->size());
            if (range.kind == network::RangeDecision::Kind::Unsatisfiable) {
                return network::makeUnsatisfiableReply(request, body->size());
            }
            if (range.kind == network::RangeDecision::Kind::Part) {
                fillHead(response.head, request, 206, "Partial Content", fields, state);
                response.head.set(http::field::content_range,
                                  network::contentRange(range, body->size()));
                response.head.content_length(range.length());
                response.body = std::make_unique<CachedBody>(
                    std::move(stored),
                    std::span(*body).subspan(static_cast<std::size_t>(range.first),
                                             static_cast<std::size_t>(range.length())));
                return response;
            }
        }
        fillHead(response.head, request, entry.status, entry.reason, fields, state);
        response.head.content_length(body->size());
        response.body = std::make_unique<CachedBody>(std::move(stored), std::span(*body));
        return response;
    }

    [[nodiscard]] Reply makeReply(const Request& request, network::UpstreamResponse&& upstream,
                                  std::string_view state) const {
        stats_->count(state);
        if (upstream.head.result_int() == 200 && request.method() == http::verb::get &&
            network::isNotModified(request, upstream.head)) {
            return notModifiedReply(request, upstream.head, state);
        }
        upstream.head.set(kCacheHeader, state);
        return network::makeRelayedReply(request, std::move(upstream), via_);
    }

    std::string via_;
    std::shared_ptr<EdgeControl> control_;
    std::shared_ptr<cache::CacheStore> store_;
    std::shared_ptr<EdgeStats> stats_;
    common::LoggerPtr logger_;
    cache::SingleFlight<Outcome> flights_;
    /// Recently seen keys whose responses could not be stored, each of size 1.
    std::mutex uncacheableMutex_;
    std::shared_ptr<const EdgeControl::Snapshot> uncacheableUnder_;
    cache::LruCache<std::monostate> uncacheable_{10'000};
};

}  // namespace

network::Handler makeEdgeHandler(std::string name, std::shared_ptr<EdgeControl> control,
                                 std::shared_ptr<cache::CacheStore> store,
                                 std::shared_ptr<EdgeStats> stats, common::LoggerPtr logger) {
    const auto handler = std::make_shared<EdgeHandler>(name, std::move(control), std::move(store),
                                                       std::move(stats), std::move(logger));
    return [handler](const Request& request, const RequestContext& context) {
        return handler->handle(request, context);
    };
}

}  // namespace cdn::edge
