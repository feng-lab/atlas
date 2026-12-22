#pragma once

#include "z3drendercommands.h"
#include "zvulkan.h"
#include "zvulkanrenderconversions.h"
#include "zvulkanblockidplan.h"

#include <array>
#include <map>
#include <unordered_map>
#include <unordered_set>
#include <memory>
#include <optional>
#include <span>
#include <tuple>
#include <vector>

namespace nim {

struct CompositingConfig
{
  ImgCompositingMode mode = ImgCompositingMode::DirectVolumeRendering;
  bool resultOpaque = false;
  bool localMip = false;
  bool maxProjectionMerge = false;
};

class Z3DRendererBase;
class Z3DRendererVulkanBackend;
class Z3DImg;
class ZImg;
class ZVulkanDescriptorSet;
class ZVulkanShader;
class ZVulkanPipeline;
class ZVulkanTexture;
class ZVulkanBuffer;
class Z3DTransferFunction;

namespace vulkan {
struct AttachmentFormats;
}

class ZVulkanImgRaycasterPipelineContext
{
public:
  explicit ZVulkanImgRaycasterPipelineContext(Z3DRendererVulkanBackend& backend);
  ~ZVulkanImgRaycasterPipelineContext();

  // Pending-finalization record for progressive rounds
  struct Finalization
  {
    uint64_t streamKey = 0;
    Z3DEye eye = MonoEye;
    bool lastRound = false;
    uint32_t channelCount = 0;
  };

  // Expose pending-finalization pull for the backend driver (no friendship).
  std::optional<Finalization> takePendingFinalization();

  void resetFrame();

  void record(Z3DRendererBase& renderer,
              const RenderBatch& batch,
              const ImgRaycasterPayload& payload,
              const vk::Viewport& viewport,
              const vk::Rect2D& scissor,
              vk::raii::CommandBuffer& cmd);

  // ---------------------------------------------------------------------------
  // Pre-record priming (must run before command-buffer recording begins).
  // These are invoked by ZVulkanLinearScript via backend preRecord actions so
  // bindless descriptor mutations never happen while recording.
  // ---------------------------------------------------------------------------

  struct BindlessWarmupDesc
  {
    Z3DImg* image = nullptr;
    const std::vector<Z3DTransferFunction*>* transferFunctions = nullptr;
    std::vector<size_t> channels;
    bool wants2D = false;
    bool wantsVolume3D = true;
    bool wantsPaging = false;
  };

  void preRecordBindlessWarmup(const BindlessWarmupDesc& desc);
  void preRecordPrimeBlockIdCompaction(const ImgRaycasterPayload& payload);

private:
  struct EntryVertex
  {
    glm::vec3 position{0.f};
    glm::vec3 texCoord{0.f};
  };

  struct ChannelResources
  {
    std::unique_ptr<ZVulkanTexture> transferTexture;
    uint64_t transferGeneration = 0;
    uint32_t transferWidth = 0;
    uint32_t levelCount = 0;
  };

  struct PipelineInstance
  {
    std::unique_ptr<ZVulkanShader> shader;
    std::unique_ptr<ZVulkanPipeline> pipeline;
    std::vector<vk::Format> colorFormats;
    std::optional<vk::Format> depthFormat;
  };

  enum class FastPipelineVariant
  {
    Volume,
    Image2D,
    Slice2D
  };

  struct FastPipelineKey
  {
    FastPipelineVariant variant = FastPipelineVariant::Volume;
    ImgCompositingMode mode = ImgCompositingMode::DirectVolumeRendering;
    bool resultOpaque = false;
    bool depthEnabled = true;
    std::vector<vk::Format> colorFormats;
    std::optional<vk::Format> depthFormat;

    auto tie() const
    {
      return std::tuple(variant, mode, resultOpaque, depthEnabled, colorFormats, depthFormat);
    }

    bool operator==(const FastPipelineKey& rhs) const
    {
      return tie() == rhs.tie();
    }

    bool operator<(const FastPipelineKey& rhs) const
    {
      return tie() < rhs.tie();
    }
  };

