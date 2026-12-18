#include "z3dimgslicerenderer.h"
#include "z3dvolumeprojection.h"
#include "zcommandlineflags.h"

#include "z3dtexture.h"
#include "z3drendertarget.h"
#include "z3dblockidcollector.h"
#include "z3dimg.h"
#include "z3drendercommands.h"
#include "zbenchtimer.h"
#include "zlog.h"
#include "zvulkanrenderconversions.h"
#include "zcancellation.h"
#include "z3dscratchresourcepool.h"
#include "z3drenderglobalstate.h"
#include <folly/OperationCancelled.h>
#include <cstdint>
#include <cstring>
#include <memory>
#include <span>

ABSL_DECLARE_FLAG(nim::VulkanBlockIdCompactionMethod, atlas_vk_blockid_compaction_method);

namespace nim {

namespace {

inline constexpr uint64_t kFnv1aOffsetBasis64 = 14695981039346656037ull;
inline constexpr uint64_t kFnv1aPrime64 = 1099511628211ull;

inline void fnv1aUpdateBytes(uint64_t& hash, const void* data, size_t size)
{
  const auto* bytes = static_cast<const uint8_t*>(data);
  for (size_t i = 0; i < size; ++i) {
    hash ^= static_cast<uint64_t>(bytes[i]);
    hash *= kFnv1aPrime64;
  }
}

inline void fnv1aUpdateU64(uint64_t& hash, uint64_t v)
{
  fnv1aUpdateBytes(hash, &v, sizeof(v));
}

inline void fnv1aUpdateU32(uint64_t& hash, uint32_t v)
{
  fnv1aUpdateBytes(hash, &v, sizeof(v));
}

inline void fnv1aUpdateFloat(uint64_t& hash, float v)
{
  static_assert(sizeof(float) == sizeof(uint32_t));
  uint32_t bits = 0u;
  std::memcpy(&bits, &v, sizeof(bits));
  fnv1aUpdateU32(hash, bits);
}

inline void fnv1aUpdateVec3(uint64_t& hash, const glm::vec3& v)
{
  fnv1aUpdateFloat(hash, v.x);
  fnv1aUpdateFloat(hash, v.y);
  fnv1aUpdateFloat(hash, v.z);
}

uint64_t computeSliceMeshesSignature(std::span<const ZMesh> slices)
{
  uint64_t hash = kFnv1aOffsetBasis64;
  fnv1aUpdateU64(hash, static_cast<uint64_t>(slices.size()));

  for (const auto& slice : slices) {
    fnv1aUpdateU32(hash, static_cast<uint32_t>(slice.type()));

    const auto& vertices = slice.vertices();
    fnv1aUpdateU64(hash, static_cast<uint64_t>(vertices.size()));
    for (const auto& v : vertices) {
      fnv1aUpdateVec3(hash, v);
    }

    const auto& texCoords = slice.textureCoordinates3D();
    fnv1aUpdateU64(hash, static_cast<uint64_t>(texCoords.size()));
    for (const auto& t : texCoords) {
      fnv1aUpdateVec3(hash, t);
    }

    const auto& indices = slice.indices();
    fnv1aUpdateU64(hash, static_cast<uint64_t>(indices.size()));
    for (const auto idx : indices) {
      fnv1aUpdateU32(hash, idx);
    }
  }

  return hash;
}

void fillSlicePages(Z3DImg& image,
                    size_t channel,
                    const std::vector<uint32_t>& blockIds,
                    const folly::CancellationToken& cancellationToken,
                    ZBenchTimer& timer)
{
  const auto fill = image.updateAndUploadPageDirectoryCaches(blockIds, channel, cancellationToken, timer, 0u);
  maybeCancel(cancellationToken);
  // The filter reports read failures separately. The shader samples the
  // resident preview only where an individual page is unavailable.
  if (!fill.filled && fill.failedBlockCount == 0) {
    const auto pages = image.pageTableCacheSize() / image.pageTableBlockSize();
    LOG(WARNING) << fmt::format(
      "Slice paging capacity exceeded for channel {} ({} requested blocks, {} image slots, {} page table slots). "
      "Using preview samples for unmapped blocks.",
      channel,
      blockIds.size(),
      image.numCachedImages(channel),
      size_t(pages.x) * pages.y * pages.z);
  }
}

} // namespace

Z3DImgSliceRenderer::Z3DImgSliceRenderer(Z3DRendererBase& rendererBase)
  : Z3DPrimitiveRenderer(rendererBase)
{
  createResources(m_rendererBase.activeBackend());
  // Render targets (layer and block-id) are acquired from the scratch pool on demand.
}

void Z3DImgSliceRenderer::setData(Z3DImg& img, const std::vector<std::unique_ptr<ZColorMapParameter>>& colormaps)
{
  CHECK(colormaps.size() >= img.numChannels() && img.is3DData());

  // The cache keys refer to parameters owned by the previous image.
  m_colormapCache.textures.clear();
  m_colormapCache.meta.clear();
  m_img = &img;
  m_colormaps = &colormaps;
  // Build raw ZColorMap pointer cache for Vulkan payloads
  m_colormapsRaw.clear();
  m_colormapsRaw.reserve(colormaps.size());
  for (const auto& p : colormaps) {
    m_colormapsRaw.push_back(&(p->get()));
  }

  // A new attachment can have a different hierarchy at the same channel count.
  compile();
  if (m_img->numChannels() != m_volumeUniformNames.size()) {
    m_volumeUniformNames.resize(m_img->numChannels());
    m_colormapUniformNames.resize(m_img->numChannels());
    for (size_t i = 0; i < m_img->numChannels(); ++i) {
      m_volumeUniformNames[i] = fmt::format("volume_{}", i + 1);
      m_colormapUniformNames[i] = fmt::format("colormap_{}", i + 1);
    }
  }
}

void Z3DImgSliceRenderer::enqueueRenderBatches(Z3DEye eye, RenderBackend backend, bool picking)
{
  if (backend != RenderBackend::Vulkan || picking) {
    return;
  }

  auto stages = buildVulkanStagePayloads(eye);
  if (stages.empty()) {
    return;
  }

  for (auto& payload : stages) {
    RenderBatch batch;
    batch.eye = eye;
    batch.geometry = std::move(payload);
    m_rendererBase.appendBatch(std::move(batch));
  }
}

std::vector<ImgSlicePayload> Z3DImgSliceRenderer::buildVulkanStagePayloads(Z3DEye eye)
{
  std::vector<ImgSlicePayload> stages;
  if (m_rendererBase.activeBackend() != RenderBackend::Vulkan) {
    return stages;
  }
  if (!m_img || m_slices.empty()) {
    return stages;
  }
  CHECK(m_outputSize.x > 0u && m_outputSize.y > 0u) << "Vulkan img slice output size is zero.";

  auto& scratchPool = m_rendererBase.scratchPool();

  ImgSlicePayload common;
  common.streamKey = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(this));
  common.image = m_img;
  common.colormaps = &m_colormapsRaw;
  common.slices = std::span<const ZMesh>(m_slices.data(), m_slices.size());
  common.depthPlanes = m_sliceViews[eye].depthPlanes;
  common.pixelScaleOffset = m_sliceViews[eye].pixelScaleOffset;
  common.nearPixelSize = m_sliceViews[eye].nearPixelSize;
  common.slicesSignature = computeSliceMeshesSignature(common.slices);
  common.outputSize = m_outputSize;
  common.fastPathOnly = m_fastRendering || !m_img->isVolumeDownsampled();
  common.maxProjectionMerge = true;

