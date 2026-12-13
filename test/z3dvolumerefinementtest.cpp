#include "z3dvolumerefinement.h"
#include "z3dimg.h"

#include <gtest/gtest.h>

#include <limits>

namespace nim::volume_refinement {
namespace {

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
