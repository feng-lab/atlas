#include "zvulkanpackedvolumeupdater.h"

#include "z3dperfcollector.h"
#include "zcommandlineflags.h"
#include "zlog.h"
#include "zvulkanbuffer.h"
#include "zvulkancontext.h"
#include "zvulkandevice.h"
#include "zvulkanpipelinecontext_raii.h"
#include "zvulkanshader.h"

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cstring>
#include <utility>

ABSL_DECLARE_FLAG(uint64_t, atlas_vk_paging_upload_batch_bytes);

namespace nim {
namespace {

constexpr auto kCompute = vk::ShaderStageFlagBits::eCompute;
constexpr auto kImage = vk::DescriptorType::eStorageImage;
constexpr auto kBuffer = vk::DescriptorType::eStorageBuffer;

struct Update
{
  uint32_t channel;
  uint32_t firstPlane;
  uint32_t firstWord;
};

// Match the workgroup dimensions in volume_channel.comp.
constexpr uint32_t kWidth = 16;
constexpr uint32_t kHeight = 8;

uint64_t stagingLimit(ZVulkanDevice& device)
{
  const auto& limits = device.context().selectedDeviceSupport();
  return std::min<uint64_t>({limits.maxStorageBufferRange, limits.maxBufferSize, device.maxMemoryAllocationSize()});
}

vk::Format storageFormat(vk::Format sampledFormat)
{
  CHECK(sampledFormat == vk::Format::eR8G8Unorm || sampledFormat == vk::Format::eR8G8B8A8Unorm);
  return sampledFormat == vk::Format::eR8G8Unorm ? vk::Format::eR8G8Uint : vk::Format::eR8G8B8A8Uint;
}

} // namespace

bool ZVulkanPackedVolumeUpdater::supported(ZVulkanDevice& device, vk::Format format, vk::Extent3D extent)
{
  const auto& physical = device.context().physicalDevice();
  const auto supportsStorage = [&](vk::Format f) {
    return static_cast<bool>(physical.getFormatProperties(f).optimalTilingFeatures &
                             vk::FormatFeatureFlagBits::eStorageImage);
  };
  const auto limits = physical.getProperties().limits;
  // The shader unpacks the low byte first. Each slab contains whole planes.
  const uint64_t plane = (uint64_t(extent.width) * extent.height + 3u) & ~uint64_t{3};
  return std::endian::native == std::endian::little && supportsStorage(format) &&
         supportsStorage(storageFormat(format)) && plane <= stagingLimit(device) &&
         (extent.width + kWidth - 1) / kWidth <= limits.maxComputeWorkGroupCount[0] &&
         (extent.height + kHeight - 1) / kHeight <= limits.maxComputeWorkGroupCount[1] &&
         extent.depth <= limits.maxComputeWorkGroupCount[2];
}

ZVulkanPackedVolumeUpdater::ZVulkanPackedVolumeUpdater(ZVulkanDevice& device)
  : m_device(device)
{
  auto& vkDevice = device.context().device();
  const std::array bindings{
    vk::DescriptorSetLayoutBinding{0, kImage,  1, kCompute},
    vk::DescriptorSetLayoutBinding{1, kBuffer, 1, kCompute}
  };
  m_setLayout = vkDevice.createDescriptorSetLayout(
    vk::DescriptorSetLayoutCreateInfo{.bindingCount = bindings.size(), .pBindings = bindings.data()});
  const std::array sizes{
    vk::DescriptorPoolSize{kImage,  1},
    vk::DescriptorPoolSize{kBuffer, 1}
  };
  m_pool = vkDevice.createDescriptorPool(
    vk::DescriptorPoolCreateInfo{.flags = vk::DescriptorPoolCreateFlagBits::eFreeDescriptorSet,
                                 .maxSets = 1,
                                 .poolSizeCount = sizes.size(),
                                 .pPoolSizes = sizes.data()});
  auto sets = vkDevice.allocateDescriptorSets(
    vk::DescriptorSetAllocateInfo{.descriptorPool = *m_pool, .descriptorSetCount = 1, .pSetLayouts = &*m_setLayout});
  m_set = std::move(sets.front());
  constexpr vk::PushConstantRange range{kCompute, 0, sizeof(Update)};
  m_layout = vkDevice.createPipelineLayout(vk::PipelineLayoutCreateInfo{.setLayoutCount = 1,
                                                                        .pSetLayouts = &*m_setLayout,
                                                                        .pushConstantRangeCount = 1,
                                                                        .pPushConstantRanges = &range});
}

ZVulkanPackedVolumeUpdater::~ZVulkanPackedVolumeUpdater()
{
  waitForCompilation();
}

void ZVulkanPackedVolumeUpdater::waitForCompilation() const
{
  for (const auto* program : {&m_rg, &m_rgba}) {
    if (program->valid()) {
      program->wait();
    }
  }
}

ZVulkanPackedVolumeUpdater::Program ZVulkanPackedVolumeUpdater::compile(vk::Format format) const
{
  const auto path =
    ZVulkanShader::spirvResourcePath(format == vk::Format::eR8G8Uint ? QStringLiteral("volume_channel_rg.comp.spv")
                                                                     : QStringLiteral("volume_channel_rgba.comp.spv"));
  auto words = ZVulkanShader::readSPIRVFile(path);
  CHECK(!words.empty());
  // Only create immutable Vulkan objects on the worker. The device's pipeline
  // cache is internally synchronized. Join before destroying the layout.
  return std::async(std::launch::async, [&context = m_device.context(), layout = *m_layout, words = std::move(words)] {
    const auto module = context.device().createShaderModule(
      vk::ShaderModuleCreateInfo{.codeSize = words.size() * sizeof(uint32_t), .pCode = words.data()});
    const vk::PipelineShaderStageCreateInfo stage{.stage = kCompute, .module = *module, .pName = "main"};
    return context.device().createComputePipeline(context.pipelineCache(),
                                                  vk::ComputePipelineCreateInfo{.stage = stage, .layout = layout});
  });
}

const ZVulkanPackedVolumeUpdater::Program& ZVulkanPackedVolumeUpdater::ensureProgram(vk::Format format)
{
  CHECK(m_device.descriptorSetWritesAllowed());
  auto& pending = format == vk::Format::eR8G8Uint ? m_rg : m_rgba;
  if (!pending.valid()) {
    pending = compile(format);
  }
  return pending;
}

void ZVulkanPackedVolumeUpdater::prepare(vk::Format sampledFormat)
{
  ensureProgram(storageFormat(sampledFormat));
}

bool ZVulkanPackedVolumeUpdater::tryUpdate(ZVulkanTexture& texture, uint32_t channel, const uint8_t* pixels)
{
  const auto format = storageFormat(texture.format());
  const auto& pending = ensureProgram(format);
  if (pending.wait_for(std::chrono::seconds::zero()) != std::future_status::ready) {
    return false;
  }
  const auto& program = pending.get();
  const auto extent = texture.extent();
  const size_t plane = size_t(extent.width) * extent.height;
  // Each slab is tightly packed with up to three padding bytes at its end.
  // As for full uploads, a batch always has room for at least one plane.
  const size_t limit = stagingLimit(m_device);
  const size_t target = std::min<uint64_t>(absl::GetFlag(FLAGS_atlas_vk_paging_upload_batch_bytes), limit);
  const size_t capacity = std::clamp<size_t>((target & ~size_t{3}) / plane, 1, extent.depth);
  const size_t bytes = (capacity * plane + 3) & ~size_t{3};
  CHECK_LE(bytes, limit);
  const size_t half = (bytes / 2) & ~size_t{3};
  const bool alternate = capacity < extent.depth && half >= plane;
  const size_t slab = alternate ? half / plane : capacity;
  auto& staging = m_device.immediateUploadStagingBuffer(bytes, vk::BufferUsageFlagBits::eStorageBuffer);
  auto mapped = staging.mapRange(0, bytes);

  auto& device = m_device.context().device();
  const vk::ImageViewUsageCreateInfo usage{.usage = vk::ImageUsageFlagBits::eStorage};
  const auto view = device.createImageView(vk::ImageViewCreateInfo{
    .pNext = &usage,
    .image = texture.image(),
    .viewType = vk::ImageViewType::e3D,
    .format = format,
    .subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1}
  });
  const vk::DescriptorImageInfo dst{.imageView = *view, .imageLayout = vk::ImageLayout::eGeneral};
  const vk::DescriptorBufferInfo src{staging.buffer(), 0, bytes};
  const std::array writes{
    vk::WriteDescriptorSet{.dstSet = *m_set,
                           .dstBinding = 0,
                           .descriptorCount = 1,
                           .descriptorType = kImage,
                           .pImageInfo = &dst },
    vk::WriteDescriptorSet{.dstSet = *m_set,
                           .dstBinding = 1,
                           .descriptorCount = 1,
                           .descriptorType = kBuffer,
                           .pBufferInfo = &src}
  };
  device.updateDescriptorSets(writes, {});
  const std::array sets{*m_set};

