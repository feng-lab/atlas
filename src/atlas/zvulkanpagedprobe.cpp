#include "zvulkanpagedprobe.h"

#include "zexception.h"
#include "zvulkanbindlessdescriptorset.h"
#include "zvulkanbuffer.h"
#include "zvulkancontext.h"
#include "zvulkandevice.h"
#include "zvulkanpipeline.h"
#include "zvulkanpipelinecontext_raii.h"
#include "zvulkanpushconstants.h"
#include "zvulkanshader.h"
#include "zvulkantexture.h"

#include <array>
#include <cstddef>
#include <cstring>
#include <optional>
#include <utility>

namespace nim {
namespace {

constexpr auto kFormat = vk::Format::eR8Unorm;
constexpr auto kPairFormat = vk::Format::eR32G32Sfloat;
constexpr auto kCompute = vk::ShaderStageFlagBits::eCompute;
constexpr auto kFragment = vk::ShaderStageFlagBits::eFragment;
constexpr auto kSampled = vk::DescriptorType::eCombinedImageSampler;
constexpr auto kStorage = vk::DescriptorType::eStorageBuffer;
constexpr auto kHost = vk::MemoryPropertyFlagBits::eHostVisible | vk::MemoryPropertyFlagBits::eHostCoherent;
constexpr auto kOutputUsage = vk::ImageUsageFlagBits::eColorAttachment | vk::ImageUsageFlagBits::eTransferSrc;
constexpr uint32_t kWorkgroupSize = 64; // paged_probe.comp
constexpr uint32_t kHardwareConstant = 72; // PAGED_HARDWARE_INTERPOLATION in paged_image_sample.glslinc

static_assert(offsetof(PagedProbeFragmentPushConstants, cacheIndex) == 16 &&
              offsetof(PagedProbeFragmentPushConstants, width) == 20 &&
              offsetof(PagedProbeFragmentPushConstants, count) == 24);

// The standalone probe has no renderer backend to supply a fullscreen quad.
const std::array kTriangle{glm::vec3(-1.f, -1.f, 0.f), glm::vec3(3.f, -1.f, 0.f), glm::vec3(-1.f, 3.f, 0.f)};

// The std430 arrays have strides of 16 bytes for input and 8 for output.
static_assert(sizeof(glm::vec4) == 16 && sizeof(glm::vec2) == 8);

} // namespace

struct ZVulkanPagedProbe::Impl
{
  ZVulkanContext context;
  std::unique_ptr<ZVulkanDevice> device = context.createDevice();
  vk::raii::Sampler sampler{nullptr};
  vk::raii::DescriptorSetLayout setLayout{nullptr};
  vk::raii::DescriptorPool pool{nullptr};
  vk::raii::PipelineLayout layout{nullptr};
  vk::raii::Pipeline hardware{nullptr};
  vk::raii::Pipeline explicitInterpolation{nullptr};
  vk::Extent3D maxExtent;
  vk::PhysicalDeviceLimits limits;

  vk::raii::DescriptorSetLayout positionsLayout{nullptr};
  std::unique_ptr<ZVulkanShader> fragmentShader;
  std::unique_ptr<ZVulkanBuffer> triangle;
  std::unique_ptr<ZVulkanPipeline> fragmentPipeline;
  vk::Extent3D maxOutputExtent;

