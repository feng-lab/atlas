#include "zexception.h"
#include "zimgpack.h"
#include "zimgpackvoxelvolume.h"
#include "zimgzeissczi.h"

#include <folly/coro/BlockingWait.h>
#include <gtest/gtest.h>
#include <zstd.h>

#include <QFile>
#include <QTemporaryDir>
#include <QtEndian>
#include <initializer_list>
#include <limits>
#include <optional>
#include <utility>

namespace nim {
namespace {

// Construct a small CZI in memory. Each tile covers 8 × 4
// full-resolution pixels. Emit the on-disk DV layout independently of the reader.
struct Tile
{
  int x;
  std::optional<int> m;
  int value;
  int channel = 0;
  int scale = 1;
  QByteArray mask = {};
  int time = 0;
};

template<typename T>
QByteArray littleEndian(T value)
{
  const auto word = qToLittleEndian(value);
  return QByteArray(reinterpret_cast<const char*>(&word), sizeof(word));
}

QByteArray segment(const QByteArray& name, const QByteArray& data)
{
  const qint64 allocated = (data.size() + 31) / 32 * 32;
  return name.leftJustified(16, 0) + littleEndian(allocated) + littleEndian<qint64>(data.size()) +
         data.leftJustified(allocated, 0);
}

QByteArray dimension(char axis, int start, int size = 1, int scale = 1)
{
  return QByteArray(1, axis).leftJustified(4, 0) + littleEndian(start) + littleEndian(size) + littleEndian(0) +
         littleEndian(size / scale);
}

struct Encoding
{
  int compression = 0;
  bool split16 = false;
  bool bgr = false;
  bool truncate = false;
};

void writeCzi(const QString& filename, std::initializer_list<Tile> tiles, Encoding encoding = {})
{
  const auto [compression, split16, bgr, truncate] = encoding;
  const int pixelType = bgr ? 3 : (split16 ? 1 : 0);
  const QByteArray xml("<ImageDocument><Metadata/></ImageDocument>");
  const qint64 metadataPosition = 32 + 512;
  QByteArray file = segment("ZISRAWMETADATA", littleEndian<int>(xml.size()).leftJustified(256, 0) + xml);
  QByteArray directory = littleEndian<int>(tiles.size()).leftJustified(128, 0);
  for (const auto& tile : tiles) {
    QByteArray axes = dimension('X', tile.x, 8, tile.scale) + dimension('Y', 0, 4, tile.scale);
    if (tile.m) {
      axes += dimension('M', *tile.m);
    }
    axes += dimension('Z', 0) + dimension('C', tile.channel) + dimension('T', tile.time) + dimension('S', 0);
    QByteArray dv = QByteArray("DV") + littleEndian(pixelType) + littleEndian<qint64>(metadataPosition + file.size()) +
                    littleEndian(0) + littleEndian(compression) + QByteArray(1, tile.scale == 1 ? 0 : 2) +
                    QByteArray(5, 0) + littleEndian<int>(axes.size() / 20) + axes;
    directory += dv;
    QByteArray metadata;
    QByteArray attachment;
    if (!tile.mask.isEmpty()) {
      metadata = "<METADATA><AttachmentSchema><DataFormat>CHUNKCONTAINER</DataFormat></AttachmentSchema></METADATA>";
      const QByteArray payload = littleEndian(8) + littleEndian(4) + littleEndian(0) + littleEndian(1) + tile.mask;
      attachment =
        QByteArray::fromHex("67eae3cbfc5b2b49a16aece378031448") + littleEndian<int>(payload.size()) + payload;
    }
    const auto count = 8 * 4 / (tile.scale * tile.scale);
    QByteArray pixels(count, static_cast<char>(tile.value & 255));
    if (bgr) {
      pixels.clear();
      for (int i = 0; i < count; ++i) {
        pixels.append(static_cast<char>(tile.value))
          .append(static_cast<char>(tile.value + 1))
          .append(static_cast<char>(tile.value + 2));
      }
    } else if (split16) {
      pixels.append(count, static_cast<char>(tile.value >> 8));
    }
    if (compression) {
      QByteArray frame(ZSTD_compressBound(pixels.size()), 0);
      const auto bytes = ZSTD_compress(frame.data(), frame.size(), pixels.constData(), pixels.size(), 3);
      ASSERT_FALSE(ZSTD_isError(bytes));
      frame.resize(bytes);
      if (compression == 6) {
        frame.prepend(QByteArray::fromHex(split16 ? "030101" : "030100"));
      }
      if (truncate) {
        frame.chop(1);
      }
      pixels = std::move(frame);
    }
    const QByteArray header = littleEndian<int>(metadata.size()) + littleEndian<int>(attachment.size()) +
                              littleEndian<qint64>(pixels.size()) + dv;
    file += segment("ZISRAWSUBBLOCK", header.leftJustified(256, 0) + metadata + pixels + attachment);
  }
  const qint64 directoryPosition = metadataPosition + file.size();
  file += segment("ZISRAWDIRECTORY", directory);
  const QByteArray guid = QByteArray::fromHex("037cd67b09eb447f9e5cd316df15caf0");
  const QByteArray header = littleEndian(1).leftJustified(16, 0) + guid + guid + littleEndian(0) +
                            littleEndian(directoryPosition) + littleEndian(metadataPosition);
  file.prepend(segment("ZISRAWFILE", header.leftJustified(512, 0)));
  QFile output(filename);
  ASSERT_TRUE(output.open(QIODevice::WriteOnly));
  ASSERT_EQ(output.write(file), file.size());
}

ZImg readCzi(const QString& path, const ZImgRegion& region = {}, size_t scale = 1)
{
  ZImg image;
  ZImgZeissCZI::instance().readImg(path, image, region, 0, scale, scale, 1, ZImgReadOptions::pixelsOnly());
  return image;
}

void checkPaged(const QString& path, const ZImg& expected, int scale = 1)
{
  // Keep the native tile descriptors even for this tiny image.
  ZImgSource source(path, ZImgRegion(), 0, FileFormat::ZeissCZI);
  source.totalFileSize = 2ULL * 1024 * 1024 * 1024;
  auto sharedPack = std::make_shared<ZImgPack>(source);
  auto& pack = *sharedPack;
  const auto w = expected.width();
  const auto h = expected.height();
  const auto maximum = pack.imgInfo().dataRangeMax();
  for (size_t t = 0; t < expected.numTimes(); ++t) {
    const auto view = expected.createView(-1, t);
    for (size_t c = 0; c < expected.numChannels(); ++c) {
      const auto channel = expected.createView(c, t);
      // First assemble the region, then check the cache hit.
      for (int visit = 0; visit < 2; ++visit) {
        auto region =
          folly::coro::blockingWait(pack.readRegionToImgAsync(scale, 1, 0, 0, 0, c, t, channel.info(), 0., maximum));
        ASSERT_TRUE(region);
        EXPECT_EQ(*region, channel);
      }
      const auto ratio = static_cast<size_t>(scale);
      EXPECT_EQ(pack.assembleChannelTime({ratio, ratio, 1}, c, t), channel);
      if (scale == 1) {
        ZImgPackVoxelVolume tracing(sharedPack, c, t);
        for (size_t y = 0; y < h; ++y) {
          for (size_t x = 0; x < w; ++x) {
            const auto value = channel.value<double>(x, y, 0, 0, 0);
            EXPECT_EQ(pack.value(x, y, 0, c, t), value);
            EXPECT_EQ(pack.displayValue(x, y, 0, c, t), value);
            EXPECT_EQ(tracing.valueAsDouble(x, y, 0), value);
          }
          // Enter the overlap after caching each side in turn.
          for (size_t x = w; x-- > 0;) {
            EXPECT_EQ(tracing.valueAsDouble(x, y, 0), channel.value<double>(x, y, 0, 0, 0));
          }
        }
      }
    }
    const auto preview = folly::coro::blockingWait(pack.resizedImgCachedAsync(w, h, 1, t));
    ASSERT_TRUE(preview.image);
    EXPECT_EQ(*preview.image, view);
    const auto cached = pack.resizedImgCached(w, h, 1, t);
    ASSERT_TRUE(cached);
    EXPECT_EQ(*cached, view);
    EXPECT_EQ(pack.resizedImg(w, h, 1, t), view);
    if (scale == 1) {
      EXPECT_EQ(pack.slice(0, t), view);
    }
  }
  if (scale == 1) {
    EXPECT_EQ(pack.crop({}), expected);
    EXPECT_EQ(pack.wholeImg(), expected);
  }
}

TEST(ZImgCziOverlap, HighestMOverridesCoordinatesAndDirectoryOrderForBothChannels)
{
  QTemporaryDir dir;
  ASSERT_TRUE(dir.isValid());
  const auto path = dir.filePath(QStringLiteral("two-channels.czi"));
  writeCzi(path,
           {
             {0, 1, 173, 1},
             {4, 0, 37},
             {0, 1, 212},
             {4, 0, 91, 1}
  });
  const auto image = readCzi(path);
  ASSERT_EQ(image.width(), 12u);
  ASSERT_EQ(image.numChannels(), 2u);
  for (int x = 0; x < 12; ++x) {
    EXPECT_EQ(*image.data<uint8_t>(x, 0, 0, 0), x < 8 ? 212 : 37);
    EXPECT_EQ(*image.data<uint8_t>(x, 0, 0, 1), x < 8 ? 173 : 91);
  }
  EXPECT_EQ(readCzi(path, {3, 9, 1, 3}), image.crop({3, 9, 1, 3}));
  checkPaged(path, image);
}

TEST(ZImgCziOverlap, DistinctMAtSameOriginSurviveChannelGrouping)
{
  QTemporaryDir dir;
  ASSERT_TRUE(dir.isValid());
  const auto path = dir.filePath(QStringLiteral("same-origin.czi"));
  writeCzi(path,
           {
             {0, 0, 37},
             {0, 1, 173, 1},
             {0, 1, 212},
             {0, 0, 91, 1},
             {4, 2, 199},
             {4, 2, 109, 1}
  });
  const auto image = readCzi(path);
  ASSERT_EQ(image.numChannels(), 2u);
  EXPECT_EQ(*image.data<uint8_t>(0, 0, 0, 0), 212);
  EXPECT_EQ(*image.data<uint8_t>(0, 0, 0, 1), 173);
  EXPECT_EQ(*image.data<uint8_t>(4, 0, 0, 0), 199);
  // Two tiles share the requested footprint. This cannot be a unique
  // acquisition tile, so the higher-priority neighbor must remain visible.
  EXPECT_EQ(readCzi(path, {0, 8, 0, 4}), image.crop({0, 8, 0, 4}));
  checkPaged(path, image);
}

TEST(ZImgCziOverlap, MissingOrEqualMUsesDirectoryOrderPerChannel)
{
  QTemporaryDir dir;
  ASSERT_TRUE(dir.isValid());
  for (const auto m : {std::optional<int>(), std::optional<int>(7)}) {
    const auto path = dir.filePath(m ? QStringLiteral("equal.czi") : QStringLiteral("no-index.czi"));
    // The last tile comes from the left in channel 0 and from the right in channel 1.
    writeCzi(path,
             {
               {4, m, 37},
               {0, m, 173, 1},
               {0, m, 212},
               {4, m, 91, 1}
    });
    const auto image = readCzi(path);
    ASSERT_EQ(image.numChannels(), 2u);
    EXPECT_EQ(*image.data<uint8_t>(4, 0, 0, 0), 212);
    EXPECT_EQ(*image.data<uint8_t>(4, 0, 0, 1), 91);
    checkPaged(path, image);
  }
}

TEST(ZImgCziOverlap, MissingChannelPreservesLowerTile)
{
  QTemporaryDir dir;
  ASSERT_TRUE(dir.isValid());
  const auto path = dir.filePath(QStringLiteral("sparse.czi"));
  // Channel 1 only exists on the right. Its intensities in the overlap
  // must survive pasting the left tile even though the latter has higher M.
  writeCzi(path,
           {
             {4, 0, 37},
             {0, 1, 212},
             {4, 0, 91, 1}
  });
  const auto image = readCzi(path);
  ASSERT_EQ(image.numChannels(), 2u);
  EXPECT_EQ(*image.data<uint8_t>(4, 0, 0, 0), 212);
  EXPECT_EQ(*image.data<uint8_t>(4, 0, 0, 1), 91);
  EXPECT_EQ(*image.data<uint8_t>(3, 0, 0, 1), 0);
  checkPaged(path, image);
}

TEST(ZImgCziOverlap, ValidSignedMOutranksAbsentAndReservedIndices)
{
  QTemporaryDir dir;
  ASSERT_TRUE(dir.isValid());
  const auto path = dir.filePath(QStringLiteral("signed.czi"));
  writeCzi(path,
           {
             {0, -1,                              212},
             {4, std::nullopt,                    37 },
             {4, std::numeric_limits<int>::min(), 47 },
             {4, std::numeric_limits<int>::max(), 57 }
  });
  const auto image = readCzi(path);
  EXPECT_EQ(*image.data<uint8_t>(4, 0), 212);
  EXPECT_EQ(*image.data<uint8_t>(8, 0), 57);
  checkPaged(path, image);
}

TEST(ZImgCziOverlap, CoincidentTilesApplyMIndependentlyPerTimePoint)
{
  QTemporaryDir dir;
  ASSERT_TRUE(dir.isValid());
  const auto path = dir.filePath(QStringLiteral("times.czi"));
  writeCzi(path,
           {
             {.x = 0, .m = 1, .value = 212, .time = 0},
             {.x = 0, .m = 0, .value = 37,  .time = 1},
             {.x = 0, .m = 0, .value = 47,  .time = 0},
             {.x = 0, .m = 1, .value = 91,  .time = 1}
  });
  const auto image = readCzi(path);
  ASSERT_EQ(image.numTimes(), 2u);
  EXPECT_EQ(*image.data<uint8_t>(4, 0, 0, 0, 0), 212);
  EXPECT_EQ(*image.data<uint8_t>(4, 0, 0, 0, 1), 91);
  checkPaged(path, image);
}

TEST(ZImgCziOverlap, PyramidUsesDirectoryOrderAtReducedResolution)
{
  QTemporaryDir dir;
  ASSERT_TRUE(dir.isValid());
  const auto path = dir.filePath(QStringLiteral("pyramid.czi"));
  // ZEISS applies M to acquisition tiles only. Conflicting M values in
  // overview tiles must not change the overlap winner at that level.
  writeCzi(path,
           {
             {4, 0, 24},
             {0, 1, 194},
             {4, 1, 37, 0, 2},
             {0, 0, 212, 0, 2}
  });
  const auto image = readCzi(path, {}, 2);
  ASSERT_EQ(image.width(), 6u);
  EXPECT_EQ(*image.data<uint8_t>(3, 0), 212);
  EXPECT_EQ(*image.data<uint8_t>(4, 0), 37);
  EXPECT_EQ(readCzi(path, {4, 10, 0, 4}, 2), image.crop({2, 5, 0, 2}));
  checkPaged(path, image, 2);
}

TEST(ZImgCziOverlap, PyramidCropKeepsTheGlobalPixelGridAtOddTileOrigins)
{
  QTemporaryDir dir;
  ASSERT_TRUE(dir.isValid());
  const auto path = dir.filePath(QStringLiteral("odd.czi"));
  // At half scale the foreground tile starts at column two and ends at
  // column five. Translating before rounding used to drop the last column.
  writeCzi(path,
           {
             {0, 0, 17},
             {4, 1, 31},
             {0, 0, 17, 0, 2},
             {3, 1, 212, 0, 2}
  });
  const auto image = readCzi(path, {}, 2);
  ASSERT_EQ(image.width(), 6u);
  EXPECT_EQ(*image.data<uint8_t>(1, 0), 17);
  EXPECT_EQ(*image.data<uint8_t>(5, 0), 212);
  const auto expected = image.crop({2, 6, 0, 2});
  EXPECT_EQ(readCzi(path, {4, 12, 0, 4}, 2), expected);
  EXPECT_EQ(readCzi(path, {3, 7, 0, 4}, 2), image.crop({1, 3, 0, 2}));
  ZImgSource source(path, ZImgRegion(), 0, FileFormat::ZeissCZI);
  source.totalFileSize = 2ULL * 1024 * 1024 * 1024;
  ZImgPack pack(source);
  constexpr auto bypass = ZImgPack::ReadRegionCachePolicy::Bypass;
  auto region = folly::coro::blockingWait(
    pack.readRegionToImgAsync(2, 1, 2, 0, 0, 0, 0, expected.info(), 0., 255., nullptr, {}, bypass));
  ASSERT_TRUE(region);
  EXPECT_EQ(*region, expected);
}

TEST(ZImgCziOverlap, ExactAcquisitionFootprintStillExtractsTileForRestitching)
{
  QTemporaryDir dir;
  ASSERT_TRUE(dir.isValid());
  const auto path = dir.filePath(QStringLiteral("restitch.czi"));
  writeCzi(path,
           {
             {4, 0, 37 },
             {0, 1, 212}
  });
  const auto tile = readCzi(path, {4, 12, 0, 4});
  EXPECT_EQ(*tile.data<uint8_t>(0, 0), 37);
  EXPECT_EQ(*readCzi(path).data<uint8_t>(4, 0), 212);
}

TEST(ZImgCziOverlap, InvalidPixelsRevealUnderlyingTile)
{
  QTemporaryDir dir;
  ASSERT_TRUE(dir.isValid());
  const auto path = dir.filePath(QStringLiteral("mask.czi"));
  writeCzi(path,
           {
             {4, 0, 37},
             {0, 1, 212, 0, 1, QByteArray::fromHex("aa55ff00")}
  });
  const auto image = readCzi(path);
  EXPECT_EQ(*image.data<uint8_t>(1, 0), 0);
  EXPECT_EQ(*image.data<uint8_t>(4, 0), 212);
  EXPECT_EQ(*image.data<uint8_t>(5, 0), 37);
  EXPECT_EQ(*image.data<uint8_t>(4, 1), 37);
  EXPECT_EQ(*image.data<uint8_t>(5, 1), 212);
  EXPECT_EQ(readCzi(path, {3, 9, 1, 3}), image.crop({3, 9, 1, 3}));
  EXPECT_EQ(readCzi(path, {0, 8, 0, 4}), image.crop({0, 8, 0, 4}));
  checkPaged(path, image);

  // Identity shading correction must also preserve the composition mask.
  const ZImgInfo tileInfo(8, 4, 1, 1, 1, sizeof(double), VoxelFormat::Float);
  const ZImg dark(tileInfo);
  ZImg flat(tileInfo);
  flat.fill(1.);
  EXPECT_EQ(ZImgZeissCZI::instance().correctShading(path, 0, 0, dark, flat, ZImgZeissCZI::CorrectionMode::Direct),
            image);
}

TEST(ZImgCziOverlap, TruncatedValidPixelMaskIsRejected)
{
  QTemporaryDir dir;
  ASSERT_TRUE(dir.isValid());
  const auto path = dir.filePath(QStringLiteral("bad-mask.czi"));
  writeCzi(path,
           {
             {4, 0, 37},
             {0, 1, 212, 0, 1, QByteArray::fromHex("aa55ff")}
  });
  EXPECT_THROW(readCzi(path), ZException);
}

TEST(ZImgCziOverlap, BothZstdModesRetainMOrder)
{
  QTemporaryDir dir;
  ASSERT_TRUE(dir.isValid());
  for (int compression : {5, 6}) {
    const auto path = dir.filePath(QStringLiteral("codec-%1.czi").arg(compression));
    writeCzi(path,
             {
               {0, 1, 212},
               {4, 0, 37 }
    },
             {.compression = compression});
    const auto image = readCzi(path);
    EXPECT_EQ(*image.data<uint8_t>(4, 0), 212);
    EXPECT_EQ(*image.data<uint8_t>(8, 0), 37);
    checkPaged(path, image);
  }
}

TEST(ZImgCziOverlap, Zstd1ReassemblesGray16BytePlanes)
{
  QTemporaryDir dir;
  ASSERT_TRUE(dir.isValid());
  const auto path = dir.filePath(QStringLiteral("split.czi"));
  writeCzi(path,
           {
             {0, 1, 0x1234},
             {4, 0, 0x5678}
  },
           {.compression = 6, .split16 = true});
  const auto image = readCzi(path);
  ASSERT_EQ(image.bytesPerVoxel(), 2u);
  EXPECT_EQ(*image.data<uint16_t>(4, 0), 0x1234);
  EXPECT_EQ(*image.data<uint16_t>(8, 0), 0x5678);
  checkPaged(path, image);
}

TEST(ZImgCziOverlap, PackedColorCropRetainsRequestedGreenChannel)
{
  QTemporaryDir dir;
  ASSERT_TRUE(dir.isValid());
  const auto path = dir.filePath(QStringLiteral("packed.czi"));
  writeCzi(path,
           {
             {0, 1, 81},
             {4, 0, 33}
  },
           {.compression = 6, .bgr = true});
  const auto image = readCzi(path);
  ASSERT_EQ(image.numChannels(), 3u);
  EXPECT_EQ(*image.data<uint8_t>(4, 0, 0, 0), 83);
  EXPECT_EQ(*image.data<uint8_t>(4, 0, 0, 1), 82);
  EXPECT_EQ(*image.data<uint8_t>(4, 0, 0, 2), 81);
  const ZImgRegion green(3, 10, 1, 3, 0, 1, 1, 2);
  EXPECT_EQ(readCzi(path, green), image.crop(green));
  checkPaged(path, image);
}

TEST(ZImgCziOverlap, TruncatedZstdFrameIsRejected)
{
  QTemporaryDir dir;
  ASSERT_TRUE(dir.isValid());
  const auto path = dir.filePath(QStringLiteral("bad-zstd.czi"));
  writeCzi(path,
           {
             {0, 0, 42}
  },
           {.compression = 6, .truncate = true});
  EXPECT_THROW(readCzi(path), ZException);
}

} // namespace
} // namespace nim
