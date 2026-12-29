#pragma once

#include "zglmutils.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace nim {

class Z3DImg;
class ZImg;
class ZVulkanDevice;
class ZVulkanTexture;

// Vulkan-only GPU residency broker.
//
// The device owns one broker for large evictable Vulkan resources. It owns
// host-restorable managed textures directly and coordinates other resource
// classes through registered providers, giving render paths a driver-like
// contract: request resident resources, pin them for the submission, and let
// the broker reclaim cold/unpinned backing when device-local memory is tight.
class ZVulkanResidencyManager final
{
public:
  enum class TextureKind : uint8_t
  {
    PagedImageCacheR8 = 0,
    DenseVolume,
    DenseImage2DR8,
  };

  enum class ResourceClass : uint8_t
  {
    TransientUploadPage,
    ScratchBacking,
    StaticGeometry,
    PagedImageMetadataTexture,
    DenseImageTexture,
    DenseVolumeTexture,
    PagedImageCacheR8,
    ReadbackStaging,
    PersistentCompositorTarget,
  };

  struct TextureKey
  {
    const void* owner = nullptr;
    TextureKind kind = TextureKind::PagedImageCacheR8;
    uint32_t index = 0;

    bool operator==(const TextureKey& other) const
    {
      return owner == other.owner && kind == other.kind && index == other.index;
    }
  };

  struct ReclaimStats
  {
    uint32_t resourcesReleased = 0;
    uint64_t bytesReleased = 0;

    void add(const ReclaimStats& other)
    {
      resourcesReleased += other.resourcesReleased;
      bytesReleased += other.bytesReleased;
    }
  };

  enum class ReclaimScope : uint8_t
  {
    PressureLadder,
    RequestedClassOnly,
  };

  struct ReclaimRequest
  {
    ResourceClass requestClass = ResourceClass::PersistentCompositorTarget;
    uint64_t requestedBytes = 0;
    bool force = false;
    std::string_view reason{};
    ReclaimScope scope = ReclaimScope::PressureLadder;
  };

  struct AllocationPressure
  {
    uint64_t usageBytes = 0;
    uint64_t budgetBytes = 0;
    uint64_t allocationBytes = 0;
    uint64_t reclaimBytes = 0;

    [[nodiscard]] bool needsReclaim() const
    {
      return reclaimBytes > 0u;
    }
  };

  struct ResourceReport
  {
    ResourceClass resourceClass = ResourceClass::PersistentCompositorTarget;
    uint32_t residentObjects = 0;
    uint32_t pinnedObjects = 0;
    uint64_t residentBytes = 0;
    std::string label;
  };

  struct PagingMemoryStats
  {
    // Logical entries and distinct payloads for this device's paged shadows
    // and the process-wide in-memory region cache. Exclude object overhead.
    uint64_t shadowBlocks = 0;
    uint64_t uniqueShadowBlocks = 0;
    uint64_t shadowBytes = 0;
    uint64_t regionBlocks = 0;
    uint64_t uniqueRegionBlocks = 0;
    uint64_t regionBytes = 0;
    uint64_t sharedBlocks = 0;
    uint64_t sharedBytes = 0;
    uint64_t uniqueHostBytes = 0;

    // Distinct payloads in the requested owner/channel, already included above.
    uint64_t channelShadowBytes = 0;
    uint64_t channelSharedBytes = 0;

    // Process-wide capacities in use and lifetime LRU removals. The source
    // cache holds decoded tiles, separate from the converted region cache.
    uint64_t regionEvictions = 0;
    uint64_t regionEvictedBytes = 0;
    uint64_t sourceTileBytes = 0;
    uint64_t sourceTileEvictions = 0;
    uint64_t sourceTileEvictedBytes = 0;

