#include "z3dimgpagingstats.h"
#include "zexception.h"
#include "zimg.h"
#include "zimgcache.h"
#include "zimgpack.h"
#include "ztiff.h"

#include <folly/coro/BlockingWait.h>
#include <gtest/gtest.h>

#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <optional>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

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
