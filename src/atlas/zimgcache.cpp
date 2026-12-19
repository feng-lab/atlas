#include "zimgcache.h"
#include "zcommandlineflags.h"

#include "zcpuinfo.h"
#include "zpagingmemory.h"
#include <mutex>

#include <QGlobalStatic>

ABSL_FLAG(double,
          atlas_image_cache_memory_proportion,
          nim::ZPagingMemory::tileCachePercent / 100.0,
          "Maximum proportion of RAM for decoded image tiles");

namespace nim {

Q_GLOBAL_STATIC(ZImgCache, imgCache)

ZImgCache& ZImgCache::instance()
{
  return *imgCache;
}

void ZImgCache::removeTiles(std::span<const std::shared_ptr<ZImgSubBlock>> tiles)
{
  // A pack can outlive the cache at shutdown, or never have used it at all.
  if (!imgCache.exists()) {
    return;
  }
  auto& cache = *imgCache;
  for (const auto& tile : tiles) {
    // Cache keys own a reference. Skip the lookup for descriptors owned only by
    // this pack, which can be nearly the entire index of a large file.
    if (tile.use_count() > 1) {
      cache.remove(tile);
    }
  }
}

void ZImgCache::trimAfterReadBatch()
{
  // The batch has joined. Concurrent readers can share a trim.
  static std::mutex mutex;
  std::unique_lock lock(mutex, std::try_to_lock);
  if (!lock || !imgCache.exists()) {
    return;
  }
  auto& cache = *imgCache;
  const auto bytes = cache.size();
  if (bytes == 0) {
    return;
  }
  const auto memory = ZPagingMemory::sample();
  if (!memory) {
    return; // Keep the configured limits if the OS cannot report usage.
  }
  static ZPagingMemory::PressureHistory history; // Protected by mutex.
  const auto trim = memory->tileBytesToTrim(bytes, history);
  if (trim > 0) {
    cache.trimMemoryTo(bytes - trim);
    VLOG(1) << fmt::format("Paging memory trim: process={} shortfall={} requested={} tiles_before={} tiles_after={}",
                           memory->processBytes,
                           memory->shortfallBytes,
                           trim,
                           bytes,
                           cache.size());
  }
}

ZImgCache::ZImgCache(bool canSkipDestructor)
  : ZParentImgCache(ZCpuInfo::instance().nPhysicalRAM * absl::GetFlag(FLAGS_atlas_image_cache_memory_proportion),
                    ZCpuInfo::instance().nLogicalCores * 2,
                    canSkipDestructor)
{}

} // namespace nim
