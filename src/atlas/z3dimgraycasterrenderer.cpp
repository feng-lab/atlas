#include "z3dimgraycasterrenderer.h"
#include "z3dvolumeprojection.h"
#include "zcommandlineflags.h"

#include "z3dtexture.h"
#include "z3dexportcapacityerror.h"
#include "z3dvolumerefinement.h"
#include "z3drendertarget.h"
#include "z3dblockidcollector.h"
#include "z3dimg.h"
#include "z3dimgpagingstats.h"
#include "zmesh.h"
#include "zbenchtimer.h"
#include "zimgcache.h"
#include "zimgregioncache.h"
#include "zlog.h"
#include "zcancellation.h"
#include "z3dscratchresourcepool.h"
#include "z3drenderglobalstate.h"
#include "z3drenderervulkanbackend.h"
#include "zvulkanblockidplan.h"
#include "zvulkanresidencymanager.h"
#include "zvulkantexture.h"
#include <folly/OperationCancelled.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <mutex>
#include <optional>
#include <span>
#include <vector>

ABSL_DECLARE_FLAG(nim::VulkanBlockIdCompactionMethod, atlas_vk_blockid_compaction_method);
ABSL_DECLARE_FLAG(bool, atlas_benchmark_vk_blockid_compaction);
ABSL_FLAG(bool,
          atlas_vk_compute_blockid_discovery,
          true,
          "Discover paged Vulkan volume blocks directly in compute with GPU-unique compaction. "
          "Disable to use raster discovery. "
          "Other compaction methods and compaction benchmarks use raster discovery.");

ABSL_FLAG(uint32_t,
          atlas_volume_rendering_maximum_round,
          100,
          "Maximum paging rounds per visible volume channel. Resolve accumulated samples at this limit.");

ABSL_FLAG(uint32_t,
          atlas_volume_rendering_progressive_blockid_effective_attachments,
          2,
          "Caps groups of four block IDs per ray in each interactive volume refinement round. "
          "Lower values reduce per-round latency (more frequent refinement updates) but may require more rounds "
          "to converge. Set to 0 to use the full configured limit.");

ABSL_FLAG(bool,
          atlas_volume_rendering_sample_lod_transitions,
          false,
          "Experimental. Advance paged volume resolution at the first sample that reaches the next level's "
          "projected voxel size. The default checks for level changes on brick entry.");

ABSL_FLAG(bool,
          atlas_volume_rendering_analytic_ray_setup,
          true,
          "Reconstruct volume rays from full-frame pixel coordinates on OpenGL and Vulkan. "
          "Set to false to rasterize the clipped mesh into entry and exit textures.");

ABSL_FLAG(bool,
          atlas_enable_benchmark_raw_mip_export,
          false,
          "Enable benchmark-only raw MIP export support. Disabled by default so the normal rendering path "
          "does not compile or use the benchmark export shaders.");

ABSL_FLAG(bool,
          atlas_enable_benchmark_screen_space_sufficiency_audit,
          false,
          "Enable benchmark-only screen-space sufficiency audit support. Disabled by default so the normal "
          "rendering path does not compile or use the benchmark audit shaders.");

ABSL_DECLARE_FLAG(bool, atlas_log_3d_paging_frame_stats);
ABSL_DECLARE_FLAG(bool, atlas_log_3d_paging_round_stats);
ABSL_DECLARE_FLAG(bool, run_export_3d_animation);
ABSL_DECLARE_FLAG(bool, run_export_3d_scene);

#if defined(__linux__)
ABSL_FLAG(bool, atlas_debug_texture_output, false, "produce debug intermediate texture to /data/testoutput");
#endif

namespace nim {

namespace {

uint32_t volumeRoundLimit()
{
  return volume_refinement::checkedRoundLimit(absl::GetFlag(FLAGS_atlas_volume_rendering_maximum_round));
}

void checkVolumeRefinementCapacity(const ImgRaycasterPayload& payload,
                                   const Z3DScratchResourcePool::RenderTargetLease& output,
                                   const ZVulkanResidencyManager& residency)
{
  if (!residency.strictBudgetActive()) {
    return;
  }

  CHECK(payload.lastAccumLease && payload.currentAccumLease && payload.channelLayerLease && payload.blockIdDiscovery);
  const auto layer = static_cast<size_t>(payload.channelIndexRaw);
  CHECK_LT(layer, payload.visibleChannels.size());
  const auto texels = [](glm::uvec3 size) {
    return uint64_t{size.x} * size.y * size.z;
  };
  const auto& image = *payload.image;
  const auto channel = payload.visibleChannels[layer];
  const uint64_t samples =
    (texels(image.channelDimensions(channel)) + texels(image.imageCacheSize())) * sizeof(uint8_t);
  const uint64_t metadata =
    (texels(image.pageDirectorySize()) + texels(image.pageTableCacheSize())) * sizeof(glm::uvec4);
  // The raster targets can be reclaimed before drawing. Allow for the larger
  // of discovery and the refinement cycle, which keeps both accumulators,
  // the channel layers and the merged output across submissions.
  const auto& target = payload.blockIdDiscovery->target;
  const uint64_t discovery = target ? target->estimatedBytes() : 0u;
  const uint64_t draw =
    payload.currentAccumLease->estimatedBytes() + payload.channelLayerLease->estimatedBytes() + output.estimatedBytes();
  const uint64_t estimate = samples + metadata + payload.lastAccumLease->estimatedBytes() +
                            (payload.entryExitLease ? payload.entryExitLease->estimatedBytes() : 0u) +
                            std::max(discovery, draw);
  const auto budget = residency.effectiveBrokerBudgetBytes();
  if (estimate > budget) {
    throw Z3DExportCapacityError(
      fmt::format("Vulkan volume refinement estimates {} bytes with a budget of {} bytes.", estimate, budget));
  }
}

[[nodiscard]] std::vector<size_t> visibleChannelIndices(const std::vector<bool>& visibilities)
{
  std::vector<size_t> visibleChannels;
  visibleChannels.reserve(visibilities.size());
  for (size_t i = 0; i < visibilities.size(); ++i) {
    if (visibilities[i]) {
      visibleChannels.push_back(i);
    }
  }
  return visibleChannels;
}

[[nodiscard]] bool isMIPFamilyMode(ImgCompositingMode mode)
{
  switch (mode) {
    case ImgCompositingMode::MaximumIntensityProjection:
    case ImgCompositingMode::MIPOpaque:
    case ImgCompositingMode::LocalMIP:
    case ImgCompositingMode::LocalMIPOpaque:
      return true;
    case ImgCompositingMode::DirectVolumeRendering:
    case ImgCompositingMode::IsoSurface:
    case ImgCompositingMode::XRay:
      return false;
  }
  return false;
}

[[nodiscard]] bool benchmarkRawMIPExportEnabled()
{
  return absl::GetFlag(FLAGS_atlas_enable_benchmark_raw_mip_export);
}

[[nodiscard]] bool benchmarkScreenSpaceAuditEnabled()
{
  return absl::GetFlag(FLAGS_atlas_enable_benchmark_screen_space_sufficiency_audit);
}

[[nodiscard]] glm::vec2
rayPixelSize(const Z3DAnalyticRaySetup& setup, const RendererViewState& viewState, glm::uvec2 outputSize)
{
  return setup.enabled ? setup.nearPixelSize : viewState.eyes[MonoEye].frustumNearPlaneSize / glm::vec2(outputSize);
}

} // namespace

bool volume_refinement::finishChannelAfterDraw(bool pagingComplete, bool atRoundLimit)
{
  if (atRoundLimit && !pagingComplete &&
      (absl::GetFlag(FLAGS_run_export_3d_scene) || absl::GetFlag(FLAGS_run_export_3d_animation))) {
    // A CLI process can render many frames, channels and tiles, including concurrent tile workers.
    static std::once_flag warning;
    std::call_once(warning, [] {
      LOG(WARNING) << "Volume rendering reached the " << volumeRoundLimit()
                   << "-round limit before paging could confirm completion. The export may contain less detail. "
                      "Increase --atlas_volume_rendering_maximum_round if needed.";
    });
  }
  return pagingComplete || atRoundLimit;
}

Z3DImgRaycasterRenderer::Z3DImgRaycasterRenderer(Z3DRendererBase& rendererBase)
  : Z3DPrimitiveRenderer(rendererBase)
  , m_textureAndEyeCoordinateRenderer(m_rendererBase)
{
  createResources(m_rendererBase.activeBackend());

  // Render targets (layer, block-id, entry/exit) are acquired from the scratch pool on demand.
}

void Z3DImgRaycasterRenderer::setData(Z3DImg& img)
{
  // The cache keys refer to parameters owned by the previous image.
  m_transferCache.textures.clear();
  m_transferCache.meta.clear();
  m_img = &img;

  if (m_img->numChannels() != m_volumeUniformNames.size()) {
    m_volumeUniformNames.clear();
    m_volumeDimensionNames.clear();
    m_transferFuncUniformNames.clear();
    for (size_t i = 0; i < m_img->numChannels(); ++i) {
      m_volumeUniformNames.push_back(fmt::format("volume_{}", i + 1));
      m_volumeDimensionNames.push_back(fmt::format("volume_dimensions_{}", i + 1));
      m_transferFuncUniformNames.push_back(fmt::format("transfer_function_{}", i + 1));
    }
  }
  setChannelCount(m_img->numChannels());
  compile();
}

size_t Z3DImgRaycasterRenderer::pendingVulkanDrawChannel(Z3DEye eye) const
{
  CHECK(vulkanDrawPending(eye));
  CHECK_GE(m_channelIdx[eye], 0);
  // The layer index counts visible channels. The cache is keyed by source channel.
  const auto channels = visibleChannelIndices(m_channelVisibilities);
  const auto layer = static_cast<size_t>(m_channelIdx[eye]);
  CHECK_LT(layer, channels.size());
  return channels[layer];
}

std::vector<ImgRaycasterPayload> Z3DImgRaycasterRenderer::buildVulkanStagePayloads(Z3DEye eye,
                                                                                   bool interactiveProgressivePaging)
{
  std::vector<ImgRaycasterPayload> stages;
  if (m_rendererBase.activeBackend() != RenderBackend::Vulkan) {
    return stages;
  }

  if (!m_img || !hasVisibleRendering()) {
    return stages;
  }

  CHECK_EQ(m_channelVisibilities.size(), m_img->numChannels());
  const auto visibleChannels = visibleChannelIndices(m_channelVisibilities);

  if (visibleChannels.empty()) {
    return stages;
  }

  CHECK(m_outputSize.x > 0u && m_outputSize.y > 0u) << "Vulkan img raycaster output size is zero.";

  const bool planarGeometry = !m_quads.empty();
  const bool pagedPlanarGeometry =
    planarGeometry && m_img->is3DData() && !m_fastRendering && m_img->isVolumeDownsampled();
  if (planarGeometry && !pagedPlanarGeometry && m_channelIdx[eye] >= 0) {
    // A fast planar draw is not part of a progressive paging cycle.
    resetProgress(eye);
  }

  ImgRaycasterPayload common;
  common.streamKey = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(this));
  common.image = m_img;
  common.outputSize = m_outputSize;
  common.samplingRate = m_samplingRateValue;
  common.isoValue = m_isoValue;
  common.localMIPThreshold = m_localMIPThreshold;
  common.compositingMode = m_compositingModeValue;
  common.fastPathOnly = m_fastRendering || !m_img->isVolumeDownsampled() || (planarGeometry && !pagedPlanarGeometry);
  common.visibleChannels = visibleChannels;
  common.transferFunctions = &m_transferFunctions;
  const uint32_t maxRounds = common.fastPathOnly || planarGeometry ? 1u : volumeRoundLimit();
  common.roundsRemaining = maxRounds - static_cast<uint32_t>(m_round[eye]);
  common.channelIndexRaw = m_channelIdx[eye];
  common.roundIndexRaw = m_round[eye];
  common.interactiveProgressivePaging = interactiveProgressivePaging;
  common.planarGeometry = planarGeometry;
  common.analyticRaySetup = m_analyticRaySetup;

  // Progressive init parity with GL: if starting progressive (channelIdx < 0), bump
  // generation so the Vulkan path clears/refreshes progressive targets.
  if (!common.fastPathOnly) {
    if (m_channelIdx[eye] < 0) {
      ++m_progressiveGeneration[eye];
    }
  }
  common.progressiveGeneration = m_progressiveGeneration[eye];

  if (absl::GetFlag(FLAGS_atlas_log_3d_paging_frame_stats)) {
    if (!common.fastPathOnly && m_img) {
      const uint32_t gen = common.progressiveGeneration;
      auto& statsPtr = m_pagingFrameStats[eye];
      auto& statsGen = m_pagingFrameStatsGeneration[eye];
      if (!statsPtr || statsGen != gen) {
        Z3DImgPagingFrameStats::CreateInfo info;
        info.label = m_img->imgPack().name().toStdString();
        info.numChannels = m_img->numChannels();
        info.maxRounds = maxRounds;
        info.streamKey = common.streamKey;
        info.progressiveGeneration = gen;
        statsPtr = std::make_shared<Z3DImgPagingFrameStats>(std::move(info));
        statsGen = gen;
      }
      m_img->setReadStatsSink(statsPtr.get());
    } else if (m_img) {
      // Avoid attributing unrelated reads to a stale sink when we are not paging.
      m_img->setReadStatsSink(nullptr);
      m_pagingFrameStats[eye].reset();
      m_pagingFrameStatsGeneration[eye] = 0;
    }
  }

  // Entry geometry is needed only for planar draws and for the legacy entry/exit stage.
  std::vector<glm::vec3> entryPositions;
  std::vector<glm::vec3> entryTexCoords;

  auto populateFromEntryExitMesh = [&]() {
    const auto& positions = m_entryExitMesh.vertices();
    const auto& texCoords = m_entryExitMesh.textureCoordinates3D();
    const auto& indices = m_entryExitMesh.indices();

    entryPositions.assign(positions.begin(), positions.end());
    entryTexCoords.assign(texCoords.begin(), texCoords.end());
    common.entryHasIndices = m_entryExitMesh.hasIndices();
    if (common.entryHasIndices) {
      common.entryIndices.assign(indices.begin(), indices.end());
    }
    common.entryPrimitive = static_cast<uint32_t>(m_entryExitMesh.type());
    common.entryFlipped = m_entryExitMeshFlipped;
  };

  auto populateFromQuads = [&]() {
    std::vector<glm::vec3> positions;
    std::vector<glm::vec3> texCoords;
    positions.reserve(m_quads.size() * 6);
    texCoords.reserve(m_quads.size() * 6);

    auto appendVertex = [&](const glm::vec3& pos, const glm::vec3& tex) {
      positions.push_back(pos);
      texCoords.push_back(tex);
    };

    for (const auto& quad : m_quads) {
      const auto& verts = quad.vertices();
      if (verts.empty()) {
        continue;
      }
      const auto& tex3d = quad.textureCoordinates3D();
      const auto& tex2d = quad.textureCoordinates2D();
      const bool has3d = tex3d.size() == verts.size();
      const bool has2d = tex2d.size() == verts.size();

      auto texAt = [&](size_t idx) {
        if (has3d) {
          return tex3d[idx];
        }
        if (has2d) {
          const auto& uv = tex2d[idx];
          return glm::vec3(uv.x, uv.y, 0.0f);
        }
        return glm::vec3(0.0f);
      };

      if (quad.hasIndices()) {
        const auto& quadIndices = quad.indices();
        if (quadIndices.size() >= 3) {
          for (size_t idx = 0; idx + 2 < quadIndices.size(); idx += 3) {
            const uint32_t i0 = quadIndices[idx];
            const uint32_t i1 = quadIndices[idx + 1];
            const uint32_t i2 = quadIndices[idx + 2];
            if (i0 < verts.size() && i1 < verts.size() && i2 < verts.size()) {
              appendVertex(verts[i0], texAt(i0));
              appendVertex(verts[i1], texAt(i1));
              appendVertex(verts[i2], texAt(i2));
            }
          }
        }
        continue;
      }

      if (verts.size() == 4) {
        // Expand the triangle strip quad (0,1,2,3) into a triangle list. The second
        // triangle must swap winding relative to strip order so the quad is watertight.
        static constexpr std::array<uint32_t, 6> kQuadTris{0, 1, 2, 2, 1, 3};
        for (auto idx : kQuadTris) {
          if (idx < verts.size()) {
            appendVertex(verts[idx], texAt(idx));
          }
        }
        continue;
      }

      for (size_t idx = 0; idx < verts.size(); ++idx) {
        appendVertex(verts[idx], texAt(idx));
      }
    }

    if (!positions.empty()) {
      common.entryHasIndices = false;
      common.entryPrimitive = static_cast<uint32_t>(ZMesh::Type::TRIANGLES);
      common.entryFlipped = false;
      entryPositions = std::move(positions);
      entryTexCoords = std::move(texCoords);
    }
  };

  if (!common.planarGeometry && !common.analyticRaySetup.enabled && m_entryExitMeshValid &&
      !m_entryExitMesh.vertices().empty()) {
    populateFromEntryExitMesh();
  } else if (common.planarGeometry) {
    populateFromQuads();
  }

