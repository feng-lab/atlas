#include "zvulkantexture.h"
#include "zvulkanimageblockuploader.h"
#include "zvulkanpackedvolumeupdater.h"
#include "z3dperfcollector.h"
#include "zcommandlineflags.h"
#include "zvulkanlayoutstate.h"
#include "zvulkandevice.h"
#include "zvulkanbuffer.h"
#include "zvulkancontext.h"
#include "zvulkanframeexecutor.h"
#include "zvulkanmemoryutils.h"
#include "zvulkanresidencymanager.h"
#include "zimg.h"
#include "zimgformat.h"
#include "zglmutils.h"

#include <glm/gtc/packing.hpp>
#include "zexception.h"
#include "zlog.h"

#include <QString>
#include <unordered_map>
#include <algorithm>
#include <cstring>
#include <type_traits>
#include <limits>
#include <utility>

ABSL_DECLARE_FLAG(uint64_t, atlas_vk_paging_upload_batch_bytes);

namespace nim {
namespace {
vk::ImageAspectFlags defaultAspectMask(vk::Format format)
{
  switch (format) {
    case vk::Format::eD16Unorm:
    case vk::Format::eX8D24UnormPack32:
    case vk::Format::eD32Sfloat:
      return vk::ImageAspectFlagBits::eDepth;
    case vk::Format::eS8Uint:
      return vk::ImageAspectFlagBits::eStencil;
    case vk::Format::eD16UnormS8Uint:
    case vk::Format::eD24UnormS8Uint:
    case vk::Format::eD32SfloatS8Uint:
      return vk::ImageAspectFlagBits::eDepth | vk::ImageAspectFlagBits::eStencil;
    default:
      return vk::ImageAspectFlagBits::eColor;
  }
}

vk::ImageCreateFlags createFlagsForView(vk::ImageViewType viewType)
{
  vk::ImageCreateFlags flags{};
  if (viewType == vk::ImageViewType::eCube || viewType == vk::ImageViewType::eCubeArray) {
    flags |= vk::ImageCreateFlagBits::eCubeCompatible;
  }
  return flags;
}

bool isAspectValidForFormat(vk::Format format, vk::ImageAspectFlags aspect)
{
  // Allow subset of the permitted aspects for combined depth-stencil formats.
  switch (format) {
    case vk::Format::eD16Unorm:
    case vk::Format::eX8D24UnormPack32:
    case vk::Format::eD32Sfloat:
      return aspect == vk::ImageAspectFlagBits::eDepth;
    case vk::Format::eS8Uint:
      return aspect == vk::ImageAspectFlagBits::eStencil;
    case vk::Format::eD16UnormS8Uint:
    case vk::Format::eD24UnormS8Uint:
    case vk::Format::eD32SfloatS8Uint: {
      const auto allowed = vk::ImageAspectFlagBits::eDepth | vk::ImageAspectFlagBits::eStencil;
      return (aspect & ~allowed) == vk::ImageAspectFlags{}; // only depth/stencil bits allowed
    }
    default: // all color formats
      return aspect == vk::ImageAspectFlagBits::eColor;
  }
}

uint64_t checkedMul(uint64_t lhs, uint64_t rhs)
{
  if (lhs == 0u || rhs == 0u) {
    return 0u;
  }
  if (lhs > std::numeric_limits<uint64_t>::max() / rhs) {
    return std::numeric_limits<uint64_t>::max();
  }
  return lhs * rhs;
}

uint64_t bytesPerTexel(vk::Format format)
{
  constexpr uint64_t kConservativeUnknownFormatBytesPerTexel = 16u;
  switch (format) {
    case vk::Format::eR8Unorm:
    case vk::Format::eR8Uint:
    case vk::Format::eR8Sint:
      return 1u;
    case vk::Format::eR8G8Unorm:
    case vk::Format::eR16Unorm:
    case vk::Format::eR16Sfloat:
      return 2u;
    case vk::Format::eR32Sfloat:
    case vk::Format::eR32Uint:
    case vk::Format::eR8G8B8A8Unorm:
    case vk::Format::eB8G8R8A8Unorm:
    case vk::Format::eD24UnormS8Uint:
    case vk::Format::eD32Sfloat:
      return 4u;
    case vk::Format::eR16G16B16A16Unorm:
    case vk::Format::eR16G16B16A16Sfloat:
    case vk::Format::eR32G32Sfloat:
    case vk::Format::eD32SfloatS8Uint:
      return 8u;
    case vk::Format::eR32G32B32A32Sfloat:
    case vk::Format::eR32G32B32A32Uint:
      return 16u;
    default:
      return kConservativeUnknownFormatBytesPerTexel;
  }
}

uint64_t sampleCount(vk::SampleCountFlagBits samples)
{
  switch (samples) {
    case vk::SampleCountFlagBits::e1:
      return 1u;
    case vk::SampleCountFlagBits::e2:
      return 2u;
    case vk::SampleCountFlagBits::e4:
      return 4u;
    case vk::SampleCountFlagBits::e8:
      return 8u;
    case vk::SampleCountFlagBits::e16:
      return 16u;
    case vk::SampleCountFlagBits::e32:
      return 32u;
    case vk::SampleCountFlagBits::e64:
      return 64u;
  }
  return 1u;
}

bool pinForTransfer(ZVulkanDevice& device, ZVulkanTexture& texture)
{
  // Restore and eviction may already hold the residency lock during allocation recovery.
  return !device.allocationRecoveryScopeActive() && device.residencyManager().pinIfManaged(&texture);
}

class ScopedManagedTexturePin
{
public:
  ScopedManagedTexturePin(ZVulkanDevice& device, ZVulkanTexture& texture)
    : m_device(&device)
    , m_texture(&texture)
    , m_pinned(pinForTransfer(device, texture))
  {}

  ScopedManagedTexturePin(const ScopedManagedTexturePin&) = delete;
  ScopedManagedTexturePin& operator=(const ScopedManagedTexturePin&) = delete;

  ~ScopedManagedTexturePin()
  {
    if (m_pinned) {
      CHECK(m_device != nullptr);
      m_device->residencyManager().unpinIfManaged(m_texture);
    }
  }

private:
  ZVulkanDevice* m_device = nullptr;
  ZVulkanTexture* m_texture = nullptr;
  bool m_pinned = false;
};

} // namespace

struct ZVulkanTexture::DeferredResources
{
  explicit DeferredResources(VmaAllocator allocator_)
    : allocator(allocator_)
  {
    CHECK(allocator != nullptr);
  }

  ~DeferredResources()
  {
    // Vulkan views must die before the image/allocation they reference.
    layerImageViews.clear();
    layerDepthViews.clear();
    layerStencilViews.clear();
    genericAspectViews.clear();
    depthAspectView.reset();
    stencilAspectView.reset();
    imageView.reset();
    sampler.reset();
    if (image != vk::Image{} && imageAllocation != nullptr) {
      vmaDestroyImage(allocator, image, imageAllocation);
      image = vk::Image{};
      imageAllocation = nullptr;
    }
  }

  void takeFrom(ZVulkanTexture& texture) noexcept
  {
    CHECK(image == vk::Image{});
    CHECK(imageAllocation == nullptr);
    CHECK(!imageView.has_value());
    CHECK(!sampler.has_value());
    CHECK(!depthAspectView.has_value());
    CHECK(!stencilAspectView.has_value());
    CHECK(layerImageViews.empty());
    CHECK(layerDepthViews.empty());
    CHECK(layerStencilViews.empty());
    CHECK(genericAspectViews.empty());

    image = std::exchange(texture.m_image, vk::Image{});
    imageAllocation = std::exchange(texture.m_imageAllocation, nullptr);
    imageView.swap(texture.m_imageView);
    sampler.swap(texture.m_sampler);
    depthAspectView.swap(texture.m_depthAspectView);
    stencilAspectView.swap(texture.m_stencilAspectView);
    layerImageViews.swap(texture.m_layerImageViews);
    layerDepthViews.swap(texture.m_layerDepthViews);
    layerStencilViews.swap(texture.m_layerStencilViews);
    genericAspectViews.swap(texture.m_genericAspectViews);
  }

