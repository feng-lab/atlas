#pragma once

#include "zvulkan.h"
#include <cstdint>
#include <future>

namespace nim {

class ZVulkanDevice;
class ZVulkanTexture;

// One synchronous upload at a time on the device's rendering thread.
class ZVulkanPackedVolumeUpdater
{
public:
  explicit ZVulkanPackedVolumeUpdater(ZVulkanDevice& device);
  static bool supported(ZVulkanDevice& device, vk::Format format, vk::Extent3D extent);
  ~ZVulkanPackedVolumeUpdater();
  void prepare(vk::Format sampledFormat);
  void waitForCompilation() const;
  // While the driver is compiling, let the caller use the normal full upload.
  [[nodiscard]] bool tryUpdate(ZVulkanTexture& texture, uint32_t channel, const uint8_t* pixels);

private:
  using Program = std::shared_future<vk::raii::Pipeline>;
  const Program& ensureProgram(vk::Format format);
  Program compile(vk::Format format) const;

  ZVulkanDevice& m_device;
  vk::raii::DescriptorSetLayout m_setLayout{nullptr};
  vk::raii::DescriptorPool m_pool{nullptr};
  vk::raii::DescriptorSet m_set{nullptr};
  vk::raii::PipelineLayout m_layout{nullptr};
  Program m_rg;
  Program m_rgba;
};

} // namespace nim