  if (common.planarGeometry || !common.analyticRaySetup.enabled) {
    CHECK(!entryPositions.empty()) << "Vulkan img raycaster is missing entry geometry for the current draw.";
  }

  const bool needsEntryExit = !planarGeometry && !common.analyticRaySetup.enabled;
  // GL parity for progressive: render entry/exit exactly once per progressive cycle.
  // For fast-only rendering, render every frame.
  const bool entryExitThisFrame = needsEntryExit && (common.fastPathOnly || common.channelIndexRaw < 0);

  auto& pool = m_rendererBase.scratchPool();

  if (needsEntryExit) {
    if (common.fastPathOnly) {
      // Fast export/GUI frames consume entry/exit within the same staged render, so
      // keep the lease temporary and let the scratch pool reuse it for the next
      // renderer instead of pinning one target per image renderer.
      auto entryExitLease = pool.acquireEntryExitRenderTarget(m_outputSize,
                                                              2u,
                                                              ScratchFormat::RGBA32F,
                                                              std::optional<RenderBackend>(RenderBackend::Vulkan));
      common.entryExitLease = std::make_shared<Z3DScratchResourcePool::RenderTargetLease>(std::move(entryExitLease));
    } else {
      // Progressive rendering samples the same entry/exit image across multiple
      // frames in the progressive cycle, so it remains renderer-owned.
      if (!m_entryExitLease.hasVulkanImage() || m_entryExitLease.descriptor.size != m_outputSize) {
        m_entryExitLease.release();
        m_entryExitLease = pool.acquireEntryExitRenderTarget(m_outputSize,
                                                             2u,
                                                             ScratchFormat::RGBA32F,
                                                             std::optional<RenderBackend>(RenderBackend::Vulkan));
      }
      common.entryExitLease =
        std::make_shared<Z3DScratchResourcePool::RenderTargetLease>(m_entryExitLease.borrowedView());
    }
  }

  if (!common.fastPathOnly) {
    // The preview only seeds the layer array. Round zero initializes the accumulators.
    if (!planarGeometry && common.channelIndexRaw >= 0) {
      ensureRaycastAccumulators(eye);

      CHECK(m_lastRaycastAccum[eye]) << "Vulkan progressive raycaster missing last accum lease.";
      CHECK(m_currentRaycastAccum[eye]) << "Vulkan progressive raycaster missing current accum lease.";
      common.lastAccumLease =
        std::make_shared<Z3DScratchResourcePool::RenderTargetLease>(m_lastRaycastAccum[eye].borrowedView());
      common.currentAccumLease =
        std::make_shared<Z3DScratchResourcePool::RenderTargetLease>(m_currentRaycastAccum[eye].borrowedView());
    }

    // Persistent per-eye layer array used for preview + progressive merges.
    // This mirrors the GL path's m_progressiveLayerLease behavior but is scoped
    // per eye for Vulkan.
    auto& layerLease = m_vulkanProgressiveLayerLease[eye];
    const uint32_t layerCount = static_cast<uint32_t>(visibleChannels.size());
    const bool needsReacquire = !layerLease.hasVulkanImage() || layerLease.descriptor.size != m_outputSize ||
                                layerLease.descriptor.layers < layerCount;
    if (needsReacquire) {
      layerLease.release();
      layerLease = pool.acquireLayerArrayRenderTarget(m_outputSize,
                                                      layerCount,
                                                      ScratchFormat::RGBA16,
                                                      ScratchFormat::Depth32F,
                                                      std::optional<RenderBackend>(RenderBackend::Vulkan));
    }
    common.channelLayerLease = std::make_shared<Z3DScratchResourcePool::RenderTargetLease>(layerLease.borrowedView());

  } else if (visibleChannels.size() > 1u) {
    // Fast multi-channel rendering (volume or planar): render per-channel results into a temporary
    // layer array then merge into the final output (GL parity).
    auto layerLease = pool.acquireLayerArrayRenderTarget(m_outputSize,
                                                         static_cast<uint32_t>(visibleChannels.size()),
                                                         ScratchFormat::RGBA16,
                                                         ScratchFormat::Depth32F,
                                                         std::optional<RenderBackend>(RenderBackend::Vulkan));
    common.channelLayerLease = std::make_shared<Z3DScratchResourcePool::RenderTargetLease>(std::move(layerLease));
  }

  stages.reserve(8);

  if (entryExitThisFrame) {
    ImgRaycasterPayload entryExit = common;
    entryExit.stage = ImgRaycasterPayload::Stage::EntryExit;
    entryExit.entryPositions = std::move(entryPositions);
    entryExit.entryTexCoords = std::move(entryTexCoords);
    stages.push_back(std::move(entryExit));
  }

  if (common.fastPathOnly) {
    if (visibleChannels.size() > 1u) {
      ImgRaycasterPayload layers = common;
      layers.stage = ImgRaycasterPayload::Stage::FastLayers;
      if (planarGeometry) {
        layers.entryPositions = std::move(entryPositions);
        layers.entryTexCoords = std::move(entryTexCoords);
      }
      stages.push_back(std::move(layers));

      ImgRaycasterPayload merge = common;
      merge.stage = ImgRaycasterPayload::Stage::FastMerge;
      stages.push_back(std::move(merge));
    } else {
      ImgRaycasterPayload direct = common;
      direct.stage = ImgRaycasterPayload::Stage::FastDirect;
      if (planarGeometry) {
        direct.entryPositions = std::move(entryPositions);
        direct.entryTexCoords = std::move(entryTexCoords);
      }
      stages.push_back(std::move(direct));
    }
    return stages;
  }

  if (common.channelIndexRaw < 0) {
    ImgRaycasterPayload preview = common;
    preview.stage = ImgRaycasterPayload::Stage::ProgressivePreviewLayers;
    if (planarGeometry) {
      preview.entryPositions = std::move(entryPositions);
      preview.entryTexCoords = std::move(entryTexCoords);
    }
    stages.push_back(std::move(preview));

    ImgRaycasterPayload merge = common;
    merge.stage = ImgRaycasterPayload::Stage::ProgressiveMerge;
    merge.requestFinalization = true;
    stages.push_back(std::move(merge));

    // Ensure the next progressive step starts with Block-ID discovery.
    m_vulkanProgressivePhase[eye] = VulkanProgressivePhase::BlockIdDiscovery;
    return stages;
  }

  if (planarGeometry) {
    const double discoveryScale = interactiveProgressivePaging ? -1.0 : 1.0;
    CHECK(pagedPlanarGeometry) << "Vulkan planar progressive stages require paged 3D data.";
    const VulkanProgressivePhase phase = m_vulkanProgressivePhase[eye];
    switch (phase) {
      case VulkanProgressivePhase::BlockIdDiscovery: {
        auto blockLease =
          pool.acquireBlockIdRenderTarget(m_outputSize, 1, discoveryScale, RenderBackend::Vulkan, ScratchFormat::R32UI);
        common.blockIdDiscovery = std::make_shared<ImgBlockIdDiscovery>(std::move(blockLease));

        ImgRaycasterPayload blockId = common;
        blockId.stage = ImgRaycasterPayload::Stage::ProgressivePlanarBlockId;
        blockId.entryPositions = std::move(entryPositions);
        blockId.entryTexCoords = std::move(entryTexCoords);
        stages.push_back(std::move(blockId));

        ImgRaycasterPayload compact = common;
        compact.stage = ImgRaycasterPayload::Stage::ProgressiveCompaction;
        stages.push_back(std::move(compact));

        m_vulkanProgressivePhase[eye] = VulkanProgressivePhase::Raycast;
        return stages;
      }
      case VulkanProgressivePhase::Raycast: {
        ImgRaycasterPayload draw = common;
        draw.stage = ImgRaycasterPayload::Stage::ProgressivePlanarDrawLayer;
        draw.entryPositions = std::move(entryPositions);
        draw.entryTexCoords = std::move(entryTexCoords);
        stages.push_back(std::move(draw));

        ImgRaycasterPayload merge = common;
        merge.stage = ImgRaycasterPayload::Stage::ProgressiveMerge;
        merge.requestFinalization = true;
        stages.push_back(std::move(merge));
        return stages;
      }
    }

    CHECK(false) << "Unhandled VulkanProgressivePhase for planar img raycaster";
  }

  // Progressive volume paging remains volumetric-only.
  CHECK(!planarGeometry) << "Vulkan progressive raycaster stages are volumetric-only.";

  // Discovery and raycast use separate submissions in one refinement step.
  // The filter protects the filled pages until the matching draw consumes them.
  const VulkanProgressivePhase phase = m_vulkanProgressivePhase[eye];
  switch (phase) {
    case VulkanProgressivePhase::BlockIdDiscovery: {
      // Keep the same four-ID groups per ray with or without raster targets.
      // Captures retain the full count even when interactive refinement is capped.
      const uint32_t cap = common.interactiveProgressivePaging
                             ? absl::GetFlag(FLAGS_atlas_volume_rendering_progressive_blockid_effective_attachments)
                             : 0u;
      const auto attachments = ZVulkanBlockIdPlan::volumeAttachments(pool.blockIdMaxAttachments(), cap);
      const bool compute = absl::GetFlag(FLAGS_atlas_vk_compute_blockid_discovery) &&
                           !absl::GetFlag(FLAGS_atlas_benchmark_vk_blockid_compaction) &&
                           absl::GetFlag(FLAGS_atlas_vk_blockid_compaction_method) ==
                             VulkanBlockIdCompactionMethod::AppendStorageParallelFlushGpuUnique;
      // Volume discovery indexes full-size depth and entry/exit textures by pixel.
      // Scaling would miss rays or fetch outside those textures, even during refinement.
      if (compute) {
        common.blockIdDiscovery = std::make_shared<ImgBlockIdDiscovery>(m_outputSize, attachments);
      } else {
        common.blockIdDiscovery =
          std::make_shared<ImgBlockIdDiscovery>(pool.acquireBlockIdRenderTarget(m_outputSize,
                                                                                static_cast<int>(attachments),
                                                                                /*scale=*/1.0,
                                                                                RenderBackend::Vulkan));
      }

      common.stage = ImgRaycasterPayload::Stage::ProgressiveBlockId;
      stages.push_back(common);
      if (!compute) {
        common.stage = ImgRaycasterPayload::Stage::ProgressiveCompaction;
        stages.push_back(std::move(common));
      }

      // Block-ID discovery (compaction + CPU upload) is a synchronous safe-point
      // boundary in the Vulkan backend. Once this submission returns, the cache is
      // ready for the next stage.
      m_vulkanProgressivePhase[eye] = VulkanProgressivePhase::Raycast;
      return stages;
    }
    case VulkanProgressivePhase::Raycast: {
      ImgRaycasterPayload progressive = common;
      progressive.stage = ImgRaycasterPayload::Stage::ProgressiveRaycast;
      stages.push_back(std::move(progressive));

      ImgRaycasterPayload copyToLayers = common;
      copyToLayers.stage = ImgRaycasterPayload::Stage::ProgressiveCopyToLayers;
      stages.push_back(std::move(copyToLayers));

      ImgRaycasterPayload merge = common;
      merge.stage = ImgRaycasterPayload::Stage::ProgressiveMerge;
      merge.requestFinalization = true;
      stages.push_back(std::move(merge));
      return stages;
    }
  }

  CHECK(false) << "Unhandled VulkanProgressivePhase for img raycaster";

  return stages;
}

