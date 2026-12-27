#include "zimgdiskcacheentry.h"

#include "zcommandlineflags.h"
#include "zimg.h"
#include "zimgregioncache.h"
#include "zstructutils.h"

#include <gtest/gtest.h>

#include <QTemporaryDir>
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <limits>
#include <random>
#include <span>
#include <thread>

namespace nim {
namespace {

constexpr std::array<char, 8> kTestMagic = {'A', 'T', 'L', 'S', 'T', 'S', 'T', '1'};
constexpr uint32_t kTestVersion = 1;

struct ZImgDiskCacheEntryHeaderForTest
{
  std::array<char, 8> magic{};
  uint32_t version = 0;
  uint32_t codecType = 0;
  int32_t codecLevel = 0;
  uint32_t sourceMaximumCrc = 0;
  uint64_t w = 0;
  uint64_t h = 0;
  uint64_t d = 0;
  uint64_t numChannels = 0;
  uint64_t numTimes = 0;
  uint32_t bytesPerVoxel = 0;
  uint32_t voxelFormat = 0;
  uint32_t validBitCount = 0;
  uint64_t rawBytes = 0;
  uint64_t payloadBytes = 0;
};

void fillWithZeros(ZImg& img)
{
  for (size_t t = 0; t < img.numTimes(); ++t) {
    uint8_t* dst = img.timeData<uint8_t>(t);
    ASSERT_NE(dst, nullptr);
    std::fill_n(dst, img.timeByteNumber(), 0);
  }
}

void fillWithDeterministicRandomBytes(ZImg& img, uint32_t seed)
{
  std::mt19937 rng(seed);
  std::uniform_int_distribution<int> dist(0, 255);
  for (size_t t = 0; t < img.numTimes(); ++t) {
    uint8_t* dst = img.timeData<uint8_t>(t);
    ASSERT_NE(dst, nullptr);
    for (size_t i = 0; i < img.timeByteNumber(); ++i) {
      dst[i] = static_cast<uint8_t>(dist(rng));
    }
  }
}

void expectSameImgBytesAndType(const ZImg& expected, const ZImg& actual)
{
  EXPECT_EQ(actual.width(), expected.width());
  EXPECT_EQ(actual.height(), expected.height());
  EXPECT_EQ(actual.depth(), expected.depth());
  EXPECT_EQ(actual.numChannels(), expected.numChannels());
  EXPECT_EQ(actual.numTimes(), expected.numTimes());
  EXPECT_EQ(actual.bytesPerVoxel(), expected.bytesPerVoxel());
  EXPECT_EQ(actual.voxelFormat(), expected.voxelFormat());
  EXPECT_EQ(actual.validBitCount(), expected.validBitCount());
  ASSERT_EQ(actual.byteNumber(), expected.byteNumber());
  ASSERT_EQ(actual.timeByteNumber(), expected.timeByteNumber());

  for (size_t t = 0; t < expected.numTimes(); ++t) {
    const uint8_t* a = expected.timeData<uint8_t>(t);
    const uint8_t* b = actual.timeData<uint8_t>(t);
    ASSERT_NE(a, nullptr);
    ASSERT_NE(b, nullptr);
    EXPECT_EQ(std::memcmp(a, b, expected.timeByteNumber()), 0);
  }
}

} // namespace

TEST(ZImgDiskCacheEntry, EmptyRegionRequiresAnIntactMaximumWithinTheThreshold)
{
  const auto bytes = serializeEmptyImgRegion(-7.);
  ASSERT_FALSE(bytes.empty());
  EXPECT_LT(bytes.size(), zimgDiskCacheEntryHeaderBytes());
  EXPECT_EQ(parseEmptyImgRegion(bytes, -7.), -7.);
  EXPECT_FALSE(parseEmptyImgRegion(bytes, -8.));
  EXPECT_FALSE(parseZImgDiskCacheEntry(bytes, kTestMagic, kTestVersion));
  EXPECT_TRUE(serializeEmptyImgRegion(std::numeric_limits<double>::quiet_NaN()).empty());
  EXPECT_FALSE(parseEmptyImgRegion(std::span(bytes).first(bytes.size() - 1), 0.));
  for (size_t i = 0; i < bytes.size(); ++i) {
    auto corrupt = bytes;
    corrupt[i] ^= 1;
    EXPECT_FALSE(parseEmptyImgRegion(corrupt, 0.)) << i;
  }
}

TEST(ZImgDiskCacheEntry, HeaderBytesMatchesCompactStructSize)
{
  EXPECT_GT(zimgDiskCacheEntryHeaderBytes(), 0u);
  EXPECT_EQ(zimgDiskCacheEntryHeaderBytes(), compactSize(ZImgDiskCacheEntryHeaderForTest{}));
}

TEST(ZImgDiskCacheEntry, ParallelEncodingPreservesRegionWriteOrder)
{
  QTemporaryDir dir;
  ASSERT_TRUE(dir.isValid());
  absl::FlagSaver flags;
  ASSERT_TRUE(setCommandLineOption("atlas_disk_cache_dir", dir.path().toStdString()));
  ASSERT_TRUE(setCommandLineOption("atlas_disk_cache_imgregion_max_bytes", "67108864"));
  ZImgRegionCache cache;
  const auto key = [](uint8_t id) {
    ImageRegionCacheHashKeyType k{};
    std::get<0>(k)[0] = id;
    return k;
  };
  auto noisy = std::make_shared<ZImg>(ZImgInfo(128, 128, 128, 1));
  fillWithDeterministicRandomBytes(*noisy, 42);
  auto replacement = std::make_shared<ZImg>(ZImgInfo(64, 64, 64, 1));
  replacement->fill(31);
  // A slow encode must not undo a later erase or replace a newer value.
  for (uint8_t id : {1, 2, 3}) {
    ASSERT_EQ(cache.insertOrGet(key(id), {noisy, 255.}), noisy);
    cache.remove(key(id));
  }
  ASSERT_EQ(cache.insertOrGet(key(2), {replacement, 31.}), replacement);
  ASSERT_EQ(cache.insertOrGet(key(3), {nullptr, 0.}), nullptr);
  ASSERT_EQ(cache.insertOrGet(key(4), {noisy, 255.}), noisy);
  cache.trimMemoryTo(0);

  // The final key is visible to the reader only after all earlier writes commit.
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  auto last = cache.findWithSource(key(4));
  while (!last && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
    last = cache.findWithSource(key(4));
  }
  ASSERT_TRUE(last);
  ASSERT_EQ(last->source, ZImgRegionCache::FindSource::Disk);
  ASSERT_TRUE(last->value.image);
  expectSameImgBytesAndType(*noisy, *last->value.image);
  EXPECT_FALSE(cache.find(key(1)));
  const auto updated = cache.find(key(2));
  ASSERT_TRUE(updated && updated->image);
  EXPECT_EQ(updated->sourceMaximum, 31.);
  expectSameImgBytesAndType(*replacement, *updated->image);
  const auto empty = cache.find(key(3));
  ASSERT_TRUE(empty);
  EXPECT_FALSE(empty->image);
  EXPECT_EQ(empty->sourceMaximum, 0.);
}

TEST(ZImgDiskCacheEntry, RoundTripCompressedZeros_UInt16_MultiTimeMultiChannel)
{
  ZImgInfo info;
  info.width = 64;
  info.height = 64;
  info.depth = 64;
  info.numChannels = 2;
  info.numTimes = 3;
  info.voxelFormat = VoxelFormat::Unsigned;
  info.bytesPerVoxel = 2;
  info.validBitCount = 12;
  info.createDefaultDescriptions();

  ZImg img(info);
  fillWithZeros(img);

  const auto bytes = serializeZImgDiskCacheEntry(img, kTestMagic, kTestVersion);
  ASSERT_FALSE(bytes.empty());

  const size_t headerBytes = zimgDiskCacheEntryHeaderBytes();
  ASSERT_GE(bytes.size(), headerBytes);

  ZImgDiskCacheEntryHeaderForTest hdr{};
  readStructFromCompactMemory(hdr, bytes.data(), headerBytes);
  EXPECT_EQ(hdr.magic, kTestMagic);
  EXPECT_EQ(hdr.version, kTestVersion);
  EXPECT_NE(hdr.codecType, 0u);
  EXPECT_LT(bytes.size(), headerBytes + img.byteNumber());

  auto parsed =
    parseZImgDiskCacheEntry(std::span<const std::uint8_t>(bytes.data(), bytes.size()), kTestMagic, kTestVersion);
  ASSERT_TRUE(parsed);
  expectSameImgBytesAndType(img, *parsed);
}

TEST(ZImgDiskCacheEntry, RoundTripUncompressedRandom_UInt8)
{
  ZImgInfo info;
  info.width = 16;
  info.height = 16;
  info.depth = 16;
  info.numChannels = 1;
  info.numTimes = 1;
  info.voxelFormat = VoxelFormat::Unsigned;
  info.bytesPerVoxel = 1;
  info.validBitCount = 8;
  info.createDefaultDescriptions();

  ZImg img(info);
  fillWithDeterministicRandomBytes(img, /*seed=*/123);

  const auto bytes = serializeZImgDiskCacheEntry(img, kTestMagic, kTestVersion);
  ASSERT_FALSE(bytes.empty());

  const size_t headerBytes = zimgDiskCacheEntryHeaderBytes();
  ASSERT_GE(bytes.size(), headerBytes);

  ZImgDiskCacheEntryHeaderForTest hdr{};
  readStructFromCompactMemory(hdr, bytes.data(), headerBytes);
  EXPECT_EQ(hdr.magic, kTestMagic);
  EXPECT_EQ(hdr.version, kTestVersion);
  EXPECT_EQ(hdr.codecType, 0u);
  EXPECT_EQ(bytes.size(), headerBytes + img.byteNumber());

  auto parsed =
    parseZImgDiskCacheEntry(std::span<const std::uint8_t>(bytes.data(), bytes.size()), kTestMagic, kTestVersion);
  ASSERT_TRUE(parsed);
  expectSameImgBytesAndType(img, *parsed);
}

TEST(ZImgDiskCacheEntry, RoundTripPreservesVoxelFormats_SignedAndFloat)
{
  {
    ZImgInfo info;
    info.width = 32;
    info.height = 16;
    info.depth = 8;
    info.numChannels = 1;
    info.numTimes = 2;
    info.voxelFormat = VoxelFormat::Signed;
    info.bytesPerVoxel = 2;
    info.validBitCount = 0;
    info.createDefaultDescriptions();

    ZImg img(info);
    fillWithDeterministicRandomBytes(img, /*seed=*/7);

    const auto bytes = serializeZImgDiskCacheEntry(img, kTestMagic, kTestVersion);
    ASSERT_FALSE(bytes.empty());

    auto parsed =
      parseZImgDiskCacheEntry(std::span<const std::uint8_t>(bytes.data(), bytes.size()), kTestMagic, kTestVersion);
    ASSERT_TRUE(parsed);
    expectSameImgBytesAndType(img, *parsed);
  }

  {
    ZImgInfo info;
    info.width = 15;
    info.height = 13;
    info.depth = 9;
    info.numChannels = 1;
    info.numTimes = 1;
    info.voxelFormat = VoxelFormat::Float;
    info.bytesPerVoxel = 4;
    info.validBitCount = 0;
    info.createDefaultDescriptions();

    ZImg img(info);
    fillWithDeterministicRandomBytes(img, /*seed=*/42);

    const auto bytes = serializeZImgDiskCacheEntry(img, kTestMagic, kTestVersion);
    ASSERT_FALSE(bytes.empty());

    auto parsed =
      parseZImgDiskCacheEntry(std::span<const std::uint8_t>(bytes.data(), bytes.size()), kTestMagic, kTestVersion);
    ASSERT_TRUE(parsed);
    expectSameImgBytesAndType(img, *parsed);
  }
}

TEST(ZImgDiskCacheEntry, OptionalSourceMaximumSurvivesRawAndCompressedStorage)
{
  ZImg img(ZImgInfo(16, 16, 16));
  for (bool compressed : {false, true}) {
    if (compressed) {
      fillWithZeros(img);
    } else {
      fillWithDeterministicRandomBytes(img, 123);
    }
    const auto legacy = serializeZImgDiskCacheEntry(img, kTestMagic, kTestVersion);
    const double peak = compressed ? -7. : 65535.;
    auto bytes = serializeZImgDiskCacheEntry(img, kTestMagic, kTestVersion, peak);
    ASSERT_FALSE(legacy.empty());
    ASSERT_EQ(bytes.size(), legacy.size() + sizeof(double));
    EXPECT_EQ(legacy.size() < zimgDiskCacheEntryHeaderBytes() + img.byteNumber(), compressed);

    std::optional<double> maximum;
    auto check = [&](const auto& entry, std::optional<double> expected) {
      maximum = 123.;
      auto parsed = parseZImgDiskCacheEntry(entry, kTestMagic, kTestVersion, &maximum);
      ASSERT_TRUE(parsed);
      expectSameImgBytesAndType(img, *parsed);
      EXPECT_EQ(maximum, expected);
    };
    check(bytes, peak);
    check(legacy, std::nullopt);
    bytes.back() ^= 1;
    check(bytes, std::nullopt);
    bytes.pop_back();
    check(bytes, std::nullopt);
  }
}

TEST(ZImgDiskCacheEntry, ParseRejectsWrongMagicVersionAndTruncation)
{
  ZImgInfo info;
  info.width = 32;
  info.height = 32;
  info.depth = 32;
  info.numChannels = 1;
  info.numTimes = 1;
  info.voxelFormat = VoxelFormat::Unsigned;
  info.bytesPerVoxel = 1;
  info.validBitCount = 8;
  info.createDefaultDescriptions();

  ZImg img(info);
  fillWithZeros(img);

  const auto bytes = serializeZImgDiskCacheEntry(img, kTestMagic, kTestVersion);
  ASSERT_FALSE(bytes.empty());

  const std::array<char, 8> wrongMagic = {'B', 'A', 'D', 'M', 'A', 'G', 'I', 'C'};
  EXPECT_FALSE(
    parseZImgDiskCacheEntry(std::span<const std::uint8_t>(bytes.data(), bytes.size()), wrongMagic, kTestVersion));
  EXPECT_FALSE(parseZImgDiskCacheEntry(std::span<const std::uint8_t>(bytes.data(), bytes.size()),
                                       kTestMagic,
                                       kTestVersion + 1));

  const size_t headerBytes = zimgDiskCacheEntryHeaderBytes();
  ASSERT_GT(headerBytes, 0u);

  // Truncated header.
  EXPECT_FALSE(
    parseZImgDiskCacheEntry(std::span<const std::uint8_t>(bytes.data(), headerBytes - 1), kTestMagic, kTestVersion));

  // Truncated payload.
  ASSERT_GT(bytes.size(), 1u);
  EXPECT_FALSE(
    parseZImgDiskCacheEntry(std::span<const std::uint8_t>(bytes.data(), bytes.size() - 1), kTestMagic, kTestVersion));

  // Corrupt magic in-place.
  auto corrupt = bytes;
  corrupt[0] ^= 0xFF;
  EXPECT_FALSE(
    parseZImgDiskCacheEntry(std::span<const std::uint8_t>(corrupt.data(), corrupt.size()), kTestMagic, kTestVersion));

  // The declared payload can exceed the entire blob even with a complete header.
  ZImgDiskCacheEntryHeaderForTest hdr{};
  readStructFromCompactMemory(hdr, bytes.data(), headerBytes);
  hdr.payloadBytes = std::numeric_limits<uint64_t>::max();
  ASSERT_EQ(compactStructToMemory(corrupt.data(), headerBytes, hdr), headerBytes);
  std::optional<double> maximum = 1.;
  EXPECT_FALSE(parseZImgDiskCacheEntry(corrupt, kTestMagic, kTestVersion, &maximum));
  EXPECT_FALSE(maximum);
}

} // namespace nim