  const bool usePaging = !common.fastPathOnly && m_img->isVolumeDownsampled();
  if (usePaging) {
    // Progressive init parity with raycaster:
    // - channelIdx < 0 indicates the initial fast-preview frame (handled by Vulkan pipeline context)
    // - generation bumps only when starting a new progressive cycle
    if (m_channelIdx[eye] < 0) {
      ++m_progressiveGeneration[eye];
    }
    common.progressiveGeneration = m_progressiveGeneration[eye];
    common.channelIndexRaw = m_channelIdx[eye];
    common.roundIndexRaw = m_round[eye];
  }

  const uint32_t channelCount = static_cast<uint32_t>(m_img->numChannels());
  if (channelCount > 1u) {
    if (usePaging) {
      // Keep the layer array persistent across progressive rounds so we can
      // refine channels incrementally (preview -> full-res).
      auto& lease = m_progressiveLayerLease[eye];
      const bool needsReacquire =
        !lease.hasVulkanImage() || lease.descriptor.size != m_outputSize || lease.descriptor.layers != channelCount;
      if (needsReacquire) {
        lease.release();
        lease = scratchPool.acquireLayerArrayRenderTarget(m_outputSize,
                                                          channelCount,
                                                          ScratchFormat::RGBA16,
                                                          ScratchFormat::Depth32F,
                                                          std::optional<RenderBackend>(RenderBackend::Vulkan));
      }
      common.layerLease = std::make_shared<Z3DScratchResourcePool::RenderTargetLease>(lease.borrowedView());
    } else {
      // Fast path: allocate a temporary layer array for this frame only.
      auto lease = scratchPool.acquireLayerArrayRenderTarget(m_outputSize,
                                                             channelCount,
                                                             ScratchFormat::RGBA16,
                                                             ScratchFormat::Depth32F,
                                                             std::optional<RenderBackend>(RenderBackend::Vulkan));
      common.layerLease = std::make_shared<Z3DScratchResourcePool::RenderTargetLease>(std::move(lease));
    }
  }

  auto attachBlockIdLeaseIfNeeded = [&](ImgSlicePayload& payload) {
    const bool usePagingLocal = !payload.fastPathOnly && payload.image && payload.image->isVolumeDownsampled();
    if (!usePagingLocal) {
      return;
    }
    if (payload.stage != ImgSlicePayload::Stage::BlockIdDiscovery) {
      return;
    }
    if (payload.channelIndexRaw < 0 || payload.roundIndexRaw != 0) {
      return;
    }
    auto lease = scratchPool.acquireBlockIdRenderTarget(payload.outputSize, 1, 1.0, RenderBackend::Vulkan);
    payload.blockIdLease = std::make_shared<Z3DScratchResourcePool::RenderTargetLease>(std::move(lease));
  };

  stages.reserve(4);
  if (channelCount <= 1u || !common.layerLease) {
    if (usePaging && common.channelIndexRaw >= 0 && common.roundIndexRaw == 0) {
      // Single-channel paging round 0: split block-ID discovery from the
      // output-writing draw so linear scripts can keep raster() callbacks
      // focused on one logical pass / render target.
      ImgSlicePayload blockId = common;
      blockId.stage = ImgSlicePayload::Stage::BlockIdDiscovery;
      attachBlockIdLeaseIfNeeded(blockId);
      stages.push_back(std::move(blockId));

      ImgSlicePayload draw = common;
      draw.stage = ImgSlicePayload::Stage::DrawLayers;
      stages.push_back(std::move(draw));
      return stages;
    }

    ImgSlicePayload draw = common;
    draw.stage = ImgSlicePayload::Stage::DrawLayers;
    stages.push_back(std::move(draw));
    return stages;
  }

