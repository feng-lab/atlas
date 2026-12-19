#include "z3danimationtile.h"
#include "zexception.h"
#include "zglmutils.h"
#include "zimg.h"

#include <gtest/gtest.h>

#include <QFile>
#include <QTemporaryDir>
#include <cstddef>
#include <cstdint>

namespace nim {
namespace {

ZImg makeFrame()
{
  ZImgInfo info(7, 3, 1, 4);
  info.lastChannelIsAlphaChannel = true;
  ZImg frame(info);
  for (size_t c = 0; c < frame.numChannels(); ++c) {
    for (size_t i = 0; i < frame.channelVoxelNumber(); ++i) {
      frame.channelData<uint8_t>(c)[i] = static_cast<uint8_t>(97 * c + 53 * i);
    }
  }
  // Force both directions of byte wraparound, including color under zero alpha.
  for (size_t c = 0; c < frame.numChannels(); ++c) {
    frame.channelData<uint8_t>(c)[5] = c == 1 ? 255 : 0;
    frame.channelData<uint8_t>(c)[6] = c == 1 ? 0 : 255;
  }
  return frame;
}

TEST(Z3DAnimationTileTest, PreservesRgbaWhenAssemblingOddEdgeTiles)
{
  QTemporaryDir tmp;
  ASSERT_TRUE(tmp.isValid());
  const auto source = makeFrame();
  ZImg assembled(source.info());
  for (const auto& region : {ZImgRegion(0, 4, 0, 3), ZImgRegion(4, 7, 0, 3)}) {
    const auto path = tmp.filePath(QString("tile_%1").arg(region.start.x));
    Z3DAnimationTile::write(path, source.crop(region));
    const auto tile = Z3DAnimationTile::read(path, glm::uvec2(region.end.x - region.start.x, 3));
    EXPECT_TRUE(tile.info().lastChannelIsAlphaChannel);
    assembled.pasteImg(tile, region.start);
  }
  EXPECT_EQ(assembled, source);
}

TEST(Z3DAnimationTileTest, PreservesOpaqueGrayAsRgba)
{
  QTemporaryDir tmp;
  ASSERT_TRUE(tmp.isValid());
  const auto path = tmp.filePath("gray");
  auto source = makeFrame();
  for (size_t c = 0; c < source.numChannels(); ++c) {
    source.channelData<uint8_t>(c)[0] = c == 3 ? 255 : 127;
  }
  const ZImgRegion pixel(0, 1, 0, 1);
  Z3DAnimationTile::write(path, source.crop(pixel));
  const auto tile = Z3DAnimationTile::read(path, glm::uvec2(1, 1));
  EXPECT_EQ(tile, source.crop(pixel));
  EXPECT_TRUE(tile.info().lastChannelIsAlphaChannel);
}

TEST(Z3DAnimationTileTest, RejectsMissingTileAndMismatchedDimensions)
{
  QTemporaryDir tmp;
  ASSERT_TRUE(tmp.isValid());
  const auto path = tmp.filePath("tile");
  EXPECT_THROW(static_cast<void>(Z3DAnimationTile::read(path, glm::uvec2(7, 3))), ZException);
  Z3DAnimationTile::write(path, makeFrame());
  // A swapped extent has the right byte count but cannot be pasted correctly.
  EXPECT_THROW(static_cast<void>(Z3DAnimationTile::read(path, glm::uvec2(3, 7))), ZException);
  EXPECT_THROW(static_cast<void>(Z3DAnimationTile::read(path, glm::uvec2(7, 2))), ZException);
}

TEST(Z3DAnimationTileTest, RejectsTruncationCorruptionAndTrailingBytes)
{
  QTemporaryDir tmp;
  ASSERT_TRUE(tmp.isValid());
  QFile file(tmp.filePath("tile"));
  Z3DAnimationTile::write(file.fileName(), makeFrame());
  ASSERT_TRUE(file.open(QIODevice::ReadOnly));
  const auto bytes = file.readAll();
  file.close();
  ASSERT_GT(bytes.size(), 1);
  const auto reject = [&file](const QByteArray& damaged) {
    ASSERT_TRUE(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
    ASSERT_EQ(file.write(damaged), damaged.size());
    file.close();
    EXPECT_THROW(static_cast<void>(Z3DAnimationTile::read(file.fileName(), glm::uvec2(7, 3))), ZException);
  };
  auto badMagic = bytes;
  badMagic.front() ^= 1;
  auto badChecksum = bytes;
  badChecksum.back() ^= 1;
  reject(bytes.left(1));
  reject(badMagic);
  reject(bytes.chopped(1));
  reject(badChecksum);
  reject(bytes + 'x');
}

TEST(Z3DAnimationTileTest, ReportsWriteFailure)
{
  QTemporaryDir tmp;
  ASSERT_TRUE(tmp.isValid());
  EXPECT_THROW(Z3DAnimationTile::write(tmp.path(), makeFrame()), ZException);
}

} // namespace
} // namespace nim
