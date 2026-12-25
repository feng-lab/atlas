#pragma once

#include "z3drendercommands.h"
#include "zvulkancontext.h"
#include "zvulkanuniforms.h"
#include "zlog.h"

namespace nim {
namespace vulkan {

// Sphere and cone proxies share one vertex program across DDP init/peel
// and PPLL count/store. Both stages of each pass must agree on the interface.
inline bool canOmitSphereAndConeClipDistances(ShaderHookType hook, const ClipPlanesState& planes)
{
  const bool peeling = hook == ShaderHookType::DualDepthPeelingInit || hook == ShaderHookType::DualDepthPeelingPeel;
  const bool ppll =
    hook == ShaderHookType::PerPixelFragmentListCount || hook == ShaderHookType::PerPixelFragmentListStore;
  return (peeling || ppll) && (!planes.enabled || planes.planeCount == 0);
}

enum class ClipGeometry
{
  Mesh,
  SphereOrCone
};

// Switching the proxy interface can change coverage and depth even when
// the new cut rejects nothing. Intel macOS also needs the original opaque
// mesh depth program. Query the device only on a pipeline cache miss.
inline bool requiresClipDistanceWorkaround([[maybe_unused]] ZVulkanContext& context,
                                           [[maybe_unused]] ClipGeometry geometry)
{
#if defined(__APPLE__)
  constexpr uint32_t intelVendorId = 0x8086;
  constexpr uint32_t appleVendorId = 0x106b;
  const auto vendor = context.physicalDevice().getProperties().vendorID;
  return vendor == intelVendorId || (geometry == ClipGeometry::SphereOrCone && vendor == appleVendorId);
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