  struct BlockIdPipelineKey
  {
    uint32_t levelCount = 1u;
    uint32_t attachmentCount = 1u;
    vk::Format colorFormat = vk::Format::eR32G32B32A32Uint;
    bool sampleLodTransitions = false;
    bool guardRayProgress = false;

    auto tie() const
    {
      return std::tuple(levelCount, attachmentCount, colorFormat, sampleLodTransitions, guardRayProgress);
    }

    bool operator<(const BlockIdPipelineKey& rhs) const
    {
      return tie() < rhs.tie();
    }
  };

  struct ProgressivePipelineKey
  {
    vk::Format colorFormat = vk::Format::eR16G16B16A16Sfloat;
    vk::Format accumulatorFormat = vk::Format::eR32G32Sfloat;
    ImgCompositingMode mode = ImgCompositingMode::DirectVolumeRendering;
    bool localMip = false;
    bool resultOpaque = false;
    uint32_t levelCount = 1u;
    bool hardwareInterpolation = false;
    bool sampleLodTransitions = false;
    bool guardRayProgress = false;

    auto tie() const
    {
      return std::tuple(colorFormat,
                        accumulatorFormat,
                        mode,
                        localMip,
                        resultOpaque,
                        levelCount,
                        hardwareInterpolation,
                        sampleLodTransitions,
                        guardRayProgress);
    }

    bool operator<(const ProgressivePipelineKey& rhs) const
    {
      return tie() < rhs.tie();
    }
  };

  struct PlanarBlockIdPipelineKey
  {
    uint32_t levelCount = 1u;
    vk::Format colorFormat = vk::Format::eR32G32B32A32Uint;

    auto tie() const
    {
      return std::tuple(levelCount, colorFormat);
    }

    bool operator<(const PlanarBlockIdPipelineKey& rhs) const
    {
      return tie() < rhs.tie();
    }
  };

  struct PlanarPagedPipelineKey
  {
    uint32_t levelCount = 1u;
    bool resultOpaque = false;
    bool hardwareInterpolation = false;
    std::vector<vk::Format> colorFormats;
    std::optional<vk::Format> depthFormat;

    auto tie() const
    {
      return std::tuple(levelCount, resultOpaque, hardwareInterpolation, colorFormats, depthFormat);
    }

    bool operator<(const PlanarPagedPipelineKey& rhs) const
    {
      return tie() < rhs.tie();
    }
  };

  struct CopyPipelineKey
  {
    std::vector<vk::Format> colorFormats;
    std::optional<vk::Format> depthFormat;

    auto tie() const
    {
      return std::tuple(colorFormats, depthFormat);
    }

    bool operator<(const CopyPipelineKey& rhs) const
    {
      return tie() < rhs.tie();
    }
  };

  struct MergePipelineKey
  {
    int numVolumes = 1;
    bool maxProjectionMerge = false;
    std::vector<vk::Format> colorFormats;
    std::optional<vk::Format> depthFormat;

    auto tie() const
    {
      return std::tuple(numVolumes, maxProjectionMerge, colorFormats, depthFormat);
    }

    bool operator<(const MergePipelineKey& rhs) const
    {
      return tie() < rhs.tie();
    }
  };

  // Debug-only depth ramp pipeline (no color attachments)
  void ensureDepthOnlyRampPipeline(vk::Format depthFormat);

  Z3DRendererVulkanBackend& m_backend;

  // Entry/exit state
  struct EntryGeometryBuffers
  {
    std::unique_ptr<ZVulkanBuffer> vertexBuffer;
    std::unique_ptr<ZVulkanBuffer> indexBuffer;
    size_t vertexCapacity = 0;
    size_t indexCapacity = 0;
  };
  // Per-frame-slot entry geometry buffers (host-visible). Keyed by backend activeFrameKey()
  // so resizing/replacement is safe even with multiple frames in flight.
  std::unordered_map<void*, EntryGeometryBuffers> m_entryGeometryBuffers;
  // Convenience pointers to the current active frame-slot buffers (set by ensureEntryVertexCapacity()).
  ZVulkanBuffer* m_entryVertexBuffer = nullptr;
  ZVulkanBuffer* m_entryIndexBuffer = nullptr;
  // Entry geometry is shared by per-layer batches (EntryExit + planar fast paths).
  // Upload at most once per frame and verify it does not change mid-frame.
  bool m_entryGeometryUploadedThisFrame = false;
  size_t m_entryGeometryVertexCountThisFrame = 0;
  size_t m_entryGeometryIndexCountThisFrame = 0;