ZVulkanLinearScript::SegmentHandle
Z3DImgRaycasterRenderer::recordVulkanStagesToScript(ZVulkanLinearScript& script,
                                                    Z3DEye eye,
                                                    Z3DScratchResourcePool::RenderTargetLease& outputLease,
                                                    ZVulkanLinearScript::SegmentHandle deps,
                                                    bool interactiveProgressivePaging)
{
  if (m_rendererBase.activeBackend() != RenderBackend::Vulkan) {
    return deps;
  }
  CHECK(outputLease.hasVulkanImage()) << "Raycaster script recording requires a Vulkan output lease";

  auto stages = buildVulkanStagePayloads(eye, interactiveProgressivePaging);
  if (stages.empty()) {
    return deps;
  }

  auto labelForStage = [&](const ImgRaycasterPayload& payload) -> std::string_view {
    using Stage = ImgRaycasterPayload::Stage;
    switch (payload.stage) {
      case Stage::Unspecified:
        CHECK(false) << "Unspecified ImgRaycasterPayload stage";
        return "ray_unspecified";
      case Stage::EntryExit:
        return "ray_entry_exit";
      case Stage::FastDirect:
        return "ray_fast_direct";
      case Stage::FastLayers:
        return "ray_fast_layers";
      case Stage::FastMerge:
        return "ray_fast_merge";
      case Stage::ProgressivePreviewLayers:
        return "ray_preview_layers";
      case Stage::ProgressiveBlockId:
        return "ray_block_id";
      case Stage::ProgressiveCompaction:
        return "ray_block_compact";
      case Stage::ProgressiveRaycast:
        return "ray_progressive_raycast";
      case Stage::ProgressiveCopyToLayers:
        return "ray_copy_to_layers";
      case Stage::ProgressivePlanarBlockId:
        return "ray_planar_block_id";
      case Stage::ProgressivePlanarDrawLayer:
        return "ray_planar_draw_layer";
      case Stage::ProgressiveMerge:
        if (payload.channelIndexRaw < 0) {
          return "ray_preview_merge";
        }
        return payload.planarGeometry ? "ray_planar_merge" : "ray_progressive_merge";
    }
    CHECK(false) << "Unhandled ImgRaycasterPayload stage";
    return "ray_unknown";
  };

  auto stageWritesOutput = [](ImgRaycasterPayload::Stage stage) -> bool {
    using Stage = ImgRaycasterPayload::Stage;
    switch (stage) {
      case Stage::Unspecified:
        CHECK(false) << "Unspecified ImgRaycasterPayload stage";
        return false;
      case Stage::FastDirect:
      case Stage::FastMerge:
      case Stage::ProgressiveMerge:
        return true;
      case Stage::EntryExit:
      case Stage::FastLayers:
      case Stage::ProgressivePreviewLayers:
      case Stage::ProgressiveBlockId:
      case Stage::ProgressiveCompaction:
      case Stage::ProgressiveRaycast:
      case Stage::ProgressiveCopyToLayers:
      case Stage::ProgressivePlanarBlockId:
      case Stage::ProgressivePlanarDrawLayer:
        return false;
    }
    return false;
  };

  ZVulkanLinearScript::SegmentHandle prevStage = deps;

  for (auto& stagePayload : stages) {
    const ImgRaycasterPayload::Stage stage = stagePayload.stage;
    const std::string_view label = labelForStage(stagePayload);
    const bool writesOutput = stageWritesOutput(stage);

    if (stage == ImgRaycasterPayload::Stage::ProgressiveBlockId && stagePayload.roundIndexRaw == 0 &&
        stagePayload.channelIndexRaw >= 0) {
      if (!interactiveProgressivePaging) {
        const auto& residency = m_rendererBase.scratchPool().ensureVulkanDevice().residencyManager();
        checkVolumeRefinementCapacity(stagePayload, outputLease, residency);
      }
      // GL parity: clear the "last" raycast accumulators at the start of a channel (round 0)
      // before any block-ID or raycast shaders sample them.
      //
      // This must run outside dynamic rendering. The scratch-use declaration
      // tells the linear script that these accumulators are fully overwritten
      // before later stages sample them, so residency prep must not restore
      // stale contents after cold reclaim.
      std::array<Z3DScratchResourcePool::VulkanScratchTextureUse, 2> scratchWrites{};
      size_t scratchWriteCount = 0;
      if (stagePayload.lastAccumLease && stagePayload.lastAccumLease->hasVulkanImage()) {
        if (auto* lastColor = stagePayload.lastAccumLease->colorAttachment(0)) {
          scratchWrites[scratchWriteCount++] =
            Z3DScratchResourcePool::VulkanScratchTextureUse{.texture = lastColor, .contentsRequired = false};
        }
        if (auto* lastDepth = stagePayload.lastAccumLease->colorAttachment(1)) {
          scratchWrites[scratchWriteCount++] =
            Z3DScratchResourcePool::VulkanScratchTextureUse{.texture = lastDepth, .contentsRequired = false};
        }
      }

      auto recordClear = [lastAccumLease = stagePayload.lastAccumLease](Z3DRendererVulkanBackend& backend) {
        if (!lastAccumLease || !lastAccumLease->hasVulkanImage()) {
          return;
        }
        ZVulkanTexture* lastColor = lastAccumLease->colorAttachment(0);
        ZVulkanTexture* lastDepth = lastAccumLease->colorAttachment(1);
        if (!lastColor || !lastDepth) {
          return;
        }

        const vk::ClearColorValue clear = vk::ClearColorValue(std::array<float, 4>{0.f, 0.f, 0.f, 0.f});
        const auto range = vk::ImageSubresourceRange{vk::ImageAspectFlagBits::eColor, 0u, 1u, 0u, 1u};

        backend.clearColorTextureToShaderReadOnly(*lastColor, clear, range, "ray_clear_last_accum");
        backend.clearColorTextureToShaderReadOnly(*lastDepth, clear, range, "ray_clear_last_accum");
      };

      const std::span<const Z3DScratchResourcePool::VulkanScratchTextureUse> scratchWriteSpan(scratchWrites.data(),
                                                                                              scratchWriteCount);
      prevStage =
        prevStage
          ? script.commandsInSubmissionWithScratchUses("ray_clear_last_accum",
                                                       {prevStage},
                                                       scratchWriteSpan,
                                                       recordClear)
          : script.commandsInSubmissionWithScratchUses("ray_clear_last_accum", {}, scratchWriteSpan, recordClear);
    }

    auto recordStage = [&]() {
      const auto prevViewport = m_rendererBase.frameState().viewport;
      const auto prevSurface = m_rendererBase.frameState().activeSurface;
      auto guard = folly::makeGuard([&]() {
        m_rendererBase.frameState().updateViewportData(prevViewport);
        m_rendererBase.setActiveSurfaceWithLoadStore(prevSurface, Z3DRendererBase::Preserve);
      });

      auto markActiveSurfaceSampled = [&]() {
        for (auto& att : m_rendererBase.frameState().activeSurface.colorAttachments) {
          att.finalUse = AttachmentFinalUse::Sampled;
        }
        if (m_rendererBase.frameState().activeSurface.depthAttachment) {
          m_rendererBase.frameState().activeSurface.depthAttachment->finalUse = AttachmentFinalUse::Sampled;
        }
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

      auto appendComputeBatch = [&](ImgRaycasterPayload payloadToMove) {
        RenderBatch batch;
        batch.eye = eye;
        batch.pass.kind = BackendPassDesc::Kind::Compute;
        batch.geometry = std::move(payloadToMove);
        m_rendererBase.appendBatch(std::move(batch));
      };

      auto addExternalSample = [](RenderBatch& batch, const AttachmentHandle& handle, ExternalImageAspectHint hint) {
        if (!handle.valid()) {
          return;
        }
        batch.pass.externalImageUses.push_back({handle, ExternalImageUseKind::SampledRead, hint});
      };

      auto appendBatchWithExternalSamples = [&](ImgRaycasterPayload payloadToMove,
                                                std::span<const AttachmentHandle> externalColorSamples,
                                                std::span<const AttachmentHandle> externalDepthSamples) {
        RenderBatch batch;
        batch.eye = eye;
        if (payloadToMove.computeBlockIds()) {
          batch.pass.kind = BackendPassDesc::Kind::Compute;
        }
        batch.geometry = std::move(payloadToMove);
        for (const auto& h : externalColorSamples) {
          addExternalSample(batch, h, ExternalImageAspectHint::Color);
        }
        for (const auto& h : externalDepthSamples) {
          addExternalSample(batch, h, ExternalImageAspectHint::Depth);
        }
        m_rendererBase.appendBatch(std::move(batch));
      };

      auto ensureOutputSurface = [&]() {
        m_rendererBase.frameState().updateViewportData(outputLease.descriptor.size);
        m_rendererBase.setActiveSurfaceWithLoadStore(outputLease,
                                                     LoadOp::Clear,
                                                     StoreOp::Store,
                                                     LoadOp::Clear,
                                                     StoreOp::Store);
        markActiveSurfaceSampled();
      };

      // (Preserve is a Z3DRendererBase tag, not a render-state mutation.)
      auto ensurePreserveOutputSurface = [&]() {
        m_rendererBase.frameState().updateViewportData(outputLease.descriptor.size);
        m_rendererBase.setActiveSurfaceWithLoadStore(outputLease, Z3DRendererBase::Preserve);
      };

      auto entryExitSurfaceHandles = [&]() -> std::vector<AttachmentHandle> {
        std::vector<AttachmentHandle> handles;
        if (stagePayload.entryExitLease) {
          const auto entrySurface = m_rendererBase.describeSurface(*stagePayload.entryExitLease);
          if (!entrySurface.colorAttachments.empty()) {
            handles.push_back(entrySurface.colorAttachments.front().handle);
          }
        }
        return handles;
      };

      auto layerArraySurfaceHandles = [&]() -> std::pair<std::vector<AttachmentHandle>, std::vector<AttachmentHandle>> {
        std::vector<AttachmentHandle> colors;
        std::vector<AttachmentHandle> depths;
        if (stagePayload.channelLayerLease) {
          const auto layerSurface = m_rendererBase.describeSurface(*stagePayload.channelLayerLease);
          if (!layerSurface.colorAttachments.empty()) {
            colors.push_back(layerSurface.colorAttachments.front().handle);
          }
          if (layerSurface.depthAttachment) {
            depths.push_back(layerSurface.depthAttachment->handle);
          }
        }
        return {std::move(colors), std::move(depths)};
      };

      auto accumSurfaceHandles =
        [&](
          const std::shared_ptr<Z3DScratchResourcePool::RenderTargetLease>& leasePtr) -> std::vector<AttachmentHandle> {
        std::vector<AttachmentHandle> handles;
        if (!leasePtr) {
          return handles;
        }
        const auto surface = m_rendererBase.describeSurface(*leasePtr);
        handles.reserve(surface.colorAttachments.size());
        for (const auto& att : surface.colorAttachments) {
          handles.push_back(att.handle);
        }
        return handles;
      };

      switch (stage) {
        case ImgRaycasterPayload::Stage::ProgressiveCompaction: {
          appendComputeBatch(std::move(stagePayload));
          return;
        }

        case ImgRaycasterPayload::Stage::FastDirect:
        case ImgRaycasterPayload::Stage::FastMerge:
        case ImgRaycasterPayload::Stage::ProgressiveMerge: {
          // Output-writing stages: draw into the filter-owned output surface.
          ensureOutputSurface();

          std::vector<AttachmentHandle> colorSamples;
          std::vector<AttachmentHandle> depthSamples;

          if (stage == ImgRaycasterPayload::Stage::FastMerge || stage == ImgRaycasterPayload::Stage::ProgressiveMerge) {
            auto [layerColors, layerDepths] = layerArraySurfaceHandles();
            colorSamples.insert(colorSamples.end(), layerColors.begin(), layerColors.end());
            depthSamples.insert(depthSamples.end(), layerDepths.begin(), layerDepths.end());
          } else {
            auto entryColors = entryExitSurfaceHandles();
            colorSamples.insert(colorSamples.end(), entryColors.begin(), entryColors.end());
          }

          appendBatchWithExternalSamples(std::move(stagePayload), colorSamples, depthSamples);
          return;
        }

        case ImgRaycasterPayload::Stage::EntryExit: {
          CHECK(stagePayload.entryExitLease && stagePayload.entryExitLease->hasVulkanImage())
            << "Raycaster EntryExit stage missing Vulkan entry/exit lease";
          m_rendererBase.frameState().updateViewportData(stagePayload.entryExitLease->descriptor.size);

          // Entry/exit renders into a 2-layer array target. Expand to two batches so the backend
          // can open distinct dynamic-rendering segments targeting each array-layer view.
          ImgRaycasterPayload templatePayload = stagePayload;
          for (uint32_t layer = 0; layer < 2; ++layer) {
            ImgRaycasterPayload perLayer = (layer == 0) ? std::move(stagePayload) : templatePayload;
            const auto layerSurface = surfaceFromLeaseWithLayerIndex(*templatePayload.entryExitLease, layer);
            m_rendererBase.setActiveSurfaceWithLoadStore(layerSurface,
                                                         LoadOp::Clear,
                                                         StoreOp::Store,
                                                         LoadOp::DontCare,
                                                         StoreOp::DontCare);
            markActiveSurfaceSampled();
            appendBatchWithExternalSamples(std::move(perLayer), {}, {});
          }
          stagePayload = {};
          return;
        }

        case ImgRaycasterPayload::Stage::ProgressiveBlockId: {
          CHECK(stagePayload.blockIdDiscovery);
          m_rendererBase.frameState().updateViewportData(stagePayload.blockIdDiscovery->size);
          if (auto& target = stagePayload.blockIdDiscovery->target) {
            CHECK(target->hasVulkanImage());
            m_rendererBase.setActiveSurfaceWithLoadStore(*target,
                                                         LoadOp::Clear,
                                                         StoreOp::Store,
                                                         LoadOp::DontCare,
                                                         StoreOp::DontCare);
            markActiveSurfaceSampled();
          }
          std::vector<AttachmentHandle> colorSamples = entryExitSurfaceHandles();
          auto lastAccumSamples = accumSurfaceHandles(stagePayload.lastAccumLease);
          colorSamples.insert(colorSamples.end(), lastAccumSamples.begin(), lastAccumSamples.end());
          appendBatchWithExternalSamples(std::move(stagePayload), colorSamples, {});
          return;
        }

        case ImgRaycasterPayload::Stage::ProgressivePlanarBlockId: {
          CHECK(stagePayload.blockIdDiscovery && stagePayload.blockIdDiscovery->target &&
                stagePayload.blockIdDiscovery->target->hasVulkanImage())
            << "Raycaster planar Block-ID stage missing Vulkan block-ID lease";
          m_rendererBase.frameState().updateViewportData(stagePayload.blockIdDiscovery->size);
          RendererFrameState::ActiveSurface blockSurface =
            m_rendererBase.describeSurface(*stagePayload.blockIdDiscovery->target);
          CHECK_EQ(blockSurface.colorAttachments.size(), 1u)
            << "Raycaster planar Block-ID pass expects exactly one color attachment";
          m_rendererBase.setActiveSurfaceWithLoadStore(blockSurface,
                                                       LoadOp::Clear,
                                                       StoreOp::Store,
                                                       LoadOp::DontCare,
                                                       StoreOp::DontCare);
          markActiveSurfaceSampled();
          appendBatchWithExternalSamples(std::move(stagePayload), {}, {});
          return;
        }

        case ImgRaycasterPayload::Stage::ProgressivePlanarDrawLayer: {
          CHECK(stagePayload.channelLayerLease && stagePayload.channelLayerLease->hasVulkanImage())
            << "Raycaster ProgressivePlanarDrawLayer stage missing Vulkan layer lease";
          CHECK(stagePayload.channelIndexRaw >= 0)
            << "Raycaster ProgressivePlanarDrawLayer stage requires non-negative channelIndexRaw";
          m_rendererBase.frameState().updateViewportData(stagePayload.channelLayerLease->descriptor.size);
          const uint32_t layerIndex = static_cast<uint32_t>(stagePayload.channelIndexRaw);
          const auto surface = surfaceFromLeaseWithLayerIndex(*stagePayload.channelLayerLease, layerIndex);
          m_rendererBase.setActiveSurfaceWithLoadStore(surface,
                                                       LoadOp::Clear,
                                                       StoreOp::Store,
                                                       LoadOp::Clear,
                                                       StoreOp::Store);
          markActiveSurfaceSampled();
          appendBatchWithExternalSamples(std::move(stagePayload), {}, {});
          return;
        }

        case ImgRaycasterPayload::Stage::ProgressiveRaycast: {
          CHECK(stagePayload.currentAccumLease && stagePayload.currentAccumLease->hasVulkanImage())
            << "Raycaster ProgressiveRaycast stage missing Vulkan current accum lease";
          m_rendererBase.frameState().updateViewportData(stagePayload.currentAccumLease->descriptor.size);
          m_rendererBase.setActiveSurfaceWithLoadStore(*stagePayload.currentAccumLease,
                                                       LoadOp::Clear,
                                                       StoreOp::Store,
                                                       LoadOp::DontCare,
                                                       StoreOp::DontCare);
          markActiveSurfaceSampled();
          std::vector<AttachmentHandle> colorSamples = entryExitSurfaceHandles();
          auto lastAccumSamples = accumSurfaceHandles(stagePayload.lastAccumLease);
          colorSamples.insert(colorSamples.end(), lastAccumSamples.begin(), lastAccumSamples.end());
          appendBatchWithExternalSamples(std::move(stagePayload), colorSamples, {});
          return;
        }

        case ImgRaycasterPayload::Stage::ProgressiveCopyToLayers: {
          CHECK(stagePayload.channelLayerLease && stagePayload.channelLayerLease->hasVulkanImage())
            << "Raycaster ProgressiveCopyToLayers stage missing Vulkan layer lease";
          CHECK(stagePayload.channelIndexRaw >= 0)
            << "Raycaster ProgressiveCopyToLayers stage requires non-negative channelIndexRaw";
          m_rendererBase.frameState().updateViewportData(stagePayload.channelLayerLease->descriptor.size);
          const uint32_t layerIndex = static_cast<uint32_t>(stagePayload.channelIndexRaw);

          const auto surface = surfaceFromLeaseWithLayerIndex(*stagePayload.channelLayerLease, layerIndex);
          // Keep the preview under rays that will resume in later interactive rounds.
          const bool preservePreview = stagePayload.interactiveProgressivePaging;
          m_rendererBase.setActiveSurfaceWithLoadStore(surface,
                                                       preservePreview ? LoadOp::Load : LoadOp::Clear,
                                                       StoreOp::Store,
                                                       preservePreview ? LoadOp::Load : LoadOp::Clear,
                                                       StoreOp::Store);
          markActiveSurfaceSampled();
          auto currentAccumSamples = accumSurfaceHandles(stagePayload.currentAccumLease);
          appendBatchWithExternalSamples(std::move(stagePayload), currentAccumSamples, {});
          return;
        }

        case ImgRaycasterPayload::Stage::FastLayers:
        case ImgRaycasterPayload::Stage::ProgressivePreviewLayers: {
          // Layer-array writers: expand to one batch per visible channel so the backend can open
          // a separate dynamic-rendering segment per array-layer view. The pipeline context
          // uses AttachmentHandle.index to determine which channel to render.
          CHECK(stagePayload.channelLayerLease && stagePayload.channelLayerLease->hasVulkanImage())
            << "Raycaster layered stage missing Vulkan layer lease";
          m_rendererBase.frameState().updateViewportData(stagePayload.channelLayerLease->descriptor.size);
          const uint32_t layerCount = static_cast<uint32_t>(stagePayload.visibleChannels.size());
          CHECK(layerCount > 0u) << "Raycaster layered stage missing visibleChannels";

          auto entryColors = entryExitSurfaceHandles();

          ImgRaycasterPayload templatePayload = stagePayload;
          for (uint32_t layer = 0; layer < layerCount; ++layer) {
            ImgRaycasterPayload perLayer = templatePayload;
            const auto layerSurface = surfaceFromLeaseWithLayerIndex(*templatePayload.channelLayerLease, layer);
            m_rendererBase.setActiveSurfaceWithLoadStore(layerSurface,
                                                         LoadOp::Clear,
                                                         StoreOp::Store,
                                                         LoadOp::Clear,
                                                         StoreOp::Store);
            markActiveSurfaceSampled();
            appendBatchWithExternalSamples(std::move(perLayer), entryColors, {});
          }
          stagePayload = {};
          return;
        }

        case ImgRaycasterPayload::Stage::Unspecified:
          CHECK(false) << "Unspecified ImgRaycasterPayload stage";
          break;
      }

      // Defensive fallback: keep output surface bindings consistent for any newly-added stages.
      if (writesOutput) {
        ensureOutputSurface();
      } else {
        ensurePreserveOutputSurface();
      }
      appendBatchWithExternalSamples(std::move(stagePayload), {}, {});
    };

    // The filter overlays the bounding box on the same color and depth targets.
    // Let that node submit the final draw too, keeping earlier residency boundaries intact.
    [[maybe_unused]] auto group = writesOutput ? std::optional{script.scopedSubmissionGroup()} : std::nullopt;
    prevStage = prevStage ? script.raster(label, {prevStage}, recordStage) : script.raster(label, {}, recordStage);
  }

  return prevStage;
}

void Z3DImgRaycasterRenderer::enqueueRenderBatches(Z3DEye eye, RenderBackend backend, bool picking)
{
  if (backend != RenderBackend::Vulkan || picking) {
    return;
  }

  auto stages = buildVulkanStagePayloads(eye, /*interactiveProgressivePaging=*/true);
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

void Z3DImgRaycasterRenderer::ensureRaycastAccumulators(Z3DEye eye)
{
  CHECK_GT(m_outputSize.x, 0u);
  CHECK_GT(m_outputSize.y, 0u);

  if (m_rendererBase.activeBackend() == RenderBackend::Vulkan) {
    auto& pool = m_rendererBase.scratchPool();
    auto ensureLease = [&](Z3DScratchResourcePool::RenderTargetLease& lease) {
      const bool sizeMismatch = lease.descriptor.size != m_outputSize;
      if (!lease.hasVulkanImage() || sizeMismatch) {
        lease.release();
        lease =
          pool.acquireRaycastAccumulatorRenderTarget(m_outputSize, std::optional<RenderBackend>(RenderBackend::Vulkan));
      }
    };
    ensureLease(m_lastRaycastAccum[eye]);
    ensureLease(m_currentRaycastAccum[eye]);
    return;
  }

  auto ensureGlLease = [&](Z3DScratchResourcePool::RenderTargetLease& lease) {
    if (!lease || !lease.hasGLRenderTarget() || lease.renderTarget->size() != m_outputSize) {
      lease.release();
      m_rendererBase.acquirePersistentRaycastAccumulatorRenderTarget(lease, m_outputSize);
    }
  };

  ensureGlLease(m_lastRaycastAccum[eye]);
  ensureGlLease(m_currentRaycastAccum[eye]);
}

void Z3DImgRaycasterRenderer::finalizeProgressiveRound(Z3DEye eye, bool lastRound, size_t channelCount)
{
  std::swap(m_lastRaycastAccum[eye], m_currentRaycastAccum[eye]);

  if (m_rendererBase.activeBackend() != RenderBackend::Vulkan) {
    return;
  }

  m_vulkanProgressivePhase[eye] = VulkanProgressivePhase::BlockIdDiscovery;
  if (!renderingStarted(eye)) {
    // The preview seeded the layer array. No full-resolution round has run yet.
    CHECK_GT(channelCount, 0u);
    m_channelIdx[eye] = 0;
    m_round[eye] = 0;
  } else if (lastRound) {
    advanceChannel(eye, channelCount);
  } else {
    ++m_round[eye];
  }
}

void Z3DImgRaycasterRenderer::advanceChannel(Z3DEye eye, size_t channelCount)
{
  CHECK(renderingStarted(eye));
  CHECK_LT(static_cast<size_t>(m_channelIdx[eye]), channelCount);
  m_round[eye] = 0;
  if (static_cast<size_t>(++m_channelIdx[eye]) == channelCount) {
    m_channelIdx[eye] = -1;
    auto& stats = m_pagingFrameStats[eye];
    if (stats && stats->hasActivity()) {
      LOG(INFO) << stats->formatSummary(absl::GetFlag(FLAGS_atlas_log_3d_paging_round_stats));
    }
    if (m_img) {
      m_img->setReadStatsSink(nullptr);
    }
    stats.reset();
    m_pagingFrameStatsGeneration[eye] = 0;
  }
}

void Z3DImgRaycasterRenderer::releaseProgressiveTargets(Z3DEye eye, bool keepPreviewLayers)
{
  releaseEntryExit();
  // Interactive previews seed every volume's layers together. Blocking captures
  // finish one volume at a time and can share the layer array immediately.
  if (!keepPreviewLayers) {
    m_vulkanProgressiveLayerLease[eye].release();
  }
  // OpenGL can still read the accumulated MIP for a benchmark after rendering.
  if (m_lastRaycastAccum[eye].hasVulkanImage()) {
    m_lastRaycastAccum[eye].release();
  }
  if (m_currentRaycastAccum[eye].hasVulkanImage()) {
    m_currentRaycastAccum[eye].release();
  }
}

void Z3DImgRaycasterRenderer::releaseAllRaycastAccumulators()
{
  for (size_t idx = 0; idx < m_lastRaycastAccum.size(); ++idx) {
    m_lastRaycastAccum[idx].release();
    m_currentRaycastAccum[idx].release();
  }
}

void Z3DImgRaycasterRenderer::setChannelCount(size_t count)
{
  m_channelVisibilities.assign(count, false);
  m_transferFunctions.assign(count, nullptr);
}

void Z3DImgRaycasterRenderer::resetProgress(Z3DEye eye)
{
  m_channelIdx[eye] = -1;
  m_round[eye] = 0;
  m_vulkanProgressivePhase[eye] = VulkanProgressivePhase::BlockIdDiscovery;

  m_pagingFrameStats[eye].reset();
  m_pagingFrameStatsGeneration[eye] = 0;

  if (m_img) {
    m_img->setReadStatsSink(nullptr);
  }

  releaseProgressiveTargets(eye, /*keepPreviewLayers=*/false);
  if (m_progressiveLayerLease) {
    m_progressiveLayerLease.release();
  }
}

void Z3DImgRaycasterRenderer::releaseScratchResources()
{
  if (m_entryExitLease) {
    m_entryExitLease.release();
  }
  if (m_progressiveLayerLease) {
    m_progressiveLayerLease.release();
  }

  releaseAllRaycastAccumulators();
  for (Z3DEye eye : {MonoEye, LeftEye, RightEye}) {
    resetProgress(eye);
  }

  m_entryExitMeshValid = false;
  m_entryExitMeshFlipped = false;
}

void Z3DImgRaycasterRenderer::setChannelVisibility(size_t index, bool visible)
{
  CHECK_LT(index, m_channelVisibilities.size());
  if (m_channelVisibilities[index] == visible) {
    return;
  }
  m_channelVisibilities[index] = visible;
  compile();
}

void Z3DImgRaycasterRenderer::setChannelVisibilities(const std::vector<bool>& visibilities)
{
  CHECK_EQ(m_channelVisibilities.size(), visibilities.size());
  if (m_channelVisibilities == visibilities) {
    return;
  }
  m_channelVisibilities = visibilities;
  compile();
}

void Z3DImgRaycasterRenderer::setTransferFunction(size_t index, Z3DTransferFunction* transferFunction)
{
  CHECK_LT(index, m_transferFunctions.size());
  m_transferFunctions[index] = transferFunction;
}

void Z3DImgRaycasterRenderer::setTransferFunctions(const std::vector<Z3DTransferFunction*>& transferFunctions)
{
  CHECK_EQ(m_transferFunctions.size(), transferFunctions.size());
  m_transferFunctions = transferFunctions;
}

void Z3DImgRaycasterRenderer::addQuad(const ZMesh& quad)
{
  if (quad.empty() || (quad.numVertices() != 4 && quad.numVertices() != 6) ||
      (quad.numVertices() != quad.num2DTextureCoordinates() && quad.numVertices() != quad.num3DTextureCoordinates())) {
    CHECK(false) << "Input quad should be 2D slice with either 2D or 3D texture coordinates";
    return;
  }
  m_quads.push_back(quad);
  m_entryExitLease.release();
}

void Z3DImgRaycasterRenderer::bindVolumesAndTransferFuncs(Z3DShaderProgram& shader) const
{
  shader.setLogUniformLocationError(false);

  size_t idx = 0;
  for (size_t i = 0; i < m_img->numChannels(); ++i) {
    if (!m_channelVisibilities[i]) {
      continue;
    }
    CHECK(m_transferFunctions[i] != nullptr);

    // volumes
    auto* texture = m_img->channelTexture(i);
    CHECK(texture != nullptr) << "Missing OpenGL texture for channel " << i;
    shader.bindTexture(m_volumeUniformNames[idx], texture);
    shader.setUniform(m_volumeDimensionNames[idx], glm::vec3(m_img->channelDimensions(i)));

    // transfer functions (GL LUT cache)
    if (auto* tex = transferTextureGL(*m_transferFunctions[i])) {
      shader.bindTexture(m_transferFuncUniformNames[idx++], tex);
    }

    CHECK_GL_ERROR
  }

  shader.setLogUniformLocationError(true);
}

void Z3DImgRaycasterRenderer::bindVolumeAndTransferFunc(Z3DShaderProgram& shader, size_t idx) const
{
  shader.setLogUniformLocationError(false);

  auto* texture = m_img->channelTexture(idx);
  CHECK(texture != nullptr) << "Missing OpenGL texture for channel " << idx;
  shader.bindTexture(m_volumeUniformNames[0], texture);
  shader.setUniform(m_volumeDimensionNames[0], glm::vec3(m_img->channelDimensions(idx)));

  // transfer functions (GL LUT cache)
  CHECK(idx < m_transferFunctions.size());
  CHECK(m_transferFunctions[idx] != nullptr);
  if (auto* tex = transferTextureGL(*m_transferFunctions[idx])) {
    shader.bindTexture(m_transferFuncUniformNames[0], tex);
  }

  // m_transferFunctions[idx]->texture()->saveAsColorImage("~/Downloads/abcd_tf.tif");
  // if (auto* tex = m_img->channelTexture(idx)) {
  //   tex->saveAsColorImage("~/Downloads/abcd_v.tif");
  // }

  CHECK_GL_ERROR

  shader.setLogUniformLocationError(true);
}

void Z3DImgRaycasterRenderer::bindVolumeOnly(Z3DShaderProgram& shader, size_t idx) const
{
  shader.setLogUniformLocationError(false);

  auto* texture = m_img->channelTexture(idx);
  CHECK(texture != nullptr) << "Missing OpenGL texture for channel " << idx;
  shader.bindTexture(m_volumeUniformNames[0], texture);
  shader.setUniform(m_volumeDimensionNames[0], glm::vec3(m_img->channelDimensions(idx)));

  CHECK_GL_ERROR

  shader.setLogUniformLocationError(true);
}

void Z3DImgRaycasterRenderer::compile()
{
  if (m_rendererBase.activeBackend() != RenderBackend::OpenGL) {
    return;
  }
  DCHECK(m_scRaycasterShader != nullptr);
  DCHECK(m_sc2dImageShader != nullptr);
  DCHECK(m_scVolumeSliceWithTransferfunShader != nullptr);
  DCHECK(m_image3DSliceWithTransferfunBlockIDsShader != nullptr);
  DCHECK(m_image3DSliceWithTransferfunShader != nullptr);
  DCHECK(m_image3DRaycasterBlockIDsShader != nullptr);
  DCHECK(m_image3DRaycasterShader != nullptr);
  DCHECK(m_mergeChannelShader != nullptr);
  DCHECK(m_copyTextureShader != nullptr);
  if (benchmarkRawMIPExportEnabled()) {
    DCHECK(m_scBenchmarkRawMIPShader != nullptr);
    DCHECK(m_image3DBenchmarkRawMIPShader != nullptr);
  }
  if (benchmarkScreenSpaceAuditEnabled()) {
    DCHECK(m_scBenchmarkScreenSpaceAuditShader != nullptr);
    DCHECK(m_image3DBenchmarkScreenSpaceAuditShader != nullptr);
  }
  const auto key = pagedShaderKey();
  const std::string headerSource = prepareShaderHeader(key);
  const std::string rawMIPHeaderSource = headerSource + "#define RAW_MIP_OUTPUT\n";
  const std::string screenSpaceAuditHeaderSource = headerSource + "#define SCREEN_SPACE_AUDIT_OUTPUT\n";
  m_scRaycasterShader->setHeaderAndRebuild(headerSource);
  m_sc2dImageShader->setHeaderAndRebuild(headerSource);
  m_scVolumeSliceWithTransferfunShader->setHeaderAndRebuild(headerSource);
  m_image3DSliceWithTransferfunBlockIDsShader->setHeaderAndRebuild(headerSource);
  m_image3DSliceWithTransferfunShader->setHeader(headerSource);
  m_image3DRaycasterBlockIDsShader->setHeaderAndRebuild(headerSource);
  m_image3DRaycasterShader->setHeader(headerSource);
  m_mergeChannelShader->setHeaderAndRebuild(headerSource);
  m_copyTextureShader->setHeaderAndRebuild(headerSource);
  if (benchmarkRawMIPExportEnabled()) {
    CHECK(m_scBenchmarkRawMIPShader != nullptr);
    CHECK(m_image3DBenchmarkRawMIPShader != nullptr);
    m_scBenchmarkRawMIPShader->setHeaderAndRebuild(rawMIPHeaderSource);
    m_image3DBenchmarkRawMIPShader->setHeader(rawMIPHeaderSource);
  }
  if (benchmarkScreenSpaceAuditEnabled()) {
    CHECK(m_scBenchmarkScreenSpaceAuditShader != nullptr);
    CHECK(m_image3DBenchmarkScreenSpaceAuditShader != nullptr);
    m_scBenchmarkScreenSpaceAuditShader->setHeaderAndRebuild(screenSpaceAuditHeaderSource);
    m_image3DBenchmarkScreenSpaceAuditShader->setHeader(screenSpaceAuditHeaderSource);
  }
  m_pagedShaderKey = key;
}

void Z3DImgRaycasterRenderer::prepareEntryExit(const ZMesh& clipped, bool flipped, Z3DEye eye, const glm::uvec2& size)
{
  // VLOG(1) << "prepareEntryExit";
  if (m_rendererBase.activeBackend() == RenderBackend::Vulkan) {
    m_entryExitMesh = clipped;
    m_entryExitMeshValid = true;
    m_entryExitMeshFlipped = flipped;
    m_quads.clear();
    return;
  }

  // Release any previous entry/exit lease before acquiring a new one to
  // avoid growing the scratch pool unnecessarily.
  if (m_entryExitLease) {
    m_entryExitLease.release();
  }
  m_quads.clear();

  // Acquire entry/exit RT from scratch pool (2-layer RGBA32F array)
  m_rendererBase.acquirePersistentEntryExitRenderTarget(m_entryExitLease, size, 2);

  glEnable(GL_CULL_FACE);
  const GLenum drawBuffers[] = {GL_COLOR_ATTACHMENT0};

  // Back faces to slice 1
  m_entryExitLease.renderTarget->attachSlice(1);
  m_entryExitLease.renderTarget->bind();
  glDrawBuffers(1, drawBuffers);
  glClear(GL_COLOR_BUFFER_BIT);
  glCullFace(flipped ? GL_BACK : GL_FRONT);
  m_rendererBase.frameState().updateViewportData(size);
  m_textureAndEyeCoordinateRenderer.setTriangleList(&clipped);
  m_rendererBase.render(eye, m_textureAndEyeCoordinateRenderer);
  m_entryExitLease.renderTarget->release();

  // Front faces to slice 0
  m_entryExitLease.renderTarget->attachSlice(0);
  m_entryExitLease.renderTarget->bind();
  glDrawBuffers(1, drawBuffers);
  glClear(GL_COLOR_BUFFER_BIT);
  glCullFace(flipped ? GL_FRONT : GL_BACK);
  m_rendererBase.frameState().updateViewportData(size);
  m_textureAndEyeCoordinateRenderer.setTriangleList(&clipped);
  m_rendererBase.render(eye, m_textureAndEyeCoordinateRenderer);
  m_entryExitLease.renderTarget->release();

  // restore
  glCullFace(GL_BACK);
  glDisable(GL_CULL_FACE);
}

Z3DImgRaycasterRenderer::PagedShaderKey Z3DImgRaycasterRenderer::pagedShaderKey() const
{
  if (!m_img) {
    return {};
  }
  return {m_img->numLevels(), volume_refinement::needsRayProgressGuard(m_img->dimensions(), m_samplingRateValue)};
}

std::string Z3DImgRaycasterRenderer::prepareShaderHeader(const PagedShaderKey& key)
{
  std::string header;
  header.reserve(512);

  size_t numVisibleChannels = 0;
  if (m_img) {
    for (size_t i = 0; i < m_img->numChannels(); ++i) {
      if (m_channelVisibilities[i]) {
        ++numVisibleChannels;
      }
    }
  }

  fmt::format_to(std::back_inserter(header), "#define LEVEL_COUNT {}\n", key.levelCount);
  if (key.guardRayProgress) {
    header += "#define ATLAS_GUARD_RAY_PROGRESS\n";
  }
  VLOG(1) << "GL paged traversal: levels=" << key.levelCount << " guard_ray_progress=" << key.guardRayProgress;

  if (numVisibleChannels > 0) {
    fmt::format_to(std::back_inserter(header), "#define NUM_VOLUMES {}\n", numVisibleChannels);
  } else {
    header.append("#define NUM_VOLUMES 0\n#define DISABLE_TEXTURE_COORD_OUTPUT\n");
  }

  const bool useMIPMerge = m_compositingModeValue == ImgCompositingMode::MaximumIntensityProjection ||
                           m_compositingModeValue == ImgCompositingMode::LocalMIP ||
                           m_compositingModeValue == ImgCompositingMode::MIPOpaque ||
                           m_compositingModeValue == ImgCompositingMode::LocalMIPOpaque;

  switch (m_compositingModeValue) {
    case ImgCompositingMode::DirectVolumeRendering:
      header.append("#define COMPOSITING(result, color, currentRayLength, rayDepth) "
                    "compositeDVR(result, color, currentRayLength, rayDepth);\n");
      break;
    case ImgCompositingMode::IsoSurface:
      header.append("#define ISO\n"
                    "#define COMPOSITING(result, color, currentRayLength, rayDepth) "
                    "compositeISO(result, color, currentRayLength, rayDepth, iso_value);\n");
      break;
    case ImgCompositingMode::MaximumIntensityProjection:
      header.append("#define MIP\n");
      break;
    case ImgCompositingMode::LocalMIP:
      header.append("#define MIP\n#define LOCAL_MIP\n");
      break;
    case ImgCompositingMode::XRay:
      header.append("#define COMPOSITING(result, color, currentRayLength, rayDepth) "
                    "compositeXRay(result, color, currentRayLength, rayDepth);\n");
      break;
    case ImgCompositingMode::MIPOpaque:
      header.append("#define MIP\n#define RESULT_OPAQUE\n");
      break;
    case ImgCompositingMode::LocalMIPOpaque:
      header.append("#define MIP\n#define LOCAL_MIP\n#define RESULT_OPAQUE\n");
      break;
  }

  if (!m_quads.empty() || useMIPMerge) {
    header.append("#define MAX_PROJ_MERGE\n");
  }

  if (absl::GetFlag(FLAGS_atlas_volume_rendering_sample_lod_transitions)) {
    header.append("#define ATLAS_SAMPLE_LOD_TRANSITIONS 1\n");
  }

  if (absl::GetFlag(FLAGS_atlas_volume_rendering_analytic_ray_setup)) {
    header.append("#define ATLAS_ANALYTIC_RAY_SETUP\n");
    fmt::format_to(std::back_inserter(header),
                   "#define ATLAS_ANALYTIC_MAX_CLIP_PLANES {}\n",
                   kZ3DAnalyticRaySetupMaxClipPlanes);
  }

  return m_rendererBase.generateHeader() + header;
}

void Z3DImgRaycasterRenderer::bindAnalyticRaySetupGL(Z3DShaderProgram& shader) const
{
  const bool prevLogSetting = shader.logUniformLocationError();
  shader.setLogUniformLocationError(false);
  if (!absl::GetFlag(FLAGS_atlas_volume_rendering_analytic_ray_setup)) {
    shader.setLogUniformLocationError(prevLogSetting);
    return;
  }
  CHECK(m_analyticRaySetup.enabled) << "Analytic GL raycaster shader was built without an analytic ray setup";

  shader.setUniform("atlas_pixel_to_near", m_analyticRaySetup.pixelToNear);
  shader.setUniform("atlas_pixel_to_far", m_analyticRaySetup.pixelToFar);
  shader.setUniform("atlas_box_min_tex", m_analyticRaySetup.boxMinTex);
  shader.setUniform("atlas_box_max_tex", m_analyticRaySetup.boxMaxTex);
  shader.setUniform("atlas_pixel_scale_offset", m_analyticRaySetup.pixelScaleOffset);
  shader.setUniform("atlas_clip_plane_count", static_cast<GLint>(m_analyticRaySetup.clipPlaneCount));
  if (m_analyticRaySetup.clipPlaneCount > 0) {
    // Z3DShaderProgram caches array uniforms under their base name.
    shader.setUniformArray("atlas_clip_planes",
                           m_analyticRaySetup.clipPlanes.data(),
                           static_cast<int>(m_analyticRaySetup.clipPlaneCount));
  }
  shader.setLogUniformLocationError(prevLogSetting);
}

double Z3DImgRaycasterRenderer::renderProgressively(Z3DEye eye)
{
  double progress = 1;

  // // Manage blending for raycaster output
  // glEnable(GL_BLEND);
  // glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
  // auto blendGuard = folly::makeGuard([]() {
  //   glBlendFunc(GL_ONE, GL_ZERO);
  //   glDisable(GL_BLEND);
  // });
  // Ensure depth testing during raycaster rendering
  glEnable(GL_DEPTH_TEST);
  auto depthGuard = folly::makeGuard([]() {
    glDisable(GL_DEPTH_TEST);
  });

  if (!hasVisibleRendering()) {
    VLOG(1) << "no visible rendering";
    return progress;
  }

  if (m_quads.empty()) {
    if (!hasAnalyticRaySetup() && !m_entryExitLease) {
      VLOG(1) << "no entry exit texture";
      return progress;
    }
  } else {
    for (auto& quad : m_quads) {
      if (m_img->is2DData() && quad.numVertices() != quad.num2DTextureCoordinates()) {
        VLOG(1) << "2d quad not correct";
        return progress;
      }
      if (m_img->is3DData() && quad.numVertices() != quad.num3DTextureCoordinates()) {
        VLOG(1) << "3d quad not correct";
        return progress;
      }
    }
  }

  std::vector<size_t> visibleIdxs;
  for (size_t i = 0; i < m_img->numChannels(); ++i) {
    if (m_channelVisibilities[i]) {
      // VLOG(1) << "show channel " << i;
      visibleIdxs.push_back(i);
    }
  }

  try {
    if (!m_quads.empty()) { // 2d image or slice from 3d volume
      if (m_img->is2DData()) { // image is 2D
        render2DImage(eye, visibleIdxs);
      } else { // image is 3D, but a 2D slice will be shown
        if (!m_fastRendering && m_img->isVolumeDownsampled()) {
          progress = render2DSliceOf3DImage(eye, visibleIdxs, true);
        } else {
          render2DSliceOf3DImageFast(eye, visibleIdxs);
        }
      }
    } else { // 3d volume raycasting
      ZBenchTimer bta("all");
      if (!m_fastRendering && m_img->isVolumeDownsampled()) {
        progress = render3DImage(eye, visibleIdxs, true);
      } else {
        render3DImageFast(eye, visibleIdxs);
      }
      STOP_AND_VLOG(bta)
    }
    return progress;
  }
  catch (const ZCancellationException&) {
    // VLOG(1) << "cancel renderProgressively";
    resetProgress(eye);
    throw;
  }
  catch (const folly::OperationCancelled&) {
    resetProgress(eye);
    throw;
  }
}

void Z3DImgRaycasterRenderer::render(Z3DEye eye)
{
  // m_lastRenderingIsFastRendering = false;

  if (!hasVisibleRendering()) {
    return;
  }

  // // Manage blending for raycaster output
  // glEnable(GL_BLEND);
  // glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
  // auto blendGuard = folly::makeGuard([]() {
  //   glBlendFunc(GL_ONE, GL_ZERO);
  //   glDisable(GL_BLEND);
  // });
  // Ensure depth testing during raycaster rendering
  glEnable(GL_DEPTH_TEST);
  auto depthGuard = folly::makeGuard([]() {
    glDisable(GL_DEPTH_TEST);
  });

  if (m_quads.empty()) {
    if (!hasAnalyticRaySetup() && !m_entryExitLease) {
      return;
    }
  } else {
    for (auto& quad : m_quads) {
      if (m_img->is2DData() && quad.numVertices() != quad.num2DTextureCoordinates()) {
        return;
      }
      if (m_img->is3DData() && quad.numVertices() != quad.num3DTextureCoordinates()) {
        return;
      }
    }
  }

  std::vector<size_t> visibleIdxs;
  for (size_t i = 0; i < m_img->numChannels(); ++i) {
    if (m_channelVisibilities[i]) {
      visibleIdxs.push_back(i);
    }
  }

  if (!m_quads.empty()) { // 2d image or slice from 3d volume
    if (m_img->is2DData()) { // image is 2D
      render2DImage(eye, visibleIdxs);
    } else { // image is 3D, but a 2D slice will be shown
      if (!m_fastRendering && m_img->isVolumeDownsampled()) {
        render2DSliceOf3DImage(eye, visibleIdxs);
      } else {
        // m_lastRenderingIsFastRendering = true;

        render2DSliceOf3DImageFast(eye, visibleIdxs);
      }
    }
  } else { // 3d volume raycasting
    ZBenchTimer bta("all");
    if (!m_fastRendering && m_img->isVolumeDownsampled()) {
      render3DImage(eye, visibleIdxs);
    } else {
      // m_lastRenderingIsFastRendering = true;

      render3DImageFast(eye, visibleIdxs);
    }
    STOP_AND_VLOG(bta)
  }
}

void Z3DImgRaycasterRenderer::renderPicking(Z3DEye) {}

bool Z3DImgRaycasterRenderer::hasVisibleRendering() const
{
  if (m_img) {
    for (size_t i = 0; i < m_img->numChannels(); ++i) {
      if (m_channelVisibilities[i]) {
        return true;
      }
    }
  }
  return false;
}

double Z3DImgRaycasterRenderer::progressiveProgress(Z3DEye eye) const
{
  if (!renderingStarted(eye)) {
    return 1.0;
  }
  const size_t visible = std::ranges::count(m_channelVisibilities, true);
  return volume_refinement::progress(m_channelIdx[eye],
                                     visible,
                                     m_round[eye],
                                     m_quads.empty() ? volumeRoundLimit() : 1u);
}

void Z3DImgRaycasterRenderer::render2DImage(Z3DEye eye, const std::vector<size_t>& visibleIdxs)
{
  auto& scratchPool = m_rendererBase.scratchPool();

  m_sc2dImageShader->bind();
  m_rendererBase.setGlobalShaderParameters(*m_sc2dImageShader, eye);

  Z3DScratchResourcePool::RenderTargetLease layerLease;
  if (visibleIdxs.size() == 1) {
    bindVolumeAndTransferFunc(*m_sc2dImageShader, visibleIdxs[0]);

    for (auto& quad : m_quads) {
      renderTriangleList(*m_VAO, *m_sc2dImageShader, quad);
    }

  } else {
    layerLease = scratchPool.acquireLayerArrayRenderTarget(m_outputSize, static_cast<uint32_t>(visibleIdxs.size()));
    // VLOG(1) << "lease acquired";
    for (size_t j = 0; j < visibleIdxs.size(); ++j) {
      layerLease.renderTarget->attachSlice(j);
      layerLease.renderTarget->bind();
      layerLease.renderTarget->clear();
      bindVolumeAndTransferFunc(*m_sc2dImageShader, visibleIdxs[j]);

      for (auto& quad : m_quads) {
        renderTriangleList(*m_VAO, *m_sc2dImageShader, quad);
      }

      layerLease.renderTarget->release();
    }
  }

  m_sc2dImageShader->release();

  if (visibleIdxs.size() > 1) {
    // layerLease already holds the rendered slices
    m_mergeChannelShader->bind();
    m_mergeChannelShader->bindTexture("color_texture", layerLease.renderTarget->attachment(GL_COLOR_ATTACHMENT0));
    m_mergeChannelShader->bindTexture("depth_texture", layerLease.renderTarget->attachment(GL_DEPTH_ATTACHMENT));
    renderScreenQuad(*m_VAO, *m_mergeChannelShader);
    m_mergeChannelShader->release();
  }

  CHECK_GL_ERROR
}

double
Z3DImgRaycasterRenderer::render2DSliceOf3DImage(Z3DEye eye, const std::vector<size_t>& visibleIdxs, bool progressive)
{
  if (m_pagedShaderKey.levelCount != m_img->numLevels()) {
    compile();
  }
  if (progressive && m_channelIdx[eye] < 0) {
    render2DSliceOf3DImageFast(eye, visibleIdxs);
    m_channelIdx[eye] = 0;
    return 0.5;
  }

  const auto& sceneState = m_rendererBase.sceneState();
  const auto& viewState = m_rendererBase.viewState();
  const auto& eyeState = viewState.eyes[eye];
  const auto& monoEyeState = viewState.eyes[MonoEye];
  auto cancellationToken = Z3DRenderGlobalState::instance().currentCancellationToken();
  const float devicePixelRatio = sceneState.devicePixelRatio;
  auto& scratchPool = m_rendererBase.scratchPool();

  float n = viewState.nearClip;
  glm::vec2 pixelEyeSpaceSize = monoEyeState.frustumNearPlaneSize / glm::vec2(m_outputSize);
  float ze_to_screen_pixel_voxel_size =
    volumePixelScale(pixelEyeSpaceSize, n, devicePixelRatio, viewState.eyes[MonoEye].isPerspective);

  Z3DScratchResourcePool::RenderTargetLease layerLease;
  if (visibleIdxs.size() > 1) {
    layerLease = scratchPool.acquireLayerArrayRenderTarget(m_outputSize, static_cast<uint32_t>(visibleIdxs.size()));
    // VLOG(1) << "lease acquired";
  }
  size_t idx = 0;
  for (auto c : visibleIdxs) {
    LOG(INFO) << "";
    ZBenchTimer bt(fmt::format("render 2d slice of 3d image ch{}", c));

    maybeCancel(cancellationToken);

    // Acquire single-attachment Block ID RT for slice-of-3D pass
    auto blockLease = scratchPool.acquireBlockIdRenderTarget(m_outputSize, 1, progressive ? -1.0 : 1.0);
    if (blockLease.renderTarget->attachment(GL_COLOR_ATTACHMENT0)->numPixels() * 4 != m_blockIDs.size()) {
      m_blockIDs.resize(blockLease.renderTarget->attachment(GL_COLOR_ATTACHMENT0)->numPixels() * 4);
      // VLOG(1) << m_blockIDs.size();
    }

    Z3DBlockIdCollector blockIdCollector(m_img->maxPagedBlockID());
    { // scope for block id shader
      m_image3DSliceWithTransferfunBlockIDsShader->bind();
      auto guard = folly::makeGuard([=, this]() {
        m_image3DSliceWithTransferfunBlockIDsShader->release();
      });

      m_image3DSliceWithTransferfunBlockIDsShader->setUniform("ze_to_screen_pixel_voxel_size",
                                                              ze_to_screen_pixel_voxel_size);
      m_image3DSliceWithTransferfunBlockIDsShader->setProjectionViewMatrixUniform(eyeState.projectionViewMatrix);
      m_image3DSliceWithTransferfunBlockIDsShader->setViewMatrixUniform(eyeState.viewMatrix);

      // render block ids
      const GLenum drawBuffers[] = {GL_COLOR_ATTACHMENT0};

      m_img->setBlockIDGeometryUniforms(*m_image3DSliceWithTransferfunBlockIDsShader);

      for (auto& quad : m_quads) {
        blockLease.renderTarget->bind();
        glDrawBuffers(1, drawBuffers);
        glClear(GL_COLOR_BUFFER_BIT);

        renderTriangleList(*m_VAO, *m_image3DSliceWithTransferfunBlockIDsShader, quad);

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
      blockIdCollector.benchmarkCollectors(fmt::format("GL 2D slice-of-3D channel {}", c),
                                           Z3DBlockIdSortOrder::Ascending);
    }
    bt.recordEvent("render and collect blockids");

    maybeCancel(cancellationToken);

    m_img->fillSlicePages(missingBlockIDs, c, cancellationToken, bt);

    // render channels one by one
    auto& shader = m_img->bindFullResRenderShader(*m_image3DSliceWithTransferfunShader, c);
    shader.setUniform("ze_to_screen_pixel_voxel_size", ze_to_screen_pixel_voxel_size);
    shader.setProjectionViewMatrixUniform(eyeState.projectionViewMatrix);
    shader.setViewMatrixUniform(eyeState.viewMatrix);

    const bool layered = visibleIdxs.size() > 1;
    if (layered) {
      layerLease.renderTarget->attachSlice(idx++);
      layerLease.renderTarget->bind();
      layerLease.renderTarget->clear();
    }
    m_img->bindFullResRenderTextures(shader, c);
    CHECK(c < m_transferFunctions.size());
    CHECK(m_transferFunctions[c] != nullptr);
    if (auto* tex = transferTextureGL(*m_transferFunctions[c])) {
      shader.bindTexture("transfer_function", tex);
    }
    for (auto& quad : m_quads) {
      renderTriangleList(*m_VAO, shader, quad);
    }
    if (layered) {
      layerLease.renderTarget->release();
    }
    shader.release();
    // glFinish();
    bt.recordEvent("render image3d slice");
    STOP_AND_VLOG(bt)
  }

  if (visibleIdxs.size() > 1) {
    m_mergeChannelShader->bind();
    m_mergeChannelShader->bindTexture("color_texture", layerLease.renderTarget->attachment(GL_COLOR_ATTACHMENT0));
    m_mergeChannelShader->bindTexture("depth_texture", layerLease.renderTarget->attachment(GL_DEPTH_ATTACHMENT));
    renderScreenQuad(*m_VAO, *m_mergeChannelShader);
    m_mergeChannelShader->release();
  }

  CHECK_GL_ERROR

  m_channelIdx[eye] = -1;
  return 1;
}

void Z3DImgRaycasterRenderer::render2DSliceOf3DImageFast(Z3DEye eye, const std::vector<size_t>& visibleIdxs)
{
  m_scVolumeSliceWithTransferfunShader->bind();
  m_rendererBase.setGlobalShaderParameters(*m_scVolumeSliceWithTransferfunShader, eye);

  Z3DScratchResourcePool::RenderTargetLease layerLease;
  if (visibleIdxs.size() == 1) {
    bindVolumeAndTransferFunc(*m_scVolumeSliceWithTransferfunShader, visibleIdxs[0]);

    for (auto& quad : m_quads) {
      renderTriangleList(*m_VAO, *m_scVolumeSliceWithTransferfunShader, quad);
    }
  } else {
    layerLease = m_rendererBase.scratchPool().acquireLayerArrayRenderTarget(m_outputSize,
                                                                            static_cast<uint32_t>(visibleIdxs.size()));
    // VLOG(1) << "lease acquired";
    for (size_t j = 0; j < visibleIdxs.size(); ++j) {
      layerLease.renderTarget->attachSlice(j);
      layerLease.renderTarget->bind();
      layerLease.renderTarget->clear();

      bindVolumeAndTransferFunc(*m_scVolumeSliceWithTransferfunShader, visibleIdxs[j]);

      for (auto& quad : m_quads) {
        renderTriangleList(*m_VAO, *m_scVolumeSliceWithTransferfunShader, quad);
      }

      layerLease.renderTarget->release();
    }
  }

  m_scVolumeSliceWithTransferfunShader->release();

  if (visibleIdxs.size() > 1) {
    m_mergeChannelShader->bind();
    m_mergeChannelShader->bindTexture("color_texture", layerLease.renderTarget->attachment(GL_COLOR_ATTACHMENT0));
    m_mergeChannelShader->bindTexture("depth_texture", layerLease.renderTarget->attachment(GL_DEPTH_ATTACHMENT));
    renderScreenQuad(*m_VAO, *m_mergeChannelShader);
    m_mergeChannelShader->release();
  }

  CHECK_GL_ERROR
}

double Z3DImgRaycasterRenderer::render3DImage(Z3DEye eye, const std::vector<size_t>& visibleIdxs, bool progressive)
{
  // VLOG(1) << "render3DImage";
  const auto& sceneState = m_rendererBase.sceneState();
  const auto& viewState = m_rendererBase.viewState();
  const uint32_t maxRounds = volumeRoundLimit();
  const bool logPagingFrameStats = absl::GetFlag(FLAGS_atlas_log_3d_paging_frame_stats);
  const bool logPagingRoundStats = logPagingFrameStats && absl::GetFlag(FLAGS_atlas_log_3d_paging_round_stats);
#if defined(__linux__)
  const bool debugTextureOutput = absl::GetFlag(FLAGS_atlas_debug_texture_output);
#endif

  std::shared_ptr<Z3DImgPagingFrameStats> localStats;

  Z3DScratchResourcePool::RenderTargetLease layerLease;
  if (progressive && m_channelIdx[eye] < 0) {
    // Start of a new progressive (paged full-res) cycle:
    // - Show a fast preview immediately (downsampled volume).
    // - Seed the persistent per-channel layer array with that preview so the first progressive
    //   merge does not start from black (matches Vulkan UX: preview -> refine).
    if (m_progressiveLayerLease) {
      // Ensure previous lease is returned to the pool before re-acquiring
      m_progressiveLayerLease.release();
    }
    // Initialize progressive accumulation state
    m_channelIdx[eye] = 0;
    ++m_progressiveGeneration[eye];

    if (logPagingFrameStats && m_img) {
      Z3DImgPagingFrameStats::CreateInfo info;
      info.label = m_img->imgPack().name().toStdString();
      info.numChannels = m_img->numChannels();
      info.maxRounds = maxRounds;
      info.streamKey = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(this));
      info.progressiveGeneration = m_progressiveGeneration[eye];
      m_pagingFrameStats[eye] = std::make_shared<Z3DImgPagingFrameStats>(std::move(info));
      m_pagingFrameStatsGeneration[eye] = m_progressiveGeneration[eye];
      m_img->setReadStatsSink(m_pagingFrameStats[eye].get());
    }

    m_rendererBase.acquirePersistentLayerArrayRenderTarget(m_progressiveLayerLease,
                                                           m_outputSize,
                                                           static_cast<uint32_t>(visibleIdxs.size()));

    if (m_rendererBase.activeBackend() == RenderBackend::OpenGL) {
      CHECK(m_progressiveLayerLease.hasGLRenderTarget())
        << "Progressive layer lease missing GL render target during fast preview seeding.";
      CHECK(m_scRaycasterShader != nullptr);
      CHECK(m_mergeChannelShader != nullptr);

      // Render fast preview into the persistent layer array (one slice per visible channel).
      m_scRaycasterShader->bind();

      float n = viewState.nearClip;
      float f = viewState.farClip;
      const auto [a, b] = volumeDepthCoefficients(n, f, viewState.eyes[MonoEye].isPerspective);
      m_scRaycasterShader->setUniform("ze_to_zw_b", b);
      m_scRaycasterShader->setUniform("ze_to_zw_a", a);
      bindAnalyticRaySetupGL(*m_scRaycasterShader);
      if (!hasAnalyticRaySetup()) {
        CHECK(m_entryExitLease);
        CHECK(m_entryExitLease.renderTarget != nullptr);
        m_scRaycasterShader->bindTexture("ray_entry_exit_tex_coord",
                                         m_entryExitLease.renderTarget->attachment(GL_COLOR_ATTACHMENT0));
      }

      if (m_compositingModeValue == ImgCompositingMode::IsoSurface) {
        m_scRaycasterShader->setUniform("iso_value", m_isoValue);
      }

      if (m_compositingModeValue == ImgCompositingMode::LocalMIP ||
          m_compositingModeValue == ImgCompositingMode::LocalMIPOpaque) {
        m_scRaycasterShader->setUniform("local_MIP_threshold", m_localMIPThreshold);
      }

      m_scRaycasterShader->setUniform("sampling_rate", m_samplingRateValue);

      for (size_t slice = 0; slice < visibleIdxs.size(); ++slice) {
        m_progressiveLayerLease.renderTarget->attachSlice(slice);
        m_progressiveLayerLease.renderTarget->bind();
        m_progressiveLayerLease.renderTarget->clear();

        bindVolumeAndTransferFunc(*m_scRaycasterShader, visibleIdxs[slice]);
        renderScreenQuad(*m_VAO, *m_scRaycasterShader);

        m_progressiveLayerLease.renderTarget->release();
      }

      m_scRaycasterShader->release();

      // Merge the seeded preview layers to the final framebuffer.
      m_mergeChannelShader->bind();
      m_mergeChannelShader->bindTexture("color_texture",
                                        m_progressiveLayerLease.renderTarget->attachment(GL_COLOR_ATTACHMENT0));
      m_mergeChannelShader->bindTexture("depth_texture",
                                        m_progressiveLayerLease.renderTarget->attachment(GL_DEPTH_ATTACHMENT));
      renderScreenQuad(*m_VAO, *m_mergeChannelShader);
      m_mergeChannelShader->release();

      CHECK_GL_ERROR
    }
    return 0.5;
  }

  double progress = 1;

  auto cancellationToken = Z3DRenderGlobalState::instance().currentCancellationToken();

  float n = viewState.nearClip;
  float f = viewState.farClip;
  glm::vec2 pixelEyeSpaceSize = rayPixelSize(m_analyticRaySetup, viewState, m_outputSize);
  const auto [ze_to_zw_a, ze_to_zw_b] = volumeDepthCoefficients(n, f, viewState.eyes[MonoEye].isPerspective);
  float ze_to_screen_pixel_voxel_size =
    volumePixelScale(pixelEyeSpaceSize, n, sceneState.devicePixelRatio, viewState.eyes[MonoEye].isPerspective);
  VLOG(1) << n << " " << f << " " << ze_to_screen_pixel_voxel_size << " " << pixelEyeSpaceSize << " " << ze_to_zw_a
          << " " << ze_to_zw_b;

  maybeCancel(cancellationToken);

#if defined(__linux__)
  static int dummyidx = -1;
  if (debugTextureOutput) {
    ++dummyidx;
  }
#endif

  if (progressive) {
    ensureRaycastAccumulators(eye);
    CHECK(m_channelIdx[eye] >= 0 && m_channelIdx[eye] < static_cast<int>(visibleIdxs.size()))
      << m_channelIdx[eye] << " " << visibleIdxs.size();

    if (logPagingFrameStats && m_img) {
      const uint32_t gen = m_progressiveGeneration[eye];
      auto& statsPtr = m_pagingFrameStats[eye];
      auto& statsGen = m_pagingFrameStatsGeneration[eye];
      if (!statsPtr || statsGen != gen) {
        Z3DImgPagingFrameStats::CreateInfo info;
        info.label = m_img->imgPack().name().toStdString();
        info.numChannels = m_img->numChannels();
        info.maxRounds = maxRounds;
        info.streamKey = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(this));
        info.progressiveGeneration = gen;
        statsPtr = std::make_shared<Z3DImgPagingFrameStats>(std::move(info));
        statsGen = gen;
      }
      m_img->setReadStatsSink(statsPtr.get());
    } else if (m_img) {
      m_img->setReadStatsSink(nullptr);
    }

    const bool lastRound = render3DImageForOneRound(eye,
                                                    visibleIdxs[m_channelIdx[eye]],
                                                    m_round[eye],
                                                    /*progressive=*/true,
                                                    ze_to_zw_a,
                                                    ze_to_zw_b,
                                                    ze_to_screen_pixel_voxel_size,
                                                    visibleIdxs.size(),
                                                    *m_image3DRaycasterShader,
                                                    RaycastExportMode::Display);
    maybeCancel(cancellationToken);

    auto* lastTarget = m_lastRaycastAccum[eye].renderTarget;
    CHECK(lastTarget);
    CHECK(lastTarget->size() == m_outputSize) << lastTarget->size();

    m_progressiveLayerLease.renderTarget->attachSlice(m_channelIdx[eye]);
    m_progressiveLayerLease.renderTarget->bind();
    // Preserve the seeded preview (or previously refined pixels) for fragments
    // that the copy shader discards, so progressive full-res updates overlay the
    // stable fast preview instead of exposing cleared holes.
    glDepthFunc(GL_ALWAYS);
    auto depthFuncGuard = folly::makeGuard([]() {
      glDepthFunc(GL_LESS);
    });

    m_copyTextureShader->bind();
    m_copyTextureShader->bindTexture("color_texture", lastTarget->attachment(GL_COLOR_ATTACHMENT0));
    m_copyTextureShader->bindTexture("depth_texture", lastTarget->attachment(GL_COLOR_ATTACHMENT1));
    renderScreenQuad(*m_VAO, *m_copyTextureShader);
    m_copyTextureShader->release();

    m_progressiveLayerLease.renderTarget->release();

    if (lastRound) {
      advanceChannel(eye, visibleIdxs.size());
    } else {
      ++m_round[eye];
    }
    progress = progressiveProgress(eye);
  } else {
    auto clearLocalStatsSinkGuard = folly::makeGuard([this]() {
      if (m_img) {
        m_img->setReadStatsSink(nullptr);
      }
    });

    if (logPagingFrameStats && m_img) {
      Z3DImgPagingFrameStats::CreateInfo info;
      info.label = m_img->imgPack().name().toStdString();
      info.numChannels = m_img->numChannels();
      info.maxRounds = maxRounds;
      info.streamKey = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(this));
      info.progressiveGeneration = 0;
      localStats = std::make_shared<Z3DImgPagingFrameStats>(std::move(info));
      m_img->setReadStatsSink(localStats.get());
    } else if (m_img) {
      m_img->setReadStatsSink(nullptr);
    }

    ensureRaycastAccumulators(eye);
    layerLease = m_rendererBase.scratchPool().acquireLayerArrayRenderTarget(m_outputSize,
                                                                            static_cast<uint32_t>(visibleIdxs.size()));
    // VLOG(1) << "lease acquired";
    for (size_t channelIdx = 0; channelIdx < visibleIdxs.size(); ++channelIdx) {
      auto c = visibleIdxs[channelIdx];
      for (uint32_t round = 0; round < maxRounds; ++round) {
        const bool lastRound = render3DImageForOneRound(eye,
                                                        c,
                                                        round,
                                                        /*progressive=*/false,
                                                        ze_to_zw_a,
                                                        ze_to_zw_b,
                                                        ze_to_screen_pixel_voxel_size,
                                                        visibleIdxs.size(),
                                                        *m_image3DRaycasterShader,
                                                        RaycastExportMode::Display);
#if defined(__linux__)
        if (debugTextureOutput) {
          auto* debugTarget = m_lastRaycastAccum[eye].renderTarget;
          if (debugTarget) {
            auto filen =
              QString::fromStdString(fmt::format("/data/testoutput/tex_{}_ch{}_round{}_att0.tif", dummyidx, c, round));
            debugTarget->attachment(GL_COLOR_ATTACHMENT0)->saveAsRGBAFloatImage(filen);
            filen =
              QString::fromStdString(fmt::format("/data/testoutput/tex_{}_ch{}_round{}_att1.tif", dummyidx, c, round));
            try {
              debugTarget->attachment(GL_COLOR_ATTACHMENT1)->saveAsRGBFloatImage(filen);
            }
            catch (const ZException& e) {
              LOG(WARNING) << "Failed to save debug ray depth: " << e.what();
            }
            if (round == 0 && !hasAnalyticRaySetup() && m_entryExitLease && m_entryExitLease.renderTarget != nullptr) {
              filen = QString::fromStdString(fmt::format("/data/testoutput/tex_{}_ch{}_entry.tif", dummyidx, c));
              m_entryExitLease.renderTarget->attachment(GL_COLOR_ATTACHMENT0)->saveAsRGBAFloatImage(filen);
            }
          }
        }
#endif
        if (lastRound) {
          break;
        }
      }

      maybeCancel(cancellationToken);

      auto* lastTarget = m_lastRaycastAccum[eye].renderTarget;
      CHECK(lastTarget);
      CHECK(lastTarget->size() == m_outputSize) << lastTarget->size();

      const bool layered = visibleIdxs.size() > 1;
      if (layered) {
        layerLease.renderTarget->attachSlice(channelIdx);
        layerLease.renderTarget->bind();
        layerLease.renderTarget->clear();
      }
      auto layerGuard = folly::makeGuard([&]() {
        if (layered) {
          layerLease.renderTarget->release();
        }
      });

      m_copyTextureShader->bind();
      m_copyTextureShader->bindTexture("color_texture", lastTarget->attachment(GL_COLOR_ATTACHMENT0));
      m_copyTextureShader->bindTexture("depth_texture", lastTarget->attachment(GL_COLOR_ATTACHMENT1));
      renderScreenQuad(*m_VAO, *m_copyTextureShader);
      m_copyTextureShader->release();
    }
  }

  maybeCancel(cancellationToken);

  if (progressive || visibleIdxs.size() > 1) {
    const Z3DTexture* mergeColor = nullptr;
    const Z3DTexture* mergeDepth = nullptr;
    if (progressive) {
      mergeColor = m_progressiveLayerLease.renderTarget->attachment(GL_COLOR_ATTACHMENT0);
      mergeDepth = m_progressiveLayerLease.renderTarget->attachment(GL_DEPTH_ATTACHMENT);
    } else {
      mergeColor = layerLease.renderTarget->attachment(GL_COLOR_ATTACHMENT0);
      mergeDepth = layerLease.renderTarget->attachment(GL_DEPTH_ATTACHMENT);
    }
    m_mergeChannelShader->bind();
    m_mergeChannelShader->bindTexture("color_texture", mergeColor);
    m_mergeChannelShader->bindTexture("depth_texture", mergeDepth);
    renderScreenQuad(*m_VAO, *m_mergeChannelShader);
    m_mergeChannelShader->release();
  }

  // Now that we've displayed the merged result, release the progressive lease
  // at the very end of the frame when progressive is complete.
  if (progressive && !renderingStarted(eye) && m_progressiveLayerLease) {
    m_progressiveLayerLease.release();
  }

  CHECK_GL_ERROR

  if (!progressive || !renderingStarted(eye)) {
    LOG(INFO) << "image cache size: " << ZImgCache::instance().size();
    LOG(INFO) << "image block cache size: " << ZImgRegionCache::instance().size();
    if (localStats && localStats->hasActivity()) {
      LOG(INFO) << localStats->formatSummary(logPagingRoundStats);
    }
  }
  return progress;
}

