#include "z3dvolumerefinement.h"
#include "z3dimg.h"
#include "zglmutils.h"
#include "zimgregioncache.h"

#include <gtest/gtest.h>

#include <QTemporaryDir>
#include <algorithm>
#include <cmath>
#include <limits>
#include <numeric>
#include <vector>

namespace nim::volume_refinement {
namespace {

// Exercise the exact GLSL used by both renderers against the division-based traversal.
using glm::floatBitsToUint;
using glm::max;
using glm::uintBitsToFloat;
using glm::uvec3;
using glm::vec3;
#define ATLAS_GUARD_RAY_PROGRESS
#include "Resources/shader/paged_ray_traversal.glslinc"
#undef ATLAS_GUARD_RAY_PROGRESS

TEST(Z3DVolumeRefinementTest, EightBitVolumesApplyPerChannelRangesWithoutChangingTheSource)
{
  QTemporaryDir directory;
  ASSERT_TRUE(directory.isValid());
  for (size_t channels : {1u, 2u}) {
    SCOPED_TRACE(channels);
    const auto path = directory.filePath(QStringLiteral("channels%1.nim").arg(channels));
    ZImg source(ZImgInfo(17, 9, 3, channels));
    source.fill(100);
    if (channels == 2) {
      std::fill_n(source.channelData<uint8_t>(1), source.channelVoxelNumber(), 212);
    }
    *source.data<uint8_t>(1, 0) = 40;
    *source.data<uint8_t>(2, 0) = 180;
    source.save(path, FileFormat::HDF5Img);
    ZImgSource file(path, ZImgRegion(), 0, FileFormat::HDF5Img);
    file.totalFileSize = 2ULL * 1024 * 1024 * 1024;
    ZImgPack pack(file);
    const std::vector<glm::dvec2> full(channels, glm::dvec2(0., 255.));
    Z3DImg volume(pack, glm::vec3(1.f), full, {});
    volume.setChannelDisplayRanges(full);
    const auto cached = pack.resizedImgCached(source.width(), source.height(), source.depth(), 0);
    for (size_t c = 0; c < channels; ++c) {
      EXPECT_EQ(volume.channelImageShared(c)->channelData<uint8_t>(0), cached->channelData<uint8_t>(c));
    }
    const auto initial = volume.channelImageShared(0);
    ASSERT_EQ(*initial, source.createView(0, 0));
    auto edited = full;
    edited[0] = glm::dvec2(60., 160.);
    volume.setChannelDisplayRanges(edited);
    const auto mapped = volume.channelImageShared(0);
    EXPECT_EQ(*mapped, source.createView(0, 0).normalized(60., 160.));
    EXPECT_EQ(*mapped->data<uint8_t>(1, 0), 0);
    EXPECT_EQ(*mapped->data<uint8_t>(2, 0), 255);
    if (channels == 2) {
      EXPECT_EQ(*volume.channelImageShared(1), source.createView(1, 0));
      EXPECT_NE(volume.channelImageShared(1)->channelData<uint8_t>(0), cached->channelData<uint8_t>(1));
    }
    volume.setChannelDisplayRanges(full);
    EXPECT_EQ(*volume.channelImageShared(0), *initial);
    EXPECT_EQ(*initial, source.createView(0, 0));
    EXPECT_EQ(*cached, source);
    for (size_t c = 0; c < channels; ++c) {
      EXPECT_EQ(volume.channelImageShared(c)->channelData<uint8_t>(0), cached->channelData<uint8_t>(c));
    }
  }
}

TEST(Z3DVolumeRefinementTest, SharedChannelOutlivesPreviewEvictionAndVolume)
{
  std::shared_ptr<const ZImg> retained;
  std::weak_ptr<const ZImg> owner;
  {
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    const auto path = directory.filePath(QStringLiteral("channels.nim"));
    // A small resident image wider than the 3D texture limit gets a cached preview.
    ZImg source(ZImgInfo(2049, 9, 3, 3));
    source.infoRef().validBitCount = 6;
    for (size_t c = 0; c < source.numChannels(); ++c) {
      std::fill_n(source.channelData<uint8_t>(c), source.channelVoxelNumber(), 10 + c);
    }
    source.save(path, FileFormat::HDF5Img);
    ZImgPack pack(ZImgSource(path, ZImgRegion(), 0, FileFormat::HDF5Img));
    const std::vector<glm::dvec2> full(3, glm::dvec2(0., 255.));
    constexpr Z3DPagingCacheBudget budget{64u * 64 * 64, 32u * 32 * 32 * sizeof(glm::uvec4)};
    Z3DImg volume(pack, glm::vec3(1.f), full, budget);
    ASSERT_TRUE(volume.isVolumeDownsampled());
    volume.setChannelDisplayRanges(full);
    retained = volume.channelImageShared(2);
    const auto cached = pack.resizedImgCached(retained->width(), retained->height(), retained->depth(), 0);
    owner = cached;
    ASSERT_EQ(cached->validBitCount(), 6u);
    EXPECT_EQ(retained->validBitCount(), 0u);
    EXPECT_EQ(retained->channelData<uint8_t>(0), cached->channelData<uint8_t>(2));
    EXPECT_EQ(*retained, cached->createView(2, 0).convertTo<uint8_t>(0., 255.));
    ZImgRegionCache::instance().trimMemoryTo(0);
  }

  ASSERT_FALSE(owner.expired());
  const auto histogram = retained->histogram();
  ASSERT_EQ(histogram.size(), 256u);
  EXPECT_EQ(histogram[12], retained->channelVoxelNumber());
  retained.reset();
  EXPECT_TRUE(owner.expired());
}

TEST(Z3DVolumeRefinementTest, RayProgressGuardDependsOnLongestAxisAndSamplingRate)
{
  EXPECT_FALSE(needsRayProgressGuard(uvec3(8192u), 20.f));
  constexpr uint32_t extent = 1u << 19;
  for (const auto dimensions : {uvec3(extent, 4u, 4u), uvec3(4u, extent, 4u), uvec3(4u, 4u, extent)}) {
    EXPECT_FALSE(needsRayProgressGuard(dimensions, 2.f));
    EXPECT_FALSE(needsRayProgressGuard(dimensions, std::nextafter(16.f, 0.f)));
    EXPECT_TRUE(needsRayProgressGuard(dimensions, 16.f));
    EXPECT_TRUE(needsRayProgressGuard(dimensions, 20.f));
  }
  // At exactly half the FP32 spacing, the inclusive exit can round back to itself.
  EXPECT_TRUE(needsRayProgressGuard(uvec3(1u << 20), 16.f));
  EXPECT_TRUE(needsRayProgressGuard(uvec3(std::numeric_limits<uint32_t>::max()), 0.01f));
}

TEST(Z3DVolumeRefinementTest, RayAdvancesOnlyAsFarAsNecessaryWhenAdditionStalls)
{
  constexpr float longRayStep = 1.f / (2'097'152.f * 20.f);
  ASSERT_EQ(0.5f + longRayStep, 0.5f);
  for (const float boundary : {0.25f, 0.5f, 1.f}) {
    const float successor = std::nextafter(boundary, 2.f);
    const float halfUlp = (successor - boundary) * 0.5f;
    for (const float t : {std::nextafter(boundary, 0.f), boundary, successor}) {
      for (const float step : {longRayStep, halfUlp, 1.f / 3913.f}) {
        const float sum = t + step;
        const float next = atlasNextRaySample(t, step);
        ASSERT_GT(next, t);
        EXPECT_EQ(next, sum > t ? sum : std::nextafter(t, 2.f));
      }
    }
  }
}

TEST(Z3DVolumeRefinementTest, ResumedLongRayStopsAtLevelAndBrickBoundaries)
{
  const uvec3 dimensions(2'097'152u, 1u, 1u);
  const uvec3 brick(60u);
  const vec3 start(0.f);
  const vec3 end(1.f, 0.f, 0.f);
  const float step = 1.f / (static_cast<float>(dimensions.x) * 20.f);
  const auto advance = [&](float t, float crossing) {
    const auto voxel = glm::min(uvec3(glm::mix(start, end, t) * vec3(dimensions)), dimensions - 1u);
    return atlasAdvancePastBlock(voxel / brick, brick, dimensions, start, end, step, crossing, t);
  };
  const float crossing = std::nextafter(0.5f, 1.f);
  ASSERT_EQ(atlasNextRaySample(0.5f, step), crossing);
  EXPECT_EQ(advance(0.5f, crossing), crossing);
  // At t=0.5 the first voxel is 1,048,576. Its brick ends just before voxel 1,048,620.
  EXPECT_EQ(advance(crossing, 2.f), 1'048'620.f / static_cast<float>(dimensions.x));
  ASSERT_GT(atlasNextRaySample(1.f, step), 1.f);
  EXPECT_EQ(advance(1.f, 2.f), std::nextafter(1.f, 2.f));
}

TEST(Z3DVolumeRefinementTest, GuardedOffsetsMatchDivisionAtBrickAndDirectoryFaces)
{
  // A ray skips one brick or a whole empty directory (32 bricks per axis).
  // In the last partial region, subtracting the origin from zero can wrap to a small offset.
  constexpr uint32_t lastVoxel = std::numeric_limits<uint32_t>::max() - 1u;
  constexpr uint32_t halo = 2u;
  for (const uint32_t paddedWidth : {64u, 128u, 256u, 512u}) {
    const uint32_t width = paddedWidth - 2u * halo;
    for (const uint32_t bricksPerRegion : {1u, 32u}) {
      const uint32_t span = width * bricksPerRegion;
      const uint32_t lastOrigin = (lastVoxel / span) * span;
      const auto voxels =
        {0u, width - 1u, width, span - 1u, span, 2u * span - 1u, 2u * span, lastOrigin - 1u, lastOrigin, lastVoxel};
      for (const uint32_t start : voxels) {
        const uint32_t region = start / width / bricksPerRegion;
        const uint32_t origin = region * span;
        for (const uint32_t voxel : voxels) {
          SCOPED_TRACE(::testing::Message()
                       << "width " << width << ", span " << span << ", start " << start << ", voxel " << voxel);
          const uint32_t local = voxel - origin;
          const bool inside = !atlasOutsideBlock(uvec3(voxel), uvec3(origin), uvec3(local), uvec3(span));
          EXPECT_EQ(inside, voxel / width / bricksPerRegion == region);
          if (inside) {
            EXPECT_EQ(local, voxel % span);
          }
        }
      }
    }
  }
}

TEST(Z3DVolumeRefinementTest, BlockTraversalPreservesSamplePhaseAndLevelCrossings)
{
  const uvec3 dimensions(3913, 2365, 117);
  const uvec3 brick(60);
  for (const auto span : {brick, brick * 32u}) {
    for (const auto start : {vec3(0.f), vec3(1.f, 0.f, 1.f), vec3(1.f)}) {
      const vec3 end = vec3(1.f) - start;
      const auto region = [&](float t) {
        const auto voxel = glm::min(uvec3(glm::mix(start, end, t) * vec3(dimensions)), dimensions - 1u);
        return voxel / span;
      };
      // Include a ray that lands on t=1 and another with non-exact step accumulation.
      for (const auto step : {1.f / 256.f, 1.f / 3913.f}) {
        for (const auto crossing : {0.375f, 1.f, 2.f}) {
          float t = 0.f;
          while (t <= 1.f && t < crossing) {
            const auto current = region(t);
            float expected = t;
            do {
              expected += step;
            } while (expected <= 1.f && expected < crossing && region(expected) == current);
            const auto next = atlasAdvancePastBlock(current, span, dimensions, start, end, step, crossing, t);
            ASSERT_EQ(next, expected);
            t = next;
          }
        }
      }
    }
  }
}

TEST(Z3DVolumeRefinementTest, LookaheadCannotStarveTheMiddleBrick)
{
  // Two rays need [2, 1] and [2, 3]. With one slot, alternating ends
  // repeatedly uploads 1 and 3 while neither ray can get past 2.
  std::vector<uint32_t> ids{3, 2, 1};
  prioritizeBlockIds(ids, 1, 1);
  EXPECT_EQ(ids, (std::vector<uint32_t>{2, 3, 1}));
}

TEST(Z3DVolumeRefinementTest, StableDemandCoversEveryBrickWithinOneSweep)
{
  // A 4K export stalled with 3,322 IDs and 1,024 slots starting at round 24.
  const auto checkSweep = [](uint32_t count, uint32_t capacity, uint32_t firstRound) {
    std::vector<uint32_t> sorted(count);
    std::iota(sorted.begin(), sorted.end(), 1u);
    std::vector<bool> seen(count);
    const uint32_t fills = (count + capacity - 1) / capacity;
    for (uint32_t i = 0; i < fills; ++i) {
      const auto round = firstRound + i;
      auto ids = sorted;
      if (round % 2 != 0) {
        std::ranges::reverse(ids);
      }
      prioritizeBlockIds(ids, capacity, round);
      for (uint32_t j = 0; j < capacity; ++j) {
        seen.at(ids.at(j) - 1) = true;
      }
      std::ranges::sort(ids);
      EXPECT_EQ(ids, sorted);
    }
    EXPECT_TRUE(std::ranges::all_of(seen, [](bool served) {
      return served;
    }));
  };
  checkSweep(3322, 1024, 24);
  checkSweep(7, 3, 1);
  checkSweep(12, 4, std::numeric_limits<int32_t>::max() - 3u);
}

TEST(Z3DVolumeRefinementTest, MipReuseRequiresCompleteDiscoveryAndTimeToPassEveryBlocker)
{
  const std::vector<uint32_t> full{4, 1};
  EXPECT_FALSE(canSpendFirstMipRound(full, 100));
  EXPECT_FALSE(canSpendFirstMipRound({}, 100));

  const std::vector<uint32_t> oneGroup{4, 0};
  EXPECT_FALSE(canSpendFirstMipRound(oneGroup, 8));
  EXPECT_TRUE(canSpendFirstMipRound(oneGroup, 9));
  const std::vector<uint32_t> twoGroups{8, 2, 0, 0};
  EXPECT_FALSE(canSpendFirstMipRound(twoGroups, 16));
  EXPECT_TRUE(canSpendFirstMipRound(twoGroups, 17));
}

TEST(Z3DVolumeRefinementTest, PreservesFirstRoundAndRequestsCoveredByBothEnds)
{
  const std::vector<uint32_t> ascending{2, 4, 6, 8, 10};
  auto ids = ascending;
  prioritizeBlockIds(ids, 2, 0);
  EXPECT_EQ(ids, ascending);
  for (const size_t count : {0u, 1u, 2u, 3u, 4u}) {
    std::vector<uint32_t> descending(ascending.rbegin(), ascending.rbegin() + count);
    auto unchanged = descending;
    prioritizeBlockIds(unchanged, 2, 1);
    EXPECT_EQ(unchanged, descending);
  }
}

TEST(Z3DVolumeRefinementTest, FinishOnCompletionOrTheLastAllowedDraw)
{
  EXPECT_FALSE(finishChannelAfterDraw(false, false));
  EXPECT_TRUE(finishChannelAfterDraw(true, false));
  EXPECT_TRUE(finishChannelAfterDraw(false, true));
  EXPECT_TRUE(finishChannelAfterDraw(true, true));
}

TEST(Z3DVolumeRefinementTest, CapacityPressureContinuesButFailedReadsEndTheCurrentRefinement)
{
  const Z3DImg::PageFillResult partial{};
  EXPECT_FALSE(partial.finishVolumeAfterDraw(true));
  const Z3DImg::PageFillResult evicted{.filled = true, .evictedPageTable = true};
  EXPECT_FALSE(evicted.finishVolumeAfterDraw(true));
  const Z3DImg::PageFillResult loaded{.filled = true};
  EXPECT_FALSE(loaded.finishVolumeAfterDraw(false));
  EXPECT_TRUE(loaded.finishVolumeAfterDraw(true));
  const Z3DImg::PageFillResult failed{.failedBlockCount = 1};
  EXPECT_TRUE(failed.finishVolumeAfterDraw(false));
  EXPECT_TRUE(failed.finishVolumeAfterDraw(true));
}

TEST(Z3DVolumeRefinementTest, ActiveChannelsNeverReportCompletion)
{
  EXPECT_DOUBLE_EQ(progress(0, 2, 0, 1), 0.5);
  EXPECT_DOUBLE_EQ(progress(1, 2, 0, 1), 0.75);
  constexpr auto limit = std::numeric_limits<int32_t>::max();
  EXPECT_LT(progress(0, 2, limit - 1, limit), progress(1, 2, 0, limit));
  EXPECT_LT(progress(1, 2, limit - 1, limit), 1.0);
  EXPECT_LT(progress(limit - 1, limit, limit - 1, limit), 1.0);
}

TEST(Z3DVolumeRefinementTest, RoundBudgetMustBePositiveAndRepresentable)
{
  EXPECT_THROW(checkedRoundLimit(0), ZException);
  EXPECT_EQ(checkedRoundLimit(1), 1u);
  EXPECT_EQ(checkedRoundLimit(std::numeric_limits<int32_t>::max()), std::numeric_limits<int32_t>::max());
  EXPECT_THROW(checkedRoundLimit(std::numeric_limits<uint32_t>::max()), ZException);
}

} // namespace
} // namespace nim::volume_refinement
