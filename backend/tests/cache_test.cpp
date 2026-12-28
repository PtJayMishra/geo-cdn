#include <algorithm>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>
#include <vector>

#include <boost/asio/co_spawn.hpp>
#include <boost/asio/detached.hpp>
#include <boost/asio/io_context.hpp>
#include <gtest/gtest.h>

#include "cache/cache_policy.hpp"
#include "cache/cache_store.hpp"
#include "cache/compression.hpp"
#include "cache/disk_cache.hpp"
#include "cache/lru_cache.hpp"
#include "common/http_date.hpp"

namespace cdn::cache {
namespace {

namespace fs = std::filesystem;
namespace http = network::http;
using std::chrono::seconds;

http::fields fieldsOf(std::initializer_list<std::pair<std::string_view, std::string_view>> list) {
    http::fields fields;
    for (const auto& [name, value] : list) {
        fields.insert(name, value);
    }
    return fields;
}

TEST(CachePolicyTest, FollowsCacheControl) {
    const auto now = currentTime();
    const auto policyFor = [&](std::string_view value) {
        return evaluatePolicy(200, fieldsOf({{"Cache-Control", value}, {"ETag", "\"1\""}}), now);
    };
    EXPECT_EQ(policyFor("public, max-age=60").lifetime, seconds{60});
    EXPECT_EQ(policyFor("MAX-AGE=\"60\"").lifetime, seconds{60});
    EXPECT_EQ(policyFor("max-age=60, s-maxage=10").lifetime, seconds{10});
    EXPECT_EQ(policyFor("ext=\"a, no-store\", max-age=60").lifetime, seconds{60});
    EXPECT_GT(policyFor("max-age=99999999999999999999").lifetime, seconds{1'000'000});
    for (const auto* zero : {"max-age=-1", "max-age=abc", "max-age", "max-age=60, max-age=0",
                             "no-cache, max-age=60"}) {
        EXPECT_TRUE(policyFor(zero).storable) << zero;
        EXPECT_EQ(policyFor(zero).lifetime, seconds{0}) << zero;
    }
    for (const auto* forbidden :
         {"", "public", "no-store", "max-age=60, No-Store", "private", "private=\"x\", max-age=60"}) {
        EXPECT_FALSE(policyFor(forbidden).storable) << forbidden;
    }
    EXPECT_TRUE(policyFor("max-age=60, must-revalidate").mustRevalidate);
    EXPECT_FALSE(policyFor("max-age=60").mustRevalidate);
}

TEST(CachePolicyTest, UsesExpiresStatusAndValidators) {
    const auto now = currentTime();
    const auto later = common::formatHttpDate(now + seconds{100});
    EXPECT_EQ(evaluatePolicy(200, fieldsOf({{"Expires", later}}), now).lifetime, seconds{100});
    EXPECT_FALSE(evaluatePolicy(200, fieldsOf({{"Expires", "0"}}), now).storable);
    EXPECT_FALSE(evaluatePolicy(200, fieldsOf({{"Cache-Control", "no-cache"}}), now).storable);
    EXPECT_FALSE(evaluatePolicy(206, fieldsOf({{"Cache-Control", "max-age=60"}}), now).storable);
    EXPECT_FALSE(evaluatePolicy(500, fieldsOf({{"Cache-Control", "max-age=60"}}), now).storable);
}

TEST(CacheKeyTest, DependsOnHostAndTargetOnly) {
    network::Request request{http::verb::get, "/a?b", 11};
    request.set(http::field::host, "Site.example");
    const auto key = cacheKey(request);
    EXPECT_EQ(key.size(), 64U);
    request.method(http::verb::head);
    request.set(http::field::host, "site.EXAMPLE");
    EXPECT_EQ(cacheKey(request), key);
    request.target("/A?b");
    EXPECT_NE(cacheKey(request), key);
}

TEST(CacheKeyTest, UrlGivesTheKeyOfItsRequests) {
    const auto keyOf = [](std::string_view host, std::string_view target) {
        network::Request request{http::verb::get, target, 11};
        request.set(http::field::host, host);
        return cacheKey(request);
    };
    EXPECT_EQ(cacheKeyForUrl("http://Site.example:8080/a?b=/c#d"),
              keyOf("site.example:8080", "/a?b=/c"));
    EXPECT_EQ(cacheKeyForUrl("https://h"), keyOf("h", "/"));
    EXPECT_EQ(cacheKeyForUrl("https://h?q"), keyOf("h", "/?q"));
    for (const auto* bad : {"", "/a", "h/a", "ftp://h/a", "http://", "http:///a"}) {
        EXPECT_FALSE(cacheKeyForUrl(bad)) << bad;
    }
}

TEST(CompressionTest, NegotiatesEncoding) {
    CacheEntry entry;
    entry.gzip = entry.brotli = std::make_shared<const std::string>("x");
    const auto choose = [&](std::string_view accepted) {
        network::Request request{http::verb::get, "/", 11};
        request.set(http::field::accept_encoding, accepted);
        return chooseEncoding(request, entry);
    };
    EXPECT_EQ(choose("gzip, deflate, br"), Encoding::Brotli);
    EXPECT_EQ(choose("gzip;q=1.0, br;q=0.5"), Encoding::Gzip);
    EXPECT_EQ(choose("GZIP"), Encoding::Gzip);
    EXPECT_EQ(choose("*"), Encoding::Brotli);
    EXPECT_EQ(choose("br;q=0, *"), Encoding::Gzip);
    for (const auto* none : {"", "identity", "deflate", "gzip;q=0", "gzip; q=x", "gzipped"}) {
        EXPECT_EQ(choose(none), Encoding::Identity) << none;
    }
    entry.brotli = nullptr;
    EXPECT_EQ(choose("br, gzip"), Encoding::Gzip);
}

TEST(CompressionTest, SelectsWorthwhileBodies) {
    CacheEntry entry;
    entry.body = std::make_shared<const std::string>(std::string(5000, 'x'));
    const auto compressible = [&](std::string_view type) {
        entry.head.set(http::field::content_type, type);
        return isCompressible(entry);
    };
    EXPECT_TRUE(compressible("text/html; charset=utf-8"));
    EXPECT_TRUE(compressible("application/json"));
    EXPECT_FALSE(compressible("image/png"));
    EXPECT_FALSE(compressible(""));
    EXPECT_TRUE(compressible("image/svg+xml"));
    entry.head.set(http::field::cache_control, "max-age=1, no-transform");
    EXPECT_FALSE(compressible("text/css"));
    entry.head.erase(http::field::cache_control);
    entry.head.set(http::field::content_encoding, "gzip");
    EXPECT_FALSE(compressible("text/css"));

    std::string noise(5000, '\0');
    std::minstd_rand random(1);
    for (auto& c : noise) {
        c = static_cast<char>(random() >> 8);
    }
    entry.body = std::make_shared<const std::string>(noise);
    addCompressedBodies(entry);
    EXPECT_FALSE(entry.gzip);
    EXPECT_FALSE(entry.brotli);
}

TEST(MemoryBudgetTest, SharesAreLimitedAndGivenBack) {
    auto budget = std::make_unique<MemoryBudget>(100);
    auto first = budget->share();
    EXPECT_TRUE(first.grow(60));
    {
        auto second = budget->share();
        EXPECT_FALSE(second.grow(41));
        EXPECT_TRUE(second.grow(40));
        EXPECT_FALSE(first.grow(1));
        const auto moved = std::move(second);
        EXPECT_EQ(budget->used(), 100U);
    }
    EXPECT_EQ(budget->used(), 60U);
    budget.reset();  // A share may be the last to go.
}

TEST(LruCacheTest, EvictsLeastRecentlyUsedByBytes) {
    LruCache<int> cache(100);
    EXPECT_TRUE(cache.put("a", 1, 40).empty());
    EXPECT_TRUE(cache.put("b", 2, 40).empty());
    ASSERT_NE(cache.get("a"), nullptr);
    EXPECT_EQ(cache.put("c", 3, 40), std::vector<std::string>{"b"});
    EXPECT_EQ(cache.get("b"), nullptr);
    EXPECT_EQ(*cache.get("a"), 1);

    EXPECT_TRUE(cache.put("a", 9, 10).empty());  // Replacing frees the old size.
    EXPECT_EQ(cache.used(), 50U);
    EXPECT_EQ(cache.put("a", 9, 101), std::vector<std::string>{"a"});  // Too large.
    EXPECT_EQ(cache.get("a"), nullptr);
    EXPECT_EQ(cache.count(), 1U);
}

TEST(CompressionTest, GivesUpWhenOverloaded) {
    CacheStore store({}, std::make_shared<spdlog::logger>("test"));
    std::vector<CacheEntry> entries(12);
    boost::asio::io_context io;
    for (auto& entry : entries) {
        entry.head.set(http::field::content_type, "text/plain");
        entry.body = std::make_shared<const std::string>(std::string(3'000'000, 'x'));
        boost::asio::co_spawn(io, store.compress(entry), boost::asio::detached);
    }
    io.run();
    const auto compressed =
        std::ranges::count_if(entries, [](const auto& entry) { return entry.gzip != nullptr; });
    EXPECT_GE(compressed, 1);
    EXPECT_LT(compressed, 12);
}

class DiskCacheTest : public ::testing::Test {
protected:
    void TearDown() override {
        std::error_code ignored;
        fs::remove_all(directory_, ignored);
    }