bool Z3DImgRaycasterRenderer::render3DImageForOneRound(Z3DEye eye,
                                                       size_t c,
                                                       uint32_t round,
                                                       bool progressive,
                                                       float ze_to_zw_a,
                                                       float ze_to_zw_b,
                                                       float ze_to_screen_pixel_voxel_size,
                                                       size_t totalChannels,
                                                       Z3DPagedShader& raycasterVariants,
                                                       RaycastExportMode exportMode)
{
  // Raw MIP and screen-space audit also enter here. Refresh before block discovery.
  if (m_pagedShaderKey != pagedShaderKey()) {
    compile();
  }
  auto cancellationToken = Z3DRenderGlobalState::instance().currentCancellationToken();
  auto& scratchPool = m_rendererBase.scratchPool();
  const bool firstProgressiveRound = progressive && round == 0 && c == 0;
  auto maybeCancelFirstProgressiveRound = [&]() {
    // Once the fast preview is already on screen, the first full-res round is
    // the most important place to abort stale work before expensive readback
    // and paging stages begin.
    if (firstProgressiveRound && cancellationToken.isCancellationRequested()) {
      throw ZCancellationException();
    }
  };
  LOG(INFO) << "channel " << c << " round " << round;
  ZBenchTimer bt(fmt::format("render 3D image channel {} round {}", c, round));

  ensureRaycastAccumulators(eye);
  auto* lastTarget = m_lastRaycastAccum[eye].renderTarget;
  auto* currentTarget = m_currentRaycastAccum[eye].renderTarget;
  CHECK(lastTarget);
  CHECK(currentTarget);

  maybeCancelFirstProgressiveRound();
  maybeCancel(cancellationToken);

  m_image3DRaycasterBlockIDsShader->bind();
  //          m_image3DRaycasterBlockIDsShader->setUniform("screen_dim_RCP",
  //                                                      1.f / glm::vec2(m_blockIDsRenderTarget->size()));
  m_image3DRaycasterBlockIDsShader->setUniform("ze_to_screen_pixel_voxel_size", ze_to_screen_pixel_voxel_size);
  bindAnalyticRaySetupGL(*m_image3DRaycasterBlockIDsShader);
  if (!hasAnalyticRaySetup()) {
    CHECK(m_entryExitLease);
    CHECK(m_entryExitLease.renderTarget != nullptr);
    m_image3DRaycasterBlockIDsShader->bindTexture("ray_entry_exit_tex_coord",
                                                  m_entryExitLease.renderTarget->attachment(GL_COLOR_ATTACHMENT0));
  }

  m_image3DRaycasterBlockIDsShader->setUniform("sampling_rate", m_samplingRateValue);

  // render block ids
  const GLenum drawBuffers[] = {
    GL_COLOR_ATTACHMENT0,
    GL_COLOR_ATTACHMENT1,
    GL_COLOR_ATTACHMENT2,
    GL_COLOR_ATTACHMENT3,
    GL_COLOR_ATTACHMENT4,
    GL_COLOR_ATTACHMENT5,
    GL_COLOR_ATTACHMENT6,
    GL_COLOR_ATTACHMENT7,
  };

  if (round == 0) {
    lastTarget->bind();
    glDrawBuffers(2, drawBuffers);
    lastTarget->clear();
    lastTarget->release();
  }

  // Acquire multi-attachment Block ID RT via scratch pool.
  //
  // For interactive progressive rendering, reduce the number of attachments used for missing-block
  // discovery to shorten each progressive round (fewer block IDs captured per pixel => fewer blocks
  // paged per round). This improves time-to-next-frame but may require more rounds to converge.
  auto blockLease = scratchPool.acquireBlockIdRenderTarget(lastTarget->size(), -1, progressive ? -1.0 : 1.0);
  uint32_t effectiveAttachments = blockLease.attachments;
  if (progressive) {
    const uint32_t cap = absl::GetFlag(FLAGS_atlas_volume_rendering_progressive_blockid_effective_attachments);
    if (cap != 0u) {
      effectiveAttachments = std::min(effectiveAttachments, cap);
    }
  }
  effectiveAttachments = std::max<uint32_t>(1u, effectiveAttachments);
  blockLease.renderTarget->bind();
  glDrawBuffers(static_cast<GLsizei>(effectiveAttachments), drawBuffers);
  glClear(GL_COLOR_BUFFER_BIT);

  m_img->bindFullResBlockIDsShader(*m_image3DRaycasterBlockIDsShader, c);
  m_image3DRaycasterBlockIDsShader->bindTexture("last_ray_depth", lastTarget->attachment(GL_COLOR_ATTACHMENT1));
  renderScreenQuad(*m_VAO, *m_image3DRaycasterBlockIDsShader);

  blockLease.renderTarget->release();
  m_image3DRaycasterBlockIDsShader->release();
  // glFinish();
  bt.recordEvent("render blockids");

  maybeCancelFirstProgressiveRound();
  maybeCancel(cancellationToken);

  // check missed blocks and upload
  const Z3DTexture* missingBlockIDsTexture = blockLease.renderTarget->attachment(GL_COLOR_ATTACHMENT0);
  if (missingBlockIDsTexture->numPixels() * 4 != m_blockIDs.size()) {
    m_blockIDs.resize(missingBlockIDsTexture->numPixels() * 4);
    VLOG(1) << m_blockIDs.size();
  }
  maybeCancelFirstProgressiveRound();
  missingBlockIDsTexture->downloadTextureToBuffer(GL_RGBA_INTEGER, GL_UNSIGNED_INT, m_blockIDs.data());
  maybeCancelFirstProgressiveRound();

#if 0
          if (!QFileInfo("~/Downloads/test_missid.tif").exists()) {
            ZImg img;
            img.wrapData(m_blockIDs.data(), missingBlockIDsTexture->width(), missingBlockIDsTexture->height(), 1, 4);
            ZImg outImg = img;
            ZImgFormat::CXYZtoXYZC(img, outImg);
            outImg.flip(Dimension::Y);
            outImg.save("~/Downloads/test_missid.tif");
          }
#endif

  Z3DBlockIdCollector blockIdCollector(m_img->maxPagedBlockID());
  blockIdCollector.addBuffer(std::span<const uint32_t>(m_blockIDs.data(), m_blockIDs.size()));

  maybeCancelFirstProgressiveRound();
  maybeCancel(cancellationToken);

  bool lastRound = blockIdCollector.stats().lastBufferAllZero;
  if (lastRound) {
    LOG(INFO) << "no (non-empty) blocks to render";
    if (shouldBenchmarkZ3DBlockIdCollectors()) {
      blockIdCollector.benchmarkCollectors(fmt::format("GL raycaster channel {} round {}", c, round),
                                           Z3DBlockIdSortOrder::Ascending);
    }
    bt.recordEvent("collect blockids");
  } else {
    // need to upload some image blocks to GPU
    bool hasEnoughMissingIDs = blockIdCollector.stats().uniqueBlockIds >= m_img->numCachedImages(c);

    for (auto att = 1u; !hasEnoughMissingIDs && !lastRound && att < effectiveAttachments; ++att) {
      auto numberBlock = blockIdCollector.stats().uniqueBlockIds;
      maybeCancelFirstProgressiveRound();
      blockLease.renderTarget->attachment(drawBuffers[att])
        ->downloadTextureToBuffer(GL_RGBA_INTEGER, GL_UNSIGNED_INT, m_blockIDs.data());
      maybeCancelFirstProgressiveRound();

      blockIdCollector.addBuffer(std::span<const uint32_t>(m_blockIDs.data(), m_blockIDs.size()));

      hasEnoughMissingIDs = blockIdCollector.stats().uniqueBlockIds >= m_img->numCachedImages(c);

      lastRound = !hasEnoughMissingIDs && numberBlock == blockIdCollector.stats().uniqueBlockIds;
      if (lastRound) { // confirm
        lastRound = blockIdCollector.stats().lastBufferAllZero;
      }
      if (lastRound) {
        VLOG(1) << "last att: " << att;
      }

      maybeCancelFirstProgressiveRound();
      maybeCancel(cancellationToken);
    }

    std::vector<uint32_t> missingBlockIDs;

    Z3DBlockIdSortOrder blockIdOrder = Z3DBlockIdSortOrder::Ascending;
    if ((round % 2 == 1) && hasEnoughMissingIDs) {
      blockIdOrder = Z3DBlockIdSortOrder::Descending;
    }
    if (blockIdCollector.stats().uniqueBlockIds > 0u) {
      blockIdCollector.fillSortedBlockIds(missingBlockIDs, blockIdOrder);
    }
    if (shouldBenchmarkZ3DBlockIdCollectors()) {
      blockIdCollector.benchmarkCollectors(fmt::format("GL raycaster channel {} round {}", c, round), blockIdOrder);
    }
    volume_refinement::prioritizeBlockIds(missingBlockIDs, m_img->numCachedImages(c), round);
    bt.recordEvent("collect blockids");

    maybeCancelFirstProgressiveRound();
    maybeCancel(cancellationToken);

    const auto fill = m_img->updateAndUploadPageDirectoryCaches(missingBlockIDs, c, cancellationToken, bt, round);
    lastRound = fill.finishVolumeAfterDraw(lastRound);

    maybeCancelFirstProgressiveRound();
    maybeCancel(cancellationToken);
    if (!progressive && fill.failedBlockCount != 0) {
      const auto warning = m_img->takePendingPagingWarning();
      CHECK(warning);
      throw ZException(*warning);
    }
  }

  // render channels one by one
  auto& raycasterShader = m_img->bindFullResRenderShader(raycasterVariants, c);

  raycasterShader.setUniform("ze_to_zw_b", ze_to_zw_b);
  raycasterShader.setUniform("ze_to_zw_a", ze_to_zw_a);
  raycasterShader.setUniform("ze_to_screen_pixel_voxel_size", ze_to_screen_pixel_voxel_size);

  bindAnalyticRaySetupGL(raycasterShader);
  if (!hasAnalyticRaySetup()) {
    CHECK(m_entryExitLease);
    CHECK(m_entryExitLease.renderTarget != nullptr);
    raycasterShader.bindTexture("ray_entry_exit_tex_coord",
                                m_entryExitLease.renderTarget->attachment(GL_COLOR_ATTACHMENT0));
  }

  raycasterShader.bindTexture("last_color", lastTarget->attachment(GL_COLOR_ATTACHMENT0));
  raycasterShader.bindTexture("last_ray_depth", lastTarget->attachment(GL_COLOR_ATTACHMENT1));

  if (m_compositingModeValue == ImgCompositingMode::IsoSurface) {
    raycasterShader.setUniform("iso_value", m_isoValue);
  }

  if (m_compositingModeValue == ImgCompositingMode::LocalMIP ||
      m_compositingModeValue == ImgCompositingMode::LocalMIPOpaque) {
    raycasterShader.setUniform("local_MIP_threshold", m_localMIPThreshold);
  }

  raycasterShader.setUniform("sampling_rate", m_samplingRateValue);
  if (exportMode == RaycastExportMode::Display) {
    const bool finalRound = round + 1 >= volumeRoundLimit();
    raycasterShader.setUniform("final_round", finalRound);
    lastRound = volume_refinement::finishChannelAfterDraw(lastRound, finalRound);
  }

  currentTarget->bind();
  glDrawBuffers(2, drawBuffers);
  currentTarget->clear();

  m_img->bindFullResRenderTextures(raycasterShader, c);
  if (exportMode != RaycastExportMode::RawMIP) {
    CHECK(c < m_transferFunctions.size());
    CHECK(m_transferFunctions[c] != nullptr);
    if (auto* tex = transferTextureGL(*m_transferFunctions[c])) {
      raycasterShader.bindTexture("transfer_function", tex);
    }
  }
  renderScreenQuad(*m_VAO, raycasterShader);

  currentTarget->release();

  raycasterShader.release();
  // glFinish();
  bt.recordEvent("render image");
  STOP_AND_VLOG(bt)

  finalizeProgressiveRound(eye, lastRound, totalChannels);
  return lastRound;
}