  // Submit waits for the previous slab. The final fence precedes destruction
  // of the temporary integer view and reuse of the descriptor set.
  ZVulkanFrameExecutor::ImmediateSubmission submission(m_device.frameExecutor());
  size_t offset = 0;
  for (size_t z = 0; z < extent.depth; z += slab) {
    if (!alternate) {
      submission.wait();
    }
    const size_t depth = std::min(slab, extent.depth - z);
    const size_t count = plane * depth;
    auto* dstBytes = mapped.as<uint8_t>() + offset;
    std::memcpy(dstBytes, pixels + z * plane, count);
    std::memset(dstBytes + count, 0, (4 - count % 4) % 4);
    const Update push{channel, uint32_t(z), uint32_t(offset / 4)};
    submission.submit(
      [&](vk::raii::CommandBuffer& cmd) {
        if (z == 0) {
          texture.transitionLayout(cmd, vk::ImageLayout::eShaderReadOnlyOptimal, vk::ImageLayout::eGeneral);
        }
        const ZVulkanComputePassSpec pass{.pipeline = &program,
                                          .pipelineLayout = &m_layout,
                                          .descriptorSets = sets,
                                          .pushConstantsData = &push,
                                          .pushConstantsSize = sizeof(push),
                                          .pushConstantsStages = kCompute,
                                          .requirePushConstants = true,
                                          .groupX = (extent.width + kWidth - 1) / kWidth,
                                          .groupY = (extent.height + kHeight - 1) / kHeight,
                                          .groupZ = uint32_t(depth)};
        ZVulkanPipelineCommandRecorder(cmd).recordComputePass(pass);
        if (z + depth == extent.depth) {
          texture.transitionLayout(cmd, vk::ImageLayout::eGeneral, vk::ImageLayout::eShaderReadOnlyOptimal);
        }
      },
      "volume_channel");
    if (Z3DPerfCollector::enabled()) {
      Z3DPerfCollector::instance().noteTextureUpload(count, 1);
    }
    if (alternate) {
      offset = half - offset;
    }
  }
  return true;
}

} // namespace nim
