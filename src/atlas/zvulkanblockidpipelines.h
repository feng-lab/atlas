#pragma once

#include "zvulkanrenderconversions.h"

#include <map>
#include <utility>

namespace nim {

class Z3DRendererVulkanBackend;

// Each renderer context owns its pipelines. The descriptor layouts depend
// only on the input binding, while the readers also depend on the texel format.
class ZVulkanBlockIdPipelines
{
public:
  struct Layout
  {
    vk::raii::DescriptorSetLayout descriptors{nullptr};
    vk::raii::PipelineLayout pipeline{nullptr};
  };

  // Direct compute discovery has no input image and needs only the emit pass.
  void prepare(Z3DRendererVulkanBackend& backend, VulkanBlockIdCompactionMethod method, vk::Format inputFormat);
  [[nodiscard]] const Layout& layout(VulkanBlockIdCompactionMethod method) const;
  [[nodiscard]] const vk::raii::Pipeline& reader(VulkanBlockIdCompactionMethod method, vk::Format inputFormat) const;
  [[nodiscard]] const vk::raii::Pipeline& emitPipeline() const;

private:
  Layout m_storage;
  Layout m_sampled;
  std::map<std::pair<VulkanBlockIdCompactionMethod, vk::Format>, vk::raii::Pipeline> m_readers;
  vk::raii::Pipeline m_emit{nullptr};
};

} // namespace nim