Z3DTexture* Z3DImgRaycasterRenderer::transferTextureGL(const Z3DTransferFunction& tf) const
{
  const uint64_t gen = tf.generation();
  const uint32_t width = static_cast<uint32_t>(tf.dimensions().x);
  auto itMeta = m_transferCache.meta.find(&tf);
  auto itTex = m_transferCache.textures.find(&tf);
  const bool needCreate = itMeta == m_transferCache.meta.end() || itTex == m_transferCache.textures.end() ||
                          itMeta->second.first != gen || itMeta->second.second != width;
  if (needCreate) {
    std::vector<uint8_t> lut;
    tf.buildLUTBGRA8(lut, width);
    if (lut.empty()) {
      return nullptr;
    }
    auto tex =
      std::make_unique<Z3DTexture>(GLint(GL_RGBA8), glm::uvec3(width, 1, 1), GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV);
    tex->updateImage(lut.data());
    m_transferCache.textures[&tf] = std::move(tex);
    m_transferCache.meta[&tf] = std::make_pair(gen, width);
  }
  return m_transferCache.textures[&tf].get();
}

bool finalizeImgRaycasterRoundByKey(Z3DRendererBase& rendererBase,
                                    uint64_t streamKey,
                                    Z3DEye eye,
                                    bool lastRound,
                                    uint32_t channelCount)
{
  auto* ptr = reinterpret_cast<Z3DPrimitiveRenderer*>(static_cast<uintptr_t>(streamKey));
  if (!rendererBase.isRendererRegistered(ptr)) {
    return false;
  }
  if (auto* rc = dynamic_cast<Z3DImgRaycasterRenderer*>(ptr)) {
    rc->finalizeProgressiveRound(eye, lastRound, channelCount);
    return true;
  }
  return false;
}

