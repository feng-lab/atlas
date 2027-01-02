#include "zimgregioniterator.h"
#include "ztest.h"
#include "ztraceinspection.h"
#include "ztraceprobe.h"
#include "zvoxelvolumedense.h"
#include <QTemporaryFile>
#include <tbb/task_group.h>
#include <limits>

namespace {

inline uint8_t add5(uint8_t current)
{
  return current + 5;
}

inline uint8_t addOther(uint8_t current, uint8_t other)
{
  return current + other;
}

}  // namespace

TEST(ZTraceProbe, SeparatesCrossingsAndCentersPlateausInAnisotropicVolume)
{
  using namespace nim;

  ZImgInfo info(3, 1, 8, 1, 1, 2, VoxelFormat::Unsigned);
  info.voxelSizeZ = 4;
  ZImg img(info);
  img.fill(0);
  img.setValue(700, 1, 0, 2);
  img.setValue(700, 1, 0, 3);
  img.setValue(300, 1, 0, 4); // A valley above threshold still separates the two peaks.
  img.setValue(900, 1, 0, 5);
  const ZDenseVoxelVolume volume(img);
  const glm::dvec3 start(1.25, 0, -1);
  const glm::dvec3 end(1.25, 0, 9);
  const auto peaks = traceProbePeaks(volume, start, end, 200);
  ASSERT_EQ(peaks.size(), 2u);
  EXPECT_EQ(peaks[0].voxel, glm::ivec3(1, 0, 3));
  EXPECT_DOUBLE_EQ(peaks[0].position.x, 1.25);
  EXPECT_DOUBLE_EQ(peaks[0].position.z, 2.5);
  EXPECT_DOUBLE_EQ(peaks[0].fraction, 0.35);
  EXPECT_DOUBLE_EQ(peaks[0].distance, 14);
  EXPECT_EQ(peaks[0].intensity, 700);
  EXPECT_EQ(peaks[1].voxel, glm::ivec3(1, 0, 5));
  EXPECT_EQ(peaks[1].intensity, 900);

  const auto reversed = traceProbePeaks(volume, end, start, 200);
  ASSERT_EQ(reversed.size(), 2u);
  EXPECT_EQ(reversed[0].voxel, peaks[1].voxel);
  EXPECT_DOUBLE_EQ(reversed[0].distance, 16);
  EXPECT_EQ(reversed[1].voxel, peaks[0].voxel);
  EXPECT_DOUBLE_EQ(reversed[1].position.z, 2.5);
  EXPECT_TRUE(traceProbePeaks(volume, start, end, 900).empty());
}

TEST(ZTraceProbe, SamplesThinObliqueCrossingsButSkipsCornerContacts)
{
  using namespace nim;

  ZImg img(ZImgInfo(5, 5, 1));
  img.fill(0);
  img.setValue(200, 1, 0, 0);
  const ZDenseVoxelVolume volume(img);
  const auto peaks = traceProbePeaks(volume, {0, 0, 0}, {4, 3, 0}, 0);
  ASSERT_EQ(peaks.size(), 1u);
  EXPECT_EQ(peaks[0].voxel, glm::ivec3(1, 0, 0));
  EXPECT_GT(peaks[0].position.x, 0.5);
  EXPECT_LT(peaks[0].position.y, 0.5);
  EXPECT_TRUE(traceProbePeaks(volume, {0, 0, 0}, {4, 4, 0}, 0).empty());
  EXPECT_TRUE(traceProbePeaks(volume, {0, 0, 1}, {4, 3, 1}, 0).empty());
}

TEST(ImgSource, RoundTripsConcatenationDimension)
{
  using namespace nim;

  QTemporaryFile first;
  QTemporaryFile second;
  ASSERT_TRUE(first.open());
  ASSERT_TRUE(second.open());
  const ZImgSource source(QStringList{first.fileName(), second.fileName()}, Dimension::C);
  const auto encoded = json::value_from(source);
  EXPECT_EQ(encoded.at("catDim").as_string(), "C");
  EXPECT_EQ(json::value_to<ZImgSource>(encoded).catDim, Dimension::C);
}

TEST(ImgSource, ReadsLegacyConcatenationDimensionsAndPrefersCurrentKey)
{
  using namespace nim;

  json::value encoded = json::object{
    {"filenames", json::array{}}
  };
  EXPECT_EQ(json::value_to<ZImgSource>(encoded).catDim, Dimension::Z);
  auto& fields = encoded.as_object();
  for (const auto* key : {"CatDim", "catDimension", "CatDimension"}) {
    SCOPED_TRACE(key);
    fields[key] = "T";
    EXPECT_EQ(json::value_to<ZImgSource>(encoded).catDim, Dimension::T);
    fields["catDim"] = "C";
    EXPECT_EQ(json::value_to<ZImgSource>(encoded).catDim, Dimension::C);
    fields.erase("catDim");
    fields.erase(key);
  }
}

