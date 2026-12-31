#pragma once

#include "zexception.h"
#include "zglmutils.h"
#include "zvoxelvolume.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numeric>
#include <tuple>
#include <vector>

namespace nim {

struct ZTraceProbePeak
{
  glm::dvec3 position; // Continuous base-image voxels on the requested segment.
  glm::ivec3 voxel; // A sampled voxel at the peak.
  double intensity;
  double fraction; // 0 at start, 1 at end, before clipping.
  double distance; // From start, in the volume's physical spacing units.
};

// Visit each crossed voxel once. This keeps narrow oblique crossings
// visible without loading a bounding box or choosing a sampling step for anisotropic data.
// Return all local maxima strictly above threshold in segment order, including endpoints.
// Equal consecutive values form a single plateau. Non-finite samples are gaps.
[[nodiscard]] inline std::vector<ZTraceProbePeak>
traceProbePeaks(const ZVoxelVolume& volume, glm::dvec3 start, glm::dvec3 end, double threshold)
{
  // Traverse in a canonical direction so reversing the segment picks the same voxel
  // when a plateau's midpoint falls exactly on a face or corner.
  const bool reverse = std::tie(start.x, start.y, start.z) > std::tie(end.x, end.y, end.z);
  if (reverse) {
    std::swap(start, end);
  }
  const glm::dvec3 delta = end - start;
  const glm::dvec3 spacing(volume.voxelSizeX(), volume.voxelSizeY(), volume.voxelSizeZ());
  const glm::dvec3 physical = delta * spacing;
  const double length = std::hypot(physical.x, physical.y, physical.z);
  if (!std::isfinite(length) || !std::isfinite(threshold) || glm::any(glm::lessThanEqual(spacing, glm::dvec3(0)))) {
    throw ZException("Trace probe requires finite coordinates and threshold, and positive finite voxel spacing.");
  }
  if (volume.isEmpty() ||
      std::max({volume.width(), volume.height(), volume.depth()}) > std::numeric_limits<int>::max()) {
    throw ZException("Trace probe requires a nonempty image with dimensions addressable by ZVoxelVolume.");
  }

  // Integer coordinates are voxel centers. Clip to the outer faces before walking the grid.
  const glm::dvec3 dims(volume.width(), volume.height(), volume.depth());
  double enter = 0;
  double leave = 1;
  for (size_t axis = 0; axis < 3; ++axis) {
    if (delta[axis] == 0) {
      if (start[axis] < -0.5 || start[axis] >= dims[axis] - 0.5) {
        return {}; // Parallel to, and outside, this slab.
      }
      continue;
    }
    const double a = (-0.5 - start[axis]) / delta[axis];
    const double b = (dims[axis] - 0.5 - start[axis]) / delta[axis];
    enter = std::max(enter, std::min(a, b));
    leave = std::min(leave, std::max(a, b));
  }
  if (enter >= leave) {
    return {}; // The segment misses the image or only grazes its boundary.
  }

  // On a face or corner, take the cell entered in the direction of travel.
  const auto voxelAt = [&](const glm::dvec3& p) {
    glm::ivec3 voxel;
    for (size_t axis = 0; axis < 3; ++axis) {
      const double index = delta[axis] < 0 ? std::ceil(p[axis] - 0.5) : std::floor(p[axis] + 0.5);
      voxel[axis] = static_cast<int>(std::clamp(index, 0.0, dims[axis] - 1));
    }
    return voxel;
  };

  std::vector<ZTraceProbePeak> peaks;
  constexpr double background = -std::numeric_limits<double>::infinity();
  double level = background;
  double runStart = enter;
  bool rising = false;
  const auto visit = [&](double value, double at) {
    if (level == value) {
      return;
    }
    if (rising && level > value && level > threshold) {
      const double t = length == 0 ? 0 : std::midpoint(runStart, at);
      const glm::dvec3 position = start + t * delta;
      const double fraction = reverse ? 1 - t : t;
      peaks.push_back({position, voxelAt(position), level, fraction, fraction * length});
    }
    rising = value > level;
    level = value;
    runStart = at;
  };

  glm::ivec3 voxel = voxelAt(start + enter * delta);
  const glm::ivec3 step(glm::sign(delta));
  while (enter < leave) {
    glm::dvec3 crossing(leave);
    for (size_t axis = 0; axis < 3; ++axis) {
      if (step[axis] != 0) {
        const double face = voxel[axis] + 0.5 * step[axis];
        crossing[axis] = (face - start[axis]) / delta[axis];
      }
    }
    const double next = std::min({crossing.x, crossing.y, crossing.z, leave});
    if (next > enter) {
      const double value = volume.valueAsDouble(voxel.x, voxel.y, voxel.z);
      visit(std::isfinite(value) ? value : background, enter);
    }
    if (next == leave) {
      break;
    }
    // At a shared edge or corner, skip neighbors touched only at that point.
    for (size_t axis = 0; axis < 3; ++axis) {
      if (crossing[axis] == next) {
        voxel[axis] += step[axis];
      }
    }
    enter = std::max(enter, next);
  }
  visit(background, leave); // The final run can itself be a maximum.
  if (reverse) {
    std::reverse(peaks.begin(), peaks.end());
  }
  return peaks;
}

} // namespace nim