void Z3DImgRaycasterRenderer::render3DImageFast(Z3DEye /*eye*/, const std::vector<size_t>& visibleIdxs)
{
  m_scRaycasterShader->bind();

  const auto& viewState = m_rendererBase.viewState();
  float n = viewState.nearClip;
  float f = viewState.farClip;
  const auto [a, b] = volumeDepthCoefficients(n, f, viewState.eyes[MonoEye].isPerspective);
  m_scRaycasterShader->setUniform("ze_to_zw_b", b);
  m_scRaycasterShader->setUniform("ze_to_zw_a", a);
  bindAnalyticRaySetupGL(*m_scRaycasterShader);
  if (!hasAnalyticRaySetup()) {
    CHECK(m_entryExitLease);
    CHECK(m_entryExitLease.renderTarget != nullptr);
    m_scRaycasterShader->bindTexture("ray_entry_exit_tex_coord",
                                     m_entryExitLease.renderTarget->attachment(GL_COLOR_ATTACHMENT0));
  }
  // m_entryExitLease.renderTarget->attachment(GL_COLOR_ATTACHMENT0)->saveAsRGBAFloatImage("~/Downloads/abcd_entryexit.tif");

  if (m_compositingModeValue == ImgCompositingMode::IsoSurface) {
    m_scRaycasterShader->setUniform("iso_value", m_isoValue);
  }

  if (m_compositingModeValue == ImgCompositingMode::LocalMIP ||
      m_compositingModeValue == ImgCompositingMode::LocalMIPOpaque) {
    m_scRaycasterShader->setUniform("local_MIP_threshold", m_localMIPThreshold);
  }

  m_scRaycasterShader->setUniform("sampling_rate", m_samplingRateValue);

  Z3DScratchResourcePool::RenderTargetLease layerLease;
  if (visibleIdxs.size() == 1) {
    bindVolumeAndTransferFunc(*m_scRaycasterShader, visibleIdxs[0]);
    renderScreenQuad(*m_VAO, *m_scRaycasterShader);
  } else {
    CHECK(visibleIdxs.size() > 1);
    layerLease = m_rendererBase.scratchPool().acquireLayerArrayRenderTarget(m_outputSize,
                                                                            static_cast<uint32_t>(visibleIdxs.size()));
    // VLOG(1) << "lease acquired";
    for (size_t i = 0; i < visibleIdxs.size(); ++i) {
      layerLease.renderTarget->attachSlice(i);
      layerLease.renderTarget->bind();
      layerLease.renderTarget->clear();

      bindVolumeAndTransferFunc(*m_scRaycasterShader, visibleIdxs[i]);
      renderScreenQuad(*m_VAO, *m_scRaycasterShader);

      layerLease.renderTarget->release();
    }
    // layerLease.renderTarget->colorTexture()->saveAsColorImage("~/Downloads/abcd_b.tif");
  }

  m_scRaycasterShader->release();

  if (visibleIdxs.size() > 1) {
    // Merge after drawing into layerLease
    m_mergeChannelShader->bind();
    m_mergeChannelShader->bindTexture("color_texture", layerLease.renderTarget->attachment(GL_COLOR_ATTACHMENT0));
    m_mergeChannelShader->bindTexture("depth_texture", layerLease.renderTarget->attachment(GL_DEPTH_ATTACHMENT));
    renderScreenQuad(*m_VAO, *m_mergeChannelShader);
    m_mergeChannelShader->release();
  }

  CHECK_GL_ERROR
}

