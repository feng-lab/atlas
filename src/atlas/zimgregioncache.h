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
};

// NOTE: We use a stable dataset fingerprint (not a ZImgPack pointer) so that
// in-memory and disk cache keys match across Atlas processes and sessions.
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
  std::shared_ptr<ZImg> image;
  std::optional<double> sourceMaximum;
};

using ZParentImgRegionCache = ZConcurrentLRUCache<ImageRegionCacheHashKeyType, ZCachedImgRegion>;

class ZImgRegionCache : public ZParentImgRegionCache
{
public:
  static ZImgRegionCache& instance();

  explicit ZImgRegionCache(bool canSkipDestructor = false);

  [[nodiscard]] std::shared_ptr<ZImg> insertOrGet(const ImageRegionCacheHashKeyType& key, ZCachedImgRegion region)
  {
    CHECK(region.image);
    const auto bytes = region.image->byteNumber();
    return ZParentImgRegionCache::insertOrGet(key, std::move(region), bytes).image;
  }
};

} // namespace nim