  Impl()
  {
    CHECK(device);
    const auto& gpu = context.physicalDevice();
    const auto family = context.queueFamilyIndices().graphicsFamily;
    CHECK(family.has_value());
    if (!(gpu.getQueueFamilyProperties().at(*family).queueFlags & vk::QueueFlagBits::eCompute)) {
      throw ZException("The selected Vulkan graphics queue cannot run the sampling probe");
    }
    if (!(gpu.getFormatProperties(kFormat).optimalTilingFeatures &
          vk::FormatFeatureFlagBits::eSampledImageFilterLinear)) {
      throw ZException("The selected Vulkan device lacks linear R8_UNORM filtering");
    }
    constexpr auto usage = vk::ImageUsageFlagBits::eSampled | vk::ImageUsageFlagBits::eTransferDst;
    maxExtent =
      gpu.getImageFormatProperties(kFormat, vk::ImageType::e3D, vk::ImageTiling::eOptimal, usage, {}).maxExtent;
    limits = gpu.getProperties().limits;

    // Match the immutable linear border-zero sampler in ZVulkanContext.
    auto& vkDevice = context.device();
    constexpr auto border = vk::SamplerAddressMode::eClampToBorder;
    sampler = vkDevice.createSampler(vk::SamplerCreateInfo{.magFilter = vk::Filter::eLinear,
                                                           .minFilter = vk::Filter::eLinear,
                                                           .mipmapMode = vk::SamplerMipmapMode::eNearest,
                                                           .addressModeU = border,
                                                           .addressModeV = border,
                                                           .addressModeW = border,
                                                           .borderColor = vk::BorderColor::eFloatTransparentBlack});
    const std::array bindings{
      vk::DescriptorSetLayoutBinding{0, kSampled, 1, kCompute, &*sampler},
      vk::DescriptorSetLayoutBinding{1, kStorage, 1, kCompute},
      vk::DescriptorSetLayoutBinding{2, kStorage, 1, kCompute}
    };
    setLayout = vkDevice.createDescriptorSetLayout(
      vk::DescriptorSetLayoutCreateInfo{.bindingCount = bindings.size(), .pBindings = bindings.data()});
    // Ordinary Atlas pools reserve no combined samplers. This private pool
    // serves one synchronous dispatch or draw at a time. Set 0 for graphics
    // comes from the device's ordinary bindless table.
    const std::array sizes{
      vk::DescriptorPoolSize{kSampled, 1},
      vk::DescriptorPoolSize{kStorage, 2}
    };
    pool = vkDevice.createDescriptorPool(
      vk::DescriptorPoolCreateInfo{.flags = vk::DescriptorPoolCreateFlagBits::eFreeDescriptorSet,
                                   .maxSets = 1,
                                   .poolSizeCount = sizes.size(),
                                   .pPoolSizes = sizes.data()});

    constexpr vk::PushConstantRange range{kCompute, 0, sizeof(glm::vec4)};
    layout = vkDevice.createPipelineLayout(vk::PipelineLayoutCreateInfo{.setLayoutCount = 1,
                                                                        .pSetLayouts = &*setLayout,
                                                                        .pushConstantRangeCount = 1,
                                                                        .pPushConstantRanges = &range});
    const auto path = ZVulkanShader::spirvResourcePath(QStringLiteral("paged_probe.comp.spv"));
    const auto words = ZVulkanShader::readSPIRVFile(path);
    if (words.empty()) {
      throw ZException("Empty Vulkan paged probe shader");
    }
    const auto module = vkDevice.createShaderModule(
      vk::ShaderModuleCreateInfo{.codeSize = words.size() * sizeof(uint32_t), .pCode = words.data()});
    const auto createPipeline = [&](uint32_t filtered) {
      const vk::SpecializationMapEntry entry{kHardwareConstant, 0, sizeof(filtered)};
      const vk::SpecializationInfo spec{1, &entry, sizeof(filtered), &filtered};
      const vk::PipelineShaderStageCreateInfo stage{.stage = kCompute,
                                                    .module = *module,
                                                    .pName = "main",
                                                    .pSpecializationInfo = &spec};
      return vkDevice.createComputePipeline(context.pipelineCache(),
                                            vk::ComputePipelineCreateInfo{.stage = stage, .layout = *layout});
    };
    hardware = createPipeline(1u);
    explicitInterpolation = createPipeline(0u);
  }

