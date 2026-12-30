#include "zvulkanellipsoidpipelinecontext.h"
#include "zcommandlineflags.h"

#include "z3drendererbase.h"
#include "z3drenderervulkanbackend.h"
#include "z3drendererstates.h"
#include "z3dinstancedarrays.h"
#include "zvulkanuniforms.h"
#include "zvulkandevice.h"
#include "zvulkancontext.h"
#include "zvulkanpipeline.h"
#include "zvulkanshader.h"
#include "zvulkanbuffer.h"
#include "zlog.h"
#include "zvulkanrenderconversions.h"
#include "zvulkanpipelinecontext_raii.h"
#include "zvulkanstaticpromotionutils.h"
#include "zvulkanbindings.h"
#include "zvulkanclipplanes.h"
#include "zexception.h"

#include <QString>
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstring>
#include <vector>
#include <cstdint>

ABSL_DECLARE_FLAG(bool, atlas_vk_cache_draw_secondaries);

namespace nim {
namespace {

std::array<glm::vec4, 3> encodeMat3ToStd140(const glm::mat3& matrix)
{
  return {glm::vec4(matrix[0], 0.0f), glm::vec4(matrix[1], 0.0f), glm::vec4(matrix[2], 0.0f)};
}

bool clipPlanesEqual(const ClipPlanesState& a, const ClipPlanesState& b)
{
  if (a.captured != b.captured) {
    return false;
  }
  if (a.enabled != b.enabled) {
    return false;
  }
  if (a.planeCount != b.planeCount) {
    return false;
  }

  const uint32_t count = std::min<uint32_t>(a.planeCount, static_cast<uint32_t>(a.planes.size()));
  for (uint32_t i = 0; i < count; ++i) {
    const glm::vec4 pa = a.planes[i];
    const glm::vec4 pb = b.planes[i];
    if (pa.x != pb.x || pa.y != pb.y || pa.z != pb.z || pa.w != pb.w) {
      return false;
    }
  }
  return true;
}

size_t staticSliceBytes(const Z3DRendererVulkanBackend::StaticSlice& slice)
{
  return slice ? slice.size : 0u;
}

} // namespace

ZVulkanEllipsoidPipelineContext::ZVulkanEllipsoidPipelineContext(Z3DRendererVulkanBackend& backend)
  : m_backend(backend)
  , m_streamUsageTracker(Z3DRendererVulkanBackend::StaticCacheOwner::Ellipsoid)
{}

ZVulkanEllipsoidPipelineContext::~ZVulkanEllipsoidPipelineContext() = default;

void ZVulkanEllipsoidPipelineContext::resetFrame()
{
  m_ddpArgsByStream.clear();
  m_geometryStreamCache.resetFrame();
  m_appearanceStreamCache.resetFrame();
}

void ZVulkanEllipsoidPipelineContext::evictStream(uint64_t streamKey)
{
  if (streamKey == 0) {
    return;
  }

  m_streamUsageTracker.eraseStream(streamKey);

  m_geometryStreamCache.evictStream(streamKey, [this](GeometryCacheEntry& entry) {
    m_backend.releaseStaticSlice(entry.vbAxis1);
    m_backend.releaseStaticSlice(entry.vbAxis2);
    m_backend.releaseStaticSlice(entry.vbAxis3);
    m_backend.releaseStaticSlice(entry.vbCenter);
  });
  m_appearanceStreamCache.evictStream(streamKey, [this](AppearanceCacheEntry& entry) {
    m_backend.releaseStaticSlice(entry.vbColor);
    m_backend.releaseStaticSlice(entry.vbSpecular);
  });

  for (auto it = m_secondaryCache.begin(); it != m_secondaryCache.end();) {
    if (it->first.streamKey == streamKey) {
      m_backend.retireDrawSecondaryCommandBuffer(it->first.frameKey, std::move(it->second.commandBuffer));
      it = m_secondaryCache.erase(it);
    } else {
      ++it;
    }
  }

  m_backend.evictStreamUniformPairs(m_uboCacheByFrameKey, streamKey);

  for (auto it = m_ddpArgsByStream.begin(); it != m_ddpArgsByStream.end();) {
    if (it->first.streamKey == streamKey) {
      it = m_ddpArgsByStream.erase(it);
    } else {
      ++it;
    }
  }
}

void ZVulkanEllipsoidPipelineContext::touchStaticStream(uint64_t streamKey)
{
  m_streamUsageTracker.touch(streamKey, m_backend.currentStaticCacheEpoch());
}

size_t
ZVulkanEllipsoidPipelineContext::staticBytesForStream(uint64_t streamKey,
                                                      Z3DRendererVulkanBackend::StaticPressureDomain domain) const
{
  if (domain != Z3DRendererVulkanBackend::StaticPressureDomain::Vertex) {
    return 0;
  }
  return m_geometryStreamCache.staticBytesForStream(streamKey, domain, [](const GeometryCacheEntry& entry, auto) {
    return staticSliceBytes(entry.vbAxis1) + staticSliceBytes(entry.vbAxis2) + staticSliceBytes(entry.vbAxis3) +
           staticSliceBytes(entry.vbCenter);
  }) + m_appearanceStreamCache.staticBytesForStream(streamKey, domain, [](const AppearanceCacheEntry& entry, auto) {
    return staticSliceBytes(entry.vbColor) + staticSliceBytes(entry.vbSpecular);
  });
}

std::optional<Z3DRendererVulkanBackend::StaticPressureEvictionCandidate>
ZVulkanEllipsoidPipelineContext::oldestEvictableStaticStream(Z3DRendererVulkanBackend::StaticPressureDomain domain,
                                                             uint64_t protectedEpoch) const
{
  return m_streamUsageTracker.oldestEvictableStaticStream(
    domain,
    protectedEpoch,
    [this](uint64_t streamKey, Z3DRendererVulkanBackend::StaticPressureDomain cacheDomain) {
      return staticBytesForStream(streamKey, cacheDomain);
    });
}

size_t ZVulkanEllipsoidPipelineContext::evictStaticStreamForPressure(uint64_t streamKey)
{
  const size_t vbBytes = staticBytesForStream(streamKey, Z3DRendererVulkanBackend::StaticPressureDomain::Vertex);
  evictStream(streamKey);
  return vbBytes;
}

void ZVulkanEllipsoidPipelineContext::record(Z3DRendererBase& renderer,
                                             const RenderBatch& batch,
                                             const EllipsoidPayload& payload,
                                             const vk::Viewport& viewport,
                                             const vk::Rect2D& scissor,
                                             vk::raii::CommandBuffer& cmd)
{
  if (payload.centers.empty()) {
    return;
  }

  // GL parity: in picking pass, skip if per-ellipsoid picking colors are missing/mismatched.
  if (payload.pickingPass) {
    if (payload.pickingColors.empty() || payload.pickingColors.size() != payload.centers.size()) {
      return;
    }
  }

  // Each strip restarts at corner zero, preserving triangles (0,1,2) and (2,1,3).
  CHECK(batch.draw.topology == PrimitiveTopology::TriangleStrip);
  CHECK_EQ(batch.draw.vertexCount, kInstanceQuadCorners.size());
  CHECK_EQ(batch.draw.firstVertex, 0u);
  CHECK_EQ(batch.draw.firstInstance, 0u);
  CHECK_EQ(batch.draw.indexCount, 0u);
  CHECK_EQ(batch.draw.instanceCount, payload.centers.size());
  const auto streams = uploadGeometry(payload);

  CHECK(batch.shaderHook.captured) << "Ellipsoid batch missing shader hook snapshot";
  const bool pickingPass = payload.pickingPass;
  const auto shaderHook = batch.shaderHook.type;

  // Match OpenGL: lighting is controlled per-renderer (Z3DPrimitiveRenderer::m_needLighting),
  // not purely by whether the scene has lights.
  m_dynLightingOffset = (payload.pickingPass || !payload.wantsLighting) ? m_backend.framePickingLightingOffset()
                                                                        : m_backend.frameSharedLightingOffset();
  updateTransformUBO(renderer, batch, payload, pickingPass);
  // Descriptor sets are primed by the backend in beginRender(); avoid record-time rewrites.
  const vk::DescriptorSet dsLighting = m_backend.sharedLightingDescriptorSet();
  const vk::DescriptorSet dsTransforms = m_backend.sharedTransformsDescriptorSetPersistent();
  CHECK(dsLighting && dsTransforms) << "Ellipsoid pipeline shared descriptor sets missing (lighting/transforms)";

  const auto& hookPara = batch.shaderHook.para;
  DDPPeelPushConstants ddpPc{};
  const bool usesDdpPeelPc = (shaderHook == Z3DRendererBase::ShaderHookType::DualDepthPeelingPeel);
  if (usesDdpPeelPc) {
    CHECK(hookPara.dualDepthPeelingDepthBlenderHandle.valid())
      << "Ellipsoid DDP peel requires a valid depth blender handle";
    CHECK(hookPara.dualDepthPeelingFrontBlenderHandle.valid())
      << "Ellipsoid DDP peel requires a valid front blender handle";
    auto& depthTex = vulkan::textureFromHandle(hookPara.dualDepthPeelingDepthBlenderHandle,
                                               m_backend.device(),
                                               "ellipsoid dual-depth-peeling depth blender");
    auto& frontTex = vulkan::textureFromHandle(hookPara.dualDepthPeelingFrontBlenderHandle,
                                               m_backend.device(),
                                               "ellipsoid dual-depth-peeling front blender");
    ddpPc.ddpDepthBlender = m_backend.bindlessLookupSampledImageAutoOrCrash(depthTex, "ellipsoid ddp depth blender");
    ddpPc.ddpFrontBlender = m_backend.bindlessLookupSampledImageAutoOrCrash(frontTex, "ellipsoid ddp front blender");
  }

  const vulkan::AttachmentFormats formats = vulkan::extractAttachmentFormats(batch);

  m_backend.validateFormatsOrCrash(formats, "ellipsoid");

  PipelineKey key;
  key.dynamicMaterial = payload.useDynamicMaterial && !pickingPass;
  key.fogMode =
    vulkan::geometryFogMode(renderer.sceneState().fog.mode, shaderHook, !pickingPass && payload.wantsLighting);
  key.shaderHookType = shaderHook;
  key.colorFormats = formats.colorFormats;
  key.depthFormat = formats.depthFormat;

  PipelineInstance& pipeline = ensurePipeline(key, formats);

  // Draw-only path: backend manages render area/attachments

  // Build draw-only spec
  ZVulkanPipelineCommandRecorder::GraphicsDrawSpec drawSpec{};
  drawSpec.viewports = std::span<const vk::Viewport>(&viewport, 1);
  drawSpec.scissors = std::span<const vk::Rect2D>(&scissor, 1);
  drawSpec.pipelineHandle = pipeline.pipeline->pipelineHandle();
  drawSpec.pipelineLayoutHandle = pipeline.pipeline->pipelineLayoutHandle();
  const std::array<vk::DescriptorSet, 3> allDescriptorSets{m_backend.bindlessSampledImageDescriptorSet(),
                                                           dsLighting,
                                                           dsTransforms};
  const std::span<const vk::DescriptorSet> descriptorSets =
    usesDdpPeelPc ? std::span<const vk::DescriptorSet>(allDescriptorSets)
                  : std::span<const vk::DescriptorSet>(allDescriptorSets).subspan(vkbind::kSetLighting);
  drawSpec.descriptorSetFirst = usesDdpPeelPc ? vkbind::kSetBindlessSampledImages : vkbind::kSetLighting;
  drawSpec.descriptorSets = descriptorSets;
  const std::array<uint32_t, 4> dynamicOffsets{static_cast<uint32_t>(m_dynLightingOffset),
                                               static_cast<uint32_t>(m_dynFrameTransformsOffset),
                                               static_cast<uint32_t>(m_dynObjectTransformsOffset),
                                               static_cast<uint32_t>(m_dynMaterialOffset)};
  drawSpec.dynamicOffsets = dynamicOffsets;

  if (usesDdpPeelPc) {
    drawSpec.pushConstantsData = &ddpPc;
    drawSpec.pushConstantsSize = static_cast<uint32_t>(sizeof(ddpPc));
    drawSpec.pushConstantsStages = vk::ShaderStageFlagBits::eFragment;
    drawSpec.requirePushConstants = true;
  }

  uint32_t expectedSets = drawSpec.descriptorSetFirst + static_cast<uint32_t>(descriptorSets.size());
  std::array<vk::DescriptorSet, 1> oitDescriptorSets{};
  std::array<ZVulkanDescriptorBindInfo, 1> extraBinds{};
  // Ellipsoid pipelines always include set 3 (OIT params) in the layout.
  ZVulkanDescriptorBindInfo oitBind{};
  oitBind.firstSet = vkbind::kSetOIT;
  oitDescriptorSets[0] = m_backend.sharedOITDescriptorSet();
  oitBind.sets = oitDescriptorSets;
  extraBinds[0] = oitBind;
  const uint32_t extraBindCount = 1;
  expectedSets = std::max(expectedSets, vkbind::kSetOIT + 1u);
  drawSpec.extraDescriptorBinds = std::span<const ZVulkanDescriptorBindInfo>(extraBinds.data(), extraBindCount);
  drawSpec.expectedDescriptorSetCount = expectedSets;

  drawSpec.vertexBuffers = streams.buffers;
  drawSpec.vertexOffsets = streams.offsets;
  drawSpec.vertexCount = batch.draw.vertexCount;
  drawSpec.instanceCount = batch.draw.instanceCount;

  const bool ddpHook = (shaderHook == Z3DRendererBase::ShaderHookType::DualDepthPeelingInit ||
                        shaderHook == Z3DRendererBase::ShaderHookType::DualDepthPeelingPeel);
  if (absl::GetFlag(FLAGS_atlas_vk_cache_draw_secondaries) &&
      m_backend.device().context().supportsInlineAndSecondaryDynamicRendering() && payload.streamKey != 0 &&
      streams.allStatic && !ddpHook) {
    void* frameKey = m_backend.activeFrameKey();
    CHECK(frameKey != nullptr) << "Ellipsoid record called without an active Vulkan frame-slot key";
    m_backend.notifyDrawSecondaryCacheAttempt();
    SecondaryCacheKey cacheKey{};
    cacheKey.frameKey = frameKey;
    cacheKey.streamKey = payload.streamKey;
    cacheKey.streamSegmentOrdinal = payload.streamSegmentOrdinal;
    cacheKey.picking = pickingPass;
    cacheKey.dynamicMaterial = key.dynamicMaterial;
    cacheKey.shaderHookType = shaderHook;
    cacheKey.eye = batch.eye;
    cacheKey.oitRingIndex = m_backend.sharedOITDescriptorSetRingIndex();

    SecondarySignature signature{};
    signature.pipeline = drawSpec.pipelineHandle;
    signature.layout = drawSpec.pipelineLayoutHandle;
    signature.baseDescriptorSets = {dsLighting, dsTransforms};
    signature.baseDescriptorGenerations = {m_backend.sharedLightingDescriptorSetGeneration(),
                                           m_backend.sharedTransformsDescriptorSetPersistentGeneration()};
    signature.hasOit = true;
    signature.oitDescriptorSet = m_backend.sharedOITDescriptorSet();
    signature.oitDescriptorGeneration = m_backend.sharedOITDescriptorSetGeneration();
    signature.dynamicOffsets = dynamicOffsets;
    signature.vertexBuffers = streams.buffers;
    signature.vertexOffsets = streams.offsets;
    for (size_t i = 0; i < streams.buffers.size(); ++i) {
      signature.vertexBufferSegmentIds[i] = m_backend.staticArenaSegmentIdForBuffer(streams.buffers[i]);
      CHECK_NE(signature.vertexBufferSegmentIds[i], 0u);
    }
    signature.instanceCount = drawSpec.instanceCount;
    signature.viewport = viewport;
    signature.scissor = scissor;

    auto itCache = m_secondaryCache.find(cacheKey);
    if (itCache != m_secondaryCache.end()) {
      m_backend.notifyDrawSecondaryCacheKeyFound();
      SecondaryCacheEntry& entry = itCache->second;
      const vk::CommandBuffer rawSecondary = entry.commandBuffer;
      if (entry.recorded && rawSecondary != vk::CommandBuffer{}) {
        if (entry.signature == signature) {
          m_backend.notifyDrawSecondaryCacheHit();
          m_backend.notifyDrawSecondaryCacheExecute(entry.signature.pipeline);
          cmd.executeCommands({rawSecondary});
          m_backend.notifyDrawSubmitted();
          return;
        }
      }
      uint32_t mask = 0;
      const auto& prev = entry.signature;
      if (prev.pipeline != signature.pipeline) {
        mask |= Z3DRendererVulkanBackend::DrawSecondarySignatureMismatchMask::kPipeline;
      }
      if (prev.layout != signature.layout) {
        mask |= Z3DRendererVulkanBackend::DrawSecondarySignatureMismatchMask::kLayout;
      }
      if (prev.baseDescriptorSets != signature.baseDescriptorSets) {
        mask |= Z3DRendererVulkanBackend::DrawSecondarySignatureMismatchMask::kBaseDescriptorSets;
      }
      if (prev.baseDescriptorGenerations != signature.baseDescriptorGenerations) {
        mask |= Z3DRendererVulkanBackend::DrawSecondarySignatureMismatchMask::kBaseDescriptorGenerations;
      }
      if (prev.hasOit != signature.hasOit) {
        mask |= Z3DRendererVulkanBackend::DrawSecondarySignatureMismatchMask::kOitDescriptorPresence;
      }
      if (prev.oitDescriptorSet != signature.oitDescriptorSet) {
        mask |= Z3DRendererVulkanBackend::DrawSecondarySignatureMismatchMask::kOitDescriptorSet;
      }
      if (prev.oitDescriptorGeneration != signature.oitDescriptorGeneration) {
        mask |= Z3DRendererVulkanBackend::DrawSecondarySignatureMismatchMask::kOitDescriptorGeneration;
      }
      if (prev.dynamicOffsets != signature.dynamicOffsets) {
        mask |= Z3DRendererVulkanBackend::DrawSecondarySignatureMismatchMask::kDynamicOffsets;
      }
      if (prev.vertexBuffers != signature.vertexBuffers) {
        mask |= Z3DRendererVulkanBackend::DrawSecondarySignatureMismatchMask::kVertexBuffers;
      }
      if (prev.vertexOffsets != signature.vertexOffsets) {
        mask |= Z3DRendererVulkanBackend::DrawSecondarySignatureMismatchMask::kVertexOffsets;
      }
      if (prev.vertexBufferSegmentIds != signature.vertexBufferSegmentIds) {
        mask |= Z3DRendererVulkanBackend::DrawSecondarySignatureMismatchMask::kVertexBufferLifetime;
      }
      if (prev.instanceCount != signature.instanceCount) {
        mask |= Z3DRendererVulkanBackend::DrawSecondarySignatureMismatchMask::kCounts;
      }
      if (prev.viewport.x != signature.viewport.x || prev.viewport.y != signature.viewport.y ||
          prev.viewport.width != signature.viewport.width || prev.viewport.height != signature.viewport.height ||
          prev.viewport.minDepth != signature.viewport.minDepth ||
          prev.viewport.maxDepth != signature.viewport.maxDepth) {
        mask |= Z3DRendererVulkanBackend::DrawSecondarySignatureMismatchMask::kViewport;
      }
      if (prev.scissor.offset.x != signature.scissor.offset.x || prev.scissor.offset.y != signature.scissor.offset.y ||
          prev.scissor.extent.width != signature.scissor.extent.width ||
          prev.scissor.extent.height != signature.scissor.extent.height) {
        mask |= Z3DRendererVulkanBackend::DrawSecondarySignatureMismatchMask::kScissor;
      }
      m_backend.notifyDrawSecondaryCacheSignatureMismatchMask(mask);
    }

    SecondaryCacheEntry replacement{};
    replacement.signature = signature;
    m_backend.notifyDrawSecondaryCacheBuild();

    vk::SampleCountFlagBits rasterSamples = vk::SampleCountFlagBits::e1;
    bool samplesCaptured = false;
    for (const auto& attachment : batch.pass.colorAttachments) {
      if (!attachment.handle.valid()) {
        continue;
      }
      const auto& tex =
        vulkan::textureFromHandle(attachment.handle, m_backend.device(), "ellipsoid secondary inheritance color");
      if (!samplesCaptured) {
        rasterSamples = tex.info().samples;
        samplesCaptured = true;
      } else {
        CHECK(tex.info().samples == rasterSamples)
          << "Ellipsoid secondary: mismatched MSAA sample counts in attachments";
      }
    }
    if (batch.pass.depthAttachment && batch.pass.depthAttachment->handle.valid()) {
      const auto& tex = vulkan::textureFromHandle(batch.pass.depthAttachment->handle,
                                                  m_backend.device(),
                                                  "ellipsoid secondary inheritance depth");
      if (!samplesCaptured) {
        rasterSamples = tex.info().samples;
        samplesCaptured = true;
      } else {
        CHECK(tex.info().samples == rasterSamples)
          << "Ellipsoid secondary: mismatched MSAA sample counts in attachments";
      }
    }

    const vk::Format* colorFormatsPtr = formats.colorFormats.empty() ? nullptr : formats.colorFormats.data();
    const vk::Format depthFormat = formats.depthFormat.value_or(vk::Format::eUndefined);
    vk::CommandBufferInheritanceRenderingInfo renderingInheritance{};
    renderingInheritance.rasterizationSamples = rasterSamples;
    renderingInheritance.colorAttachmentCount = static_cast<uint32_t>(formats.colorFormats.size());
    renderingInheritance.pColorAttachmentFormats = colorFormatsPtr;
    renderingInheritance.depthAttachmentFormat = depthFormat;
    // Atlas uses depth-only dynamic rendering segments (pStencilAttachment == nullptr).
    // Keep stencilAttachmentFormat UNDEFINED to match vkCmdBeginRendering.
    renderingInheritance.stencilAttachmentFormat = vk::Format::eUndefined;

    vk::CommandBufferInheritanceInfo inheritance{};
    inheritance.pNext = &renderingInheritance;

    ZVulkanSecondaryBuildInfo secondaryInfo{};
    secondaryInfo.device = &m_backend.device().context().device();
    secondaryInfo.commandPool = m_backend.device().context().commandPool();
    secondaryInfo.inheritance = inheritance;

    replacement.commandBuffer = buildStaticSecondary(secondaryInfo, [&](vk::raii::CommandBuffer& secondaryCmd) {
      ZVulkanPipelineCommandRecorder secondaryRecorder(secondaryCmd);
      secondaryRecorder.recordGraphicsDraw(drawSpec);
    });
    replacement.recorded = true;

    if (itCache != m_secondaryCache.end()) {
      m_backend.retireDrawSecondaryCommandBuffer(cacheKey.frameKey, std::move(itCache->second.commandBuffer));
    }
    auto entryIt = m_secondaryCache.insert_or_assign(cacheKey, std::move(replacement)).first;
    SecondaryCacheEntry& entry = entryIt->second;

    m_backend.notifyDrawSecondaryCacheExecute(entry.signature.pipeline);
    cmd.executeCommands({static_cast<vk::CommandBuffer>(entry.commandBuffer)});
    return;
  }

  ZVulkanPipelineCommandRecorder recorder(cmd);
  if (!ddpHook || !m_backend.ddpIndirectCountEnabled()) {
    recorder.recordGraphicsDraw(drawSpec);
    return;
  }

  CHECK_NE(payload.streamKey, 0u) << "Ellipsoid DDP: missing stream key";
  const auto [it, inserted] =
    m_ddpArgsByStream.try_emplace(DDPStreamKey{payload.streamKey, payload.streamSegmentOrdinal});
  auto& ddp = it->second;
  if (inserted) {
    ddp.slot = m_backend.stageDDPArgs(vk::DrawIndirectCommand{.vertexCount = drawSpec.vertexCount,
                                                              .instanceCount = drawSpec.instanceCount,
                                                              .firstVertex = drawSpec.firstVertex,
                                                              .firstInstance = drawSpec.firstInstance});
    ddp.instanceCount = drawSpec.instanceCount;
  }
  CHECK_EQ(ddp.instanceCount, drawSpec.instanceCount);
  // The upload is flushed after this raster pass. A submission beginning
  // mid-peel must draw directly until its new argument slot is ready.
  if (inserted || shaderHook == Z3DRendererBase::ShaderHookType::DualDepthPeelingInit) {
    recorder.recordGraphicsDraw(drawSpec);
    return;
  }
  recorder.recordGraphicsDraw(drawSpec, [&](vk::raii::CommandBuffer& c) {
    const vk::Buffer count = m_backend.ddpIndirectCountBuffer();
    CHECK(ddp.slot.buffer && count) << "Ellipsoid DDP peel: missing indirect buffer";
    c.drawIndirectCount(ddp.slot.buffer, ddp.slot.offset, count, 0, 1, sizeof(vk::DrawIndirectCommand));
  });
}

// Lighting UBO is shared per frame; no per-batch update required.

void ZVulkanEllipsoidPipelineContext::updateTransformUBO(Z3DRendererBase& renderer,
                                                         const RenderBatch& batch,
                                                         const EllipsoidPayload& payload,
                                                         bool pickingPass)
{
  CHECK(batch.shaderHook.captured) << "Ellipsoid batch missing shader hook snapshot";
  (void)renderer;
  CHECK(payload.paramsCaptured) << "Ellipsoid payload missing params";

  // Frame transforms are shared per eye and updated once per submission in beginRender().
  m_dynFrameTransformsOffset = m_backend.frameTransformsOffset(batch.eye);

  ObjectTransformsUBOStd140 transforms{};
  transforms.pos_transform = payload.params.coordTransform;
  // Ellipsoid shaders do not consume the normal matrix; keep identity.
  transforms.pos_transform_normal_matrix = encodeMat3ToStd140(glm::mat3(1.0f));
  transforms.parameters = glm::vec4(payload.params.sizeScale, 0.0f, 0.0f, 0.0f);
  vulkan::applyBatchClipPlanesToTransforms(batch, transforms);

  MaterialUBOStd140 material{};
  material.material_ambient = payload.params.materialAmbient;
  material.material_specular = payload.params.materialSpecular;
  material.material_shininess = payload.params.materialShininess;
  material.alpha = pickingPass ? 1.0f : payload.params.opacity;
  material.use_custom_color = 0;
  material.custom_color = glm::vec4(1.0f);

  if (pickingPass) {
    material.material_specular = glm::vec4(0.0f);
    material.material_shininess = 0.0f;
  }

  void* frameKey = m_backend.activeFrameKey();
  CHECK(frameKey != nullptr) << "Ellipsoid updateTransformUBO called without an active Vulkan frame-slot key";
  if (payload.streamKey != 0) {
    const uint64_t cacheGeneration = m_backend.activeUniformCacheGeneration();
    FrameUboCache& frameCache = m_uboCacheByFrameKey[frameKey];
    auto& entries = frameCache.byStream[payload.streamKey];
    UboCacheEntry* reusableEntry = nullptr;

    for (auto& cached : entries) {
      if (cached.pickingPass != pickingPass) {
        continue;
      }

      if (cached.params == payload.params && clipPlanesEqual(cached.clipPlanes, batch.clipPlanes)) {
        cached.lastUniformCacheGeneration = cacheGeneration;
        m_dynObjectTransformsOffset = cached.objectTransformsOffset;
        m_dynMaterialOffset = cached.materialOffset;
        return;
      }

      if (cached.lastUniformCacheGeneration != cacheGeneration && reusableEntry == nullptr) {
        reusableEntry = &cached;
      }
    }

    if (reusableEntry != nullptr) {
      std::memcpy(
        m_backend.persistentUniformMappedAt(reusableEntry->objectTransformsOffset, sizeof(ObjectTransformsUBOStd140)),
        &transforms,
        sizeof(transforms));
      std::memcpy(m_backend.persistentUniformMappedAt(reusableEntry->materialOffset, sizeof(MaterialUBOStd140)),
                  &material,
                  sizeof(material));

      reusableEntry->params = payload.params;
      reusableEntry->clipPlanes = batch.clipPlanes;
      reusableEntry->lastUniformCacheGeneration = cacheGeneration;
      m_dynObjectTransformsOffset = reusableEntry->objectTransformsOffset;
      m_dynMaterialOffset = reusableEntry->materialOffset;
      return;
    }

    auto transformsSlice = m_backend.suballocatePersistentUniformFor<ObjectTransformsUBOStd140>(payload);
    std::memcpy(transformsSlice.mapped, &transforms, sizeof(transforms));
    m_dynObjectTransformsOffset = transformsSlice.offset;

    auto materialSlice = m_backend.suballocatePersistentUniformFor<MaterialUBOStd140>(payload);
    std::memcpy(materialSlice.mapped, &material, sizeof(material));
    m_dynMaterialOffset = materialSlice.offset;

    UboCacheEntry entry{};
    entry.pickingPass = pickingPass;
    entry.params = payload.params;
    entry.clipPlanes = batch.clipPlanes;
    entry.objectTransformsOffset = transformsSlice.offset;
    entry.materialOffset = materialSlice.offset;
    entry.lastUniformCacheGeneration = cacheGeneration;
    entries.push_back(std::move(entry));
    return;
  }

  // Fallback (should be rare): no stream key, so we cannot assign a stable slice.
  auto transformsSlice = m_backend.suballocatePersistentUniformFor<ObjectTransformsUBOStd140>(payload);
  std::memcpy(transformsSlice.mapped, &transforms, sizeof(transforms));
  m_dynObjectTransformsOffset = transformsSlice.offset;

  auto materialSlice = m_backend.suballocatePersistentUniformFor<MaterialUBOStd140>(payload);
  std::memcpy(materialSlice.mapped, &material, sizeof(material));
  m_dynMaterialOffset = materialSlice.offset;
}

ZVulkanEllipsoidPipelineContext::PipelineInstance&
ZVulkanEllipsoidPipelineContext::ensurePipeline(const PipelineKey& key, const vulkan::AttachmentFormats& formats)
{
  auto it = m_pipelineCache.find(key);
  if (it != m_pipelineCache.end()) {
    return it->second;
  }

  auto& device = m_backend.device();

  PipelineInstance instance;

  auto selectFragmentShader = [](Z3DRendererBase::ShaderHookType hook) -> QString {
    switch (hook) {
      case Z3DRendererBase::ShaderHookType::DualDepthPeelingInit:
        return QStringLiteral("dual_peeling_init_ellipsoid.frag.spv");
      case Z3DRendererBase::ShaderHookType::DualDepthPeelingPeel:
        return QStringLiteral("dual_peeling_peel_ellipsoid.frag.spv");
      case Z3DRendererBase::ShaderHookType::PerPixelFragmentListCount:
        return QStringLiteral("ppll_count_ellipsoid.frag.spv");
      case Z3DRendererBase::ShaderHookType::PerPixelFragmentListStore:
        return QStringLiteral("ppll_store_ellipsoid.frag.spv");
      case Z3DRendererBase::ShaderHookType::WeightedAverageInit:
        return QStringLiteral("wavg_init_ellipsoid.frag.spv");
      case Z3DRendererBase::ShaderHookType::WeightedBlendedInit:
        return QStringLiteral("wblended_init_ellipsoid.frag.spv");
      case Z3DRendererBase::ShaderHookType::Normal:
      default:
        return QStringLiteral("ellipsoid.frag.spv");
    }
  };

  instance.shader =
    std::make_unique<ZVulkanShader>(device,
                                    ZVulkanShader::spirvResourcePath(QStringLiteral("ellipsoid.vert.spv")),
                                    ZVulkanShader::spirvResourcePath(selectFragmentShader(key.shaderHookType)),
                                    std::nullopt);

  vulkan::specializeGeometry(*instance.shader,
                             key.fogMode,
                             {
                               {60, key.dynamicMaterial ? 1u : 0u}
  });

  std::array<vk::VertexInputBindingDescription, kStreamCount> bindings{};
  std::array<vk::VertexInputAttributeDescription, kStreamCount> attributes{};
  for (uint32_t i = 0; i < kStreamCount; ++i) {
    bindings[i] = vk::VertexInputBindingDescription{.binding = i,
                                                    .stride = sizeof(glm::vec4),
                                                    .inputRate = vk::VertexInputRate::eInstance};
    attributes[i] = vk::VertexInputAttributeDescription{.location = i,
                                                        .binding = i,
                                                        .format = vk::Format::eR32G32B32A32Sfloat,
                                                        .offset = 0};
  }
  vk::PipelineVertexInputStateCreateInfo vertexInput{.vertexBindingDescriptionCount = kStreamCount,
                                                     .pVertexBindingDescriptions = bindings.data(),
                                                     .vertexAttributeDescriptionCount = kStreamCount,
                                                     .pVertexAttributeDescriptions = attributes.data()};
  instance.pipeline = device.createPipeline(*instance.shader, vertexInput, vk::PrimitiveTopology::eTriangleStrip);
  const vk::DescriptorSetLayout bindlessLayout = m_backend.bindlessSampledImageDescriptorSetLayout();
  CHECK(bindlessLayout) << "Ellipsoid pipeline missing bindless descriptor set layout";
  const vk::DescriptorSetLayout lightingLayout = m_backend.lightingDescriptorSetLayout();
  CHECK(lightingLayout) << "Ellipsoid pipeline missing lighting descriptor set layout";
  const vk::DescriptorSetLayout transformsLayout = m_backend.transformDescriptorSetLayout();
  CHECK(transformsLayout) << "Ellipsoid pipeline missing transforms descriptor set layout";
  const vk::DescriptorSetLayout oitLayout = m_backend.oitDescriptorSetLayout();
  CHECK(oitLayout) << "Ellipsoid pipeline missing OIT descriptor set layout";
  std::vector<vk::DescriptorSetLayout> layouts{bindlessLayout, lightingLayout, transformsLayout, oitLayout};
  instance.pipeline->setAttachmentFormats(formats.colorFormats, formats.depthFormat);
  instance.pipeline->setDescriptorSetLayouts(layouts);
  instance.pipeline->setCullMode(vk::CullModeFlagBits::eNone);
  instance.pipeline->setFrontFace(vk::FrontFace::eCounterClockwise);

  // Dual-depth-peeling peel shader consumes bindless blender indices via push constants.
  vk::PushConstantRange pcRange{.stageFlags = vk::ShaderStageFlagBits::eFragment,
                                .offset = 0,
                                .size = static_cast<uint32_t>(sizeof(DDPPeelPushConstants))};
  instance.pipeline->setPushConstantRanges({pcRange});

  vk::PipelineColorBlendAttachmentState baseBlend{};
  baseBlend.colorWriteMask = vk::ColorComponentFlagBits::eR | vk::ColorComponentFlagBits::eG |
                             vk::ColorComponentFlagBits::eB | vk::ColorComponentFlagBits::eA;
  baseBlend.blendEnable = VK_FALSE;

  switch (key.shaderHookType) {
    case Z3DRendererBase::ShaderHookType::PerPixelFragmentListCount:
    case Z3DRendererBase::ShaderHookType::PerPixelFragmentListStore:
      // Exact OIT PPLL: depth test against opaque depth, but do not write depth.
      instance.pipeline->setDepthTestEnable(true);
      instance.pipeline->setDepthWriteEnable(false);
      break;
    case Z3DRendererBase::ShaderHookType::WeightedAverageInit: {
      std::vector<vk::PipelineColorBlendAttachmentState> attachments(formats.colorFormats.size(), baseBlend);
      for (auto& attachment : attachments) {
        attachment.blendEnable = VK_TRUE;
        attachment.srcColorBlendFactor = vk::BlendFactor::eOne;
        attachment.dstColorBlendFactor = vk::BlendFactor::eOne;
        attachment.colorBlendOp = vk::BlendOp::eAdd;
        attachment.srcAlphaBlendFactor = vk::BlendFactor::eOne;
        attachment.dstAlphaBlendFactor = vk::BlendFactor::eOne;
        attachment.alphaBlendOp = vk::BlendOp::eAdd;
      }
      instance.pipeline->setColorBlendAttachments(std::move(attachments));
      // Match GL WA init: depth-test against the (loaded) opaque depth buffer
      // when a depth attachment is present, but do not write depth.
      instance.pipeline->setDepthTestEnable(key.depthFormat.has_value());
      instance.pipeline->setDepthWriteEnable(false);
      break;
    }
    case Z3DRendererBase::ShaderHookType::WeightedBlendedInit: {
      if (!formats.colorFormats.empty()) {
        std::vector<vk::PipelineColorBlendAttachmentState> attachments;
        attachments.reserve(formats.colorFormats.size());
        for (size_t i = 0; i < formats.colorFormats.size(); ++i) {
          auto state = baseBlend;
          state.blendEnable = VK_TRUE;
          if (i == 0) {
            state.srcColorBlendFactor = vk::BlendFactor::eOne;
            state.dstColorBlendFactor = vk::BlendFactor::eOne;
            state.srcAlphaBlendFactor = vk::BlendFactor::eOne;
            state.dstAlphaBlendFactor = vk::BlendFactor::eOne;
          } else {
            state.srcColorBlendFactor = vk::BlendFactor::eZero;
            state.dstColorBlendFactor = vk::BlendFactor::eOneMinusSrcColor;
            state.srcAlphaBlendFactor = vk::BlendFactor::eZero;
            state.dstAlphaBlendFactor = vk::BlendFactor::eOneMinusSrcColor;
          }
          state.colorBlendOp = vk::BlendOp::eAdd;
          state.alphaBlendOp = vk::BlendOp::eAdd;
          attachments.push_back(state);
        }
        instance.pipeline->setColorBlendAttachments(std::move(attachments));
      }
      instance.pipeline->setDepthTestEnable(true);
      instance.pipeline->setDepthWriteEnable(false);
      break;
    }
    case Z3DRendererBase::ShaderHookType::DualDepthPeelingInit:
    case Z3DRendererBase::ShaderHookType::DualDepthPeelingPeel: {
      std::vector<vk::PipelineColorBlendAttachmentState> attachments;
      attachments.reserve(formats.colorFormats.size());
      for (size_t i = 0; i < formats.colorFormats.size(); ++i) {
        auto state = baseBlend;
        if (i == 0 || i == 3) {
          state.blendEnable = VK_TRUE;
          state.srcColorBlendFactor = vk::BlendFactor::eOne;
          state.dstColorBlendFactor = vk::BlendFactor::eOne;
          state.colorBlendOp = vk::BlendOp::eMax;
          state.srcAlphaBlendFactor = vk::BlendFactor::eOne;
          state.dstAlphaBlendFactor = vk::BlendFactor::eOne;
          state.alphaBlendOp = vk::BlendOp::eMax;
        } else if (i == 1 || i == 4) {
          state.blendEnable = VK_TRUE;
          state.srcColorBlendFactor = vk::BlendFactor::eOne;
          state.dstColorBlendFactor = vk::BlendFactor::eOne;
          state.colorBlendOp = vk::BlendOp::eMax;
          state.srcAlphaBlendFactor = vk::BlendFactor::eOne;
          state.dstAlphaBlendFactor = vk::BlendFactor::eOne;
          state.alphaBlendOp = vk::BlendOp::eMax;
        } else if (i == 2 || i == 5) {
          state.blendEnable = VK_TRUE;
          state.srcColorBlendFactor = vk::BlendFactor::eOne;
          state.dstColorBlendFactor = vk::BlendFactor::eOne;
          // Match GL DDP peel: back-temp uses MAX blending (one fragment per pixel).
          state.colorBlendOp = vk::BlendOp::eMax;
          state.srcAlphaBlendFactor = vk::BlendFactor::eOne;
          state.dstAlphaBlendFactor = vk::BlendFactor::eOne;
          state.alphaBlendOp = vk::BlendOp::eMax;
        } else {
          state.blendEnable = VK_FALSE;
        }
        attachments.push_back(state);
      }
      instance.pipeline->setColorBlendAttachments(std::move(attachments));
      // Match GL DDP: depth-tested against the (loaded) opaque depth buffer, but do not write depth.
      instance.pipeline->setDepthTestEnable(true);
      instance.pipeline->setDepthWriteEnable(false);
      break;
    }
    default:
      break;
  }

  instance.pipeline->create();

  auto [inserted, _] = m_pipelineCache.insert({key, std::move(instance)});
  return inserted->second;
}

ZVulkanEllipsoidPipelineContext::VertexStreams
ZVulkanEllipsoidPipelineContext::uploadGeometry(const EllipsoidPayload& payload)
{
  // record() checked that the draw's uint32_t instance count matches the span.
  const auto count = static_cast<uint32_t>(payload.centers.size());
  const size_t bytes = payload.centers.size_bytes();
  const bool dynamicSpecular = !payload.pickingPass && payload.useDynamicMaterial;
  const auto colors = payload.pickingPass ? payload.pickingColors : payload.colors;
  CHECK_EQ(payload.axis1.size(), count);
  CHECK_EQ(payload.axis2.size(), count);
  CHECK_EQ(payload.axis3.size(), count);
  CHECK_EQ(colors.size(), count);
  if (dynamicSpecular) {
    CHECK_EQ(payload.specularAndShininess.size(), count);
  }

  const GeometryCacheKey geometryKey{payload.streamKey, payload.streamSegmentOrdinal};
  const AppearanceCacheKey appearanceKey{payload.streamKey,
                                         payload.streamSegmentOrdinal,
                                         payload.pickingPass,
                                         dynamicSpecular};
  VertexStreams streams;
  auto bind = [&](size_t binding, const auto& slice) {
    CHECK(slice.buffer);
    streams.buffers[binding] = slice.buffer;
    streams.offsets[binding] = slice.offset;
  };
  auto bindGeometry = [&](const auto& axis1, const auto& axis2, const auto& axis3, const auto& center) {
    bind(0, axis1);
    bind(1, axis2);
    bind(2, axis3);
    bind(3, center);
  };
  auto bindAppearance = [&](const auto& color, const auto& specular) {
    bind(4, color);
    // The shader ignores this binding for a uniform material and during picking.
    bind(5, dynamicSpecular ? specular : color);
  };

  const bool cacheable = payload.streamKey != 0;
  const bool geometryPending = cacheable && m_geometryStreamCache.hasPendingCopy(geometryKey);
  const bool appearancePending = cacheable && m_appearanceStreamCache.hasPendingCopy(appearanceKey);
  const auto geometryMatches = [&](const auto& entry) {
    return entry.instanceCount == count && entry.transformGen == payload.transformGen;
  };
  const auto appearanceMatches = [&](const auto& entry) {
    const bool colorSame =
      payload.pickingPass ? entry.pickingColorsGen == payload.pickingColorsGen : entry.colorsGen == payload.colorsGen;
    return entry.instanceCount == count && colorSame && (!dynamicSpecular || entry.specularGen == payload.specularGen);
  };

  // Pin either half before allocating its counterpart. A reservation or
  // promotion may otherwise reclaim slices already chosen for this draw.
  if (geometryPending) {
    const auto* pending = m_geometryStreamCache.findPendingUpload(geometryKey);
    if (pending && geometryMatches(*pending)) {
      bindGeometry(pending->axis1, pending->axis2, pending->axis3, pending->center);
    }
  } else if (cacheable) {
    if (auto* entry = m_geometryStreamCache.findEntry(geometryKey);
        entry && entry->promoted && geometryMatches(*entry)) {
      bindGeometry(entry->vbAxis1, entry->vbAxis2, entry->vbAxis3, entry->vbCenter);
      vulkan::pinStaticSlicesForActiveSubmission(m_backend,
                                                 {&entry->vbAxis1, &entry->vbAxis2, &entry->vbAxis3, &entry->vbCenter});
      entry->usedStaticOnce = true;
      touchStaticStream(payload.streamKey);
    }
  }
  if (appearancePending) {
    const auto* pending = m_appearanceStreamCache.findPendingUpload(appearanceKey);
    if (pending && appearanceMatches(*pending)) {
      bindAppearance(pending->color, pending->specular);
    }
  } else if (cacheable) {
    if (auto* entry = m_appearanceStreamCache.findEntry(appearanceKey);
        entry && entry->promoted && appearanceMatches(*entry)) {
      bindAppearance(entry->vbColor, entry->vbSpecular);
      vulkan::pinStaticSlicesForActiveSubmission(m_backend, {&entry->vbColor, &entry->vbSpecular});
      entry->usedStaticOnce = true;
      touchStaticStream(payload.streamKey);
    }
  }

  const bool needGeometryUpload = !streams.buffers[0];
  const bool needAppearanceUpload = !streams.buffers[4];
  if (!needGeometryUpload && !needAppearanceUpload) {
    streams.allStatic = !geometryPending && !appearancePending;
    return streams;
  }

  const size_t geometryBytes = needGeometryUpload ? bytes : 0u;
  const size_t colorBytes = needAppearanceUpload ? bytes : 0u;
  const size_t specularBytes = dynamicSpecular ? colorBytes : 0u;
  constexpr size_t alignment = alignof(glm::vec4);
  m_backend.reserveUploadSlices({
    {geometryBytes, alignment},
    {geometryBytes, alignment},
    {geometryBytes, alignment},
    {geometryBytes, alignment},
    {colorBytes,    alignment},
    {specularBytes, alignment}
  });

  const auto upload = [&](std::span<const glm::vec4> data) {
    auto slice = m_backend.suballocateUpload(bytes, alignment);
    CHECK(slice.buffer && slice.mapped);
    std::memcpy(slice.mapped, data.data(), bytes);
    return slice;
  };
  PendingGeometryUploadBinding geometry{};
  PendingAppearanceUploadBinding appearance{};
  if (needGeometryUpload) {
    geometry.axis1 = upload(payload.axis1);
    geometry.axis2 = upload(payload.axis2);
    geometry.axis3 = upload(payload.axis3);
    geometry.center = upload(payload.centers);
    geometry.instanceCount = count;
    geometry.transformGen = payload.transformGen;
    bindGeometry(geometry.axis1, geometry.axis2, geometry.axis3, geometry.center);
  }
  if (needAppearanceUpload) {
    appearance.color = upload(colors);
    if (dynamicSpecular) {
      appearance.specular = upload(payload.specularAndShininess);
    }
    appearance.instanceCount = count;
    appearance.colorsGen = payload.colorsGen;
    appearance.pickingColorsGen = payload.pickingColorsGen;
    appearance.specularGen = payload.specularGen;
    bindAppearance(appearance.color, appearance.specular);
  }
  if (!cacheable) {
    return streams;
  }

  const auto updateGuard = m_streamUsageTracker.protectDuringUpdate(payload.streamKey);
  constexpr int kPromotionThreshold = 2;
  // A later draw may use another upload while the first copy is pending.
  // Only a scheduled copy may change the generations associated with a static slice.
  if (needGeometryUpload && geometryPending) {
    m_geometryStreamCache.rememberPendingUploadBinding(geometryKey, geometry);
  } else if (needGeometryUpload) {
    auto [entry, inserted] = m_geometryStreamCache.tryEmplaceEntry(geometryKey);
    const bool resized = entry.promoted && entry.instanceCount != count;
    entry.unchangedFrames = !inserted && geometryMatches(entry) ? entry.unchangedFrames + 1 : 0;
    if (resized || (entry.promoted && !entry.usedStaticOnce)) {
      vulkan::releaseStaticSlices(m_backend, {&entry.vbAxis1, &entry.vbAxis2, &entry.vbAxis3, &entry.vbCenter});
      entry.promoted = false;
      entry.usedStaticOnce = false;
      entry.unchangedFrames = 0;
    }

    size_t stagedBytes = 0;
    if (entry.promoted) {
      // setData replaces all four transform columns together.
      CHECK_NE(entry.transformGen, payload.transformGen);
      m_backend.scheduleStaticCopy(entry.vbAxis1.buffer, entry.vbAxis1.offset, geometry.axis1, false);
      m_backend.scheduleStaticCopy(entry.vbAxis2.buffer, entry.vbAxis2.offset, geometry.axis2, false);
      m_backend.scheduleStaticCopy(entry.vbAxis3.buffer, entry.vbAxis3.offset, geometry.axis3, false);
      m_backend.scheduleStaticCopy(entry.vbCenter.buffer, entry.vbCenter.offset, geometry.center, false);
      stagedBytes = 4 * bytes;
    } else if (inserted || resized || entry.unchangedFrames >= kPromotionThreshold) {
      entry.promoted =
        vulkan::allocateAndScheduleStaticCopies(m_backend,
                                                {
                                                  {&entry.vbAxis1,  &geometry.axis1,  bytes, alignment, false},
                                                  {&entry.vbAxis2,  &geometry.axis2,  bytes, alignment, false},
                                                  {&entry.vbAxis3,  &geometry.axis3,  bytes, alignment, false},
                                                  {&entry.vbCenter, &geometry.center, bytes, alignment, false},
      },
                                                &stagedBytes);
    }
    if (entry.promoted) {
      CHECK_GT(stagedBytes, 0u);
      m_backend.addEllipsoidBytesStaged(stagedBytes);
      touchStaticStream(payload.streamKey);
      m_geometryStreamCache.markPendingCopy(geometryKey);
      m_geometryStreamCache.rememberPendingUploadBinding(geometryKey, geometry);
    }
    entry.instanceCount = count;
    entry.transformGen = payload.transformGen;
  }

  if (needAppearanceUpload && appearancePending) {
    m_appearanceStreamCache.rememberPendingUploadBinding(appearanceKey, appearance);
  } else if (needAppearanceUpload) {
    auto [entry, inserted] = m_appearanceStreamCache.tryEmplaceEntry(appearanceKey);
    const bool resized = entry.promoted && entry.instanceCount != count;
    entry.unchangedFrames = !inserted && appearanceMatches(entry) ? entry.unchangedFrames + 1 : 0;
    if (resized || (entry.promoted && !entry.usedStaticOnce)) {
      vulkan::releaseStaticSlices(m_backend, {&entry.vbColor, &entry.vbSpecular});
      entry.promoted = false;
      entry.usedStaticOnce = false;
      entry.unchangedFrames = 0;
    }

    size_t stagedBytes = 0;
    if (entry.promoted) {
      const bool colorChanged =
        payload.pickingPass ? entry.pickingColorsGen != payload.pickingColorsGen : entry.colorsGen != payload.colorsGen;
      if (colorChanged) {
        m_backend.scheduleStaticCopy(entry.vbColor.buffer, entry.vbColor.offset, appearance.color, false);
        stagedBytes += bytes;
      }
      if (dynamicSpecular && entry.specularGen != payload.specularGen) {
        m_backend.scheduleStaticCopy(entry.vbSpecular.buffer, entry.vbSpecular.offset, appearance.specular, false);
        stagedBytes += bytes;
      }
    } else if (inserted || resized || entry.unchangedFrames >= kPromotionThreshold) {
      entry.promoted = vulkan::allocateAndScheduleStaticCopies(
        m_backend,
        {
          {&entry.vbColor,    &appearance.color,    bytes,         alignment, false},
          {&entry.vbSpecular, &appearance.specular, specularBytes, alignment, false},
      },
        &stagedBytes);
    }
    if (entry.promoted) {
      CHECK_GT(stagedBytes, 0u);
      m_backend.addEllipsoidBytesStaged(stagedBytes);
      touchStaticStream(payload.streamKey);
      m_appearanceStreamCache.markPendingCopy(appearanceKey);
      m_appearanceStreamCache.rememberPendingUploadBinding(appearanceKey, appearance);
    }
    entry.instanceCount = count;
    entry.colorsGen = payload.colorsGen;
    entry.pickingColorsGen = payload.pickingColorsGen;
    entry.specularGen = payload.specularGen;
  }
  return streams;
}

} // namespace nim
