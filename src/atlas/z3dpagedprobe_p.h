#pragma once

#include "zglmutils.h"

#include <cstdint>
#include <span>
#include <vector>

namespace nim::paged_probe {

enum class Sweep
{
  Full,
  Screen
};

std::vector<uint8_t> makeVolume(glm::uvec3 extent, int axis, Sweep sweep);

// Each sample uses two vec4s, one for the logical position and one for
// the translated origin. Both sweeps end with four known texel controls.
// The short screen adds two more pairs at unique physical slot markers.
std::vector<glm::vec4> makeInputs(glm::uvec3 extent, int axis, Sweep sweep);
bool controlsPassed(std::span<const glm::vec2> samples, Sweep sweep);

} // namespace nim::paged_probe