  // Screen quad
  std::unique_ptr<ZVulkanBuffer> m_quadVertexBuffer;
  size_t m_quadVertexCount = 0;

  // Bindless + dynamic-UBO descriptor state.
  // - set 0: backend bindless sampled-image tables (shared, per frame-slot)
  // - set 1: small per-draw UBO for planar fast paths (texture indices)
  // - set 2: paging PageData UBO for progressive raycasters

  PipelineInstance m_entryFrontPipeline;
  PipelineInstance m_entryBackPipeline;
  std::map<FastPipelineKey, PipelineInstance> m_fastPipelines;
  std::map<BlockIdPipelineKey, PipelineInstance> m_blockIdPipelines;
  std::map<ProgressivePipelineKey, PipelineInstance> m_progressivePipelines;
  std::map<PlanarBlockIdPipelineKey, PipelineInstance> m_planarBlockIdPipelines;
  std::map<PlanarPagedPipelineKey, PipelineInstance> m_planarPagedPipelines;
  std::map<CopyPipelineKey, PipelineInstance> m_copyPipelines;
  std::optional<vk::raii::DescriptorSetLayout> m_mergeDepthPushDescriptorSetLayout;
  std::map<MergePipelineKey, PipelineInstance> m_mergePipelines;

  // (probes removed)

  // Debug-only depth-ramp pipeline cache
  PipelineInstance m_depthRampPipeline;
  std::optional<vk::Format> m_depthRampFormat;

  // Block-ID compaction (compute) resources
  // Append methods read from sampled(bindless) or storage images.
  // Dense-bitset readback currently uses storage-image reads.
  std::optional<vk::raii::DescriptorSetLayout> m_blockIdCompactSetLayoutSampled;
  std::optional<vk::raii::PipelineLayout> m_blockIdCompactPipelineLayoutSampled;
  std::optional<vk::raii::Pipeline> m_blockIdCompactPipelineSampledParallelFlush;
  std::optional<vk::raii::DescriptorSetLayout> m_blockIdCompactSetLayoutStorage;
  std::optional<vk::raii::PipelineLayout> m_blockIdCompactPipelineLayoutStorage;
  std::optional<vk::raii::Pipeline> m_blockIdCompactPipelineStorageParallelFlush;
  std::optional<vk::raii::PipelineLayout> m_blockIdCompactPipelineLayoutDenseBitsetStorage;
  std::optional<vk::raii::Pipeline> m_blockIdCompactPipelineDenseBitsetStorage;
  std::optional<vk::raii::Pipeline> m_blockIdCompactPipelineDenseBitsetFlagsStorage;
  std::optional<vk::raii::Pipeline> m_blockIdCompactPipelineAppendStorageGpuUniqueMark;
  std::optional<vk::raii::Pipeline> m_blockIdCompactPipelineAppendGpuUniqueEmit;
  // Block-ID compaction output is read back on CPU after the submission fence signals.
  // With >1 frames in flight, this must be per frame-slot to avoid CPU/GPU hazards
  // (CPU memset while GPU writes; overwrite-before-parse).
  struct BlockIdCompactionOutput
  {
    std::shared_ptr<ZVulkanBuffer> buffer;
    size_t capacity = 0; // bytes
  };
  // Two leases prepared for one submission must not overwrite each other's
  // results or invalidate a descriptor when a larger output is allocated.
  using BlockIdOutputKey = std::pair<size_t, VulkanBlockIdCompactionMethod>;
  std::unordered_map<void*, std::map<BlockIdOutputKey, BlockIdCompactionOutput>> m_blockIdCompactOutputs;
  ZVulkanDevice* m_blockIdCompactDevice = nullptr; // non-owning; used to detect executor rebuilds
  uint32_t m_blockIdCompactMaxFramesInFlight = 0;
  // Pre-record prepared descriptor state for compaction.
  // These descriptor sets are allocated from the per-frame descriptor arena and
  // must be written only before command-buffer recording begins.
  std::optional<vk::raii::DescriptorSetLayout> m_discoveryInputLayout;
  std::optional<vk::raii::PipelineLayout> m_discoveryPipelineLayout;
  struct DiscoveryKey
  {
    uint32_t levels;
    bool sampleLodTransitions;
    bool guardRayProgress;
    auto operator<=>(const DiscoveryKey&) const = default;
  };
  std::map<DiscoveryKey, vk::raii::Pipeline> m_discoveryPipelines;

