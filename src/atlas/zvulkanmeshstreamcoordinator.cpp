#include "zvulkanmeshstreamcoordinator.h"

#include "zvulkanstaticpromotionutils.h"

namespace nim {
namespace {

size_t staticSliceBytes(const Z3DRendererVulkanBackend::StaticSlice& slice)
{
  return slice ? slice.size : 0u;
}

} // namespace

ZVulkanMeshStreamCoordinator::ZVulkanMeshStreamCoordinator(Z3DRendererVulkanBackend& backend)
  : m_backend(backend)
  , m_streamUsageTracker(Z3DRendererVulkanBackend::StaticCacheOwner::Mesh)
{}

void ZVulkanMeshStreamCoordinator::resetFrame()
{
  m_streamCache.resetFrame();
}

void ZVulkanMeshStreamCoordinator::evictStream(uint64_t streamKey)
{
  if (streamKey == 0) {
    return;
  }

  m_streamUsageTracker.eraseStream(streamKey);
  m_streamCache.evictStream(streamKey, [this](CacheEntry& entry) {
    releaseActiveSlices(entry);
    clearReplacement(entry);
  });
}

void ZVulkanMeshStreamCoordinator::touchStaticStream(uint64_t streamKey)
{
  m_streamUsageTracker.touch(streamKey, m_backend.currentStaticCacheEpoch());
}

size_t ZVulkanMeshStreamCoordinator::staticBytesForStream(uint64_t streamKey,
                                                          Z3DRendererVulkanBackend::StaticPressureDomain domain) const
{
  return m_streamCache.staticBytesForStream(
    streamKey,
    domain,
    [](const CacheEntry& entry, Z3DRendererVulkanBackend::StaticPressureDomain cacheDomain) {
      if (cacheDomain == Z3DRendererVulkanBackend::StaticPressureDomain::Vertex) {
        return staticSliceBytes(entry.vbPos) + staticSliceBytes(entry.vbNorm) + staticSliceBytes(entry.vbColor) +
               staticSliceBytes(entry.vbTex) + staticSliceBytes(entry.replacement.vbPos) +
               staticSliceBytes(entry.replacement.vbNorm) + staticSliceBytes(entry.replacement.vbColor) +
               staticSliceBytes(entry.replacement.vbTex);
      }
      return staticSliceBytes(entry.ib) + staticSliceBytes(entry.replacement.ib);
    });
}

std::optional<Z3DRendererVulkanBackend::StaticPressureEvictionCandidate>
ZVulkanMeshStreamCoordinator::oldestEvictableStaticStream(Z3DRendererVulkanBackend::StaticPressureDomain domain,
                                                          uint64_t protectedEpoch) const
{
  return m_streamUsageTracker.oldestEvictableStaticStream(
    domain,
    protectedEpoch,
    [this](uint64_t streamKey, Z3DRendererVulkanBackend::StaticPressureDomain cacheDomain) {
      return staticBytesForStream(streamKey, cacheDomain);
    });
}

ZVulkanMeshStreamCoordinator::CacheEntry* ZVulkanMeshStreamCoordinator::findEntry(const CacheKey& key)
{
  return m_streamCache.findEntry(key);
}

const ZVulkanMeshStreamCoordinator::CacheEntry* ZVulkanMeshStreamCoordinator::findEntry(const CacheKey& key) const
{
  return m_streamCache.findEntry(key);
}

ZVulkanMeshStreamCoordinator::CacheEntry& ZVulkanMeshStreamCoordinator::ensureEntry(const CacheKey& key)
{
  return m_streamCache.ensureEntry(key);
}

const ZVulkanMeshStreamCoordinator::PendingUploadBinding*
ZVulkanMeshStreamCoordinator::findPendingUpload(const CacheKey& key) const
{
  return m_streamCache.findPendingUpload(key);
}

void ZVulkanMeshStreamCoordinator::rememberPendingUploadBinding(const CacheKey& key,
                                                                const PendingUploadBinding& binding)
{
  m_streamCache.rememberPendingUploadBinding(key, binding);
}

bool ZVulkanMeshStreamCoordinator::CacheEntry::canReuseUpload(const StreamState& state,
                                                              Z3DRendererVulkanBackend::UploadPageUse page,
                                                              vk::DeviceSize offset) const
{
  return page.previous != 0 && uploadPageUse == page.previous && uploadOffset == offset && latestState == state;
}

bool ZVulkanMeshStreamCoordinator::pendingUploadMatches(const PendingUploadBinding& pending,
                                                        const StreamState& state) const
{
  const bool texLayoutSame = (!state.hasTex && !pending.tex.buffer) || (state.hasTex && pending.tex.buffer);
  const bool buffersOk = pending.pos.buffer && pending.norm.buffer && pending.color.buffer && texLayoutSame &&
                         ((state.indexCount == 0) || pending.index.buffer);
  return pending.state == state && buffersOk;
}

bool ZVulkanMeshStreamCoordinator::activeEntryMatches(const CacheEntry& entry, const StreamState& state) const
{
  const bool texLayoutSame = !state.hasTex || static_cast<bool>(entry.vbTex);
  const bool buffersOk = static_cast<bool>(entry.vbPos) && static_cast<bool>(entry.vbNorm) &&
                         static_cast<bool>(entry.vbColor) && texLayoutSame &&
                         ((state.indexCount == 0) || static_cast<bool>(entry.ib));
  return entry.promoted && entry.activeState == state && buffersOk;
}

void ZVulkanMeshStreamCoordinator::releaseActiveSlices(CacheEntry& entry)
{
  vulkan::releaseStaticSlices(m_backend, {&entry.vbPos, &entry.vbNorm, &entry.vbColor, &entry.vbTex, &entry.ib});
}

void ZVulkanMeshStreamCoordinator::clearReplacement(CacheEntry& entry)
{
  vulkan::releaseStaticSlices(m_backend,
                              {&entry.replacement.vbPos,
                               &entry.replacement.vbNorm,
                               &entry.replacement.vbColor,
                               &entry.replacement.vbTex,
                               &entry.replacement.ib});
  entry.replacement = {};
}

void ZVulkanMeshStreamCoordinator::activateReplacement(CacheEntry& entry)
{
  CHECK(entry.replacement.readyToActivate) << "activateReplacement called before replacement copy completed";
  Z3DRendererVulkanBackend::StaticSlice oldVbPos = entry.vbPos;
  Z3DRendererVulkanBackend::StaticSlice oldVbNorm = entry.vbNorm;
  Z3DRendererVulkanBackend::StaticSlice oldVbColor = entry.vbColor;
  Z3DRendererVulkanBackend::StaticSlice oldVbTex = entry.vbTex;
  Z3DRendererVulkanBackend::StaticSlice oldIb = entry.ib;
  entry.vbPos = entry.replacement.vbPos;
  entry.vbNorm = entry.replacement.vbNorm;
  entry.vbColor = entry.replacement.vbColor;
  entry.vbTex = entry.replacement.vbTex;
  entry.ib = entry.replacement.ib;
  entry.activeState = entry.replacement.state;
  entry.promoted = true;
  entry.usedStaticOnce = false;
  entry.replacement = {};
  vulkan::releaseStaticSlices(m_backend, {&oldVbPos, &oldVbNorm, &oldVbColor, &oldVbTex, &oldIb});
}

void ZVulkanMeshStreamCoordinator::pinActiveSlicesForActiveSubmission(const CacheEntry& entry)
{
  vulkan::pinStaticSlicesForActiveSubmission(m_backend,
                                             {&entry.vbPos, &entry.vbNorm, &entry.vbColor, &entry.vbTex, &entry.ib});
}

} // namespace nim