    // Resident totals cover broker-reported classes subject to the strict
    // budget. Host-visible staging capacities are reported separately.
    uint64_t gpuBudgetBytes = 0;
    uint64_t gpuResidentBytes = 0;
    uint64_t gpuImageCacheBytes = 0;
    uint64_t gpuMetadataBytes = 0;
    uint64_t gpuScratchBytes = 0;
    uint64_t gpuUploadBytes = 0;
    uint64_t gpuImmediateUploadBytes = 0;
    uint64_t gpuReadbackBytes = 0;
  };

  struct EvictionCandidate
  {
    ResourceClass resourceClass = ResourceClass::PersistentCompositorTarget;
    uint32_t priority = 0;
    uint64_t residentBytes = 0;
    uint64_t lastUsedEpoch = 0;
    uint32_t pinCount = 0;
    bool restoreAvailable = true;
    uint64_t userKey0 = 0;
    uint64_t userKey1 = 0;
    std::string label;
  };

  struct ResourceProvider
  {
    ResourceClass resourceClass = ResourceClass::PersistentCompositorTarget;
    uint32_t priority = 0;
    const void* owner = nullptr;
    std::string label;
    std::function<ReclaimStats(const ReclaimRequest&)> reclaim;
    std::function<std::vector<EvictionCandidate>(const ReclaimRequest&)> collectCandidates;
    std::function<ReclaimStats(const EvictionCandidate&, const ReclaimRequest&)> evictCandidate;
    std::function<ResourceReport()> report;
  };

  using ResourceProviderId = uint64_t;

  class TextureProtectionScope final
  {
  public:
    TextureProtectionScope() = default;
    TextureProtectionScope(ZVulkanResidencyManager* manager, std::vector<ZVulkanTexture*> textures);
    ~TextureProtectionScope();

    TextureProtectionScope(const TextureProtectionScope&) = delete;
    TextureProtectionScope& operator=(const TextureProtectionScope&) = delete;
    TextureProtectionScope(TextureProtectionScope&& other) noexcept;
    TextureProtectionScope& operator=(TextureProtectionScope&& other) noexcept;

  private:
    void release();

    ZVulkanResidencyManager* m_manager = nullptr;
    std::vector<ZVulkanTexture*> m_textures;
  };

  explicit ZVulkanResidencyManager(ZVulkanDevice& device);
  ~ZVulkanResidencyManager();

  ZVulkanResidencyManager(const ZVulkanResidencyManager&) = delete;
  ZVulkanResidencyManager& operator=(const ZVulkanResidencyManager&) = delete;

  // Ensure a paged image-cache texture (R8 3D) is resident and ready for sampling.
  // The returned pointer is owned by the manager.
  [[nodiscard]] ZVulkanTexture* pagedImageCacheTexture(Z3DImg& owner, uint32_t channel, glm::uvec3 cacheSize);

  // Record an image-cache block upload in the CPU shadow used to restore paged
  // cache backing after Vulkan memory-pressure eviction.
  void recordPagedImageCacheBlockUpload(Z3DImg& owner,
                                        uint32_t channel,
                                        const glm::uvec4& pageTableEntryKey,
                                        glm::uvec3 extent,
                                        std::shared_ptr<const ZImg> imageBlock);

  void recordPagedImageCacheBlockRestoredFromShadow(Z3DImg& owner,
                                                    uint32_t channel,
                                                    const glm::uvec4& pageTableEntryKey,
                                                    glm::uvec3 extent);

  // An empty handle means the brick is absent or needs a different conversion.
  // Keep the returned pixels alive through the upload, even if the cache is reclaimed.
  [[nodiscard]] std::shared_ptr<const ZImg> findPagedImageCacheBlockShadow(Z3DImg& owner,
                                                                           uint32_t channel,
                                                                           const glm::uvec4& pageTableEntryKey,
                                                                           glm::uvec3 extent);

  // Packed volumes share one texture with a fixed lane per source channel,
  // independent of visibility. Other volumes use one R8 texture per channel.
  [[nodiscard]] bool usesPackedVolume(const Z3DImg& owner) const;
  [[nodiscard]] ZVulkanTexture* denseVolumeTexture(Z3DImg& owner, uint32_t channel);