bool Z3DImgRaycasterRenderer::render3DImageFastRawMIP(Z3DEye /*eye*/,
                                                      const std::vector<size_t>& visibleIdxs,
                                                      const QString& path,
                                                      std::string& error)
{
  if (visibleIdxs.size() != 1u) {
    error = fmt::format("raw MIP export requires exactly one visible channel, got {}", visibleIdxs.size());
    return false;
  }
  if (!m_scBenchmarkRawMIPShader) {
    error = "raw MIP export shader is not initialized";
    return false;
  }
  if (!hasAnalyticRaySetup() && (!m_entryExitLease || m_entryExitLease.renderTarget == nullptr)) {
    error = "raw MIP export requires prepared ray setup";
    return false;
  }

  auto& scratchPool = m_rendererBase.scratchPool();
  auto exportLease =
    scratchPool.acquireTempRenderTarget2D(m_outputSize, ScratchFormat::RGBA32F, ScratchFormat::Depth32F);
  CHECK(exportLease.renderTarget != nullptr);

  exportLease.renderTarget->bind();
  auto releaseGuard = folly::makeGuard([&exportLease]() {
    exportLease.renderTarget->release();
  });
  exportLease.renderTarget->clear();

  const auto& viewState = m_rendererBase.viewState();
  const float n = viewState.nearClip;
  const float f = viewState.farClip;
  const auto [a, b] = volumeDepthCoefficients(n, f, viewState.eyes[MonoEye].isPerspective);

  m_scBenchmarkRawMIPShader->bind();
  m_scBenchmarkRawMIPShader->setUniform("ze_to_zw_b", b);
  m_scBenchmarkRawMIPShader->setUniform("ze_to_zw_a", a);
  bindAnalyticRaySetupGL(*m_scBenchmarkRawMIPShader);
  if (!hasAnalyticRaySetup()) {
    CHECK(m_entryExitLease);
    CHECK(m_entryExitLease.renderTarget != nullptr);
    m_scBenchmarkRawMIPShader->bindTexture("ray_entry_exit_tex_coord",
                                           m_entryExitLease.renderTarget->attachment(GL_COLOR_ATTACHMENT0));
  }

  if (m_compositingModeValue == ImgCompositingMode::IsoSurface) {
    m_scBenchmarkRawMIPShader->setUniform("iso_value", m_isoValue);
  }

  if (m_compositingModeValue == ImgCompositingMode::LocalMIP ||
      m_compositingModeValue == ImgCompositingMode::LocalMIPOpaque) {
    m_scBenchmarkRawMIPShader->setUniform("local_MIP_threshold", m_localMIPThreshold);
  }

  m_scBenchmarkRawMIPShader->setUniform("sampling_rate", m_samplingRateValue);
  bindVolumeOnly(*m_scBenchmarkRawMIPShader, visibleIdxs[0]);
  renderScreenQuad(*m_VAO, *m_scBenchmarkRawMIPShader);
  m_scBenchmarkRawMIPShader->release();

  releaseGuard.dismiss();
  exportLease.renderTarget->release();
  exportLease.renderTarget->attachment(GL_COLOR_ATTACHMENT0)->saveAsRGBFloatImage(path);
  return true;
}