  void prepareFragment()
  {
    if (fragmentPipeline) {
      return;
    }
    maxOutputExtent =
      context.physicalDevice()
        .getImageFormatProperties(kPairFormat, vk::ImageType::e2D, vk::ImageTiling::eOptimal, kOutputUsage, {})
        .maxExtent;
    device->prepareBindlessDescriptorState();
    constexpr vk::DescriptorSetLayoutBinding positions{0, kStorage, 1, kFragment};
    positionsLayout = context.device().createDescriptorSetLayout(
      vk::DescriptorSetLayoutCreateInfo{.bindingCount = 1, .pBindings = &positions});
    fragmentShader =
      std::make_unique<ZVulkanShader>(*device,
                                      ZVulkanShader::spirvResourcePath(QStringLiteral("pass.vert.spv")),
                                      ZVulkanShader::spirvResourcePath(QStringLiteral("paged_probe.frag.spv")));
    constexpr uint32_t filtered = 1u;
    constexpr vk::SpecializationMapEntry entry{kHardwareConstant, 0, sizeof(filtered)};
    std::vector<uint8_t> data(sizeof(filtered));
    std::memcpy(data.data(), &filtered, sizeof(filtered));
    fragmentShader->setSpecializationConstants(kFragment, {entry}, data);

    triangle = device->createBuffer(sizeof(kTriangle), vk::BufferUsageFlagBits::eVertexBuffer, kHost);
    CHECK(triangle);
    const auto vertices = triangle->mapRange(0, triangle->size());
    std::memcpy(vertices.data(), kTriangle.data(), sizeof(kTriangle));
    constexpr vk::VertexInputBindingDescription binding{0, sizeof(glm::vec3), vk::VertexInputRate::eVertex};
    constexpr vk::VertexInputAttributeDescription position{0, 0, vk::Format::eR32G32B32Sfloat, 0};
    const vk::PipelineVertexInputStateCreateInfo vertexInput{.vertexBindingDescriptionCount = 1,
                                                             .pVertexBindingDescriptions = &binding,
                                                             .vertexAttributeDescriptionCount = 1,
                                                             .pVertexAttributeDescriptions = &position};
    auto pipeline = device->createPipeline(*fragmentShader, vertexInput);
    CHECK(pipeline);
    pipeline->setDescriptorSetLayouts({device->bindlessSampledImageDescriptorSetLayout(), *positionsLayout});
    pipeline->setPushConstantRanges({
      vk::PushConstantRange{kFragment, 0, sizeof(PagedProbeFragmentPushConstants)}
    });
    pipeline->setAttachmentFormats({kPairFormat}, std::nullopt);
    pipeline->setCullMode(vk::CullModeFlagBits::eNone);
    pipeline->setDepthTestEnable(false);
    pipeline->setDepthWriteEnable(false);
    pipeline->create();
    fragmentPipeline = std::move(pipeline);
  }

