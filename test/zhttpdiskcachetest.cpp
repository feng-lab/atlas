#include "zhttpdiskcache.h"
#include "zhttpclient.h"
#include "zdiskcacheutils.h"
#include "zsqliteasyncwritequeue.h"
#include "zsqlitelrucache.h"

#include <gtest/gtest.h>

#include <QDir>
#include <QFile>
#include <QTemporaryDir>

#include <boost/hash2/sha2.hpp>
#include <folly/synchronization/Baton.h>

#include <array>
#include <chrono>
#include <limits>
#include <memory>
#include <thread>

#include <vtksqlite/sqlite3.h>

namespace nim {

namespace {

QString cacheDbPathForRoot(const QString& rootDir)
{
  const QString cacheDir = atlasDiskCacheDirFromRoot(rootDir);
  return QDir(cacheDir).filePath(QStringLiteral("http.sqlite"));
}

QByteArray cacheKeyHashFor(const ZHttpGetRequest& request)
{
  QByteArray keyBytes;
  keyBytes.append("GET\n", 4);
  keyBytes.append("partition=", 10);
  keyBytes.append(QByteArray(request.cachePartition.data(), static_cast<int>(request.cachePartition.size())));
  keyBytes.append('\n');
  keyBytes.append(QByteArray(request.url.data(), static_cast<int>(request.url.size())));
  keyBytes.append('\n');
  keyBytes.append("range=", 6);
  if (request.exactByteRange.has_value()) {
    const std::string rangeHeaderValue = formatHttpByteRangeHeaderValue(*request.exactByteRange);
    keyBytes.append(QByteArray(rangeHeaderValue.data(), static_cast<int>(rangeHeaderValue.size())));
  }
  keyBytes.append('\n');

  boost::hash2::sha2_256 hash;
  if (!keyBytes.isEmpty()) {
    hash.update(keyBytes.constData(), static_cast<size_t>(keyBytes.size()));
  }
  const boost::hash2::sha2_256::result_type digest = hash.result();
  CHECK(digest.size() <= static_cast<size_t>(std::numeric_limits<int>::max()));
  return QByteArray(reinterpret_cast<const char*>(digest.data()), static_cast<int>(digest.size()));
}

[[nodiscard]] sqlite3* openDb(const QString& dbPath, int flags)
{
  sqlite3* db = nullptr;
  const QByteArray pathBytes = QFile::encodeName(dbPath);
  if (sqlite3_open_v2(pathBytes.constData(), &db, flags, /*zVfs=*/nullptr) != SQLITE_OK) {
    if (db) {
      sqlite3_close(db);
    }
    return nullptr;
  }
  return db;
}

size_t countCacheEntries(const QString& rootDir)
{
  const QString dbPath = cacheDbPathForRoot(rootDir);
  sqlite3* db = openDb(dbPath, SQLITE_OPEN_READONLY);
  if (!db) {
    return 0;
  }

  sqlite3_stmt* stmt = nullptr;
  if (sqlite3_prepare_v2(db, "SELECT count(*) FROM entries", -1, &stmt, nullptr) != SQLITE_OK || !stmt) {
    if (stmt) {
      sqlite3_finalize(stmt);
    }
    sqlite3_close(db);
    return 0;
  }

  size_t count = 0;
  if (sqlite3_step(stmt) == SQLITE_ROW) {
    const sqlite3_int64 v = sqlite3_column_int64(stmt, 0);
    if (v > 0) {
      count = static_cast<size_t>(v);
    }
  }
  sqlite3_finalize(stmt);
  sqlite3_close(db);
  return count;
}

bool hasEntry(const QString& rootDir, const QByteArray& keyHash)
{
  const QString dbPath = cacheDbPathForRoot(rootDir);
  sqlite3* db = openDb(dbPath, SQLITE_OPEN_READONLY);
  if (!db) {
    return false;
  }

  sqlite3_stmt* stmt = nullptr;
  if (sqlite3_prepare_v2(db, "SELECT 1 FROM entries WHERE key_hash=?1", -1, &stmt, nullptr) != SQLITE_OK || !stmt) {
    if (stmt) {
      sqlite3_finalize(stmt);
    }
    sqlite3_close(db);
    return false;
  }

  (void)sqlite3_bind_blob(stmt, 1, keyHash.constData(), keyHash.size(), SQLITE_TRANSIENT);
  const bool ok = (sqlite3_step(stmt) == SQLITE_ROW);
  sqlite3_finalize(stmt);
  sqlite3_close(db);
  return ok;
}

bool overwriteEntryPrefix(const QString& rootDir, const QByteArray& keyHash, const QByteArray& prefix)
{
  const QString dbPath = cacheDbPathForRoot(rootDir);
  sqlite3* db = openDb(dbPath, SQLITE_OPEN_READWRITE);
  if (!db) {
    return false;
  }

  sqlite3_stmt* stmt = nullptr;
  if (sqlite3_prepare_v2(db,
                         "UPDATE entries SET value=?1 || substr(value, ?2) WHERE key_hash=?3",
                         -1,
                         &stmt,
                         nullptr) != SQLITE_OK ||
      !stmt) {
    if (stmt) {
      sqlite3_finalize(stmt);
    }
    sqlite3_close(db);
    return false;
  }

  const int startIndex = prefix.size() + 1; // sqlite substr is 1-indexed
  (void)sqlite3_bind_blob(stmt, 1, prefix.constData(), prefix.size(), SQLITE_TRANSIENT);
  (void)sqlite3_bind_int(stmt, 2, startIndex);
  (void)sqlite3_bind_blob(stmt, 3, keyHash.constData(), keyHash.size(), SQLITE_TRANSIENT);
  const bool ok = (sqlite3_step(stmt) == SQLITE_DONE);

  sqlite3_finalize(stmt);
  sqlite3_close(db);
  return ok;
}

bool setLastAccessNs(const QString& rootDir, const QByteArray& keyHash, sqlite3_int64 lastAccessNs)
{
  const QString dbPath = cacheDbPathForRoot(rootDir);
  sqlite3* db = openDb(dbPath, SQLITE_OPEN_READWRITE);
  if (!db) {
    return false;
  }

  sqlite3_stmt* stmt = nullptr;
  if (sqlite3_prepare_v2(db, "UPDATE entries SET last_access_ns=?1 WHERE key_hash=?2", -1, &stmt, nullptr) != SQLITE_OK ||
      !stmt) {
    if (stmt) {
      sqlite3_finalize(stmt);
    }
    sqlite3_close(db);
    return false;
  }

  (void)sqlite3_bind_int64(stmt, 1, lastAccessNs);
  (void)sqlite3_bind_blob(stmt, 2, keyHash.constData(), keyHash.size(), SQLITE_TRANSIENT);
  const bool ok = (sqlite3_step(stmt) == SQLITE_DONE);

  sqlite3_finalize(stmt);
  sqlite3_close(db);
  return ok;
}

[[nodiscard]] ZHttpGetRequest makeRequest(std::string url, std::optional<ZHttpByteRange> exactByteRange = std::nullopt)
{
  return ZHttpGetRequest{.url = std::move(url),
                         .timeout = std::chrono::milliseconds(0),
                         .exactByteRange = exactByteRange};
}

ZHttpGetBytesResult makeResult(std::vector<uint8_t> body, uint16_t status = 200)
{
  ZHttpGetBytesResult out{};
  out.status = status;
  out.contentType = "application/octet-stream";
  out.contentEncoding = "identity";
  out.encodedBodyBytes = body.size();
  out.body = std::move(body);
  return out;
}

} // namespace

TEST(ZSqliteLRUCache, RebuildsLegacyCacheOnce)
{
  QTemporaryDir tmp;
  ASSERT_TRUE(tmp.isValid());
  const auto path = tmp.filePath(QStringLiteral("legacy.sqlite"));
  sqlite3* db = openDb(path, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE);
  ASSERT_NE(db, nullptr);
  const int rc = sqlite3_exec(db,
                              "PRAGMA user_version=1;"
                              "CREATE TABLE entries(key_hash BLOB PRIMARY KEY, size_bytes INTEGER NOT NULL,"
                              "last_access_ns INTEGER NOT NULL, value BLOB NOT NULL) WITHOUT ROWID;"
                              "INSERT INTO entries VALUES(x'01', 2, 42, x'0203');"
                              "CREATE TABLE meta(key TEXT PRIMARY KEY, value_int INTEGER NOT NULL);"
                              "INSERT INTO meta VALUES('total_bytes', 2);",
                              nullptr,
                              nullptr,
                              nullptr);
  ASSERT_EQ(sqlite3_close(db), SQLITE_OK);
  ASSERT_EQ(rc, SQLITE_OK);

  const ZSqliteLRUCache::Blob key{1};
  const ZSqliteLRUCache::Blob replacement{4, 5, 6};
  ZSqliteLRUCache reader(path, 1024, nullptr, /*readOnly=*/true);
  const auto legacy = reader.tryGetNoTouch(key);
  ASSERT_TRUE(legacy);
  EXPECT_EQ(legacy->value, (ZSqliteLRUCache::Blob{2, 3}));
  {
    ZSqliteLRUCache cache(path, 1024);
    ASSERT_TRUE(cache.isOpen());
    EXPECT_FALSE(cache.tryGet(key));
    cache.put(key, replacement);
  }
  ZSqliteLRUCache reopened(path, 1024);
  ASSERT_TRUE(reopened.isOpen());
  EXPECT_EQ(reopened.tryGet(key), replacement);
  const auto hit = reader.tryGetNoTouch(key);
  ASSERT_TRUE(hit);
  EXPECT_EQ(hit->value, replacement);
  db = openDb(path, SQLITE_OPEN_READONLY);
  ASSERT_NE(db, nullptr);
  EXPECT_EQ(sqlite3_exec(db, "SELECT rowid FROM entries", nullptr, nullptr, nullptr), SQLITE_OK);
  EXPECT_EQ(sqlite3_close(db), SQLITE_OK);
}

TEST(ZSqliteLRUCache, RefusesToResetDatabaseWithUnrelatedTables)
{
  QTemporaryDir tmp;
  ASSERT_TRUE(tmp.isValid());
  const auto path = tmp.filePath(QStringLiteral("other.sqlite"));
  sqlite3* db = openDb(path, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE);
  ASSERT_NE(db, nullptr);
  EXPECT_EQ(sqlite3_exec(db, "CREATE TABLE entries(id)", nullptr, nullptr, nullptr), SQLITE_OK);
  EXPECT_FALSE(ZSqliteLRUCache(path, 1024).isOpen());
  EXPECT_EQ(sqlite3_exec(db, "CREATE TABLE other(id)", nullptr, nullptr, nullptr), SQLITE_OK);
  EXPECT_FALSE(ZSqliteLRUCache(path, 1024).isOpen());
  EXPECT_EQ(sqlite3_exec(db, "SELECT entries.id,other.id FROM entries,other", nullptr, nullptr, nullptr), SQLITE_OK);
  EXPECT_EQ(sqlite3_close(db), SQLITE_OK);
}

TEST(ZSqliteLRUCache, LeavesNewerCacheGenerationIntact)
{
  QTemporaryDir tmp;
  ASSERT_TRUE(tmp.isValid());
  const auto path = tmp.filePath(QStringLiteral("future.sqlite"));
  const ZSqliteLRUCache::Blob key{1};
  const ZSqliteLRUCache::Blob pixels{2, 3};
  {
    ZSqliteLRUCache cache(path, 1024);
    ASSERT_TRUE(cache.isOpen());
    cache.put(key, pixels);
  }
  sqlite3* db = openDb(path, SQLITE_OPEN_READWRITE);
  ASSERT_NE(db, nullptr);
  EXPECT_EQ(sqlite3_exec(db, "UPDATE meta SET value_int=value_int+1 WHERE key='generation'", nullptr, nullptr, nullptr),
            SQLITE_OK);
  EXPECT_EQ(sqlite3_changes(db), 1);
  EXPECT_EQ(sqlite3_close(db), SQLITE_OK);
  EXPECT_FALSE(ZSqliteLRUCache(path, 1024).isOpen());
  ZSqliteLRUCache reader(path, 1024, nullptr, /*readOnly=*/true);
  const auto hit = reader.tryGetNoTouch(key);
  ASSERT_TRUE(hit);
  EXPECT_EQ(hit->value, pixels);
}

TEST(ZSqliteAsyncWriteQueue, PermanentFailureStopsAdmissionBeforePreparingMoreValues)
{
  QTemporaryDir tmp;
  ASSERT_TRUE(tmp.isValid());
  const auto path = tmp.filePath(QStringLiteral("queue.sqlite"));
  auto cache = std::make_unique<ZSqliteLRUCache>(path, 1024);
  ASSERT_TRUE(cache->isOpen());
  sqlite3* db = openDb(path, SQLITE_OPEN_READWRITE);
  ASSERT_NE(db, nullptr);
  const int rc = sqlite3_exec(db, "DROP TABLE entries", nullptr, nullptr, nullptr);
  EXPECT_EQ(sqlite3_close(db), SQLITE_OK);
  ASSERT_EQ(rc, SQLITE_OK);

  ZSqliteAsyncWriteQueue queue(std::move(cache), 1024, QStringLiteral("test"));
  ASSERT_TRUE(queue.tryEnqueue(
    [](ZSqliteLRUCache& writer) {
      const ZSqliteLRUCache::Blob value{1};
      for (int n = 0; n < 16 && writer.isOpen(); ++n) {
        writer.put(value, value);
      }
    },
    1));
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (queue.isEnabled() && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  EXPECT_FALSE(queue.isEnabled());
  bool prepared = false;
  EXPECT_FALSE(queue.tryEnqueueWithFactory(1, [&] {
    prepared = true;
    return [](ZSqliteLRUCache&) {};
  }));
  EXPECT_FALSE(prepared);
  queue.stop();
}

TEST(ZSqliteAsyncWriteQueue, HoldsBudgetUntilWriteCompletes)
{
  QTemporaryDir tmp;
  ASSERT_TRUE(tmp.isValid());
  folly::Baton<> started;
  folly::Baton<> release;
  auto cache = std::make_unique<ZSqliteLRUCache>(tmp.filePath(QStringLiteral("queue.sqlite")), 1024);
  ZSqliteAsyncWriteQueue queue(std::move(cache), 1024, QStringLiteral("test"));
  ASSERT_TRUE(queue.tryEnqueue(
    [&](ZSqliteLRUCache&) {
      started.post();
      release.wait();
    },
    1024));
  EXPECT_TRUE(started.try_wait_for(std::chrono::seconds(5)));

  // A rejected region must never start compression, even once the writer
  // has dequeued the previous entry.
  int prepared = 0;
  const auto prepare = [&] {
    ++prepared;
    return [](ZSqliteLRUCache&) {};
  };
  EXPECT_FALSE(queue.tryEnqueueWithFactory(1, prepare));
  EXPECT_EQ(prepared, 0);
  release.post();
  ASSERT_TRUE(queue.drain(std::chrono::seconds(5)));
  EXPECT_TRUE(queue.tryEnqueueWithFactory(1024, prepare));
  EXPECT_EQ(prepared, 1);
}

TEST(ZSqliteLRUCache, FailedTouchBatchRollsBackAndReleasesWriter)
{
  QTemporaryDir tmp;
  ASSERT_TRUE(tmp.isValid());
  const auto path = tmp.filePath(QStringLiteral("queue.sqlite"));
  ZSqliteLRUCache writer(path, 1024, [] {
    return 10;
  });
  const std::array hits{
    ZSqliteLRUCache::Touch{{1}, 20},
    ZSqliteLRUCache::Touch{{2}, 30}
  };
  const ZSqliteLRUCache::Blob value{1};
  writer.put(hits[0].keyHash, value);
  writer.put(hits[1].keyHash, value);
  sqlite3* db = openDb(path, SQLITE_OPEN_READWRITE);
  ASSERT_NE(db, nullptr);
  ASSERT_EQ(sqlite3_exec(db,
                         "CREATE TRIGGER reject_touch BEFORE UPDATE OF last_access_ns ON entries "
                         "WHEN NEW.last_access_ns=30 BEGIN SELECT RAISE(ABORT,'touch failed'); END",
                         nullptr,
                         nullptr,
                         nullptr),
            SQLITE_OK);
  writer.touch(hits);
  EXPECT_EQ(sqlite3_exec(db, "DROP TRIGGER reject_touch", nullptr, nullptr, nullptr), SQLITE_OK);
  EXPECT_EQ(sqlite3_close(db), SQLITE_OK);
  const auto original = writer.tryGetNoTouch(hits[0].keyHash);
  ASSERT_TRUE(original);
  EXPECT_EQ(original->lastAccessNs, 10);
  writer.touch(hits);
  for (const auto& hit : hits) {
    const auto updated = writer.tryGetNoTouch(hit.keyHash);
    ASSERT_TRUE(updated);
    EXPECT_EQ(updated->lastAccessNs, hit.nowNs);
    EXPECT_EQ(updated->value, value);
  }
}

TEST(ZSqliteAsyncWriteQueue, GroupsHitsWithoutCrossingWritesOrExceedingBudget)
{
  QTemporaryDir tmp;
  ASSERT_TRUE(tmp.isValid());
  const auto path = tmp.filePath(QStringLiteral("queue.sqlite"));
  using Touch = ZSqliteLRUCache::Touch;
  const Touch first{{1}, 30};
  const Touch second{{2}, 40};
  const ZSqliteLRUCache::Blob value{1, 2, 3, 4};
  int64_t now = 10;
  auto cache = std::make_unique<ZSqliteLRUCache>(path, 10, [&] {
    return now;
  });
  cache->put(first.keyHash, value);
  now = 20;
  cache->put(second.keyHash, value);
  now = 50;

  folly::Baton<> release;
  constexpr auto budget = 5 * sizeof(Touch);
  ZSqliteAsyncWriteQueue queue(std::move(cache), budget, QStringLiteral("test"));
  // Keep both groups pending. The insert must prune the second key, even
  // though a newer hit for that key is already waiting behind the insert.
  ASSERT_TRUE(queue.tryEnqueue(
    [&](ZSqliteLRUCache&) {
      release.wait();
    },
    0));
  EXPECT_TRUE(queue.tryEnqueueTouch(first));
  EXPECT_TRUE(queue.tryEnqueueTouch({first.keyHash, 15}));
  const Touch third{{3}, 45};
  EXPECT_TRUE(queue.tryEnqueue(
    [third, value](ZSqliteLRUCache& writer) {
      writer.put(third.keyHash, value);
    },
    0));
  EXPECT_TRUE(queue.tryEnqueueTouch(second));
  EXPECT_TRUE(queue.tryEnqueueTouch(third));
  EXPECT_TRUE(queue.tryEnqueueTouch({first.keyHash, 35}));
  EXPECT_FALSE(queue.tryEnqueueTouch({first.keyHash, 100}));
  release.post();
  ASSERT_TRUE(queue.drain(std::chrono::seconds(5)));

  ZSqliteLRUCache reader(path, 10, nullptr, /*readOnly=*/true);
  const auto a = reader.tryGetNoTouch(first.keyHash);
  const auto c = reader.tryGetNoTouch(third.keyHash);
  ASSERT_TRUE(a);
  ASSERT_TRUE(c);
  EXPECT_EQ(a->lastAccessNs, 35);
  EXPECT_EQ(c->lastAccessNs, 50);
  EXPECT_FALSE(reader.tryGetNoTouch(second.keyHash));
  EXPECT_EQ(queue.stats().droppedOps, 1);
  EXPECT_TRUE(queue.tryEnqueue([](ZSqliteLRUCache&) {}, budget));
}

TEST(ZSqliteAsyncWriteQueue, DrainTimeoutAllowsLateCompletion)
{
  QTemporaryDir tmp;
  ASSERT_TRUE(tmp.isValid());
  folly::Baton<> release;
  folly::Baton<> completed;
  auto cache = std::make_unique<ZSqliteLRUCache>(tmp.filePath(QStringLiteral("queue.sqlite")), 1024);
  ZSqliteAsyncWriteQueue queue(std::move(cache), 1024, QStringLiteral("test"));
  ASSERT_TRUE(queue.tryEnqueue(
    [&](ZSqliteLRUCache&) {
      release.wait();
    },
    0));
  EXPECT_FALSE(queue.drain(std::chrono::milliseconds(0)));
  EXPECT_TRUE(queue.tryEnqueue(
    [&](ZSqliteLRUCache&) {
      completed.post();
    },
    0));
  release.post();
  ASSERT_TRUE(completed.try_wait_for(std::chrono::seconds(5)));
  EXPECT_TRUE(queue.drain(std::chrono::seconds(5)));
}

TEST(ZHttpDiskCache, StoreAndHitNoRange)
{
  QTemporaryDir tmp;
  ASSERT_TRUE(tmp.isValid());

  ZHttpDiskCache cache(tmp.path(), /*maxBytes=*/1024 * 1024);
  ASSERT_TRUE(cache.isEnabled());

  const std::string url = "https://example.invalid/data.bin";
  const ZHttpGetRequest request = makeRequest(url);
  cache.put(request, makeResult({1, 2, 3, 4}));
  ASSERT_TRUE(cache.drainWrites(std::chrono::seconds(5)));

  auto got = cache.tryGet(request);
  ASSERT_TRUE(got.has_value());
  EXPECT_EQ(got->status, 200);
  EXPECT_EQ(got->contentType, "application/octet-stream");
  ASSERT_EQ(got->body.size(), 4u);
  EXPECT_EQ(got->body[0], 1);
  EXPECT_EQ(got->body[1], 2);
  EXPECT_EQ(got->body[2], 3);
  EXPECT_EQ(got->body[3], 4);
}

TEST(ZHttpDiskCache, RangeDifferentiatesEntries)
{
  QTemporaryDir tmp;
  ASSERT_TRUE(tmp.isValid());

  ZHttpDiskCache cache(tmp.path(), /*maxBytes=*/1024 * 1024);
  ASSERT_TRUE(cache.isEnabled());

  const std::string url = "https://example.invalid/data.bin";
  const ZHttpGetRequest hitRequest = makeRequest(url, ZHttpByteRange{.offset = 0, .length = 4});
  const ZHttpGetRequest missRequest = makeRequest(url, ZHttpByteRange{.offset = 4, .length = 4});
  cache.put(hitRequest, makeResult({1, 2, 3, 4}, /*status=*/206));
  ASSERT_TRUE(cache.drainWrites(std::chrono::seconds(5)));

  auto hit = cache.tryGet(hitRequest);
  ASSERT_TRUE(hit.has_value());

  auto miss = cache.tryGet(missRequest);
  EXPECT_FALSE(miss.has_value());
}

TEST(ZHttpDiskCache, CachePartitionDifferentiatesEntries)
{
  QTemporaryDir tmp;
  ASSERT_TRUE(tmp.isValid());

  ZHttpDiskCache cache(tmp.path(), /*maxBytes=*/1024 * 1024);
  ASSERT_TRUE(cache.isEnabled());

  const std::string url = "https://example.invalid/private.bin";
  ZHttpGetRequest partitionA = makeRequest(url, ZHttpByteRange{.offset = 0, .length = 4});
  partitionA.cachePartition = "s3:bucket:us-east-1:ACCESS_A";
  ZHttpGetRequest partitionB = partitionA;
  partitionB.cachePartition = "s3:bucket:us-east-1:ACCESS_B";

  cache.put(partitionA, makeResult({1, 2, 3, 4}, /*status=*/206));
  ASSERT_TRUE(cache.drainWrites(std::chrono::seconds(5)));

  auto hit = cache.tryGet(partitionA);
  ASSERT_TRUE(hit.has_value());

  auto miss = cache.tryGet(partitionB);
  EXPECT_FALSE(miss.has_value());
}

TEST(ZHttpDiskCache, RejectsStatus200RangeEntry)
{
  QTemporaryDir tmp;
  ASSERT_TRUE(tmp.isValid());

  ZHttpDiskCache cache(tmp.path(), /*maxBytes=*/1024 * 1024);
  ASSERT_TRUE(cache.isEnabled());

  const std::string url = "https://example.invalid/data.bin";
  const ZHttpGetRequest request = makeRequest(url, ZHttpByteRange{.offset = 7, .length = 3});
  cache.put(request, makeResult({1, 2, 3, 4}, /*status=*/200));
  ASSERT_TRUE(cache.drainWrites(std::chrono::seconds(5)));

  EXPECT_FALSE(cache.tryGet(request).has_value());
  EXPECT_EQ(countCacheEntries(tmp.path()), 0u);
}

TEST(ZHttpDiskCache, RejectsMismatched206RangeEntry)
{
  QTemporaryDir tmp;
  ASSERT_TRUE(tmp.isValid());

  ZHttpDiskCache cache(tmp.path(), /*maxBytes=*/1024 * 1024);
  ASSERT_TRUE(cache.isEnabled());

  const std::string url = "https://example.invalid/data.bin";
  const ZHttpGetRequest request = makeRequest(url, ZHttpByteRange{.offset = 7, .length = 3});
  cache.put(request, makeResult({1, 2}, /*status=*/206));
  ASSERT_TRUE(cache.drainWrites(std::chrono::seconds(5)));

  EXPECT_FALSE(cache.tryGet(request).has_value());
  EXPECT_EQ(countCacheEntries(tmp.path()), 0u);
}

TEST(ZHttpDiskCache, CorruptEntryIsMissAndRemoved)
{
  QTemporaryDir tmp;
  ASSERT_TRUE(tmp.isValid());

  ZHttpDiskCache cache(tmp.path(), /*maxBytes=*/1024 * 1024);
  ASSERT_TRUE(cache.isEnabled());

  const std::string url = "https://example.invalid/data.bin";
  const ZHttpGetRequest request = makeRequest(url, ZHttpByteRange{.offset = 0, .length = 4});
  cache.put(request, makeResult({1, 2, 3, 4}, /*status=*/206));
  ASSERT_TRUE(cache.drainWrites(std::chrono::seconds(5)));

  const QByteArray keyHash = cacheKeyHashFor(request);
  ASSERT_TRUE(hasEntry(tmp.path(), keyHash));
  ASSERT_TRUE(overwriteEntryPrefix(tmp.path(), keyHash, QByteArray("BADCACHE")));

  auto miss = cache.tryGet(request);
  EXPECT_FALSE(miss.has_value());
  ASSERT_TRUE(cache.drainWrites(std::chrono::seconds(5)));
  EXPECT_FALSE(hasEntry(tmp.path(), keyHash));
}

TEST(ZHttpDiskCache, PrunesOldestEntries)
{
  QTemporaryDir tmp;
  ASSERT_TRUE(tmp.isValid());

  // Small budget to force pruning.
  ZHttpDiskCache cache(tmp.path(), /*maxBytes=*/1000);
  ASSERT_TRUE(cache.isEnabled());

  const std::string url1 = "https://example.invalid/first.bin";
  const std::string url2 = "https://example.invalid/second.bin";
  const ZHttpGetRequest request1 = makeRequest(url1);
  const ZHttpGetRequest request2 = makeRequest(url2);

  cache.put(request1, makeResult(std::vector<uint8_t>(600, 0x11)));
  ASSERT_TRUE(cache.drainWrites(std::chrono::seconds(5)));
  const QByteArray key1 = cacheKeyHashFor(request1);
  ASSERT_TRUE(hasEntry(tmp.path(), key1));
  ASSERT_TRUE(setLastAccessNs(tmp.path(), key1, /*lastAccessNs=*/1));

  cache.put(request2, makeResult(std::vector<uint8_t>(600, 0x22)));
  ASSERT_TRUE(cache.drainWrites(std::chrono::seconds(5)));
  const QByteArray key2 = cacheKeyHashFor(request2);
  ASSERT_TRUE(hasEntry(tmp.path(), key2));

  // After pruning, only the newest entry should remain.
  EXPECT_FALSE(hasEntry(tmp.path(), key1));
  EXPECT_TRUE(hasEntry(tmp.path(), key2));
  EXPECT_EQ(countCacheEntries(tmp.path()), 1u);
}

} // namespace nim
