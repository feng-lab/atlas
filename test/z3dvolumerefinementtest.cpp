#include "z3dvolumerefinement.h"
#include "z3dimg.h"
#include "z3drenderglobalstate.h"
#include "zexception.h"
#include "zglmutils.h"
#include "zimgregioncache.h"
#include "zneuroglancerprecomputed.h"
#include "zremoteobjectstore.h"

#include <gtest/gtest.h>

#include <QTemporaryDir>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <limits>
#include <numeric>
#include <string_view>
#include <vector>

namespace nim::volume_refinement {
namespace {

// Exercise the exact GLSL used by both renderers against the division-based traversal.
using glm::floatBitsToUint;
using glm::max;
using glm::min;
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
    const auto secondGeneration = channels == 2 ? volume.volumeGeneration(1) : 0;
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
      EXPECT_EQ(volume.volumeGeneration(1), secondGeneration);
    }
    volume.setChannelDisplayRanges(full);
    EXPECT_EQ(*volume.channelImageShared(0), *initial);
    EXPECT_EQ(*initial, source.createView(0, 0));
    EXPECT_EQ(*cached, source);
    if (channels == 2) {
      EXPECT_EQ(volume.volumeGeneration(1), secondGeneration);
    }
    for (size_t c = 0; c < channels; ++c) {
      EXPECT_EQ(volume.channelImageShared(c)->channelData<uint8_t>(0), cached->channelData<uint8_t>(c));
    }
  }
}

TEST(Z3DVolumeRefinementTest, ResidentRangeEditsKeepIndependentChannelSnapshots)
{
  QTemporaryDir directory;
  ASSERT_TRUE(directory.isValid());
  const auto path = directory.filePath(QStringLiteral("resident.nim"));
  ZImg source(ZImgInfo(17, 9, 3, 2, 2));
  source.fill(19);
  std::fill_n(source.channelData<uint8_t>(0), source.channelVoxelNumber(), 100);
  std::fill_n(source.channelData<uint8_t>(1), source.channelVoxelNumber(), 212);
  source.save(path, FileFormat::HDF5Img);
  std::shared_ptr<const ZImg> first, second, mapped;
  {
    ZImgPack pack(ZImgSource(path, ZImgRegion(), 0, FileFormat::HDF5Img));
    ASSERT_FALSE(pack.isDiskCached());
    const std::vector<glm::dvec2> full(2, glm::dvec2(0., 255.));
    Z3DImg volume(pack, glm::vec3(1.f), full, {});
    ASSERT_FALSE(volume.isVolumeDownsampled());
    volume.setChannelDisplayRanges(full);
    first = volume.channelImageShared(0);
    second = volume.channelImageShared(1);
    EXPECT_NE(first->channelData<uint8_t>(0), pack.img().channelData<uint8_t>(0));
    EXPECT_NE(second->channelData<uint8_t>(0), pack.img().channelData<uint8_t>(1));
    const auto generation = volume.volumeGeneration(1);
    auto edited = full;
    edited[0] = {60., 160.};
    volume.setChannelDisplayRanges(edited);
    mapped = volume.channelImageShared(0);
    EXPECT_EQ(volume.channelImageShared(1), second);
    volume.setChannelDisplayRanges(full);
    EXPECT_EQ(*volume.channelImageShared(0), *first);
    EXPECT_EQ(volume.channelImageShared(1), second);
    EXPECT_EQ(volume.volumeGeneration(1), generation);
    EXPECT_EQ(pack.img(), source);
  }
  // A pending upload or histogram can still use any of these snapshots.
  EXPECT_EQ(*first, source.createView(0, 0));
  EXPECT_EQ(*second, source.createView(1, 0));
  EXPECT_EQ(*mapped, source.createView(0, 0).convertTo<uint8_t>(60., 160.));
}

