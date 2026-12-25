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

// Construct a small CZI in memory. Emit the on-disk DV layout independently of the reader.
struct Tile
{
  int x;
  std::optional<int> m;
  int value;
  int channel = 0;
  int scale = 1;
  QByteArray mask = {};
  int time = 0;
  int times = 1;
  int z = 0;
  int depth = 1;
  int width = 8;
  int height = 4;
  int scene = 0;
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
    QByteArray axes = dimension('X', tile.x, tile.width, tile.scale) + dimension('Y', 0, tile.height, tile.scale);
    if (tile.m) {
      axes += dimension('M', *tile.m);
    }
    axes += dimension('Z', tile.z, tile.depth) + dimension('C', tile.channel) + dimension('T', tile.time, tile.times) +
            dimension('S', tile.scene);
    QByteArray dv = QByteArray("DV") + littleEndian(pixelType) + littleEndian<qint64>(metadataPosition + file.size()) +
                    littleEndian(0) + littleEndian(compression) + QByteArray(1, tile.scale == 1 ? 0 : 2) +
                    QByteArray(5, 0) + littleEndian<int>(axes.size() / 20) + axes;
    directory += dv;
    QByteArray metadata;
    QByteArray attachment;
    const int width = tile.width / tile.scale;
    const int height = tile.height / tile.scale;
    if (!tile.mask.isEmpty()) {
      metadata = "<METADATA><AttachmentSchema><DataFormat>CHUNKCONTAINER</DataFormat></AttachmentSchema></METADATA>";
      const QByteArray payload =
        littleEndian(width) + littleEndian(height) + littleEndian(0) + littleEndian((width + 7) / 8) + tile.mask;
      attachment =
        QByteArray::fromHex("67eae3cbfc5b2b49a16aece378031448") + littleEndian<int>(payload.size()) + payload;
    }
    const auto count = width * height * tile.depth * tile.times;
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

TEST(ZImgCziOverlap, HigherMSpansBothPlanesOfAMixedDepthMosaic)
{
  QTemporaryDir dir;
  ASSERT_TRUE(dir.isValid());
  const auto path = dir.filePath(QStringLiteral("mixed-depth.czi"));
  // The left acquisition stores both Z planes together. The right one
  // stores each plane separately and has lower priority on both.
  writeCzi(path,
           {
             {.x = 0, .m = 1, .value = 212, .depth = 2},
             {.x = 4, .m = 0, .value = 31},
             {.x = 4, .m = 0, .value = 37, .z = 1}
  });
  ZImg expected(ZImgInfo(12, 4, 2));
  for (size_t z = 0; z < expected.depth(); ++z) {
    for (size_t y = 0; y < expected.height(); ++y) {
      for (size_t x = 0; x < expected.width(); ++x) {
        *expected.data<uint8_t>(x, y, z) = x < 8 ? 212 : (z == 0 ? 31 : 37);
      }
    }
  }
  EXPECT_EQ(readCzi(path), expected);
  const ZImgRegion crop(3, 9, 0, 4, 1, 2);
  EXPECT_EQ(readCzi(path, crop), expected.crop(crop));
  ZImgSource source(path, ZImgRegion(), 0, FileFormat::ZeissCZI);
  source.totalFileSize = 2ULL * 1024 * 1024 * 1024;
  ZImgPack pack(source);
  ASSERT_TRUE(pack.isDiskCached());
  EXPECT_EQ(pack.slice(1, 0), expected.crop({0, 12, 0, 4, 1, 2}));
}

TEST(ZImgCziOverlap, EqualMUsesDirectoryOrderAcrossDifferentStartingTimes)
{
  QTemporaryDir dir;
  ASSERT_TRUE(dir.isValid());
  const auto path = dir.filePath(QStringLiteral("mixed-time.czi"));
  writeCzi(path,
           {
             {.x = 4, .m = 1, .value = 37,  .time = 1 },
             {.x = 0, .m = 1, .value = 212, .times = 2}
  });
  const auto image = readCzi(path);
  ASSERT_EQ(image.numTimes(), 2u);
  EXPECT_EQ(*image.data<uint8_t>(4, 0, 0, 0, 1), 212);
  EXPECT_EQ(*image.data<uint8_t>(8, 0, 0, 0, 1), 37);
  checkPaged(path, image);
}

TEST(ZImgCziOverlap, MaskedStackDoesNotChangePlanarSceneExtraction)
{
  QTemporaryDir dir;
  ASSERT_TRUE(dir.isValid());
  const auto path = dir.filePath(QStringLiteral("mixed-scenes.czi"));
  writeCzi(path,
           {
             {.x = 0, .m = 0, .value = 37},
             {.x = 4, .m = 1, .value = 212},
             {.x = 16, .m = 1, .value = 212, .mask = QByteArray::fromHex("aa55ff00"), .depth = 2, .scene = 1},
             {.x = 20, .m = 0, .value = 37, .scene = 1},
             {.x = 20, .m = 0, .value = 19, .z = 1, .scene = 1}
  });
  EXPECT_EQ(*readCzi(path, {0, 8, 0, 4}).data<uint8_t>(4, 0), 37);
  const auto mosaic = readCzi(path);
  EXPECT_EQ(*mosaic.data<uint8_t>(4, 0), 212);
  checkPaged(path, mosaic);

  ZImgSource source(path, {}, 1, FileFormat::ZeissCZI);
  source.totalFileSize = 2ULL * 1024 * 1024 * 1024;
  ZImgPack pack(source);
  ASSERT_TRUE(pack.isDiskCached());
  const auto slice = pack.slice(1, 0);
  EXPECT_EQ(*slice.data<uint8_t>(4, 0), 212);
  EXPECT_EQ(*slice.data<uint8_t>(5, 0), 19);
  EXPECT_EQ(*slice.data<uint8_t>(4, 1), 19);
  EXPECT_EQ(*slice.data<uint8_t>(5, 1), 212);
}

TEST(ZImgCziOverlap, JoinedStackDoesNotLosePlanesAtAPartialPyramidLevel)
{
  QTemporaryDir dir;
  ASSERT_TRUE(dir.isValid());
  const auto path = dir.filePath(QStringLiteral("joined.czi"));
  writeCzi(path,
           {
             {.x = 0, .m = 0, .value = 37},
             {.x = 0, .m = 0, .value = 37, .scale = 2},
             {.x = 16, .m = 0, .value = 212, .depth = 2, .scene = 1}
  });
  ZImgSource source(QStringList{path}, Dimension::Z, true, {}, 0, FileFormat::ZeissCZI);
  source.totalFileSize = 2ULL * 1024 * 1024 * 1024;
  ZImgPack pack(source);
  ASSERT_TRUE(pack.isDiskCached());
  const auto image = pack.assembleChannelTime({2, 2, 1}, 0, 0);
  ASSERT_EQ(image.depth(), 3u);
  EXPECT_EQ(*image.data<uint8_t>(0, 0, 0), 37);
  EXPECT_EQ(*image.data<uint8_t>(0, 0, 1), 212);
  EXPECT_EQ(*image.data<uint8_t>(0, 0, 2), 212);
}

TEST(ZImgCziOverlap, JoinedPlanarScenesAndFilesUseOnlyCommonPyramidLevels)
{
  QTemporaryDir dir;
  ASSERT_TRUE(dir.isValid());
  const auto first = dir.filePath(QStringLiteral("first.czi"));
  const auto second = dir.filePath(QStringLiteral("second.czi"));
  const auto joined = dir.filePath(QStringLiteral("joined.czi"));
  // Distinct overview values distinguish use of a complete pyramid from
  // downsampling both native planes when one contributor lacks that level.
  writeCzi(joined,
           {
             {0, 0, 37},
             {0, 0, 41, 0, 2},
             {.x = 16, .m = 0, .value = 212, .scene = 1}
  });
  writeCzi(first,
           {
             {0, 0, 37},
             {0, 0, 41, 0, 2}
  });
  writeCzi(second,
           {
             {0, 0, 212}
  });
  const auto check = [](const QStringList& files, bool joinScenes, int a, int b) {
    SCOPED_TRACE(files.join(',').toStdString());
    ZImgSource source(files, Dimension::Z, joinScenes, {}, 0, FileFormat::ZeissCZI);
    source.totalFileSize = 2ULL * 1024 * 1024 * 1024;
    ZImgPack pack(source);
    ASSERT_TRUE(pack.isDiskCached());
    const auto image = pack.assembleChannelTime({2, 2, 1}, 0, 0);
    ASSERT_EQ(image.depth(), 2u);
    EXPECT_EQ(*image.data<uint8_t>(0, 0, 0), a);
    EXPECT_EQ(*image.data<uint8_t>(0, 0, 1), b);
  };
  check({joined}, true, 37, 212);
  check({first, second}, false, 37, 212);
  check({second, first}, false, 212, 37);
  writeCzi(second,
           {
             {0, 0, 212},
             {0, 0, 215, 0, 2}
  });
  check({first, second}, false, 41, 215);
}

TEST(ZImgCziOverlap, OverviewMustCoverAcquiredPlanesBeforeJoining)
{
  QTemporaryDir dir;
  ASSERT_TRUE(dir.isValid());
  const auto peer = dir.filePath(QStringLiteral("peer.czi"));
  writeCzi(peer,
           {
             {0, 0, 212},
             {0, 0, 215, 0, 2}
  });
  const auto check = [&](const QString& path, int channel, int time, int z) {
    const auto direct = readCzi(path, {}, 2);
    EXPECT_EQ(*direct.data<uint8_t>(0, 0, z, channel, time), 52);
    // A missing plane invalidates this ratio even for the planes it does contain.
    EXPECT_EQ(*direct.data<uint8_t>(0, 0), 37);
    QStringList files{path};
    if (z > 0) {
      files.push_back(peer);
    }
    ZImgSource source(files, Dimension::Z, false, {}, 0, FileFormat::ZeissCZI);
    source.totalFileSize = 2ULL * 1024 * 1024 * 1024;
    ZImgPack pack(source);
    ASSERT_TRUE(pack.isDiskCached());
    const auto image = pack.assembleChannelTime({2, 2, 1}, channel, time);
    EXPECT_EQ(*image.data<uint8_t>(0, 0, z), 52);
    if (z > 0) {
      ASSERT_EQ(image.depth(), 3u);
      EXPECT_EQ(*image.data<uint8_t>(0, 0, 2), 212);
    }
  };
  const auto slice = dir.filePath(QStringLiteral("slice.czi"));
  writeCzi(slice,
           {
             {0, 0, 37},
             {.x = 0, .m = 0, .value = 52, .z = 1},
             {0, 0, 41, 0, 2}
  });
  check(slice, 0, 0, 1);
  const auto channel = dir.filePath(QStringLiteral("channel.czi"));
  writeCzi(channel,
           {
             {0, 0, 37},
             {0, 0, 52, 1},
             {0, 0, 41, 0, 2}
  });
  check(channel, 1, 0, 0);
  const auto time = dir.filePath(QStringLiteral("time.czi"));
  writeCzi(time,
           {
             {0, 0, 37},
             {.x = 0, .m = 0, .value = 52, .time = 1},
             {0, 0, 41, 0, 2}
  });
  check(time, 0, 1, 0);
}

TEST(ZImgCziOverlap, DiscardedStackDoesNotSeparateNativeChannels)
{
  QTemporaryDir dir;
  ASSERT_TRUE(dir.isValid());
  const auto path = dir.filePath(QStringLiteral("stack.czi"));
  // The stacked overview lacks C1. After dropping it, the two Z0 tiles
  // must be grouped together so the later channel can retain the first.
  writeCzi(path,
           {
             {0, 0, 37},
             {.x = 0, .m = 0, .value = 140, .z = 1},
             {0, 1, 52, 1},
             {.x = 0, .m = 0, .value = 41, .scale = 2, .depth = 2}
  });
  ZImgSource source(path, ZImgRegion(), 0, FileFormat::ZeissCZI);
  source.totalFileSize = 2ULL * 1024 * 1024 * 1024;
  ZImgPack pack(source);
  ASSERT_TRUE(pack.isDiskCached());
  const auto channel = pack.assembleChannelTime({1, 1, 1}, 0, 0);
  EXPECT_EQ(*channel.data<uint8_t>(0, 0, 0), 37);
  EXPECT_EQ(*channel.data<uint8_t>(0, 0, 1), 140);
  EXPECT_EQ(*pack.assembleChannelTime({2, 2, 1}, 1, 0).data<uint8_t>(0, 0), 52);
}

TEST(ZImgCziOverlap, SparseAcquisitionKeepsCompleteOverview)
{
  QTemporaryDir dir;
  ASSERT_TRUE(dir.isValid());
  const auto path = dir.filePath(QStringLiteral("sparse.czi"));
  writeCzi(path,
           {
             {0, 0, 37},
             {.x = 0, .m = 0, .value = 52, .z = 2},
             {0, 0, 41, 0, 2},
             {.x = 0, .m = 0, .value = 57, .scale = 2, .z = 2}
  });
  const auto image = readCzi(path, {}, 2);
  ASSERT_EQ(image.depth(), 3u);
  EXPECT_EQ(*image.data<uint8_t>(0, 0, 0), 41);
  EXPECT_EQ(*image.data<uint8_t>(0, 0, 1), 0);
  EXPECT_EQ(*image.data<uint8_t>(0, 0, 2), 57);
  ZImgSource source(path, ZImgRegion(), 0, FileFormat::ZeissCZI);
  source.totalFileSize = 2ULL * 1024 * 1024 * 1024;
  ZImgPack pack(source);
  ASSERT_TRUE(pack.isDiskCached());
  EXPECT_EQ(pack.assembleChannelTime({2, 2, 1}, 0, 0), image);
}

TEST(ZImgCziOverlap, JoinedOverviewCropsUseTheGlobalPixelGrid)
{
  QTemporaryDir dir;
  ASSERT_TRUE(dir.isValid());
  const auto second = dir.filePath(QStringLiteral("second.czi"));
  writeCzi(second,
           {
             {0, 0, 212},
             {0, 0, 215, 0, 2},
             {0, 0, 219, 0, 4}
  });
  for (const auto axis : {Dimension::X, Dimension::Y}) {
    const bool horizontal = axis == Dimension::X;
    const auto first = dir.filePath(horizontal ? QStringLiteral("wide.czi") : QStringLiteral("tall.czi"));
    const int dx = horizontal ? 1 : 0;
    const int dy = horizontal ? 0 : 1;
    writeCzi(first,
             {
               {.x = 0, .m = 0, .value = 37, .width = 8 + dx, .height = 4 + dy},
               {.x = 0, .m = 0, .value = 41, .scale = 2, .width = 8 + 2 * dx, .height = 4 + 2 * dy},
               {.x = 0, .m = 0, .value = 45, .scale = 4, .width = 8 + 4 * dx, .height = 4 + 4 * dy}
    });
    ZImgSource source(QStringList{first, second}, axis, false, {}, 0, FileFormat::ZeissCZI, /*expandXY=*/false);
    source.totalFileSize = 2ULL * 1024 * 1024 * 1024;
    ZImgPack pack(source);
    ASSERT_TRUE(pack.isDiskCached());
    for (const auto scale : {2_uz, 4_uz}) {
      const auto x = horizontal ? (pack.imgInfo().width - 1) / scale : 0;
      const auto y = horizontal ? 0 : (pack.imgInfo().height - 1) / scale;
      auto pixel = pack.imgInfo();
      pixel.width = pixel.height = 1;
      constexpr auto bypass = ZImgPack::ReadRegionCachePolicy::Bypass;
      const auto crop = folly::coro::blockingWait(
        pack.readRegionToImgAsync(scale, 1, x, y, 0, 0, 0, pixel, 0., 255., nullptr, {}, bypass));
      ASSERT_TRUE(crop);
      const auto full = pack.assembleChannelTime({scale, scale, 1}, 0, 0);
      ASSERT_LT(x, full.width());
      ASSERT_LT(y, full.height());
      EXPECT_EQ(*full.data<uint8_t>(x, y), scale == 2 ? 215 : 219);
      EXPECT_EQ(*crop->data<uint8_t>(0, 0), *full.data<uint8_t>(x, y));
    }
  }
}

TEST(ZImgCziOverlap, ShortOverviewCannotLeaveAGapAtTheJoin)
{
  QTemporaryDir dir;
  ASSERT_TRUE(dir.isValid());
  const auto first = dir.filePath(QStringLiteral("first.czi"));
  const auto second = dir.filePath(QStringLiteral("second.czi"));
  // At 4x the first file stops at column 8. The next file starts at
  // column 9, so neither overview supplies the sample at 8.
  writeCzi(first,
           {
             {.x = 0, .m = 0, .value = 37, .width = 9},
             {.x = 0, .m = 0, .value = 41, .scale = 4, .width = 8}
  });
  writeCzi(second,
           {
             {.x = 0, .m = 0, .value = 37, .width = 11},
             {.x = 0, .m = 0, .value = 215, .scale = 4, .width = 12}
  });
  ZImgSource source(QStringList{first, second}, Dimension::X, false, {}, 0, FileFormat::ZeissCZI, /*expandXY=*/false);
  source.totalFileSize = 2ULL * 1024 * 1024 * 1024;
  ZImgPack pack(source);
  ASSERT_TRUE(pack.isDiskCached());
  const auto image = pack.assembleChannelTime({4, 4, 1}, 0, 0);
  ASSERT_EQ(image.width(), 5u);
  for (size_t x = 0; x < image.width(); ++x) {
    EXPECT_EQ(*image.data<uint8_t>(x, 0), 37);
  }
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

TEST(ZImgCziOverlap, DeferredOverviewComposesAnExactAcquisitionFootprint)
{
  QTemporaryDir dir;
  ASSERT_TRUE(dir.isValid());
  const auto path = dir.filePath(QStringLiteral("deferred.czi"));
  // At half scale the first 512-pixel overview tile needs exactly the
  // left acquisition's footprint. Only explicit extraction returns it raw.
  writeCzi(path,
           {
             {.x = 0,   .m = 0, .value = 37,  .width = 1024, .height = 1024},
             {.x = 512, .m = 1, .value = 212, .width = 1024, .height = 1024}
  });
  const auto raw = readCzi(path, {0, 1024, 0, 1024});
  EXPECT_EQ(*raw.data<uint8_t>(768, 512), 37);
  const auto reduced = readCzi(path, {0, 1024, 0, 1024}, 2);
  EXPECT_EQ(*reduced.data<uint8_t>(384, 256), 212);
  const auto native = readCzi(path);
  ASSERT_EQ(*native.data<uint8_t>(768, 512), 212);
  const auto expected = native.blockDownsampled(2, 2, 1, ImgMergeMode::Interpolation);
  ASSERT_EQ(*expected.data<uint8_t>(384, 256), 212);
  checkPaged(path, expected, 2);
}

TEST(ZImgCziOverlap, SequenceTilesComposeEachAcquisitionBeforeConcatenating)
{
  QTemporaryDir dir;
  ASSERT_TRUE(dir.isValid());
  const auto path = dir.filePath(QStringLiteral("sequence.czi"));
  writeCzi(path,
           {
             {0, 0, 37 },
             {4, 1, 212}
  });
  const ZImgSource source(QStringList{path, path}, Dimension::C, false, {0, 8, 0, 4});
  const auto image = ZImgTileSubBlock(source).read();
  ASSERT_EQ(image->numChannels(), 2u);
  for (size_t c = 0; c < image->numChannels(); ++c) {
    EXPECT_EQ(*image->data<uint8_t>(0, 0, 0, c), 37);
    EXPECT_EQ(*image->data<uint8_t>(4, 0, 0, c), 212);
  }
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
