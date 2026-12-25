#pragma once

#include "z3drendercommands.h"
#include "zvulkancontext.h"
#include "zvulkanuniforms.h"
#include "zlog.h"

namespace nim {
namespace vulkan {

// Omitting the clip outputs can lose opaque mesh depth on Intel macOS.
// Query the device only on a pipeline cache miss.
inline bool requiresMeshClipDistances([[maybe_unused]] ZVulkanContext& context)
{
#if defined(__APPLE__)
  constexpr uint32_t intelVendorId = 0x8086;
  return context.physicalDevice().getProperties().vendorID == intelVendorId;
#else
  return false;
#endif
}

inline void applyBatchClipPlanesToTransforms(const RenderBatch& batch, ObjectTransformsUBOStd140& transforms)
{
  static_assert(kRenderBatchMaxClipPlanes == kVulkanMaxClipPlanes, "Clip plane limits must match across layers");

  CHECK(batch.clipPlanes.captured) << "Vulkan render batch missing captured clip plane state";
  const size_t planeCount = static_cast<size_t>(batch.clipPlanes.planeCount);
  CHECK(planeCount <= kVulkanMaxClipPlanes)
    << "Vulkan clip plane overflow: planes=" << planeCount << " max=" << kVulkanMaxClipPlanes;

  transforms.clip_params = glm::ivec4(batch.clipPlanes.enabled ? 1 : 0, static_cast<int>(planeCount), 0, 0);
  for (size_t i = 0; i < planeCount; ++i) {
    transforms.clip_planes[i] = batch.clipPlanes.planes[i];
  }
}

} // namespace vulkan
} // namespace nim
