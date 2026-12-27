#pragma once

#include "zglmutils.h"

#include <cstddef>
#include <cstdint>

namespace nim {

// Per-channel texture limits. Keep the selected tier stable while the image is attached to a backend.
struct Z3DPagingCacheBudget
{
  uint64_t imageBytes;
  uint64_t pageTableBytes;

  // A zero reported budget leaves the physical memory tier in effect.
  [[nodiscard]] static Z3DPagingCacheBudget
  fromDevice(uint64_t memoryMiB, uint64_t brokerBudgetBytes, uint64_t maxAllocationBytes);

  [[nodiscard]] glm::uvec3 imageGrid(glm::uvec3 paddedBlockSize, size_t logicalBlocks) const;
  [[nodiscard]] static glm::uvec3 imageGridAfterEviction(glm::uvec3 grid, glm::uvec3 paddedBlockSize, size_t demand);
  [[nodiscard]] glm::uvec3 pageTableGrid(glm::uvec3 blockSize, size_t logicalBlocks) const;
};

} // namespace nim