  struct PreparedBlockIdCompaction
  {
    VulkanBlockIdCompactionMethod method;
    ZVulkanBlockIdPlan plan;
    std::shared_ptr<ZVulkanBuffer> output;
    std::vector<std::unique_ptr<ZVulkanDescriptorSet>> descriptors;
    std::unique_ptr<ZVulkanDescriptorSet> discoveryInputs;
  };
  std::unordered_map<const ImgBlockIdDiscovery*, std::vector<PreparedBlockIdCompaction>> m_preparedBlockIdCompactions;

  std::vector<ChannelResources> m_channelResources;

  std::optional<Finalization> m_pendingFinalization;

  struct ProgressivePrepKey
  {
    uint64_t streamKey = 0;
    Z3DEye eye = MonoEye;
    uint32_t progressiveGeneration = 0u;
    int32_t channelIndexRaw = -1;
    int32_t roundIndexRaw = 0;

    static ProgressivePrepKey from(Z3DEye eye, const ImgRaycasterPayload& payload)
    {
      return {payload.streamKey, eye, payload.progressiveGeneration, payload.channelIndexRaw, payload.roundIndexRaw};
    }

    bool operator==(const ProgressivePrepKey&) const = default;
  };

  struct ProgressivePrepState
  {
    ProgressivePrepKey key{};
    uint32_t channelCount = 0u;
    uint32_t activeChannelIndex = 0u; // index into visibleChannels
    size_t channelIndex = 0; // actual image channel index
    float zeToZW_a = 0.0f;
    float zeToZW_b = 0.0f;
    float zeToScreenPixelVoxelSize = 0.0f;
    uint32_t levelCount = 1u;
    uint32_t raySetupDynOffset = 0u;
    uint32_t pageDataDynOffset = 0u;
    bool hardwareInterpolation = false;
    bool guardRayProgress = false;
    ZVulkanTexture* entryTexture = nullptr;
    ZVulkanTexture* lastColor = nullptr;
    ZVulkanTexture* lastDepth = nullptr;
    ZVulkanTexture* currentColor = nullptr;
    ZVulkanTexture* currentDepth = nullptr;
    ZVulkanTexture* pageDirectory = nullptr;
    ZVulkanTexture* pageTable = nullptr;
    ZVulkanTexture* imageCache = nullptr;
    ZVulkanTexture* volumeTexture = nullptr;
    ZVulkanTexture* transferTexture = nullptr;
  };

  // The next draw's residency warmup can evict pages uploaded during discovery.
  struct FinalDiscovery
  {
    ProgressivePrepKey key;
    uint64_t pageCacheGeneration;
  };
  [[nodiscard]] bool hasFinalDiscovery(const ProgressivePrepKey& key, const Z3DImg& image, size_t channel) const;
  std::array<std::optional<FinalDiscovery>, 3> m_finalDiscovery{};
  std::optional<ProgressivePrepState> m_progressivePrep;
  std::optional<ProgressivePrepKey> m_lastDebugDumpBlockIdKey;

  // Track which depth images have been cleared this frame (for first-use clear on merge).
  std::unordered_set<VkImage> m_depthClearedThisFrame;

  void ensureEntryVertexCapacity(size_t vertexCount, size_t indexCount);
  void ensureQuadVertexBuffer();

