#pragma once

#include "zvulkan.h"
#include "zvulkanbindings.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace nim {

// Physical-device selection establishes the feature and resource budgets. The
// selected logical device finalizes its exact set 0 layout during context
// construction. Support records are immutable once the context is published.
struct ZVulkanDeviceSupport
{
  enum class RejectionCode
  {
    ApiVersion,
    RequiredExtension,
    GraphicsQueue,
    ShaderClipDistance,
    ClipDistanceLimit,
    IndependentBlend,
    FillModeNonSolid,
    FragmentStoresAndAtomics,
    ColorAttachmentLimit,
    FragmentOutputAttachmentLimit,
    FragmentCombinedOutputLimit,
    ComputeWorkGroupLimits,
    PortabilityTriangleFans,
    DynamicRendering,
    Synchronization2,
    DescriptorIndexing,
    DescriptorCapacity,
    ImageFormatContract,
  };

  struct Rejection
  {
    RejectionCode code = RejectionCode::ApiVersion;
    std::string detail;
  };

  struct BindlessSampledImageCapacities
  {
    uint32_t texture2D = 0;
    uint32_t texture2DArray = 0;
    uint32_t texture3D = 0;
    uint32_t uTexture2D = 0;
    uint32_t uTexture3D = 0;

    [[nodiscard]] uint64_t totalSampledImages() const
    {
      return static_cast<uint64_t>(texture2D) + texture2DArray + texture3D + uTexture2D + uTexture3D;
    }

    [[nodiscard]] uint64_t fragmentVisibleSampledImages() const
    {
      return static_cast<uint64_t>(texture2D) + texture2DArray + texture3D + uTexture3D;
    }

    [[nodiscard]] uint64_t computeVisibleSampledImages() const
    {
      return uTexture2D;
    }
  };

  struct DescriptorLimits
  {
    uint32_t perStageSamplers = 0;
    uint32_t perSetSamplers = 0;
    uint32_t perStageSampledImages = 0;
    uint32_t perSetSampledImages = 0;
    uint32_t perStageResources = 0;

    struct BindlessImageBudgets
    {
      uint32_t fragment;
      uint32_t compute;
      uint32_t total;
    };

    [[nodiscard]] BindlessImageBudgets bindlessImageBudgets(bool pushMergeDepth,
                                                            std::optional<uint32_t> setImageBudget) const
    {
      // The layer merge can add one fragment sampled image in set 1. It
      // counts toward the pipeline limits, but occupies no set 0 or pool space.
      const auto available = [pushMergeDepth](uint32_t limit) {
        return pushMergeDepth && limit > 0u ? limit - 1u : limit;
      };
      const auto pipelineBudget = available(perSetSampledImages);
      return {.fragment = available(perStageSampledImages),
              .compute = perStageSampledImages,
              .total = std::min(pipelineBudget, setImageBudget.value_or(pipelineBudget))};
    }
  };

  // Preference fields are kept separate from Vulkan handles so ordering can
  // be tested without a live Vulkan instance. UUID is only a deterministic
  // tie-break; power ranking remains type, device-local memory, then API.
  struct PhysicalDevicePreference
  {
    vk::PhysicalDeviceType deviceType = vk::PhysicalDeviceType::eOther;
    uint64_t deviceLocalMemoryBytes = 0u;
    uint32_t apiVersion = 0u;
    std::array<uint8_t, VK_UUID_SIZE> deviceUuid{};

    [[nodiscard]] static bool isPreferredBefore(const PhysicalDevicePreference& lhs,
                                                const PhysicalDevicePreference& rhs)
    {
      const int lhsTypeRank = typeRank(lhs.deviceType);
      const int rhsTypeRank = typeRank(rhs.deviceType);
      if (lhsTypeRank != rhsTypeRank) {
        return lhsTypeRank > rhsTypeRank;
      }
      if (lhs.deviceLocalMemoryBytes != rhs.deviceLocalMemoryBytes) {
        return lhs.deviceLocalMemoryBytes > rhs.deviceLocalMemoryBytes;
      }
      if (lhs.apiVersion != rhs.apiVersion) {
        return lhs.apiVersion > rhs.apiVersion;
      }
      return std::lexicographical_compare(lhs.deviceUuid.begin(),
                                          lhs.deviceUuid.end(),
                                          rhs.deviceUuid.begin(),
                                          rhs.deviceUuid.end());
    }