  // Ensure a host-backed R8 2D image texture is resident. This uses the same
  // broker-managed lifetime as dense volume textures, so 2D image rendering is
  // not a separate always-resident path.
  [[nodiscard]] ZVulkanTexture*
  denseImage2DTexture(Z3DImg& owner, uint32_t channel, std::shared_ptr<const ZImg> image, uint64_t generation);

  // Pin/unpin a managed texture by pointer. Pinning prevents eviction. These are
  // intended to be scoped to a GPU submission fence by the Vulkan backend.
  [[nodiscard]] bool pinIfManaged(ZVulkanTexture* texture);
  void unpinIfManaged(ZVulkanTexture* texture);

  // Temporarily protect managed textures while assembling a submission hot set.
  // Protection prevents the broker from evicting one hot texture while another
  // hot texture is being restored. It is CPU-side only; callers must still pin
  // textures for the actual GPU submission.
  [[nodiscard]] TextureProtectionScope protectTextures(std::span<ZVulkanTexture* const> textures);
  // Protect existing brick content while its metadata is being uploaded. A
  // metadata-only refresh must not allocate a missing R8 cache.
  [[nodiscard]] TextureProtectionScope protectResidentPagedImageCache(const Z3DImg& owner, size_t channel);
  [[nodiscard]] bool ensureResidentIfManaged(ZVulkanTexture* texture, std::string_view reason);

  // Last-resort memory-pressure hook for non-texture allocation failures. Callers
  // must have reached a point where unpinned textures are not referenced by
  // in-flight submissions.
  [[nodiscard]] ReclaimStats reclaimMemory(const ReclaimRequest& request);

  [[nodiscard]] ResourceProviderId registerResourceProvider(ResourceProvider provider);
  void unregisterResourceProvider(ResourceProviderId id);

  [[nodiscard]] std::vector<ResourceReport> memoryReports() const;
  // Opt-in diagnostic on the device owner thread. Scans both host caches.
  [[nodiscard]] PagingMemoryStats pagingMemoryStats(std::optional<TextureKey> channel = std::nullopt) const;
  [[nodiscard]] std::string describeMemoryByClass() const;
  [[nodiscard]] std::string describeMemoryByLabel() const;
  [[nodiscard]] uint64_t effectiveBrokerBudgetBytes() const;
  [[nodiscard]] bool strictBudgetActive() const;
  [[nodiscard]] AllocationPressure allocationPressureFor(uint64_t allocationBytes) const;

  [[nodiscard]] static std::string_view resourceClassName(ResourceClass resourceClass);
  [[nodiscard]] static bool resourceClassCountsAgainstStrictBudget(ResourceClass resourceClass);

  // Release all managed textures belonging to owner. Intended to be called from
  // owner destruction callbacks.
  void releaseOwner(const void* owner);

private:
  struct TextureKeyHash
  {
    size_t operator()(const TextureKey& key) const noexcept;
  };

  struct DenseAllocation
  {
    uint64_t bytes = 0;
    bool componentUpdates = false;
  };

  struct DenseSource
  {
    std::array<std::shared_ptr<const ZImg>, 4> planes;
    std::array<uint64_t, 4> generations{};
    uint32_t count = 1;
    DenseAllocation allocation;
  };

  struct ManagedTexture
  {
    struct PagedBlockKey
    {
      uint32_t x = 0;
      uint32_t y = 0;
      uint32_t z = 0;
      uint32_t level = 0;

      bool operator==(const PagedBlockKey& other) const
      {
        return x == other.x && y == other.y && z == other.z && level == other.level;
      }
    };

    struct PagedBlockKeyHash
    {
      size_t operator()(const PagedBlockKey& key) const noexcept;
    };