  if (usePaging && common.channelIndexRaw >= 0 && common.roundIndexRaw == 0) {
    ImgSlicePayload blockId = common;
    blockId.stage = ImgSlicePayload::Stage::BlockIdDiscovery;
    attachBlockIdLeaseIfNeeded(blockId);
    stages.push_back(std::move(blockId));

    ImgSlicePayload merge = common;
    merge.stage = ImgSlicePayload::Stage::MergeLayers;
    stages.push_back(std::move(merge));
    return stages;
  }

  ImgSlicePayload draw = common;
  draw.stage = ImgSlicePayload::Stage::DrawLayers;
  stages.push_back(std::move(draw));

  ImgSlicePayload merge = common;
  merge.stage = ImgSlicePayload::Stage::MergeLayers;
  stages.push_back(std::move(merge));

  return stages;
}

ZVulkanLinearScript::SegmentHandle
Z3DImgSliceRenderer::recordVulkanStagesToScript(ZVulkanLinearScript& script,
                                                Z3DEye eye,
                                                Z3DScratchResourcePool::RenderTargetLease& outputLease,
                                                ZVulkanLinearScript::SegmentHandle deps)
{
  if (m_rendererBase.activeBackend() != RenderBackend::Vulkan) {
    return deps;
  }
  CHECK(outputLease.hasVulkanImage()) << "Slice script recording requires a Vulkan output lease";

  auto stages = buildVulkanStagePayloads(eye);
  if (stages.empty()) {
    return deps;
  }

  auto labelForStage = [&](const ImgSlicePayload& stagePayload) -> std::string_view {
    const bool paging =
      stagePayload.image != nullptr && stagePayload.image->isVolumeDownsampled() && !stagePayload.fastPathOnly;

    using Stage = ImgSlicePayload::Stage;
    switch (stagePayload.stage) {
      case Stage::Unspecified:
        CHECK(false) << "Unspecified ImgSlicePayload stage";
        return "slice_unspecified";
      case Stage::DrawLayers: {
        if (!stagePayload.layerLease) {
          return "slice_draw_direct";
        }
        if (paging && stagePayload.channelIndexRaw < 0) {
          return "slice_preview_layers";
        }
        if (paging && stagePayload.roundIndexRaw > 0) {
          return "slice_paged_layer_update";
        }
        return "slice_draw_layers";
      }
      case Stage::BlockIdDiscovery:
        return "slice_block_id";
      case Stage::MergeLayers:
        return (paging && stagePayload.channelIndexRaw < 0) ? "slice_preview_merge" : "slice_merge";
    }
    CHECK(false) << "Unhandled ImgSlicePayload stage";
    return "slice_unknown";
  };

  auto stageWritesOutput = [](const ImgSlicePayload& stagePayload) -> bool {
    using Stage = ImgSlicePayload::Stage;
    switch (stagePayload.stage) {
      case Stage::Unspecified:
        CHECK(false) << "Unspecified ImgSlicePayload stage";
        return false;
      case Stage::DrawLayers:
        // Single-channel: draws directly into the active surface.
        // Multi-channel: draws into layer array (output merge happens later).
        return !stagePayload.layerLease;
      case Stage::BlockIdDiscovery:
        return false;
      case Stage::MergeLayers:
        return true;
    }
    return false;
  };

  auto surfaceFromLeaseWithLayerIndex = [&](const Z3DScratchResourcePool::RenderTargetLease& lease,
                                            uint32_t layerIndex) -> RendererFrameState::ActiveSurface {
    RendererFrameState::ActiveSurface surface = m_rendererBase.describeSurface(lease);
    for (auto& att : surface.colorAttachments) {
      att.handle.index = layerIndex;
    }
    if (surface.depthAttachment) {
      surface.depthAttachment->handle.index = layerIndex;
    }
    return surface;
  };

  auto addExternalUse = [](RenderBatch& batch,
                           const AttachmentHandle& handle,
                           ExternalImageUseKind kind,
                           ExternalImageAspectHint aspectHint) {
    if (!handle.valid()) {
      return;
    }
    batch.pass.externalImageUses.push_back({handle, kind, aspectHint});
  };

  auto layerArraySurfaceHandles = [&](const std::shared_ptr<Z3DScratchResourcePool::RenderTargetLease>& leasePtr)
    -> std::pair<std::vector<AttachmentHandle>, std::vector<AttachmentHandle>> {
    std::vector<AttachmentHandle> colors;
    std::vector<AttachmentHandle> depths;
    if (!leasePtr) {
      return {colors, depths};
    }
    const auto surface = m_rendererBase.describeSurface(*leasePtr);
    if (!surface.colorAttachments.empty()) {
      colors.push_back(surface.colorAttachments.front().handle);
    }
    if (surface.depthAttachment) {
      depths.push_back(surface.depthAttachment->handle);
    }
    return {std::move(colors), std::move(depths)};
  };

  auto blockIdExternalKind = []() -> ExternalImageUseKind {
    switch (blockIdCompactionInputKind(absl::GetFlag(FLAGS_atlas_vk_blockid_compaction_method))) {
      case VulkanBlockIdCompactionInputKind::StorageImage:
        return ExternalImageUseKind::StorageRead;
      case VulkanBlockIdCompactionInputKind::SampledImage:
        return ExternalImageUseKind::SampledRead;
    }
    CHECK(false) << "Unknown --atlas_vk_blockid_compaction_method value";
    return ExternalImageUseKind::TransferSrc;
  };

  auto markOutputSurfaceSampled = [&]() {
    for (auto& att : m_rendererBase.frameState().activeSurface.colorAttachments) {
      att.finalUse = AttachmentFinalUse::Sampled;
    }
    if (m_rendererBase.frameState().activeSurface.depthAttachment) {
      m_rendererBase.frameState().activeSurface.depthAttachment->finalUse = AttachmentFinalUse::Sampled;
    }
  };

  ZVulkanLinearScript::SegmentHandle prevStage = deps;
  for (auto& stagePayload : stages) {
    const std::string_view label = labelForStage(stagePayload);
    const bool writesOutput = stageWritesOutput(stagePayload);

    if (stagePayload.stage == ImgSlicePayload::Stage::BlockIdDiscovery) {
      // Block-ID discovery is paging-only and requires per-slice isolation (clear -> draw -> compact)
      // to avoid slice overlap/occlusion. Express it as a single node that emits an ordered
      // batch list (Raster + Compute pairs) so the backend can own segment boundaries.
      auto recordBlockId = [&]() {
        const auto prevViewport = m_rendererBase.frameState().viewport;
        const auto prevSurface = m_rendererBase.frameState().activeSurface;
        auto guard = folly::makeGuard([&]() {
          m_rendererBase.frameState().updateViewportData(prevViewport);
          m_rendererBase.setActiveSurfaceWithLoadStore(prevSurface, Z3DRendererBase::Preserve);
        });

        CHECK(stagePayload.blockIdLease && stagePayload.blockIdLease->hasVulkanImage())
          << "Slice BlockIdDiscovery stage missing Vulkan blockIdLease";
        const glm::uvec2 blockViewportSize = stagePayload.blockIdLease->descriptor.size;
        CHECK_GT(blockViewportSize.x, 0u) << "Slice BlockIdDiscovery blockIdLease has zero width";
        CHECK_GT(blockViewportSize.y, 0u) << "Slice BlockIdDiscovery blockIdLease has zero height";
        m_rendererBase.frameState().updateViewportData(blockViewportSize);
        const auto blockSurface = m_rendererBase.describeSurface(*stagePayload.blockIdLease);
        CHECK(!blockSurface.colorAttachments.empty()) << "Slice blockIdLease missing color attachment";

        const size_t sliceCount = stagePayload.slices.size();
        CHECK_GT(sliceCount, 0u) << "Slice BlockIdDiscovery stage missing slices span";

        for (size_t sliceIndex = 0; sliceIndex < sliceCount; ++sliceIndex) {
          // Raster: render block IDs for a single slice into the scratch blockId surface.
          {
            ImgSlicePayload perSlice = stagePayload;
            perSlice.blockIdSliceIndexRaw = static_cast<int32_t>(sliceIndex);
            m_rendererBase.setActiveSurfaceWithLoadStore(*stagePayload.blockIdLease,
                                                         LoadOp::Clear,
                                                         StoreOp::Store,
                                                         LoadOp::DontCare,
                                                         StoreOp::DontCare);
            RenderBatch batch;
            batch.eye = eye;
            batch.geometry = std::move(perSlice);
            m_rendererBase.appendBatch(std::move(batch));
          }

          // Compute: compact IDs into buffers for CPU-side union/upload decisions.
          {
            ImgSlicePayload perSlice = stagePayload;
            perSlice.blockIdSliceIndexRaw = static_cast<int32_t>(sliceIndex);
            RenderBatch batch;
            batch.eye = eye;
            batch.pass.kind = BackendPassDesc::Kind::Compute;
            batch.geometry = std::move(perSlice);
            addExternalUse(batch,
                           blockSurface.colorAttachments.front().handle,
                           blockIdExternalKind(),
                           ExternalImageAspectHint::Color);
            m_rendererBase.appendBatch(std::move(batch));
          }
        }
      };

      prevStage =
        prevStage ? script.raster(label, {prevStage}, recordBlockId) : script.raster(label, {}, recordBlockId);
      continue;
    }

    auto recordStage = [&]() {
      const auto prevViewport = m_rendererBase.frameState().viewport;
      const auto prevSurface = m_rendererBase.frameState().activeSurface;
      auto guard = folly::makeGuard([&]() {
        m_rendererBase.frameState().updateViewportData(prevViewport);
        m_rendererBase.setActiveSurfaceWithLoadStore(prevSurface, Z3DRendererBase::Preserve);
      });

      const bool paging =
        stagePayload.image != nullptr && stagePayload.image->isVolumeDownsampled() && !stagePayload.fastPathOnly;

      if (stagePayload.stage == ImgSlicePayload::Stage::MergeLayers) {
        // MergeLayers is the one stage that both writes the output surface and
        // *samples* the layer-array render target. For Vulkan this needs to be
        // represented in pass.externalImageUses so the linear script can
        // pre-register bindless sampled-image indices before recording begins.
        m_rendererBase.frameState().updateViewportData(outputLease.descriptor.size);
        m_rendererBase.setActiveSurfaceWithLoadStore(outputLease,
                                                     LoadOp::Clear,
                                                     StoreOp::Store,
                                                     LoadOp::Clear,
                                                     StoreOp::Store);
        markOutputSurfaceSampled();

        RenderBatch batch;
        batch.eye = eye;
        batch.geometry = stagePayload;

        auto [layerColors, layerDepths] = layerArraySurfaceHandles(stagePayload.layerLease);
        for (const auto& h : layerColors) {
          addExternalUse(batch, h, ExternalImageUseKind::SampledRead, ExternalImageAspectHint::Color);
        }
        for (const auto& h : layerDepths) {
          addExternalUse(batch, h, ExternalImageUseKind::SampledRead, ExternalImageAspectHint::Depth);
        }
        m_rendererBase.appendBatch(std::move(batch));
        return;
      }

      if (writesOutput) {
        m_rendererBase.frameState().updateViewportData(outputLease.descriptor.size);
        m_rendererBase.setActiveSurfaceWithLoadStore(outputLease,
                                                     LoadOp::Clear,
                                                     StoreOp::Store,
                                                     LoadOp::Clear,
                                                     StoreOp::Store);
        markOutputSurfaceSampled();

        RenderBatch batch;
        batch.eye = eye;
        batch.geometry = stagePayload;
        m_rendererBase.appendBatch(std::move(batch));
        return;
      }

      CHECK(stagePayload.stage == ImgSlicePayload::Stage::DrawLayers)
        << "Unexpected non-output slice stage (expected DrawLayers/MergeLayers)";
      CHECK(stagePayload.layerLease && stagePayload.layerLease->hasVulkanImage())
        << "Slice DrawLayers stage expected a Vulkan layerLease for multi-channel rendering";
      CHECK(stagePayload.image != nullptr) << "Slice DrawLayers stage missing image pointer";

      m_rendererBase.frameState().updateViewportData(stagePayload.layerLease->descriptor.size);

      const uint32_t channelCount = static_cast<uint32_t>(stagePayload.image->numChannels());
      CHECK(channelCount > 1u) << "Slice layered DrawLayers requires multi-channel image";

      auto recordLayer = [&](uint32_t layerIndex) {
        const auto layerSurface = surfaceFromLeaseWithLayerIndex(*stagePayload.layerLease, layerIndex);
        m_rendererBase.setActiveSurfaceWithLoadStore(layerSurface,
                                                     LoadOp::Clear,
                                                     StoreOp::Store,
                                                     LoadOp::Clear,
                                                     StoreOp::Store);

        RenderBatch batch;
        batch.eye = eye;
        batch.geometry = stagePayload;
        m_rendererBase.appendBatch(std::move(batch));
      };

      if (paging && stagePayload.channelIndexRaw >= 0 && stagePayload.roundIndexRaw > 0) {
        const uint32_t active = static_cast<uint32_t>(stagePayload.channelIndexRaw);
        CHECK(active < channelCount) << "Slice paging active channel out of range: " << active
                                     << " >= " << channelCount;
        recordLayer(active);
      } else {
        for (uint32_t layer = 0; layer < channelCount; ++layer) {
          recordLayer(layer);
        }
      }
    };

    prevStage = prevStage ? script.raster(label, {prevStage}, recordStage) : script.raster(label, {}, recordStage);
  }

  return prevStage;
}

