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

  // Clip an edge to the sampled slab before projection. A fiber outside
  // the slab can otherwise appear to join one inside it.
  [[nodiscard]] std::optional<std::pair<glm::dvec2, glm::dvec2>>
  projectEdge(glm::dvec3 a, glm::dvec3 b, int u, int v) const
  {
    const int depth = 3 - u - v;
    const double lo = slabFirst[depth] - .5;
    const double hi = slabLast[depth] + .5;
    if (a[depth] > b[depth]) {
      std::swap(a, b);
    }
    if (a[depth] >= hi || b[depth] < lo) {
      return std::nullopt;
    }
    const auto delta = b - a;
    if (a[depth] < lo) {
      a += delta * ((lo - a[depth]) / delta[depth]);
    }
    if (b[depth] > hi) {
      b += delta * ((hi - b[depth]) / delta[depth]);
    }
    const auto project = [&](glm::dvec3 p) {
      return glm::dvec2(p[u] - origin[u] + .5, p[v] - origin[v] + .5);
    };
    return std::pair{project(a), project(b)};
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
                                                      const std::function<bool()>& cancelled = {})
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
  // Bound temporary storage before allocating the three double-precision
  // accumulators. The RPC checks encoded message size separately.
  constexpr uint64_t maxProjectionPixels = 4 * 1024 * 1024;
  if (uint64_t(w) * h + uint64_t(w) * d + uint64_t(h) * d > maxProjectionPixels) {
    throw ZException("Combined inspection views exceed 4 MiB of pixels. Request a smaller region.");
  }

  constexpr double missing = -std::numeric_limits<double>::infinity();
  std::vector<double> xy(w * h, missing), xz(w * d, missing), yz(h * d, missing);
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
          xy[y * w + x] = std::max(xy[y * w + x], v);
        }
        if (inXZ) {
          xz[z * w + x] = std::max(xz[z * w + x], v);
        }
        if (first.x <= x && x <= last.x) {
          yz[z * h + y] = std::max(yz[z * h + y], v);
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
