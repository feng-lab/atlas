#pragma once

#include "zvulkan.h"
#include <cstdint>

namespace nim {

// Record once after the last staging copy. The fence still controls when the
// CPU can read the coherent mapping. This barrier makes the writes visible.
inline void vulkanMakeReadbackCopiesHostVisible(vk::raii::CommandBuffer& cmd)
{
  const vk::MemoryBarrier2 barrier{.srcStageMask = vk::PipelineStageFlagBits2::eTransfer,
                                   .srcAccessMask = vk::AccessFlagBits2::eTransferWrite,
                                   .dstStageMask = vk::PipelineStageFlagBits2::eHost,
                                   .dstAccessMask = vk::AccessFlagBits2::eHostRead};
  cmd.pipelineBarrier2(vk::DependencyInfo{.memoryBarrierCount = 1, .pMemoryBarriers = &barrier});
}

inline uint64_t vulkanDeviceLocalMemoryBytes(const vk::PhysicalDeviceMemoryProperties& memoryProperties)
{
  uint64_t bytes = 0;
  for (uint32_t i = 0; i < memoryProperties.memoryHeapCount; ++i) {
    if (memoryProperties.memoryHeaps[i].flags & vk::MemoryHeapFlagBits::eDeviceLocal) {
      bytes += memoryProperties.memoryHeaps[i].size;
    }
  }
  return bytes;
}

} // namespace nim
