#include "z3dimgpagingstats.h"
#include "zcancellation.h"
#include "zcommandlineflags.h"
#include "zexception.h"
#include "zimg.h"
#include "zimgcache.h"
#include "zimgpack.h"
#include "zimgpackvoxelvolume.h"
#include "zimgregioncache.h"
#include "ztiff.h"

#include <folly/coro/BlockingWait.h>
#include <folly/executors/ManualExecutor.h>
#include <folly/futures/Future.h>
#include <gtest/gtest.h>

#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <atomic>
#include <chrono>
#include <future>
#include <optional>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

ABSL_DECLARE_FLAG(bool, atlas_imgpack_defer_pyramidal);

namespace nim {
namespace {

ZImg singleChannelImage(size_t width, size_t height)
{
  ZImg img(ZImgInfo(width, height, 1, 1, 1, 1, VoxelFormat::Unsigned));
  for (size_t y = 0; y < height; ++y) {
    for (size_t x = 0; x < width; ++x) {
      *img.data<uint8_t>(x, y) = static_cast<uint8_t>((x + y * width) % 251);
    }
  }
  return img;
}

void writeTiffWithImageDescription(const QString& filename, const QString& imageDescription)
{
  QFile::remove(filename);

  ZImg img = singleChannelImage(4, 3);
  std::vector<ZImgMetatag> tags;
  tags.emplace_back("ImageDescription", imageDescription, 270);

  ZTiffWriter writer;
  writer.startWriting(filename, Compression::NONE, -1, false);
  writer.writeIFD(img, 0, 0, 0, false, tags);
}

TEST(ZImgOmeTiffPack, TracingRevisitsPlanesWithoutPinningTheirPixels)
{
  struct Plane : ZImgPackSubBlock
  {
    using ZImgPackSubBlock::ZImgPackSubBlock;
    std::shared_ptr<ZImg> read() const override
    {
      auto pixels = std::make_shared<ZImg>(readInfo());
      pixels->fill(z + 1);
      return pixels;
    }
  };

  ZImgSource source;
  source.filenames = {QStringLiteral("planes.nim")};
  source.totalFileSize = 2ULL * 1024 * 1024 * 1024;
  ZImgInfo info(8, 8, 67);
  auto plane = std::make_shared<ZImg>(ZImgInfo(8, 8));
  std::vector<std::shared_ptr<ZImgSubBlock>> tiles;
  for (int z = 0; z < 67; ++z) {
    tiles.push_back(std::make_shared<Plane>(plane, 1, 0, z, 0, 0, 8, 8));
  }
  const auto descriptors = tiles;
  auto pack = std::make_shared<ZImgPack>(source, &info, &tiles);
  ASSERT_TRUE(pack->isDiskCached());
  ZImgPackVoxelVolume reader(pack, 0, 0);
  for (int z : {0, 1, 0, 64, 0, 1, 66, 2, 1}) {
    EXPECT_EQ(reader.valueAsDouble(3, 2, z), z + 1);
  }
  std::weak_ptr<ZImg> old = ZImgCache::instance().get(descriptors[0]);
  ASSERT_FALSE(old.expired());
  ZImgCache::removeTiles(descriptors);
  EXPECT_TRUE(old.expired());
  EXPECT_EQ(reader.valueAsDouble(4, 2, 0), 1);
  EXPECT_EQ(reader.valueAsDouble(4, 2, 1), 2);
}

TEST(ZImgOmeTiffPack, ReusingPackStorageDoesNotReuseDecodedTiles)
{
  QTemporaryDir directory;
  ASSERT_TRUE(directory.isValid());
  // Reconstruct both packs in exactly the same storage. Bypass the assembled
  // region cache so each request exercises the underlying decoded tile cache.
  std::optional<ZImgPack> pack;
  const ZImgInfo info(32, 16, 2);
  for (uint8_t value : {37, 93}) {
    const auto path = directory.filePath(QStringLiteral("tiles-%1.tif").arg(value));
    ZImg source(info);
    source.fill(value);
    source.save(path, FileFormat::Tiff);
    pack.emplace(ZImgSource(path, ZImgRegion(), 0, FileFormat::Tiff));
    const auto brick = folly::coro::blockingWait(pack->readRegionToImgAsync(1,
                                                                            1,
                                                                            0,
                                                                            0,
                                                                            0,
                                                                            0,
                                                                            0,
                                                                            info,
                                                                            0.,
                                                                            255.,
                                                                            nullptr,
                                                                            {},
                                                                            ZImgPack::ReadRegionCachePolicy::Bypass));
    ASSERT_NE(brick, nullptr);
    EXPECT_EQ(*brick->data<uint8_t>(0, 0, 0), value);
    EXPECT_EQ(*brick->data<uint8_t>(0, 0, 1), value);
  }
}

TEST(ZImgOmeTiffPack, LastOwnerReleasesOnlyItsDecodedTiles)
{
  QTemporaryDir directory;
  ASSERT_TRUE(directory.isValid());
  const auto path = directory.filePath(QStringLiteral("one-tile.tif"));
  writeTiffWithImageDescription(path, QStringLiteral("single strip"));
  auto open = [&] {
    return std::make_shared<ZImgPack>(ZImgSource(path, ZImgRegion(), 0, FileFormat::Tiff));
  };
  auto read = [](const ZImgPack& pack, double maximum) {
    return folly::coro::blockingWait(pack.readRegionToImgAsync(1, 1, 0, 0, 0, 0, 0, pack.imgInfo(), 0., maximum));
  };

  auto& cache = ZImgCache::instance();
  const auto before = cache.size();
  const auto evictions = cache.evictionCount();
  auto pack = open();
  auto alias = pack;
  const auto region = read(*pack, 255.);
  ASSERT_NE(region, nullptr);
  const auto tileBytes = region->byteNumber();
  ASSERT_EQ(cache.size(), before + tileBytes);
  pack.reset();
  EXPECT_EQ(cache.size(), before + tileBytes);

  // A separate open has its own tile identity even for the same file. A
  // different display range forces it to assemble a region from that tile.
  auto other = open();
  ASSERT_NE(read(*other, 127.), nullptr);
  ASSERT_EQ(cache.size(), before + 2 * tileBytes);
  alias.reset();
  EXPECT_EQ(cache.size(), before + tileBytes);
  other.reset();
  EXPECT_EQ(cache.size(), before);
  EXPECT_EQ(cache.evictionCount(), evictions);

  // Region identity survives closing the pack. A hit needs no decoded tiles.
  EXPECT_EQ(read(*open(), 255.), region);
  EXPECT_EQ(cache.size(), before);
}

TEST(ZImgOmeTiffPack, FailedOpenReleasesPreviouslyDecodedTiles)
{
  struct UnreadableTile : ZImgPackSubBlock
  {
    using ZImgPackSubBlock::ZImgPackSubBlock;
    std::shared_ptr<ZImgSubBlock> first;
    std::shared_ptr<ZImg> read() const override
    {
      EXPECT_TRUE(ZImgCache::instance().contains(first));
      throw ZException("unreadable second slice");
    }
  };

  // Opening a large float image samples its tiles to estimate a display range.
  ZImgSource source;
  source.totalFileSize = 2ULL * 1024 * 1024 * 1024;
  ZImgInfo info(1, 1, 2, 1, 1, 4, VoxelFormat::Float);
  auto pixel = std::make_shared<ZImg>(ZImgInfo(1, 1, 1, 1, 1, 4, VoxelFormat::Float));
  pixel->fill(1);
  auto unreadable = std::make_shared<UnreadableTile>(pixel, 1, 0, 1, 0, 0, 1, 1);
  unreadable->first = std::make_shared<ZImgPackSubBlock>(pixel, 1, 0, 0, 0, 0, 1, 1);
  std::vector<std::shared_ptr<ZImgSubBlock>> tiles{unreadable->first, unreadable};
  auto& cache = ZImgCache::instance();
  EXPECT_THROW(ZImgPack(source, &info, &tiles), ZException);
  EXPECT_FALSE(cache.contains(unreadable->first));
}

TEST(ZImgOmeTiffPack, BlockMaximumUsesSourceValuesAcrossDisplayRangeChanges)
{
  const auto check = []<typename T>(VoxelFormat format, T peak) {
    SCOPED_TRACE(static_cast<double>(peak));
    // Exercise the paged reader with a single tile. The only bright voxel
    // is at the end of a row whose length is not a SIMD multiple.
    constexpr size_t width = 257;
    ZImgSource source;
    source.filenames = {QStringLiteral("synthetic.nim")};
    source.totalFileSize = 2ULL * 1024 * 1024 * 1024;
    ZImgInfo info(width, 1, 1, 1, 1, sizeof(T), format);
    auto tile = std::make_shared<ZImg>(info);
    tile->fill(peak - 2);
    tile->timeData<T>(0)[width - 1] = peak;
    std::vector<std::shared_ptr<ZImgSubBlock>> tiles{std::make_shared<ZImgPackSubBlock>(tile, 1, 0, 0, 0, 0, width, 1)};
    ZImgPack pack(source, &info, &tiles);
    const ZImgInfo output(width, 1);
    const auto read = [&](double minimum) {
      return folly::coro::blockingWait(pack.readRegionToImgAsync(1,
                                                                 1,
                                                                 0,
                                                                 0,
                                                                 0,
                                                                 0,
                                                                 0,
                                                                 output,
                                                                 minimum,
                                                                 peak + 1.,
                                                                 nullptr,
                                                                 {},
                                                                 ZImgPack::ReadRegionCachePolicy::Bypass));
    };

    EXPECT_FALSE(pack.isEmptyBlock(1, 1, 0, 0, 0, 0, 0, width, 1, 1, peak));
    EXPECT_EQ(read(peak), nullptr);
    EXPECT_TRUE(pack.isEmptyBlock(1, 1, 0, 0, 0, 0, 0, width, 1, 1, peak));
    EXPECT_FALSE(pack.isEmptyBlock(1, 1, 0, 0, 0, 0, 0, width, 1, 1, peak - 1.));
    const std::shared_ptr<ZImg> visible = read(peak - 1.);
    ASSERT_NE(visible, nullptr);
    EXPECT_GT(visible->timeData<uint8_t>(0)[width - 1], 0);
    EXPECT_EQ(read(peak), nullptr);
  };

  check(VoxelFormat::Unsigned, uint16_t{4095});
  check(VoxelFormat::Signed, int16_t{-7});
  check(VoxelFormat::Float, -0.25f);
}

TEST(ZImgOmeTiffPack, RoundedBlockMaximumDoesNotHideAVisibleInteger)
{
  ZImgSource source;
  source.filenames = {QStringLiteral("wide.nim")};
  source.totalFileSize = 2ULL * 1024 * 1024 * 1024;
  ZImgInfo info(2, 1);
  info.setVoxelFormat<uint64_t>();
  auto tile = std::make_shared<ZImg>(info);
  constexpr auto base = uint64_t{1} << 56;
  tile->timeData<uint64_t>(0)[0] = base;
  tile->timeData<uint64_t>(0)[1] = base + 1;
  std::vector<std::shared_ptr<ZImgSubBlock>> tiles{std::make_shared<ZImgPackSubBlock>(tile, 1, 0, 0, 0, 0, 2, 1)};
  ZImgPack pack(source, &info, &tiles);
  const auto result = folly::coro::blockingWait(pack.readRegionToImgAsync(1,
                                                                          1,
                                                                          0,
                                                                          0,
                                                                          0,
                                                                          0,
                                                                          0,
                                                                          ZImgInfo(2, 1),
                                                                          double(base),
                                                                          double(base + 32),
                                                                          nullptr,
                                                                          {},
                                                                          ZImgPack::ReadRegionCachePolicy::Bypass));
  ASSERT_TRUE(result);
  EXPECT_EQ(result->timeData<uint8_t>(0)[0], 0);
  EXPECT_EQ(result->timeData<uint8_t>(0)[1], 7);
  EXPECT_FALSE(pack.isEmptyBlock(1, 1, 0, 0, 0, 0, 0, 2, 1, 1, double(base)));
  EXPECT_TRUE(pack.isEmptyBlock(1, 1, 0, 0, 0, 0, 0, 2, 1, 1, double(base + 32)));
}

TEST(ZImgOmeTiffPack, FractionalDisplayRangesAgreeWithBlockSkipping)
{
  // Exercise both in-place R8 normalization and conversion from 16-bit source data.
  for (const size_t bytes : {1u, 2u}) {
    SCOPED_TRACE(bytes);
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    const auto path = directory.filePath(QStringLiteral("adjacent.tif"));
    ZImg source(ZImgInfo(32, 16, 1, 1, 1, bytes));
    source.fill(12);
    if (bytes == 1) {
      *source.data<uint8_t>(17, 9) = 13;
    } else {
      *source.data<uint16_t>(17, 9) = 13;
    }
    source.save(path, FileFormat::Tiff);
    ZImgPack pack(ZImgSource(path, ZImgRegion(), 0, FileFormat::Tiff));
    const ZImgInfo output(16, 16);
    const auto read = [&](index_t x, double low, double high) {
      return folly::coro::blockingWait(pack.readRegionToImgAsync(1, 1, x, 0, 0, 0, 0, output, low, high));
    };

    // The same value 12 must be black whether its block is skipped or retained.
    EXPECT_FALSE(read(0, 12.2, 12.9));
    EXPECT_TRUE(pack.isEmptyBlock(1, 1, 0, 0, 0, 0, 0, 16, 16, 1, 12.2));
    const auto right = read(16, 12.2, 12.9);
    ASSERT_TRUE(right);
    ZImg expected(output);
    *expected.data<uint8_t>(1, 9) = 255;
    EXPECT_EQ(*right, expected);

    // The wider interval spans 17 eighths, so each eighth is exactly 15 levels.
    const auto leftWide = read(0, 11.75, 13.875);
    const auto rightWide = read(16, 11.75, 13.875);
    ASSERT_TRUE(leftWide);
    ASSERT_TRUE(rightWide);
    expected.fill(30);
    EXPECT_EQ(*leftWide, expected);
    *expected.data<uint8_t>(1, 9) = 150;
    EXPECT_EQ(*rightWide, expected);
    EXPECT_EQ(read(16, 12.2, 12.9), right);
    EXPECT_FALSE(read(0, 12.2, 12.9));
  }
}

TEST(ZImgOmeTiffPack, ReopenedEmptyRegionRevealsItsPeakWhenTheMinimumDrops)
{
  QTemporaryDir directory;
  ASSERT_TRUE(directory.isValid());
  const auto path = directory.filePath(QStringLiteral("threshold.tif"));
  ZImg source(ZImgInfo(32, 16));
  source.fill(0);
  *source.data<uint8_t>(7, 9) = 120;
  source.save(path, FileFormat::Tiff);
  const ZImgSource file(path, ZImgRegion(), 0, FileFormat::Tiff);
  const auto read = [](const ZImgPack& pack, double minimum) {
    return folly::coro::blockingWait(pack.readRegionToImgAsync(1, 1, 0, 0, 0, 0, 0, pack.imgInfo(), minimum, 121.));
  };

  const auto before = ZImgCache::instance().size();
  EXPECT_FALSE(read(ZImgPack(file), 120.));
  ZImgPack reopened(file);
  EXPECT_FALSE(read(reopened, 120.));
  EXPECT_EQ(ZImgCache::instance().size(), before);
  EXPECT_TRUE(reopened.isEmptyBlock(1, 1, 0, 0, 0, 0, 0, 32, 16, 1, 120.));
  EXPECT_FALSE(reopened.isEmptyBlock(1, 1, 0, 0, 0, 0, 0, 32, 16, 1, 119.));
  const auto visible = read(reopened, 119.);
  ASSERT_TRUE(visible);
  EXPECT_GT(*visible->data<uint8_t>(7, 9), 0);
}

TEST(ZImgOmeTiffPack, ReopeningClippedRegionRestoresItsSourceMaximum)
{
  QTemporaryDir directory;
  ASSERT_TRUE(directory.isValid());
  const auto path = directory.filePath(QStringLiteral("clipped.tif"));
  constexpr uint16_t peak = 4095;
  ZImg source(ZImgInfo(32, 16, 1, 1, 1, 2, VoxelFormat::Unsigned));
  source.fill(0);
  *source.data<uint16_t>(7, 9) = peak;
  source.save(path, FileFormat::Tiff);
  const ZImgSource file(path, ZImgRegion(), 0, FileFormat::Tiff);
  const ZImgInfo output(32, 16);
  const auto read = [&](const ZImgPack& pack, double minimum, double maximum) {
    return folly::coro::blockingWait(pack.readRegionToImgAsync(1, 1, 0, 0, 0, 0, 0, output, minimum, maximum));
  };

  const auto clipped = read(ZImgPack(file), 0., 100.);
  ASSERT_TRUE(clipped);
  EXPECT_EQ(*clipped->data<uint8_t>(7, 9), 255);
  ZImgPack reopened(file);
  EXPECT_FALSE(reopened.isEmptyBlock(1, 1, 0, 0, 0, 0, 0, 32, 16, 1, peak));
  ASSERT_EQ(read(reopened, 0., 100.), clipped);
  EXPECT_TRUE(reopened.isEmptyBlock(1, 1, 0, 0, 0, 0, 0, 32, 16, 1, peak));
  EXPECT_FALSE(reopened.isEmptyBlock(1, 1, 0, 0, 0, 0, 0, 32, 16, 1, peak - 1.));
  EXPECT_FALSE(reopened.isEmptyBlock(1, 1, 1, 0, 0, 0, 0, 32, 16, 1, peak));
  EXPECT_EQ(read(reopened, peak, peak + 1.), nullptr);
  const auto visible = read(reopened, peak - 1., peak + 1.);
  ASSERT_TRUE(visible);
  EXPECT_GT(*visible->data<uint8_t>(7, 9), 0);

  reopened.save(directory.filePath(QStringLiteral("saved.tif")), FileFormat::Tiff, {});
  EXPECT_FALSE(reopened.isEmptyBlock(1, 1, 0, 0, 0, 0, 0, 32, 16, 1, peak));
}

TEST(ZImgOmeTiffPack, ResidentPreviewReusesOnlyTheLoadedSnapshot)
{
  QTemporaryDir directory;
  ASSERT_TRUE(directory.isValid());
  const auto path = directory.filePath(QStringLiteral("resident.tif"));
  ZImg image(ZImgInfo(32, 16, 1, 1, 1, 2, VoxelFormat::Unsigned));
  image.fill(1000);
  image.save(path, FileFormat::Tiff);
  const ZImgSource source(path, ZImgRegion(), 0, FileFormat::Tiff);
  ZImgPack first(source);
  ASSERT_FALSE(first.isDiskCached());

  // Replace the file before either pack requests a preview.
  image.fill(3500);
  image.save(path, FileFormat::Tiff);
  ZImgPack second(source);
  ASSERT_FALSE(second.isDiskCached());
  auto& cache = ZImgRegionCache::instance();
  const auto before = cache.size();
  const auto full = first.resizedImgCached(32, 16, 1, 0);
  ASSERT_TRUE(full);
  EXPECT_EQ(*full, first.img());
  EXPECT_EQ(cache.size(), before);

  const auto preview = first.resizedImgCached(16, 8, 1, 0);
  ASSERT_TRUE(preview);
  EXPECT_EQ(*preview, first.resizedImg(16, 8, 1, 0));
  EXPECT_EQ(folly::coro::blockingWait(first.resizedImgCachedAsync(16, 8, 1, 0)).image, preview);
  EXPECT_EQ(cache.size(), before + preview->byteNumber());
  const auto other = folly::coro::blockingWait(second.resizedImgCachedAsync(16, 8, 1, 0)).image;
  ASSERT_TRUE(other);
  EXPECT_NE(other, preview);
  EXPECT_EQ(*other, second.resizedImg(16, 8, 1, 0));
  EXPECT_EQ(*preview->data<uint16_t>(0), 1000);
  EXPECT_EQ(*other->data<uint16_t>(0), 3500);

  cache.trimMemoryTo(0);
  const auto reloaded = first.resizedImgCached(16, 8, 1, 0);
  ASSERT_TRUE(reloaded);
  EXPECT_NE(reloaded, preview);
  EXPECT_EQ(*reloaded, *preview);
}

TEST(ZImgOmeTiffPack, FilePreviewsShareSourcePixelsUntilEvicted)
{
  QTemporaryDir directory;
  ASSERT_TRUE(directory.isValid());
  const auto path = directory.filePath(QStringLiteral("preview.tif"));
  ZImg original(ZImgInfo(32, 16, 1, 1, 1, 2, VoxelFormat::Unsigned));
  original.fill(1234);
  *original.data<uint16_t>(7, 9) = 4095;
  original.save(path, FileFormat::Tiff);
  ZImgSource source(path, ZImgRegion(), 0, FileFormat::Tiff);
  source.totalFileSize = 2ULL * 1024 * 1024 * 1024;
  ZImgPack pack(source);
  ZImgPack reopened(source);
  auto& cache = ZImgRegionCache::instance();
  const auto before = cache.size();
  auto read = [](const ZImgPack& image) {
    return image.resizedImgCachedAsync(32, 16, 1, 0);
  };
  const auto first = folly::coro::blockingWait(read(pack)).image;
  ASSERT_TRUE(first);
  EXPECT_EQ(*first, original);
  EXPECT_EQ(cache.size(), before + original.byteNumber());
  EXPECT_EQ(reopened.resizedImgCached(32, 16, 1, 0), first);
  EXPECT_EQ(folly::coro::blockingWait(read(reopened)).image, first);
  const auto half = pack.resizedImgCached(16, 8, 1, 0);
  ASSERT_TRUE(half);
  EXPECT_EQ(*half, pack.resizedImg(16, 8, 1, 0));
  EXPECT_EQ(cache.size(), before + original.byteNumber() + half->byteNumber());

  folly::CancellationSource cancellation;
  cancellation.requestCancellation();
  auto cancelled = folly::coro::co_withCancellation(cancellation.getToken(), read(pack));
  EXPECT_THROW((void)folly::coro::blockingWait(std::move(cancelled)), ZCancellationException);
  EXPECT_EQ(pack.resizedImgCached(32, 16, 1, 0), first);

  // Eviction releases the cache's reference while the existing consumer keeps its pixels.
  cache.trimMemoryTo(0);
  const auto rebuilt = folly::coro::blockingWait(read(pack)).image;
  ASSERT_TRUE(rebuilt);
  EXPECT_NE(rebuilt, first);
  EXPECT_EQ(*rebuilt, *first);
  EXPECT_EQ(*first->data<uint16_t>(7, 9), 4095);
}

TEST(ZImgOmeTiffPack, CacheIdentityFollowsThePyramidBuiltAtOpen)
{
  QTemporaryDir directory;
  ASSERT_TRUE(directory.isValid());
  const auto path = directory.filePath(QStringLiteral("pyramid.tif"));
  singleChannelImage(1024, 16).save(path, FileFormat::Tiff);
  ZImgSource file(path, ZImgRegion(), 0, FileFormat::Tiff);
  // Exercise both large-file indexing paths with a small fixture.
  file.totalFileSize = 2ULL * 1024 * 1024 * 1024;
  absl::FlagSaver saver;
  absl::SetFlag(&FLAGS_atlas_imgpack_defer_pyramidal, false);
  ZImgPack eager(file);
  absl::SetFlag(&FLAGS_atlas_imgpack_defer_pyramidal, true);
  ZImgPack deferred(file);
  EXPECT_NE(eager.datasetFingerprintForCache(), deferred.datasetFingerprintForCache());
  EXPECT_EQ(ZImgPack(file).datasetFingerprintForCache(), deferred.datasetFingerprintForCache());
}

TEST(ZImgOmeTiffPack, OverlappingTilesFollowSourceOrderWithEitherSideCached)
{
  // At half resolution a nominal 1000-pixel tile can decode to 501 columns.
  // Its last column then overlaps the next tile despite disjoint nominal boxes.
  for (const int ratio : {1, 2}) {
    for (unsigned warm = 0; warm < 4; ++warm) {
      SCOPED_TRACE(::testing::Message() << "ratio " << ratio << ", cached mask " << warm);
      ZImgSource source;
      source.filenames = {QStringLiteral("overlap.nim")};
      source.totalFileSize = 2ULL * 1024 * 1024 * 1024;
      ZImgInfo info(2000, 16);
      const ZImgInfo output(2000 / ratio, 16 / ratio);
      std::vector<std::shared_ptr<ZImgSubBlock>> tiles;
      for (int i = 0; i < 2; ++i) {
        const size_t width = i == 0 ? 1000 / ratio + 1 : 1000 / ratio;
        auto pixels = std::make_shared<ZImg>(ZImgInfo(width, output.height));
        pixels->fill(i == 0 ? 37 : 212);
        const size_t nominalWidth = ratio == 1 ? width : 1000;
        tiles.push_back(std::make_shared<ZImgPackSubBlock>(pixels, ratio, 0, 0, i * 1000, 0, nominalWidth, 16));
        if (warm & (1u << i)) {
          ZImgCache::instance().insert(tiles.back(), pixels);
        }
      }
      if (ratio == 1) {
        // Supply a pyramid level so the pack retains the original descriptors.
        auto overview = std::make_shared<ZImg>(ZImgInfo(1000, 8));
        tiles.push_back(std::make_shared<ZImgPackSubBlock>(overview, 2, 0, 0, 0, 0, 2000, 16));
      }
      ZImgPack pack(source, &info, &tiles);
      constexpr auto bypass = ZImgPack::ReadRegionCachePolicy::Bypass;
      auto read = pack.readRegionToImgAsync(ratio, 1, 0, 0, 0, 0, 0, output, 0., 255., nullptr, {}, bypass);
      auto image = folly::coro::blockingWait(std::move(read));
      ASSERT_TRUE(image);
      EXPECT_EQ(*image->data<uint8_t>(1000 / ratio - 1, 0), 37);
      EXPECT_EQ(*image->data<uint8_t>(1000 / ratio, 0), 212);
      if (ratio == 1) {
        EXPECT_EQ(*image, pack.crop(ZImgRegion()));
      }
    }
  }
}

TEST(ZImgOmeTiffPack, PyramidCropIncludesDecodedColumnBeyondNominalBounds)
{
  ZImgSource source;
  source.filenames = {QStringLiteral("edge.nim")};
  source.totalFileSize = 2ULL * 1024 * 1024 * 1024;
  ZImgInfo info(2000, 16);
  std::vector<std::shared_ptr<ZImgSubBlock>> tiles;
  for (const int x : {1000, 0}) {
    auto pixels = std::make_shared<ZImg>(ZImgInfo(x == 0 ? 501 : 500, 8));
    pixels->fill(x == 0 ? 37 : 212);
    tiles.push_back(std::make_shared<ZImgPackSubBlock>(pixels, 2, 0, 0, x, 0, 1000, 16));
  }
  ZImgPack pack(source, &info, &tiles);
  const ZImgInfo output(2, 8);
  constexpr auto bypass = ZImgPack::ReadRegionCachePolicy::Bypass;
  auto region =
    folly::coro::blockingWait(pack.readRegionToImgAsync(2, 1, 500, 0, 0, 0, 0, output, 0., 255., nullptr, {}, bypass));
  ASSERT_TRUE(region);
  EXPECT_EQ(*region->data<uint8_t>(0, 0), 37);
  EXPECT_EQ(*region->data<uint8_t>(1, 0), 212);
}

TEST(ZImgOmeTiffPack, OverlappingNativeTilesCopyWholeVoxelsAcrossCroppedRowsAndPlanes)
{
  ZImgSource source;
  source.filenames = {QStringLiteral("overlap16.nim")};
  source.totalFileSize = 2ULL * 1024 * 1024 * 1024;
  ZImgInfo info(16, 12, 2, 1, 1, 2, VoxelFormat::Unsigned);
  std::vector<std::shared_ptr<ZImgSubBlock>> tiles;
  for (int z = 0; z < 2; ++z) {
    const auto add = [&](int x, int y, int w, int h, uint16_t v) {
      auto pixels = std::make_shared<ZImg>(ZImgInfo(w, h, 1, 1, 1, 2, VoxelFormat::Unsigned));
      pixels->fill(v);
      tiles.push_back(std::make_shared<ZImgPackSubBlock>(pixels, 1, 0, z, x, y, w, h));
    };
    add(0, 0, 16, 12, 0x00ff);
    add(6, 0, 4, 12, 0xff00);
    add(0, 4, 16, 4, 0x1616 + z);
    add(4, 3, 4, 3, 0x2222);
    add(4, 3, 4, 3, 0x3333);
  }
  const auto background = tiles.front();
  ZImgPack pack(source, &info, &tiles);
  const auto reference = pack.crop(ZImgRegion(2, 14, 1, 11, 0, 2));
  EXPECT_EQ(*reference.data<uint16_t>(0, 0), 0x00ff);
  EXPECT_EQ(*reference.data<uint16_t>(5, 0), 0xff00);
  EXPECT_EQ(*reference.data<uint16_t>(5, 3), 0x3333);
  EXPECT_EQ(*reference.data<uint16_t>(10, 4, 1), 0x1617);
  constexpr auto bypass = ZImgPack::ReadRegionCachePolicy::Bypass;
  for (bool cached : {false, true}) {
    SCOPED_TRACE(cached);
    // A late background decode must respect the masks of already copied foreground tiles.
    if (!cached) {
      ZImgCache::instance().remove(background);
    }
    ASSERT_EQ(ZImgCache::instance().contains(background), cached);
    const auto actual = folly::coro::blockingWait(
      pack.readRegionToImgAsync(1, 1, 2, 1, 0, 0, 0, reference.info(), 0., 65535., nullptr, {}, bypass));
    ASSERT_TRUE(actual);
    EXPECT_EQ(*actual, reference);
  }
  EXPECT_EQ(pack.wholeImg(), pack.crop({}));
}

TEST(ZImgOmeTiffPack, SparseDepthMatchesFullPaddedCubicResize)
{
  ZImgSource source;
  source.filenames = {QStringLiteral("sparse.nim")};
  source.totalFileSize = 2ULL * 1024 * 1024 * 1024;
  ZImgInfo info(32, 32, 17);
  std::vector<std::shared_ptr<ZImgSubBlock>> tiles;
  ZImgInfo output(16, 16, 16);
  output.voxelSizeZ = 0.5;
  auto padded = output;
  constexpr index_t step = 4;
  padded.depth *= step;
  ZImg expected(padded);
  for (const index_t z : {0, 8, 16}) {
    auto pixels = std::make_shared<ZImg>(ZImgInfo(16, 16));
    pixels->fill(255);
    tiles.push_back(std::make_shared<ZImgPackSubBlock>(pixels, 2, 0, z, 0, 0, 32, 32));
    expected.pasteImg(*pixels, ZVoxelCoordinate(0, 0, z + step, 0, 0));
  }
  expected.resize(output.width, output.height, output.depth, Interpolant::Cubic, true, false, false);
  ZImgPack pack(source, &info, &tiles);
  constexpr auto bypass = ZImgPack::ReadRegionCachePolicy::Bypass;
  auto read = pack.readRegionToImgAsync(2, step, 0, 0, -1, 0, 0, output, 0., 255., nullptr, {}, bypass);
  auto image = folly::coro::blockingWait(std::move(read));
  ASSERT_TRUE(image);
  EXPECT_EQ(*image, expected);
  EXPECT_EQ(image->voxelSizeZ(), expected.voxelSizeZ());
}

TEST(ZImgOmeTiffPack, CancelledTileReadCannotPublishAnIncompleteRegion)
{
  struct CancelOnRead final : ZImgReadStatsSink
  {
    folly::CancellationSource cancellation;
    std::optional<ZImgRegionBlockSource> resolved;

    void onSourceTileRead(const ZImgReadStatsContext&, size_t) override
    {
      cancellation.requestCancellation();
    }

    void onImgRegionBlockResolved(const ZImgReadStatsContext&, ZImgRegionBlockSource source, size_t, bool) override
    {
      resolved = source;
    }
  } sink;
  QTemporaryDir dir;
  ASSERT_TRUE(dir.isValid());
  const auto file = dir.filePath(QStringLiteral("cancel.tif"));
  const auto original = singleChannelImage(32, 16);
  original.save(file, FileFormat::Tiff);
  ZImgPack pack(ZImgSource(file, ZImgRegion(), 0, FileFormat::Tiff));
  const auto info = pack.imgInfo();
  const auto read = [&] {
    return pack.readRegionToImgAsync(1, 1, 0, 0, 0, 0, 0, info, 0., 255., &sink);
  };
  auto cancelled = folly::coro::co_withCancellation(sink.cancellation.getToken(), read());
  EXPECT_THROW((void)folly::coro::blockingWait(std::move(cancelled)), ZCancellationException);
  EXPECT_FALSE(sink.resolved.has_value());

  const auto retry = folly::coro::blockingWait(read());
  ASSERT_TRUE(retry);
  EXPECT_EQ(*retry, original);
  EXPECT_EQ(sink.resolved, ZImgRegionBlockSource::SourceRead);
  EXPECT_EQ(folly::coro::blockingWait(read()), retry);
  EXPECT_EQ(sink.resolved, ZImgRegionBlockSource::MemoryCache);
}

TEST(ZImgOmeTiffPack, ConcurrentPagingReadsShareOnlyTheDecode)
{
  struct PausedTile final : ZImgPackSubBlock
  {
    using ZImgPackSubBlock::ZImgPackSubBlock;
    mutable std::atomic<unsigned> reads{0};
    mutable std::promise<void> entered;
    mutable std::promise<void> release;
    bool fail = false;

    std::shared_ptr<ZImg> read() const override
    {
      if (++reads == 1) {
        entered.set_value();
        if (release.get_future().wait_for(std::chrono::seconds(10)) != std::future_status::ready) {
          throw ZException("timed out waiting for concurrent tile requests");
        }
        if (fail) {
          throw ZException("failed first decode");
        }
      }
      return ZImgPackSubBlock::read();
    }
  };

  for (bool fail : {false, true}) {
    SCOPED_TRACE(fail);
    ZImgSource source;
    source.filenames = {QStringLiteral("synthetic.nim")};
    source.totalFileSize = 2ULL * 1024 * 1024 * 1024;
    ZImgInfo info(8, 2);
    auto pixels = std::make_shared<ZImg>(ZImgInfo(4, 2));
    pixels->fill(43);
    auto tile = std::make_shared<PausedTile>(pixels, 1, 0, 0, 0, 0, 4, 2);
    tile->fail = fail;
    std::vector<std::shared_ptr<ZImgSubBlock>> tiles{tile,
                                                     std::make_shared<ZImgPackSubBlock>(pixels, 1, 0, 0, 4, 0, 4, 2)};
    ZImgPack pack(source, &info, &tiles);
    const auto read = [&](ZImg& output, size_t index = 0) {
      return pack.readTileToImgAsync(index, &output, 1, 1, index * 4, 0, 0, 0, {1, 1, 1});
    };
    ZImg untouched(pixels->info());
    untouched.fill(0);
    ZImg first = untouched, second = untouched, third = untouched, independent = untouched;
    folly::CancellationSource cancellation;
    auto owner = std::async(std::launch::async, [&] {
      folly::coro::blockingWait(folly::coro::co_withCancellation(cancellation.getToken(), read(first)));
    });
    ASSERT_EQ(tile->entered.get_future().wait_for(std::chrono::seconds(10)), std::future_status::ready);

    // A single worker must be able to start duplicates and still service another tile.
    folly::ManualExecutor worker;
    auto follower = folly::coro::co_withExecutor(&worker, read(second)).start();
    auto sameBatch =
      folly::coro::co_withExecutor(&worker, folly::coro::co_withCancellation(cancellation.getToken(), read(third)))
        .start();
    auto other = folly::coro::co_withExecutor(&worker, read(independent, 1)).start();
    worker.drain();
    EXPECT_FALSE(follower.isReady());
    EXPECT_FALSE(sameBatch.isReady());
    EXPECT_TRUE(other.isReady());
    if (!fail) {
      cancellation.requestCancellation();
    }
    tile->release.set_value();
    if (fail) {
      EXPECT_THROW(owner.get(), ZException);
      EXPECT_FALSE(ZImgCache::instance().contains(tile));
    } else {
      EXPECT_THROW(owner.get(), ZCancellationException);
      // The follower still needs the completed result even if it has already left the LRU.
      ZImgCache::instance().remove(tile);
    }
    worker.drain();
    EXPECT_EQ(tile->reads.load(), 1u);
    EXPECT_EQ(first, untouched);
    EXPECT_EQ(third, untouched);
    ASSERT_TRUE(other.isReady());
    std::move(other).get();
    EXPECT_EQ(independent, *pixels);
    ASSERT_TRUE(follower.isReady());
    ASSERT_TRUE(sameBatch.isReady());
    if (fail) {
      EXPECT_THROW(std::move(sameBatch).get(), ZException);
      EXPECT_THROW(std::move(follower).get(), ZException);
      EXPECT_EQ(second, untouched);
      folly::coro::blockingWait(read(second));
      EXPECT_EQ(tile->reads.load(), 2u);
    } else {
      EXPECT_THROW(std::move(sameBatch).get(), ZCancellationException);
      std::move(follower).get();
    }
    EXPECT_EQ(second, *pixels);
  }
}

TEST(ZImgOmeTiffPack, CountsSourceTileReadsSeparatelyFromAssembledRegions)
{
  QTemporaryDir directory;
  ASSERT_TRUE(directory.isValid());
  const auto path = directory.filePath(QStringLiteral("one-tile.tif"));
  writeTiffWithImageDescription(path, QStringLiteral("single strip"));
  ZImgPack pack(ZImgSource(path, ZImgRegion(), 0, FileFormat::Tiff));
  const auto info = pack.imgInfo();
  Z3DImgPagingFrameStats stats({.label = "tile reads", .numChannels = 2, .maxRounds = 2});

  // Both rounds assemble a new region. Only the first reads the underlying
  // TIFF strip because the second reuses the decoded source tile.
  for (uint32_t round = 0; round < 2; ++round) {
    auto read = pack.readRegionToImgAsync(1,
                                          1,
                                          0,
                                          0,
                                          0,
                                          0,
                                          0,
                                          info,
                                          0.,
                                          255.,
                                          &stats,
                                          {0, round},
                                          ZImgPack::ReadRegionCachePolicy::Bypass);
    ASSERT_NE(folly::coro::blockingWait(std::move(read)), nullptr);
  }

  // A network chunk may report decoded bytes without a file tile read.
  stats.onSourceLogicalBytes({1, 0}, 128);
  const auto summary = stats.formatSummary(true);
  SCOPED_TRACE(summary);
  std::istringstream stream(summary);
  std::vector<std::string> lines;
  for (std::string line; std::getline(stream, line);) {
    if (line.find("source_tile_reads=") != std::string::npos) {
      lines.push_back(line);
    }
  }
  ASSERT_EQ(lines.size(), 6u);
  EXPECT_TRUE(lines[0].starts_with("  Source decoded:") && lines[0].ends_with("source_tile_reads=1"));
  EXPECT_TRUE(lines[1].starts_with("  ch0: blocks=2 (mem=0 disk=0 source=2") &&
              lines[1].ends_with("source_tile_reads=1"));
  EXPECT_TRUE(lines[2].starts_with("    r0:") && lines[2].ends_with("source_tile_reads=1"));
  EXPECT_TRUE(lines[3].starts_with("    r1:") && lines[3].ends_with("source_tile_reads=0"));
  EXPECT_TRUE(lines[4].starts_with("  ch1:") && lines[4].ends_with("source_tile_reads=0"));
  EXPECT_TRUE(lines[5].starts_with("    r0:") && lines[5].ends_with("source_tile_reads=0"));
}

TEST(ZImgOmeTiffPack, ReadRatioUsesNativeSubIfdOverview)
{
  QTemporaryDir tmp;
  ASSERT_TRUE(tmp.isValid());
  const QString filename = QDir(tmp.path()).filePath(QStringLiteral("pack-pyramid.ome.tif"));

  ZImg img = singleChannelImage(1024, 768);
  img.save(filename, FileFormat::OmeTiff, ZImgWriteParameters{.compression = Compression::NONE});

  ZImgPack pack(ZImgSource(filename, ZImgRegion(), 0, FileFormat::OmeTiff));
  ZImg overview = pack.resizedImg(512, 384, 1, 0);
  EXPECT_EQ(overview.width(), 512u);
  EXPECT_EQ(overview.height(), 384u);
}

TEST(ZImgOmeTiffPack, DetailedInfoLoadsMetadataOnDemand)
{
  QTemporaryDir tmp;
  ASSERT_TRUE(tmp.isValid());
  const QString filename = QDir(tmp.path()).filePath(QStringLiteral("pack-metadata.tif"));

  writeTiffWithImageDescription(filename, QStringLiteral("eager-metadata-value"));
  ZImgPack pack(ZImgSource(filename, ZImgRegion(), 0, FileFormat::Tiff));

  writeTiffWithImageDescription(filename, QStringLiteral("lazy-metadata-value"));
  const QString detailedInfo = pack.detailedInfo();

  EXPECT_TRUE(detailedInfo.contains(QStringLiteral("lazy-metadata-value"))) << detailedInfo;
  EXPECT_FALSE(detailedInfo.contains(QStringLiteral("eager-metadata-value"))) << detailedInfo;
}

TEST(ZImgReadOptions, PixelsOnlyReadSkipsTiffMetadata)
{
  QTemporaryDir tmp;
  ASSERT_TRUE(tmp.isValid());
  const QString filename = QDir(tmp.path()).filePath(QStringLiteral("pixels-only-metadata.tif"));

  writeTiffWithImageDescription(filename, QStringLiteral("metadata-that-should-not-be-attached"));

  ZImg completeImg(filename, ZImgRegion(), 0, 1, 1, 1, FileFormat::Tiff);
  EXPECT_FALSE(completeImg.metadata().isEmpty());
  EXPECT_TRUE(QString::fromStdString(completeImg.metadata().toString())
                .contains(QStringLiteral("metadata-that-should-not-be-attached")));

  ZImg pixelsOnlyImg = ZImg::readImgPixelsOnly(filename, ZImgRegion(), 0, 1, 1, 1, FileFormat::Tiff);
  EXPECT_TRUE(pixelsOnlyImg.info().isSameType(completeImg.info()));
  EXPECT_TRUE(pixelsOnlyImg.info().isSameSize(completeImg.info()));
  EXPECT_TRUE(pixelsOnlyImg.metadata().isEmpty());
  EXPECT_FALSE(pixelsOnlyImg.hasThumbnail());
}

TEST(ZImgReadOptions, SubBlockReadUsesPixelsOnlyPolicy)
{
  QTemporaryDir tmp;
  ASSERT_TRUE(tmp.isValid());
  const QString filename = QDir(tmp.path()).filePath(QStringLiteral("subblock-pixels-only.tif"));

  writeTiffWithImageDescription(filename, QStringLiteral("subblock-metadata-that-should-not-be-attached"));

  std::vector<std::vector<std::shared_ptr<ZImgSubBlock>>> subBlocks;
  const std::vector<ZImgInfo> infos = ZImg::readImgInfos(filename, &subBlocks, FileFormat::Tiff);
  ASSERT_FALSE(infos.empty());
  ASSERT_FALSE(subBlocks.empty());
  ASSERT_FALSE(subBlocks[0].empty());

  const std::shared_ptr<ZImg> blockImg = subBlocks[0][0]->read();
  ASSERT_TRUE(blockImg);
  EXPECT_TRUE(blockImg->metadata().isEmpty());
  EXPECT_FALSE(blockImg->hasThumbnail());
}

} // namespace
} // namespace nim
