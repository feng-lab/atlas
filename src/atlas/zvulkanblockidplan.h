#pragma once

#include "zexception.h"
#include "zvulkandevicesupport.h"
#include "zvulkanrenderconversions.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>

namespace nim {

// Shared by pre-record allocation, compute dispatch and frame-completion readback.
// All offsets are in uint32 words from the start of the storage buffer.
struct ZVulkanBlockIdPlan
{
  static constexpr uint32_t maxAttachments = 8u;
  static constexpr uint32_t headerWords = 1u + maxAttachments; // count and counts[8]

  size_t outputBytes = 0;
  uint32_t bitsetWords = 0;
  uint32_t payloadOffsetWords = headerWords;
  uint32_t capacity = 0; // IDs for append methods, bitset words for dense readback.
  uint32_t groupsX = 0;
  uint32_t groupsY = 0;
  uint32_t emitGroups = 0;

  [[nodiscard]] static uint32_t volumeAttachments(uint32_t available, uint32_t interactiveCap)
  {
    if (available == 0u || available > maxAttachments) {
      throw ZException("Vulkan block-ID compaction requires between one and eight attachments");
    }
    return interactiveCap == 0u ? available : std::min(available, interactiveCap);
  }

  [[nodiscard]] static bool rawFits(uint32_t width,
                                    uint32_t height,
                                    uint32_t attachmentCount,
                                    const ZVulkanDeviceSupport& limits,
                                    uint32_t lanesPerPixel = 4u)
  {
    const uint64_t words = maxOutputWords(limits);
    return validInput(width, height, attachmentCount, lanesPerPixel) && words > headerWords &&
           uint64_t{width} * height <= (words - headerWords) / (attachmentCount * lanesPerPixel);
  }

  [[nodiscard]] static ZVulkanBlockIdPlan make(uint32_t width,
                                               uint32_t height,
                                               uint32_t attachmentCount,
                                               uint32_t maxBlockId,
                                               VulkanBlockIdCompactionMethod method,
                                               const ZVulkanDeviceSupport& limits,
                                               uint32_t lanesPerPixel = 4u)
  {
    if (!validInput(width, height, attachmentCount, lanesPerPixel)) {
      throw ZException("Invalid Vulkan block-ID image extent, attachment count or lane count");
    }
    if (maxBlockId == std::numeric_limits<uint32_t>::max()) {
      throw ZException("Vulkan block-ID domain includes the reserved unmapped ID");
    }

    ZVulkanBlockIdPlan plan;
    plan.groupsX = 1u + (width - 1u) / 16u;
    plan.groupsY = 1u + (height - 1u) / 16u;
    if (plan.groupsX > limits.maxComputeWorkGroupCountX || plan.groupsY > limits.maxComputeWorkGroupCountY) {
      throw ZException("Vulkan block-ID image scan exceeds the device's compute dispatch limits");
    }

    const uint64_t pixels = uint64_t{width} * height;
    if (pixels > std::numeric_limits<uint64_t>::max() / (attachmentCount * lanesPerPixel)) {
      throw ZException("Vulkan block-ID input lane count overflow");
    }
    const uint64_t attachmentLanes = pixels * lanesPerPixel;
    const uint64_t totalLanes = attachmentLanes * attachmentCount;
    // ID zero is unused. The highest valid ID is inclusive, so ID 32 needs word 1.
    const uint32_t domainWords = maxBlockId / 32u + 1u;
    constexpr uint32_t invalidIdFlag = 0x80000000u;
    using Method = VulkanBlockIdCompactionMethod;
    switch (method) {
      case Method::AppendStorageParallelFlushGpuUnique:
        // The mark pass reserves the high bit of counts[0] for out-of-domain IDs.
        if (attachmentLanes >= invalidIdFlag) {
          throw ZException("Vulkan block-ID mark count could overlap the invalid-ID flag");
        }
        plan.bitsetWords = domainWords;
        plan.payloadOffsetWords += domainWords;
        // Each emitted ID occupies at least one input lane and one distinct bit.
        plan.capacity = static_cast<uint32_t>(std::min<uint64_t>(maxBlockId, totalLanes));
        // The emit shader advances by the dispatch width when a single grid cannot cover the bitset.
        plan.emitGroups = std::min(1u + (domainWords - 1u) / 256u, limits.maxComputeWorkGroupCountX);
        break;
      case Method::DenseBitsetReadback:
      case Method::DenseBitsetFlagsReadback:
        if (method == Method::DenseBitsetReadback && totalLanes >= invalidIdFlag) {
          throw ZException("Vulkan dense block-ID count could overlap the invalid-ID flag");
        }
        plan.bitsetWords = domainWords;
        plan.capacity = domainWords;
        break;
      case Method::AppendStorageParallelFlush:
      case Method::AppendSampledParallelFlush:
        // Raw append deduplicates only within a workgroup. Other groups and
        // attachments can repeat every ID, even for a very small domain.
        if (!rawFits(width, height, attachmentCount, limits, lanesPerPixel)) {
          throw ZException("Raw Vulkan block-ID output exceeds the device's storage buffer or allocation limit. "
                           "Use GPU-unique compaction or a smaller tile.");
        }
        plan.capacity = static_cast<uint32_t>(totalLanes);
        break;
      default:
        throw ZException("Unknown Vulkan block-ID compaction method");
    }

    const uint64_t words = uint64_t{plan.payloadOffsetWords} + plan.capacity;
    if (words > maxOutputWords(limits)) {
      throw ZException("Vulkan block-ID output exceeds the device's storage buffer or allocation limit");
    }
    plan.outputBytes = static_cast<size_t>(words) * sizeof(uint32_t);
    return plan;
  }

private:
  static bool validInput(uint32_t width, uint32_t height, uint32_t attachmentCount, uint32_t lanesPerPixel)
  {
    return width != 0u && height != 0u && attachmentCount != 0u && attachmentCount <= maxAttachments &&
           (lanesPerPixel == 1u || lanesPerPixel == 4u);
  }

  static uint64_t maxOutputWords(const ZVulkanDeviceSupport& limits)
  {
    // maxStorageBufferRange is a 32-bit byte count, so every fitting word
    // offset and raw append counter is also representable in the shader.
    return std::min<uint64_t>({limits.maxStorageBufferRange, limits.maxBufferSize, limits.maxMemoryAllocationSize}) /
           sizeof(uint32_t);
  }
};

} // namespace nim