double Z3DImgSliceRenderer::progressiveProgress(Z3DEye eye) const
{
  if (!renderingStarted(eye)) {
    return 1.0;
  }
  if (m_rendererBase.activeBackend() != RenderBackend::Vulkan) {
    return m_progress[eye];
  }

  CHECK(m_img != nullptr);
  const size_t channelCount = m_img->numChannels();
  CHECK_LT(static_cast<size_t>(m_channelIdx[eye]), channelCount);
  CHECK(m_round[eye] == 0 || m_round[eye] == 1);
  // The preview accounts for half the work. Discovery and draw share each channel's remainder.
  const double channelsDone = m_channelIdx[eye] + 0.5 * m_round[eye];
  return 0.5 + 0.5 * channelsDone / static_cast<double>(channelCount);
}

void Z3DImgSliceRenderer::resetProgress(Z3DEye eye)
{
  m_progress[eye] = 0;
  m_channelIdx[eye] = -1;
  m_round[eye] = 0;
  if (m_progressiveLayerLease[eye]) {
    m_progressiveLayerLease[eye].release();
  }
}

void Z3DImgSliceRenderer::finishVulkanDiscovery(Z3DEye eye,
                                                uint32_t generation,
                                                size_t channelIndex,
                                                const std::vector<uint32_t>& blockIds,
                                                const folly::CancellationToken& cancellationToken)
{
  maybeCancel(cancellationToken);
  CHECK(m_rendererBase.activeBackend() == RenderBackend::Vulkan);
  CHECK(m_img != nullptr);
  CHECK_EQ(m_progressiveGeneration[eye], generation);
  CHECK_EQ(static_cast<size_t>(m_channelIdx[eye]), channelIndex);
  CHECK_LT(channelIndex, m_img->numChannels());
  CHECK_EQ(m_round[eye], 0);
  if (!blockIds.empty()) {
    ZBenchTimer timer(fmt::format("vulkan_slice_channel_{}", channelIndex));
    fillSlicePages(*m_img, channelIndex, blockIds, cancellationToken, timer);
  }
  m_round[eye] = 1;
}