  private:
    [[nodiscard]] static int typeRank(vk::PhysicalDeviceType type)
    {
      switch (type) {
        case vk::PhysicalDeviceType::eDiscreteGpu:
          return 4;
        case vk::PhysicalDeviceType::eIntegratedGpu:
          return 3;
        case vk::PhysicalDeviceType::eVirtualGpu:
          return 2;
        case vk::PhysicalDeviceType::eCpu:
          return 1;
        default:
          return 0;
      }
    }
  };

  // Exact physical-device identity used when a caller must construct a
  // context for one already-enumerated adapter. The preference-sorted index is
  // convenient for deterministic ordering, while the UUID prevents a changed
  // enumeration from silently selecting a different physical device.
  struct DeviceSelection
  {
    size_t preferenceIndex = 0u;
    std::array<uint8_t, VK_UUID_SIZE> expectedDeviceUuid{};

    bool operator==(const DeviceSelection&) const = default;
  };

  // Fixed descriptor/output resources that coexist with Atlas' bindless
  // sampled-image tables in the largest graphics and compute pipeline layouts.
  // Capacity evaluation reserves these before clamping the user-configurable
  // bindless tables against maxPerStageResources (or its update-after-bind
  // counterpart), preventing a per-type-valid layout from exceeding the
  // aggregate stage resource limit.
  struct ShaderResourcePolicy
  {
    static constexpr uint32_t kMaximumColorOutputs = 8u;
    static constexpr uint32_t kGraphicsFragmentUniformBuffers =
      vkbind::kLightingUniformBufferDescriptorCount + vkbind::kTransformsUniformBufferDescriptorCount;
    static constexpr uint32_t kGraphicsFragmentStorageBuffers = vkbind::kOITStorageBufferBindingCount;
    static constexpr uint32_t kGraphicsFragmentFixedResources =
      kGraphicsFragmentUniformBuffers + kGraphicsFragmentStorageBuffers + kMaximumColorOutputs;
    // Block-ID compaction is the largest compute layout that also exposes the
    // bindless compute sampled-image table: one SSBO plus one storage image.
    static constexpr uint32_t kComputeFixedResources = 2u;
    // ppll_resolve.frag statically uses four SSBOs and one color output.
    static constexpr uint32_t kPPLLFragmentCombinedOutputResources = 5u;
    // Block-ID raycasting writes the maximum eight color outputs. This is
    // larger than PPLL's combined SSBO/output footprint.
    static constexpr uint32_t kRequiredFragmentCombinedOutputResources =
      std::max(kMaximumColorOutputs, kPPLLFragmentCombinedOutputResources);
    static constexpr uint32_t kRequiredComputeWorkGroupInvocations = 256u;
    static constexpr uint32_t kRequiredComputeWorkGroupSizeX = 256u;
    static constexpr uint32_t kRequiredComputeWorkGroupSizeY = 16u;
    static constexpr uint32_t kMinimumComputeWorkGroupCountX = 1u;

    [[nodiscard]] static std::optional<uint32_t> fragmentBindlessBudget(uint32_t perStageResources)
    {
      if (perStageResources <= kGraphicsFragmentFixedResources) {
        return std::nullopt;
      }
      return perStageResources - kGraphicsFragmentFixedResources;
    }

    [[nodiscard]] static std::optional<uint32_t> computeBindlessBudget(uint32_t perStageResources)
    {
      if (perStageResources <= kComputeFixedResources) {
        return std::nullopt;
      }
      return perStageResources - kComputeFixedResources;
    }
  };

  // Keep descriptor-pool sizing and device-support accounting in one policy.
  // Ordinary transient and persistent pools use the legacy descriptor limit
  // class. Only the device-owned bindless pool uses update-after-bind, with one
  // bindless descriptor set for each frame slot.
  struct DescriptorPoolPolicy
  {
    static constexpr uint32_t kUniformBufferDescriptors = 1024u;
    static constexpr uint32_t kUniformBufferDynamicDescriptors = 2048u;
    static constexpr uint32_t kBindlessSamplerDescriptors = 3u;
    static constexpr uint32_t kStorageBufferDescriptors = 1024u;
    static constexpr uint32_t kStorageImageDescriptors = 2048u;
    // Each volume discovery output buffer can have four samplerless input images.
    static constexpr uint32_t kTransientSampledImageDescriptors = 4u * kStorageBufferDescriptors;
    static constexpr uint32_t kMaxSets = 4096u;

