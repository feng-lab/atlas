#pragma once

#include "zexception.h"
#include "zlog.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>

namespace nim::volume_refinement {

// Reaching the limit is successful. Only CLI exports warn when it ends refinement early.
[[nodiscard]] bool finishChannelAfterDraw(bool pagingComplete, bool atRoundLimit);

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
