#pragma once

#include "z3dinstancedarrays.h"
#include "zglmutils.h"
#include "zlog.h"

#include <cstddef>
#include <array>
#include <cstdint>
#include <cstring>
#include <limits>
#include <span>

namespace nim::vulkan {

// A mat4 vertex input fetches four adjacent vec4 records. Keep the same
// primitive order and diagonal as four independent indexed quads.
inline constexpr uint32_t kQuadsPerInstance = 4;
inline constexpr uint32_t kQuadGroupVertices = kQuadsPerInstance * kInstanceQuadCorners.size();
inline constexpr auto kQuadGroupIndices = [] {
  std::array<uint32_t, kQuadsPerInstance * kInstanceQuadIndices.size()> indices{};
  size_t i = 0;
  for (uint32_t quad = 0; quad < kQuadsPerInstance; ++quad) {
    for (const auto corner : kInstanceQuadIndices) {
      indices[i++] = quad * kInstanceQuadCorners.size() + corner;
    }
  }
  return indices;
}();

inline uint32_t quadGroupCount(size_t count)
{
  CHECK_GT(count, 0u);
  CHECK_LE(count, std::numeric_limits<uint32_t>::max());
  return static_cast<uint32_t>(1 + (count - 1) / kQuadsPerInstance);
}

inline size_t quadSegmentCapacity(size_t maxStreamBytes, bool constantColor)
{
  CHECK_GE(maxStreamBytes, sizeof(kQuadGroupIndices));
  if (constantColor) {
    CHECK_GE(maxStreamBytes, kQuadGroupVertices * sizeof(glm::vec4));
  }
  // Round the device limit down before applying the user's preferred count.
  // Even an odd-sized segment must have space for its final complete fetch.
  return maxStreamBytes / (kQuadsPerInstance * sizeof(glm::vec4)) * kQuadsPerInstance;
}

inline void setQuadGroupTail(glm::ivec4& clipParams, size_t count)
{
  clipParams.z = static_cast<int32_t>(quadGroupCount(count) - 1);
  clipParams.w = static_cast<int32_t>(1 + (count - 1) % kQuadsPerInstance);
}

// Only the final fetch can have unused columns. The shader clips them
// before evaluating any geometry, without reserving a special input value.
inline void copyProxyStream(void* mapped, std::span<const glm::vec4> source, size_t bytes)
{
  CHECK(mapped);
  CHECK(!source.empty());
  CHECK_GE(bytes, source.size_bytes());
  std::memcpy(mapped, source.data(), source.size_bytes());
  std::memset(static_cast<std::byte*>(mapped) + source.size_bytes(), 0, bytes - source.size_bytes());
}

} // namespace nim::vulkan
