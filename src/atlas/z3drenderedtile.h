#pragma once

#include "zimg.h"

#include <optional>

namespace nim {

// Guard-free RGBA from one complete export region. Workers return top-left
// rows. Direct captures can defer the Y flip until the frame is assembled.
// primaryColor is mono or left-eye output. A stereo pair always travels together.
struct Z3DRenderedTile
{
  ZImg primaryColor;
  std::optional<ZImg> rightColor;
};

} // namespace nim