  void ensureEntryPipelines(vk::Format colorFormat);
  PipelineInstance& ensureFastPipeline(const FastPipelineKey& key);
  PipelineInstance& ensureBlockIdPipeline(const BlockIdPipelineKey& key, vk::Format colorFormat);
  PipelineInstance& ensureProgressivePipeline(const ProgressivePipelineKey& key,
                                              const vulkan::AttachmentFormats& formats);
  PipelineInstance& ensurePlanarBlockIdPipeline(const PlanarBlockIdPipelineKey& key, vk::Format colorFormat);
  PipelineInstance& ensurePlanarPagedPipeline(const PlanarPagedPipelineKey& key,
                                              const vulkan::AttachmentFormats& formats);
  PipelineInstance& ensureCopyPipeline(const CopyPipelineKey& key, const vulkan::AttachmentFormats& formats);
  PipelineInstance& ensureMergePipeline(const MergePipelineKey& key, const vulkan::AttachmentFormats& formats);
  void uploadEntryGeometry(const ImgRaycasterPayload& payload);
  void ensureEntryGeometryUploadedThisFrame(const ImgRaycasterPayload& payload);

  void ensureBlockIdCompactionPipeline(std::span<const VulkanBlockIdCompactionMethod> methods, bool computeDiscovery);
  BlockIdCompactionOutput& ensureBlockIdCompactOutput(BlockIdOutputKey outputKey, size_t bytes);
  void prepareComputeDiscovery(const ImgRaycasterPayload& payload, PreparedBlockIdCompaction& pack);
  const vk::raii::Pipeline& ensureDiscoveryPipeline(DiscoveryKey key);
  void recordBlockIdCompaction(const RenderBatch& batch,
                               const ImgRaycasterPayload& payload,
                               vk::raii::CommandBuffer& cmd,
                               const ProgressivePrepState* discovery = nullptr);

  ChannelResources& ensureChannelResources(size_t channelIndex);

  ZVulkanTexture&
  ensureVolumeTexture(Z3DImg& owner, size_t channelIndex, uint64_t generation, std::shared_ptr<const ZImg> image);
  ZVulkanTexture&
  ensureImage2DTexture(Z3DImg& owner, size_t channelIndex, uint64_t generation, std::shared_ptr<const ZImg> image);
  ZVulkanTexture& ensureTransferTexture(ChannelResources& resources, const Z3DTransferFunction& transferFunction);

  // ---------------------------------------------------------------------------
  // Stage-based recording helpers (linear-script friendly).
  // Each stage records work for one logical target/pass; see ImgRaycasterPayload::Stage.
  // ---------------------------------------------------------------------------
  void recordStageEntryExit(Z3DRendererBase& renderer,
                            const RenderBatch& batch,
                            const ImgRaycasterPayload& payload,
                            const vk::Viewport& viewport,
                            const vk::Rect2D& scissor,
                            vk::raii::CommandBuffer& cmd);
  void recordStageFastDirect(Z3DRendererBase& renderer,
                             const RenderBatch& batch,
                             const ImgRaycasterPayload& payload,
                             const vk::Viewport& viewport,
                             const vk::Rect2D& scissor,
                             vk::raii::CommandBuffer& cmd);
  void recordStageFastLayers(Z3DRendererBase& renderer,
                             const RenderBatch& batch,
                             const ImgRaycasterPayload& payload,
                             const vk::Viewport& viewport,
                             const vk::Rect2D& scissor,
                             vk::raii::CommandBuffer& cmd);
  void recordStageFastMerge(const RenderBatch& batch,
                            const ImgRaycasterPayload& payload,
                            const vk::Viewport& viewport,
                            const vk::Rect2D& scissor,
                            vk::raii::CommandBuffer& cmd);
  void recordStageProgressivePreviewLayers(Z3DRendererBase& renderer,
                                           const RenderBatch& batch,
                                           const ImgRaycasterPayload& payload,
                                           const vk::Viewport& viewport,
                                           const vk::Rect2D& scissor,
                                           vk::raii::CommandBuffer& cmd);
  void recordStageProgressiveBlockId(Z3DRendererBase& renderer,
                                     const RenderBatch& batch,
                                     const ImgRaycasterPayload& payload,
                                     const vk::Viewport& viewport,
                                     const vk::Rect2D& scissor,
                                     vk::raii::CommandBuffer& cmd);
  void recordStageProgressiveRaycast(Z3DRendererBase& renderer,
                                     const RenderBatch& batch,
                                     const ImgRaycasterPayload& payload,
                                     const vk::Viewport& viewport,
                                     const vk::Rect2D& scissor,
                                     vk::raii::CommandBuffer& cmd);
  void recordStageProgressiveCopyToLayers(Z3DRendererBase& renderer,
                                          const RenderBatch& batch,
                                          const ImgRaycasterPayload& payload,
                                          const vk::Viewport& viewport,
                                          const vk::Rect2D& scissor,
                                          vk::raii::CommandBuffer& cmd);
  void recordStageProgressiveMerge(Z3DRendererBase& renderer,
                                   const RenderBatch& batch,
                                   const ImgRaycasterPayload& payload,
                                   const vk::Viewport& viewport,
                                   const vk::Rect2D& scissor,
                                   vk::raii::CommandBuffer& cmd);

