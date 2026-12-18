#pragma once

#include "zglmutils.h"

#include <algorithm>
#include <array>

namespace nim {

// The two projection types have opposite signs for their depth coefficient
// and pixel scale. volume_projection.glslinc uses those signs to distinguish
// the equations without adding a uniform or changing Vulkan buffer layouts.
[[nodiscard]] inline std::array<float, 2> volumeDepthCoefficients(float n, float f, bool perspective)
{
  if (perspective) {
    return {f * n / (f - n), 0.5f * (f + n) / (f - n) + 0.5f};
  }
  return {-1.f / (f - n), -n / (f - n)};
}

[[nodiscard]] inline float
volumePixelScale(glm::vec2 nearPixelSize, float nearClip, float devicePixelRatio, bool perspective)
{
  const float size = std::min(nearPixelSize.x, nearPixelSize.y);
  return (perspective ? -size / nearClip : size) * devicePixelRatio;
}

} // namespace nim