    // maxPerSetDescriptors guarantees space for a single set, including its
    // immutable samplers. A larger layout is legal with explicit driver support.
    template<typename QuerySupport>
    [[nodiscard]] static uint64_t bindlessLayoutSampledImageBudget(const BindlessSampledImageCapacities& candidate,
                                                                   uint32_t maxPerSetDescriptors,
                                                                   QuerySupport supportsOversizedLayout)
    {
      const uint64_t images = candidate.totalSampledImages();
      if (images + kBindlessSamplerDescriptors <= maxPerSetDescriptors || supportsOversizedLayout()) {
        return images;
      }
      CHECK_GE(maxPerSetDescriptors, kBindlessSamplerDescriptors);
      return maxPerSetDescriptors - kBindlessSamplerDescriptors;
    }

    // Return the maximum combined sampled-image capacity of one frame slot's
    // five bindless arrays after reserving the immutable sampler descriptors.
    [[nodiscard]] static std::optional<uint32_t>
    maxBindlessSampledImagesPerFrameSlot(uint32_t maxUpdateAfterBindDescriptorsInAllPools, uint32_t frameSlots)
    {
      if (frameSlots == 0u) {
        return std::nullopt;
      }
      const uint32_t descriptorsPerFrameSlot = maxUpdateAfterBindDescriptorsInAllPools / frameSlots;
      if (descriptorsPerFrameSlot < kBindlessSamplerDescriptors) {
        return std::nullopt;
      }
      return descriptorsPerFrameSlot - kBindlessSamplerDescriptors;
    }

    [[nodiscard]] static std::optional<uint64_t>
    requiredUpdateAfterBindDescriptors(const BindlessSampledImageCapacities& capacities, uint32_t frameSlots)
    {
      if (frameSlots == 0u) {
        return std::nullopt;
      }
      const uint64_t sampledImagesPerFrameSlot = capacities.totalSampledImages();
      if (sampledImagesPerFrameSlot > std::numeric_limits<uint64_t>::max() - kBindlessSamplerDescriptors) {
        return std::nullopt;
      }
      const uint64_t descriptorsPerFrameSlot = sampledImagesPerFrameSlot + kBindlessSamplerDescriptors;
      if (descriptorsPerFrameSlot > std::numeric_limits<uint64_t>::max() / frameSlots) {
        return std::nullopt;
      }
      return descriptorsPerFrameSlot * frameSlots;
    }
  };

  struct Selection
  {
    std::optional<size_t> index;
    std::string warning;
    std::string error;
  };

  std::optional<uint32_t> graphicsFamily;
  BindlessSampledImageCapacities requestedBindlessCapacities{};
  BindlessSampledImageCapacities effectiveBindlessCapacities{};
  DescriptorLimits descriptorLimits{};
  bool bindlessCapacitiesClamped = false;
  std::string bindlessClampReason;
  bool descriptorIndexingSampledImageUpdateAfterBind = false;
  uint32_t maxPerSetDescriptors = 0u;
  vk::DeviceSize maxMemoryAllocationSize = 0u;
  uint32_t maxUpdateAfterBindDescriptorsInAllPools = 0u;
  uint64_t requiredUpdateAfterBindDescriptors = 0u;
  std::string updateAfterBindFallbackReason;
  bool memoryBudget = false;
  bool calibratedTimestamps = false;
  bool pushDescriptorExtension = false;
  uint32_t maxPushDescriptors = 0u;
  bool maintenance7 = false;
  bool nestedCommandBuffer = false;
  bool portabilityTriangleFans = false;
  bool intelGpuOnMacOS = false;
  vk::DeviceSize maxBufferSize = 0u;
  uint32_t maxStorageBufferRange = 0u;
  uint32_t maxComputeWorkGroupCountX = 0u;
  uint32_t maxComputeWorkGroupCountY = 0u;
  std::vector<Rejection> rejections;

  [[nodiscard]] bool supportsPushDescriptors() const
  {
    return pushDescriptorExtension && maxPushDescriptors >= 1u;
  }

  [[nodiscard]] bool compatible() const
  {
    return rejections.empty();
  }

  [[nodiscard]] std::string rejectionSummary() const
  {
    std::string result;
    for (size_t i = 0; i < rejections.size(); ++i) {
      if (i != 0u) {
        result.append("; ");
      }
      result.append(rejections[i].detail);
    }
    return result;
  }

