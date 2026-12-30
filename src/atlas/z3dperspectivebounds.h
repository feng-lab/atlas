#pragma once

#include "z3dcamera.h"
#include "z3dtiledescriptor.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <optional>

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

  [[nodiscard]] static ZBBox<glm::dvec3>
  transformedBound(const glm::mat4& transform, const ZBBox<glm::dvec3>& box, double radius = 0.)
  {
    glm::dvec3 lo(transform[3]);
    glm::dvec3 hi = lo;
    glm::dvec3 magnitude = glm::abs(lo);
    for (int i = 0; i < 3; ++i) {
      const glm::dvec3 column(transform[i]);
      const auto a = column * box.minCorner[i];
      const auto b = column * box.maxCorner[i];
      lo += glm::min(a, b);
      hi += glm::max(a, b);
      magnitude += glm::max(glm::abs(a), glm::abs(b));
    }
    // Bound the error of a float affine transform even when large terms cancel.
    // CPU and shader compilers can group or contract the four products differently.
    constexpr double transformError = 8. * std::numeric_limits<float>::epsilon();
    const auto padding = magnitude * transformError + radius;
    return {lo - padding, hi + padding};
  }

  // The full-frame lens maps NDC to eye XY at unit depth, including the stereo shift.
  // Each side of the viewport (or guarded tile) is linear in depth.
  // Reject only when the entire box is strictly beyond the same side.
  [[nodiscard]] static bool outsideViewport(const ZBBox<glm::dvec3>& eyeBox,
                                            const std::optional<Z3DTileDescriptor>& tile,
                                            const glm::vec4& lens,
                                            double nearClip)
  {
    const double front = -eyeBox.maxCorner.z;
    const double back = -eyeBox.minCorner.z;
    if (!(front > nearClip && back >= front)) {
      return false;
    }
    const auto lo = tile ? glm::dvec2(tile->normalizedLeft(), tile->normalizedBottom()) : glm::dvec2(0.);
    const auto hi = tile ? glm::dvec2(tile->normalizedRight(), tile->normalizedTop()) : glm::dvec2(1.);
    const glm::dvec2 scale(lens.x, lens.y);
    const glm::dvec2 offset(lens.z, lens.w);
    const auto leftBottom = (2. * lo - 1.) * scale + offset;
    const auto rightTop = (2. * hi - 1.) * scale + offset;
    // Allow for float arithmetic in the full-frame pixel-to-ray mapping.
    const auto margin = projectionError * back * (glm::abs(scale) + glm::abs(offset));
    const auto minimum = glm::min(front * leftBottom, back * leftBottom) - margin;
    const auto maximum = glm::max(front * rightTop, back * rightTop) + margin;
    return eyeBox.maxCorner.x < minimum.x || eyeBox.minCorner.x > maximum.x || eyeBox.maxCorner.y < minimum.y ||
           eyeBox.minCorner.y > maximum.y;
  }

  // A box entirely outside any one side plane cannot contribute. Retain uncertain boxes,
  // including those crossing the eye plane. Infinity means no constraint from this box.
  [[nodiscard]] double nearestDepth(const ZBBox<glm::dvec3>& box) const
  {
    const auto center = (box.minCorner + box.maxCorner) * 0.5 - m_eye;
    // A float view transform can cancel large camera and world coordinates.
    // Allow for the transform and projection before rejecting at any plane.
    const auto magnitude = glm::abs(m_eye) + glm::max(glm::abs(box.minCorner), glm::abs(box.maxCorner));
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
  static constexpr double projectionError = 16. * std::numeric_limits<float>::epsilon();
  glm::dvec3 m_eye;
  glm::dvec3 m_forward;
  double m_offset;
  std::array<glm::dvec3, 4> m_sides;
};

} // namespace nim
