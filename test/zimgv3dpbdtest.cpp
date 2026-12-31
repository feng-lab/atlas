#include "zexception.h"
#include "zimg.h"
#include "zioreadstats.h"

#include <gtest/gtest.h>

#include <QDataStream>
#include <QDateTime>
#include <QFile>
#include <QSaveFile>
#include <QTemporaryDir>

#include <array>
#include <future>
#include <vector>

namespace nim {
namespace {

QByteArray pbd(quint16 bytesPerVoxel, std::array<quint32, 4> shape, const QByteArray& packets, char order = 'L')
{
  QByteArray bytes("v3d_volume_pkbitdf_encod");
  bytes.append(order);
  QDataStream stream(&bytes, QIODevice::WriteOnly | QIODevice::Append);
  stream.setByteOrder(order == 'B' ? QDataStream::BigEndian : QDataStream::LittleEndian);
  stream << bytesPerVoxel;
  for (auto extent : shape) {
    stream << extent;
  }
  return bytes + packets;
}

bool writeFile(const QString& path, const QByteArray& bytes)
{
  QFile file(path);
  return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size() && file.flush();
}

template<typename T>
void expectVoxels(const ZImg& img, const std::vector<T>& expected)
{
  ASSERT_TRUE(img.isType<T>());
  ASSERT_EQ(img.voxelNumber(), expected.size());
  for (size_t i = 0; i < expected.size(); ++i) {
    EXPECT_EQ(*img.data<T>(i), expected[i]) << "voxel " << i;
  }
}

TEST(ZImgV3DPbd, ReadsEightBitPacketsAcrossRowsPlanesAndChannels)
{
  QTemporaryDir tmp;
  ASSERT_TRUE(tmp.isValid());
  const auto path = tmp.filePath(QStringLiteral("channels.v3dpbd"));
  // The first delta packet uses all four codes, low bits first. The second
  // starts after a repeat and continues across the channel boundary.
  const auto packets = QByteArray::fromHex("01 c832 29 e41b02 82 6f 28 5555 87 4d 01 6364");
  ASSERT_TRUE(writeFile(path, pbd(1, {4, 2, 2, 2}, packets)));

  std::vector<std::shared_ptr<ZImgSubBlock>> blocks;
  const auto info = ZImg::readImgInfo(ZImgSource(path), &blocks);
  EXPECT_EQ(info.width, 4u);
  EXPECT_EQ(info.height, 2u);
  EXPECT_EQ(info.depth, 2u);
  EXPECT_EQ(info.numChannels, 2u);
  EXPECT_EQ(info.numTimes, 1u);
  EXPECT_TRUE(info.isType<uint8_t>());
  expectVoxels<uint8_t>(ZImg(path), {200, 50,  50,  51,  53,  52,  51, 53, 54, 54, 56, 111, 111, 111, 112, 113,
                                     114, 115, 116, 117, 118, 119, 77, 77, 77, 77, 77, 77,  77,  77,  99,  100});

  ASSERT_EQ(blocks.size(), 2u);
  expectVoxels<uint8_t>(*blocks[1]->read(), {54, 54, 56, 111, 111, 111, 112, 113, 77, 77, 77, 77, 77, 77, 99, 100});
  const ZImgSource crop(path, ZImgRegion(1, 3, 0, 2, 1, 2));
  expectVoxels<uint8_t>(ZImg::readImgPixelsOnly(crop), {54, 56, 111, 112, 77, 77, 77, 99});
  const ZImgSource channel(path, ZImgRegion(1, 4, 0, 2, 0, 2, 1, 2), 0, FileFormat::Vaa3DPbd);
  expectVoxels<uint8_t>(ZImg(channel), {115, 116, 117, 119, 77, 77, 77, 77, 77, 77, 99, 100});
}

TEST(ZImgV3DPbd, ReadsSixteenBitWordsInEitherByteOrderAndDeltasMostSignificantBitsFirst)
{
  QTemporaryDir tmp;
  ASSERT_TRUE(tmp.isValid());
  // Codes 0 through 7 encode 0, +1, +2, +3, +4, -1, -2, -3. The final
  // packet uses nine bits across two bytes. Only whole words change order.
  for (char order : {'L', 'B'}) {
    SCOPED_TRACE(order);
    const auto path = tmp.filePath(QStringLiteral("%1.v3dpbd").arg(QChar::fromLatin1(order)));
    const auto packets = order == 'L' ? QByteArray::fromHex("01 3412 e803 27 053977 e1 2c01 22 9d80")
                                      : QByteArray::fromHex("01 1234 03e8 27 053977 e1 012c 22 9d80");
    ASSERT_TRUE(writeFile(path, pbd(2, {4, 2, 2, 1}, packets, order)));
    expectVoxels<uint16_t>(ZImg(path),
                           {4660, 1000, 1000, 1001, 1003, 1006, 1010, 1009, 1007, 1004, 300, 300, 300, 304, 301, 304});
    expectVoxels<uint16_t>(ZImg(path, ZImgRegion(1, 4, 0, 2, 1, 2)), {1004, 300, 300, 304, 301, 304});
  }
}

TEST(ZImgV3DPbd, ReadsMinimumAndMaximumLengthPackets)
{
  QTemporaryDir tmp;
  ASSERT_TRUE(tmp.isValid());
  const auto path8 = tmp.filePath(QStringLiteral("edges8.v3dpbd"));
  // 33 literals, 95 increments, 128 repeats, then one of each.
  const QByteArray packets8 = QByteArray::fromHex("20") + QByteArray(33, 1) + QByteArray::fromHex("7f") +
                              QByteArray(24, 0x55) + QByteArray::fromHex("ff c8 00 2a 21 03 80 ff");
  ASSERT_TRUE(writeFile(path8, pbd(1, {259, 1, 1, 1}, packets8)));
  std::vector<uint8_t> expected8(33, 1);
  for (int i = 2; i <= 96; ++i) {
    expected8.push_back(static_cast<uint8_t>(i));
  }
  expected8.insert(expected8.end(), 128, 200);
  expected8.insert(expected8.end(), {42, 41, 255});
  expectVoxels<uint8_t>(ZImg(path8), expected8);

  const auto path16 = tmp.filePath(QStringLiteral("edges16.v3dpbd"));
  // 32 literals, 48 increments, 33 repeats and singletons above signed range.
  const QByteArray packets16 = QByteArray::fromHex("1f") + QByteArray(64, 0) + QByteArray::fromHex("4f") +
                               QByteArray::fromHex("249249").repeated(6) +
                               QByteArray::fromHex("ff 00f0 00 ffff 20 e0 df cdab");
  ASSERT_TRUE(writeFile(path16, pbd(2, {116, 1, 1, 1}, packets16)));
  std::vector<uint16_t> expected16(32, 0);
  for (uint16_t i = 1; i <= 48; ++i) {
    expected16.push_back(i);
  }
  expected16.insert(expected16.end(), 33, 0xf000);
  expected16.insert(expected16.end(), {65535, 65532, 0xabcd});
  expectVoxels<uint16_t>(ZImg(path16), expected16);
}

QByteArray deltaStack(char seed)
{
  // One literal, then alternating runs of 95 increments and 95 decrements.
  // All 49,496 voxels depend on the initial value, including those decoded
  // after seeking across multiple packet checkpoints.
  const QByteArray up = QByteArray::fromHex("7f") + QByteArray(24, 0x55);
  const QByteArray down = QByteArray::fromHex("7f") + QByteArray(24, static_cast<char>(0xff));
  const QByteArray pair = up + down;
  return pbd(1, {4, 2, 6187, 1}, QByteArray(1, 0) + seed + pair.repeated(260) + up);
}

TEST(ZImgV3DPbd, ConcurrentReadsUseIndependentPositionsAndPredictors)
{
  QTemporaryDir tmp;
  ASSERT_TRUE(tmp.isValid());
  const auto path = tmp.filePath(QStringLiteral("concurrent.v3dpbd"));
  ASSERT_TRUE(writeFile(path, deltaStack(32)));
  std::vector<std::future<ZImg>> reads;
  for (int z : {6144, 0, 2048, 4096}) {
    reads.emplace_back(std::async(std::launch::async, [path, z] {
      return ZImg::readImgPixelsOnly(path, ZImgRegion(1, 3, 0, 2, z, z + 1));
    }));
  }
  expectVoxels<uint8_t>(reads[0].get(), {89, 88, 85, 84});
  expectVoxels<uint8_t>(reads[1].get(), {33, 34, 37, 38});
  expectVoxels<uint8_t>(reads[2].get(), {77, 78, 81, 82});
  expectVoxels<uint8_t>(reads[3].get(), {121, 122, 125, 126});
}

TEST(ZImgV3DPbd, SameSizeReplacementInvalidatesCheckpoints)
{
  QTemporaryDir tmp;
  ASSERT_TRUE(tmp.isValid());
  const auto path = tmp.filePath(QStringLiteral("replace.v3dpbd"));
  ASSERT_TRUE(writeFile(path, deltaStack(32)));
  // Ensure distinguishable timestamps even on filesystems with coarse resolution.
  QFile original(path);
  ASSERT_TRUE(original.open(QIODevice::ReadWrite));
  ASSERT_TRUE(original.setFileTime(QDateTime::currentDateTimeUtc().addSecs(-60), QFileDevice::FileModificationTime));
  original.close();
  const ZImgSource tail(path, ZImgRegion(1, 3, 0, 2, 6186, 6187));
  expectVoxels<uint8_t>(ZImg::readImgPixelsOnly(tail), {121, 122, 125, 126});

  QSaveFile replacement(path);
  ASSERT_TRUE(replacement.open(QIODevice::WriteOnly));
  const auto updated = deltaStack(64);
  ASSERT_EQ(replacement.write(updated), updated.size());
  ASSERT_TRUE(replacement.commit());
  expectVoxels<uint8_t>(ZImg::readImgPixelsOnly(tail), {153, 154, 157, 158});
}

TEST(ZImgV3DPbd, RepeatedCropSkipsTheCompressedPrefix)
{
  QTemporaryDir tmp;
  ASSERT_TRUE(tmp.isValid());
  const auto path = tmp.filePath(QStringLiteral("repeated.v3dpbd"));
  const auto data = deltaStack(32);
  ASSERT_TRUE(writeFile(path, data));
  const ZImgSource tail(path, ZImgRegion(3, 4, 1, 2, 6186, 6187), 0, FileFormat::Vaa3DPbd);
  size_t bytes = 0;
  ZIoReadStatsScope scope({&bytes,
                           [](void* user, const ZIoReadStatsContext&, size_t count) {
                             *static_cast<size_t*>(user) += count;
                           }},
                          {});
  expectVoxels<uint8_t>(ZImg::readImgPixelsOnly(tail), {127});
  EXPECT_GE(bytes, size_t(data.size()));
  bytes = 0;
  expectVoxels<uint8_t>(ZImg::readImgPixelsOnly(tail), {127});
  EXPECT_GT(bytes, 0u);
  EXPECT_LT(bytes, size_t(data.size()));
}

TEST(ZImgV3DPbd, RejectsTruncatedTailEvenWhenReadingOnlyFirstVoxel)
{
  QTemporaryDir tmp;
  ASSERT_TRUE(tmp.isValid());
  const auto path = tmp.filePath(QStringLiteral("short.v3dpbd"));
  ASSERT_TRUE(writeFile(path, deltaStack(32).chopped(1)));
  const ZImgSource first(path, ZImgRegion(0, 1, 0, 1, 0, 1), 0, FileFormat::Vaa3DPbd);
  EXPECT_THROW(ZImg::readImgPixelsOnly(first), ZException);
  std::vector<std::vector<std::shared_ptr<ZImgSubBlock>>> tiles;
  EXPECT_THROW(ZImg::readImgInfos(path, &tiles, FileFormat::Vaa3DPbd), ZException);
  EXPECT_TRUE(tiles.empty());
}

TEST(ZImgV3DPbd, RejectsBadHeadersAndOverflowingSizesBeforeAllocation)
{
  QTemporaryDir tmp;
  ASSERT_TRUE(tmp.isValid());
  const auto one = QByteArray::fromHex("00 01");
  auto badMagic = pbd(1, {1, 1, 1, 1}, one);
  badMagic[0] = 'x';
  int index = 0;
  for (const auto& bytes : {badMagic,
                            pbd(1, {1, 1, 1, 1}, {}).chopped(1),
                            pbd(1, {1, 1, 1, 1}, one, '?'),
                            pbd(4, {1, 1, 1, 1}, one),
                            pbd(1, {1, 0, 1, 1}, one),
                            pbd(2, {1u << 30, 1u << 30, 8, 1}, one),
                            pbd(1, {1u << 30, 1u << 30, 16, 1}, one)}) {
    SCOPED_TRACE(bytes.toHex().toStdString());
    const auto path = tmp.filePath(QStringLiteral("bad%1.v3dpbd").arg(index++));
    ASSERT_TRUE(writeFile(path, bytes));
    EXPECT_THROW(ZImg::readImgInfos(path, nullptr, FileFormat::Vaa3DPbd), ZException);
  }
}

TEST(ZImgV3DPbd, RejectsTruncatedUnsupportedAndOversizedPackets)
{
  QTemporaryDir tmp;
  ASSERT_TRUE(tmp.isValid());
  int index = 0;
  auto reject = [&](quint16 bytesPerVoxel, quint32 width, const QByteArray& hex) {
    SCOPED_TRACE(hex.toStdString());
    const auto path = tmp.filePath(QStringLiteral("bad%1.v3dpbd").arg(index++));
    ASSERT_TRUE(writeFile(path, pbd(bytesPerVoxel, {width, 1, 1, 1}, QByteArray::fromHex(hex))));
    const ZImgSource source(path, {}, 0, FileFormat::Vaa3DPbd);
    EXPECT_THROW(ZImg::readImgPixelsOnly(source), ZException);
  };
  reject(1, 3, "81 0a"); // complete packet, one voxel short
  reject(1, 2, "01 0a"); // literal
  reject(1, 6, "00 0a 25 55"); // difference
  reject(1, 2, "81"); // repeat
  reject(1, 2, "82 0a"); // packet exceeds declared extent
  reject(1, 1, "00 0a 00 0b"); // extra packet
  reject(2, 1, "00 0a"); // partial word
  reject(2, 4, "00 0a00 22 9d"); // missing final bit
  reject(2, 2, "e0 0a"); // partial repeat
  reject(2, 2, "00 0a00 50 00"); // unsupported difference codes
  reject(2, 2, "00 0a00 de 00");
}

} // namespace
} // namespace nim
