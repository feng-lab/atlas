#pragma once

#include "zimg.h"
#include "zconcurrentlrucache.h"

#include <array>
#include <cstdint>
#include <optional>
#include <utility>

namespace nim {

enum class ZImgRegionCacheSourceKind : uint8_t
{
  File = 0,
  Neuroglancer = 1,
  FilePreview = 2, // Shares the memory budget. Only the preview database persists it.
  ResidentPreview = 3, // In-memory resize of one loaded pack, independent of file pyramid levels.
};

// Persistent entries use a stable dataset fingerprint across processes.
// Resident previews use a process-local identity in the same field.
using ImageRegionCacheHashKeyType = std::tuple<std::array<uint8_t, 32>,
                                               ZImgRegionCacheSourceKind,
                                               index_t,
                                               index_t,
                                               index_t,
                                               index_t,
                                               index_t,
                                               size_t,
                                               size_t,
                                               size_t,
                                               size_t,
                                               size_t,
                                               size_t,
                                               size_t,
                                               uint32_t,
                                               uint32_t,
                                               uint32_t,
                                               double,
                                               double>;

struct ZCachedImgRegion
{
  // A null image denotes a measured empty region for this exact display range.
  std::shared_ptr<ZImg> image;
  std::optional<double> sourceMaximum;

  [[nodiscard]] size_t cacheBytes() const
  {
    CHECK(image || sourceMaximum);
    // Bound empty entries too. The map and LRU list each retain a key.
    return image ? image->byteNumber() : 2 * sizeof(ImageRegionCacheHashKeyType) + sizeof(ZCachedImgRegion);
  }
};

using ZParentImgRegionCache = ZConcurrentLRUCache<ImageRegionCacheHashKeyType, ZCachedImgRegion>;

class ZImgRegionCache : public ZParentImgRegionCache
{
public:
  static ZImgRegionCache& instance();

  explicit ZImgRegionCache(bool canSkipDestructor = false);

  [[nodiscard]] std::shared_ptr<ZImg> insertOrGet(const ImageRegionCacheHashKeyType& key, ZCachedImgRegion region)
  {
    const auto bytes = region.cacheBytes();
    return ZParentImgRegionCache::insertOrGet(key, std::move(region), bytes).image;
  }

private:
  ZImgRegionCache(size_t budgetBytes, bool canSkipDestructor);
};

} // namespace nim
