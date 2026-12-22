#pragma once

#include "zimg.h"
#include "zconcurrentlrucache.h"

#include <array>
#include <cstdint>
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

using ZParentImgRegionCache = ZConcurrentLRUCache<ImageRegionCacheHashKeyType, std::shared_ptr<ZImg>>;

class ZImgRegionCache : public ZParentImgRegionCache
{
public:
  using FindStategy = ZParentImgRegionCache::FindStrategy;

  static ZImgRegionCache& instance();

  explicit ZImgRegionCache(bool canSkipDestructor = false);

  [[nodiscard]] std::shared_ptr<ZImg> insertOrGet(const ImageRegionCacheHashKeyType& key, std::shared_ptr<ZImg> object)
  {
    CHECK(object);
    const auto bytes = object->byteNumber();
    return ZParentImgRegionCache::insertOrGet(key, std::move(object), bytes);
  }

  std::shared_ptr<ZImg> get(const ImageRegionCacheHashKeyType& key,
                            FindStategy findStategy = FindStategy::UpdateLRUList)
  {
    return find(key, findStategy).value_or(std::shared_ptr<ZImg>());
  }

  bool contains(const ImageRegionCacheHashKeyType& key, FindStategy findStategy = FindStategy::UpdateLRUList)
  {
    return find(key, findStategy).has_value();
  }
};

} // namespace nim
