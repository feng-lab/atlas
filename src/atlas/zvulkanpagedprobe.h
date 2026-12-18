#pragma once

#include "zglmutils.h"

#include <QJsonObject>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

namespace nim {

// Standalone CLI diagnostic. Construct, sample and destroy on the same thread.
class ZVulkanPagedProbe
{
public:
  ZVulkanPagedProbe();
  ~ZVulkanPagedProbe();

  [[nodiscard]] QJsonObject deviceInfo() const;

  // Each pair of input vectors gives (logical position, last local voxel)
  // and (translated slot origin, unused). Return both sampled intensities.
  [[nodiscard]] std::vector<glm::vec2>
  sample(glm::uvec3 extent, std::span<const uint8_t> texels, std::span<const glm::vec4> inputs, float steps);

  // Use the same inputs on the production bindless fragment sampling path.
  [[nodiscard]] std::vector<glm::vec2>
  sampleFragment(glm::uvec3 extent, std::span<const uint8_t> texels, std::span<const glm::vec4> inputs, float steps);

private:
  struct Impl;
  std::unique_ptr<Impl> m_impl;
};

} // namespace nim