TEST(Z3DVolumeRefinementTest, CancelledRangeEditLeavesMappingsValidForRetry)
{
  QTemporaryDir directory;
  ASSERT_TRUE(directory.isValid());
  const auto path = directory.filePath(QStringLiteral("ranges.nim"));
  ZImg source(ZImgInfo(2049, 9, 3, 3, 1, 2, VoxelFormat::Unsigned));
  source.fill(1024);
  source.save(path, FileFormat::HDF5Img);
  ZImgPack pack(ZImgSource(path, ZImgRegion(), 0, FileFormat::HDF5Img));
  const std::vector<glm::dvec2> initial(3, glm::dvec2(0., 4095.));
  constexpr Z3DPagingCacheBudget budget{64u * 64 * 64, 32u * 32 * 32 * sizeof(glm::uvec4)};
  Z3DImg volume(pack, glm::vec3(1.f), initial, budget);
  ASSERT_TRUE(volume.isVolumeDownsampled());
  volume.setChannelDisplayRanges(initial);
  const auto first = volume.channelImageShared(0);
  const auto second = volume.channelImageShared(1);
  const auto firstPages = volume.pageCacheGeneration(0);
  const auto secondPages = volume.pageCacheGeneration(1);
  const auto thirdPages = volume.pageCacheGeneration(2);
  const auto secondVolume = volume.volumeGeneration(1);
  auto edited = initial;
  edited[0].y = 2047.;
  edited[2].x = 512.;

  auto& state = Z3DRenderGlobalState::instance();
  const auto checkpoint = state.idleCancellationCheckpoint();
  ASSERT_TRUE(checkpoint);
  const auto cancellation = state.tryAcquireCancellationSource(*checkpoint);
  ASSERT_TRUE(cancellation);
  cancellation->requestCancellation();
  EXPECT_THROW(volume.setChannelDisplayRanges(edited), ZCancellationException);
  state.releaseCancellationSource(cancellation);
  EXPECT_EQ(volume.displayRange(0), initial[0]);
  EXPECT_EQ(volume.displayRange(2), initial[2]);
  EXPECT_EQ(volume.channelImageShared(0), first);
  EXPECT_EQ(volume.pageCacheGeneration(0), firstPages);
  EXPECT_EQ(volume.pageCacheGeneration(2), thirdPages);

  volume.setChannelDisplayRanges(edited);
  EXPECT_EQ(volume.displayRange(0), edited[0]);
  EXPECT_GT(*volume.channelImageShared(0)->data<uint8_t>(0), *first->data<uint8_t>(0));
  EXPECT_GT(volume.pageCacheGeneration(0), firstPages);
  EXPECT_GT(volume.pageCacheGeneration(2), thirdPages);
  EXPECT_EQ(volume.pageCacheGeneration(1), secondPages);
  EXPECT_EQ(volume.volumeGeneration(1), secondVolume);
  EXPECT_EQ(volume.channelImageShared(1), second);

  // Reclaiming the unchanged channel still invalidates its mappings independently.
  volume.invalidateVulkanPagedImageCache(1, 0);
  const auto reclaimed = volume.pageCacheGeneration(1);
  EXPECT_GT(reclaimed, secondPages);
  volume.setChannelDisplayRanges(initial);
  EXPECT_EQ(volume.pageCacheGeneration(1), reclaimed);
  EXPECT_EQ(volume.channelImageShared(1), second);
  EXPECT_EQ(*volume.channelImageShared(0), *first);
}

