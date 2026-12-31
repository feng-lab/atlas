#pragma once

#include "z3draysetup.h"
#include "zlog.h"

#include <algorithm>
#include <cmath>
#include <optional>
#include <utility>

namespace nim {

struct Z3DTraceView
{
  Z3DAnalyticRaySetup setup;
  glm::uvec2 outputSize;
  glm::uvec3 dimensions{};
  // Keep local cut faces in voxel units. For example, float(3 / 10)
  // multiplied by 10 in double precision extends into the next slice.
  glm::vec3 lower{0.f};
  glm::vec3 upper{dimensions};
};

// Probe the center of a saved top-left-origin output pixel. The matrices already
// take full-frame coordinates. Only tile/attachment coordinates would need
// setup.pixelScaleOffset (including when the renderer uses supersampling).
[[nodiscard]] inline std::optional<std::pair<glm::dvec3, glm::dvec3>> tracePixelSegment(const Z3DTraceView& view,
                                                                                        glm::uvec2 pixel)
{
  const auto& setup = view.setup;
  CHECK(glm::all(glm::lessThan(pixel, view.outputSize)));
  CHECK(glm::all(glm::greaterThan(view.dimensions, glm::uvec3(0u))));
  CHECK_LE(setup.clipPlaneCount, setup.clipPlanes.size());

  const glm::vec2 center = glm::vec2(pixel.x, view.outputSize.y - 1u - pixel.y) + .5f;
  // Match analytic_ray_segment.glslinc. The fourth component stores eye
  // depth, so XYZ are texture coordinates without a perspective divide.
  const auto planePoint = [&](const glm::mat4& plane) {
    glm::vec3 result;
    for (int i = 0; i < 3; ++i) {
      result[i] = std::fma(plane[1][i], center.y, plane[0][i] * center.x) + plane[3][i];
    }
    return result;
  };
  const auto origin = planePoint(setup.pixelToNear);
  const auto end = planePoint(setup.pixelToFar);
  const auto direction = end - origin;

  constexpr float parallel = 1e-6f; // Same texture-space threshold as the shader.
  float enter = 0.f;
  float leave = 1.f;
  glm::vec3 first(-1.f), last(2.f); // Parallel axes cannot limit [0, 1].
  for (int i = 0; i < 3; ++i) {
    if (std::abs(direction[i]) <= parallel) {
      if (origin[i] < setup.boxMinTex[i] || origin[i] > setup.boxMaxTex[i]) {
        return std::nullopt;
      }
      continue;
    }
    first[i] = (setup.boxMinTex[i] - origin[i]) / direction[i];
    last[i] = (setup.boxMaxTex[i] - origin[i]) / direction[i];
    if (first[i] > last[i]) {
      std::swap(first[i], last[i]);
    }
    enter = std::max(enter, first[i]);
    leave = std::min(leave, last[i]);
  }
  for (uint32_t i = 0; i < setup.clipPlaneCount; ++i) {
    const auto& plane = setup.clipPlanes[i];
    const float distance = glm::dot(glm::vec3(plane), origin) + plane.w;
    const float slope = glm::dot(glm::vec3(plane), direction);
    if (std::abs(slope) <= parallel) {
      if (distance < 0.f) {
        return std::nullopt;
      }
    } else if (slope > 0.f) {
      enter = std::max(enter, -distance / slope);
    } else {
      leave = std::min(leave, -distance / slope);
    }
  }
  if (!(enter < leave)) {
    return std::nullopt;
  }

  // Snap only faces still limiting the segment after all cuts, including
  // every tied face at an edge or corner. A closer plane takes precedence.
  const auto backwards = glm::lessThan(direction, glm::vec3(0.f));
  // Base voxel i has its center at texture coordinate (i + 0.5) / N.
  const glm::dvec3 dims(view.dimensions);
  const auto entry = glm::mix(glm::dvec3(glm::mix(origin, end, enter)) * dims,
                              glm::dvec3(glm::mix(view.lower, view.upper, backwards)),
                              glm::equal(first, glm::vec3(enter)));
  const auto exit = glm::mix(glm::dvec3(glm::mix(origin, end, leave)) * dims,
                             glm::dvec3(glm::mix(view.upper, view.lower, backwards)),
                             glm::equal(last, glm::vec3(leave)));
  return std::pair{entry - .5, exit - .5};
}

} // namespace nim