    static CacheEntry entryWith(std::string body) {
        CacheEntry entry;
        entry.url = "site/page";
        entry.status = 404;
        entry.reason = "Gone fishing";
        entry.head = fieldsOf({{"X-A", "1"}, {"X-A", "2"}, {"X-Bytes", "\xff\xfe"}});
        entry.body = std::make_shared<const std::string>(std::move(body));
        entry.brotli = std::make_shared<const std::string>("br");
        entry.vary = {{"Accept", "x\n"}};
        entry.storedAt = std::chrono::sys_seconds{seconds{1'700'000'000}};
        entry.initialAge = seconds{5};
        entry.lifetime = seconds{60};
        entry.mustRevalidate = true;
        return entry;
    }

    static std::string key(char c) { return std::string(64, c); }

    fs::path directory_ =
        fs::temp_directory_path() / ("cdn-disk-" + std::to_string(std::random_device{}()));
};

TEST_F(DiskCacheTest, RestoresEntriesAfterReopening) {
    const std::string body("\0binary\r\n\xff", 10);
    DiskCache(directory_, 10'000).store(key('a'), entryWith(body));
    DiskCache reopened(directory_, 10'000);
    const auto entry = reopened.load(key('a'));
    ASSERT_TRUE(entry);
    EXPECT_EQ(entry->url, "site/page");
    EXPECT_EQ(entry->status, 404U);
    EXPECT_EQ(entry->reason, "Gone fishing");
    EXPECT_EQ(entry->head.count("X-A"), 2U);
    EXPECT_EQ(entry->head["X-Bytes"], "\xff\xfe");
    EXPECT_EQ(*entry->body, body);
    EXPECT_FALSE(entry->gzip);
    ASSERT_TRUE(entry->brotli);
    EXPECT_EQ(*entry->brotli, "br");
    EXPECT_EQ(entry->vary, entryWith("").vary);
    EXPECT_EQ(entry->storedAt, entryWith("").storedAt);
    EXPECT_EQ(entry->initialAge, seconds{5});
    EXPECT_EQ(entry->lifetime, seconds{60});
    EXPECT_TRUE(entry->mustRevalidate);
}

TEST_F(DiskCacheTest, DropsDamagedFiles) {
    DiskCache cache(directory_, 10'000);
    for (const bool truncate : {true, false}) {
        cache.store(key('a'), entryWith("content"));
        const auto path = directory_ / key('a');
        if (truncate) {
            fs::resize_file(path, fs::file_size(path) / 2);
        } else {
            std::fstream file(path, std::ios::binary | std::ios::in | std::ios::out);
            file.seekp(-1, std::ios::end);
            file.put('X');
        }
        EXPECT_EQ(cache.load(key('a')), nullptr);
        EXPECT_FALSE(cache.contains(key('a')));
        EXPECT_FALSE(fs::exists(path));
    }
}

TEST_F(DiskCacheTest, StaysWithinCapacity) {
    DiskCache cache(directory_, 3000);
    for (const char c : {'a', 'b', 'c', 'd'}) {
        cache.store(key(c), entryWith(std::string(1000, c)));
    }
    EXPECT_FALSE(cache.contains(key('a')));
    EXPECT_FALSE(fs::exists(directory_ / key('a')));
    EXPECT_TRUE(cache.load(key('d')));
    // A smaller limit applies to files that already exist.
    EXPECT_FALSE(DiskCache(directory_, 100).contains(key('d')));
    EXPECT_TRUE(fs::is_empty(directory_));
}

TEST_F(DiskCacheTest, CopesWithWhatCannotBeWritten) {
    DiskCache cache(directory_, 3000);
    cache.store(key('a'), entryWith(std::string(5000, 'x')));  // More than fits.
    EXPECT_FALSE(cache.contains(key('a')));
    EXPECT_TRUE(fs::is_empty(directory_));

    fs::create_directories(directory_ / key('b') / "in the way");
    EXPECT_THROW(cache.store(key('b'), entryWith("x")), std::runtime_error);
    EXPECT_FALSE(cache.contains(key('b')));
    EXPECT_FALSE(fs::exists(directory_ / (key('b') + ".tmp")));
    cache.store(key('c'), entryWith("x"));
    EXPECT_TRUE(cache.load(key('c')));

    // Neither a folder with the name of an entry nor a file instead of the
    // directory is mistaken for a cache.
    EXPECT_FALSE(DiskCache(directory_, 3000).contains(key('b')));
    EXPECT_THROW(DiskCache(directory_ / key('c'), 3000), common::ConfigError);
}

TEST_F(DiskCacheTest, StoreSurvivesADiskThatIsTooSlow) {
    common::CacheConfig config;
    config.directory = directory_.string();
    config.memoryBytes = 1000;
    CacheStore store(config, std::make_shared<spdlog::logger>("test"));
    const auto body = std::make_shared<const std::string>(std::string(16 * 1024 * 1024, 'x'));
    constexpr int entries = 16;
    for (int i = 0; i < entries; ++i) {
        auto entry = std::make_shared<CacheEntry>(entryWith(""));
        entry->body = body;
        store.put(key(static_cast<char>('a' + i % 6)) .replace(0, 1, 1, static_cast<char>('0' + i / 6)),
                  entry, store.generation());
    }
    store.close();
    // Only so many may wait at a time; the others are not kept on disk.
    EXPECT_GE(store.usage().diskEntries, 1U);
    EXPECT_LT(store.usage().diskEntries, static_cast<std::size_t>(entries));
    EXPECT_EQ(store.usage().memoryEntries, 0U);
}

TEST_F(DiskCacheTest, CleansUpOnlyItsOwnFiles) {
    fs::create_directories(directory_);
    std::ofstream(directory_ / "notes.txt") << "mine";
    std::ofstream(directory_ / "notes.tmp") << "mine";
    std::ofstream(directory_ / (key('a') + ".tmp")) << "half written";
    DiskCache cache(directory_, 1);
    EXPECT_TRUE(fs::exists(directory_ / "notes.txt"));
    EXPECT_TRUE(fs::exists(directory_ / "notes.tmp"));
    EXPECT_FALSE(fs::exists(directory_ / (key('a') + ".tmp")));
}

TEST_F(DiskCacheTest, IndexesUrlsAndDropsFilesOfOtherVersions) {
    DiskCache(directory_, 100'000).store(key('a'), entryWith("content"));
    std::ofstream(directory_ / key('b'), std::ios::binary) << std::string(32, 'x') << "CDN2 old";
    std::ofstream(directory_ / key('c'), std::ios::binary) << "short";
    // Claims to be far longer than it is.
    std::ofstream(directory_ / key('d'), std::ios::binary)
        << std::string(32, 'x') << "CDN3" << std::string(8, '\x7f');
    DiskCache cache(directory_, 100'000);
    std::vector<ObjectInfo> found;
    cache.forEach([&](const ObjectInfo& info) { found.push_back(info); });
    ASSERT_EQ(found.size(), 1U);
    EXPECT_EQ(found[0].url, "site/page");
    EXPECT_EQ(found[0].status, 404U);
    EXPECT_EQ(found[0].bodyBytes, 7U);
    EXPECT_EQ(found[0].expiresAt, entryWith("").storedAt + seconds{55});
    EXPECT_FALSE(fs::exists(directory_ / key('b')));
    EXPECT_FALSE(fs::exists(directory_ / key('c')));
    EXPECT_FALSE(fs::exists(directory_ / key('d')));
}

class CacheStoreTest : public DiskCacheTest {
protected:
    CacheStoreTest() {
        config_.directory = directory_.string();
        open();
    }
    void TearDown() override {
        store_.reset();  // May still be writing into the directory that is deleted now.
        DiskCacheTest::TearDown();
    }
    void open() {
        store_.reset();
        store_ = std::make_unique<CacheStore>(config_, std::make_shared<spdlog::logger>("test"));
    }
    void put(const std::string& url) {
        auto entry = std::make_shared<CacheEntry>(entryWith("body"));
        entry->url = url;
        store_->put(*cacheKeyForUrl("http://" + url), std::move(entry), store_->generation());
    }
    std::vector<std::string> list(const std::string& prefix = "", const std::string& after = "",
                                  std::size_t limit = 100) {
        boost::asio::io_context io;
        std::vector<std::string> urls;
        boost::asio::co_spawn(
            io,
            [&]() -> boost::asio::awaitable<void> {
                for (const auto& info : co_await store_->list(prefix, after, limit)) {
                    urls.push_back(info.url + (info.inMemory ? "" : " (disk)"));
                }
            },
            boost::asio::detached);
        io.run();
        return urls;
    }
    using Urls = std::vector<std::string>;

    common::CacheConfig config_;
    std::unique_ptr<CacheStore> store_;
};

TEST_F(CacheStoreTest, ListsBothTiersInPages) {
    for (const auto* url : {"b/2", "a/1", "b/1", "b/3"}) {
        put(url);
    }
    EXPECT_EQ(list(), (Urls{"a/1", "b/1", "b/2", "b/3"}));
    open();  // Nothing is in memory after a restart.
    put("b/2");
    EXPECT_EQ(list("b/"), (Urls{"b/1 (disk)", "b/2", "b/3 (disk)"}));
    EXPECT_EQ(list("b/", "", 2), (Urls{"b/1 (disk)", "b/2"}));
    EXPECT_EQ(list("b/", "b/2", 2), (Urls{"b/3 (disk)"}));
    EXPECT_EQ(list("c"), Urls{});
}

TEST_F(CacheStoreTest, PurgesByPathOnAllHosts) {
    for (const auto* url : {"a/images/1", "b/images/2", "a/image", "a/css", "a/x?/images/"}) {
        put(url);
    }
    const auto before = store_->generation();
    store_->purgePath("/images/");
    // What was requested before the purge may not be stored any more.
    store_->put(key('f'), std::make_shared<CacheEntry>(entryWith("late")), before);
    EXPECT_EQ(list(), (Urls{"a/css", "a/image", "a/x?/images/"}));
    open();
    EXPECT_EQ(list(), (Urls{"a/css (disk)", "a/image (disk)", "a/x?/images/ (disk)"}));
    store_->purgePath("/");
    EXPECT_EQ(list(), Urls{});
}

TEST_F(CacheStoreTest, ShrinksAndGrowsWhileInUse) {
    for (const auto* url : {"a/1", "a/2", "a/3", "a/4"}) {
        put(url);
    }
    EXPECT_EQ(list().size(), 4U);
    const auto one = store_->usage().memoryBytes / 4;
    auto smaller = config_;
    smaller.memoryBytes = one;
    smaller.diskBytes = store_->usage().diskBytes / 2;
    store_->configure(smaller);
    EXPECT_EQ(list(), (Urls{"a/3 (disk)", "a/4"}));  // What was used last stays.
    EXPECT_EQ(store_->usage().memoryLimit, one);
    store_->configure(config_);
    put("a/5");
    EXPECT_EQ(list(), (Urls{"a/3 (disk)", "a/4", "a/5"}));
    smaller.memoryBytes = 0;
    store_->configure(smaller);
    put("a/6");
    EXPECT_EQ(store_->usage().memoryEntries, 0U);
}

TEST(CachePolicyTest, OverridesRespectTheOriginsVeto) {
    const auto now = currentTime();
    const auto with = [&](std::string_view cacheControl, std::optional<seconds> ttl,
                          unsigned status = 200) {
        return overridePolicy(
            evaluatePolicy(status, fieldsOf({{"Cache-Control", cacheControl}}), now), status, ttl,
            seconds{7});
    };
    EXPECT_EQ(with("max-age=5", {}).lifetime, seconds{5});
    EXPECT_EQ(with("max-age=5", seconds{9}).lifetime, seconds{9});
    EXPECT_EQ(with("public", {}).lifetime, seconds{7});
    EXPECT_TRUE(with("no-cache", seconds{9}).storable);
    EXPECT_FALSE(with("private", seconds{9}).storable);
    EXPECT_FALSE(with("no-store", seconds{9}).storable);
    EXPECT_FALSE(with("max-age=5", seconds{0}).storable);
    EXPECT_FALSE(with("public", seconds{9}, 404).storable);
    EXPECT_FALSE(with("public", seconds{9}, 500).storable);
    EXPECT_EQ(with("max-age=5", seconds{9}, 404).lifetime, seconds{5});
}

}  // namespace
}  // namespace cdn::cache
