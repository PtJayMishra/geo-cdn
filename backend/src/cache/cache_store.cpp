#include "cache/cache_store.hpp"

#include <algorithm>
#include <exception>
#include <filesystem>
#include <map>
#include <tuple>
#include <utility>

#include <boost/asio/co_spawn.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/use_awaitable.hpp>

#include "cache/compression.hpp"
#include "common/log_category.hpp"

namespace cdn::cache {

namespace asio = boost::asio;

namespace {

/// Bodies waiting to be written stay in memory; past this the disk is too slow
/// to keep up and new entries stay in the memory tier only.
constexpr std::size_t kMaxPendingBytes = 64 * 1024 * 1024;
constexpr std::size_t kMinTransitBytes = 64 * 1024 * 1024;
constexpr std::chrono::seconds kMaxSavingAtClose{2};
/// Compressing this much takes about a tenth of a second.
constexpr std::size_t kMaxUncompressedBytes = 2 * 1024 * 1024;

std::size_t budgetFor(const common::CacheConfig& config) {
    const auto transit = std::max<std::size_t>(
        kMinTransitBytes, 4 * static_cast<std::size_t>(config.maxObjectBytes));
    return config.memoryBytes + kMaxPendingBytes + transit;
}

}  // namespace

CacheStore::CacheStore(const common::CacheConfig& config, common::LoggerPtr logger)
    : logger_(std::move(logger)),
      // Early enough for the copy to be of use if the origin fails.
      resaveAfter_(config.staleIfError / 4),
      memoryLimit_(config.memoryBytes),
      diskLimit_(config.directory.empty() ? 0 : config.diskBytes),
      budget_(budgetFor(config)),
      memory_(config.memoryBytes) {
    if (!config.directory.empty()) {
        disk_.emplace(
            std::filesystem::path(std::u8string(config.directory.begin(), config.directory.end())),
            config.diskBytes);
    }
}

CacheStore::~CacheStore() { close(); }

void CacheStore::configure(const common::CacheConfig& config) {
    budget_.setLimit(budgetFor(config));
    resaveAfter_ = config.staleIfError / 4;
    const std::scoped_lock lock(memoryMutex_);
    memoryLimit_ = config.memoryBytes;
    static_cast<void>(memory_.resize(config.memoryBytes));
    if (disk_) {
        diskLimit_ = config.diskBytes;
        asio::post(diskThread_, [this, bytes = config.diskBytes] { disk_->resize(bytes); });
    }
}

void CacheStore::close() {
    saveUntil_ = std::chrono::steady_clock::now() + kMaxSavingAtClose;
    compressionThread_.join();
    diskThread_.join();
}

CacheUsage CacheStore::usage() const {
    CacheUsage usage;
    usage.memoryLimit = memoryLimit_;
    usage.diskLimit = diskLimit_;
    {
        const std::scoped_lock lock(memoryMutex_);
        usage.memoryBytes = memory_.used();
        usage.memoryEntries = memory_.count();
    }
    if (disk_) {
        std::tie(usage.diskBytes, usage.diskEntries) = disk_->usage();
    }
    return usage;
}

EntryPtr CacheStore::findInMemory(const std::string& key) {
    const std::scoped_lock lock(memoryMutex_);
    const auto* entry = memory_.get(key);
    return entry ? *entry : nullptr;
}

asio::awaitable<EntryPtr> CacheStore::find(std::string key) {
    if (auto entry = findInMemory(key)) {
        co_return entry;
    }
    if (!disk_ || !disk_->contains(key)) {
        co_return nullptr;
    }
    co_return co_await asio::co_spawn(diskThread_.get_executor(),
                                      loadFromDisk(std::move(key), generation_),
                                      asio::use_awaitable);
}

asio::awaitable<EntryPtr> CacheStore::loadFromDisk(std::string key, std::uint64_t generation) {
    auto share = budget_.share();
    if (!share.grow(disk_->sizeOf(key))) {
        co_return nullptr;
    }
    const auto entry = disk_->load(key);
    if (entry) {
        entry->memory = std::make_shared<const MemoryBudget::Share>(std::move(share));
        const std::scoped_lock lock(memoryMutex_);
        if (generation != generation_) {
            co_return nullptr;  // Possibly purged while it was being read.
        }
        // A newer version may have been stored while this one was being read.
        if (const auto* newer = memory_.get(key)) {
            co_return *newer;
        }
        memory_.put(key, entry, entry->size());
    }
    co_return entry;
}

// Disk work is queued while the lock is held, so that it happens in the same order
// as the changes in memory.
void CacheStore::put(const std::string& key, std::shared_ptr<CacheEntry> entry,
                     std::uint64_t generation) {
    entry->savedAt = currentTime();
    store(key, std::move(entry), generation, true);
}

void CacheStore::putRenewed(const std::string& key, std::shared_ptr<CacheEntry> entry,
                            std::uint64_t generation) {
    const auto now = currentTime();
    const bool save = now - entry->savedAt >= resaveAfter_.load();
    if (save) {
        entry->savedAt = now;
    }
    store(key, std::move(entry), generation, save);
}

void CacheStore::store(const std::string& key, EntryPtr entry, std::uint64_t generation,
                       bool save) {
    const auto size = entry->size();
    const std::scoped_lock lock(memoryMutex_);
    if (generation != generation_) {
        return;
    }
    memory_.put(key, entry, size);
    // contains() also marks the copy on disk as recently used.
    if (!disk_ || (!save && disk_->contains(key))) {
        return;
    }
    if (pendingBytes_.fetch_add(size) + size > kMaxPendingBytes) {
        pendingBytes_ -= size;
        // An older copy must not outlive the version that replaced it.
        asio::post(diskThread_, [this, key] { disk_->remove(key); });
        return;
    }
    asio::post(diskThread_, [this, key, entry = std::move(entry), size] {
        try {
            // An older copy that stays because of this has expired or belongs to
            // another variant: only such entries are ever replaced.
            if (std::chrono::steady_clock::now() < saveUntil_.load()) {
                disk_->store(key, *entry);
            }
        } catch (const std::exception& error) {
            logger_->log(common::kCacheLog, spdlog::level::warn, "disk cache: {}", error.what());
        }
        pendingBytes_ -= size;
    });
}

void CacheStore::remove(const std::string& key) {
    const std::scoped_lock lock(memoryMutex_);
    memory_.erase(key);
    // Called for every response that may not be stored, so avoid queueing work for
    // nothing. The index is only up to date once no entry waits to be written.
    if (disk_ && (pendingBytes_ > 0 || disk_->contains(key))) {
        asio::post(diskThread_, [this, key] { disk_->remove(key); });
    }
}

void CacheStore::purge(const std::string& key) {
    {
        const std::scoped_lock lock(memoryMutex_);
        ++generation_;
    }
    remove(key);
}

void CacheStore::purgePath(const std::string& path) {
    const std::scoped_lock lock(memoryMutex_);
    ++generation_;
    std::vector<std::string> keys;
    memory_.forEach([&](const std::string& key, const EntryPtr& entry) {
        if (hasPath(entry->url, path)) {
            keys.push_back(key);
        }
    });
    for (const auto& key : keys) {
        memory_.erase(key);
    }
    if (disk_) {
        // Behind entries that still wait to be written, so that it finds them too.
        asio::post(diskThread_, [this, path] { disk_->removePath(path); });
    }
}

asio::awaitable<std::vector<ObjectInfo>> CacheStore::list(std::string prefix, std::string after,
                                                          std::size_t limit) {
    // Going through a large cache takes a while, so not on a network thread.
    const auto work = [this, &prefix, &after, limit]() -> asio::awaitable<std::vector<ObjectInfo>> {
        std::map<std::string, ObjectInfo> page;
        const auto wanted = [&](const std::string& url) {
            return url.starts_with(prefix) && url > after &&
                   (page.size() < limit || url < page.rbegin()->first);
        };
        const auto add = [&](ObjectInfo info) {
            page.insert_or_assign(info.url, std::move(info));
            if (page.size() > limit) {
                page.erase(std::prev(page.end()));
            }
        };
        if (disk_) {
            disk_->forEach([&](const ObjectInfo& info) {
                if (wanted(info.url)) {
                    add(info);
                }
            });
        }
        {
            // Second, because the entry in memory is the newer one if both exist.
            const std::scoped_lock lock(memoryMutex_);
            memory_.forEach([&](const std::string&, const EntryPtr& entry) {
                if (wanted(entry->url) || page.contains(entry->url)) {
                    auto info = describe(*entry);
                    info.inMemory = true;
                    add(std::move(info));
                }
            });
        }
        std::vector<ObjectInfo> result;
        for (auto& [url, info] : page) {
            result.push_back(std::move(info));
        }
        co_return result;
    };
    co_return co_await asio::co_spawn(diskThread_.get_executor(), work(), asio::use_awaitable);
}

void CacheStore::purgeAll() {
    const std::scoped_lock lock(memoryMutex_);
    ++generation_;
    memory_.clear();
    if (disk_) {
        asio::post(diskThread_, [this] { disk_->clear(); });
    }
}

asio::awaitable<void> CacheStore::compress(CacheEntry& entry, common::CompressionConfig options) {
    if (!isCompressible(entry, options)) {
        co_return;
    }
    // Sending a page uncompressed is better than keeping everybody waiting behind
    // a flood of large ones.
    const auto size = entry.body->size();
    if (uncompressedBytes_.fetch_add(size) >= kMaxUncompressedBytes) {
        uncompressedBytes_ -= size;
        co_return;
    }
    const auto work = [this, size, options](CacheEntry& target) -> asio::awaitable<void> {
        uncompressedBytes_ -= size;
        addCompressedBodies(target, options);
        co_return;
    };
    co_await asio::co_spawn(compressionThread_.get_executor(), work(entry), asio::use_awaitable);
}

}  // namespace cdn::cache
