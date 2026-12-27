#pragma once

#include "z3drenderedtile.h"
#include "z3dtypes.h"
#include "zglmutils.h"

#include <functional>
#include <optional>

namespace nim {

class Z3DTileDescriptor;

// Both inputs are complete views in the same row order.
[[nodiscard]] ZImg packZ3DStereoPair(ZImg left, ZImg right, Z3DScreenShotType type);

// RGBA output assembled from one complete tile batch.
struct Z3DRenderedFrame
{
  Z3DRenderedFrame(glm::uvec2 fullOutputExtent, bool stereoPair);

  void pasteTile(const Z3DTileDescriptor& descriptor, const Z3DRenderedTile& renderedTile, bool bottomUp = false);

  ZImg primaryColor;
  std::optional<ZImg> rightColor;
};

// A blocking capture can subdivide a region when its working set does not fit.
// The caller still receives one complete tile in the original row order.
[[nodiscard]] Z3DRenderedTile
renderZ3DExportTile(const Z3DTileDescriptor& tile,
                    bool stereo,
                    bool bottomUp,
                    const std::function<Z3DRenderedTile(const Z3DTileDescriptor&)>& render);

} // namespace nim
