#pragma once

#include <algorithm>
#include <cstdint>
#include <optional>

namespace nim {

// Shared GPU allocations may already be part of the process charge. Observe
// physical headroom independently instead of adding overlapping estimates.
struct ZPagingMemory
{
  static constexpr uint64_t tileCachePercent = 30;
  static constexpr uint64_t regionCachePercent = 30;
  static constexpr uint64_t transientReservePercent = 10;

  uint64_t physicalBytes;
  uint64_t processBytes;
  uint64_t shortfallBytes;

  [[nodiscard]] static std::optional<ZPagingMemory> sample();

  [[nodiscard]] static constexpr uint64_t reserve(uint64_t physical)
  {
    return (physical / 100) * transientReservePercent + (physical % 100) * transientReservePercent / 100;
  }

  [[nodiscard]] static constexpr uint64_t shortfall(uint64_t physical, uint64_t available)
  {
    const auto desired = reserve(physical);
    return available < desired ? desired - available : 0;
  }

  // One peak per pressure episode, shared by all users of the decoded tile
  // cache. Repeated warnings must not progressively empty a stationary cache.
  [[nodiscard]] uint64_t tileBytesToTrim(uint64_t tiles, uint64_t& pressurePeak) const
  {
    pressurePeak = shortfallBytes ? std::max(pressurePeak, tiles) : 0;
    if (physicalBytes == 0) {
      return 0;
    }
    // The worker's host budget sizes its caches separately. Only actual
    // physical RAM determines the process-wide safety margin.
    const auto target = physicalBytes - reserve(physicalBytes);
    const auto excess = processBytes > target ? processBytes - target : 0;
    const auto keep = pressurePeak - std::min(pressurePeak / 2, shortfallBytes);
    const auto relief = tiles > keep && shortfallBytes ? tiles - keep : 0;
    return std::min(tiles / 2, std::max(excess, relief));
  }
};

} // namespace nim
