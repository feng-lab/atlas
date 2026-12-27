#include "zimg.h"
#include "zh5zzstd.h"
#include "ztest.h"

#include <H5Cpp.h>
#include <QTemporaryDir>
#include <cstddef>
#include <tuple>
#include <vector>
#include <zlib.h>

namespace {

template<typename TVoxel>
nim::ZImg createCompressibleImage(size_t width, size_t height)
{
  nim::ZImg img(nim::ZImgInfo(width, height, 1, 1, 1, sizeof(TVoxel), nim::VoxelFormat::Unsigned));
  for (size_t y = 0; y < height; ++y) {
    for (size_t x = 0; x < width; ++x) {
      *img.data<TVoxel>(x, y) = static_cast<TVoxel>((x / 4 + y / 3) % 257);
    }
  }
  return img;
}

void expectSameInfo(const nim::ZImgInfo& lhs, const nim::ZImgInfo& rhs)
{
  EXPECT_TRUE(lhs.isSameSize(rhs));
  EXPECT_TRUE(lhs.isSameType(rhs));
  EXPECT_EQ(lhs.bytesPerVoxel, rhs.bytesPerVoxel);
  EXPECT_EQ(lhs.voxelFormat, rhs.voxelFormat);
}

H5Z_filter_t mainDataFilter(const QString& filename)
{
  H5::H5File file(filename.toStdString(), H5F_ACC_RDONLY);
  H5::DataSet dataset = file.openDataSet("Img/TimePoint0/Channel0/Z0/Data");
  H5::DSetCreatPropList properties = dataset.getCreatePlist();
  if (properties.getNfilters() != 1) {
    throw nim::ZException(fmt::format("expected one HDF5 filter, got {}", properties.getNfilters()));
  }

  unsigned int flags = 0;
  size_t cdValueCount = 8;
  unsigned int cdValues[8] = {};
  char filterName[128] = {};
  unsigned int filterConfig = 0;
  return properties.getFilter(0, flags, cdValueCount, cdValues, sizeof(filterName), filterName, filterConfig);
}

} // namespace

TEST(ImgHDF5, NativeReadsAndWritesLeaveLibraryCacheDefaultsAlone)
{
  using namespace nim;
  const auto cacheSettings = [](const H5::FileAccPropList& access) {
    int metadata;
    size_t slots, bytes;
    double weight;
    access.getCache(metadata, slots, bytes, weight);
    return std::tuple{slots, bytes, weight};
  };
  const auto defaults = cacheSettings(H5::FileAccPropList());
  QTemporaryDir tmp;
  ASSERT_TRUE(tmp.isValid());
  const auto path = tmp.filePath("cache.nim");
  const auto image = createCompressibleImage<uint8_t>(64, 64);
  image.save(path, FileFormat::HDF5Img);
  EXPECT_EQ(cacheSettings(H5::FileAccPropList::DEFAULT), defaults);
  std::vector<std::vector<std::shared_ptr<ZImgSubBlock>>> blocks;
  const auto infos = ZImg::readImgInfos(path, &blocks);
  ASSERT_EQ(infos.size(), 1u);
  expectSameInfo(image.info(), infos.front());
  EXPECT_EQ(image, ZImg(path));
  EXPECT_EQ(cacheSettings(H5::FileAccPropList::DEFAULT), defaults);
}

TEST(ImgHDF5Deflate, RoundTripsPaddedEdgeChunks)
{
  using namespace nim;

  QTemporaryDir tmp;
  ASSERT_TRUE(tmp.isValid());
  const QString filename = tmp.filePath("edge.nim");
  // Cross both 512-pixel chunk boundaries so the final chunk has padding on both axes.
  const ZImg source = createCompressibleImage<uint16_t>(521, 517);
  source.save(filename, FileFormat::HDF5Img, {.compression = Compression::DEFLATE});
  ASSERT_EQ(mainDataFilter(filename), H5Z_FILTER_DEFLATE);

  std::vector<std::vector<std::shared_ptr<ZImgSubBlock>>> subBlocks;
  ZImg::readImgInfos(filename, &subBlocks, FileFormat::HDF5Img);
  ASSERT_EQ(subBlocks.size(), 1u);
  size_t fullResolutionBlocks = 0;
  for (const auto& block : subBlocks.front()) {
    if (block->xRatio != 1 || block->yRatio != 1) {
      continue;
    }
    ++fullResolutionBlocks;
    const auto decoded = block->read();
    ASSERT_TRUE(decoded);
    const ZImgRegion region(block->x, block->x + block->width, block->y, block->y + block->height);
    EXPECT_EQ(source.crop(region), *decoded);
  }
  EXPECT_EQ(fullResolutionBlocks, 4u);
  EXPECT_EQ(source, ZImg(filename, ZImgRegion(), 0, 1, 1, 1, FileFormat::HDF5Img));
}