TEST(Img, UnaryOperator)
{
  using namespace nim;

  ZImgInfo info(10, 10, 1);
  ZImg img(info);
  img.fill(10);

  ZImgRegion rgn1(1,4,1,4);
  for (ZImgRegionIterator<uint8_t> it = ZImgRegionIterator<uint8_t>(img, rgn1);
       !it.isAtEnd(); ++it) {
    *it = 22;
  }
  ZImgRegion rgn2(5,8,5,8);
  for (ZImgRegionIterator<uint8_t> it = ZImgRegionIterator<uint8_t>(img, rgn2);
       !it.isAtEnd(); ++it) {
    *it = 33;
  }
  img.setValue(44, ZVoxelCoordinate(1, 6));
  img.setValue(45, ZVoxelCoordinate(2, 7));
  img.setValue(44, ZVoxelCoordinate(3, 8));

  ZImg img1 = img;
  img1.unaryOperation([](auto voxel) { return voxel + 5; });

  ZImgRegionIterator<uint8_t> it = ZImgRegionIterator<uint8_t>(img);
  ZImgRegionIterator<uint8_t> it1 = ZImgRegionIterator<uint8_t>(img1);
  for (; !it.isAtEnd(); ++it, ++it1) {
    ASSERT_EQ(*it+5, *it1);
  }
}

TEST(Img, convert)
{
  using namespace nim;

  ZImgInfo info(10, 10, 1);
  ZImg img(info);
  img.fill(10);

  ZImgRegion rgn1(1,4,1,4);
  for (ZImgRegionIterator<uint8_t> it = ZImgRegionIterator<uint8_t>(img, rgn1);
       !it.isAtEnd(); ++it) {
    *it = 22;
  }
  ZImgRegion rgn2(5,8,5,8);
  for (ZImgRegionIterator<uint8_t> it = ZImgRegionIterator<uint8_t>(img, rgn2);
       !it.isAtEnd(); ++it) {
    *it = 33;
  }
  img.setValue(44, ZVoxelCoordinate(1, 6));
  img.setValue(45, ZVoxelCoordinate(2, 7));
  img.setValue(44, ZVoxelCoordinate(3, 8));

  ZImg img1 = img.convertNormalizedTo();
  ZImg img2 = img.convertTo(10, 45);

  ZImgRegionIterator<uint8_t> it = ZImgRegionIterator<uint8_t>(img1);
  ZImgRegionIterator<uint8_t> it1 = ZImgRegionIterator<uint8_t>(img2);
  for (; !it.isAtEnd(); ++it, ++it1) {
    ASSERT_EQ(*it, *it1);
  }
}

TEST(Img, ParallelDisplayConversionMatchesSerialLookup)
{
  using namespace nim;
  const auto check = []<typename T>(double lower, double upper, size_t validBits = 0) {
    // Cover every source code, odd tails and separate time allocations.
    ZImgInfo info(257, 257, 3, 2, 2);
    info.setVoxelFormat<T>(validBits);
    ZImg source(info);
    const int minimum = std::numeric_limits<T>::min();
    const size_t codes = validBits ? size_t{1} << validBits : std::numeric_limits<T>::max() - minimum + 1;
    for (size_t t = 0; t < source.numTimes(); ++t) {
      auto* data = source.timeData<T>(t);
      for (size_t i = 0; i < source.timeVoxelNumber(); ++i) {
        data[i] = static_cast<T>(minimum + static_cast<int>((i + t) % codes));
      }
    }
    const ZImg original(source);
    const auto serial = source.convertTo<uint8_t>(lower, upper);
    const auto parallel = source.convertTo<uint8_t>(lower, upper, true);
    EXPECT_EQ(parallel, serial);
    EXPECT_EQ(parallel.validBitCount(), 0u);
    EXPECT_EQ(source, original);
    // In-place normalization also uses this lookup loop, with aliased input and output.
    source.normalize(lower, upper);
    EXPECT_EQ(source, original.convertTo<T>(lower, upper));
  };
  check.operator()<uint8_t>(0., 255.);
  check.operator()<uint8_t>(11.75, 207.25);
  check.operator()<int8_t>(-90.5, 91.25);
  check.operator()<uint16_t>(15.5, 4000.75, 12);
  check.operator()<uint16_t>(256., 50000.);
  check.operator()<int16_t>(-30001., 30003.);
  // Distinct fractional endpoints within one integer step are still a window.
  check.operator()<uint16_t>(18.25, 18.75);
}

TEST(Img, FractionalDisplayWindowsPreserveClippingAndContrast)
{
  using namespace nim;
  const auto check = []<typename T>(double lower, double upper, T left, T middle, T right, uint8_t expectedMiddle) {
    ZImgInfo info(3, 1);
    info.setVoxelFormat<T>();
    ZImg image(info);
    auto* data = image.timeData<T>(0);
    data[0] = left;
    data[1] = middle;
    data[2] = right;
    const auto result = image.convertTo<uint8_t>(lower, upper);
    const auto* pixels = result.timeData<uint8_t>(0);
    EXPECT_EQ(pixels[0], 0);
    EXPECT_EQ(pixels[1], expectedMiddle);
    EXPECT_EQ(pixels[2], 255);
    if constexpr (std::is_same_v<T, uint8_t>) {
      image.normalize(lower, upper);
      EXPECT_EQ(image, result);
    }
  };
  check.operator()<uint8_t>(12.2, 12.9, 0, 12, 13, 0);
  check.operator()<uint8_t>(0.5, 255., 0, 1, 255, 0);
  check.operator()<int8_t>(-0.5, 0.5, -1, 0, 1, 127);
  check.operator()<int16_t>(-13.875, -11.75, -14, -13, -11, 105);
  // The default 2% offset for full-span 12-bit and 16-bit images.
  check.operator()<uint16_t>(81.9, 4095., 0, 97, 4095, 0);
  check.operator()<uint16_t>(1310.7, 65535., 0, 1562, 65535, 0);
  check.operator()<uint32_t>(11.75, 13.875, 11, 13, 14, 150);
  check.operator()<int32_t>(-0.5, 0.5, -1, 0, 1, 127);
  check.operator()<uint64_t>(12.2, 12.9, 0, 12, 13, 0);
  check.operator()<int64_t>(-0.5, 0.5, -1, 0, 1, 127);
  // An explicitly empty range still requests the full source domain.
  check.operator()<uint8_t>(12.2, 12.2, 0, 12, 255, 12);
}

