#pragma once

#include "zexception.h"
#include "zglmutils.h"
#include "zvoxelvolume.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <limits>
#include <optional>
#include <tuple>
#include <utility>
#include <vector>

namespace nim {

struct ZTraceInspection
{
  glm::ivec3 origin;
  glm::ivec3 size;
  // Inclusive source voxel indices contributing to each projection.
  glm::ivec3 slabFirst;
  glm::ivec3 slabLast;
  glm::dvec2 window;
  // Tightly packed grayscale pixels, with dimensions (x,y), (x,z) and (y,z).
  std::vector<uint8_t> xy, xz, yz;

  struct ProjectedEdge
  {
    glm::dvec2 first, second;
    bool firstOpen, secondOpen;

    bool operator==(const ProjectedEdge&) const = default;
  };

  // Clip to both the sampled slab and the displayed voxel box before
  // rasterization. Each voxel owns [i - .5, i + .5) on each axis.
  [[nodiscard]] std::optional<ProjectedEdge> projectEdge(glm::dvec3 a, glm::dvec3 b, int u, int v) const
  {
    const int depth = 3 - u - v;
    auto lo = glm::dvec3(origin) - .5;
    auto hi = glm::dvec3(origin + size) - .5;
    lo[depth] = slabFirst[depth] - .5;
    hi[depth] = slabLast[depth] + .5;
    // A reversed edge must take the same rounding and rasterization ties.
    if (std::tie(a[depth], a[u], a[v]) > std::tie(b[depth], b[u], b[v])) {
      std::swap(a, b);
    }
    const auto delta = b - a;
    double enter = 0, leave = 1;
    glm::dvec3 upperFace(std::numeric_limits<double>::infinity());
    for (int i = 0; i < 3; ++i) {
      if (std::min(a[i], b[i]) >= hi[i] || std::max(a[i], b[i]) < lo[i]) {
        return std::nullopt;
      }
      if (delta[i] != 0) {
        const double t0 = (lo[i] - a[i]) / delta[i];
        upperFace[i] = (hi[i] - a[i]) / delta[i];
        enter = std::max(enter, std::min(t0, upperFace[i]));
        leave = std::min(leave, std::max(t0, upperFace[i]));
      }
    }
    // Compare the crossing parameters directly, including ties at corners.
    const bool firstOpen = glm::any(glm::equal(upperFace, glm::dvec3(enter)));
    const bool secondOpen = glm::any(glm::equal(upperFace, glm::dvec3(leave)));
    if (enter > leave || (enter == leave && firstOpen)) {
      return std::nullopt;
    }
    const auto project = [&](glm::dvec3 p) {
      return glm::dvec2(p[u] - origin[u] + .5, p[v] - origin[v] + .5);
    };
    return ProjectedEdge{project(a + enter * delta), project(a + leave * delta), firstOpen, secondOpen};
  }
};

// Project raw voxel slabs in source order, with the first named axis running
// right and the second running down. Clipping at image edges moves the center
// within each view. Its local coordinates are always center - origin.
[[nodiscard]] inline ZTraceInspection traceInspection(const ZVoxelVolume& volume,
                                                      glm::ivec3 center,
                                                      glm::ivec3 radius,
                                                      glm::ivec3 slabRadius,
                                                      std::optional<glm::dvec2> window,
                                                      const std::function<bool()>& cancelled = {},
                                                      std::optional<uint64_t> pixelLimit = std::nullopt)
{
  if (volume.isEmpty() ||
      std::max({volume.width(), volume.height(), volume.depth()}) > std::numeric_limits<int>::max()) {
    throw ZException("Inspection requires a nonempty image addressable by the voxel reader.");
  }
  const glm::ivec3 dims(volume.width(), volume.height(), volume.depth());
  if (glm::any(glm::lessThan(center, glm::ivec3(0))) || glm::any(glm::greaterThanEqual(center, dims)) ||
      glm::any(glm::lessThan(slabRadius, glm::ivec3(0))) || glm::any(glm::greaterThan(slabRadius, radius))) {
    throw ZException("Inspection requires an in-bounds center and 0 <= slab radius <= view radius on each axis.");
  }
  if (window && !(std::isfinite(window->x) && std::isfinite(window->y) && window->x < window->y)) {
    throw ZException("Inspection requires a finite, increasing intensity window.");
  }

  ZTraceInspection result;
  const auto lower = glm::min(radius, center);
  const auto upper = glm::min(radius, dims - 1 - center);
  result.origin = center - lower;
  result.size = lower + upper + 1;
  const int w = result.size.x, h = result.size.y, d = result.size.z;
  // Only transports that require one bounded reply impose a pixel limit.
  const uint64_t areaXY = uint64_t(w) * h, areaXZ = uint64_t(w) * d, areaYZ = uint64_t(h) * d;
  if (pixelLimit && areaXY + areaXZ + areaYZ > *pixelLimit) {
    throw ZException("Combined inspection views exceed the pixel limit. Request a smaller region.");
  }
  if (std::max({areaXY, areaXZ, areaYZ}) > std::vector<double>().max_size()) {
    throw ZException("Inspection planes exceed addressable storage.");
  }

  constexpr double missing = -std::numeric_limits<double>::infinity();
  std::vector<double> xy(areaXY, missing), xz(areaXZ, missing), yz(areaYZ, missing);
  const auto first = lower - glm::min(lower, slabRadius);
  const auto last = lower + glm::min(upper, slabRadius);
  result.slabFirst = result.origin + first;
  result.slabLast = result.origin + last;
  int untilCheck = 0;
  for (int z = 0; z < d; ++z) {
    const bool inXY = first.z <= z && z <= last.z;
    for (int y = 0; y < h; ++y) {
      const bool inXZ = first.y <= y && y <= last.y;
      // Outside both horizontal runs, only the YZ slab needs any reads.
      const int begin = inXY || inXZ ? 0 : first.x;
      const int end = inXY || inXZ ? w : last.x + 1;
      if (untilCheck <= 0) {
        if (cancelled && cancelled()) {
          throw ZException("Inspection cancelled.");
        }
        untilCheck = 65536;
      }
      untilCheck -= end - begin;
      for (int x = begin; x < end; ++x) {
        const double v = volume.valueAsDouble(result.origin.x + x, result.origin.y + y, result.origin.z + z);
        if (!std::isfinite(v)) {
          continue;
        }
        if (inXY) {
          auto& pixel = xy[size_t(y) * w + x];
          pixel = std::max(pixel, v);
        }
        if (inXZ) {
          auto& pixel = xz[size_t(z) * w + x];
          pixel = std::max(pixel, v);
        }
        if (first.x <= x && x <= last.x) {
          auto& pixel = yz[size_t(z) * h + y];
          pixel = std::max(pixel, v);
        }
      }
    }
  }

  if (window) {
    result.window = *window;
  } else {
    double lo = -missing, hi = missing;
    for (const auto* plane : {&xy, &xz, &yz}) {
      for (const double v : *plane) {
        if (v != missing) {
          lo = std::min(lo, v);
          hi = std::max(hi, v);
        }
      }
    }
    // Missing or zero-only data stays black. Include zero for a constant nonzero signal.
    if (hi == missing || (lo == 0 && hi == 0)) {
      result.window = {0, 1};
    } else if (lo == hi) {
      result.window = {std::min(lo, 0.), std::max(hi, 0.)};
    } else {
      result.window = {lo, hi};
    }
  }
  const double lo = result.window.x, hi = result.window.y;
  // Even a finite pair can overflow when the endpoints have opposite signs.
  const double scale = std::isfinite(hi - lo) ? 1. : 0.5;
  const double span = hi * scale - lo * scale;
  const auto render = [&](const std::vector<double>& plane) {
    std::vector<uint8_t> pixels(plane.size());
    std::transform(plane.begin(), plane.end(), pixels.begin(), [&](double v) {
      const double value = std::clamp(v, lo, hi);
      return static_cast<uint8_t>(std::lround(255 * ((value * scale - lo * scale) / span)));
    });
    return pixels;
  };
  result.xy = render(xy);
  result.xz = render(xz);
  result.yz = render(yz);
  return result;
}

} // namespace nim
