#include "ztraceinspectionplane.h"
#include "zvoxelvolumedense.h"

#include <gtest/gtest.h>

namespace nim {
namespace {

TEST(ZTraceInspectionPlane, PreservesSourceAndDrawsSavedForestBeforeTrial)
{
  ZImg image(ZImgInfo(10, 11, 9));
  image.fill(4);
  const auto views = traceInspection(ZDenseVoxelVolume(image), {5, 7, 3}, {3, 3, 2}, {0, 0, 0}, glm::dvec2(0, 255));
  const auto [xy, xz, yz] = ZTraceInspectionPlane::planes(views);
  const auto raw = xy.png();
  const std::vector<ZTraceInspectionPlane::Node> tree{
    {{2, 4, 3},   0},
    {{1, 5, 2},   1},
    {{9, 5, 4},   1},
    {{5, 7, 3.5}, 3}
  };
  const std::vector<glm::dvec3> trial{
    {5, 5, 2},
    {5, 5, 4}
  };
  const auto overlay = QImage::fromData(xy.overlayPng(tree, trial));
  ASSERT_EQ(overlay.size(), QSize(7, 7));
  EXPECT_EQ(overlay.pixel(0, 0), qRgb(0, 229, 199)); // Isolated root.
  EXPECT_EQ(overlay.pixel(1, 1), qRgb(0, 229, 199));
  EXPECT_EQ(overlay.pixel(5, 1), qRgb(0, 229, 199));
  EXPECT_EQ(overlay.pixel(6, 1), qRgb(4, 4, 4));
  EXPECT_EQ(overlay.pixel(3, 1), qRgb(255, 145, 74)); // Bridge crosses the saved edge.
  EXPECT_EQ(overlay.pixel(3, 3), qRgb(4, 4, 4)); // Upper slab face.
  EXPECT_EQ(xy.png(), raw);
  EXPECT_EQ(QImage::fromData(raw).pixel(3, 1), qRgb(4, 4, 4));
  EXPECT_EQ(xz.png(trial), xz.png()); // Misses this slab.
  EXPECT_NE(yz.png(trial), yz.png());
  const auto side = QImage::fromData(yz.overlayPng({}, trial));
  ASSERT_EQ(side.size(), QSize(7, 5));
  EXPECT_EQ(side.pixel(1, 2), qRgb(255, 145, 74));
}

TEST(ZTraceInspectionPlane, RespectsOpenSlabEndpointsAndRasterTiesInBothDirections)
{
  ZImg image(ZImgInfo(7, 7, 7));
  image.fill(4);
  const auto views = traceInspection(ZDenseVoxelVolume(image), {3, 3, 3}, {3, 3, 3}, {0, 0, 0}, glm::dvec2(0, 255));
  const auto xy = ZTraceInspectionPlane::planes(views).front();
  const auto draw = [&](glm::dvec3 a, glm::dvec3 b) {
    const std::array edge{a, b};
    return QImage::fromData(xy.overlayPng({}, edge));
  };
  const glm::dvec3 a(2, 5, 3), b(5, 5, 4);
  for (const auto& plane : {draw(a, b), draw(b, a)}) {
    ASSERT_EQ(plane.size(), QSize(7, 7));
    EXPECT_EQ(plane.pixel(2, 5), qRgb(255, 145, 74));
    EXPECT_EQ(plane.pixel(3, 5), qRgb(255, 145, 74));
    EXPECT_EQ(plane.pixel(4, 5), qRgb(4, 4, 4)); // x = 3.5 is already outside the slab.
  }
  const auto forward = draw({0, 0, 3}, {2, 1, 3});
  EXPECT_EQ(forward, draw({2, 1, 3}, {0, 0, 3}));
  EXPECT_EQ(forward.pixel(1, 1), qRgb(255, 145, 74));
  EXPECT_EQ(forward.pixel(1, 0), qRgb(4, 4, 4));
}

TEST(ZTraceInspectionPlane, SupportsSingleTrialPointsOnWideImages)
{
  ZImg image(ZImgInfo(40000, 1, 1));
  image.fill(0);
  const auto views = traceInspection(ZDenseVoxelVolume(image), {0, 0, 0}, {39999, 0, 0}, {0, 0, 0}, std::nullopt);
  const auto planes = ZTraceInspectionPlane::planes(views);
  const std::vector<glm::dvec3> trial{
    {39999, 0, 0}
  };
  const auto overlay = QImage::fromData(planes.front().overlayPng({}, trial));
  ASSERT_EQ(overlay.size(), QSize(40000, 1));
  EXPECT_EQ(overlay.pixel(39999, 0), qRgb(255, 145, 74));
  EXPECT_EQ(overlay.pixel(39998, 0), qRgb(0, 0, 0));
}

} // namespace
} // namespace nim