void Z3DImgSliceRenderer::advanceChannel(Z3DEye eye)
{
  CHECK(m_img);
  CHECK_LT(static_cast<size_t>(m_channelIdx[eye]), m_img->numChannels());
  m_round[eye] = 0;
  if (static_cast<size_t>(++m_channelIdx[eye]) == m_img->numChannels()) {
    resetProgress(eye);
  }
}

void Z3DImgSliceRenderer::finalizeProgressiveRound(Z3DEye eye, bool lastRound, size_t channelCount)
{
  CHECK(m_rendererBase.activeBackend() == RenderBackend::Vulkan);
  CHECK(m_img);
  CHECK_EQ(channelCount, m_img->numChannels());
  if (m_channelIdx[eye] < 0) {
    CHECK(!lastRound);
    m_channelIdx[eye] = 0;
    m_round[eye] = 0;
  } else {
    CHECK(lastRound);
    CHECK_EQ(m_round[eye], 1);
    advanceChannel(eye);
  }
}

void Z3DImgSliceRenderer::releaseScratchResources()
{
  for (Z3DEye eye : {MonoEye, LeftEye, RightEye}) {
    resetProgress(eye);
  }
}

bool finalizeImgSliceRoundByKey(Z3DRendererBase& rendererBase,
                                uint64_t streamKey,
                                Z3DEye eye,
                                bool lastRound,
                                uint32_t channelCount)
{
  auto* ptr = reinterpret_cast<Z3DPrimitiveRenderer*>(static_cast<uintptr_t>(streamKey));
  if (!rendererBase.isRendererRegistered(ptr)) {
    return false;
  }
  if (auto* sr = dynamic_cast<Z3DImgSliceRenderer*>(ptr)) {
    sr->finalizeProgressiveRound(eye, lastRound, channelCount);
    return true;
  }
  return false;
}

