#include "zvulkanrenderconversions.h"

#include "z3drendererstates.h"
#include "zlog.h"
#include "zvulkanshader.h"
#include "zvulkandevice.h"
#include "zvulkanbuffer.h"
#include "zvulkantexture.h"

#include <algorithm>
#include <cstring>

namespace nim {

std::string_view blockIdCompactionMethodName(VulkanBlockIdCompactionMethod method)
{
  switch (method) {
    case VulkanBlockIdCompactionMethod::AppendStorageParallelFlush:
      return "append_storage_parallel_flush";
    case VulkanBlockIdCompactionMethod::AppendStorageParallelFlushGpuUnique:
      return "append_storage_parallel_flush_gpu_unique";
    case VulkanBlockIdCompactionMethod::AppendSampledParallelFlush:
      return "append_sampled_parallel_flush";
    case VulkanBlockIdCompactionMethod::DenseBitsetReadback:
      return "dense_bitset_readback";
    case VulkanBlockIdCompactionMethod::DenseBitsetFlagsReadback:
      return "dense_bitset_flags_readback";
  }
  CHECK(false) << "Unknown VulkanBlockIdCompactionMethod";
  return "<unknown>";
}

QString blockIdCompactionShaderFile(VulkanBlockIdCompactionMethod method, vk::Format format)
{
  CHECK(format == vk::Format::eR32Uint || format == vk::Format::eR32G32B32A32Uint);
  const auto prefix = format == vk::Format::eR32Uint ? QStringLiteral("r32_") : QString{};
  switch (method) {
    case VulkanBlockIdCompactionMethod::AppendStorageParallelFlush:
      return prefix + QStringLiteral("block_id_compact_storage_append_parallel_flush.comp.spv");
    case VulkanBlockIdCompactionMethod::AppendStorageParallelFlushGpuUnique:
      return prefix + QStringLiteral("block_id_compact_storage_append_parallel_flush_gpu_unique_mark.comp.spv");
    case VulkanBlockIdCompactionMethod::AppendSampledParallelFlush:
      return prefix + QStringLiteral("block_id_compact_append_parallel_flush.comp.spv");
    case VulkanBlockIdCompactionMethod::DenseBitsetReadback:
      return prefix + QStringLiteral("block_id_compact_dense_bitset_storage.comp.spv");
    case VulkanBlockIdCompactionMethod::DenseBitsetFlagsReadback:
      return prefix + QStringLiteral("block_id_compact_dense_bitset_flags_storage.comp.spv");
  }
  CHECK(false) << "Unknown VulkanBlockIdCompactionMethod";
  return {};
}

VulkanBlockIdCompactionInputKind blockIdCompactionInputKind(VulkanBlockIdCompactionMethod method)
{
  switch (method) {
    case VulkanBlockIdCompactionMethod::AppendStorageParallelFlush:
    case VulkanBlockIdCompactionMethod::AppendStorageParallelFlushGpuUnique:
    case VulkanBlockIdCompactionMethod::DenseBitsetReadback:
    case VulkanBlockIdCompactionMethod::DenseBitsetFlagsReadback:
      return VulkanBlockIdCompactionInputKind::StorageImage;
    case VulkanBlockIdCompactionMethod::AppendSampledParallelFlush:
      return VulkanBlockIdCompactionInputKind::SampledImage;
  }
  CHECK(false) << "Unknown VulkanBlockIdCompactionMethod";
  return VulkanBlockIdCompactionInputKind::StorageImage;
}

bool blockIdCompactionMethodUsesStorage(VulkanBlockIdCompactionMethod method)
{
  return blockIdCompactionInputKind(method) == VulkanBlockIdCompactionInputKind::StorageImage;
}

bool blockIdCompactionMethodUsesSampled(VulkanBlockIdCompactionMethod method)
{
  return blockIdCompactionInputKind(method) == VulkanBlockIdCompactionInputKind::SampledImage;
}

bool blockIdCompactionMethodIsDense(VulkanBlockIdCompactionMethod method)
{
  return method == VulkanBlockIdCompactionMethod::DenseBitsetReadback ||
         method == VulkanBlockIdCompactionMethod::DenseBitsetFlagsReadback;
}

} // namespace nim

