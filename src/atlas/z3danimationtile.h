#pragma once

#include "zglmutils.h"
#include "zimg.h"

namespace nim {

// Private, lossless scratch storage between animation rendering and frame assembly.
class Z3DAnimationTile
{
public:
  // The owned RGBA8 crop is transformed in place and must not be reused.
  static void write(const QString& path, ZImg&& tile);

  [[nodiscard]] static ZImg read(const QString& path, glm::uvec2 expectedExtent);
};

} // namespace nim
