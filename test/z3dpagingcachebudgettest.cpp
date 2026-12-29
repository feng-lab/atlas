#include "z3dpagedinterpolation.h"
#include "z3dpagingcachebudget.h"
#include "zexception.h"
#include "zpagingmemory.h"

#include <gtest/gtest.h>

#include <bit>
#include <cstddef>
#include <cstdint>
#include <limits>

namespace nim {
namespace {

constexpr uint64_t kMiB = 1024u * 1024u;
constexpr uint64_t kUnlimited = std::numeric_limits<uint64_t>::max();
constexpr size_t kExcessBlocks = 32u * 32u * 32u + 1u; // More than a 2048³ texture of 64³ bricks can hold.

TEST(ZPagingMemoryTest, RegionCacheSharesItsBudgetAcrossBrickReadersAndWholePreviews)
{
  constexpr size_t GiB = 1024 * kMiB;
  constexpr size_t previewBytes = 1024u * 1024u * 98u * 3u * sizeof(uint32_t);
  for (const auto cores : {8u, 16u, 64u}) {
    const size_t budget = ZPagingMemory::percentOf(32 * GiB, ZPagingMemory::regionCachePercent);
    const auto segments = ZPagingMemory::regionCacheSegments(budget, cores);
    ASSERT_GT(segments, 1u);
    EXPECT_GE(budget / segments, previewBytes);
  }
  // A large budget can support more concurrency, up to the CPU limit.
  EXPECT_EQ(ZPagingMemory::regionCacheSegments(64 * GiB, 64), 32u);
  EXPECT_EQ(ZPagingMemory::regionCacheSegments(64 * GiB, 4), 8u);
  EXPECT_EQ(ZPagingMemory::regionCacheSegments(64 * GiB, 1), 2u);
  // Zero segments would ask the LRU cache to pick its own count.
  EXPECT_GT(ZPagingMemory::regionCacheSegments(0, 0), 0u);
  EXPECT_EQ(ZPagingMemory::regionCacheSegments(64 * kMiB, 16), 8u);
}

TEST(ZPagingMemoryTest, LeavesUsefulDataResidentUntilTheProcessNeedsHeadroom)
{
  ZPagingMemory::PressureHistory history;
  ZPagingMemory memory{1000, 880, 0};
  EXPECT_EQ(memory.tileBytesToTrim(300, history), 0u);
  memory.processBytes = 900;
  EXPECT_EQ(memory.tileBytesToTrim(300, history), 0u);
  memory.processBytes = 930;
  EXPECT_EQ(memory.tileBytesToTrim(300, history), 30u);
  EXPECT_EQ(memory.tileBytesToTrim(40, history), 20u);
  EXPECT_EQ(memory.tileBytesToTrim(0, history), 0u);
  EXPECT_EQ(history.peakTiles, 0u);
  memory.physicalBytes = 0;
  EXPECT_EQ(memory.tileBytesToTrim(300, history), 0u);
  EXPECT_EQ(ZPagingMemory::reserve(kUnlimited), kUnlimited / 10);
}

TEST(ZPagingMemoryTest, RespondsToMissingSystemHeadroomWithoutDoubleCountingProcessBytes)
{
  EXPECT_EQ(ZPagingMemory::shortfall(1000, 100), 0u);
  EXPECT_EQ(ZPagingMemory::shortfall(1000, 999), 0u);
  ZPagingMemory::PressureHistory history;
  ZPagingMemory memory{1000, 550, 0};
  EXPECT_EQ(memory.tileBytesToTrim(300, history), 0u);
  memory.shortfallBytes = ZPagingMemory::shortfall(1000, 99);
  EXPECT_EQ(memory.tileBytesToTrim(300, history), 1u);
  EXPECT_EQ(memory.tileBytesToTrim(299, history), 0u);
  memory.shortfallBytes = ZPagingMemory::shortfall(1000, 50);
  EXPECT_EQ(memory.tileBytesToTrim(299, history), 49u);
  memory.processBytes = 930;
  EXPECT_EQ(memory.tileBytesToTrim(300, history), 50u);
  memory.processBytes = 980;
  EXPECT_EQ(memory.tileBytesToTrim(300, history), 80u);
}

TEST(ZPagingMemoryTest, PreexistingWarningAllowsGrowthUpToTheHostShare)
{
  ZPagingMemory::PressureHistory history;
  ZPagingMemory memory{1000, 400, 100};
  for (uint64_t tiles = 10; tiles <= 120; tiles += 10) {
    EXPECT_EQ(memory.tileBytesToTrim(tiles, history), 0u);
  }
  EXPECT_EQ(history.peakTiles, 0u);
  memory.processBytes = 599;
  EXPECT_EQ(memory.tileBytesToTrim(120, history), 0u);
  memory.processBytes = 600;
  EXPECT_EQ(memory.tileBytesToTrim(120, history), 60u);
  memory.processBytes = 550;
  EXPECT_EQ(memory.tileBytesToTrim(64, history), 4u);
}

TEST(ZPagingMemoryTest, RecoveryEndsTheStartupAllowanceEvenBelowTheHostShare)
{
  ZPagingMemory::PressureHistory history;
  ZPagingMemory memory{1000, 400, 100};
  EXPECT_EQ(memory.tileBytesToTrim(40, history), 0u);
  memory.shortfallBytes = 0;
  EXPECT_EQ(memory.tileBytesToTrim(120, history), 0u);
  memory.shortfallBytes = 100;
  EXPECT_EQ(memory.tileBytesToTrim(120, history), 60u);
  EXPECT_EQ(memory.tileBytesToTrim(60, history), 0u);
  memory.shortfallBytes = 0;
  EXPECT_EQ(memory.tileBytesToTrim(60, history), 0u);
  EXPECT_EQ(history.peakTiles, 0u);
  memory.shortfallBytes = 100;
  EXPECT_EQ(memory.tileBytesToTrim(40, history), 20u);
}

TEST(ZPagingMemoryTest, CriticalPressureBypassesStartupAndRebasesAfterTheCacheShrinks)
{
  ZPagingMemory::PressureHistory history;
  auto memory = ZPagingMemory::fromAvailable(1000, 400, 51);
  EXPECT_EQ(memory.tileBytesToTrim(100, history), 0u);
  memory.processBytes = 650;
  EXPECT_EQ(memory.tileBytesToTrim(300, history), 49u);
  // Closing a large image can leave the new cache below the old retention target.
  memory = ZPagingMemory::fromAvailable(1000, 400, 50);
  EXPECT_EQ(memory.tileBytesToTrim(40, history), 20u);
  EXPECT_EQ(memory.tileBytesToTrim(20, history), 0u);
  memory = ZPagingMemory::fromAvailable(1000, 400, 0);
  EXPECT_EQ(memory.tileBytesToTrim(24, history), 4u);
  memory = ZPagingMemory::fromAvailable(1000, 400, 100);
  EXPECT_EQ(memory.tileBytesToTrim(20, history), 0u);
  EXPECT_FALSE(history.critical);
  EXPECT_EQ(history.peakTiles, 0u);
}

TEST(ZPagingMemoryTest, SustainedPressureProtectsRecentTilesAndRecoveryResetsThePeak)
{
  ZPagingMemory::PressureHistory history;
  ZPagingMemory memory{1000, 600, ZPagingMemory::reserve(1000)};
  EXPECT_EQ(memory.tileBytesToTrim(120, history), 60u);
  EXPECT_EQ(memory.tileBytesToTrim(60, history), 0u);
  EXPECT_EQ(memory.tileBytesToTrim(64, history), 4u);
  memory.shortfallBytes = 0;
  EXPECT_EQ(memory.tileBytesToTrim(120, history), 0u);
  EXPECT_EQ(history.peakTiles, 0u);
  memory.shortfallBytes = 100;
  EXPECT_EQ(memory.tileBytesToTrim(40, history), 20u);
}

TEST(Z3DPagedInterpolationTest, ChoosesTheGridFromEveryPhysicalCacheAxis)
{
  using Sampling = Z3DPagedInterpolation;
  const glm::uvec3 regular(2048u, 1024u, 64u);
  EXPECT_EQ(Sampling::stepsPerVoxel(regular, false), 8192.f);
  EXPECT_EQ(Sampling::stepsPerVoxel(regular, true), 0.f);
  EXPECT_EQ(Sampling::stepsPerVoxel({1280, 768, 256}, false), 256.f);

  for (int axis = 0; axis < 3; ++axis) {
    auto extent = regular;
    // Cover each aligned cache edge in the relocation sweep, including 1984.
    for (uint32_t blocks = 1; blocks <= 32; ++blocks) {
      extent[axis] = blocks * 64;
      EXPECT_EQ(Sampling::stepsPerVoxel(extent, false), std::has_single_bit(blocks) ? 8192.f : 256.f);
      EXPECT_EQ(Sampling::stepsPerVoxel(extent, true), 0.f);
    }
    for (uint32_t edge : {2049u, 4096u}) {
      extent[axis] = edge;
      EXPECT_EQ(Sampling::stepsPerVoxel(extent, false), 0.f);
    }
  }
}

TEST(Z3DPagingCacheBudgetTest, BrokerBudgetLimitsBothGridsOnSharedMemory)
{
  const auto budget = Z3DPagingCacheBudget::fromDevice(32768u, 1536u * kMiB, 2048u * kMiB);
  EXPECT_EQ(budget.imageBytes, 256u * kMiB);
  EXPECT_EQ(budget.pageTableBytes, 64u * kMiB);
  EXPECT_EQ(budget.imageGrid(glm::uvec3(64u), kExcessBlocks), glm::uvec3(32u, 32u, 1u));
  EXPECT_EQ(budget.pageTableGrid(glm::uvec3(32u), kExcessBlocks), glm::uvec3(16u, 8u, 1u));
}

TEST(Z3DPagingCacheBudgetTest, UnavailableBrokerBudgetPreservesPhysicalMemoryTierAndOrientation)
{
  const auto budget = Z3DPagingCacheBudget::fromDevice(8176u, 0u, kUnlimited);
  EXPECT_EQ(budget.imageBytes, 2048u * kMiB);
  EXPECT_EQ(budget.pageTableBytes, 512u * kMiB);
  EXPECT_EQ(budget.imageGrid(glm::uvec3(64u), kExcessBlocks), glm::uvec3(32u, 32u, 8u));
  EXPECT_EQ(budget.pageTableGrid(glm::uvec3(32u), kExcessBlocks), glm::uvec3(16u, 16u, 4u));
}

TEST(Z3DPagingCacheBudgetTest, SelectsMemoryTierAtWholeMiBBoundaries)
{
  const auto checkTier = [](uint64_t memoryMiB, uint64_t imageMiB, uint64_t pageTableMiB) {
    SCOPED_TRACE(memoryMiB);
    const auto budget = Z3DPagingCacheBudget::fromDevice(memoryMiB, 0u, kUnlimited);
    EXPECT_EQ(budget.imageBytes, imageMiB * kMiB);
    EXPECT_EQ(budget.pageTableBytes, pageTableMiB * kMiB);
  };
  checkTier(999u, 128u, 32u);
  checkTier(1000u, 256u, 64u);
  checkTier(2000u, 512u, 128u);
  checkTier(4000u, 1024u, 256u);
  checkTier(8000u, 2048u, 512u);
  checkTier(12000u, 4096u, 512u);
  checkTier(16000u, 6144u, 512u);
  checkTier(20000u, 8192u, 1024u);

  const auto below = Z3DPagingCacheBudget::fromDevice(8176u, 8000u * kMiB - 1u, kUnlimited);
  EXPECT_EQ(below.imageBytes, 1024u * kMiB);
  EXPECT_EQ(below.pageTableBytes, 256u * kMiB);

  // A preview can be displayed without allocating the full-resolution cache.
  const auto preview = Z3DPagingCacheBudget::fromDevice(8176u, 100u * kMiB, kUnlimited);
  EXPECT_EQ(preview.imageGrid(glm::uvec3(512u), kExcessBlocks), glm::uvec3(1u));

  // A larger broker estimate must respect an existing device or command-line cap.
  const auto capped = Z3DPagingCacheBudget::fromDevice(7999u, 8176u * kMiB, kUnlimited);
  EXPECT_EQ(capped.imageBytes, below.imageBytes);
  EXPECT_EQ(capped.pageTableBytes, below.pageTableBytes);
}

TEST(Z3DPagingCacheBudgetTest, AllocationLimitClampsEachCacheIndependently)
{
  const auto budget = Z3DPagingCacheBudget::fromDevice(32768u, 0u, 2048u * kMiB);
  EXPECT_EQ(budget.imageBytes, 2048u * kMiB);
  EXPECT_EQ(budget.pageTableBytes, 1024u * kMiB);

  constexpr uint64_t kBelowOnePage = 32u * 32u * 32u * 16u - 1u;
  const auto small = Z3DPagingCacheBudget::fromDevice(32768u, 0u, kBelowOnePage);
  EXPECT_EQ(small.imageBytes, kBelowOnePage);
  EXPECT_EQ(small.pageTableBytes, kBelowOnePage);
  EXPECT_EQ(small.imageGrid(glm::uvec3(64u), 2u), glm::uvec3(1u));
  EXPECT_THROW((void)small.imageGrid(glm::uvec3(128u), 1u), ZException);
  EXPECT_THROW((void)small.pageTableGrid(glm::uvec3(32u), 1u), ZException);
}

TEST(Z3DPagingCacheBudgetTest, ChoosesSmallestCoveringGridWithinTextureEdges)
{
  const auto budget = Z3DPagingCacheBudget::fromDevice(32768u, 0u, kUnlimited);
  // Seventeen is prime and exceeds both per-axis limits, so eighteen slots are necessary.
  EXPECT_EQ(budget.imageGrid(glm::uvec3(512u), 17u), glm::uvec3(3u, 3u, 2u));
  EXPECT_EQ(budget.pageTableGrid(glm::uvec3(32u), 17u), glm::uvec3(9u, 2u, 1u));
  EXPECT_EQ(budget.imageGrid(glm::uvec3(64u, 128u, 256u), kExcessBlocks), glm::uvec3(32u, 16u, 8u));
}

TEST(Z3DPagingCacheBudgetTest, EvictionKeepsDemandMinimumTierAndInterpolationGrid)
{
  const glm::uvec3 regular(32, 32, 2);
  const glm::uvec3 irregular(31, 31, 2);
  const glm::uvec3 block(64);
  const auto reduced = Z3DPagingCacheBudget::imageGridAfterEviction;
  EXPECT_EQ(reduced(regular, block, 1), glm::uvec3(32, 16, 1));
  EXPECT_EQ(reduced(regular, block, 512), glm::uvec3(32, 16, 1));
  EXPECT_EQ(reduced(regular, block, 513), glm::uvec3(32, 32, 1));
  EXPECT_EQ(reduced(regular, block, 1025), regular);
  EXPECT_EQ(reduced(regular, block, kExcessBlocks), regular);
  EXPECT_EQ(reduced(irregular, block, 1), irregular);
  EXPECT_EQ(reduced(glm::uvec3(4, 1, 1), glm::uvec3(512), 1), glm::uvec3(1));
}

} // namespace
} // namespace nim