TEST(ImgHDF5Deflate, RejectsMalformedRawChunks)
{
  using namespace nim;

  QTemporaryDir tmp;
  ASSERT_TRUE(tmp.isValid());
  const ZImg source = createCompressibleImage<uint8_t>(96, 72);
  auto expectRejected = [&](const char* name, const std::vector<uint8_t>& chunk) {
    SCOPED_TRACE(name);
    const QString filename = tmp.filePath(QString::fromLatin1(name));
    source.save(filename, FileFormat::HDF5Img, {.compression = Compression::DEFLATE});
    {
      H5::H5File file(filename.toStdString(), H5F_ACC_RDWR);
      H5::DataSet dataset = file.openDataSet("Img/TimePoint0/Channel0/Z0/Data");
      const hsize_t offset[] = {0, 0};
      // Write the zlib stream verbatim, with the DEFLATE filter marked as applied.
      ASSERT_GE(H5Dwrite_chunk(dataset.getId(), H5P_DEFAULT, 0, offset, chunk.size(), chunk.data()), 0);
    }
    std::vector<std::vector<std::shared_ptr<ZImgSubBlock>>> subBlocks;
    ZImg::readImgInfos(filename, &subBlocks, FileFormat::HDF5Img);
    ASSERT_EQ(subBlocks.size(), 1u);
    ASSERT_EQ(subBlocks.front().size(), 1u);
    EXPECT_THROW((void)subBlocks.front().front()->read(), ZException);
    EXPECT_THROW((void)ZImg(filename, ZImgRegion(), 0, 1, 1, 1, FileFormat::HDF5Img), ZException);
  };

  const auto bytes = static_cast<uLong>(source.timeByteNumber());
  auto compressed = [](uLong count) {
    const std::vector<uint8_t> pixels(count, 42);
    uLongf size = compressBound(count);
    std::vector<uint8_t> stream(size);
    EXPECT_EQ(compress(stream.data(), &size, pixels.data(), count), Z_OK);
    stream.resize(size);
    return stream;
  };
  auto chunk = compressed(bytes);
  ASSERT_FALSE(chunk.empty());
  chunk.push_back(0);
  expectRejected("trailing.nim", chunk);
  chunk.pop_back();
  chunk.back() ^= 1;
  expectRejected("checksum.nim", chunk);
  chunk.pop_back();
  expectRejected("truncated.nim", chunk);

  expectRejected("short-output.nim", compressed(bytes - 1));
  expectRejected("long-output.nim", compressed(bytes + 1));
}

TEST(ImgHDF5Zstd, RoundTripsNimFile)
{
  using namespace nim;

  ASSERT_GE(zstd_register_h5filter(), 0);

  QTemporaryDir tmp;
  ASSERT_TRUE(tmp.isValid());
  const QString filename = tmp.filePath("lossless_zstd.nim");

  ZImg source = createCompressibleImage<uint16_t>(96, 72);
  ZImgWriteParameters paras;
  paras.compression = Compression::ZSTD;
  paras.zstdCompressionLevel = 3;
  source.save(filename, FileFormat::HDF5Img, paras);

  std::vector<std::vector<std::shared_ptr<ZImgSubBlock>>> subBlocks;
  const std::vector<ZImgInfo> infos = ZImg::readImgInfos(filename, &subBlocks, FileFormat::HDF5Img);
  ASSERT_EQ(infos.size(), size_t{1});
  expectSameInfo(source.info(), infos[0]);
  ASSERT_EQ(subBlocks.size(), size_t{1});
  ASSERT_EQ(subBlocks[0].size(), size_t{1});
  std::shared_ptr<ZImg> block = subBlocks[0][0]->read();
  ASSERT_TRUE(block);
  EXPECT_EQ(source, *block);

  ZImg decoded(filename, ZImgRegion(), 0, 1, 1, 1, FileFormat::HDF5Img);
  EXPECT_EQ(source, decoded);
}

TEST(ImgHDF5Zstd, AutoCompressionUsesZstd)
{
  using namespace nim;

  ASSERT_GE(zstd_register_h5filter(), 0);

  QTemporaryDir tmp;
  ASSERT_TRUE(tmp.isValid());
  const QString filename = tmp.filePath("auto_zstd.nim");

  ZImg source = createCompressibleImage<uint16_t>(96, 72);
  ZImgWriteParameters paras;
  source.save(filename, FileFormat::HDF5Img, paras);

  EXPECT_EQ(mainDataFilter(filename), static_cast<H5Z_filter_t>(H5Z_FILTER_ZSTD));

  ZImg decoded(filename, ZImgRegion(), 0, 1, 1, 1, FileFormat::HDF5Img);
  EXPECT_EQ(source, decoded);
}
