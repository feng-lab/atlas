#include "z3dvolumerefinement.h"
#include "z3dimg.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <limits>
#include <numeric>
#include <vector>

namespace nim::volume_refinement {
namespace {

TEST(Z3DVolumeRefinementTest, GuardedBrickOffsetsMatchDivisionAtBrickFaces)
{
  // Numerical contract for sampleBlock() in the paged raycasters, one axis at a time.
  // Include the last partial brick, where subtracting the origin from zero can wrap
  // to an offset smaller than the brick width.
  constexpr uint32_t lastVoxel = std::numeric_limits<uint32_t>::max() - 1u;
  constexpr uint32_t halo = 2u;
  for (const uint32_t paddedWidth : {64u, 128u, 256u, 512u}) {
    const uint32_t width = paddedWidth - 2u * halo;
    const uint32_t lastBlock = lastVoxel / width;
    const uint32_t lastOrigin = lastBlock * width;
    for (const uint32_t block : {0u, 1u, lastBlock}) {
      const uint32_t origin = block * width;
      for (const uint32_t voxel :
           {0u, width - 1u, width, 2u * width - 1u, 2u * width, lastOrigin - 1u, lastOrigin, lastVoxel}) {
        const uint32_t local = voxel - origin;
        const bool inside = voxel >= origin && local < width;
        EXPECT_EQ(inside, voxel / width == block);
        if (inside) {
          EXPECT_EQ(local, voxel % width);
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