TEST(Img, WholeDisplayWindowsPreserveWideIntegerOffsets)
{
  using namespace nim;
  const auto check = []<typename T>(T first) {
    ZImgInfo info(33, 1);
    info.setVoxelFormat<T>();
    ZImg source(info);
    for (int i = 0; i <= 32; ++i) {
      source.timeData<T>(0)[i] = first + i;
    }
    // The endpoints are representable doubles but individual codes between them are not.
    const auto result = source.convertTo<uint8_t>(static_cast<double>(first), static_cast<double>(first + 32));
    for (int i = 0; i <= 32; ++i) {
      EXPECT_EQ(result.timeData<uint8_t>(0)[i], i * 255 / 32);
    }
  };
  check(uint64_t{1} << 56);
  check(-(int64_t{1} << 56));

  // The highest representable source code is rounded up in the display limits.
  ZImgInfo topInfo(3, 1);
  topInfo.setVoxelFormat<uint64_t>();
  ZImg top(topInfo);
  const auto maximum = std::numeric_limits<uint64_t>::max();
  auto* high = top.timeData<uint64_t>(0);
  high[0] = maximum - 2047;
  high[1] = maximum - 1023;
  high[2] = maximum;
  const auto window = top.convertTo<uint8_t>(static_cast<double>(high[0]), static_cast<double>(maximum));
  EXPECT_EQ(window.timeData<uint8_t>(0)[0], 0);
  EXPECT_EQ(window.timeData<uint8_t>(0)[1], 127);
  EXPECT_EQ(window.timeData<uint8_t>(0)[2], 255);

  ZImgInfo info(3, 1);
  info.setVoxelFormat<int64_t>();
  ZImg source(info);
  auto* data = source.timeData<int64_t>(0);
  data[0] = std::numeric_limits<int64_t>::min();
  data[1] = 0;
  data[2] = std::numeric_limits<int64_t>::max();
  const auto result = source.convertTo<uint8_t>(data[0], data[2]);
  EXPECT_EQ(result.timeData<uint8_t>(0)[0], 0);
  EXPECT_EQ(result.timeData<uint8_t>(0)[1], 127);
  EXPECT_EQ(result.timeData<uint8_t>(0)[2], 255);
}

TEST(Img, DisplayWindowUsesFractionalLowerBoundForHighBitDepthData)
{
  using namespace nim;
  for (size_t bits : {12u, 16u}) {
    SCOPED_TRACE(bits);
    ZImgInfo info(65536, 2);
    info.setVoxelFormat<uint16_t>(bits);
    ZImg source(info);
    const size_t maximum = (size_t{1} << bits) - 1;
    ZImg expected(ZImgInfo(info.width, info.height));
    for (size_t i = 0; i < source.timeVoxelNumber(); ++i) {
      const auto code = i % (maximum + 1);
      source.timeData<uint16_t>(0)[i] = static_cast<uint16_t>(code);
      // Exact integer reference for clipping at 1/32 of the source span.
      if (32 * code > maximum) {
        expected.timeData<uint8_t>(0)[i] = static_cast<uint8_t>((32 * code - maximum) * 255 / (31 * maximum));
      }
    }
    EXPECT_EQ(source.convertTo<uint8_t>(maximum / 32., static_cast<double>(maximum), true), expected);
  }
}

TEST(Img, CancelledParentCannotLeavePartiallyConvertedPixels)
{
  using namespace nim;
  ZImg source(ZImgInfo(513, 513, 1));
  source.fill(100);
  const auto expected = source.convertTo<uint8_t>(50, 150);
  ZImg result;
  tbb::task_group group;
  group.run_and_wait([&] {
    group.cancel();
    result = source.convertTo<uint8_t>(50, 150, true);
  });
  EXPECT_EQ(result, expected);
}