void Z3DImgSliceRenderer::addSlice(const ZMesh& slice)
{
  if (slice.empty() || slice.numVertices() != slice.num3DTextureCoordinates()) {
    LOG(FATAL) << "Input slice should be plane triangles with 3D texture coordinates";
    return;
  }
  m_slices.push_back(slice);
}

void Z3DImgSliceRenderer::setSliceProjection(Z3DEye eye, const Z3DCamera& camera, const Z3DTileDescriptor& tile)
{
  Z3DSliceProjection projection;
  projection.setView(camera, eye, m_outputSize, tile);
  auto& view = m_sliceViews[eye];
  view.nearPixelSize = projection.nearPixelSize;
  view.pixelScaleOffset = projection.pixelScaleOffset;
  view.depthPlanes.clear();
  for (const auto& slice : m_slices) {
    view.depthPlanes.push_back(projection.depthPlane(slice));
  }
}

void Z3DImgSliceRenderer::drawSlicesGL(Z3DShaderProgram& shader, Z3DEye eye)
{
  const auto& view = m_sliceViews[eye];
  CHECK_EQ(view.depthPlanes.size(), m_slices.size());
  shader.setUniform("atlas_pixel_scale_offset", view.pixelScaleOffset);
  for (size_t i = 0; i < m_slices.size(); ++i) {
    shader.setUniform("atlas_slice_depth", view.depthPlanes[i]);
    renderTriangleList(*m_VAO, shader, m_slices[i]);
  }
}

void Z3DImgSliceRenderer::bindVolume(Z3DShaderProgram& shader, size_t idx) const
{
  // volumes
  auto* texture = m_img->channelTexture(idx);
  CHECK(texture != nullptr) << "Missing OpenGL texture for channel " << idx;
  shader.bindTexture(m_volumeUniformNames[0], texture);

  // colormap (GL LUT cache)
  if (auto* tex = colormapTextureGL((*m_colormaps)[idx]->get())) {
    shader.bindTexture(m_colormapUniformNames[0], tex);
  }

  CHECK_GL_ERROR
}

Z3DTexture* Z3DImgSliceRenderer::colormapTextureGL(const ZColorMap& cm, uint32_t width) const
{
  const uint64_t gen = cm.generation();
  auto itMeta = m_colormapCache.meta.find(&cm);
  auto itTex = m_colormapCache.textures.find(&cm);
  const bool needCreate = itMeta == m_colormapCache.meta.end() || itTex == m_colormapCache.textures.end() ||
                          itMeta->second.first != gen || itMeta->second.second != width;
  if (needCreate) {
    std::vector<uint8_t> lut;
    cm.buildLUTBGRA8(lut, width);
    if (lut.empty()) {
      return nullptr;
    }
    auto tex =
      std::make_unique<Z3DTexture>(GLint(GL_RGBA8), glm::uvec3(width, 1, 1), GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV);
    tex->updateImage(lut.data());
    m_colormapCache.textures[&cm] = std::move(tex);
    m_colormapCache.meta[&cm] = std::make_pair(gen, width);
  }
  return m_colormapCache.textures[&cm].get();
}

void Z3DImgSliceRenderer::compile()
{
  if (m_rendererBase.activeBackend() != RenderBackend::OpenGL) {
    return;
  }
  DCHECK(m_scVolumeSliceShader != nullptr);
  DCHECK(m_mergeChannelShader != nullptr);
  DCHECK(m_image3DSliceWithColorMapBlockIDsShader != nullptr);
  DCHECK(m_image3DSliceWithColorMapShader != nullptr);
  const std::string header = prepareShaderHeader();
  m_scVolumeSliceShader->setHeaderAndRebuild(header);
  m_mergeChannelShader->setHeaderAndRebuild(header);
  m_image3DSliceWithColorMapBlockIDsShader->setHeaderAndRebuild(header);
  m_image3DSliceWithColorMapShader->setHeader(header);
  m_shaderLevelCount = m_img ? m_img->numLevels() : 1;
}

std::string Z3DImgSliceRenderer::prepareShaderHeader()
{
  std::string header;
  header.reserve(192);

  const size_t numLevels = m_img ? m_img->numLevels() : 1;
  fmt::format_to(std::back_inserter(header), "#define LEVEL_COUNT {}\n", numLevels);

  if (m_img && m_img->numChannels() > 0) {
    fmt::format_to(std::back_inserter(header), "#define NUM_VOLUMES {}\n", m_img->numChannels());
  } else {
    header.append("#define NUM_VOLUMES 0\n#define DISABLE_TEXTURE_COORD_OUTPUT\n");
  }

  header.append("#define MAX_PROJ_MERGE\n");
  return m_rendererBase.generateHeader() + header;
}