  auto upload(glm::uvec3 extent, std::span<const uint8_t> texels, std::span<const glm::vec4> inputs)
  {
    CHECK(glm::all(glm::greaterThan(extent, glm::uvec3(0u))));
    CHECK(!inputs.empty() && inputs.size() % 2 == 0);
    if (extent.x > maxExtent.width || extent.y > maxExtent.height || extent.z > maxExtent.depth) {
      throw ZException("Vulkan paged probe texture exceeds the selected device's R8 3D image limit");
    }
    CHECK_EQ(texels.size(), size_t(extent.x) * extent.y * extent.z);
    if (inputs.size_bytes() > limits.maxStorageBufferRange) {
      throw ZException("Vulkan paged probe input exceeds the selected device's storage buffer limit");
    }
    auto info = ZVulkanTexture::CreateInfo::make3D(extent.x, extent.y, extent.z, kFormat);
    info.createDefaultSampler = false;
    auto texture = device->createTexture(info);
    CHECK(texture);
    texture->uploadData(texels.data(), texels.size_bytes(), vk::ImageLayout::eShaderReadOnlyOptimal);
    auto input = device->createBuffer(inputs.size_bytes(), vk::BufferUsageFlagBits::eStorageBuffer, kHost);
    CHECK(input);
    const auto mapped = input->mapRange(0, input->size());
    std::memcpy(mapped.data(), inputs.data(), inputs.size_bytes());
    return std::pair{std::move(texture), std::move(input)};
  }
};

ZVulkanPagedProbe::ZVulkanPagedProbe()
  : m_impl(std::make_unique<Impl>())
{}

ZVulkanPagedProbe::~ZVulkanPagedProbe() = default;

QJsonObject ZVulkanPagedProbe::deviceInfo() const
{
  m_impl->device->checkOwnerThread("query Vulkan paged probe device");
  auto& context = m_impl->context;
  const auto properties =
    context.physicalDevice().getProperties2<vk::PhysicalDeviceProperties2, vk::PhysicalDeviceDriverProperties>();
  const auto& gpu = properties.get<vk::PhysicalDeviceProperties2>().properties;
  const auto& driver = properties.get<vk::PhysicalDeviceDriverProperties>();
  return {
    {QStringLiteral("name"),                  QString::fromUtf8(gpu.deviceName.data())          },
    {QStringLiteral("selectedIndex"),         static_cast<qint64>(context.selectedDeviceIndex())},
    {QStringLiteral("vendorId"),              qint64(gpu.vendorID)                              },
    {QStringLiteral("deviceId"),              qint64(gpu.deviceID)                              },
    {QStringLiteral("deviceType"),            qint64(gpu.deviceType)                            },
    {QStringLiteral("apiVersion"),            qint64(gpu.apiVersion)                            },
    {QStringLiteral("driverId"),              qint64(driver.driverID)                           },
    {QStringLiteral("driverVersion"),         qint64(gpu.driverVersion)                         },
    {QStringLiteral("driverName"),            QString::fromUtf8(driver.driverName.data())       },
    {QStringLiteral("driverInfo"),            QString::fromUtf8(driver.driverInfo.data())       },
    {QStringLiteral("subTexelPrecisionBits"), qint64(gpu.limits.subTexelPrecisionBits)          }
  };
}

std::vector<glm::vec2> ZVulkanPagedProbe::sample(glm::uvec3 extent,
                                                 std::span<const uint8_t> texels,
                                                 std::span<const glm::vec4> inputs,
                                                 float steps)
{
  auto& device = *m_impl->device;
  device.checkOwnerThread("sample Vulkan paged probe");
  CHECK(steps == 0.f || steps == 256.f || steps == 8192.f);
  const size_t count = inputs.size() / 2;
  const size_t groups = (count + kWorkgroupSize - 1) / kWorkgroupSize;
  if (groups > m_impl->limits.maxComputeWorkGroupCount[0]) {
    throw ZException("Vulkan paged probe input exceeds the selected device's dispatch limit");
  }

  auto [texture, input] = m_impl->upload(extent, texels, inputs);
  constexpr auto storage = vk::BufferUsageFlagBits::eStorageBuffer;
  auto output = device.createBufferInPool(count * sizeof(glm::vec2), storage, kHost, device.readbackStagingPool());
  CHECK(output);
  // Mark every unwritten lane as NaN, even when VMA reuses an earlier result.
  const auto readback = output->mapRange(0, output->size());
  std::memset(readback.data(), 0xff, output->size());

  auto& vkDevice = m_impl->context.device();
  const auto sets = vkDevice.allocateDescriptorSets(vk::DescriptorSetAllocateInfo{.descriptorPool = *m_impl->pool,
                                                                                  .descriptorSetCount = 1,
                                                                                  .pSetLayouts = &*m_impl->setLayout});
  CHECK_EQ(sets.size(), 1u);
  const std::array descriptors{*sets.front()};
  const vk::DescriptorImageInfo imageInfo{.imageView = texture->imageView(), .imageLayout = texture->layout()};
  const vk::DescriptorBufferInfo inputInfo{input->buffer(), 0, input->size()};
  const vk::DescriptorBufferInfo outputInfo{output->buffer(), 0, output->size()};
  const std::array writes{
    vk::WriteDescriptorSet{.dstSet = descriptors[0],
                           .dstBinding = 0,
                           .descriptorCount = 1,
                           .descriptorType = kSampled,
                           .pImageInfo = &imageInfo  },
    vk::WriteDescriptorSet{.dstSet = descriptors[0],
                           .dstBinding = 1,
                           .descriptorCount = 1,
                           .descriptorType = kStorage,
                           .pBufferInfo = &inputInfo },
    vk::WriteDescriptorSet{.dstSet = descriptors[0],
                           .dstBinding = 2,
                           .descriptorCount = 1,
                           .descriptorType = kStorage,
                           .pBufferInfo = &outputInfo}
  };
  CHECK(device.descriptorSetWritesAllowed());
  vkDevice.updateDescriptorSets(writes, {});

  const glm::vec4 scale(1.f / glm::vec3(extent), steps);
  const ZVulkanComputePassSpec pass{.pipeline = steps > 0.f ? &m_impl->hardware : &m_impl->explicitInterpolation,
                                    .pipelineLayout = &m_impl->layout,
                                    .descriptorSets = descriptors,
                                    .pushConstantsData = &scale,
                                    .pushConstantsSize = sizeof(scale),
                                    .pushConstantsStages = kCompute,
                                    .requirePushConstants = true,
                                    .groupX = static_cast<uint32_t>(groups)};
  device.frameExecutor().executeImmediate(
    [&](vk::raii::CommandBuffer& cmd) {
      ZVulkanPipelineCommandRecorder(cmd).recordComputePass(pass);
      const vk::MemoryBarrier2 barrier{.srcStageMask = vk::PipelineStageFlagBits2::eComputeShader,
                                       .srcAccessMask = vk::AccessFlagBits2::eShaderWrite,
                                       .dstStageMask = vk::PipelineStageFlagBits2::eHost,
                                       .dstAccessMask = vk::AccessFlagBits2::eHostRead};
      cmd.pipelineBarrier2(vk::DependencyInfo{.memoryBarrierCount = 1, .pMemoryBarriers = &barrier});
    },
    "paged_probe");

  std::vector<glm::vec2> result(count);
  std::memcpy(result.data(), readback.data(), output->size());
  return result;
}

std::vector<glm::vec2> ZVulkanPagedProbe::sampleFragment(glm::uvec3 extent,
                                                         std::span<const uint8_t> texels,
                                                         std::span<const glm::vec4> inputs,
                                                         float steps)
{
  auto& device = *m_impl->device;
  device.checkOwnerThread("draw Vulkan paged probe");
  CHECK(steps == 256.f || steps == 8192.f);
  m_impl->prepareFragment();
  auto [texture, input] = m_impl->upload(extent, texels, inputs);
  // Match the OpenGL readback layout. Draw the final partial row as well.
  constexpr uint32_t width = 256;
  const size_t count = inputs.size() / 2;
  const size_t rows = (count + width - 1) / width;
  const auto& limits = m_impl->limits;
  if (width > m_impl->maxOutputExtent.width || rows > m_impl->maxOutputExtent.height ||
      width > limits.maxFramebufferWidth || rows > limits.maxFramebufferHeight ||
      width > limits.maxViewportDimensions[0] || rows > limits.maxViewportDimensions[1]) {
    throw ZException("Vulkan paged probe output exceeds the selected device's RG32F framebuffer limits");
  }
  const uint32_t height = static_cast<uint32_t>(rows);
  auto info = ZVulkanTexture::CreateInfo::make2D(width, height, kPairFormat, kOutputUsage);
  info.createDefaultSampler = false;
  auto output = device.createTexture(info);
  auto staging = device.createBufferInPool(width * rows * sizeof(glm::vec2),
                                           vk::BufferUsageFlagBits::eTransferDst,
                                           kHost,
                                           device.readbackStagingPool());
  CHECK(output && staging);

  // Hold the slot through the immediate submission's fence. Both descriptor
  // sets are complete before command recording, including the cache index.
  auto frame = device.frameExecutor().beginFrame();
  device.beginBindlessFrameSlot(frame);
  auto& table = device.bindlessSampledImagesForFrame(frame);
  const auto index =
    table.registerTexture({.kind = ZVulkanBindlessDescriptorSet::Kind::Texture3D, .texture = texture.get()});
  CHECK_NE(index, 0u);
  auto& vkDevice = m_impl->context.device();
  const auto sets =
    vkDevice.allocateDescriptorSets(vk::DescriptorSetAllocateInfo{.descriptorPool = *m_impl->pool,
                                                                  .descriptorSetCount = 1,
                                                                  .pSetLayouts = &*m_impl->positionsLayout});
  CHECK_EQ(sets.size(), 1u);
  const std::array descriptors{table.descriptorSet(), *sets.front()};
  const vk::DescriptorBufferInfo records{input->buffer(), 0, input->size()};
  const vk::WriteDescriptorSet write{.dstSet = descriptors[1],
                                     .dstBinding = 0,
                                     .descriptorCount = 1,
                                     .descriptorType = kStorage,
                                     .pBufferInfo = &records};
  CHECK(device.descriptorSetWritesAllowed());
  vkDevice.updateDescriptorSets(write, {});

  ZVulkanAttachmentInfo attachment{.image = output->image(),
                                   .view = output->imageView(),
                                   .format = kPairFormat,
                                   .finalLayout = vk::ImageLayout::eTransferSrcOptimal,
                                   .trackingTexture = output.get()};
  // A missed pixel must fail the normalized sample check, even on a reused allocation.
  attachment.clearValue.color = vk::ClearColorValue(std::array{-1.f, -1.f, 0.f, 0.f});
  const ZVulkanRenderingSegmentSpec segment{
    .renderArea = {{0, 0}, {width, height}},
    .colorAttachments = {attachment}
  };
  const vk::Viewport viewport{.width = float(width), .height = float(height), .maxDepth = 1.f};
  const PagedProbeFragmentPushConstants constants{glm::vec4(1.f / glm::vec3(extent), steps),
                                                  index,
                                                  width,
                                                  static_cast<uint32_t>(count)};
  const std::array vertices{m_impl->triangle->buffer()};
  constexpr std::array offsets{vk::DeviceSize{0}};
  const ZVulkanGraphicsDrawSpec draw{
    .pipelineHandle = m_impl->fragmentPipeline->pipelineHandle(),
    .pipelineLayoutHandle = m_impl->fragmentPipeline->pipelineLayoutHandle(),
    .descriptorSets = descriptors,
    .vertexBuffers = vertices,
    .vertexOffsets = offsets,
    .pushConstantsData = &constants,
    .pushConstantsSize = sizeof(constants),
    .pushConstantsStages = kFragment,
    .requirePushConstants = true,
    .viewports = {&viewport,           1},
    .scissors = {&segment.renderArea, 1},
    .vertexCount = static_cast<uint32_t>(kTriangle.size())
  };
  device.frameExecutor().executeImmediate(
    [&](vk::raii::CommandBuffer& cmd) {
      ZVulkanPipelineCommandRecorder recorder(cmd);
      recorder.beginRenderingSegment(segment);
      recorder.recordGraphicsDraw(draw);
      recorder.endRenderingSegment(segment);
      CHECK(output->layout() == vk::ImageLayout::eTransferSrcOptimal);
      const vk::BufferImageCopy region{
        .imageSubresource = {vk::ImageAspectFlagBits::eColor, 0, 0, 1},
        .imageExtent = {width, height, 1}
      };
      cmd.copyImageToBuffer(output->image(), output->layout(), staging->buffer(), region);
      const vk::MemoryBarrier2 barrier{.srcStageMask = vk::PipelineStageFlagBits2::eTransfer,
                                       .srcAccessMask = vk::AccessFlagBits2::eTransferWrite,
                                       .dstStageMask = vk::PipelineStageFlagBits2::eHost,
                                       .dstAccessMask = vk::AccessFlagBits2::eHostRead};
      cmd.pipelineBarrier2(vk::DependencyInfo{.memoryBarrierCount = 1, .pMemoryBarriers = &barrier});
    },
    "paged_probe_fragment");
  const auto readback = staging->mapRange(0, staging->size());
  std::vector<glm::vec2> result(count);
  std::memcpy(result.data(), readback.data(), count * sizeof(glm::vec2));
  return result;
}

} // namespace nim