TEST(Img, ParallelDisplayConversionMatchesSerialArithmetic)
{
  using namespace nim;
  const auto check = []<typename T>(T base, double lower, double upper) {
    ZImgInfo info(257, 257, 3, 2, 2);
    info.setVoxelFormat<T>();
    ZImg source(info);
    for (size_t t = 0; t < source.numTimes(); ++t) {
      auto* data = source.timeData<T>(t);
      for (size_t i = 0; i < source.timeVoxelNumber(); ++i) {
        data[i] = base + static_cast<T>((i + t) % 8192);
      }
    }
    EXPECT_EQ(source.convertTo<uint8_t>(lower, upper, true), source.convertTo<uint8_t>(lower, upper));
  };
  check(uint32_t{0}, 211.25, 3091.5);
  check(int32_t{-4096}, -2011.5, 3091.25);
  check(-4096.f, -2011.5, 3091.25);
  check(-4096., -2011.5, 3091.25);
  // Adjacent integer values here are closer than one double-precision step.
  constexpr auto high = std::numeric_limits<uint64_t>::max();
  constexpr auto low = std::numeric_limits<int64_t>::lowest();
  check(high - 8191, static_cast<double>(high - 4095), static_cast<double>(high));
  check(low, static_cast<double>(low), static_cast<double>(low + 4096));
}

TEST(Img, DisplayConversionFillsClippedAndInteriorVoxelsWithoutLookup)
{
  using namespace nim;
  ZImg source(ZImgInfo(5, 1, 1, 1, 1, sizeof(float), VoxelFormat::Float));
  for (int i = 0; i < 5; ++i) {
    source.timeData<float>(0)[i] = static_cast<float>(i - 2);
  }
  const auto result = source.convertTo<uint8_t>(-1., 1., true);
  const uint8_t expected[] = {0, 0, 127, 255, 255};
  for (size_t i = 0; i < result.timeVoxelNumber(); ++i) {
    EXPECT_EQ(result.timeData<uint8_t>(0)[i], expected[i]);
  }
}

TEST(Img, threshold)
{
  using namespace nim;

  ZImgInfo info(10, 10, 1);
  ZImg img(info);
  img.fill(10);

  ZImgRegion rgn1(1,4,1,4);
  for (auto it = ZImgRegionIterator<uint8_t>(img, rgn1); !it.isAtEnd(); ++it) {
    *it = 22;
  }
  ZImgRegion rgn2(5,8,5,8);
  for (auto it = ZImgRegionIterator<uint8_t>(img, rgn2); !it.isAtEnd(); ++it) {
    *it = 33;
  }
  img.setValue(44, ZVoxelCoordinate(1, 6));
  img.setValue(45, ZVoxelCoordinate(2, 7));
  img.setValue(44, ZVoxelCoordinate(3, 8));

  ZImg imgCopy = img;

  img.thresholdAbove(33, ZImg::ThresholdMode::IncludeThreshold, 33);
  for (auto it = ZImgRegionIterator<uint8_t>(img); !it.isAtEnd(); ++it) {
    ASSERT_LE(*it, 33_u8);
  }

  imgCopy.thresholdBelow(33, ZImg::ThresholdMode::IncludeThreshold, 33);
  for (auto it = ZImgRegionIterator<uint8_t>(imgCopy); !it.isAtEnd(); ++it) {
    ASSERT_GE(*it, 33_u8);
  }
}

TEST(Img, TypedUnaryOperator)
{
  using namespace nim;

  ZImgInfo info(10, 10, 1);
  ZImg img(info);
  img.fill(10);

  ZImgRegion rgn1(1,4,1,4);
  for (ZImgRegionIterator<uint8_t> it = ZImgRegionIterator<uint8_t>(img, rgn1);
       !it.isAtEnd(); ++it) {
    *it = 22;
  }
  ZImgRegion rgn2(5,8,5,8);
  for (ZImgRegionIterator<uint8_t> it = ZImgRegionIterator<uint8_t>(img, rgn2);
       !it.isAtEnd(); ++it) {
    *it = 33;
  }
  img.setValue(44, ZVoxelCoordinate(1, 6));
  img.setValue(45, ZVoxelCoordinate(2, 7));
  img.setValue(44, ZVoxelCoordinate(3, 8));

  ZImg img1 = img;
  img1.typedUnaryOperation<uint8_t>(add5);

  ZImgRegionIterator<uint8_t> it = ZImgRegionIterator<uint8_t>(img);
  ZImgRegionIterator<uint8_t> it1 = ZImgRegionIterator<uint8_t>(img1);
  for (; !it.isAtEnd(); ++it, ++it1) {
    ASSERT_EQ(*it+5, *it1);
  }
}

TEST(Img, BinaryOperator)
{
  using namespace nim;

  ZImgInfo info(10, 10, 1);
  ZImg img(info);
  img.fill(10);

  ZImgRegion rgn1(1,4,1,4);
  for (ZImgRegionIterator<uint8_t> it = ZImgRegionIterator<uint8_t>(img, rgn1);
       !it.isAtEnd(); ++it) {
    *it = 22;
  }
  ZImgRegion rgn2(5,8,5,8);
  for (ZImgRegionIterator<uint8_t> it = ZImgRegionIterator<uint8_t>(img, rgn2);
       !it.isAtEnd(); ++it) {
    *it = 33;
  }
  img.setValue(44, ZVoxelCoordinate(1, 6));
  img.setValue(45, ZVoxelCoordinate(2, 7));
  img.setValue(44, ZVoxelCoordinate(3, 8));

  ZImg img1 = img;
  img1.binaryOperation(img, [](auto current, auto other) { return current + other; });

  ZImgRegionIterator<uint8_t> it = ZImgRegionIterator<uint8_t>(img);
  ZImgRegionIterator<uint8_t> it1 = ZImgRegionIterator<uint8_t>(img1);
  for (; !it.isAtEnd(); ++it, ++it1) {
    ASSERT_EQ((*it) * 2, *it1);
  }
}

