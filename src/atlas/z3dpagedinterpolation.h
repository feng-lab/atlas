#pragma once

#include "zglmutils.h"

#include <bit>
#include <cstdint>

namespace nim {

// Both backends snap the logical phase before adding the physical cache slot.
// Zero selects explicit trilinear interpolation with eight integer texel reads.
struct Z3DPagedInterpolation
{
  static float stepsPerVoxel(glm::uvec3 extent, bool highPrecision)
  {
    // Binary32 keeps 13 fractional bits through the last slot at this limit.
    constexpr uint32_t maxTestedEdge = 2048;
    if (highPrecision || glm::any(glm::greaterThan(extent, glm::uvec3(maxTestedEdge)))) {
      return 0.f;
    }

    // Power-of-two normalization preserves the finer grid exactly. On other
    // layouts the coarser grid keeps samples away from 8-bit weight midpoints.
    if (std::has_single_bit(extent.x) && std::has_single_bit(extent.y) && std::has_single_bit(extent.z)) {
      return 8192.f;
    }
    return 256.f;
  }
};

} // namespace nim
