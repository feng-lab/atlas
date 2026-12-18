#pragma once

#include <string_view>

namespace nim {

// One-shot offscreen diagnostics. The CLI thread owns the only graphics context.
int runPagedSamplingProbe(std::string_view gitVersion);

} // namespace nim