TEST(Img, TypedBinaryOperator)
{
  using namespace nim;

  ZImgInfo info(10, 10, 1);
  ZImg img(info);
  img.fill(10);

  ZImgRegion rgn1(1,4,1,4);
  for (ZImgRegionIterator<uint8_t> it = ZImgRegionIterator<uint8_t>(img, rgn1);
       !it.isAtEnd(); ++it) {
    *it = 22;
  }
  ZImgRegion rgn2(5,8,5,8);
  for (ZImgRegionIterator<uint8_t> it = ZImgRegionIterator<uint8_t>(img, rgn2);
       !it.isAtEnd(); ++it) {
    *it = 33;
  }
  img.setValue(44, ZVoxelCoordinate(1, 6));
  img.setValue(45, ZVoxelCoordinate(2, 7));
  img.setValue(44, ZVoxelCoordinate(3, 8));

  ZImg img1 = img;
  img1.typedBinaryOperation<uint8_t, uint8_t>(img, addOther);

  ZImgRegionIterator<uint8_t> it = ZImgRegionIterator<uint8_t>(img);
  ZImgRegionIterator<uint8_t> it1 = ZImgRegionIterator<uint8_t>(img1);
  for (; !it.isAtEnd(); ++it, ++it1) {
    ASSERT_EQ((*it) * 2, *it1);
  }
}

TEST(Img, fill)
{
  using namespace nim;

  ZImgInfo info(30, 30, 2, 2, 1);
  ZImg img(info);
  img.fill(3);
  ZImgRegionConstIterator<uint8_t> lit = ZImgRegionIterator<uint8_t>(img);
  for (;!lit.isAtEnd(); ++lit) {
    ASSERT_EQ(3, *lit);
  }
  ASSERT_EQ(img.sVoxelNumber(), lit - ZImgRegionIterator<uint8_t>(img));

  info.bytesPerVoxel = 4;
  img = ZImg(info);
  img.fill(68984535);
  for (ZImgRegionConstIterator<uint32_t> it = ZImgRegionIterator<uint32_t>(img);
       !it.isAtEnd(); ++it) {
    ASSERT_EQ(68984535_u32, *it);
  }

  info.voxelFormat = VoxelFormat::Signed;
  img = ZImg(info);
  img.fill(-368984535);
  for (ZImgRegionConstIterator<int32_t> it = ZImgRegionIterator<int32_t>(img);
       !it.isAtEnd(); ++it) {
    ASSERT_EQ(-368984535, *it);
  }

  info.bytesPerVoxel = 1;
  img = ZImg(info);
  img.fill(-100);
  for (ZImgRegionConstIterator<int8_t> it = ZImgRegionIterator<int8_t>(img);
       !it.isAtEnd(); ++it) {
    ASSERT_EQ(-100, *it);
  }

  info.voxelFormat = VoxelFormat::Float;
  info.bytesPerVoxel = 4;
  img = ZImg(info);
  img.fill(-1.02);
  for (ZImgRegionConstIterator<float> it = ZImgRegionIterator<float>(img);
       !it.isAtEnd(); ++it) {
    ASSERT_NEAR(-1.02, *it, std::numeric_limits<float>::epsilon());
  }

  info.bytesPerVoxel = 8;
  img = ZImg(info);
  img.fill(349.84);
  for (ZImgRegionConstIterator<double> it = ZImgRegionIterator<double>(img);
       !it.isAtEnd(); ++it) {
    ASSERT_NEAR(349.84, *it, std::numeric_limits<double>::epsilon());
  }
}