    // A logical block can map to different R8 bytes after range or LOD changes.
    // Keep one conversion per position so edits do not grow the shadow map.
    struct BlockConversion
    {
      glm::dvec2 displayRange;
      glm::uvec3 sourceScale;
      glm::uvec3 extent;

      bool operator==(const BlockConversion&) const = default;
    };

    struct HostBlockShadow
    {
      BlockConversion conversion{};
      std::shared_ptr<const ZImg> imageBlock;
    };

    TextureKey key{};
    glm::uvec3 logicalSize{0u};
    std::unique_ptr<ZVulkanTexture> texture;

    DenseSource source;
    // Only the current GPU allocation counts. Host shadows can survive eviction.
    bool hasUploadedBlocks = false;
    uint64_t lastUsedTick = 0;
    uint32_t pinCount = 0;
    std::unordered_map<PagedBlockKey, HostBlockShadow, PagedBlockKeyHash> hostBlocks;
  };

  struct ResourceProviderRecord
  {
    ResourceProvider provider;
    uint32_t refCount = 1;
  };

  [[nodiscard]] uint64_t effectiveResidencyBudgetBytesLocked() const;
  [[nodiscard]] uint64_t managedResidentBytesLocked() const;
  void ensurePagedImageCacheResidentLocked(const TextureKey& key, ManagedTexture& record, glm::uvec3 cacheSize);
  [[nodiscard]] DenseAllocation packedVolumeAllocation(const Z3DImg& owner) const;
  [[nodiscard]] ZVulkanTexture* denseTexture(Z3DImg& owner, TextureKey key, DenseSource source);
  void ensureDenseImageResidentLocked(ManagedTexture& record, DenseSource source);

  void evictForBudgetLocked(const TextureKey& excludeKey,
                            ResourceClass requestClass,
                            uint64_t bytesNeeded,
                            std::string_view reason);
  void enforceBudgetAfterManagedAllocationLocked(ResourceClass requestClass,
                                                 uint64_t allocationBytes,
                                                 std::string_view reason) const;
  [[nodiscard]] uint64_t evictLeastRecentlyUsedLocked(const TextureKey& excludeKey);
  void evictLocked(ManagedTexture& victim);
  [[nodiscard]] bool textureProtectedLocked(const ManagedTexture& record) const;
  void releaseTextureProtections(std::span<ZVulkanTexture* const> textures);
  [[nodiscard]] ReclaimStats
  reclaimManagedTexturesLocked(ResourceClass resourceClass, uint64_t targetBytes, std::string_view reason);
  [[nodiscard]] ResourceReport managedTextureReportLocked(ResourceClass resourceClass) const;

  [[nodiscard]] ManagedTexture& ensureRecordLocked(const TextureKey& key);
  void resetRecordForSizeLocked(ManagedTexture& record, glm::uvec3 cacheSize);
  void registerImageOwnerDestructionCallbackLocked(Z3DImg& owner);
  [[nodiscard]] AllocationPressure allocationPressureForLocked(uint64_t allocationBytes) const;
  void
  reclaimBeforeManagedTextureAllocation(ResourceClass requestClass, uint64_t allocationBytes, std::string_view reason);

  ZVulkanDevice& m_device;
  const uint64_t m_packedVolumeLimit;
  mutable std::map<std::array<uint32_t, 4>, DenseAllocation> m_packedVolumeAllocations;
  std::shared_ptr<std::atomic_bool> m_aliveFlag;
  mutable std::mutex m_mutex;
  std::unordered_map<TextureKey, ManagedTexture, TextureKeyHash> m_textures;
  std::unordered_map<ZVulkanTexture*, TextureKey> m_reverse;
  std::unordered_map<ZVulkanTexture*, uint32_t> m_protectedTextures;
  std::unordered_set<const void*> m_imageOwnerCallbacksRegistered;
  std::unordered_map<ResourceProviderId, ResourceProviderRecord> m_resourceProviders;
  uint64_t m_usageTick = 1;
  ResourceProviderId m_nextResourceProviderId = 1;
};

} // namespace nim