TEST(Z3DVolumeRefinementTest, SameRangesRetryIncompleteRemotePreview)
{
  struct Store final : ZRemoteObjectStore
  {
    bool available = false;

    folly::coro::Task<std::optional<ZHttpGetBytesResult>> getBytes(ZHttpGetRequest request) const override
    {
      ZHttpGetBytesResult response;
      response.status = 200;
      if (request.url.ends_with("/info")) {
        constexpr std::string_view info =
          R"({"type":"image","data_type":"uint8","num_channels":2,"scales":[{"key":"0","encoding":"raw",)"
          R"("resolution":[1,1,1],"size":[8,8,4],"voxel_offset":[0,0,0],"chunk_sizes":[[8,8,4]]}]})";
        response.body.assign(info.begin(), info.end());
      } else if (available) {
        response.body.assign(8 * 8 * 4 * 2, 123);
      } else {
        response.status = 503;
      }
      co_return response;
    }
  };
  auto store = std::make_shared<Store>();
  ZImgPack pack(ZNeuroglancerPrecomputedVolume::open(QStringLiteral("https://example.invalid/ranges/"),
                                                     std::chrono::seconds(1),
                                                     store));
  const std::vector<glm::dvec2> full(2, glm::dvec2(0., 255.));
  Z3DImg volume(pack, glm::vec3(1.f), full, {});
  volume.setChannelDisplayRanges(full);
  ASSERT_TRUE(volume.previewWarning());
  const auto generation = volume.volumeGeneration(1);
  store->available = true;
  volume.setChannelDisplayRanges(full);
  EXPECT_FALSE(volume.previewWarning());
  EXPECT_GT(volume.volumeGeneration(1), generation);
  EXPECT_EQ(*volume.channelImageShared(1)->data<uint8_t>(0), 123);
}

TEST(Z3DVolumeRefinementTest, SharedChannelOutlivesPreviewEvictionAndVolume)
{
  for (size_t channels : {1u, 3u}) {
    SCOPED_TRACE(channels);
    const auto channel = channels - 1;
    std::shared_ptr<const ZImg> retained;
    std::weak_ptr<const ZImg> owner;
    {
      QTemporaryDir directory;
      ASSERT_TRUE(directory.isValid());
      const auto path = directory.filePath(QStringLiteral("channels.nim"));
      // A small resident image wider than the 3D texture limit gets a cached preview.
      ZImg source(ZImgInfo(2049, 9, 3, channels));
      source.infoRef().validBitCount = 6;
      for (size_t c = 0; c < source.numChannels(); ++c) {
        std::fill_n(source.channelData<uint8_t>(c), source.channelVoxelNumber(), 10 + c);
      }
      source.save(path, FileFormat::HDF5Img);
      ZImgPack pack(ZImgSource(path, ZImgRegion(), 0, FileFormat::HDF5Img));
      const std::vector<glm::dvec2> full(channels, glm::dvec2(0., 255.));
      constexpr Z3DPagingCacheBudget budget{64u * 64 * 64, 32u * 32 * 32 * sizeof(glm::uvec4)};
      Z3DImg volume(pack, glm::vec3(1.f), full, budget);
      ASSERT_TRUE(volume.isVolumeDownsampled());
      volume.setChannelDisplayRanges(full);
      retained = volume.channelImageShared(channel);
      const auto cached = pack.resizedImgCached(retained->width(), retained->height(), retained->depth(), 0);
      owner = cached;
      ASSERT_EQ(cached->validBitCount(), 6u);
      EXPECT_EQ(retained->validBitCount(), 0u);
      EXPECT_EQ(retained->channelData<uint8_t>(0), cached->channelData<uint8_t>(channel));
      EXPECT_EQ(*retained, cached->createView(channel, 0).convertTo<uint8_t>(0., 255.));
      ZImgRegionCache::instance().trimMemoryTo(0);
    }

    ASSERT_FALSE(owner.expired());
    const auto histogram = retained->histogram();
    ASSERT_EQ(histogram.size(), 256u);
    EXPECT_EQ(histogram[10 + channel], retained->channelVoxelNumber());
    retained.reset();
    EXPECT_TRUE(owner.expired());
  }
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

TEST(Z3DVolumeRefinementTest, ResidentVoxelPositionStopsAtTheExitWithoutChangingSamplePhase)
{
  const uvec3 dimensions(3913, 2365, 117);
  const vec3 start(0.125f, 0.375f, 1.f);
  const vec3 exit(1.f, 0.25f, 0.f);
  for (const auto t : {0.f, 0.15f, 0.5f, std::nextafter(1.f, 0.f), 1.f}) {
    EXPECT_EQ(atlasResidentVoxelPosition(start, exit, t, dimensions), glm::mix(start, exit, t) * vec3(dimensions));
  }

  // A reverse step past the last sample would extrapolate Z below -1.
  const auto next = atlasNextRaySample(1.f, 1.f / 32.f);
  ASSERT_GT(next, 1.f);
  ASSERT_LT(glm::mix(start, exit, next).z * static_cast<float>(dimensions.z), -1.f);
  const auto position = atlasResidentVoxelPosition(start, exit, next, dimensions);
  EXPECT_EQ(position, exit * vec3(dimensions));
  // Only the integer voxel is clamped. The upper X face keeps its phase of one.
  const auto voxel = glm::min(uvec3(position), dimensions - 1u);
  EXPECT_EQ(position.x - static_cast<float>(voxel.x), 1.f);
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
        const auto bounds = atlasBlockBounds(uvec3(region), uvec3(span), uvec3(lastVoxel + 1u), 2.f);
        for (const uint32_t voxel : voxels) {
          SCOPED_TRACE(::testing::Message()
                       << "width " << width << ", span " << span << ", start " << start << ", voxel " << voxel);
          const uint32_t local = voxel - origin;
          const bool inside = !atlasOutsideBlock(uvec3(voxel), uvec3(origin), uvec3(local), uvec3(span));
          EXPECT_EQ(inside, voxel / width / bricksPerRegion == region);
          EXPECT_EQ(atlasInClippedBlock(uvec3(voxel), bounds), inside);
          if (inside) {
            EXPECT_EQ(local, voxel % span);
          }
        }
      }
    }
  }
}