double Z3DImgSliceRenderer::renderProgressively(Z3DEye eye)
{
  double progress = 1.0;
  bool needRender = m_img && !m_slices.empty();
  if (!needRender) {
    return progress;
  }

  // Depth test only; compositor handles blending later
  glEnable(GL_DEPTH_TEST);
  auto depthGuardProgress = folly::makeGuard([]() {
    glDisable(GL_DEPTH_TEST);
  });

  try {
    if (!m_fastRendering && m_img->isVolumeDownsampled()) {
      progress = renderSlice(eye, true);
    } else {
      renderSliceFast(eye);
    }

    return progress;
  }
  catch (const ZCancellationException&) {
    resetProgress(eye);
    throw;
  }
  catch (const folly::OperationCancelled&) {
    resetProgress(eye);
    throw;
  }
}

void Z3DImgSliceRenderer::render(Z3DEye eye)
{
  bool needRender = m_img && !m_slices.empty();
  if (!needRender) {
    return;
  }

  // Ensure depth testing during slice rendering
  glEnable(GL_DEPTH_TEST);
  auto depthGuard = folly::makeGuard([]() {
    glDisable(GL_DEPTH_TEST);
  });

  if (!m_fastRendering && m_img->isVolumeDownsampled()) {
    renderSlice(eye);
  } else {
    renderSliceFast(eye);
  }
}

double Z3DImgSliceRenderer::renderSlice(Z3DEye eye, bool progressive)
{
  if (m_shaderLevelCount != m_img->numLevels()) {
    compile();
  }
  if (progressive && m_progress[eye] == 0) {
    renderSliceFast(eye);
    m_progress[eye] = 0.5;
    return m_progress[eye];
  }

  const auto& sceneState = m_rendererBase.sceneState();
  const auto& viewState = m_rendererBase.viewState();
  const auto& eyeState = viewState.eyes[eye];
  auto cancellationToken = Z3DRenderGlobalState::instance().currentCancellationToken();
  const float devicePixelRatio = sceneState.devicePixelRatio;
  auto& scratchPool = m_rendererBase.scratchPool();

  float n = viewState.nearClip;
  glm::vec2 pixelEyeSpaceSize = m_sliceViews[eye].nearPixelSize;
  float ze_to_screen_pixel_voxel_size =
    volumePixelScale(pixelEyeSpaceSize, n, devicePixelRatio, viewState.eyes[MonoEye].isPerspective);

  Z3DScratchResourcePool::RenderTargetLease layerLease;
  if (m_img->numChannels() > 1) {
    layerLease = scratchPool.acquireLayerArrayRenderTarget(m_outputSize, static_cast<uint32_t>(m_img->numChannels()));
    // VLOG(1) << "lease acquired";
  }
  for (size_t i = 0; i < m_img->numChannels(); ++i) {
    LOG(INFO) << "";
    ZBenchTimer bt(fmt::format("render slice ch{}", i));

    maybeCancel(cancellationToken);

    // Acquire a scratch Block ID RT with a single color attachment
    auto blockLease = scratchPool.acquireBlockIdRenderTarget(m_outputSize, 1, progressive ? -1.0 : 1.0);

    if (blockLease.renderTarget->attachment(GL_COLOR_ATTACHMENT0)->numPixels() * 4 != m_blockIDs.size()) {
      m_blockIDs.resize(blockLease.renderTarget->attachment(GL_COLOR_ATTACHMENT0)->numPixels() * 4);
    }

    Z3DBlockIdCollector blockIdCollector(m_img->maxPagedBlockID());
    { // scope for block id shader
      m_image3DSliceWithColorMapBlockIDsShader->bind();
      auto guard = folly::makeGuard([=, this]() {
        m_image3DSliceWithColorMapBlockIDsShader->release();
      });

      m_image3DSliceWithColorMapBlockIDsShader->setUniform("ze_to_screen_pixel_voxel_size",
                                                           ze_to_screen_pixel_voxel_size);
      m_image3DSliceWithColorMapBlockIDsShader->setProjectionViewMatrixUniform(eyeState.projectionViewMatrix);
      m_image3DSliceWithColorMapBlockIDsShader->setViewMatrixUniform(eyeState.viewMatrix);

      // render block ids
      const GLenum drawBuffers[] = {GL_COLOR_ATTACHMENT0};

      m_img->setBlockIDGeometryUniforms(*m_image3DSliceWithColorMapBlockIDsShader);

      for (auto& slice : m_slices) {
        blockLease.renderTarget->bind();
        glDrawBuffers(1, drawBuffers);
        glClear(GL_COLOR_BUFFER_BIT);

        renderTriangleList(*m_VAO, *m_image3DSliceWithColorMapBlockIDsShader, slice);

        blockLease.renderTarget->release();

        maybeCancel(cancellationToken);

        blockLease.renderTarget->attachment(GL_COLOR_ATTACHMENT0)
          ->downloadTextureToBuffer(GL_RGBA_INTEGER, GL_UNSIGNED_INT, m_blockIDs.data());
        blockIdCollector.addBuffer(std::span<const uint32_t>(m_blockIDs.data(), m_blockIDs.size()));

        maybeCancel(cancellationToken);
      }
      // glFinish();
    }
    std::vector<uint32_t> missingBlockIDs;
    blockIdCollector.fillSortedBlockIds(missingBlockIDs, Z3DBlockIdSortOrder::Ascending);
    if (shouldBenchmarkZ3DBlockIdCollectors()) {
      blockIdCollector.benchmarkCollectors(fmt::format("GL slice channel {}", i), Z3DBlockIdSortOrder::Ascending);
    }
    bt.recordEvent("render and collect blockids");

    maybeCancel(cancellationToken);

    fillSlicePages(*m_img, i, missingBlockIDs, cancellationToken, bt);
    auto& shader = m_img->bindFullResRenderShader(*m_image3DSliceWithColorMapShader, i);
    auto shaderGuard = folly::makeGuard([&shader]() {
      shader.release();
    });
    shader.setUniform("ze_to_screen_pixel_voxel_size", ze_to_screen_pixel_voxel_size);
    shader.setProjectionViewMatrixUniform(eyeState.projectionViewMatrix);
    shader.setViewMatrixUniform(eyeState.viewMatrix);

    const bool layered = m_img->numChannels() > 1;
    if (layered) {
      layerLease.renderTarget->attachSlice(i);
      layerLease.renderTarget->bind();
      layerLease.renderTarget->clear();
    }
    auto layerGuard = folly::makeGuard([&]() {
      if (layered) {
        layerLease.renderTarget->release();
      }
    });

    // On macOS the page bindings must be applied after selecting the target layer.
    m_img->bindFullResRenderTextures(shader, i);
    if (auto* tex = colormapTextureGL((*m_colormaps)[i]->get())) {
      shader.bindTexture("colormap", tex);
    }
    drawSlicesGL(shader, eye);
    bt.recordEvent("render image3d slice");
  }

  if (m_img->numChannels() > 1) {
    m_mergeChannelShader->bind();
    m_mergeChannelShader->bindTexture("color_texture", layerLease.renderTarget->attachment(GL_COLOR_ATTACHMENT0));
    m_mergeChannelShader->bindTexture("depth_texture", layerLease.renderTarget->attachment(GL_DEPTH_ATTACHMENT));
    renderScreenQuad(*m_VAO, *m_mergeChannelShader);
    m_mergeChannelShader->release();
  }

  CHECK_GL_ERROR

  m_progress[eye] = 0;
  return 1;
}

