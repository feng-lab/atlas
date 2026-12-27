#include "zsqliteasyncwritequeue.h"

#include <algorithm>
#include <chrono>
#include <limits>
#include <utility>

#include <folly/synchronization/Baton.h>

namespace nim {

namespace {

constexpr std::chrono::seconds kDropLogMinInterval{10};
// Limit the time a run of cache hits can hold the SQLite writer lock.
constexpr size_t kMaxTouchesPerTransaction = 64;

} // namespace

ZSqliteAsyncWriteQueue::ZSqliteAsyncWriteQueue(std::unique_ptr<ZSqliteLRUCache> cache,
                                               uint64_t maxPendingBytes,
                                               QString debugName)
  : m_debugName(std::move(debugName))
  , m_maxPendingBytes(maxPendingBytes)
  , m_cache(std::move(cache))
{
  m_debugName = m_debugName.trimmed();
  if (m_debugName.isEmpty()) {
    m_debugName = QStringLiteral("<unnamed>");
  }

  if (!m_cache || !m_cache->isOpen() || m_maxPendingBytes == 0) {
    m_cache.reset();
    return;
  }

  auto threadFactory =
    std::make_shared<folly::NamedThreadFactory>(QStringLiteral("SQLiteCacheWriter_%1_").arg(m_debugName).toStdString());
  m_executor = std::make_unique<folly::CPUThreadPoolExecutor>(/*numThreads=*/1, std::move(threadFactory));

  m_enabled.store(true, std::memory_order_release);
}

ZSqliteAsyncWriteQueue::~ZSqliteAsyncWriteQueue()
{
  stop();
}

bool ZSqliteAsyncWriteQueue::isEnabled() const
{
  return m_enabled.load(std::memory_order_acquire);
}

bool ZSqliteAsyncWriteQueue::tryEnqueue(TaskFn fn, uint64_t estimatedBytes)
{
  return tryEnqueueWithFactory(estimatedBytes, [fn = std::move(fn)]() mutable { return std::move(fn); });
}

void ZSqliteAsyncWriteQueue::stop()
{
  std::unique_ptr<folly::CPUThreadPoolExecutor> executor;
  {
    std::scoped_lock lock(m_mu);
    // A permanent database error can disable admission before shutdown.
    if (!m_executor) {
      return;
    }
    m_enabled.store(false, std::memory_order_release);
    m_tailTouches.reset();
    executor = std::move(m_executor);
  }

  executor->stop();
  executor->join();

  std::scoped_lock lock(m_mu);
  m_cache.reset();
  m_pendingBytes.store(0, std::memory_order_release);
}

ZSqliteAsyncWriteQueue::Stats ZSqliteAsyncWriteQueue::stats() const
{
  Stats out;
  out.enqueuedOps = m_enqueuedOps.load(std::memory_order_relaxed);
  out.droppedOps = m_droppedOps.load(std::memory_order_relaxed);
  out.droppedBytes = m_droppedBytes.load(std::memory_order_relaxed);
  return out;
}

bool ZSqliteAsyncWriteQueue::drain(std::chrono::milliseconds timeout)
{
  if (!isEnabled()) {
    return false;
  }

  // The queued signal can run after the caller times out.
  auto baton = std::make_shared<folly::Baton<>>();
  const bool queued = tryEnqueue(
    [baton](ZSqliteLRUCache&) {
      baton->post();
    },
    /*estimatedBytes=*/0);
  if (!queued) {
    return false;
  }
  return baton->try_wait_for(timeout);
}

bool ZSqliteAsyncWriteQueue::tryReserveBytes(uint64_t bytes)
{
  if (!isEnabled()) {
    return false;
  }

  if (bytes == 0) {
    return true;
  }

  if (bytes > m_maxPendingBytes) {
    recordDrop(bytes, "single_task_exceeds_budget");
    return false;
  }

  while (true) {
    uint64_t current = m_pendingBytes.load(std::memory_order_relaxed);
    if (current > m_maxPendingBytes - bytes) {
      recordDrop(bytes, "queue_budget_exceeded");
      return false;
    }
    if (m_pendingBytes.compare_exchange_weak(current, current + bytes, std::memory_order_relaxed)) {
      return true;
    }
  }
}

void ZSqliteAsyncWriteQueue::releaseBytes(uint64_t bytes)
{
  if (bytes == 0) {
    return;
  }
  m_pendingBytes.fetch_sub(bytes, std::memory_order_relaxed);
}

bool ZSqliteAsyncWriteQueue::scheduleReserved(TaskFn fn, uint64_t bytes)
{
  if (!fn) {
    return false;
  }

  std::scoped_lock lock(m_mu);
  if (!m_enabled.load(std::memory_order_acquire) || !m_executor || !m_cache) {
    return false;
  }

  // A put, erase or drain closes the preceding batch in FIFO order.
  m_tailTouches.reset();
  m_executor->add([this, bytes, fn = std::move(fn)]() mutable {
    runTask(std::move(fn), bytes);
  });
  return true;
}

bool ZSqliteAsyncWriteQueue::tryEnqueueTouch(const ZSqliteLRUCache::Touch& hit)
{
  std::scoped_lock lock(m_mu);
  if (!tryReserveBytes(sizeof(hit))) {
    return false;
  }
  try {
    if (m_tailTouches && m_tailTouches->size() < kMaxTouchesPerTransaction) {
      m_tailTouches->push_back(hit);
    } else {
      auto batch = std::make_shared<std::vector<ZSqliteLRUCache::Touch>>();
      batch->push_back(hit);
      // Schedule the first hit immediately. Only combine hits that arrive
      // before the writer is ready, without waiting to fill a transaction.
      m_executor->add([this, batch] {
        {
          std::scoped_lock writerLock(m_mu);
          if (m_tailTouches == batch) {
            m_tailTouches.reset();
          }
        }
        runTask(
          [&](ZSqliteLRUCache& cache) {
            cache.touch(*batch);
          },
          batch->size() * sizeof(ZSqliteLRUCache::Touch));
      });
      m_tailTouches = std::move(batch);
    }
  }
  catch (...) {
    releaseBytes(sizeof(hit));
    return false;
  }
  m_enqueuedOps.fetch_add(1, std::memory_order_relaxed);
  return true;
}

void ZSqliteAsyncWriteQueue::runTask(TaskFn fn, uint64_t bytes)
{
  // The cache stays alive until stop() joins this writer.
  if (isEnabled()) {
    try {
      fn(*m_cache);
    } catch (...) {
      // Best-effort: treat as no-op.
      static std::mutex dropMu;
      static std::chrono::steady_clock::time_point lastDropLog{};
      const auto now = std::chrono::steady_clock::now();
      {
        std::scoped_lock lg(dropMu);
        if (lastDropLog.time_since_epoch() == std::chrono::steady_clock::duration::zero() ||
            (now - lastDropLog) >= kDropLogMinInterval) {
          lastDropLog = now;
          VLOG(1) << "SQLite async write task failed (ignored): cache=" << m_debugName;
        }
      }
    }

    // A closed database never reopens. Stop admitting factories before
    // releasing their budgets, since they may launch compression work.
    if (!m_cache->isOpen()) {
      m_enabled.store(false, std::memory_order_release);
    }
  }
  releaseBytes(bytes);
}

void ZSqliteAsyncWriteQueue::recordDrop(uint64_t bytes, const char* reason)
{
  m_droppedOps.fetch_add(1, std::memory_order_relaxed);
  m_droppedBytes.fetch_add(bytes, std::memory_order_relaxed);
  VLOG(2) << "SQLite async write dropped task: cache=" << m_debugName
          << " reason=" << (reason ? reason : "<unknown>")
          << " bytes=" << bytes
          << " pendingBytes=" << m_pendingBytes.load(std::memory_order_relaxed)
          << " maxPendingBytes=" << m_maxPendingBytes;
}

} // namespace nim