ScreenSpaceSufficiencyAudit Z3DImgRaycasterRenderer::aggregateScreenSpaceAudit(const Z3DTexture& texture) const
{
  CHECK_EQ(texture.numPixels() * 4u, texture.width() * texture.height() * texture.depth() * 4u);
  std::vector<float> texels(texture.numPixels() * 4u, 0.0f);
  texture.downloadTextureToBuffer(GL_RGBA, GL_FLOAT, texels.data());

  ScreenSpaceSufficiencyAudit audit;
  for (size_t i = 0; i + 3 < texels.size(); i += 4) {
    const uint64_t contributingSamples = static_cast<uint64_t>(std::llround(std::max(0.0f, texels[i + 0])));
    const uint64_t insufficientSamples = static_cast<uint64_t>(std::llround(std::max(0.0f, texels[i + 1])));
    const uint64_t level0Samples = static_cast<uint64_t>(std::llround(std::max(0.0f, texels[i + 2])));
    const uint64_t level0LimitedSamples = static_cast<uint64_t>(std::llround(std::max(0.0f, texels[i + 3])));

    audit.contributingSamples += contributingSamples;
    audit.insufficientSamples += insufficientSamples;
    audit.level0Samples += level0Samples;
    audit.level0LimitedSamples += level0LimitedSamples;
    audit.contributingPixels += contributingSamples > 0u ? 1u : 0u;
    audit.insufficientPixels += insufficientSamples > 0u ? 1u : 0u;
    audit.level0Pixels += level0Samples > 0u ? 1u : 0u;
    audit.level0LimitedPixels += level0LimitedSamples > 0u ? 1u : 0u;
  }

  return audit;
}

float Z3DImgRaycasterRenderer::benchmarkSelectedVoxelWorldSize() const
{
  if (m_img && !m_img->voxelWorldSizesLevels().empty()) {
    return m_img->voxelWorldSizesLevels().front();
  }
  CHECK(m_benchmarkSelectedVoxelWorldSizeHint.has_value())
    << "Benchmark screen-space audit requires a selected voxel world size hint for resident volumes.";
  const float value = *m_benchmarkSelectedVoxelWorldSizeHint;
  CHECK(std::isfinite(value) && value > 0.0f) << value;
  return value;
}

bool Z3DImgRaycasterRenderer::render3DImageFastScreenSpaceAudit(Z3DEye /*eye*/,
                                                                const std::vector<size_t>& visibleIdxs,
                                                                ScreenSpaceSufficiencyAudit& audit,
                                                                std::string& error)
{
  if (visibleIdxs.size() != 1u) {
    error = fmt::format("screen-space audit requires exactly one visible channel, got {}", visibleIdxs.size());
    return false;
  }
  if (!m_scBenchmarkScreenSpaceAuditShader) {
    error = "screen-space audit shader is not initialized";
    return false;
  }
  if (!hasAnalyticRaySetup() && (!m_entryExitLease || m_entryExitLease.renderTarget == nullptr)) {
    error = "screen-space audit requires prepared ray setup";
    return false;
  }
  auto& scratchPool = m_rendererBase.scratchPool();
  auto exportLease =
    scratchPool.acquireTempRenderTarget2D(m_outputSize, ScratchFormat::RGBA32F, ScratchFormat::Depth32F);
  CHECK(exportLease.renderTarget != nullptr);

  exportLease.renderTarget->bind();
  auto releaseGuard = folly::makeGuard([&exportLease]() {
    exportLease.renderTarget->release();
  });
  exportLease.renderTarget->clear();

  const auto& sceneState = m_rendererBase.sceneState();
  const auto& viewState = m_rendererBase.viewState();
  const float n = viewState.nearClip;
  const float f = viewState.farClip;
  const glm::vec2 pixelEyeSpaceSize = rayPixelSize(m_analyticRaySetup, viewState, m_outputSize);
  const auto [a, b] = volumeDepthCoefficients(n, f, viewState.eyes[MonoEye].isPerspective);
  const float zeToScreenPixelVoxelSize =
    volumePixelScale(pixelEyeSpaceSize, n, sceneState.devicePixelRatio, viewState.eyes[MonoEye].isPerspective);

  m_scBenchmarkScreenSpaceAuditShader->bind();
  m_scBenchmarkScreenSpaceAuditShader->setUniform("ze_to_zw_b", b);
  m_scBenchmarkScreenSpaceAuditShader->setUniform("ze_to_zw_a", a);
  m_scBenchmarkScreenSpaceAuditShader->setUniform("ze_to_screen_pixel_voxel_size", zeToScreenPixelVoxelSize);
  m_scBenchmarkScreenSpaceAuditShader->setUniform("selected_voxel_world_size", benchmarkSelectedVoxelWorldSize());
  bindAnalyticRaySetupGL(*m_scBenchmarkScreenSpaceAuditShader);
  if (!hasAnalyticRaySetup()) {
    CHECK(m_entryExitLease);
    CHECK(m_entryExitLease.renderTarget != nullptr);
    m_scBenchmarkScreenSpaceAuditShader->bindTexture("ray_entry_exit_tex_coord",
                                                     m_entryExitLease.renderTarget->attachment(GL_COLOR_ATTACHMENT0));
  }

  if (m_compositingModeValue == ImgCompositingMode::IsoSurface) {
    m_scBenchmarkScreenSpaceAuditShader->setUniform("iso_value", m_isoValue);
  }

  if (m_compositingModeValue == ImgCompositingMode::LocalMIP ||
      m_compositingModeValue == ImgCompositingMode::LocalMIPOpaque) {
    m_scBenchmarkScreenSpaceAuditShader->setUniform("local_MIP_threshold", m_localMIPThreshold);
  }

  m_scBenchmarkScreenSpaceAuditShader->setUniform("sampling_rate", m_samplingRateValue);
  bindVolumeAndTransferFunc(*m_scBenchmarkScreenSpaceAuditShader, visibleIdxs[0]);
  renderScreenQuad(*m_VAO, *m_scBenchmarkScreenSpaceAuditShader);
  m_scBenchmarkScreenSpaceAuditShader->release();

  audit = aggregateScreenSpaceAudit(*exportLease.renderTarget->attachment(GL_COLOR_ATTACHMENT0));
  return true;
}

bool Z3DImgRaycasterRenderer::saveRawMIPImage(Z3DEye eye, const QString& path, std::string& error)
{
  if (!benchmarkRawMIPExportEnabled()) {
    error = "raw MIP export is disabled; relaunch Atlas with --atlas_enable_benchmark_raw_mip_export";
    return false;
  }
  if (m_rendererBase.activeBackend() != RenderBackend::OpenGL) {
    error = "raw MIP export is currently only supported for the OpenGL backend";
    return false;
  }
  if (!m_img) {
    error = "raw MIP export requires an active image";
    return false;
  }
  if (!hasVisibleRendering()) {
    error = "raw MIP export requires a visible image channel";
    return false;
  }
  if (!isMIPFamilyMode(m_compositingModeValue)) {
    error = "raw MIP export requires a MIP-family compositing mode";
    return false;
  }
  if (m_outputSize.x == 0u || m_outputSize.y == 0u) {
    error = "raw MIP export requires a non-zero output size";
    return false;
  }

  const std::vector<size_t> visibleIdxs = visibleChannelIndices(m_channelVisibilities);
  if (visibleIdxs.size() != 1u) {
    error = fmt::format("raw MIP export requires exactly one visible channel, got {}", visibleIdxs.size());
    return false;
  }

  if (m_fastRendering || !m_img->isVolumeDownsampled()) {
    return render3DImageFastRawMIP(eye, visibleIdxs, path, error);
  }

  const auto& sceneState = m_rendererBase.sceneState();
  const auto& viewState = m_rendererBase.viewState();
  const float n = viewState.nearClip;
  const float f = viewState.farClip;
  const glm::vec2 pixelEyeSpaceSize = rayPixelSize(m_analyticRaySetup, viewState, m_outputSize);
  const auto [ze_to_zw_a, ze_to_zw_b] = volumeDepthCoefficients(n, f, viewState.eyes[MonoEye].isPerspective);
  const float ze_to_screen_pixel_voxel_size =
    volumePixelScale(pixelEyeSpaceSize, n, sceneState.devicePixelRatio, viewState.eyes[MonoEye].isPerspective);

  ensureRaycastAccumulators(eye);
  const uint32_t maxRounds = volumeRoundLimit();
  for (uint32_t round = 0; round < maxRounds; ++round) {
    const bool lastRound = render3DImageForOneRound(eye,
                                                    visibleIdxs[0],
                                                    round,
                                                    /*progressive=*/false,
                                                    ze_to_zw_a,
                                                    ze_to_zw_b,
                                                    ze_to_screen_pixel_voxel_size,
                                                    visibleIdxs.size(),
                                                    *m_image3DBenchmarkRawMIPShader,
                                                    RaycastExportMode::RawMIP);
    if (lastRound) {
      break;
    }
  }

  auto* lastTarget = m_lastRaycastAccum[eye].renderTarget;
  if (lastTarget == nullptr) {
    error = "raw MIP export missing final raycast accumulator";
    return false;
  }
  lastTarget->attachment(GL_COLOR_ATTACHMENT0)->saveAsRGBFloatImage(path);
  return true;
}

bool Z3DImgRaycasterRenderer::screenSpaceSufficiencyAudit(Z3DEye eye,
                                                          ScreenSpaceSufficiencyAudit& audit,
                                                          std::string& error)
{
  if (!benchmarkScreenSpaceAuditEnabled()) {
    error = "screen-space sufficiency audit is disabled; relaunch Atlas with "
            "--atlas_enable_benchmark_screen_space_sufficiency_audit";
    return false;
  }
  if (m_rendererBase.activeBackend() != RenderBackend::OpenGL) {
    error = "screen-space audit is currently only supported for the OpenGL backend";
    return false;
  }
  if (!m_img) {
    error = "screen-space audit requires an active image";
    return false;
  }
  if (!hasVisibleRendering()) {
    error = "screen-space audit requires a visible image channel";
    return false;
  }
  if (m_outputSize.x == 0u || m_outputSize.y == 0u) {
    error = "screen-space audit requires a non-zero output size";
    return false;
  }

  const std::vector<size_t> visibleIdxs = visibleChannelIndices(m_channelVisibilities);
  if (visibleIdxs.size() != 1u) {
    error = fmt::format("screen-space audit requires exactly one visible channel, got {}", visibleIdxs.size());
    return false;
  }

  if (m_fastRendering || !m_img->isVolumeDownsampled()) {
    return render3DImageFastScreenSpaceAudit(eye, visibleIdxs, audit, error);
  }

  const auto& sceneState = m_rendererBase.sceneState();
  const auto& viewState = m_rendererBase.viewState();
  const float n = viewState.nearClip;
  const float f = viewState.farClip;
  const glm::vec2 pixelEyeSpaceSize = rayPixelSize(m_analyticRaySetup, viewState, m_outputSize);
  const auto [ze_to_zw_a, ze_to_zw_b] = volumeDepthCoefficients(n, f, viewState.eyes[MonoEye].isPerspective);
  const float ze_to_screen_pixel_voxel_size =
    volumePixelScale(pixelEyeSpaceSize, n, sceneState.devicePixelRatio, viewState.eyes[MonoEye].isPerspective);

  ensureRaycastAccumulators(eye);
  const bool lastRound = render3DImageForOneRound(eye,
                                                  visibleIdxs[0],
                                                  /*round=*/0,
                                                  /*progressive=*/false,
                                                  ze_to_zw_a,
                                                  ze_to_zw_b,
                                                  ze_to_screen_pixel_voxel_size,
                                                  visibleIdxs.size(),
                                                  *m_image3DBenchmarkScreenSpaceAuditShader,
                                                  RaycastExportMode::ScreenSpaceAudit);
  if (!lastRound) {
    error =
      "screen-space audit requires a warm page cache and single-round completion, but additional paging rounds were needed";
    return false;
  }

  auto* lastTarget = m_lastRaycastAccum[eye].renderTarget;
  if (lastTarget == nullptr) {
    error = "screen-space audit missing final raycast accumulator";
    return false;
  }
  audit = aggregateScreenSpaceAudit(*lastTarget->attachment(GL_COLOR_ATTACHMENT0));
  return true;
}

void Z3DImgRaycasterRenderer::createResources(RenderBackend backend)
{
  if (backend != RenderBackend::OpenGL) {
    return;
  }
  m_scRaycasterShader = std::make_unique<Z3DShaderProgram>();
  m_sc2dImageShader = std::make_unique<Z3DShaderProgram>();
  m_scVolumeSliceWithTransferfunShader = std::make_unique<Z3DShaderProgram>();
  m_image3DSliceWithTransferfunBlockIDsShader = std::make_unique<Z3DShaderProgram>();
  m_image3DRaycasterBlockIDsShader = std::make_unique<Z3DShaderProgram>();
  m_mergeChannelShader = std::make_unique<Z3DShaderProgram>();
  m_copyTextureShader = std::make_unique<Z3DShaderProgram>();
  if (benchmarkRawMIPExportEnabled()) {
    m_scBenchmarkRawMIPShader = std::make_unique<Z3DShaderProgram>();
  }
  if (benchmarkScreenSpaceAuditEnabled()) {
    m_scBenchmarkScreenSpaceAuditShader = std::make_unique<Z3DShaderProgram>();
  }
  const auto key = pagedShaderKey();
  const std::string headerSource = prepareShaderHeader(key);
  m_scRaycasterShader->loadFromSourceFile("pass.vert", "volume_raycaster_single_channel.frag", headerSource);
  m_sc2dImageShader->loadFromSourceFile("transform_with_2dtexture.vert",
                                        "image2d_with_transfun_single_channel.frag",
                                        headerSource);
  m_scVolumeSliceWithTransferfunShader->loadFromSourceFile("transform_with_3dtexture.vert",
                                                           "volume_slice_with_transfun_single_channel.frag",
                                                           headerSource);
  m_image3DSliceWithTransferfunBlockIDsShader->loadFromSourceFile("transform_with_3dtexture_and_eye_coordinate.vert",
                                                                  "image3d_slice_with_transfun_blockID.frag",
                                                                  headerSource);
  m_image3DSliceWithTransferfunShader =
    std::make_unique<Z3DPagedShader>("transform_with_3dtexture_and_eye_coordinate.vert",
                                     "image3d_slice_with_transfun.frag",
                                     headerSource);
  m_image3DRaycasterBlockIDsShader->loadFromSourceFile("pass.vert", "image3d_raycaster_blockID.frag", headerSource);
  m_image3DRaycasterShader = std::make_unique<Z3DPagedShader>("pass.vert", "image3d_raycaster.frag", headerSource);
  m_mergeChannelShader->loadFromSourceFile("pass.vert", "image2d_array_compositor.frag", headerSource);
  m_copyTextureShader->loadFromSourceFile("pass.vert", "copy_raycaster_image.frag", headerSource);
  if (benchmarkRawMIPExportEnabled()) {
    CHECK(m_scBenchmarkRawMIPShader != nullptr);
    m_scBenchmarkRawMIPShader->loadFromSourceFile("pass.vert",
                                                  "volume_raycaster_single_channel_benchmark.frag",
                                                  headerSource + "#define RAW_MIP_OUTPUT\n");
    m_image3DBenchmarkRawMIPShader = std::make_unique<Z3DPagedShader>("pass.vert",
                                                                      "image3d_raycaster_benchmark.frag",
                                                                      headerSource + "#define RAW_MIP_OUTPUT\n");
  }
  if (benchmarkScreenSpaceAuditEnabled()) {
    CHECK(m_scBenchmarkScreenSpaceAuditShader != nullptr);
    m_scBenchmarkScreenSpaceAuditShader->loadFromSourceFile("pass.vert",
                                                            "volume_raycaster_single_channel_benchmark.frag",
                                                            headerSource + "#define SCREEN_SPACE_AUDIT_OUTPUT\n");
    m_image3DBenchmarkScreenSpaceAuditShader =
      std::make_unique<Z3DPagedShader>("pass.vert",
                                       "image3d_raycaster_benchmark.frag",
                                       headerSource + "#define SCREEN_SPACE_AUDIT_OUTPUT\n");
  }
  m_VAO = std::make_unique<Z3DVertexArrayObject>(1);
  CHECK_GL_ERROR
  m_pagedShaderKey = key;
}

void Z3DImgRaycasterRenderer::destroyResources()
{
  m_scRaycasterShader.reset();
  m_scBenchmarkRawMIPShader.reset();
  m_scBenchmarkScreenSpaceAuditShader.reset();
  m_sc2dImageShader.reset();
  m_scVolumeSliceWithTransferfunShader.reset();
  m_image3DSliceWithTransferfunBlockIDsShader.reset();
  m_image3DSliceWithTransferfunShader.reset();
  m_image3DRaycasterBlockIDsShader.reset();
  m_image3DRaycasterShader.reset();
  m_image3DBenchmarkRawMIPShader.reset();
  m_image3DBenchmarkScreenSpaceAuditShader.reset();
  m_mergeChannelShader.reset();
  m_copyTextureShader.reset();
  m_VAO.reset();
}

} // namespace nim