void Z3DImgSliceRenderer::renderSliceFast(Z3DEye eye)
{
  auto& scratchPool = m_rendererBase.scratchPool();

  m_scVolumeSliceShader->bind();
  m_rendererBase.setGlobalShaderParameters(*m_scVolumeSliceShader, eye);

  Z3DScratchResourcePool::RenderTargetLease layerLease;
  if (m_img->numChannels() == 1) {
    bindVolume(*m_scVolumeSliceShader, 0);
    drawSlicesGL(*m_scVolumeSliceShader, eye);
  } else {
    layerLease = scratchPool.acquireLayerArrayRenderTarget(m_outputSize, static_cast<uint32_t>(m_img->numChannels()));
    // VLOG(1) << "lease acquired";
    for (size_t j = 0; j < m_img->numChannels(); ++j) {
      layerLease.renderTarget->attachSlice(j);
      layerLease.renderTarget->bind();
      layerLease.renderTarget->clear();

      bindVolume(*m_scVolumeSliceShader, j);
      drawSlicesGL(*m_scVolumeSliceShader, eye);

      layerLease.renderTarget->release();
    }
  }

  m_scVolumeSliceShader->release();

  if (m_img->numChannels() > 1) {
    m_mergeChannelShader->bind();
    m_mergeChannelShader->bindTexture("color_texture", layerLease.renderTarget->attachment(GL_COLOR_ATTACHMENT0));
    m_mergeChannelShader->bindTexture("depth_texture", layerLease.renderTarget->attachment(GL_DEPTH_ATTACHMENT));
    renderScreenQuad(*m_VAO, *m_mergeChannelShader);
    m_mergeChannelShader->release();
  }

  CHECK_GL_ERROR
}

void Z3DImgSliceRenderer::createResources(RenderBackend backend)
{
  if (backend != RenderBackend::OpenGL) {
    return;
  }
  m_scVolumeSliceShader = std::make_unique<Z3DShaderProgram>();
  m_mergeChannelShader = std::make_unique<Z3DShaderProgram>();
  m_image3DSliceWithColorMapBlockIDsShader = std::make_unique<Z3DShaderProgram>();

  const std::string header = prepareShaderHeader();
  m_scVolumeSliceShader->loadFromSourceFile("transform_with_3dtexture.vert",
                                            "volume_slice_with_colormap_single_channel.frag",
                                            header);
  m_mergeChannelShader->loadFromSourceFile("pass.vert", "image2d_array_compositor.frag", header);
  m_image3DSliceWithColorMapBlockIDsShader->loadFromSourceFile("transform_with_3dtexture_and_eye_coordinate.vert",
                                                               "image3d_slice_with_transfun_blockID.frag",
                                                               header);
  m_image3DSliceWithColorMapShader =
    std::make_unique<Z3DPagedShader>("transform_with_3dtexture_and_eye_coordinate.vert",
                                     "image3d_slice_with_colormap.frag",
                                     header);
  CHECK_GL_ERROR;

  m_VAO = std::make_unique<Z3DVertexArrayObject>(1);
  m_shaderLevelCount = m_img ? m_img->numLevels() : 1;
}

void Z3DImgSliceRenderer::destroyResources()
{
  m_scVolumeSliceShader.reset();
  m_mergeChannelShader.reset();
  m_image3DSliceWithColorMapBlockIDsShader.reset();
  m_image3DSliceWithColorMapShader.reset();
  m_VAO.reset();
}

} // namespace nim
