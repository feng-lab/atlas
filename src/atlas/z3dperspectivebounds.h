#pragma once

#include "z3dcamera.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

namespace nim {

// Conservative full-frame depth query shared by the central view and both stereo eyes.
// Distances are along the camera direction, not Euclidean distances to the eye.
class Z3DPerspectiveBounds
{
public:
  explicit Z3DPerspectiveBounds(const Z3DCamera& camera)
    : m_eye(camera.eye())
    , m_forward(glm::normalize(glm::dvec3(camera.viewVector())))
  {
    const auto right = glm::normalize(glm::cross(m_forward, glm::dvec3(camera.upVector())));
    const auto up = glm::cross(right, m_forward);
    const double halfHeight = std::tan(0.5 * camera.fieldOfView());
    const double halfWidth = halfHeight * camera.aspectRatio() * camera.windowAspectRatio();

    // At depth z each eye's horizontal interval is shifted by ±(centerDist - z) * ratio.
    // Enclose all three intervals even when z is on the far side of the convergence plane.
    const double slope = halfWidth + Z3DCamera::kStereoHalfBaselineRatio;
    m_offset = camera.centerDist() * Z3DCamera::kStereoHalfBaselineRatio;
    m_sides = {slope * m_forward + right,
               slope * m_forward - right,
               halfHeight * m_forward + up,
               halfHeight * m_forward - up};
  }

  bool operator==(const Z3DPerspectiveBounds&) const = default;

  // A box entirely outside any one side plane cannot contribute. Retain uncertain boxes,
  // including those crossing the eye plane. Infinity means no constraint from this box.
  [[nodiscard]] double nearestDepth(const ZBBox<glm::dvec3>& box) const
  {
    const auto center = (box.minCorner + box.maxCorner) * 0.5 - m_eye;
    // A float view transform can cancel large camera and world coordinates.
    // Allow for the transform and projection before rejecting at any plane.
    const auto magnitude = glm::abs(m_eye) + glm::max(glm::abs(box.minCorner), glm::abs(box.maxCorner));
    constexpr double projectionError = 16. * std::numeric_limits<float>::epsilon();
    const auto halfSize = box.size() * 0.5 + projectionError * (magnitude.x + magnitude.y + magnitude.z + m_offset);
    const auto depth = glm::dot(m_forward, center);
    const auto extent = glm::dot(glm::abs(m_forward), halfSize);
    if (depth + extent < 0.) {
      return std::numeric_limits<double>::infinity();
    }
    for (size_t i = 0; i < m_sides.size(); ++i) {
      const auto& plane = m_sides[i];
      const auto maximum = glm::dot(plane, center) + glm::dot(glm::abs(plane), halfSize);
      if (maximum < (i < 2 ? -m_offset : 0.)) {
        return std::numeric_limits<double>::infinity();
      }
    }
    return std::max(0., depth - extent);
  }

private:
  glm::dvec3 m_eye;
  glm::dvec3 m_forward;
  double m_offset;
  std::array<glm::dvec3, 4> m_sides;
};

} // namespace nim