TEST(Img, OperatorAdd)
{
  using namespace nim;

  ZImgInfo info(10, 10, 1);
  ZImg img(info);
  img.fill(10);

  ZImgRegion rgn1(1,4,1,4);
  for (ZImgRegionIterator<uint8_t> it = ZImgRegionIterator<uint8_t>(img, rgn1);
       !it.isAtEnd(); ++it) {
    *it = 22;
  }
  ZImgRegion rgn2(5,8,5,8);
  for (ZImgRegionIterator<uint8_t> it = ZImgRegionIterator<uint8_t>(img, rgn2);
       !it.isAtEnd(); ++it) {
    *it = 33;
  }
  img.setValue(44, ZVoxelCoordinate(1, 6));
  img.setValue(45, ZVoxelCoordinate(2, 7));
  img.setValue(44, ZVoxelCoordinate(3, 8));

  ZImg imgOld = img;

  ZImg img1 = img + 5;

  ZImgRegionIterator<uint8_t> it = ZImgRegionIterator<uint8_t>(img);
  ZImgRegionIterator<uint8_t> it1 = ZImgRegionIterator<uint8_t>(img1);
  for (; !it.isAtEnd(); ++it, ++it1) {
    ASSERT_EQ(*it+5, *it1);
  }

  img += 5;
  ASSERT_TRUE(img1 == img);

  img1 = img + 220;  // will saturate

  ZImgRegionIterator<uint8_t> it3 = ZImgRegionIterator<uint8_t>(img);
  ZImgRegionIterator<uint8_t> it4 = ZImgRegionIterator<uint8_t>(img1);
  for (; !it3.isAtEnd(); ++it3, ++it4) {
    ASSERT_EQ(static_cast<uint8_t>(std::min(255,int(*it3)+220)), *it4);
  }

  LOG(INFO) << "test SIMD version";

  // test SSE2 version
  img = imgOld;
  img1 = img + 5_u8;

  ZImgRegionIterator<uint8_t> it5 = ZImgRegionIterator<uint8_t>(img);
  ZImgRegionIterator<uint8_t> it6 = ZImgRegionIterator<uint8_t>(img1);
  for (; !it5.isAtEnd(); ++it5, ++it6) {
    ASSERT_EQ(*it5+5, *it6);
  }

  img += 5_u8;
  ASSERT_TRUE(img1 == img);

  img1 = img + 220_u8;  // will saturate

  ZImgRegionIterator<uint8_t> it7 = ZImgRegionIterator<uint8_t>(img);
  ZImgRegionIterator<uint8_t> it8 = ZImgRegionIterator<uint8_t>(img1);
  for (; !it7.isAtEnd(); ++it7, ++it8) {
    ASSERT_EQ(static_cast<uint8_t>(std::min(255,int(*it7)+220)), *it8);
  }
}

TEST(Img, OperatorSub)
{
  using namespace nim;

  ZImgInfo info(10, 10, 1);
  ZImg img(info);
  img.fill(10);

  ZImgRegion rgn1(1,4,1,4);
  for (ZImgRegionIterator<uint8_t> it = ZImgRegionIterator<uint8_t>(img, rgn1);
       !it.isAtEnd(); ++it) {
    *it = 22;
  }
  ZImgRegion rgn2(5,8,5,8);
  for (ZImgRegionIterator<uint8_t> it = ZImgRegionIterator<uint8_t>(img, rgn2);
       !it.isAtEnd(); ++it) {
    *it = 33;
  }
  img.setValue(44, ZVoxelCoordinate(1, 6));
  img.setValue(45, ZVoxelCoordinate(2, 7));
  img.setValue(44, ZVoxelCoordinate(3, 8));

  ZImg imgOld = img;

  ZImg img1 = img - 5;

  ZImgRegionIterator<uint8_t> it = ZImgRegionIterator<uint8_t>(img);
  ZImgRegionIterator<uint8_t> it1 = ZImgRegionIterator<uint8_t>(img1);
  for (; !it.isAtEnd(); ++it, ++it1) {
    ASSERT_EQ(*it-5, *it1);
  }

  img -= 5;
  ASSERT_TRUE(img1 == img);

  img1 = img - 10;  // will saturate

  ZImgRegionIterator<uint8_t> it3 = ZImgRegionIterator<uint8_t>(img);
  ZImgRegionIterator<uint8_t> it4 = ZImgRegionIterator<uint8_t>(img1);
  for (; !it3.isAtEnd(); ++it3, ++it4) {
    ASSERT_EQ(static_cast<uint8_t>(std::max(0,int(*it3)-10)), *it4);
  }

  // test SSE2 version
  img = imgOld;
  img1 = img - 5_u8;

  ZImgRegionIterator<uint8_t> it5 = ZImgRegionIterator<uint8_t>(img);
  ZImgRegionIterator<uint8_t> it6 = ZImgRegionIterator<uint8_t>(img1);
  for (; !it5.isAtEnd(); ++it5, ++it6) {
    ASSERT_EQ(*it5-5, *it6);
  }

  img -= 5_u8;
  ASSERT_TRUE(img1 == img);

  img1 = img - 10_u8;  // will saturate

  ZImgRegionIterator<uint8_t> it7 = ZImgRegionIterator<uint8_t>(img);
  ZImgRegionIterator<uint8_t> it8 = ZImgRegionIterator<uint8_t>(img1);
  for (; !it7.isAtEnd(); ++it7, ++it8) {
    ASSERT_EQ(static_cast<uint8_t>(std::max(0,int(*it7)-10)), *it8);
  }
}

TEST(Img, OperatorMul)
{
  using namespace nim;

  ZImgInfo info(10, 10, 1);
  ZImg img(info);
  img.fill(10);

  ZImgRegion rgn1(1,4,1,4);
  for (ZImgRegionIterator<uint8_t> it = ZImgRegionIterator<uint8_t>(img, rgn1);
       !it.isAtEnd(); ++it) {
    *it = 22;
  }
  ZImgRegion rgn2(5,8,5,8);
  for (ZImgRegionIterator<uint8_t> it = ZImgRegionIterator<uint8_t>(img, rgn2);
       !it.isAtEnd(); ++it) {
    *it = 33;
  }
  img.setValue(44, ZVoxelCoordinate(1, 6));
  img.setValue(45, ZVoxelCoordinate(2, 7));
  img.setValue(44, ZVoxelCoordinate(3, 8));

  ZImg img1 = img * 5;

  ZImgRegionIterator<uint8_t> it = ZImgRegionIterator<uint8_t>(img);
  ZImgRegionIterator<uint8_t> it1 = ZImgRegionIterator<uint8_t>(img1);
  for (; !it.isAtEnd(); ++it, ++it1) {
    ASSERT_EQ(*it * 5, *it1);
  }

  img *= 5;
  ASSERT_TRUE(img1 == img);

  img1 = img * 2;  // will saturate

  ZImgRegionIterator<uint8_t> it3 = ZImgRegionIterator<uint8_t>(img);
  ZImgRegionIterator<uint8_t> it4 = ZImgRegionIterator<uint8_t>(img1);
  for (; !it3.isAtEnd(); ++it3, ++it4) {
    ASSERT_EQ(static_cast<uint8_t>(std::min(255,int(*it3)*2)), *it4);
  }

  img1 = img * (-1);  // will be all zero
  img.fill(0);
  ASSERT_TRUE(img1 == img);
}

