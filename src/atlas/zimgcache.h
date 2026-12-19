#pragma once

#include "zimg.h"
#include "zconcurrentlrucache.h"

#include <span>
#include <tuple>

namespace nim {

// A pack address and tile index can both be reused after closing an image.
// Keep the actual tile alive for as long as its decoded pixels are cached.
// Tuple hashing mixes the aligned pointer bits before the LRU chooses a segment.
using ImageCacheHashKeyType = std::tuple<std::shared_ptr<ZImgSubBlock>>;
using ZParentImgCache = ZConcurrentLRUCache<ImageCacheHashKeyType, std::shared_ptr<ZImg>>;

class ZImgCache : public ZParentImgCache
{
public:
  using FindStategy = ZParentImgCache::FindStrategy;

  static ZImgCache& instance();
  static void trimAfterReadBatch();
  static void removeTiles(std::span<const std::shared_ptr<ZImgSubBlock>> tiles);

  explicit ZImgCache(bool canSkipDestructor = false);

  void insert(const ImageCacheHashKeyType& key, const std::shared_ptr<ZImg>& object)
  {
    ZParentImgCache::insert(key, object, object->byteNumber());
  }

  // never return nullptr, throw ZException on error
  std::shared_ptr<ZImg> getOrRead(const ImageCacheHashKeyType& key,
                                  FindStategy findStategy = FindStategy::UpdateLRUList,
                                  /*optional*/ bool* didRead = nullptr)
  {
    const auto& [tile] = key;
    CHECK(tile);
    if (auto resOpt = find(key, findStategy); resOpt) {
      if (didRead) {
        *didRead = false;
      }
      return resOpt.value();
    } else {
      auto res = tile->read();
      insert(key, res);
      if (didRead) {
        *didRead = true;
      }
      return res;
    }
  }

  std::shared_ptr<ZImg> get(const ImageCacheHashKeyType& key, FindStategy findStategy = FindStategy::UpdateLRUList)
  {
    return find(key, findStategy).value_or(std::shared_ptr<ZImg>());
  }

  bool contains(const ImageCacheHashKeyType& key, FindStategy findStategy = FindStategy::UpdateLRUList)
  {
    return find(key, findStategy).has_value();
  }
};

} // namespace nim