TEST(Z3DVolumeRefinementTest, BlockBoundsIncludeTheClampedExitFaceOnEachAxis)
{
  // X ends on a brick boundary, Y has a partial brick and Z fits in one brick.
  const uvec3 dimensions(120, 61, 7);
  const uvec3 span(60);
  const auto edge = std::numeric_limits<uint32_t>::max();
  for (const auto block : {uvec3(0, 0, 0), uvec3(1, 0, 0), uvec3(0, 1, 0), uvec3(1, 1, 0)}) {
    const auto bounds = atlasBlockBounds(block, span, dimensions, 2.f);
    for (const auto x : {0u, 59u, 60u, 119u, 120u, edge}) {
      for (const auto y : {0u, 59u, 60u, 61u, edge}) {
        for (const auto z : {0u, 6u, 7u, edge}) {
          const uvec3 raw(x, y, z);
          EXPECT_EQ(atlasInClippedBlock(raw, bounds), glm::min(raw, dimensions - 1u) / span == block);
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
    // Include a ray along a face. A rounded mix can briefly move to the
    // other side, so testing only every second sample would miss a crossing.
    const vec3 grazing(60.f / 3913.f, 0.f, 0.f);
    for (const auto start : {vec3(0.f), vec3(1.f, 0.f, 1.f), vec3(1.f), grazing}) {
      const vec3 end = start == grazing ? vec3(grazing.x, 1.f, 1.f) : vec3(1.f) - start;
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

TEST(Z3DVolumeRefinementTest, InteractiveCapUsesOnlyAvailableAttachments)
{
  EXPECT_EQ(blockIdAttachments(8u, 0u), 8u);
  EXPECT_EQ(blockIdAttachments(8u, 3u), 3u);
  EXPECT_EQ(blockIdAttachments(2u, 4u), 2u);
  EXPECT_THROW((void)blockIdAttachments(0u, 0u), ZException);
  EXPECT_THROW((void)blockIdAttachments(9u, 1u), ZException);
}

TEST(Z3DVolumeRefinementTest, ReplayedRayPrefixStillRequiresContinuation)
{
  const std::vector<uint32_t> requests{1, 3, 5, 7};
  FirstRoundBlocks first(glm::uvec2(256, 128), 1u);
  first.remember(requests, false, 8);
  EXPECT_FALSE(first.reusable(8));
  first.analytic.emplace();
  first.remember(requests, false, 4);
  EXPECT_FALSE(first.reusable(8));
  first.remember(requests, false, 8);
  EXPECT_TRUE(first.reusable(8));
  EXPECT_FALSE(first.reusable(4));
  EXPECT_EQ(first.ids, requests);

  Z3DImg::PageFillResult allMapped{.filled = true};
  EXPECT_FALSE(allMapped.finishVolumeAfterDraw(first.complete));
  first.remember(requests, true, 8);
  EXPECT_TRUE(allMapped.finishVolumeAfterDraw(first.complete));
}

TEST(Z3DVolumeRefinementTest, ComputeReplayPreservesTheFirstWindowAndItsRoundBudget)
{
  FirstRoundBlocks first(glm::uvec2(256, 128), 2u);
  EXPECT_FALSE(first.reusableForCompute());
  const std::array counts{3u, 0u};
  first.rememberCompute({1, 3, 5, 7, 9}, counts);
  EXPECT_TRUE(first.reusableForCompute());
  EXPECT_TRUE(first.complete);
  EXPECT_FALSE(canSpendFirstMipRound(first.computeCounts, 8));
  EXPECT_TRUE(canSpendFirstMipRound(first.computeCounts, 9));
  EXPECT_EQ(first.ids, (std::vector<uint32_t>{1, 3, 5, 7, 9}));

  // A full last group can leave rays unfinished. Only an exact analytic
  // setup may replay this prefix, and the next round must still run.
  first.rememberCompute({1, 2, 3, 4, 5, 6, 7, 8}, std::array{4u, 4u});
  EXPECT_FALSE(first.reusableForCompute());
  first.analytic.emplace();
  EXPECT_TRUE(first.reusableForCompute());
  EXPECT_FALSE(first.complete);
  EXPECT_FALSE(canSpendFirstMipRound(first.computeCounts, 100));
  first.rememberCompute({}, std::array{0u, 0u});
  EXPECT_FALSE(first.reusableForCompute());
}

TEST(Z3DVolumeRefinementTest, FirstRequestsDependOnTheExactRayAndLevelGeometry)
{
  AnalyticDiscovery key{};
  key.rays.enabled = true;
  key.rays.clipPlaneCount = 1;
  key.nearClip = 1.f;
  key.devicePixelRatio = 1.f;
  key.samplingRate = 2.f;
  key.blockSize = glm::uvec3(60);
  key.dimensions = {glm::uvec3(512), glm::uvec3(256), glm::uvec3(128)};
  key.voxelSizes = {1.f, 2.f, 4.f};
  const auto changed = [&](auto edit) {
    auto next = key;
    EXPECT_EQ(next, key);
    edit(next);
    EXPECT_NE(next, key);
  };
  changed([](auto& next) {
    next.rays.pixelToFar[0][0] = std::nextafter(1.f, 2.f);
  });
  changed([](auto& next) {
    next.rays.pixelScaleOffset.z += 1.f;
  });
  changed([](auto& next) {
    next.rays.boxMaxTex.x = 0.5f;
  });
  changed([](auto& next) {
    next.rays.clipPlanes[0].w = 0.25f;
  });
  changed([](auto& next) {
    next.nearClip = 0.5f;
  });
  changed([](auto& next) {
    next.devicePixelRatio = 2.f;
  });
  changed([](auto& next) {
    next.perspective = true;
  });
  changed([](auto& next) {
    next.samplingRate = 1.f;
  });
  changed([](auto& next) {
    next.sampleLodTransitions = true;
  });
  changed([](auto& next) {
    next.blockSize = glm::uvec3(124);
  });
  changed([](auto& next) {
    next.dimensions[1].z = 128u;
  });
  changed([](auto& next) {
    next.voxelSizes[1] = 1.5f;
  });
  changed([](auto& next) {
    next.backend = RenderBackend::Vulkan;
  });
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
