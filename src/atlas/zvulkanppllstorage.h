#pragma once

#include "zglmutils.h"

#include <algorithm>
#include <cstdint>

namespace nim {

struct PPLLParamsStd430
{
  glm::uvec4 viewport{0u}; // x,y,w,h
  uint32_t pixelCount = 0;
  uint32_t blockCount = 0;
  uint32_t storePass = 0;
  uint32_t fragmentCapacity = 0;
};
static_assert(sizeof(PPLLParamsStd430) == 32);

// The scan converts reservations to offsets and clears counts for reuse by store.
// The mapped parameters and block prefixes are host allocations.
struct ZVulkanPPLLStorage
{
  static constexpr uint32_t kBlockSize = 256u;
  // std430 PPLLFragment: two vec2 color pairs, float depth and uint sort index.
  static constexpr uint64_t kFragmentStride = 24u;

  uint64_t pixels;
  uint64_t fragments;

  [[nodiscard]] uint64_t blocks() const
  {
    return (pixels + kBlockSize - 1u) / kBlockSize;
  }

  [[nodiscard]] uint64_t pixelBufferBytes() const
  {
    return pixels * sizeof(uint32_t);
  }

  [[nodiscard]] uint64_t fragmentBytes() const
  {
    // The count pass still needs a valid descriptor for fragment storage.
    return std::max<uint64_t>(fragments, 1u) * kFragmentStride;
  }

  [[nodiscard]] uint64_t deviceBytes() const
  {
    return 2u * pixelBufferBytes() + blocks() * sizeof(uint32_t) + fragmentBytes();
  }
};

} // namespace nim