namespace nim::vulkan {

FogMode geometryFogMode(FogMode sceneFog, ShaderHookType hook, bool litColor)
{
  // Keep pipelines that never output fogged color reusable across fog changes.
  if (!litColor || hook == ShaderHookType::DualDepthPeelingInit || hook == ShaderHookType::PerPixelFragmentListCount) {
    return FogMode::None;
  }
  return sceneFog;
}

void specializeGeometry(ZVulkanShader& shader,
                        FogMode fog,
                        std::initializer_list<std::pair<uint32_t, uint32_t>> constants,
                        bool specializeVertex)
{
  std::vector<vk::SpecializationMapEntry> entries;
  std::vector<uint8_t> data;
  entries.reserve(constants.size() + 3);
  data.reserve((constants.size() + 3) * sizeof(uint32_t));
  auto append = [&](uint32_t id, uint32_t value) {
    const auto offset = static_cast<uint32_t>(data.size());
    entries.push_back({.constantID = id, .offset = offset, .size = sizeof(value)});
    data.resize(offset + sizeof(value));
    std::memcpy(data.data() + offset, &value, sizeof(value));
  };
  for (const auto& [id, value] : constants) {
    append(id, value);
  }
  if (specializeVertex) {
    shader.setSpecializationConstants(vk::ShaderStageFlagBits::eVertex, entries, data);
  }
  // setSpecializationConstants replaces the entire map for one stage.
  append(20, fog == FogMode::Linear);
  append(21, fog == FogMode::Exponential);
  append(22, fog == FogMode::ExponentialSquared);
  shader.setSpecializationConstants(vk::ShaderStageFlagBits::eFragment, entries, data);
}

namespace {

vk::BlendFactor toVkBlendFactor(BlendFactor factor)
{
  switch (factor) {
    case BlendFactor::One:
      return vk::BlendFactor::eOne;
    case BlendFactor::Zero:
      return vk::BlendFactor::eZero;
    case BlendFactor::SrcAlpha:
      return vk::BlendFactor::eSrcAlpha;
    case BlendFactor::OneMinusSrcAlpha:
      return vk::BlendFactor::eOneMinusSrcAlpha;
    case BlendFactor::DstAlpha:
      return vk::BlendFactor::eDstAlpha;
    case BlendFactor::OneMinusDstAlpha:
      return vk::BlendFactor::eOneMinusDstAlpha;
  }
  return vk::BlendFactor::eOne;
}

vk::BlendOp toVkBlendOp(BlendOp op)
{
  switch (op) {
    case BlendOp::Add:
      return vk::BlendOp::eAdd;
    case BlendOp::Subtract:
      return vk::BlendOp::eSubtract;
    case BlendOp::ReverseSubtract:
      return vk::BlendOp::eReverseSubtract;
  }
  return vk::BlendOp::eAdd;
}

} // namespace

ZVulkanTexture&
textureFromHandle(const AttachmentHandle& handle, ZVulkanDevice& device, std::string_view usageDescription)
{
  CHECK(handle.valid()) << usageDescription << " requires a valid attachment handle";
  CHECK(handle.backend == RenderBackend::Vulkan) << usageDescription << " requires a Vulkan attachment handle";

  auto* texture = reinterpret_cast<ZVulkanTexture*>(handle.id);
  CHECK(texture != nullptr) << usageDescription << " provided a null Vulkan texture handle";
  CHECK(&texture->ownerDevice() == &device)
    << usageDescription << " references a texture from a different Vulkan device";
  return *texture;
}

ZVulkanTexture&
textureFromHandle(const SampledImageHandle& handle, ZVulkanDevice& device, std::string_view usageDescription)
{
  CHECK(handle.valid()) << usageDescription << " requires a valid sampled-image handle";
  CHECK(handle.backend == RenderBackend::Vulkan) << usageDescription << " requires a Vulkan sampled-image handle";

  auto* texture = reinterpret_cast<ZVulkanTexture*>(handle.id);
  CHECK(texture != nullptr) << usageDescription << " provided a null Vulkan texture handle";
  CHECK(&texture->ownerDevice() == &device)
    << usageDescription << " references a texture from a different Vulkan device";
  return *texture;
}

ZVulkanBuffer& bufferFromHandle(const BufferHandle& handle, ZVulkanDevice& device, std::string_view usageDescription)
{
  CHECK(handle.valid()) << usageDescription << " requires a valid buffer handle";
  CHECK(handle.backend == RenderBackend::Vulkan) << usageDescription << " requires a Vulkan buffer handle";

  auto* buffer = reinterpret_cast<ZVulkanBuffer*>(handle.id);
  CHECK(buffer != nullptr) << usageDescription << " provided a null Vulkan buffer handle";
  CHECK(&buffer->ownerDevice() == &device) << usageDescription << " references a buffer from a different Vulkan device";
  return *buffer;
}

vk::Viewport toVkViewport(const ViewportDesc& viewport)
{
  return vk::Viewport(viewport.origin.x,
                      viewport.origin.y,
                      std::max(0.0f, viewport.extent.x),
                      std::max(0.0f, viewport.extent.y),
                      viewport.minDepth,
                      viewport.maxDepth);
}

vk::Rect2D toVkScissor(const BackendPassDesc& pass)
{
  if (pass.enableScissor) {
    return vk::Rect2D({static_cast<int32_t>(pass.scissorRect.x), static_cast<int32_t>(pass.scissorRect.y)},
                      {static_cast<uint32_t>(std::max(0.0f, pass.scissorRect.z)),
                       static_cast<uint32_t>(std::max(0.0f, pass.scissorRect.w))});
  }

  return vk::Rect2D({static_cast<int32_t>(pass.viewport.origin.x), static_cast<int32_t>(pass.viewport.origin.y)},
                    {static_cast<uint32_t>(std::max(0.0f, pass.viewport.extent.x)),
                     static_cast<uint32_t>(std::max(0.0f, pass.viewport.extent.y))});
}

vk::AttachmentLoadOp toVkLoadOp(LoadOp op)
{
  switch (op) {
    case LoadOp::Clear:
      return vk::AttachmentLoadOp::eClear;
    case LoadOp::Load:
      return vk::AttachmentLoadOp::eLoad;
    case LoadOp::DontCare:
    default:
      return vk::AttachmentLoadOp::eDontCare;
  }
}

vk::AttachmentStoreOp toVkStoreOp(StoreOp op)
{
  switch (op) {
    case StoreOp::Store:
      return vk::AttachmentStoreOp::eStore;
    case StoreOp::DontCare:
    default:
      return vk::AttachmentStoreOp::eDontCare;
  }
}

AttachmentFormats extractAttachmentFormats(const RenderBatch& batch)
{
  AttachmentFormats formats;
  for (const auto& attachment : batch.pass.colorAttachments) {
    if (attachment.handle.backend != RenderBackend::Vulkan || attachment.handle.id == 0u) {
      continue;
    }
    auto* texture = reinterpret_cast<ZVulkanTexture*>(attachment.handle.id);
    if (texture != nullptr) {
      formats.colorFormats.push_back(texture->format());
    }
  }

  if (batch.pass.depthAttachment) {
    const auto& attachment = *batch.pass.depthAttachment;
    if (attachment.handle.backend == RenderBackend::Vulkan && attachment.handle.id != 0u) {
      if (auto* texture = reinterpret_cast<ZVulkanTexture*>(attachment.handle.id)) {
        formats.depthFormat = texture->format();
      }
    }
  }

  return formats;
}

vk::PrimitiveTopology toVkPrimitive(PrimitiveTopology topology)
{
  switch (topology) {
    case PrimitiveTopology::PointList:
      return vk::PrimitiveTopology::ePointList;
    case PrimitiveTopology::LineList:
      return vk::PrimitiveTopology::eLineList;
    case PrimitiveTopology::LineStrip:
      return vk::PrimitiveTopology::eLineStrip;
    case PrimitiveTopology::TriangleStrip:
      return vk::PrimitiveTopology::eTriangleStrip;
    case PrimitiveTopology::TriangleList:
    default:
      return vk::PrimitiveTopology::eTriangleList;
  }
}

vk::CullModeFlags toVkCullMode(CullMode mode)
{
  switch (mode) {
    case CullMode::Front:
      return vk::CullModeFlagBits::eFront;
    case CullMode::Back:
      return vk::CullModeFlagBits::eBack;
    case CullMode::None:
    default:
      return vk::CullModeFlagBits::eNone;
  }
}

vk::FrontFace toVkFrontFace(FrontFace frontFace)
{
  switch (frontFace) {
    case FrontFace::Clockwise:
      return vk::FrontFace::eClockwise;
    case FrontFace::CounterClockwise:
    default:
      return vk::FrontFace::eCounterClockwise;
  }
}

vk::PolygonMode toVkPolygonMode(FillMode mode)
{
  switch (mode) {
    case FillMode::Wireframe:
      return vk::PolygonMode::eLine;
    case FillMode::Solid:
    default:
      return vk::PolygonMode::eFill;
  }
}

vk::PipelineColorBlendAttachmentState toVkBlendAttachment(const BlendState& blend)
{
  vk::PipelineColorBlendAttachmentState attachment{};
  attachment.blendEnable = static_cast<vk::Bool32>(blend.enabled);
  attachment.srcColorBlendFactor = toVkBlendFactor(blend.srcColor);
  attachment.dstColorBlendFactor = toVkBlendFactor(blend.dstColor);
  attachment.colorBlendOp = toVkBlendOp(blend.colorOp);
  attachment.srcAlphaBlendFactor = toVkBlendFactor(blend.srcAlpha);
  attachment.dstAlphaBlendFactor = toVkBlendFactor(blend.dstAlpha);
  attachment.alphaBlendOp = toVkBlendOp(blend.alphaOp);
  attachment.colorWriteMask = vk::ColorComponentFlagBits::eR | vk::ColorComponentFlagBits::eG |
                              vk::ColorComponentFlagBits::eB | vk::ColorComponentFlagBits::eA;
  return attachment;
}

} // namespace nim::vulkan
