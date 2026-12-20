#pragma once

#include <stdexcept>

namespace nim {

// Only raise at a safe boundary where a smaller export region can be tried.
// Allocation errors during an active Vulkan submission must never use this path.
class Z3DExportCapacityError final : public std::runtime_error
{
public:
  using std::runtime_error::runtime_error;
};

} // namespace nim