TEST(Img, OperatorDiv)
{
  using namespace nim;

  ZImgInfo info(10, 10, 1);
  ZImg img(info);
  img.fill(10);

  ZImgRegion rgn1(1,4,1,4);
  for (ZImgRegionIterator<uint8_t> it = ZImgRegionIterator<uint8_t>(img, rgn1);
       !it.isAtEnd(); ++it) {
    *it = 22;
  }
  ZImgRegion rgn2(5,8,5,8);
  for (ZImgRegionIterator<uint8_t> it = ZImgRegionIterator<uint8_t>(img, rgn2);
       !it.isAtEnd(); ++it) {
    *it = 33;
  }
  img.setValue(44, ZVoxelCoordinate(1, 6));
  img.setValue(45, ZVoxelCoordinate(2, 7));
  img.setValue(44, ZVoxelCoordinate(3, 8));

  ZImg img1 = img / 2;

  ZImgRegionIterator<uint8_t> it = ZImgRegionIterator<uint8_t>(img);
  ZImgRegionIterator<uint8_t> it1 = ZImgRegionIterator<uint8_t>(img1);
  for (; !it.isAtEnd(); ++it, ++it1) {
    ASSERT_EQ(*it / 2, *it1);
  }

  img /= 2;
  ASSERT_TRUE(img1 == img);

  img1 = img / .01;  // will saturate

  ZImgRegionIterator<uint8_t> it3 = ZImgRegionIterator<uint8_t>(img);
  ZImgRegionIterator<uint8_t> it4 = ZImgRegionIterator<uint8_t>(img1);
  for (; !it3.isAtEnd(); ++it3, ++it4) {
    ASSERT_EQ(static_cast<uint8_t>(std::min(255.,(*it3)/.01)), *it4);
  }

  img1 = img / (-1);  // will be all zero
  img.fill(0);
  ASSERT_TRUE(img1 == img);
}

TEST(ZTraceInspection, ProjectsEachSlabOnItsOwnAxisInBaseVoxelOrder)
{
  using namespace nim;
  ZImg img(ZImgInfo(4, 3, 3));
  for (int z = 0; z < 3; ++z) {
    for (int y = 0; y < 3; ++y) {
      for (int x = 0; x < 4; ++x) {
        img.setValue(x + 10 * y + 100 * z, x, y, z);
      }
    }
  }
  const ZDenseVoxelVolume volume(img);
  const auto views = traceInspection(volume, {1, 1, 1}, {2, 1, 1}, {0, 1, 0}, glm::dvec2(0, 255));
  EXPECT_EQ(views.origin, glm::ivec3(0));
  EXPECT_EQ(views.size, glm::ivec3(4, 3, 3));
  EXPECT_EQ(views.xy, (std::vector<uint8_t>{100, 101, 102, 103, 110, 111, 112, 113, 120, 121, 122, 123}));
  EXPECT_EQ(views.xz, (std::vector<uint8_t>{20, 21, 22, 23, 120, 121, 122, 123, 220, 221, 222, 223}));
  EXPECT_EQ(views.yz, (std::vector<uint8_t>{1, 11, 21, 101, 111, 121, 201, 211, 221}));

  // Clip independently on all axes without overflowing center + radius.
  const int large = std::numeric_limits<int>::max();
  const auto edge = traceInspection(volume, {3, 0, 1}, {1, large, large}, {1, 0, large}, glm::dvec2(0, 255));
  EXPECT_EQ(edge.origin, glm::ivec3(2, 0, 0));
  EXPECT_EQ(edge.size, glm::ivec3(2, 3, 3));
  EXPECT_EQ(edge.slabFirst, glm::ivec3(2, 0, 0));
  EXPECT_EQ(edge.slabLast, glm::ivec3(3, 0, 2));
  EXPECT_FALSE(edge.projectEdge({2, 0, 3}, {3, 0, 4}, 0, 1));
  const auto crossing = edge.projectEdge({3, 0, 3}, {2, 0, 2}, 0, 1);
  ASSERT_TRUE(crossing);
  EXPECT_EQ(crossing->first, glm::dvec2(.5, .5));
  EXPECT_EQ(crossing->second, glm::dvec2(1., .5));
  EXPECT_EQ(edge.xy, (std::vector<uint8_t>{202, 203, 212, 213, 222, 223}));
  EXPECT_EQ(edge.xz, (std::vector<uint8_t>{2, 3, 102, 103, 202, 203}));
  EXPECT_EQ(edge.yz, (std::vector<uint8_t>{3, 13, 23, 103, 113, 123, 203, 213, 223}));
}

