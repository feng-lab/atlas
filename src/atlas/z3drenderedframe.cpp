#include "z3drenderedframe.h"

#include "z3dexportcapacityerror.h"
#include "z3dtiledescriptor.h"
#include "zexception.h"
#include "zlog.h"

namespace nim {

ZImg packZ3DStereoPair(ZImg left, ZImg right, Z3DScreenShotType type)
{
  CHECK_EQ(left.width(), right.width());
  CHECK_EQ(left.height(), right.height());
  CHECK(type != Z3DScreenShotType::MonoView);
  if (type == Z3DScreenShotType::HalfSideBySideStereoView) {
    // Resampling across the join would blend opposite eyes. Keep the requested
    // width for odd-sized stills by assigning the extra column to the right.
    const size_t width = left.width();
    if (width < 2) {
      throw ZException("Half side-by-side stereo needs at least two output columns.");
    }
    left.resize(width / 2, left.height(), 1);
    right.resize(width - width / 2, right.height(), 1);
  }
  return ZImg::cat(std::vector<const ZImg*>{&left, &right}, Dimension::X);
}

Z3DRenderedFrame::Z3DRenderedFrame(glm::uvec2 fullOutputExtent, bool stereoPair)
{
  CHECK_GT(fullOutputExtent.x, 0u);
  CHECK_GT(fullOutputExtent.y, 0u);
  primaryColor = ZImg(ZImgInfo(fullOutputExtent.x, fullOutputExtent.y, 1, 4));
  primaryColor.infoRef().lastChannelIsAlphaChannel = true;
  if (stereoPair) {
    rightColor = ZImg(ZImgInfo(fullOutputExtent.x, fullOutputExtent.y, 1, 4));
    rightColor->infoRef().lastChannelIsAlphaChannel = true;
  }
}

void Z3DRenderedFrame::pasteTile(const Z3DTileDescriptor& descriptor,
                                 const Z3DRenderedTile& renderedTile,
                                 bool bottomUp)
{
  const glm::uvec2 fullOutputExtent(primaryColor.width(), primaryColor.height());
  CHECK(descriptor.fullOutputExtent() == fullOutputExtent)
    << "Every tile in a rendered frame must share the full output extent";
  CHECK_EQ(renderedTile.primaryColor.width(), descriptor.validOutputExtent().x);
  CHECK_EQ(renderedTile.primaryColor.height(), descriptor.validOutputExtent().y);
  CHECK_EQ(renderedTile.primaryColor.info().numChannels, 4u);
  CHECK_EQ(renderedTile.primaryColor.info().depth, 1u);
  CHECK_EQ(renderedTile.primaryColor.info().numTimes, 1u);
  CHECK(renderedTile.primaryColor.isType<uint8_t>());
  CHECK_EQ(renderedTile.rightColor.has_value(), rightColor.has_value())
    << "Every tile in a rendered frame must use the same eye mode";

  const glm::uvec2 assemblyOrigin = bottomUp ? descriptor.validOutputOrigin() : descriptor.topLeftAssemblyOrigin();
  const ZVoxelCoordinate pasteOrigin(assemblyOrigin.x, assemblyOrigin.y);
  primaryColor.pasteImg(renderedTile.primaryColor, pasteOrigin);

  if (rightColor.has_value()) {
    CHECK_EQ(renderedTile.rightColor->width(), descriptor.validOutputExtent().x);
    CHECK_EQ(renderedTile.rightColor->height(), descriptor.validOutputExtent().y);
    CHECK(renderedTile.rightColor->isSameType(renderedTile.primaryColor));
    CHECK_EQ(renderedTile.rightColor->info().numChannels, 4u);
    CHECK_EQ(renderedTile.rightColor->info().depth, 1u);
    CHECK_EQ(renderedTile.rightColor->info().numTimes, 1u);
    rightColor->pasteImg(*renderedTile.rightColor, pasteOrigin);
  }
}

Z3DRenderedTile renderZ3DExportTile(const Z3DTileDescriptor& tile,
                                    bool stereo,
                                    bool bottomUp,
                                    const std::function<Z3DRenderedTile(const Z3DTileDescriptor&)>& render)
{
  try {
    return render(tile);
  }
  catch (const Z3DExportCapacityError& error) {
    const auto extent = tile.validOutputExtent();
    if (extent == glm::uvec2(1u)) {
      throw Z3DExportCapacityError(fmt::format(
        "{} Cannot export even one pixel with the requested border ({}). Increase the available memory or reduce the requested border.",
        error.what(),
        tile.guardPixels()));
    }
    LOG(INFO) << fmt::format("ATLAS_EXPORT_REGION_RETRY x={} y={} width={} height={} border={} {}",
                             tile.validOutputOrigin().x,
                             tile.validOutputOrigin().y,
                             extent.x,
                             extent.y,
                             tile.guardPixels(),
                             error.what());
  }

  // Halve each splittable axis. Only the paste coordinates are local to
  // this tile. Projection, guard pixels and sampling stay in the full frame.
  const auto extent = tile.validOutputExtent();
  Z3DRenderedFrame result(extent, stereo);
  const auto half = extent / 2u + extent % 2u;
  for (const auto& part : makeZ3DTileDescriptors(extent, half, tile.guardPixels())) {
    const Z3DTileDescriptor child(tile.fullOutputExtent(),
                                  tile.validOutputOrigin() + part.validOutputOrigin(),
                                  part.validOutputExtent(),
                                  tile.guardPixels());
    result.pasteTile(part, renderZ3DExportTile(child, stereo, bottomUp, render), bottomUp);
  }
  return {std::move(result.primaryColor), std::move(result.rightColor)};
}

} // namespace nim
