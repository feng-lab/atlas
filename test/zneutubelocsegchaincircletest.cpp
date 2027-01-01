#include <gtest/gtest.h>

#include <cmath>
#include <numbers>

#include "zneutubelocsegchaincircle.h"

namespace {

nim::LocsegChain makeSingleNodeChain()
{
  nim::LocsegChain chain;

  nim::LocsegNode node;
  node.locseg.seg.r1 = 2.0;
  node.locseg.seg.c = 0.1;
  node.locseg.seg.h = 11.0;
  node.locseg.seg.theta = 0.0;
  node.locseg.seg.psi = 0.0;
  node.locseg.seg.scale = 1.0;
  node.locseg.pos = {10.0, 20.0, 30.0};

  (void)chain.addNode(std::move(node), nim::LocsegChainEndLegacyLike::Tail);
  return chain;
}

TEST(ZneutubeLocsegChainCircle, ImageCoordinatesPreserveBothDirectionsAndTaper)
{
  // The fitted segment runs from its bottom to its top, including for a descending shaft.
  constexpr double pi = std::numbers::pi;
  for (double theta : {0.0, 0.6, -0.6, pi / 2, -pi / 2, 2.4, -2.4, pi}) {
    for (double ratio : {0.5, 1.0, 2.5, 5.0}) {
      SCOPED_TRACE(::testing::Message() << "theta=" << theta << ", ratio=" << ratio);
      auto chain = makeSingleNodeChain();
      auto& seg = chain.headSeg()->seg;
      seg.theta = theta;
      seg.psi = 0.7;
      seg.scale = 1.25;
      const auto circles = nim::locsegChainToGeo3dCircleArrayZLegacyLike(chain, ratio);
      ASSERT_EQ(circles.size(), 2u);
      const double dx = std::sin(theta) * std::sin(seg.psi);
      const double dy = -std::sin(theta) * std::cos(seg.psi);
      const double dz = std::cos(theta) / ratio;
      const double norm = std::hypot(dx, dy, dz);
      for (size_t i = 0; i < circles.size(); ++i) {
        const auto& c = circles[i];
        const double t = static_cast<double>(i);
        EXPECT_NEAR(c.center[0], 10.0 + 10.0 * t * dx, 1e-12);
        EXPECT_NEAR(c.center[1], 20.0 + 10.0 * t * dy, 1e-12);
        EXPECT_NEAR(c.center[2], 30.0 / ratio + 10.0 * t * dz, 1e-12);
        EXPECT_NEAR(c.radius, (2.0 + t) * seg.scale, 1e-12);
        const auto [tilt, azimuth] = c.orientation;
        EXPECT_NEAR(std::sin(tilt) * std::sin(azimuth), dx / norm, 1e-12);
        EXPECT_NEAR(-std::sin(tilt) * std::cos(azimuth), dy / norm, 1e-12);
        EXPECT_NEAR(std::cos(tilt), dz / norm, 1e-12);
      }
    }
  }
}

TEST(ZneutubeLocsegChainCircle, SwelledConversionExpandsCircleRadii)
{
  const nim::LocsegChain chain = makeSingleNodeChain();

  const std::vector<nim::Geo3dCircle> raw = nim::locsegChainToGeo3dCircleArrayLegacyLike(chain);
  const std::vector<nim::Geo3dCircle> swelled =
    nim::locsegChainToGeo3dCircleArraySwelledZLegacyLike(chain,
                                                         /*zScale*/ 1.0,
                                                         /*swellRatio*/ 1.5,
                                                         /*swellDiff*/ 0.0,
                                                         /*swellLimit*/ 3.0);

  ASSERT_EQ(raw.size(), 2u);
  ASSERT_EQ(swelled.size(), raw.size());

  EXPECT_DOUBLE_EQ(raw[0].radius, 2.0);
  EXPECT_DOUBLE_EQ(raw[1].radius, 3.0);

  // Legacy Neuroseg_Swell preserves taper when c>0, so the bottom radius grows less than the top radius.
  EXPECT_DOUBLE_EQ(swelled[0].radius, 3.5);
  EXPECT_DOUBLE_EQ(swelled[1].radius, 4.5);
}

} // namespace