TEST(ZTraceInspection, ClipsCrossingsToHalfOpenVoxelFaces)
{
  nim::ZTraceInspection views;
  views.origin = {2, 4, 0};
  views.size = {7, 7, 9};
  views.slabFirst = views.slabLast = {5, 7, 3};
  const auto project = [&](glm::dvec3 a, glm::dvec3 b) {
    return views.projectEdge(a, b, 0, 1);
  };
  // Neither endpoint is inside. Both orders yield the same depth-sorted edge.
  const glm::dvec3 a(1, 5, 2), b(9, 5, 4);
  const auto line = project(a, b);
  ASSERT_TRUE(line);
  EXPECT_EQ(line->first, glm::dvec2(1.5, 1.5));
  EXPECT_EQ(line->second, glm::dvec2(5.5, 1.5));
  EXPECT_EQ(project(b, a), line);
  EXPECT_FALSE(project({3, 6, 3.5}, {4, 6, 3.5}));
  EXPECT_TRUE(project({3, 6, 2.5}, {4, 6, 2.5}));
  EXPECT_FALSE(project({8, 4, 4}, {9, 4, 3})); // Touches the excluded upper corner.
  const auto across = project({1, 4, 3}, {9, 4, 3});
  ASSERT_TRUE(across);
  EXPECT_EQ(across->first, glm::dvec2(0, .5));
  EXPECT_EQ(across->second, glm::dvec2(7, .5));
}

TEST(ZTraceInspection, UsesOneWindowOverProjectedFiniteValues)
{
  using namespace nim;
  ZImg img(ZImgInfo(2, 2, 2, 1, 1, 4, VoxelFormat::Float));
  const ZDenseVoxelVolume volume(img);
  const auto inspect = [&] {
    return traceInspection(volume, {0, 0, 0}, {1, 1, 1}, {0, 0, 0}, std::nullopt);
  };
  std::fill_n(img.data<float>(0), 8, std::numeric_limits<float>::quiet_NaN());
  const auto missing = inspect();
  EXPECT_EQ(missing.window, glm::dvec2(0, 1));
  EXPECT_EQ(missing.xy, std::vector<uint8_t>(4, 0));
  img.setValue(20.f, 0, 0, 0);
  EXPECT_EQ(inspect().xy, (std::vector<uint8_t>{255, 0, 0, 0}));
  img.setValue(-10.f, 1, 1, 0);
  img.setValue(50.f, 0, 1, 1);
  img.setValue(500.f, 1, 1, 1); // Excluded from all three slabs.
  const auto views = inspect();
  EXPECT_EQ(views.window, glm::dvec2(-10, 50));
  EXPECT_EQ(views.xy, (std::vector<uint8_t>{128, 0, 0, 0}));
  EXPECT_EQ(views.xz, (std::vector<uint8_t>{128, 0, 0, 0}));
  EXPECT_EQ(views.yz, (std::vector<uint8_t>{128, 0, 0, 255}));
  img.setValue(20.f, 1, 0, 0);
  img.setValue(20.f, 0, 1, 0);
  const auto thick = traceInspection(volume, {0, 0, 0}, {1, 1, 1}, {1, 1, 1}, std::nullopt);
  EXPECT_EQ(thick.window, glm::dvec2(20, 500)); // Hidden minima do not set the window.
}

TEST(ZTraceInspection, RejectsInvalidRequestsBeforeProjection)
{
  using namespace nim;
  ZImg img(ZImgInfo(2048, 2048, 1));
  const ZDenseVoxelVolume volume(img);
  const glm::ivec3 zero(0), one(1);
  EXPECT_THROW((void)traceInspection(volume, one, one, zero, std::nullopt), ZException);
  EXPECT_THROW((void)traceInspection(volume,
                                     zero,
                                     zero,
                                     zero,
                                     std::nullopt,
                                     [] {
                                       return true;
                                     }),
               ZException);
  EXPECT_THROW((void)traceInspection(volume, zero, -one, zero, std::nullopt), ZException);
  EXPECT_THROW((void)traceInspection(volume, zero, one, -one, std::nullopt), ZException);
  EXPECT_THROW((void)traceInspection(volume, zero, zero, one, std::nullopt), ZException);
  EXPECT_THROW((void)traceInspection(volume, zero, one, zero, glm::dvec2(2, 2)), ZException);
  constexpr uint64_t unaryLimit = 4 * 1024 * 1024;
  EXPECT_THROW((void)traceInspection(volume, zero, glm::ivec3(2048), zero, std::nullopt, {}, unaryLimit), ZException);
  img.fill(42);
  const auto views = traceInspection(volume, zero, glm::ivec3(2048), zero, glm::dvec2(0, 255));
  ASSERT_EQ(views.xy.size(), unaryLimit);
  EXPECT_EQ(views.xy.back(), 42);
  EXPECT_EQ(views.xz.size() + views.yz.size(), 4096u);
}
