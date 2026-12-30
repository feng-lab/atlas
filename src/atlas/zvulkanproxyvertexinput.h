#pragma once

#include "zvulkan.h"
#include "zvulkanquadgroup.h"

namespace nim {

// Each proxy stream occupies one binding. Grouped quads use one mat4 per
// binding, while box cones use a single vec4. Constant colors advance by
// vertex and all columns read the same corner, including aliased materials.
template<size_t Streams>
class ZVulkanProxyVertexInput
{
public:
  explicit ZVulkanProxyVertexInput(bool grouped, const std::array<vk::VertexInputRate, Streams>& rates)
  {
    static_assert(Streams * vulkan::kQuadsPerInstance <= 16, "Exceeds Vulkan's minimum vertex attribute limit");
    const uint32_t columns = grouped ? vulkan::kQuadsPerInstance : 1u;
    for (uint32_t binding = 0; binding < Streams; ++binding) {
      const bool perVertex = rates[binding] == vk::VertexInputRate::eVertex;
      const uint32_t stride = (perVertex ? 1u : columns) * sizeof(glm::vec4);
      m_bindings[binding] =
        vk::VertexInputBindingDescription{.binding = binding, .stride = stride, .inputRate = rates[binding]};
      for (uint32_t column = 0; column < columns; ++column) {
        const uint32_t offset = perVertex ? 0u : column * sizeof(glm::vec4);
        m_attributes[m_count] = vk::VertexInputAttributeDescription{.location = m_count,
                                                                    .binding = binding,
                                                                    .format = vk::Format::eR32G32B32A32Sfloat,
                                                                    .offset = offset};
        ++m_count;
      }
    }
  }

  [[nodiscard]] vk::PipelineVertexInputStateCreateInfo state() const
  {
    return {.vertexBindingDescriptionCount = Streams,
            .pVertexBindingDescriptions = m_bindings.data(),
            .vertexAttributeDescriptionCount = m_count,
            .pVertexAttributeDescriptions = m_attributes.data()};
  }

private:
  std::array<vk::VertexInputBindingDescription, Streams> m_bindings{};
  std::array<vk::VertexInputAttributeDescription, Streams * vulkan::kQuadsPerInstance> m_attributes{};
  uint32_t m_count = 0;
};

} // namespace nim