  // Graphics and compute commands share the same command pool and queue.
  [[nodiscard]] static std::optional<uint32_t> renderQueueFamily(std::span<const vk::QueueFamilyProperties> families)
  {
    constexpr auto required = vk::QueueFlagBits::eGraphics | vk::QueueFlagBits::eCompute;
    for (uint32_t i = 0; i < families.size(); ++i) {
      if ((families[i].queueFlags & required) == required) {
        return i;
      }
    }
    return std::nullopt;
  }

  // An explicit index is a best-effort preference. If it cannot be honored,
  // automatic selection chooses the first compatible device from the already
  // preference-sorted list and returns a warning for the caller to log.
  [[nodiscard]] static Selection select(std::span<const ZVulkanDeviceSupport> devices,
                                        std::optional<size_t> requestedIndex)
  {
    std::string preferenceRejection;
    if (requestedIndex.has_value()) {
      if (*requestedIndex >= devices.size()) {
        preferenceRejection = "Preferred Vulkan device index " + std::to_string(*requestedIndex) +
                              " is out of range for " + std::to_string(devices.size()) + " enumerated device(s)";
      } else if (!devices[*requestedIndex].compatible()) {
        preferenceRejection = "Preferred Vulkan device index " + std::to_string(*requestedIndex) +
                              " is incompatible: " + devices[*requestedIndex].rejectionSummary();
      } else {
        return {.index = *requestedIndex, .warning = {}, .error = {}};
      }
    }

    for (size_t i = 0; i < devices.size(); ++i) {
      if (devices[i].compatible()) {
        if (!preferenceRejection.empty()) {
          preferenceRejection.append("; using auto-selected compatible Vulkan device index ");
          preferenceRejection.append(std::to_string(i));
          preferenceRejection.append(" instead");
        }
        return {.index = i, .warning = std::move(preferenceRejection), .error = {}};
      }
    }

    if (!preferenceRejection.empty()) {
      preferenceRejection.append("; no compatible Vulkan fallback device is available");
    }
    std::string error = "No compatible Vulkan device was found";
    for (size_t i = 0; i < devices.size(); ++i) {
      error.append(i == 0u ? ": " : " | ");
      error.append("[");
      error.append(std::to_string(i));
      error.append("] ");
      error.append(devices[i].rejectionSummary());
    }
    return {.index = std::nullopt, .warning = std::move(preferenceRejection), .error = std::move(error)};
  }

  // Resolve a captured index/UUID pair without fallback. Unlike select(), which
  // treats a command-line index as a best-effort preference, exact worker
  // construction never substitutes another adapter.
  [[nodiscard]] static Selection selectExact(std::span<const ZVulkanDeviceSupport> devices,
                                             std::span<const DeviceSelection> availableSelections,
                                             const DeviceSelection& requested)
  {
    if (devices.size() != availableSelections.size()) {
      return {.index = std::nullopt,
              .warning = {},
              .error = "Vulkan device support and identity lists have different sizes"};
    }
    if (requested.preferenceIndex >= devices.size()) {
      return {.index = std::nullopt,
              .warning = {},
              .error = "Explicit Vulkan device selection index " + std::to_string(requested.preferenceIndex) +
                       " is out of range for " + std::to_string(devices.size()) + " enumerated device(s)"};
    }

    const auto& available = availableSelections[requested.preferenceIndex];
    if (available.preferenceIndex != requested.preferenceIndex) {
      return {.index = std::nullopt,
              .warning = {},
              .error = "Vulkan device identity list is not in canonical preference-sorted order"};
    }
    if (available.expectedDeviceUuid != requested.expectedDeviceUuid) {
      return {.index = std::nullopt,
              .warning = {},
              .error = "Explicit Vulkan device selection index " + std::to_string(requested.preferenceIndex) +
                       " no longer resolves to the expected physical-device UUID"};
    }
    if (!devices[requested.preferenceIndex].compatible()) {
      return {.index = std::nullopt,
              .warning = {},
              .error = "Explicit Vulkan device selection index " + std::to_string(requested.preferenceIndex) +
                       " is incompatible: " + devices[requested.preferenceIndex].rejectionSummary()};
    }
    return {.index = requested.preferenceIndex, .warning = {}, .error = {}};
  }
};

} // namespace nim
