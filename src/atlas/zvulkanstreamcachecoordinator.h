#pragma once

#include "z3drenderervulkanbackend.h"

#include <folly/ScopeGuard.h>

#include <map>
#include <optional>
#include <set>
#include <unordered_map>
#include <utility>

namespace nim {

template<typename CacheKey, typename CacheEntry, typename PendingUploadBinding>
class ZVulkanStreamCacheCoordinator
{
  // All geometry and appearance keys sort by stream first. Search by that
  // prefix so we include every segment and material, even when a key's
  // default field values would sort after some of its variants.
  struct CacheOrder
  {
    using is_transparent = void;

    bool operator()(const CacheKey& a, const CacheKey& b) const
    {
      return a < b;
    }

    bool operator()(const CacheKey& key, uint64_t stream) const
    {
      return key.streamKey < stream;
    }

    bool operator()(uint64_t stream, const CacheKey& key) const
    {
      return stream < key.streamKey;
    }
  };

public:
  using StaticCacheMap = std::map<CacheKey, CacheEntry, CacheOrder>;
  using PendingUploadMap = std::map<CacheKey, PendingUploadBinding, CacheOrder>;

  void resetFrame()
  {
    m_pendingKeys.clear();
    m_pendingUploads.clear();
  }

  template<typename ReleaseEntryFn>
  void evictStream(uint64_t streamKey, ReleaseEntryFn&& releaseEntry)
  {
    if (streamKey == 0) {
      return;
    }

    m_pendingKeys.erase(m_pendingKeys.lower_bound(streamKey), m_pendingKeys.upper_bound(streamKey));
    m_pendingUploads.erase(m_pendingUploads.lower_bound(streamKey), m_pendingUploads.upper_bound(streamKey));
    for (auto it = m_staticCache.lower_bound(streamKey);
         it != m_staticCache.end() && it->first.streamKey == streamKey;) {
      releaseEntry(it->second);
      it = m_staticCache.erase(it);
    }
  }

  [[nodiscard]] CacheEntry* findEntry(const CacheKey& key)
  {
    auto it = m_staticCache.find(key);
    return it != m_staticCache.end() ? &it->second : nullptr;
  }

  [[nodiscard]] const CacheEntry* findEntry(const CacheKey& key) const
  {
    auto it = m_staticCache.find(key);
    return it != m_staticCache.end() ? &it->second : nullptr;
  }

  CacheEntry& ensureEntry(const CacheKey& key)
  {
    return m_staticCache.try_emplace(key).first->second;
  }

  [[nodiscard]] std::pair<CacheEntry&, bool> tryEmplaceEntry(const CacheKey& key)
  {
    auto [it, inserted] = m_staticCache.try_emplace(key);
    return {it->second, inserted};
  }

  [[nodiscard]] bool hasPendingCopy(const CacheKey& key) const
  {
    return m_pendingKeys.contains(key);
  }

  void markPendingCopy(const CacheKey& key)
  {
    m_pendingKeys.insert(key);
  }

  [[nodiscard]] const PendingUploadBinding* findPendingUpload(const CacheKey& key) const
  {
    auto it = m_pendingUploads.find(key);
    return it != m_pendingUploads.end() ? &it->second : nullptr;
  }

  void rememberPendingUploadBinding(const CacheKey& key, const PendingUploadBinding& binding)
  {
    m_pendingUploads[key] = binding;
  }

  template<typename BytesForEntryFn>
  [[nodiscard]] size_t staticBytesForStream(uint64_t streamKey,
                                            Z3DRendererVulkanBackend::StaticPressureDomain domain,
                                            BytesForEntryFn&& bytesForEntry) const
  {
    size_t bytes = 0;
    for (auto it = m_staticCache.lower_bound(streamKey); it != m_staticCache.end() && it->first.streamKey == streamKey;
         ++it) {
      bytes += bytesForEntry(it->second, domain);
    }
    return bytes;
  }

private:
  StaticCacheMap m_staticCache;
  std::set<CacheKey, CacheOrder> m_pendingKeys;
  PendingUploadMap m_pendingUploads;
};

class ZVulkanStaticStreamUsageTracker
{
public:
  explicit ZVulkanStaticStreamUsageTracker(Z3DRendererVulkanBackend::StaticCacheOwner owner)
    : m_owner(owner)
  {}

  // Growing a static arena can synchronously evict a whole stream, including
  // other segments and a partially allocated replacement. Keep map references
  // valid through the update without extending the stream's eviction age.
  [[nodiscard]] auto protectDuringUpdate(uint64_t streamKey)
  {
    CHECK_NE(streamKey, 0u);
    CHECK_EQ(m_updatingStream, 0u);
    m_updatingStream = streamKey;
    return folly::makeGuard([this]() noexcept {
      m_updatingStream = 0;
    });
  }

  void eraseStream(uint64_t streamKey)
  {
    if (streamKey == 0) {
      return;
    }
    m_streamLastUsedEpoch.erase(streamKey);
  }

  void touch(uint64_t streamKey, uint64_t currentEpoch)
  {
    if (streamKey == 0) {
      return;
    }
    m_streamLastUsedEpoch[streamKey] = currentEpoch;
  }

  template<typename BytesForStreamFn>
  [[nodiscard]] std::optional<Z3DRendererVulkanBackend::StaticPressureEvictionCandidate>
  oldestEvictableStaticStream(Z3DRendererVulkanBackend::StaticPressureDomain domain,
                              uint64_t protectedEpoch,
                              BytesForStreamFn&& bytesForStream) const
  {
    std::optional<Z3DRendererVulkanBackend::StaticPressureEvictionCandidate> candidate;
    for (const auto& [streamKey, lastUsedEpoch] : m_streamLastUsedEpoch) {
      if (streamKey == m_updatingStream || lastUsedEpoch >= protectedEpoch) {
        continue;
      }
      const size_t bytes = bytesForStream(streamKey, domain);
      if (bytes == 0) {
        continue;
      }
      if (!candidate || lastUsedEpoch < candidate->lastUsedEpoch ||
          (lastUsedEpoch == candidate->lastUsedEpoch && bytes > candidate->bytes)) {
        candidate = Z3DRendererVulkanBackend::StaticPressureEvictionCandidate{.owner = m_owner,
                                                                              .streamKey = streamKey,
                                                                              .lastUsedEpoch = lastUsedEpoch,
                                                                              .bytes = bytes};
      }
    }
    return candidate;
  }

private:
  Z3DRendererVulkanBackend::StaticCacheOwner m_owner;
  uint64_t m_updatingStream = 0;
  std::unordered_map<uint64_t, uint64_t> m_streamLastUsedEpoch;
};

} // namespace nim
