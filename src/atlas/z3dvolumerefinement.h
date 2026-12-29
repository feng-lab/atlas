#pragma once

#include "z3draysetup.h"
#include "zexception.h"
#include "zglmutils.h"
#include "zlog.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace nim::volume_refinement {

// The volume shaders can report up to eight groups of four IDs per ray.
// A zero cap lets blocking captures and uncapped refinement use all groups.
inline constexpr uint32_t maxBlockIdAttachments = 8u;

[[nodiscard]] inline uint32_t blockIdAttachments(uint32_t available, uint32_t interactiveCap)
{
  if (available == 0u || available > maxBlockIdAttachments) {
    throw ZException("Volume block-ID discovery requires between one and eight attachments");
  }
  return interactiveCap == 0u ? available : std::min(available, interactiveCap);
}

// With analytic rays, these inputs plus the extent and request limit determine
// the first requests whenever no page is known empty. Scale edits can change
// voxel sizes even if the number of levels and the cache generation stay fixed.
struct AnalyticDiscovery
{
  Z3DAnalyticRaySetup rays;
  RenderBackend backend;
  float nearClip;
  float devicePixelRatio;
  bool perspective;
  float samplingRate;
  bool sampleLodTransitions;
  glm::uvec3 blockSize;
  std::vector<glm::uvec3> dimensions;
  std::vector<float> voxelSizes;

  bool operator==(const AnalyticDiscovery&) const = default;
};

struct FirstRoundBlocks
{
  glm::uvec2 extent;
  uint32_t attachments;
  std::optional<AnalyticDiscovery> analytic;
  std::vector<uint32_t> ids;
  bool complete = false;
  std::vector<uint32_t> computeCounts;

  [[nodiscard]] bool reusable(size_t capacity) const
  {
    return !ids.empty() && ids.size() < capacity;
  }

  void remember(const std::vector<uint32_t>& requests, bool allDiscovered, size_t capacity)
  {
    // The OpenGL collector can stop reading attachments at capacity.
    // A per-ray limit is different. Replay its exact prefix and let the
    // normal continuation discover the remaining requests after the draw.
    if ((allDiscovered || analytic) && requests.size() < capacity) {
      ids = requests;
      complete = allDiscovered;
    }
  }

  // Compute reads every group before choosing a cache window. Keep the
  // ascending IDs and group occupancy independent of any channel's residency.
  void rememberCompute(std::vector<uint32_t>&& requests, std::span<const uint32_t> counts)
  {
    CHECK_EQ(counts.size(), attachments);
    CHECK(!counts.empty());
    ids = std::move(requests);
    complete = counts.back() < 4u;
    computeCounts.assign(counts.begin(), counts.end());
  }

  [[nodiscard]] bool reusableForCompute() const
  {
    return !ids.empty() && !computeCounts.empty() && (complete || analytic);
  }
};

// A normalized ray spans at most the largest source dimension at any level.
// Below this bound the step exceeds one full FP32 spacing at t = 1, leaving
// headroom for rounding the endpoints and reciprocal. Decide once per draw.
inline bool needsRayProgressGuard(glm::uvec3 dimensions, float samplingRate)
{
  constexpr double sampleBound = 1.0 / std::numeric_limits<float>::epsilon();
  const auto longestAxis = std::max({dimensions.x, dimensions.y, dimensions.z});
  return static_cast<double>(longestAxis) * samplingRate >= sampleBound;
}

// Reaching the limit is successful. Only CLI exports warn when it ends refinement early.
[[nodiscard]] bool finishChannelAfterDraw(bool pagingComplete, bool atRoundLimit);

// An empty attachment bounds each ray by four requests per preceding group.
// For at most two cache loads, alternating ends cover every remaining ID in
// two draws as demand shrinks. Allow a first draw that makes no progress.
inline bool canSpendFirstMipRound(std::span<const uint32_t> counts, uint32_t roundsRemaining)
{
  const auto empty = std::ranges::find(counts, 0u);
  return empty != counts.end() && roundsRemaining > 8u * static_cast<size_t>(empty - counts.begin());
}

inline bool needsRotatingWindow(size_t count, size_t capacity, uint32_t round)
{
  CHECK_GT(capacity, 0u);
  return round != 0 && count > capacity && count - capacity > capacity;
}

// The collectors alternate sorted ends under pressure. Once demand spans more
// than two fills, neither end reaches the middle. Walk a cache-sized window
// through the ascending IDs instead. Keep the full list for completion checks.
inline void prioritizeBlockIds(std::span<uint32_t> ids, size_t capacity, uint32_t round)
{
  if (!needsRotatingWindow(ids.size(), capacity, round)) {
    return;
  }

  if (ids.front() > ids.back()) {
    std::ranges::reverse(ids);
  }
  // Both round and capacity fit in 32 bits here (distinct uint32_t IDs).
  const auto offset = (static_cast<uint64_t>(round) * capacity) % ids.size();
  std::ranges::rotate(ids, ids.begin() + static_cast<std::ptrdiff_t>(offset));
}

// The progressive command payload stores the current round as a signed index.
inline uint32_t checkedRoundLimit(uint32_t limit)
{
  if (limit == 0 || limit > std::numeric_limits<int32_t>::max()) {
    throw ZException(fmt::format("--atlas_volume_rendering_maximum_round must be between 1 and {}.",
                                 std::numeric_limits<int32_t>::max()));
  }
  return limit;
}

// The preview accounts for the first half. Only the caller can mark the last channel complete.
inline double progress(size_t channel, size_t channels, uint32_t completedRounds, uint32_t limit)
{
  CHECK_LT(channel, channels);
  CHECK_LT(completedRounds, limit);
  const double fraction = static_cast<double>(completedRounds) / limit;
  return std::min(0.5 + 0.5 * (channel + fraction) / channels, std::nextafter(1.0, 0.0));
}

} // namespace nim::volume_refinement
