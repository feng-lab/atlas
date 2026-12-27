#pragma once

#include "zexception.h"
#include "zglmutils.h"
#include "zlog.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>

namespace nim::volume_refinement {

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