  [[nodiscard]] std::optional<ProgressivePrepState> ensurePreparedProgressiveRound(Z3DRendererBase& renderer,
                                                                                   const RenderBatch& batch,
                                                                                   const ImgRaycasterPayload& payload);

  struct PlanarPagedInputs
  {
    uint32_t levelCount = 1u;
    uint32_t bindlessDynOffset = 0u;
    uint32_t pageDataDynOffset = 0u;
    bool hardwareInterpolation = false;
    ZVulkanTexture* pageDirectory = nullptr;
    ZVulkanTexture* pageTable = nullptr;
    ZVulkanTexture* imageCache = nullptr;
    ZVulkanTexture* volumeTexture = nullptr;
    ZVulkanTexture* transferTexture = nullptr;
  };

  [[nodiscard]] PlanarPagedInputs preparePlanarPagedInputs(Z3DRendererBase& renderer,
                                                           const ImgRaycasterPayload& payload,
                                                           size_t channelIndex,
                                                           bool needsTransferFunction);

  void recordStageProgressivePlanarBlockId(Z3DRendererBase& renderer,
                                           const RenderBatch& batch,
                                           const ImgRaycasterPayload& payload,
                                           const vk::Viewport& viewport,
                                           const vk::Rect2D& scissor,
                                           vk::raii::CommandBuffer& cmd);

  void recordStageProgressivePlanarDrawLayer(Z3DRendererBase& renderer,
                                             const RenderBatch& batch,
                                             const ImgRaycasterPayload& payload,
                                             const vk::Viewport& viewport,
                                             const vk::Rect2D& scissor,
                                             vk::raii::CommandBuffer& cmd);

  void recordFastPlanarLayersOnly(Z3DRendererBase& renderer,
                                  const RenderBatch& batch,
                                  const ImgRaycasterPayload& payload,
                                  const vk::Viewport& viewport,
                                  const vk::Rect2D& scissor,
                                  vk::raii::CommandBuffer& cmd,
                                  const CompositingConfig& composite);

  void recordFastVolumeLayersOnly(Z3DRendererBase& renderer,
                                  const RenderBatch& batch,
                                  const ImgRaycasterPayload& payload,
                                  const vk::Viewport& viewport,
                                  const vk::Rect2D& scissor,
                                  vk::raii::CommandBuffer& cmd,
                                  const CompositingConfig& composite);
  void recordMergeFromLayers(const RenderBatch& batch,
                             const vk::Viewport& viewport,
                             const vk::Rect2D& scissor,
                             vk::raii::CommandBuffer& cmd,
                             const CompositingConfig& composite,
                             ZVulkanTexture& layerColor,
                             ZVulkanTexture& layerDepth,
                             uint32_t channelCount);

  // (public) see takePendingFinalization() above
};

} // namespace nim
