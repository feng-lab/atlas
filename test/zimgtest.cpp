#include "zimgregioniterator.h"
#include "ztest.h"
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
  // Both endpoints truncate to one integer and select the full source range.
  check.operator()<uint16_t>(18.25, 18.75);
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

