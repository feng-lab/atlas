#pragma once

#include <algorithm>
#include <cstddef>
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
  bool critical = false;

  struct PressureHistory
  {
    uint64_t peakTiles = 0;
    bool starting = true;
    bool critical = false;
  };

  [[nodiscard]] static std::optional<ZPagingMemory> sample();

  // A preview must fit in one LRU segment. Keep independent locks for
  // concurrent brick reads, then add segments as the budget grows. A 512³
  // preview with four 32-bit channels occupies 2 GiB in source units.
  [[nodiscard]] static constexpr size_t regionCacheSegments(size_t budgetBytes, size_t logicalCores)
  {
    constexpr size_t concurrentSegments = 8;
    constexpr size_t previewBytes = size_t{2} << 30;
    const size_t byBudget = std::max(concurrentSegments, budgetBytes / previewBytes);
    return std::min(byBudget, 2 * std::max<size_t>(1, logicalCores));
  }

  [[nodiscard]] static constexpr uint64_t percentOf(uint64_t physical, uint64_t percent)
  {
    return (physical / 100) * percent + (physical % 100) * percent / 100;
  }

  [[nodiscard]] static constexpr uint64_t reserve(uint64_t physical)
  {
    return percentOf(physical, transientReservePercent);
  }

  [[nodiscard]] static constexpr uint64_t shortfall(uint64_t physical, uint64_t available)
  {
    const auto desired = reserve(physical);
    return available < desired ? desired - available : 0;
  }

  [[nodiscard]] static constexpr ZPagingMemory fromAvailable(uint64_t physical, uint64_t process, uint64_t available)
  {
    // Platforms with a byte count only: treat losing half the reserve as critical.
    return {physical, process, shortfall(physical, available), available <= reserve(physical) / 2};
  }

  // One peak per pressure episode, shared by all users of the decoded tile
  // cache. Repeated warnings must not progressively empty a stationary cache.
  [[nodiscard]] uint64_t tileBytesToTrim(uint64_t tiles, PressureHistory& history) const
  {
    if (physicalBytes == 0) {
      return 0;
    }
    // The worker's host budget sizes its caches separately. Only actual
    // physical RAM determines the process-wide safety margin.
    const auto target = physicalBytes - reserve(physicalBytes);
    const auto excess = processBytes > target ? processBytes - target : 0;
    // Only a warning already present at the first batch gets a startup
    // allowance. End it permanently on recovery, escalation or reaching the
    // default host cache share (counting the entire process). A new warning
    // during the job needs immediate relief, even for a small Atlas process.
    history.starting = history.starting && shortfallBytes && !critical &&
                       processBytes < percentOf(physicalBytes, tileCachePercent + regionCachePercent);
    if (!shortfallBytes || history.starting) {
      history.peakTiles = 0;
      history.critical = false;
      return std::min(tiles / 2, excess);
    }
    // An earlier, larger cache must not mask escalation to critical pressure.
    if (critical && !history.critical) {
      history.peakTiles = 0;
    }
    history.critical = critical;
    history.peakTiles = std::max(history.peakTiles, tiles);
    const auto keep = history.peakTiles - std::min(history.peakTiles / 2, shortfallBytes);
    const auto relief = tiles > keep ? tiles - keep : 0;
    return std::min(tiles / 2, std::max(excess, relief));
  }
};

} // namespace nim
