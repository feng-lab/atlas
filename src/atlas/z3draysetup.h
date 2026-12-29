#pragma once

#include "z3dtypes.h"
#include "zglmutils.h"

#include <array>
#include <cstdint>

namespace nim {

class ZMesh;
class Z3DCamera;
class Z3DTileDescriptor;

inline constexpr uint32_t kZ3DAnalyticRaySetupMaxClipPlanes = 6u;

// Each slice is planar in world space. Its window depth is affine in pixel
// coordinates, including with perspective projection.
struct Z3DSliceProjection
{
  void setView(const Z3DCamera& camera, Z3DEye eye, glm::uvec2 targetSize, const Z3DTileDescriptor& tile);
  [[nodiscard]] glm::vec4 depthPlane(const ZMesh& slice) const;

  glm::vec4 pixelScaleOffset{1.f, 1.f, 0.f, 0.f};
  glm::vec2 nearPixelSize{0.f};

private:
  glm::dmat4 m_worldPlaneToWindow{1.};
};

struct Z3DAnalyticRaySetup
{
  bool operator==(const Z3DAnalyticRaySetup&) const = default;

  void setView(const Z3DCamera& camera,
               Z3DEye eye,
               const glm::mat4& worldToTex,
               glm::uvec2 targetSize,
               const Z3DTileDescriptor& tile);

  bool enabled = false;
  // Each plane maps (full-frame x, y, 0, 1) to (texture xyz, eye z).
  glm::mat4 pixelToNear{1.0f};
  glm::mat4 pixelToFar{1.0f};
  glm::vec3 boxMinTex{0.0f};
  uint32_t clipPlaneCount = 0u;
  glm::vec3 boxMaxTex{1.0f};
  glm::vec2 nearPixelSize{0.0f};
  glm::vec4 pixelScaleOffset{1.0f, 1.0f, 0.0f, 0.0f};
  std::array<glm::vec4, kZ3DAnalyticRaySetupMaxClipPlanes> clipPlanes{};
};

} // namespace nim