  VmaAllocator allocator = nullptr;
  vk::Image image{};
  VmaAllocation imageAllocation = nullptr;
  std::optional<vk::raii::ImageView> imageView;
  std::optional<vk::raii::Sampler> sampler;
  std::optional<vk::raii::ImageView> depthAspectView;
  std::optional<vk::raii::ImageView> stencilAspectView;
  std::vector<std::optional<vk::raii::ImageView>> layerImageViews;
  std::vector<std::optional<vk::raii::ImageView>> layerDepthViews;
  std::vector<std::optional<vk::raii::ImageView>> layerStencilViews;
  std::unordered_map<uint32_t, vk::raii::ImageView> genericAspectViews;
};

// ----- CreateInfo helpers ---------------------------------------------------------------------

uint64_t ZVulkanTexture::estimateImageBytes(const ZVulkanTexture::CreateInfo& createInfo)
{
  uint64_t total = 0u;
  uint32_t width = std::max(1u, createInfo.extent.width);
  uint32_t height = std::max(1u, createInfo.extent.height);
  uint32_t depth = std::max(1u, createInfo.extent.depth);
  const uint64_t layers = std::max(1u, createInfo.arrayLayers);
  const uint64_t texelBytes = bytesPerTexel(createInfo.format);
  const uint64_t samples = sampleCount(createInfo.samples);
  const uint32_t levels = std::max(1u, createInfo.mipLevels);
  for (uint32_t level = 0; level < levels; ++level) {
    uint64_t levelBytes = checkedMul(width, height);
    levelBytes = checkedMul(levelBytes, depth);
    levelBytes = checkedMul(levelBytes, layers);
    levelBytes = checkedMul(levelBytes, samples);
    levelBytes = checkedMul(levelBytes, texelBytes);
    if (total > std::numeric_limits<uint64_t>::max() - levelBytes) {
      return std::numeric_limits<uint64_t>::max();
    }
    total += levelBytes;
    width = std::max(1u, width / 2u);
    height = std::max(1u, height / 2u);
    depth = std::max(1u, depth / 2u);
  }
  return total;
}

ZVulkanTexture::CreateInfo ZVulkanTexture::CreateInfo::make1D(uint32_t width,
                                                              vk::Format format,
                                                              vk::ImageUsageFlags usage,
                                                              vk::MemoryPropertyFlags memoryProperties,
                                                              uint32_t mipLevels,
                                                              bool createSampler,
                                                              vk::ImageLayout descriptorLayout)
{
  CreateInfo info;
  info.imageType = vk::ImageType::e1D;
  info.viewType = vk::ImageViewType::e1D;
  info.extent = vk::Extent3D{width, 1u, 1u};
  info.format = format;
  info.mipLevels = std::max(1u, mipLevels);
  info.arrayLayers = 1u;
  info.usage = usage;
  info.memoryProperties = memoryProperties;
  info.aspectMask = defaultAspectMask(format);
  info.createDefaultSampler = createSampler;
  info.descriptorLayout = descriptorLayout;
  return info;
}

ZVulkanTexture::CreateInfo ZVulkanTexture::CreateInfo::make2D(uint32_t width,
                                                              uint32_t height,
                                                              vk::Format format,
                                                              vk::ImageUsageFlags usage,
                                                              vk::MemoryPropertyFlags memoryProperties,
                                                              uint32_t mipLevels,
                                                              bool createSampler,
                                                              vk::ImageLayout descriptorLayout)
{
  CreateInfo info;
  info.imageType = vk::ImageType::e2D;
  info.viewType = vk::ImageViewType::e2D;
  info.extent = vk::Extent3D{width, height, 1u};
  info.format = format;
  info.mipLevels = std::max(1u, mipLevels);
  info.arrayLayers = 1u;
  info.usage = usage;
  info.memoryProperties = memoryProperties;
  info.aspectMask = defaultAspectMask(format);
  info.createDefaultSampler = createSampler;
  info.descriptorLayout = descriptorLayout;
  return info;
}

ZVulkanTexture::CreateInfo ZVulkanTexture::CreateInfo::make2DArray(uint32_t width,
                                                                   uint32_t height,
                                                                   uint32_t arrayLayers,
                                                                   vk::Format format,
                                                                   vk::ImageUsageFlags usage,
                                                                   vk::MemoryPropertyFlags memoryProperties,
                                                                   uint32_t mipLevels,
                                                                   bool createSampler,
                                                                   vk::ImageLayout descriptorLayout)
{
  CreateInfo info;
  info.imageType = vk::ImageType::e2D;
  info.arrayLayers = std::max(1u, arrayLayers);
  // Always create a 2D-array view, even when arrayLayers==1. Many Vulkan shaders
  // (e.g. raycaster layer compositing) unconditionally declare sampler2DArray and
  // rely on consistent view types for correctness.
  info.viewType = vk::ImageViewType::e2DArray;
  info.extent = vk::Extent3D{width, height, 1u};
  info.format = format;
  info.mipLevels = std::max(1u, mipLevels);
  info.usage = usage;
  info.memoryProperties = memoryProperties;
  info.aspectMask = defaultAspectMask(format);
  info.createDefaultSampler = createSampler;
  info.descriptorLayout = descriptorLayout;
  return info;
}

ZVulkanTexture::CreateInfo ZVulkanTexture::CreateInfo::make3D(uint32_t width,
                                                              uint32_t height,
                                                              uint32_t depth,
                                                              vk::Format format,
                                                              vk::ImageUsageFlags usage,
                                                              vk::MemoryPropertyFlags memoryProperties,
                                                              uint32_t mipLevels,
                                                              bool createSampler,
                                                              vk::ImageLayout descriptorLayout)
{
  CreateInfo info;
  info.imageType = vk::ImageType::e3D;
  info.viewType = vk::ImageViewType::e3D;
  info.extent = vk::Extent3D{width, height, depth};
  info.format = format;
  info.mipLevels = std::max(1u, mipLevels);
  info.arrayLayers = 1u;
  info.usage = usage;
  info.memoryProperties = memoryProperties;
  info.aspectMask = defaultAspectMask(format);
  info.createDefaultSampler = createSampler;
  info.descriptorLayout = descriptorLayout;
  return info;
}

ZVulkanTexture::CreateInfo ZVulkanTexture::CreateInfo::makeCube(uint32_t edgeLength,
                                                                vk::Format format,
                                                                uint32_t mipLevels,
                                                                uint32_t cubeCount,
                                                                vk::ImageUsageFlags usage,
                                                                vk::MemoryPropertyFlags memoryProperties,
                                                                bool createSampler,
                                                                vk::ImageLayout descriptorLayout)
{
  if (cubeCount == 0u) {
    throw ZException("Cube texture must have at least one cube");
  }

  CreateInfo info;
  info.imageType = vk::ImageType::e2D;
  info.viewType = cubeCount > 1u ? vk::ImageViewType::eCubeArray : vk::ImageViewType::eCube;
  info.extent = vk::Extent3D{edgeLength, edgeLength, 1u};
  info.format = format;
  info.mipLevels = std::max(1u, mipLevels);
  info.arrayLayers = cubeCount * 6u;
  info.usage = usage;
  info.memoryProperties = memoryProperties;
  info.aspectMask = defaultAspectMask(format);
  info.createDefaultSampler = createSampler;
  info.descriptorLayout = descriptorLayout;
  return info;
}

// ----- Construction ---------------------------------------------------------------------------

ZVulkanTexture::ZVulkanTexture(ZVulkanDevice& device, const CreateInfo& createInfo)
  : m_device(device)
  , m_descriptorIdentity(device.allocateDescriptorIdentity())
  , m_createInfo(createInfo)
  , m_extent(createInfo.extent)
  , m_format(createInfo.format)
  , m_mipLevels(std::max(1u, createInfo.mipLevels))
  , m_arrayLayers(std::max(1u, createInfo.arrayLayers))
  , m_usage(createInfo.usage)
  , m_memoryProperties(createInfo.memoryProperties)
  , m_aspectMask(createInfo.aspectMask == vk::ImageAspectFlags{} ? defaultAspectMask(createInfo.format)
                                                                 : createInfo.aspectMask)
  , m_descriptorLayout(createInfo.descriptorLayout)
  , m_descriptorAspectMask(m_aspectMask)
  , m_currentLayout(createInfo.initialLayout)
{
  try {
    createSampler();
    if (!m_createInfo.deferAllocation) {
      createImage();
      allocateMemory();
      createImageView();
      if (m_arrayLayers > 1u) {
        m_layerImageViews.resize(m_arrayLayers);
        m_layerDepthViews.resize(m_arrayLayers);
        m_layerStencilViews.resize(m_arrayLayers);
      }
    }
  }
  catch (...) {
    releaseDeviceResources();
    throw;
  }
  VLOG(2) << "texture created: " << m_extent.width << "x" << m_extent.height << "x" << m_extent.depth
          << " layers=" << m_arrayLayers;
}

ZVulkanTexture::ZVulkanTexture(ZVulkanDevice& device, uint32_t width, uint32_t height, vk::Format format)
  : ZVulkanTexture(device, CreateInfo::make2D(width, height, format))
{}

ZVulkanTexture::ZVulkanTexture(ZVulkanDevice& device,
                               uint32_t width,
                               uint32_t height,
                               vk::Format format,
                               vk::ImageUsageFlags usage,
                               vk::MemoryPropertyFlags memoryProperties)
  : ZVulkanTexture(device, CreateInfo::make2D(width, height, format, usage, memoryProperties))
{}

ZVulkanTexture::~ZVulkanTexture()
{
  if (m_deferredResources != nullptr) {
    // Device-owned bindless tables can outlive this C++ texture. Transfer every
    // Vulkan handle into the preallocated holder before queuing the identity;
    // relevant frame slots retain the holder until their fences are safe.
    m_deferredResources->takeFrom(*this);
    (void)m_device.retireBindlessTexture(*this, std::static_pointer_cast<void>(m_deferredResources));
    return;
  }

  // Destroy views/samplers first to avoid referencing the image during teardown
  m_layerImageViews.clear();
  m_layerDepthViews.clear();
  m_layerStencilViews.clear();
  m_genericAspectViews.clear();
  m_depthAspectView.reset();
  m_stencilAspectView.reset();
  if (m_imageView) {
    m_imageView.reset();
  }
  if (m_sampler) {
    m_sampler.reset();
  }
  if (m_image && m_imageAllocation) {
    vmaDestroyImage(m_device.allocator(), m_image, m_imageAllocation);
    m_image = vk::Image{};
    m_imageAllocation = nullptr;
  }
}

void ZVulkanTexture::ensureBindlessRetirementResources()
{
  if (m_deferredResources == nullptr) {
    m_deferredResources = std::make_shared<DeferredResources>(m_device.allocator());
  }
}
// ----- Public API -----------------------------------------------------------------------------

uint64_t ZVulkanTexture::allocationSizeBytes() const
{
  if (!m_imageAllocation) {
    return 0;
  }
  VmaAllocationInfo info{};
  vmaGetAllocationInfo(m_device.allocator(), m_imageAllocation, &info);
  return static_cast<uint64_t>(info.size);
}

void ZVulkanTexture::releaseDeviceResources()
{
  if (!resident()) {
    return;
  }

  // Destroy views first to avoid referencing the image during teardown.
  m_layerImageViews.clear();
  m_layerDepthViews.clear();
  m_layerStencilViews.clear();
  m_genericAspectViews.clear();
  m_depthAspectView.reset();
  m_stencilAspectView.reset();
  if (m_imageView) {
    m_imageView.reset();
  }
  // Sampler is independent from the VkImage; keep it to avoid re-creating it
  // on each eviction/restore cycle.

  if (m_image && m_imageAllocation) {
    vmaDestroyImage(m_device.allocator(), m_image, m_imageAllocation);
    m_image = vk::Image{};
    m_imageAllocation = nullptr;
  }

  // With no VkImage, there is no meaningful tracked layout.
  m_currentLayout = vk::ImageLayout::eUndefined;
}

void ZVulkanTexture::recreateDeviceResources()
{
  CHECK(!resident()) << "recreateDeviceResources called on a resident texture";
  CHECK(m_imageAllocation == nullptr) << "recreateDeviceResources called with a live VMA allocation";

  // Reset tracked layout to the create-info initial layout (often UNDEFINED).
  m_currentLayout = m_createInfo.initialLayout;

  try {
    createImage();
    allocateMemory();
    createImageView();
    // Only create a sampler if we don't already have one.
    if (!m_sampler) {
      createSampler();
    }
    if (m_arrayLayers > 1u) {
      m_layerImageViews.resize(m_arrayLayers);
      m_layerDepthViews.resize(m_arrayLayers);
      m_layerStencilViews.resize(m_arrayLayers);
    }
  }
  catch (...) {
    releaseDeviceResources();
    throw;
  }
}

void ZVulkanTexture::resetNonResidentCreateInfo(const CreateInfo& createInfo)
{
  CHECK(!resident()) << "resetNonResidentCreateInfo called on a resident texture";
  CHECK(m_imageAllocation == nullptr) << "resetNonResidentCreateInfo called with a live VMA allocation";

  m_createInfo = createInfo;
  m_extent = createInfo.extent;
  m_format = createInfo.format;
  m_mipLevels = std::max(1u, createInfo.mipLevels);
  m_arrayLayers = std::max(1u, createInfo.arrayLayers);
  m_usage = createInfo.usage;
  m_memoryProperties = createInfo.memoryProperties;
  m_aspectMask =
    createInfo.aspectMask == vk::ImageAspectFlags{} ? defaultAspectMask(createInfo.format) : createInfo.aspectMask;
  m_descriptorLayout = createInfo.descriptorLayout;
  m_descriptorAspectMask = m_aspectMask;
  m_currentLayout = createInfo.initialLayout;

  m_layerImageViews.clear();
  m_layerDepthViews.clear();
  m_layerStencilViews.clear();
  m_genericAspectViews.clear();
  m_depthAspectView.reset();
  m_stencilAspectView.reset();
  m_imageView.reset();
  // Sampler creation is controlled by CreateInfo, so a retargeted nonresident
  // texture must rebuild it from the new contract.
  m_sampler.reset();
}

void ZVulkanTexture::uploadData(const void* data, size_t size, vk::ImageLayout finalLayout)
{
  UploadRegion region{};
  region.finalLayout = finalLayout;
  uploadInternal(data, size, region);
}

void ZVulkanTexture::uploadSubImage(const void* data, size_t size, const UploadRegion& region)
{
  uploadInternal(data, size, region);
}

void ZVulkanTexture::downloadData(void* data, size_t size)
{
  if (!data || size == 0) {
    throw ZException("Invalid download buffer");
  }
  ScopedManagedTexturePin residencyPin(m_device, *this);
  if (!m_image) {
    throw ZException("Texture resources not initialized before download");
  }

  auto stagingBuffer =
    m_device.createBuffer(size,
                          vk::BufferUsageFlagBits::eTransferDst,
                          vk::MemoryPropertyFlagBits::eHostVisible | vk::MemoryPropertyFlagBits::eHostCoherent);

  auto originalLayout = m_currentLayout;
  // Vulkan copies require a single aspect in BufferImageCopy. If this image
  // has combined depth+stencil, prefer copying DEPTH by default.
  auto effectiveAspect = m_aspectMask;
  const auto depthStencilMask = vk::ImageAspectFlagBits::eDepth | vk::ImageAspectFlagBits::eStencil;
  if ((effectiveAspect & depthStencilMask) == depthStencilMask) {
    effectiveAspect = vk::ImageAspectFlagBits::eDepth;
  }
  m_device.frameExecutor().executeImmediate(
    [&](vk::raii::CommandBuffer& cmdBuffer) {
      transitionLayout(cmdBuffer, originalLayout, vk::ImageLayout::eTransferSrcOptimal, effectiveAspect);

      vk::BufferImageCopy region{};
      region.bufferOffset = 0;
      region.bufferRowLength = 0;
      region.bufferImageHeight = 0;
      region.imageSubresource.aspectMask = effectiveAspect;
      region.imageSubresource.mipLevel = 0;
      region.imageSubresource.baseArrayLayer = 0;
      region.imageSubresource.layerCount = m_createInfo.imageType == vk::ImageType::e3D ? 1u : m_arrayLayers;
      region.imageOffset = vk::Offset3D{0, 0, 0};
      region.imageExtent = vk::Extent3D{m_extent.width,
                                        m_extent.height,
                                        m_createInfo.imageType == vk::ImageType::e3D ? m_extent.depth : 1u};

      cmdBuffer.copyImageToBuffer(m_image, vk::ImageLayout::eTransferSrcOptimal, stagingBuffer->buffer(), region);
      vulkanMakeReadbackCopiesHostVisible(cmdBuffer);
      // Do not transition back to an undefined layout; if unknown, return to descriptor layout.
      const vk::ImageLayout restoreLayout =
        (originalLayout == vk::ImageLayout::eUndefined) ? m_descriptorLayout : originalLayout;
      transitionLayout(cmdBuffer, vk::ImageLayout::eTransferSrcOptimal, restoreLayout, effectiveAspect);
    },
    "texture_download");

  void* mapped = stagingBuffer->map(0, size);
  std::memcpy(data, mapped, size);
  stagingBuffer->unmap();
}

void ZVulkanTexture::downloadSubImage(void* data,
                                      size_t size,
                                      vk::Offset3D offset,
                                      vk::Extent3D extent,
                                      vk::ImageAspectFlags aspectMask)
{
  if (!data || size == 0) {
    throw ZException("Invalid download buffer (subimage)");
  }
  ScopedManagedTexturePin residencyPin(m_device, *this);
  if (!m_image) {
    throw ZException("Texture resources not initialized before subimage download");
  }

  auto stagingBuffer =
    m_device.createBuffer(size,
                          vk::BufferUsageFlagBits::eTransferDst,
                          vk::MemoryPropertyFlagBits::eHostVisible | vk::MemoryPropertyFlagBits::eHostCoherent);

  auto originalLayout = m_currentLayout;
  auto aspect = (aspectMask == vk::ImageAspectFlags{}) ? m_aspectMask : aspectMask;
  const auto depthStencilMask = vk::ImageAspectFlagBits::eDepth | vk::ImageAspectFlagBits::eStencil;
  if ((aspect & depthStencilMask) == depthStencilMask) {
    aspect = vk::ImageAspectFlagBits::eDepth;
  }
  m_device.frameExecutor().executeImmediate(
    [&](vk::raii::CommandBuffer& cmdBuffer) {
      transitionLayout(cmdBuffer, originalLayout, vk::ImageLayout::eTransferSrcOptimal, aspect);

      vk::BufferImageCopy region{};
      region.bufferOffset = 0;
      region.bufferRowLength = 0;
      region.bufferImageHeight = 0;
      region.imageSubresource.aspectMask = aspect;
      region.imageSubresource.mipLevel = 0;
      region.imageSubresource.baseArrayLayer = 0;
      region.imageSubresource.layerCount = 1;
      region.imageOffset = offset;
      region.imageExtent = extent;

      cmdBuffer.copyImageToBuffer(m_image, vk::ImageLayout::eTransferSrcOptimal, stagingBuffer->buffer(), region);
      vulkanMakeReadbackCopiesHostVisible(cmdBuffer);
      const vk::ImageLayout restoreLayout =
        (originalLayout == vk::ImageLayout::eUndefined) ? m_descriptorLayout : originalLayout;
      transitionLayout(cmdBuffer, vk::ImageLayout::eTransferSrcOptimal, restoreLayout, aspect);
    },
    "texture_download_subimage");

  void* mapped = stagingBuffer->map(0, size);
  std::memcpy(data, mapped, size);
  stagingBuffer->unmap();
}

void ZVulkanTexture::downloadArrayLayer(void* data, size_t size, uint32_t arrayLayer, vk::ImageAspectFlags aspectMask)
{
  if (!data || size == 0) {
    throw ZException("Invalid download buffer (array layer)");
  }
  ScopedManagedTexturePin residencyPin(m_device, *this);
  if (!m_image) {
    throw ZException("Texture resources not initialized before array-layer download");
  }

  auto stagingBuffer =
    m_device.createBuffer(size,
                          vk::BufferUsageFlagBits::eTransferDst,
                          vk::MemoryPropertyFlagBits::eHostVisible | vk::MemoryPropertyFlagBits::eHostCoherent);

  auto originalLayout = m_currentLayout;
  auto aspect = (aspectMask == vk::ImageAspectFlags{}) ? m_aspectMask : aspectMask;
  const auto depthStencilMask = vk::ImageAspectFlagBits::eDepth | vk::ImageAspectFlagBits::eStencil;
  if ((aspect & depthStencilMask) == depthStencilMask) {
    aspect = vk::ImageAspectFlagBits::eDepth;
  }
  m_device.frameExecutor().executeImmediate(
    [&](vk::raii::CommandBuffer& cmdBuffer) {
      transitionLayout(cmdBuffer, originalLayout, vk::ImageLayout::eTransferSrcOptimal, aspect);

      vk::BufferImageCopy region{};
      region.bufferOffset = 0;
      region.bufferRowLength = 0;
      region.bufferImageHeight = 0;
      region.imageSubresource.aspectMask = aspect;
      region.imageSubresource.mipLevel = 0;
      const uint32_t availableLayers = std::max<uint32_t>(1u, m_arrayLayers);
      region.imageSubresource.baseArrayLayer =
        (m_createInfo.imageType == vk::ImageType::e3D) ? 0u : std::min(arrayLayer, availableLayers - 1u);
      region.imageSubresource.layerCount = 1;
      region.imageOffset = vk::Offset3D{0, 0, 0};
      region.imageExtent = vk::Extent3D{m_extent.width, m_extent.height, 1u};

      cmdBuffer.copyImageToBuffer(m_image, vk::ImageLayout::eTransferSrcOptimal, stagingBuffer->buffer(), region);
      vulkanMakeReadbackCopiesHostVisible(cmdBuffer);
      const vk::ImageLayout restoreLayout =
        (originalLayout == vk::ImageLayout::eUndefined) ? m_descriptorLayout : originalLayout;
      transitionLayout(cmdBuffer, vk::ImageLayout::eTransferSrcOptimal, restoreLayout, aspect);
    },
    "texture_download_layer");

  void* mapped = stagingBuffer->map(0, size);
  std::memcpy(data, mapped, size);
  stagingBuffer->unmap();
}

void ZVulkanTexture::transitionLayout(vk::raii::CommandBuffer& cmdBuffer,
                                      vk::ImageLayout oldLayout,
                                      vk::ImageLayout newLayout,
                                      vk::ImageAspectFlags aspectMask)
{
  const auto aspect = aspectMask == vk::ImageAspectFlags{} ? m_aspectMask : aspectMask;

  if (oldLayout == newLayout) {
    return;
  }

  const auto srcState = layoutStateFor(oldLayout);
  const auto dstState = layoutStateFor(newLayout);

  // Validate aspect/format compatibility early to trip fast if misused.
  CHECK(isAspectValidForFormat(m_format, aspect))
    << fmt::format("Invalid aspect for format in transitionLayout: aspect=0x{:x} fmt={}",
                   static_cast<uint32_t>(aspect),
                   enumOrUnderlying(m_format, 16));

  vk::ImageMemoryBarrier2 barrier{
    .srcStageMask = srcState.stage,
    .srcAccessMask = srcState.access,
    .dstStageMask = dstState.stage,
    .dstAccessMask = dstState.access,
    .oldLayout = oldLayout,
    .newLayout = newLayout,
    .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
    .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
    .image = m_image,
    .subresourceRange = vk::ImageSubresourceRange{aspect, 0, m_mipLevels, 0, m_arrayLayers}
  };

  VLOG(2) << fmt::format("VK layout transition image={} old={} new={} aspect=0x{:x} layers={} mips={}",
                         static_cast<void*>(m_image),
                         enumOrUnderlying(oldLayout),
                         enumOrUnderlying(newLayout),
                         static_cast<uint32_t>(aspect),
                         m_arrayLayers,
                         m_mipLevels);

  vk::DependencyInfo dep{.imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &barrier};
  cmdBuffer.pipelineBarrier2(dep);

  // Update tracked layout regardless of aspect selection; callers often
  // transition a single aspect on D/S images, and we still need an accurate
  // logical current layout for validation and descriptor restores.
  m_currentLayout = newLayout;
}

void ZVulkanTexture::overrideCurrentLayout(vk::ImageLayout layout)
{
  m_currentLayout = layout;
}

vk::DescriptorImageInfo ZVulkanTexture::descriptorInfo() const
{
  return descriptorInfo(m_descriptorLayout, m_descriptorAspectMask);
}

vk::DescriptorImageInfo ZVulkanTexture::descriptorInfo(vk::ImageLayout layoutOverride,
                                                       vk::ImageAspectFlags aspectOverride) const
{
  if (!m_imageView) {
    throw ZException("Descriptor info requested before image view creation");
  }

  const vk::ImageAspectFlags resolvedAspect =
    (aspectOverride == vk::ImageAspectFlags{}) ? m_descriptorAspectMask : aspectOverride;
  CHECK(isAspectValidForFormat(m_format, (resolvedAspect == vk::ImageAspectFlags{} ? m_aspectMask : resolvedAspect)))
    << fmt::format("Invalid aspect for format in descriptorInfo: requested=0x{:x} fmt={}",
                   static_cast<uint32_t>(resolvedAspect),
                   enumOrUnderlying(m_format, 16));

  vk::DescriptorImageInfo info{};
  info.imageView = imageViewForAspect(resolvedAspect);
  info.imageLayout = layoutOverride;
  if (info.imageLayout == vk::ImageLayout::eUndefined) {
    info.imageLayout = m_descriptorLayout;
  }
  info.sampler = m_sampler ? **m_sampler : vk::Sampler{};
  return info;
}

void ZVulkanTexture::setDescriptorLayout(vk::ImageLayout layout)
{
  m_descriptorLayout = layout;

  switch (layout) {
    case vk::ImageLayout::eDepthStencilReadOnlyOptimal:
      // When sampling a depth/stencil image in read-only, Vulkan requires the
      // image view aspect mask to be either DEPTH or STENCIL (not both).
      // Default to DEPTH for descriptors; callers that need stencil should
      // override via setDescriptorAspect() or descriptorInfo(..., STENCIL).
      setDescriptorAspect(vk::ImageAspectFlagBits::eDepth);
      break;
    case vk::ImageLayout::eDepthReadOnlyOptimal:
      setDescriptorAspect(vk::ImageAspectFlagBits::eDepth);
      break;
    case vk::ImageLayout::eStencilReadOnlyOptimal:
      setDescriptorAspect(vk::ImageAspectFlagBits::eStencil);
      break;
    default:
      setDescriptorAspect(vk::ImageAspectFlags{});
      break;
  }
}

void ZVulkanTexture::setDescriptorAspect(vk::ImageAspectFlags aspect)
{
  if (aspect == vk::ImageAspectFlags{} || (aspect & m_aspectMask) != aspect) {
    m_descriptorAspectMask = m_aspectMask;
  } else {
    m_descriptorAspectMask = aspect;
  }
}

vk::Sampler ZVulkanTexture::sampler() const
{
  return m_sampler ? **m_sampler : vk::Sampler{};
}

vk::ImageView ZVulkanTexture::layerImageView(uint32_t layer, vk::ImageAspectFlags aspect) const
{
  if (m_arrayLayers <= 1u) {
    return imageViewForAspect(aspect);
  }
  if (!m_image || !m_imageView || layer >= m_arrayLayers) {
    return vk::ImageView{};
  }

  const vk::ImageAspectFlags resolvedAspect = (aspect == vk::ImageAspectFlags{}) ? m_descriptorAspectMask : aspect;

  auto ensureCacheSized = [&](auto& cache) {
    if (cache.empty()) {
      cache.resize(m_arrayLayers);
    }
  };

  auto& cache = [&]() -> std::vector<std::optional<vk::raii::ImageView>>& {
    if (resolvedAspect == vk::ImageAspectFlagBits::eDepth) {
      ensureCacheSized(m_layerDepthViews);
      return m_layerDepthViews;
    }
    if (resolvedAspect == vk::ImageAspectFlagBits::eStencil) {
      ensureCacheSized(m_layerStencilViews);
      return m_layerStencilViews;
    }
    ensureCacheSized(m_layerImageViews);
    return m_layerImageViews;
  }();

  if (!cache[layer].has_value()) {
    vk::ImageViewCreateInfo viewInfo{};
    viewInfo.image = m_image;
    viewInfo.viewType = vk::ImageViewType::e2D;
    viewInfo.format = m_format;
    viewInfo.components = vk::ComponentMapping{};
    vk::ImageAspectFlags subresourceAspect =
      (resolvedAspect == vk::ImageAspectFlags{}) ? m_descriptorAspectMask : resolvedAspect;
    if (subresourceAspect == vk::ImageAspectFlags{}) {
      subresourceAspect = m_aspectMask;
    }
    viewInfo.subresourceRange.aspectMask = subresourceAspect;
    viewInfo.subresourceRange.baseMipLevel = 0;
    viewInfo.subresourceRange.levelCount = m_mipLevels;
    viewInfo.subresourceRange.baseArrayLayer = layer;
    viewInfo.subresourceRange.layerCount = 1;
    cache[layer].emplace(m_device.context().device(), viewInfo);
  }
  return **cache[layer];
}

vk::ImageView ZVulkanTexture::imageViewForAspect(vk::ImageAspectFlags aspect) const
{
  if (!m_imageView) {
    return vk::ImageView{};
  }

  vk::ImageAspectFlags resolvedAspect = (aspect == vk::ImageAspectFlags{}) ? m_descriptorAspectMask : aspect;
  if (resolvedAspect == vk::ImageAspectFlags{}) {
    resolvedAspect = m_aspectMask;
  }

  if (resolvedAspect == m_aspectMask) {
    return **m_imageView;
  }

  if ((resolvedAspect & m_aspectMask) != resolvedAspect) {
    // Requested aspect not compatible; fall back to default view.
    return **m_imageView;
  }

  auto buildView = [&](vk::ImageAspectFlags aspectMask) {
    vk::ImageViewCreateInfo viewInfo{};
    viewInfo.image = m_image;
    viewInfo.viewType = m_createInfo.viewType;
    viewInfo.format = m_format;
    viewInfo.components = vk::ComponentMapping{};
    viewInfo.subresourceRange.aspectMask = aspectMask;
    viewInfo.subresourceRange.baseMipLevel = 0;
    viewInfo.subresourceRange.levelCount = m_mipLevels;
    viewInfo.subresourceRange.baseArrayLayer = 0;
    viewInfo.subresourceRange.layerCount = m_arrayLayers;
    return vk::raii::ImageView(m_device.context().device(), viewInfo);
  };

  if (resolvedAspect == vk::ImageAspectFlagBits::eDepth) {
    if (!m_depthAspectView.has_value()) {
      m_depthAspectView.emplace(buildView(resolvedAspect));
    }
    return **m_depthAspectView;
  }

  if (resolvedAspect == vk::ImageAspectFlagBits::eStencil) {
    if (!m_stencilAspectView.has_value()) {
      m_stencilAspectView.emplace(buildView(resolvedAspect));
    }
    return **m_stencilAspectView;
  }

  // Fallback: rebuild view for requested aspect on the fly.
  const uint32_t aspectKey = static_cast<uint32_t>(resolvedAspect);
  auto iter = m_genericAspectViews.find(aspectKey);
  if (iter == m_genericAspectViews.end()) {
    iter = m_genericAspectViews.emplace(aspectKey, buildView(resolvedAspect)).first;
  }
  return *iter->second;
}

bool ZVulkanTexture::saveToImage(const QString& filename)
{
  return saveToImage(filename, ImageSaveOptions{});
}

bool ZVulkanTexture::saveToImage(const QString& filename, const ImageSaveOptions& options)
{
  if (filename.isEmpty()) {
    LOG(ERROR) << "saveToImage called with empty filename";
    return false;
  }

  const uint32_t w = width();
  const uint32_t h = height();
  if (w == 0 || h == 0) {
    LOG(ERROR) << "saveToImage received zero-sized texture";
    return false;
  }

  const uint32_t arrayLayerCount = std::max<uint32_t>(1u, m_arrayLayers);
  const uint32_t requestedLayer = options.arrayLayer.value_or(0u);
  if (requestedLayer >= arrayLayerCount) {
    LOG(ERROR) << "saveToImage layer out of range: " << requestedLayer << " (layers=" << arrayLayerCount << ")";
    return false;
  }

  const size_t pixels = static_cast<size_t>(w) * h;
  auto aspect = options.aspectMask == vk::ImageAspectFlags{} ? m_aspectMask : options.aspectMask;
  if (aspect == vk::ImageAspectFlags{}) {
    aspect = defaultAspectMask(m_format);
  }

  auto saveColorImage = [&](auto& buffer, size_t channels) -> bool {
    ZImg src;
    src.wrapData(buffer.data(), w, h, 1, channels);
    try {
      if (channels > 1) {
        ZImg converted(src.info());
        ZImgFormat::CXYZtoXYZC(src, converted);
        if (options.flipY) {
          converted.flip(Dimension::Y);
        }
        converted.save(filename);
        return true;
      }
      if (options.flipY) {
        src.flip(Dimension::Y);
      }
      src.save(filename);
    }
    catch (const ZException& ze) {
      LOG(ERROR) << "saveToImage save failed: " << ze.what();
      return false;
    }
    return true;
  };

  auto saveScalarImage = [&](auto& buffer) -> bool {
    using ValueType = typename std::remove_reference_t<decltype(buffer)>::value_type;
    (void)sizeof(ValueType);
    ZImg img;
    img.wrapData(buffer.data(), w, h, 1);
    try {
      if (options.flipY) {
        img.flip(Dimension::Y);
      }
      img.save(filename);
    }
    catch (const ZException& ze) {
      LOG(ERROR) << "saveToImage save failed: " << ze.what();
      return false;
    }
    return true;
  };

  auto saveFromUint8 = [&](size_t channels, uint32_t layerIndex) -> bool {
    std::vector<uint8_t> data(pixels * channels);
    downloadArrayLayer(data.data(), data.size(), layerIndex, aspect);
    return saveColorImage(data, channels);
  };

  auto saveFromUint16 = [&](size_t channels, uint32_t layerIndex) -> bool {
    std::vector<uint16_t> data(pixels * channels);
    downloadArrayLayer(data.data(), data.size() * sizeof(uint16_t), layerIndex, aspect);
    return saveColorImage(data, channels);
  };

  auto saveFromFloat = [&](size_t channels, uint32_t layerIndex) -> bool {
    std::vector<float> data(pixels * channels);
    downloadArrayLayer(data.data(), data.size() * sizeof(float), layerIndex, aspect);
    return saveColorImage(data, channels);
  };

  auto saveFromHalf = [&](size_t channels, uint32_t layerIndex) -> bool {
    std::vector<uint16_t> halfData(pixels * channels);
    downloadArrayLayer(halfData.data(), halfData.size() * sizeof(uint16_t), layerIndex, aspect);
    std::vector<float> floatData(halfData.size());
    for (size_t i = 0; i < halfData.size(); ++i) {
      floatData[i] = glm::unpackHalf1x16(halfData[i]);
    }
    return saveColorImage(floatData, channels);
  };

  auto saveFromDouble = [&](size_t channels, uint32_t layerIndex) -> bool {
    std::vector<double> data(pixels * channels);
    downloadArrayLayer(data.data(), data.size() * sizeof(double), layerIndex, aspect);
    return saveColorImage(data, channels);
  };

  const auto layer = requestedLayer;
  try {
    switch (m_format) {
      case vk::Format::eR8G8B8A8Unorm:
      case vk::Format::eR8G8B8A8Srgb:
      case vk::Format::eR8G8B8A8Snorm:
      case vk::Format::eB8G8R8A8Unorm:
      case vk::Format::eB8G8R8A8Srgb: {
        if (!saveFromUint8(4u, layer)) {
          return false;
        }
        break;
      }
      case vk::Format::eR8G8B8Unorm:
      case vk::Format::eR8G8B8Srgb:
      case vk::Format::eR8G8B8Snorm:
      case vk::Format::eB8G8R8Unorm:
      case vk::Format::eB8G8R8Srgb: {
        if (!saveFromUint8(3u, layer)) {
          return false;
        }
        break;
      }
      case vk::Format::eR8G8Unorm:
      case vk::Format::eR8G8Snorm:
      case vk::Format::eR8G8Srgb: {
        if (!saveFromUint8(2u, layer)) {
          return false;
        }
        break;
      }
      case vk::Format::eR16G16B16A16Unorm:
      case vk::Format::eR16G16B16A16Snorm: {
        if (!saveFromUint16(4u, layer)) {
          return false;
        }
        break;
      }
      case vk::Format::eR16G16B16Unorm:
      case vk::Format::eR16G16B16Snorm: {
        if (!saveFromUint16(3u, layer)) {
          return false;
        }
        break;
      }
      case vk::Format::eR16G16Unorm:
      case vk::Format::eR16G16Snorm: {
        if (!saveFromUint16(2u, layer)) {
          return false;
        }
        break;
      }
      case vk::Format::eR32G32B32A32Sfloat: {
        if (!saveFromFloat(4u, layer)) {
          return false;
        }
        break;
      }
      case vk::Format::eR32G32B32Sfloat: {
        if (!saveFromFloat(3u, layer)) {
          return false;
        }
        break;
      }
      case vk::Format::eR32G32Sfloat: {
        if (!saveFromFloat(2u, layer)) {
          return false;
        }
        break;
      }
      case vk::Format::eR16G16B16A16Sfloat: {
        if (!saveFromHalf(4u, layer)) {
          return false;
        }
        break;
      }
      case vk::Format::eR16G16B16Sfloat: {
        if (!saveFromHalf(3u, layer)) {
          return false;
        }
        break;
      }
      case vk::Format::eR16G16Sfloat: {
        if (!saveFromHalf(2u, layer)) {
          return false;
        }
        break;
      }
      case vk::Format::eR64G64B64A64Sfloat: {
        if (!saveFromDouble(4u, layer)) {
          return false;
        }
        break;
      }
      case vk::Format::eR64G64B64Sfloat: {
        if (!saveFromDouble(3u, layer)) {
          return false;
        }
        break;
      }
      case vk::Format::eR64G64Sfloat: {
        if (!saveFromDouble(2u, layer)) {
          return false;
        }
        break;
      }
      case vk::Format::eD32Sfloat:
      case vk::Format::eD16Unorm: {
        std::vector<float> depth(pixels);
        if (m_format == vk::Format::eD32Sfloat) {
          downloadArrayLayer(depth.data(), depth.size() * sizeof(float), layer, aspect);
        } else {
          std::vector<uint16_t> raw(pixels);
          downloadArrayLayer(raw.data(), raw.size() * sizeof(uint16_t), layer, aspect);
          constexpr float denom = 65535.0f;
          for (size_t i = 0; i < pixels; ++i) {
            depth[i] = static_cast<float>(raw[i]) / denom;
          }
        }
        if (!saveScalarImage(depth)) {
          return false;
        }
        break;
      }
      case vk::Format::eD32SfloatS8Uint: {
        std::vector<float> depth(pixels);
        downloadArrayLayer(depth.data(), depth.size() * sizeof(float), layer, aspect);
        if (!saveScalarImage(depth)) {
          return false;
        }
        break;
      }
      case vk::Format::eD24UnormS8Uint:
      case vk::Format::eX8D24UnormPack32: {
        std::vector<uint32_t> raw(pixels);
        downloadArrayLayer(raw.data(), raw.size() * sizeof(uint32_t), layer, aspect);
        std::vector<float> depth(pixels);
        constexpr float denom = 16777215.0f;
        for (size_t i = 0; i < pixels; ++i) {
          const uint32_t value = raw[i] & 0x00FFFFFFu;
          depth[i] = static_cast<float>(value) / denom;
        }
        if (!saveScalarImage(depth)) {
          return false;
        }
        break;
      }
      default:
        LOG(ERROR) << "saveToImage unsupported format: " << enumOrUnderlying(m_format, 16);
        return false;
    }
  }
  catch (const std::exception& e) {
    LOG(ERROR) << "saveToImage download failed: " << e.what();
    return false;
  }

  if (arrayLayerCount > 1 || options.arrayLayer.has_value()) {
    LOG(INFO) << "Saved Vulkan texture layer " << layer << " (" << w << "x" << h << ") to image: " << filename;
  } else {
    LOG(INFO) << "Saved Vulkan texture (" << w << "x" << h << ") to image: " << filename;
  }
  return true;
}

bool ZVulkanTexture::saveReadbackToImage(const QString& filename,
                                         vk::Format format,
                                         uint32_t width,
                                         uint32_t height,
                                         const void* data,
                                         size_t bytes,
                                         bool flipY)
{
  if (filename.isEmpty()) {
    LOG(ERROR) << "saveReadbackToImage called with empty filename";
    return false;
  }
  if (!data || bytes == 0) {
    LOG(ERROR) << "saveReadbackToImage called with empty readback buffer";
    return false;
  }
  if (width == 0 || height == 0) {
    LOG(ERROR) << "saveReadbackToImage received zero-sized image";
    return false;
  }

  const size_t pixels = static_cast<size_t>(width) * height;

  auto ensureBytes = [&](size_t needBytes) -> bool {
    if (bytes < needBytes) {
      LOG(ERROR) << "saveReadbackToImage buffer too small: have=" << bytes << " need=" << needBytes
                 << " fmt=" << enumOrUnderlying(format, 16) << " size=" << width << "x" << height;
      return false;
    }
    return true;
  };

  auto saveColorImage = [&](auto& buffer, size_t channels) -> bool {
    ZImg src;
    src.wrapData(buffer.data(), width, height, 1, channels);
    try {
      if (channels > 1) {
        ZImg converted(src.info());
        ZImgFormat::CXYZtoXYZC(src, converted);
        if (flipY) {
          converted.flip(Dimension::Y);
        }
        converted.save(filename);
        return true;
      }
      if (flipY) {
        src.flip(Dimension::Y);
      }
      src.save(filename);
    }
    catch (const ZException& ze) {
      LOG(ERROR) << "saveReadbackToImage save failed: " << ze.what();
      return false;
    }
    return true;
  };

  auto saveScalarImage = [&](auto& buffer) -> bool {
    ZImg img;
    img.wrapData(buffer.data(), width, height, 1);
    try {
      if (flipY) {
        img.flip(Dimension::Y);
      }
      img.save(filename);
    }
    catch (const ZException& ze) {
      LOG(ERROR) << "saveReadbackToImage save failed: " << ze.what();
      return false;
    }
    return true;
  };

  auto saveFromUint8 = [&](size_t channels) -> bool {
    const size_t need = pixels * channels * sizeof(uint8_t);
    if (!ensureBytes(need)) {
      return false;
    }
    std::vector<uint8_t> buffer(pixels * channels);
    std::memcpy(buffer.data(), data, need);
    return saveColorImage(buffer, channels);
  };

  auto saveFromUint16 = [&](size_t channels) -> bool {
    const size_t need = pixels * channels * sizeof(uint16_t);
    if (!ensureBytes(need)) {
      return false;
    }
    std::vector<uint16_t> buffer(pixels * channels);
    std::memcpy(buffer.data(), data, need);
    return saveColorImage(buffer, channels);
  };

  auto saveFromFloat = [&](size_t channels) -> bool {
    const size_t need = pixels * channels * sizeof(float);
    if (!ensureBytes(need)) {
      return false;
    }
    std::vector<float> buffer(pixels * channels);
    std::memcpy(buffer.data(), data, need);
    return saveColorImage(buffer, channels);
  };

  auto saveFromHalf = [&](size_t channels) -> bool {
    const size_t need = pixels * channels * sizeof(uint16_t);
    if (!ensureBytes(need)) {
      return false;
    }
    std::vector<uint16_t> halfData(pixels * channels);
    std::memcpy(halfData.data(), data, need);
    std::vector<float> floatData(halfData.size());
    for (size_t i = 0; i < halfData.size(); ++i) {
      floatData[i] = glm::unpackHalf1x16(halfData[i]);
    }
    return saveColorImage(floatData, channels);
  };

  auto saveFromDouble = [&](size_t channels) -> bool {
    const size_t need = pixels * channels * sizeof(double);
    if (!ensureBytes(need)) {
      return false;
    }
    std::vector<double> buffer(pixels * channels);
    std::memcpy(buffer.data(), data, need);
    return saveColorImage(buffer, channels);
  };

  try {
    switch (format) {
      case vk::Format::eR8G8B8A8Unorm:
      case vk::Format::eR8G8B8A8Srgb:
      case vk::Format::eR8G8B8A8Snorm:
      case vk::Format::eB8G8R8A8Unorm:
      case vk::Format::eB8G8R8A8Srgb:
        return saveFromUint8(4u);
      case vk::Format::eR8G8B8Unorm:
      case vk::Format::eR8G8B8Srgb:
      case vk::Format::eR8G8B8Snorm:
      case vk::Format::eB8G8R8Unorm:
      case vk::Format::eB8G8R8Srgb:
        return saveFromUint8(3u);
      case vk::Format::eR8G8Unorm:
      case vk::Format::eR8G8Snorm:
      case vk::Format::eR8G8Srgb:
        return saveFromUint8(2u);

      case vk::Format::eR16G16B16A16Unorm:
      case vk::Format::eR16G16B16A16Snorm:
        return saveFromUint16(4u);
      case vk::Format::eR16G16B16Unorm:
      case vk::Format::eR16G16B16Snorm:
        return saveFromUint16(3u);
      case vk::Format::eR16G16Unorm:
      case vk::Format::eR16G16Snorm:
        return saveFromUint16(2u);

      case vk::Format::eR32G32B32A32Sfloat:
        return saveFromFloat(4u);
      case vk::Format::eR32G32B32Sfloat:
        return saveFromFloat(3u);
      case vk::Format::eR32G32Sfloat:
        return saveFromFloat(2u);

      case vk::Format::eR16G16B16A16Sfloat:
        return saveFromHalf(4u);
      case vk::Format::eR16G16B16Sfloat:
        return saveFromHalf(3u);
      case vk::Format::eR16G16Sfloat:
        return saveFromHalf(2u);

      case vk::Format::eR64G64B64A64Sfloat:
        return saveFromDouble(4u);
      case vk::Format::eR64G64B64Sfloat:
        return saveFromDouble(3u);
      case vk::Format::eR64G64Sfloat:
        return saveFromDouble(2u);

      case vk::Format::eD32Sfloat:
      case vk::Format::eD32SfloatS8Uint: {
        const size_t need = pixels * sizeof(float);
        if (!ensureBytes(need)) {
          return false;
        }
        std::vector<float> depth(pixels);
        std::memcpy(depth.data(), data, need);
        return saveScalarImage(depth);
      }
      case vk::Format::eD16Unorm: {
        const size_t need = pixels * sizeof(uint16_t);
        if (!ensureBytes(need)) {
          return false;
        }
        std::vector<uint16_t> raw(pixels);
        std::memcpy(raw.data(), data, need);
        std::vector<float> depth(pixels);
        constexpr float denom = 65535.0f;
        for (size_t i = 0; i < pixels; ++i) {
          depth[i] = static_cast<float>(raw[i]) / denom;
        }
        return saveScalarImage(depth);
      }
      case vk::Format::eD24UnormS8Uint:
      case vk::Format::eX8D24UnormPack32: {
        const size_t need = pixels * sizeof(uint32_t);
        if (!ensureBytes(need)) {
          return false;
        }
        std::vector<uint32_t> raw(pixels);
        std::memcpy(raw.data(), data, need);
        std::vector<float> depth(pixels);
        constexpr float denom = 16777215.0f;
        for (size_t i = 0; i < pixels; ++i) {
          const uint32_t value = raw[i] & 0x00FFFFFFu;
          depth[i] = static_cast<float>(value) / denom;
        }
        return saveScalarImage(depth);
      }
      default:
        LOG(ERROR) << "saveReadbackToImage unsupported format: " << enumOrUnderlying(format, 16);
        return false;
    }
  }
  catch (const std::exception& e) {
    LOG(ERROR) << "saveReadbackToImage failed: " << e.what();
    return false;
  }
}

// ----- Private helpers ------------------------------------------------------------------------

void ZVulkanTexture::createImage()
{
  // No-op: image creation is handled by VMA in allocateMemory().
}

void ZVulkanTexture::allocateMemory()
{
  m_device.reclaimBeforeTextureAllocation(m_createInfo, false, "texture_allocate_preallocate");

  vk::ImageCreateInfo imageInfo{};
  imageInfo.flags = createFlagsForView(m_createInfo.viewType) | m_createInfo.flags;
  imageInfo.imageType = m_createInfo.imageType;
  imageInfo.format = m_format;
  imageInfo.extent = m_extent;
  imageInfo.mipLevels = m_mipLevels;
  imageInfo.arrayLayers = m_arrayLayers;
  imageInfo.samples = m_createInfo.samples;
  imageInfo.tiling = m_createInfo.tiling;
  imageInfo.usage = m_usage;
  imageInfo.sharingMode = vk::SharingMode::eExclusive;

  if (m_createInfo.residencyClassHint == ResidencyClassHint::PagedImageCacheR8 ||
      m_createInfo.residencyClassHint == ResidencyClassHint::PagedImageMetadataTexture) {
    // Grid planning counts texels. Check the driver's padded size before VMA can request an illegal
    // allocation, including for the fixed-size page directory. This temporary image has no backing memory.
    const vk::raii::Image probe(m_device.context().device(), imageInfo);
    const auto requiredBytes = probe.getMemoryRequirements().size;
    const auto limit = m_device.maxMemoryAllocationSize();
    if (requiredBytes > limit) {
      throw ZException(fmt::format("Vulkan paging texture {}x{}x{} requires {} bytes, exceeding "
                                   "maxMemoryAllocationSize of {} bytes",
                                   m_extent.width,
                                   m_extent.height,
                                   m_extent.depth,
                                   requiredBytes,
                                   limit));
    }
  }

  VmaAllocationCreateInfo allocCI{};
  // Prefer usage-based auto selection
  allocCI.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
  if (m_memoryProperties & vk::MemoryPropertyFlagBits::eDeviceLocal) {
    allocCI.requiredFlags |= static_cast<VkMemoryPropertyFlags>(vk::MemoryPropertyFlagBits::eDeviceLocal);
  }
  if (m_memoryProperties & vk::MemoryPropertyFlagBits::eHostVisible) {
    allocCI.requiredFlags |= static_cast<VkMemoryPropertyFlags>(vk::MemoryPropertyFlagBits::eHostVisible);
  }
  if (m_memoryProperties & vk::MemoryPropertyFlagBits::eHostCoherent) {
    allocCI.requiredFlags |= static_cast<VkMemoryPropertyFlags>(vk::MemoryPropertyFlagBits::eHostCoherent);
  }

  // Prefer device-local pool for images
  // Choose pool
  VmaPool pool = nullptr;
  if ((m_memoryProperties & vk::MemoryPropertyFlagBits::eDeviceLocal) && m_device.deviceLocalPool() != nullptr) {
    pool = m_device.deviceLocalPool();
  }

  auto tryCreate = [&](VmaPool p, bool dedicated) -> VkResult {
    VmaAllocationCreateInfo ci = allocCI;
    ci.pool = p;
    if (dedicated) {
      ci.flags |= VMA_ALLOCATION_CREATE_DEDICATED_MEMORY_BIT;
      ci.pool = nullptr;
    }
    VkImage img{};
    VkResult r = vmaCreateImage(m_device.allocator(),
                                reinterpret_cast<const VkImageCreateInfo*>(&imageInfo),
                                &ci,
                                &img,
                                &m_imageAllocation,
                                nullptr);
    if (static_cast<vk::Result>(r) == vk::Result::eSuccess) {
      m_image = img;
    }
    return r;
  };

  // Heuristic: prefer dedicated for large images.
  const VkDeviceSize approxSize = static_cast<VkDeviceSize>(estimateImageBytes(m_createInfo));
  bool preferDedicated = (approxSize >= (128ull * 1024ull * 1024ull) / 2); // >=64MiB

  vk::Result res = vk::Result::eErrorInitializationFailed;
  if (preferDedicated) {
    res = static_cast<vk::Result>(tryCreate(nullptr, true));
  } else if (pool != nullptr) {
    res = static_cast<vk::Result>(tryCreate(pool, false));
  }
  if (res != vk::Result::eSuccess) {
    if (!preferDedicated) {
      res = static_cast<vk::Result>(tryCreate(nullptr, true));
    }
    if (res != vk::Result::eSuccess) {
      res = static_cast<vk::Result>(tryCreate(nullptr, false));
    }
  }
  if (res != vk::Result::eSuccess) {
    const auto budget = m_device.deviceLocalBudget();
    throw ZException(fmt::format(
      "Failed to create VMA image after fallbacks: result={} extent={}x{}x{} layers={} mips={} format={} approx_bytes={} device_usage={} device_budget={}",
      enumOrUnderlying(res, 16),
      m_extent.width,
      m_extent.height,
      m_extent.depth,
      m_arrayLayers,
      m_mipLevels,
      enumOrUnderlying(m_format, 16),
      static_cast<uint64_t>(approxSize),
      budget.usageBytes,
      budget.budgetBytes));
  }

  // Track each successful VkImage creation so downstream caches can detect when
  // descriptor image views become stale (e.g., after eviction/recreate).
  ++m_imageGeneration;
  if (!m_device.allocationRecoveryScopeActive()) {
    m_device.enforceTextureAllocationBudgetAfter(m_createInfo, "texture_allocate_postallocate");
  }
}

void ZVulkanTexture::createImageView()
{
  vk::ImageViewCreateInfo viewInfo{};
  viewInfo.image = m_image;
  viewInfo.viewType = m_createInfo.viewType;
  viewInfo.format = m_format;
  viewInfo.subresourceRange.aspectMask = m_aspectMask;
  viewInfo.subresourceRange.baseMipLevel = 0;
  viewInfo.subresourceRange.levelCount = m_mipLevels;
  viewInfo.subresourceRange.baseArrayLayer = 0;
  viewInfo.subresourceRange.layerCount = m_arrayLayers;

  m_imageView.emplace(m_device.context().device(), viewInfo);
}

void ZVulkanTexture::createSampler()
{
  if (m_createInfo.samplerInfo.has_value()) {
    m_sampler.emplace(m_device.context().device(), m_createInfo.samplerInfo.value());
    return;
  }

  if (!m_createInfo.createDefaultSampler || !(m_usage & vk::ImageUsageFlagBits::eSampled)) {
    return;
  }

  vk::SamplerCreateInfo samplerInfo{};
  samplerInfo.magFilter = vk::Filter::eLinear;
  samplerInfo.minFilter = vk::Filter::eLinear;
  samplerInfo.mipmapMode = vk::SamplerMipmapMode::eLinear;
  samplerInfo.addressModeU = vk::SamplerAddressMode::eClampToEdge;
  samplerInfo.addressModeV = vk::SamplerAddressMode::eClampToEdge;
  samplerInfo.addressModeW = vk::SamplerAddressMode::eClampToEdge;
  samplerInfo.mipLodBias = 0.0f;
  samplerInfo.anisotropyEnable = false;
  samplerInfo.maxAnisotropy = 1.0f;
  samplerInfo.compareEnable = false;
  samplerInfo.minLod = 0.0f;
  samplerInfo.maxLod = static_cast<float>(std::max(1u, m_mipLevels) - 1u);
  samplerInfo.borderColor = vk::BorderColor::eFloatOpaqueWhite;

  m_sampler.emplace(m_device.context().device(), samplerInfo);
}

vk::Extent3D ZVulkanTexture::mipExtent(uint32_t mipLevel) const
{
  mipLevel = std::min(mipLevel, m_mipLevels - 1u);
  const uint32_t width = std::max(1u, m_extent.width >> mipLevel);
  const uint32_t height = std::max(1u, m_extent.height >> mipLevel);
  const uint32_t depth = m_createInfo.imageType == vk::ImageType::e3D ? std::max(1u, m_extent.depth >> mipLevel) : 1u;
  return vk::Extent3D{width, height, depth};
}

void ZVulkanTexture::uploadInternal(const void* data, size_t size, const UploadRegion& request)
{
  if (!data || size == 0) {
    throw ZException("Cannot upload empty texture payload");
  }
  ScopedManagedTexturePin residencyPin(m_device, *this);
  if (!m_image) {
    throw ZException("Texture resources not initialized before upload");
  }

  UploadRegion region = request;
  region.mipLevel = std::min(region.mipLevel, m_mipLevels - 1u);

  const auto subresourceExtent = mipExtent(region.mipLevel);

  if (m_createInfo.imageType == vk::ImageType::e3D) {
    region.extent.width = region.extent.width == 0 ? subresourceExtent.width : region.extent.width;
    region.extent.height = region.extent.height == 0 ? subresourceExtent.height : region.extent.height;
    region.extent.depth = region.extent.depth == 0 ? subresourceExtent.depth : region.extent.depth;
    region.layerCount = 1u;
    region.baseArrayLayer = 0u;
  } else {
    region.extent.width = region.extent.width == 0 ? subresourceExtent.width : region.extent.width;
    region.extent.height = region.extent.height == 0 ? subresourceExtent.height : region.extent.height;
    region.extent.depth = 1u;
    region.offset.z = 0;
    const uint32_t remainingLayers = m_arrayLayers - std::min(region.baseArrayLayer, m_arrayLayers - 1u);
    region.layerCount = region.layerCount == 0 ? remainingLayers : region.layerCount;
  }

  if (region.extent.width == 0 || region.extent.height == 0 || region.extent.depth == 0) {
    throw ZException("Upload region has zero extent");
  }

  if (region.offset.x + region.extent.width > subresourceExtent.width ||
      region.offset.y + region.extent.height > subresourceExtent.height) {
    throw ZException("Upload region exceeds image dimensions");
  }

  if (m_createInfo.imageType == vk::ImageType::e3D) {
    if (region.offset.z + region.extent.depth > subresourceExtent.depth) {
      throw ZException("3D upload region exceeds image depth");
    }
  } else {
    if (region.baseArrayLayer >= m_arrayLayers || region.baseArrayLayer + region.layerCount > m_arrayLayers) {
      throw ZException("Upload region exceeds array layer bounds");
    }
  }

  auto& stagingBuffer = m_device.immediateUploadStagingBuffer(size);
  stagingBuffer.copyData(data, size);

  vk::BufferImageCopy copy{};
  copy.bufferRowLength = region.bufferRowLength;
  copy.bufferImageHeight = region.bufferImageHeight;
  copy.imageSubresource =
    vk::ImageSubresourceLayers{m_aspectMask, region.mipLevel, region.baseArrayLayer, region.layerCount};
  copy.imageOffset = region.offset;
  copy.imageExtent = region.extent;
  ZVulkanFrameExecutor::ImmediateSubmission submission(m_device.frameExecutor());
  submitStagedUpload(submission, stagingBuffer.buffer(), size, std::span(&copy, 1), region.finalLayout);
}

uint32_t ZVulkanTexture::volumeComponent(size_t channel) const
{
  if (format() == vk::Format::eR8Unorm) {
    return 0u;
  }
  CHECK(format() == vk::Format::eR8G8Unorm || format() == vk::Format::eR8G8B8A8Unorm);
  CHECK_LT(channel, format() == vk::Format::eR8G8Unorm ? 2u : 4u);
  return static_cast<uint32_t>(channel);
}

void ZVulkanTexture::uploadPackedVolume(std::span<const uint8_t* const> channels, std::optional<uint32_t> changed)
{
  ScopedManagedTexturePin residencyPin(m_device, *this);
  CHECK(m_image && m_createInfo.imageType == vk::ImageType::e3D);
  CHECK(m_extent.width && m_extent.height && m_extent.depth);
  CHECK(channels.size() >= 2 && channels.size() <= 4);
  CHECK(m_format == (channels.size() == 2 ? vk::Format::eR8G8Unorm : vk::Format::eR8G8B8A8Unorm));
  for (const auto* channel : channels) {
    CHECK(channel);
  }

  if ((m_usage & vk::ImageUsageFlagBits::eStorage) && m_device.descriptorSetWritesAllowed()) {
    CHECK(m_createInfo.flags & vk::ImageCreateFlagBits::eMutableFormat);
    auto& updater = m_device.packedVolumeUpdater();
    if (changed) {
      CHECK_LT(*changed, channels.size());
      CHECK(m_currentLayout == vk::ImageLayout::eShaderReadOnlyOptimal);
      if (updater.tryUpdate(*this, *changed, channels[*changed])) {
        return;
      }
    } else {
      // Overlap compilation with the first upload so the first edit can use compute.
      updater.prepare(m_format);
    }
  }

  // Keep at least one whole XY plane. For a multi-slab image, interleave
  // into the other half of the same staging budget while the GPU copies.
  const size_t planeVoxels = static_cast<size_t>(m_extent.width) * m_extent.height;
  const size_t planeBytes = planeVoxels * bytesPerTexel(m_format);
  const uint64_t target =
    std::min<uint64_t>(absl::GetFlag(FLAGS_atlas_vk_paging_upload_batch_bytes), m_device.maxMemoryAllocationSize());
  const size_t capacity = std::clamp<uint64_t>(target / planeBytes, 1u, m_extent.depth);
  const size_t stagingBytes = capacity * planeBytes;
  // An odd-sized RG8 plane can end between four-byte copy offsets.
  const size_t secondOffset = (stagingBytes / 2) & ~size_t{3};
  const bool overlap = capacity < m_extent.depth && secondOffset >= planeBytes;
  const size_t slabDepth = overlap ? secondOffset / planeBytes : capacity;
  const vk::BufferUsageFlags extra =
    (m_usage & vk::ImageUsageFlagBits::eStorage) ? vk::BufferUsageFlagBits::eStorageBuffer : vk::BufferUsageFlags{};
  auto& staging = m_device.immediateUploadStagingBuffer(stagingBytes, extra);
  ZVulkanFrameExecutor::ImmediateSubmission submission(m_device.frameExecutor());
  size_t bufferOffset = 0;
  for (size_t z = 0; z < m_extent.depth; z += slabDepth) {
    if (!overlap) {
      submission.wait();
    }
    const size_t depth = std::min(slabDepth, m_extent.depth - z);
    const size_t bytes = depth * planeBytes;
    const size_t voxels = depth * planeVoxels;
    const size_t offset = z * planeVoxels;
    {
      auto mapped = staging.mapRange(bufferOffset, bytes);
      CHECK(mapped.data());
      auto* dst = mapped.as<uint8_t>();
      const auto* r = channels[0] + offset;
      const auto* g = channels[1] + offset;
      if (channels.size() == 2) {
        for (size_t i = 0; i < voxels; ++i) {
          dst[2 * i] = r[i];
          dst[2 * i + 1] = g[i];
        }
      } else {
        const auto* b = channels[2] + offset;
        const auto* a = channels.size() == 4 ? channels[3] + offset : nullptr;
        for (size_t i = 0; i < voxels; ++i) {
          dst[4 * i] = r[i];
          dst[4 * i + 1] = g[i];
          dst[4 * i + 2] = b[i];
          dst[4 * i + 3] = a ? a[i] : 0u;
        }
      }
    }
    const vk::BufferImageCopy copy{
      .bufferOffset = bufferOffset,
      .imageSubresource = {m_aspectMask, 0u, 0u, 1u},
      .imageOffset = {0, 0, static_cast<int32_t>(z)},
      .imageExtent = {m_extent.width, m_extent.height, static_cast<uint32_t>(depth)}
    };
    // submit waits for the preceding copy before reusing its half on the
    // next iteration. The submission destructor waits for the final copy.
    submitStagedUpload(submission,
                       staging.buffer(),
                       bytes,
                       std::span(&copy, 1),
                       vk::ImageLayout::eShaderReadOnlyOptimal);
    if (overlap) {
      bufferOffset = secondOffset - bufferOffset;
    }
  }
}

ZVulkanTexture::R8Uploads::R8Uploads(ZVulkanTexture& texture)
  : m_texture(texture)
  , m_pinned(pinForTransfer(texture.m_device, texture))
  , m_submission(texture.m_device.frameExecutor())
{}

ZVulkanTexture::R8Uploads::~R8Uploads()
{
  wait();
  if (m_pinned) {
    m_texture.m_device.residencyManager().unpinIfManaged(&m_texture);
  }
}

void ZVulkanTexture::R8Uploads::wait()
{
  m_submission.wait();
  if (m_staging) {
    m_texture.m_device.setImmediateUploadPending(false);
    m_staging = nullptr;
  }
}

void ZVulkanTexture::R8Uploads::upload(vk::Extent3D extent, std::span<const R8BlockUpload> blocks)
{
  CHECK(m_texture.m_createInfo.imageType == vk::ImageType::e3D && m_texture.m_format == vk::Format::eR8Unorm);
  CHECK(m_texture.m_image && !blocks.empty());
  CHECK(extent.width && extent.height && extent.depth);
  CHECK(extent.width <= m_texture.m_extent.width && extent.height <= m_texture.m_extent.height &&
        extent.depth <= m_texture.m_extent.depth);
  const size_t blockBytes = static_cast<size_t>(extent.width) * extent.height * extent.depth;
  // Only copy offsets need alignment. A single volume can have an odd byte count.
  CHECK(blocks.size() == 1 || blockBytes % 4u == 0u) << "Padded R8 brick offsets must be four-byte aligned";
  CHECK_LE(blocks.size(), std::numeric_limits<size_t>::max() / blockBytes);
  const size_t bytes = blocks.size() * blockBytes;

  // Use a disjoint range after the pending copy or wrap to the start.
  // If neither fits, wait before reusing or growing the shared buffer.
  auto& device = m_texture.m_device;
  size_t stagingOffset = 0;
  if (m_staging) {
    if (m_pendingEnd % 4u == 0u && bytes <= m_staging->size() - m_pendingEnd) {
      stagingOffset = m_pendingEnd;
    } else if (bytes > m_pendingBegin) {
      wait();
    }
  }
  auto& staging = m_staging ? *m_staging : device.immediateUploadStagingBuffer(bytes);
  std::vector<vk::BufferImageCopy> regions;
  regions.reserve(blocks.size());
  {
    auto mapped = staging.mapRange(stagingOffset, bytes);
    CHECK(mapped.data());
    for (const auto& block : blocks) {
      CHECK_EQ(block.data.size(), blockBytes);
      const auto& pos = block.offset;
      CHECK(pos.x >= 0 && pos.y >= 0 && pos.z >= 0);
      CHECK(static_cast<uint32_t>(pos.x) <= m_texture.m_extent.width - extent.width &&
            static_cast<uint32_t>(pos.y) <= m_texture.m_extent.height - extent.height &&
            static_cast<uint32_t>(pos.z) <= m_texture.m_extent.depth - extent.depth);
    }

    // Adjacent cache slots along X can share a wide transfer. Interleave their
    // rows directly in staging, keeping gaps and changes of Y or Z separate.
    for (size_t first = 0; first < blocks.size();) {
      const auto& pos = blocks[first].offset;
      auto regionExtent = extent;
      size_t end = first + 1;
      while (end < blocks.size() && blocks[end].offset.y == pos.y && blocks[end].offset.z == pos.z &&
             static_cast<uint32_t>(blocks[end].offset.x) == static_cast<uint32_t>(pos.x) + regionExtent.width) {
        regionExtent.width += extent.width;
        ++end;
      }
      const auto run = blocks.subspan(first, end - first);
      const size_t offset = first * blockBytes;
      auto* dst = mapped.as<uint8_t>() + offset;
      if (run.size() == 1) {
        std::memcpy(dst, run.front().data.data(), blockBytes);
      } else {
        const auto packRows = [&](size_t width) {
          for (size_t row = 0; row < blockBytes; row += width) {
            for (const auto& block : run) {
              std::memcpy(dst, block.data.data() + row, width);
              dst += width;
            }
          }
        };
        // Let the compiler inline the short row copies for 64³ R8 bricks.
        constexpr size_t shortRowBytes = 64;
        if (extent.width == shortRowBytes) {
          packRows(shortRowBytes);
        } else {
          packRows(extent.width);
        }
      }
      regions.push_back(vk::BufferImageCopy{
        .bufferOffset = stagingOffset + offset,
        .imageSubresource = {m_texture.m_aspectMask, 0u, 0u, 1u},
        .imageOffset = pos,
        .imageExtent = regionExtent
      });
      first = end;
    }
  }
  m_texture.submitStagedUpload(m_submission, staging.buffer(), bytes, regions, vk::ImageLayout::eShaderReadOnlyOptimal);
  // submit() waits for the previous copy after packing this batch.
  if (!m_staging) {
    device.setImmediateUploadPending(true);
    m_staging = &staging;
  }
  m_pendingBegin = stagingOffset;
  m_pendingEnd = stagingOffset + bytes;
}

size_t ZVulkanTexture::uploadPageTableRegions(const void* data, size_t size, const ZVulkanPageTableUpdate& update)
{
  CHECK(data);
  CHECK(m_image && m_createInfo.imageType == vk::ImageType::e3D && m_format == vk::Format::eR32G32B32A32Uint);
  CHECK(m_currentLayout == vk::ImageLayout::eShaderReadOnlyOptimal);
  const glm::uvec3 dimensions(m_extent.width, m_extent.height, m_extent.depth);
  CHECK(update.grid * update.blockSize == dimensions);
  constexpr size_t texel = sizeof(glm::uvec4);
  CHECK_EQ(size, size_t(dimensions.x) * dimensions.y * dimensions.z * texel);

  std::vector<vk::BufferImageCopy> copies;
  size_t bytes = 0;
  for (const auto& box : update.boxes) {
    if (box.end.x == 0) {
      continue;
    }
    CHECK(glm::all(glm::lessThan(box.begin, box.end)) && glm::all(glm::lessThanEqual(box.end, dimensions)));
    const auto extent = box.end - box.begin;
    copies.push_back(vk::BufferImageCopy{
      .bufferOffset = bytes,
      .imageSubresource = {m_aspectMask, 0u, 0u, 1u},
      .imageOffset = {static_cast<int32_t>(box.begin.x),
                           static_cast<int32_t>(box.begin.y),
                           static_cast<int32_t>(box.begin.z)},
      .imageExtent = {extent.x, extent.y, extent.z}
    });
    bytes += size_t(extent.x) * extent.y * extent.z * texel;
  }
  CHECK_GT(bytes, 0u);
  CHECK_LE(bytes, size);
  if (bytes == size) {
    uploadData(data, size, vk::ImageLayout::eShaderReadOnlyOptimal);
    return bytes;
  }

  // The caller pins this metadata texture until the synchronous fence.
  // Pack rows straight from the canonical CPU table, with no scratch copy.
  auto& staging = m_device.immediateUploadStagingBuffer(bytes);
  {
    auto mapped = staging.mapRange(0, bytes);
    CHECK(mapped.data());
    for (const auto& copy : copies) {
      auto* dst = mapped.as<uint8_t>() + copy.bufferOffset;
      const auto& pos = copy.imageOffset;
      const size_t rowBytes = size_t(copy.imageExtent.width) * texel;
      for (uint32_t z = 0; z < copy.imageExtent.depth; ++z) {
        for (uint32_t y = 0; y < copy.imageExtent.height; ++y) {
          const size_t row = (size_t(pos.z) + z) * dimensions.y + size_t(pos.y) + y;
          const size_t index = row * dimensions.x + size_t(pos.x);
          std::memcpy(dst, static_cast<const uint8_t*>(data) + index * texel, rowBytes);
          dst += rowBytes;
        }
      }
    }
  }
  ZVulkanFrameExecutor::ImmediateSubmission submission(m_device.frameExecutor());
  submitStagedUpload(submission, staging.buffer(), bytes, copies, vk::ImageLayout::eShaderReadOnlyOptimal);
  return bytes;
}

void ZVulkanTexture::submitStagedUpload(ZVulkanFrameExecutor::ImmediateSubmission& submission,
                                        vk::Buffer staging,
                                        size_t bytes,
                                        std::span<const vk::BufferImageCopy> regions,
                                        vk::ImageLayout finalLayout)
{
  CHECK(finalLayout != vk::ImageLayout::eUndefined) << "UploadRegion finalLayout must be specified";
  CHECK_LE(regions.size(), std::numeric_limits<uint32_t>::max());
  submission.submit(
    [&](vk::raii::CommandBuffer& cmdBuffer) {
      transitionLayout(cmdBuffer, m_currentLayout, vk::ImageLayout::eTransferDstOptimal, m_aspectMask);
      cmdBuffer.copyBufferToImage(staging, m_image, vk::ImageLayout::eTransferDstOptimal, regions);
      transitionLayout(cmdBuffer, vk::ImageLayout::eTransferDstOptimal, finalLayout, m_aspectMask);
    },
    "texture_upload");
  if (Z3DPerfCollector::enabled()) {
    Z3DPerfCollector::instance().noteTextureUpload(bytes, regions.size());
  }

  if (finalLayout != vk::ImageLayout::eTransferDstOptimal) {
    m_descriptorLayout = finalLayout;
  }
}

} // namespace nim
