#pragma once

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include <boost/asio/awaitable.hpp>
#include <boost/asio/thread_pool.hpp>

#include "cache/cache_entry.hpp"
#include "cache/disk_cache.hpp"
#include "cache/lru_cache.hpp"
#include "cache/memory_budget.hpp"
#include "common/config.hpp"
#include "common/logger.hpp"

namespace cdn::cache {

struct CacheUsage {
    std::size_t memoryBytes = 0;
    std::size_t memoryEntries = 0;
    std::size_t diskBytes = 0;
    std::size_t diskEntries = 0;
    std::size_t memoryLimit = 0;
    std::size_t diskLimit = 0;  ///< Zero without a disk tier.
};

/// Memory in front of an optional disk tier. Thread-safe. Disk work runs on a
/// thread of its own, in order, so it never holds up network I/O.
class CacheStore {
public:
    CacheStore(const common::CacheConfig& config, common::LoggerPtr logger);
    ~CacheStore();

    CacheStore(const CacheStore&) = delete;
    CacheStore& operator=(const CacheStore&) = delete;

    /// Null if absent, or if there is no memory to load it from disk right now.
    /// The entry may be stale.
    [[nodiscard]] boost::asio::awaitable<EntryPtr> find(std::string key);
    [[nodiscard]] EntryPtr findInMemory(const std::string& key);
    /// Returns at once; the disk copy is written later. `generation` is the value
    /// of generation() from before the response was requested: if anything was
    /// purged since, the response may be outdated and is not stored.
    void put(const std::string& key, std::shared_ptr<CacheEntry> entry, std::uint64_t generation);
    /// The same for an entry that was already stored and whose body the origin has
    /// just confirmed. Rewriting the file every time would wear out the disk, so a
    /// recent copy stays as it is: after a restart it only counts as expired and
    /// is confirmed again.
    void putRenewed(const std::string& key, std::shared_ptr<CacheEntry> entry,
                    std::uint64_t generation);
    void remove(const std::string& key);

    /// Like remove(), but also keeps out responses that are still on their way.
    void purge(const std::string& key);
    /// Everything whose URL, without the host, begins with `path`.
    void purgePath(const std::string& path);
    void purgeAll();
    [[nodiscard]] std::uint64_t generation() const noexcept { return generation_; }

    /// Adds compressed forms of the body on a worker thread, if that is worthwhile
    /// and the worker is not too busy. `entry` must stay alive until then.
    [[nodiscard]] boost::asio::awaitable<void> compress(
        CacheEntry& entry, common::CompressionConfig options = {});

    [[nodiscard]] CacheUsage usage() const;

    /// Up to `limit` entries whose URL begins with `prefix` and comes after `after`,
    /// ordered by URL.
    [[nodiscard]] boost::asio::awaitable<std::vector<ObjectInfo>> list(std::string prefix,
                                                                       std::string after,
                                                                       std::size_t limit);

    /// Every body that is to be stored needs a share of this. It leaves room for
    /// the memory tier, for bodies waiting to be written to disk, and for a few on
    /// their way from the origin or to clients.
    [[nodiscard]] const MemoryBudget& memoryBudget() const noexcept { return budget_; }

    /// Takes over sizes and stale_if_error. If it has to become smaller, what was used
    /// least recently goes first.
    void configure(const common::CacheConfig& config);

    /// Finishes pending work, but gives up on saving entries to disk after two
    /// seconds: they can be fetched again. Call while the io_context that find() and
    /// compress() were awaited on still exists; nothing may be stored afterwards.
    void close();

private:
    void store(const std::string& key, EntryPtr entry, std::uint64_t generation, bool save);
    [[nodiscard]] boost::asio::awaitable<EntryPtr> loadFromDisk(std::string key,
                                                                std::uint64_t generation);

    common::LoggerPtr logger_;
    std::atomic<std::chrono::milliseconds> resaveAfter_;
    std::atomic<std::size_t> memoryLimit_;
    std::atomic<std::size_t> diskLimit_;
    MemoryBudget budget_;
    mutable std::mutex memoryMutex_;
    LruCache<EntryPtr> memory_;
    std::optional<DiskCache> disk_;
    std::atomic<std::uint64_t> generation_{0};  ///< Changed under memoryMutex_ only.
    std::atomic<std::size_t> pendingBytes_{0};
    std::atomic<std::size_t> uncompressedBytes_{0};  ///< Waiting for the worker.
    std::atomic<std::chrono::steady_clock::time_point> saveUntil_{
        std::chrono::steady_clock::time_point::max()};
    boost::asio::thread_pool diskThread_{1};
    boost::asio::thread_pool compressionThread_{1};
};

}  // namespace cdn::cache
