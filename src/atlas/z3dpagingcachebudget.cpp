#include "z3dpagingcachebudget.h"

#include "zexception.h"
#include "zlog.h"

#include <algorithm>
#include <bit>
#include <iterator>

namespace nim {
namespace {

constexpr uint64_t kMiB = 1024u * 1024u;

// Preserve the original Atlas tiers, including headroom for other render targets.
constexpr struct
{
  uint64_t minimumMiB;
  uint64_t imageMiB;
  uint64_t pageTableMiB;
} kTiers[] = {
  {20000, 8192, 1024},
  {16000, 6144, 512 },
  {12000, 4096, 512 },
  {8000,  2048, 512 },
  {4000,  1024, 256 },
  {2000,  512,  128 },
  {1000,  256,  64  },
  {0,     128,  32  },
};

glm::uvec3
cacheGrid(glm::uvec3 block, size_t logicalBlocks, uint32_t maxEdge, uint64_t bytesPerTexel, uint64_t budgetBytes)
{
  CHECK(glm::all(glm::greaterThan(block, glm::uvec3(0u))));
  CHECK(glm::all(glm::lessThanEqual(block, glm::uvec3(maxEdge))));
  const uint64_t blockBytes = bytesPerTexel * block.x * block.y * block.z;
  const uint64_t capacity = budgetBytes / blockBytes;
  if (capacity == 0) {
    throw ZException(fmt::format("3D paging needs at least {} bytes for one {}x{}x{} cache block, "
                                 "but the device permits only {} bytes",
                                 blockBytes,
                                 block.x,
                                 block.y,
                                 block.z,
                                 budgetBytes));
  }

  // Prefer the smallest grid covering the hierarchy. If paging is necessary, fit as many slots as possible.
  // Preserve the original Z/Y/X iteration order for ties so that existing cache addresses stay stable.
  const glm::uvec3 limit = glm::uvec3(maxEdge) / block;
  glm::uvec3 grid(1u);
  uint64_t best = 1;
  for (uint32_t z = 1; z <= limit.z; ++z) {
    for (uint32_t y = z; y <= limit.y; ++y) {
      for (uint32_t x = y; x <= limit.x; ++x) {
        const uint64_t slots = uint64_t{x} * y * z;
        if (slots > capacity) {
          break;
        }
        if ((best < logicalBlocks && slots > best) || (slots >= logicalBlocks && slots < best)) {
          grid = glm::uvec3(x, y, z);
          best = slots;
        }
      }
    }
  }
  return grid;
}

} // namespace

Z3DPagingCacheBudget
Z3DPagingCacheBudget::fromDevice(uint64_t memoryMiB, uint64_t brokerBudgetBytes, uint64_t maxAllocationBytes)
{
  if (brokerBudgetBytes != 0) {
    memoryMiB = std::min(memoryMiB, brokerBudgetBytes / kMiB);
  }
  // Keep the minimum tier usable for preview-only loads. The broker enforces strict working-set
  // budgets if full-resolution textures are actually requested.
  const auto tier = std::ranges::find_if(kTiers, [memoryMiB](const auto& t) {
    return memoryMiB >= t.minimumMiB;
  });
  CHECK(tier != std::end(kTiers));
  return {std::min(tier->imageMiB * kMiB, maxAllocationBytes), std::min(tier->pageTableMiB * kMiB, maxAllocationBytes)};
}

glm::uvec3 Z3DPagingCacheBudget::imageGrid(glm::uvec3 paddedBlockSize, size_t logicalBlocks) const
{
  constexpr uint32_t maxImageEdge = 2048;
  return cacheGrid(paddedBlockSize, logicalBlocks, maxImageEdge, sizeof(uint8_t), imageBytes);
}

glm::uvec3 Z3DPagingCacheBudget::imageGridAfterEviction(glm::uvec3 grid, glm::uvec3 paddedBlockSize, size_t demand)
{
  // Halve whole layers, then rows and columns. Keep the power-of-two sampling
  // grid and enough space for the observed working set and the smallest tier.
  const auto extent = grid * paddedBlockSize;
  if (!std::has_single_bit(extent.x) || !std::has_single_bit(extent.y) || !std::has_single_bit(extent.z)) {
    return grid;
  }
  constexpr uint64_t minBytes = std::rbegin(kTiers)->imageMiB * kMiB;
  uint64_t bytes = uint64_t{extent.x} * extent.y * extent.z;
  size_t slots = size_t{grid.x} * grid.y * grid.z;
  while (bytes / 2 >= minBytes && slots / 2 >= demand && slots > 1) {
    auto& edge = grid.z > 1 ? grid.z : (grid.y > 1 ? grid.y : grid.x);
    edge /= 2;
    bytes /= 2;
    slots /= 2;
  }
  return grid;
}

glm::uvec3 Z3DPagingCacheBudget::pageTableGrid(glm::uvec3 blockSize, size_t logicalBlocks) const
{
  constexpr uint32_t maxPageTableEdge = 512;
  return cacheGrid(blockSize, logicalBlocks, maxPageTableEdge, sizeof(glm::uvec4), pageTableBytes);
}

} // namespace nim
