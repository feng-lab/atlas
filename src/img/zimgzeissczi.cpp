#include "zimgzeissczi.h"

#include "zczipixelmask.h"
#include "zczizstd.h"
#include "zimgjpegxr.h"
#include "zimgjpeg.h"
#include "zimgopenimageio.h"
#include "ztiff.h"
#include "zstatisticsutils.h"
#include "zimgregioniterator.h"
#include "zbbox.h"
#include "zioutils.h"
#include "zlog.h"
#include "zstructutils.h"
#include <QFileInfo>
#include <QDir>
#include <boost/iostreams/device/array.hpp>
#include <boost/iostreams/stream.hpp>
#include <algorithm>
#include <array>
#include <map>
#include <set>
#include <span>
#include <tuple>
#include <utility>

// #define DUMP_CZI_INFO

namespace {

using namespace nim;

bool pixelTypeIsBGR(int32_t pixelType)
{
  return pixelType == 3 || pixelType == 4 || pixelType == 8 || pixelType == 9;
}

ZImgInfo readCZITileInfo(std::ifstream& inputFileStream, const CZITile& tile)
{
  SegmentHeader sh;
  inputFileStream.seekg(tile.filePosition);
  readStructFromFileStream(sh, inputFileStream);

  if (std::strncmp(sh.id.data(), "ZISRAWSUBBLOCK", sh.id.size() - 1) != 0) {
    throw ZException("can not locate czi tile");
  }

  SubBlockSegment sb;
  readStructFromFileStream(sb, inputFileStream);

  auto directoryEntriesSize = compactSize<DimensionEntryDV1>() * sb.directoryEntry.dimensionCount;
  index_t directoryEntrySize = compactSize<DirectoryEntryDV>() + directoryEntriesSize;
  auto fill = std::max(0_z, 256 - directoryEntrySize - 16);

  inputFileStream.seekg(directoryEntriesSize + fill + sb.metaDataSize, std::ios_base::cur);

  ZImgInfo info;
  if (sb.dataSize > 0) {
    QString dimensionOrder = tile.dimensionOrder;
    if (sb.directoryEntry.compression != 1 && sb.directoryEntry.compression != 4) {
      info.width = tile.storedSize.x;
      info.height = tile.storedSize.y;
      info.depth = tile.storedSize.z;
      info.numChannels = tile.storedSize.c;
      info.numTimes = tile.storedSize.t;

      switch (sb.directoryEntry.pixelType) {
        case 0:
          info.bytesPerVoxel = 1;
          info.voxelFormat = VoxelFormat::Unsigned;
          break;
        case 1:
          info.bytesPerVoxel = 2;
          info.voxelFormat = VoxelFormat::Unsigned;
          break;
        case 2:
          info.bytesPerVoxel = 4;
          info.voxelFormat = VoxelFormat::Float;
          break;
        case 3:
          CHECK(info.numChannels == 1);
          dimensionOrder.remove('C');
          dimensionOrder.push_front('C');
          info.numChannels = 3;
          info.bytesPerVoxel = 1;
          info.voxelFormat = VoxelFormat::Unsigned;
          break;
        case 4:
          CHECK(info.numChannels == 1);
          dimensionOrder.remove('C');
          dimensionOrder.push_front('C');
          info.numChannels = 3;
          info.bytesPerVoxel = 2;
          info.voxelFormat = VoxelFormat::Unsigned;
          break;
        case 8:
          CHECK(info.numChannels == 1);
          dimensionOrder.remove('C');
          dimensionOrder.push_front('C');
          info.numChannels = 3;
          info.bytesPerVoxel = 4;
          info.voxelFormat = VoxelFormat::Float;
          break;
        case 9:
          CHECK(info.numChannels == 1);
          dimensionOrder.remove('C');
          dimensionOrder.push_front('C');
          info.numChannels = 4;
          info.lastChannelIsAlphaChannel = true;
          info.bytesPerVoxel = 1;
          info.voxelFormat = VoxelFormat::Unsigned;
          break;
        case 10:
          throw ZException("complex gray64 image not supported");
          break;
        case 11:
          throw ZException("complex bgr192 image not supported");
          break;
        case 12:
          info.bytesPerVoxel = 4;
          info.voxelFormat = VoxelFormat::Unsigned;
          break;
        case 13:
          info.bytesPerVoxel = 8;
          info.voxelFormat = VoxelFormat::Float;
          break;
        default:
          throw ZException("Wrong Pixel Type");
          break;
      }
      info.createDefaultDescriptions();
    }
  }
  return info;
}

ZImg readCZITile(std::ifstream& inputFileStream, const CZITile& tile, std::optional<ZCziPixelMask>* mask = nullptr)
{
  ZImg res;
  SegmentHeader sh;
  inputFileStream.seekg(tile.filePosition);
  readStructFromFileStream(sh, inputFileStream);

  if (std::strncmp(sh.id.data(), "ZISRAWSUBBLOCK", sh.id.size() - 1) != 0) {
    throw ZException("can not locate czi tile");
  }

  SubBlockSegment sb;
  readStructFromFileStream(sb, inputFileStream);

  auto directoryEntriesSize = compactSize<DimensionEntryDV1>() * sb.directoryEntry.dimensionCount;
  index_t directoryEntrySize = compactSize<DirectoryEntryDV>() + directoryEntriesSize;
  auto fill = std::max(0_z, 256 - directoryEntrySize - 16);

  const auto bytes = sh.usedSize > 0 ? sh.usedSize : sh.allocatedSize;
  const auto overhead = 16 + directoryEntrySize + fill + static_cast<int64_t>(sb.metaDataSize) + sb.attachmentSize;
  if (sh.usedSize > sh.allocatedSize || sb.directoryEntry.dimensionCount < 0 || sb.metaDataSize < 0 ||
      sb.attachmentSize < 0 || sb.dataSize < 0 || bytes < overhead || sb.dataSize > bytes - overhead) {
    throw ZException("Invalid CZI sub-block extent");
  }
  if (mask && sb.attachmentSize) {
    inputFileStream.seekg(directoryEntriesSize + fill, std::ios_base::cur);
    *mask = ZCziPixelMask::read(inputFileStream, sb.metaDataSize, sb.dataSize, sb.attachmentSize);
  } else {
    inputFileStream.seekg(directoryEntriesSize + fill + sb.metaDataSize, std::ios_base::cur);
  }

  if (sb.dataSize > 0) {
    std::vector<uint8_t, boost::alignment::aligned_allocator<uint8_t, 64>> fileBuf(192 + sb.dataSize);
    if (sb.directoryEntry.compression == 2) {
      readStream(inputFileStream, fileBuf.data() + 192, sb.dataSize); // wrap a tif header and use tif decoder
    } else {
      readStream(inputFileStream, fileBuf.data(), sb.dataSize);
    }

    ZImgInfo info;
    QString dimensionOrder = tile.dimensionOrder;
    if (sb.directoryEntry.compression != 1 && sb.directoryEntry.compression != 4) {
      info.width = tile.storedSize.x;
      info.height = tile.storedSize.y;
      info.depth = tile.storedSize.z;
      info.numChannels = tile.storedSize.c;
      info.numTimes = tile.storedSize.t;

      switch (sb.directoryEntry.pixelType) {
        case 0:
          info.bytesPerVoxel = 1;
          info.voxelFormat = VoxelFormat::Unsigned;
          break;
        case 1:
          info.bytesPerVoxel = 2;
          info.voxelFormat = VoxelFormat::Unsigned;
          break;
        case 2:
          info.bytesPerVoxel = 4;
          info.voxelFormat = VoxelFormat::Float;
          break;
        case 3:
          CHECK(info.numChannels == 1);
          dimensionOrder.remove('C');
          dimensionOrder.push_front('C');
          info.numChannels = 3;
          info.bytesPerVoxel = 1;
          info.voxelFormat = VoxelFormat::Unsigned;
          break;
        case 4:
          CHECK(info.numChannels == 1);
          dimensionOrder.remove('C');
          dimensionOrder.push_front('C');
          info.numChannels = 3;
          info.bytesPerVoxel = 2;
          info.voxelFormat = VoxelFormat::Unsigned;
          break;
        case 8:
          CHECK(info.numChannels == 1);
          dimensionOrder.remove('C');
          dimensionOrder.push_front('C');
          info.numChannels = 3;
          info.bytesPerVoxel = 4;
          info.voxelFormat = VoxelFormat::Float;
          break;
        case 9:
          CHECK(info.numChannels == 1);
          dimensionOrder.remove('C');
          dimensionOrder.push_front('C');
          info.numChannels = 4;
          info.lastChannelIsAlphaChannel = true;
          info.bytesPerVoxel = 1;
          info.voxelFormat = VoxelFormat::Unsigned;
          break;
        case 10:
          throw ZException("complex gray64 image not supported");
          break;
        case 11:
          throw ZException("complex bgr192 image not supported");
          break;
        case 12:
          info.bytesPerVoxel = 4;
          info.voxelFormat = VoxelFormat::Unsigned;
          break;
        case 13:
          info.bytesPerVoxel = 8;
          info.voxelFormat = VoxelFormat::Float;
          break;
        default:
          throw ZException("Wrong Pixel Type");
          break;
      }
      info.createDefaultDescriptions();
    }

    switch (sb.directoryEntry.compression) {
      case 0: // Uncompressed
        if (info.sByteNumber() != sb.dataSize) {
          throw ZException("stored size and tile info don't match");
        }
        res = ZImg(info);
        ZImgFormat::fixDimensionOrder(fileBuf.data(), dimensionOrder, res, pixelTypeIsBGR(sb.directoryEntry.pixelType));
        break;
      case 5: // Zstd0
      case 6: { // Zstd1
        res = ZImg(info);
        const std::span<const uint8_t> compressed(fileBuf.data(), static_cast<size_t>(sb.dataSize));
        if (info.depth == 1 && info.numTimes == 1 && info.numChannels == 1 && dimensionOrder.startsWith(u"XY")) {
          decodeCziZstd(compressed,
                        sb.directoryEntry.compression,
                        sb.directoryEntry.pixelType,
                        {res.timeData<uint8_t>(0), info.byteNumber()});
        } else {
          auto pixels = std::make_unique_for_overwrite<uint8_t[]>(info.byteNumber());
          decodeCziZstd(compressed,
                        sb.directoryEntry.compression,
                        sb.directoryEntry.pixelType,
                        {pixels.get(), info.byteNumber()});
          ZImgFormat::fixDimensionOrder(pixels.get(), dimensionOrder, res, pixelTypeIsBGR(sb.directoryEntry.pixelType));
        }
        break;
      }
      case 2: // LZW
      {
        res = ZImg(info);
        ZTiff::writeTiffHeader(fileBuf.data(),
                               fileBuf.size(),
                               info.width,
                               info.height * info.depth * info.numTimes * info.numChannels,
                               info.bytesPerVoxel * 8,
                               1,
                               Compression::LZW,
                               192,
                               sb.dataSize);

        using Device = boost::iostreams::basic_array_source<char>;
        // reinterpret_cast allowed (AliasedType is the (possibly cv-qualified) signed or unsigned variant of
        // DynamicType)
        boost::iostreams::stream<Device> istr(reinterpret_cast<char*>(fileBuf.data()), fileBuf.size());
        ZTiff tif;
        tif.load(istr);
        info.height *= info.numTimes;
        info.numTimes = 1;
        ZImg img(info);
        tif.readImgFromIFD(0, img);
        ZImgFormat::fixDimensionOrder(img.timeData<uint8_t>(0),
                                      dimensionOrder,
                                      res,
                                      pixelTypeIsBGR(sb.directoryEntry.pixelType));
      } break;
      case 1: { // Jpeg
        const std::span<const uint8_t> jpegBytes(fileBuf.data(), sb.dataSize);
        info = ZImgJpeg::readMemInfo(jpegBytes);
        res = ZImg(info);
        ZImgJpeg::readMemImg(jpegBytes, std::span<uint8_t>(res.timeData<uint8_t>(0), res.byteNumber()));
        break;
      }
      case 4: { // JpegXR
        const std::span<const uint8_t> jpegXRBytes(fileBuf.data(), sb.dataSize);
        info = ZImgJpegXR::readMemInfo(jpegXRBytes);
        res = ZImg(info);
        ZImgJpegXR::readMemImg(jpegXRBytes, std::span<uint8_t>(res.timeData<uint8_t>(0), res.byteNumber()));
        break;
      }
      default:
        try {
          if (info.sByteNumber() == sb.dataSize) {
            res = ZImg(info);
            ZImgFormat::fixDimensionOrder(fileBuf.data(),
                                          dimensionOrder,
                                          res,
                                          pixelTypeIsBGR(sb.directoryEntry.pixelType));
          } else {
            const std::span<const uint8_t> oiioBytes(fileBuf.data(), sb.dataSize);
            info = ZImgOpenImageIO::readMemInfo(oiioBytes);
            res = ZImg(info);
            ZImgOpenImageIO::readMemImg(oiioBytes, std::span<uint8_t>(res.timeData<uint8_t>(0), res.byteNumber()));
          }
        }
        catch (const ZException& e) {
          throw ZException(fmt::format("not supported compression type {}: {}", sb.directoryEntry.compression, e.what()));
        }
        break;
    }
  }

  return res;
}

// Paste in stored-pixel coordinates. A zero-valued measurement is valid unless
// the mask excludes it. Invalid pixels leave the earlier observation intact.
void pasteCZI(ZImg& dest, const ZImg& source, const ZVoxelCoordinate& offset, const std::optional<ZCziPixelMask>& mask)
{
  if (!mask) {
    dest.pasteImg(source, offset);
    return;
  }
  if (!source.isSameType(dest.info())) {
    throw ZException("Incompatible masked CZI pixel types");
  }
  const auto begin = max(-offset, ZVoxelCoordinate(0, 0, 0, 0, 0));
  const auto end = min(source.endCoord(), dest.endCoord() - offset);
  if (begin.x >= end.x) {
    return;
  }
  for (auto t = begin.t; t < end.t; ++t) {
    for (auto c = begin.c; c < end.c; ++c) {
      for (auto z = begin.z; z < end.z; ++z) {
        for (auto y = begin.y; y < end.y; ++y) {
          mask->forEachRun(y, begin.x, end.x, [&](size_t left, size_t right) {
            const ZVoxelCoordinate p(left, y, z, c, t);
            std::copy_n(source.data(p), (right - left) * source.voxelByteNumber(), dest.data(p + offset));
          });
        }
      }
    }
  }
}

bool hasOnlyPlanarTiles(const std::vector<CZITile>& tiles)
{
  return std::ranges::all_of(tiles, [](const CZITile& tile) {
    return tile.storedSize.z == 1 && tile.storedSize.t == 1;
  });
}

auto planeKey(const CZITile& tile)
{
  return std::tie(tile.ratio, tile.start.t, tile.start.z);
}

void removeIncompleteOverviews(std::vector<CZITile>& tiles)
{
  if (std::ranges::none_of(tiles, [](const CZITile& tile) {
        return tile.ratio > 1;
      })) {
    return;
  }
  // A read selects one ratio for the entire scene. Compare actual native
  // planes, including sparse acquisitions, independent of XY tiling and M.
  // Keep stacks as ranges so indexing never expands a directory entry into
  // a volume. Different stack partitions conservatively use a finer level.
  using PlaneRange = std::array<index_t, 6>;
  std::map<size_t, std::set<PlaneRange>> byRatio;
  for (const auto& tile : tiles) {
    byRatio[tile.ratio].insert({tile.start.t, tile.start.z, tile.start.c, tile.size.t, tile.size.z, tile.size.c});
  }
  const auto& native = byRatio[1];
  std::set<size_t> incomplete;
  for (const auto& [ratio, planes] : byRatio) {
    if (ratio > 1 && !std::ranges::includes(planes, native)) {
      incomplete.insert(ratio);
    }
  }
  if (!incomplete.empty()) {
    std::erase_if(tiles, [&](const CZITile& tile) {
      return incomplete.contains(tile.ratio);
    });
  }
}

auto footprintKey(const CZITile& tile)
{
  return std::tie(tile.mIndex,
                  tile.start.x,
                  tile.start.y,
                  tile.size.x,
                  tile.size.y,
                  tile.storedSize.x,
                  tile.storedSize.y);
}

} // namespace

namespace nim {

ZImgCZISubBlock::ZImgCZISubBlock(QString fileName,
                                 std::shared_ptr<const std::vector<CZITile>> plane,
                                 size_t first,
                                 size_t end,
                                 size_t channels)
  : ZImgSubBlock((*plane)[first].start.t,
                 (*plane)[first].start.x,
                 (*plane)[first].start.y,
                 (*plane)[first].start.z,
                 (*plane)[first].size.x,
                 (*plane)[first].size.y,
                 1,
                 (*plane)[first].ratio,
                 (*plane)[first].ratio,
                 1)
  , m_filename(std::move(fileName))
  , m_plane(std::move(plane))
  , m_first(first)
  , m_end(end)
  , m_numChannels(channels)
{
}

std::shared_ptr<ZImg> ZImgCZISubBlock::read() const
{
  try {
    auto stream = openIFStream(m_filename, std::ios_base::in | std::ios_base::binary);
    const auto tiles = std::span(*m_plane).subspan(m_first, m_end - m_first);
    std::vector<ZImg> images(tiles.size());
    std::vector<std::optional<ZCziPixelMask>> masks(tiles.size());
    std::vector<bool> covered(m_numChannels);
    for (size_t i = 0; i < tiles.size(); ++i) {
      images[i] = readCZITile(stream, tiles[i], &masks[i]);
      const auto c = static_cast<size_t>(tiles[i].start.c);
      if (c >= m_numChannels || images[i].numChannels() > m_numChannels - c) {
        throw ZException("CZI tile channel outside scene");
      }
      if (!masks[i]) {
        std::fill_n(covered.begin() + c, images[i].numChannels(), true);
      }
    }
    const bool complete = std::ranges::all_of(covered, std::identity{});
    if (complete && images.size() == 1) {
      return std::make_shared<ZImg>(std::move(images.front()));
    }

    // Cached tiles are opaque. For sparse or masked channels only, fill the
    // background from earlier intersecting sub-blocks in this plane. No
    // full-plane allocation or recursive reads through the tile cache.
    auto info = images.front().info();
    info.numChannels = m_numChannels;
    info.createDefaultDescriptions();
    auto result = std::make_shared<ZImg>(info);
    if (!complete) {
      const auto& origin = tiles.front();
      const auto scale = static_cast<index_t>(origin.ratio);
      for (const auto& below : std::span(*m_plane).first(m_first)) {
        const index_t dx = (below.start.x - origin.start.x) / scale;
        const index_t dy = (below.start.y - origin.start.y) / scale;
        if (dx >= result->sWidth() || dy >= result->sHeight() || dx + below.storedSize.x <= 0 ||
            dy + below.storedSize.y <= 0) {
          continue;
        }
        std::optional<ZCziPixelMask> mask;
        const auto image = readCZITile(stream, below, &mask);
        pasteCZI(*result, image, {dx, dy, 0, below.start.c, 0}, mask);
      }
    }
    for (size_t i = 0; i < tiles.size(); ++i) {
      pasteCZI(*result, images[i], {0, 0, 0, tiles[i].start.c, 0}, masks[i]);
    }
    return result;
  }
  catch (const ZException& e) {
    throw ZException(fmt::format("read {} error: {}", m_filename, e.what()));
  }
}

ZImgInfo ZImgCZISubBlock::readInfo() const
{
  auto stream = openIFStream(m_filename, std::ios_base::in | std::ios_base::binary);
  auto info = readCZITileInfo(stream, (*m_plane)[m_first]);
  info.numChannels = m_numChannels;
  info.createDefaultDescriptions();
  return info;
}

ZImgZeissCZI& ZImgZeissCZI::instance()
{
  static ZImgZeissCZI imgCzi;
  return imgCzi;
}

ZImg ZImgZeissCZI::stackTiles(const QString& filename, size_t ch, size_t scene, std::vector<ZVoxelCoordinate>& coords)
{
  clearInternalState();

  std::ifstream inputFileStream = openIFStream(filename, std::ios_base::in | std::ios_base::binary);

  SegmentHeader sh;
  readStructFromFileStream(sh, inputFileStream);

  if (std::strncmp(sh.id.data(), "ZISRAWFILE", sh.id.size() - 1) != 0) {
    throw ZException("incorrect czi file header");
  }
  FileHeader fh;
  readStructFromFileStream(fh, inputFileStream);
  if (fh.updatePending) {
    throw ZException("can not read czi file with pending update");
  }

  std::vector<ZImgInfo> infos;
  detectInfos(infos, inputFileStream, fh);

  if (scene >= infos.size()) {
    throw ZException("invalid scene");
  }

  if (ch >= infos[scene].numChannels) {
    throw ZException("invalid channel");
  }

  std::vector<ZImg> imgs;
  coords.clear();
  for (const auto& tile : m_sceneTiles[scene]) {
    if (tile.ratio == 1_uz && tile.start.c == static_cast<index_t>(ch)) {
      imgs.push_back(readCZITile(inputFileStream, tile));
      coords.push_back(tile.start);
    }
  }
  return ZImg::cat(imgs, Dimension::Z);
}

ZImg ZImgZeissCZI::stackTiles(const QString& filename,
                              size_t ch,
                              size_t scene,
                              const QString& inverseMaskFile,
                              size_t maskFilePyramidalLevel)
{
  clearInternalState();

  std::ifstream inputFileStream = openIFStream(filename, std::ios_base::in | std::ios_base::binary);

  SegmentHeader sh;
  readStructFromFileStream(sh, inputFileStream);

  if (std::strncmp(sh.id.data(), "ZISRAWFILE", sh.id.size() - 1) != 0) {
    throw ZException("incorrect czi file header");
  }
  FileHeader fh;
  readStructFromFileStream(fh, inputFileStream);
  if (fh.updatePending) {
    throw ZException("can not read czi file with pending update");
  }

  std::vector<ZImgInfo> infos;
  detectInfos(infos, inputFileStream, fh);

  if (scene >= infos.size()) {
    throw ZException("invalid scene");
  }

  if (ch >= infos[scene].numChannels) {
    throw ZException("invalid channel");
  }

  ZImg inverseMask(inverseMaskFile);
  CHECK(inverseMask.isType<uint8_t>());
  double scale = std::pow(0.5, maskFilePyramidalLevel);

  std::vector<ZImg> imgs;
  for (const auto& tile : m_sceneTiles[scene]) {
    if (tile.ratio == 1_uz && tile.start.c == static_cast<index_t>(ch)) {
      index_t startX = std::max(0.0, std::floor(tile.start.x * scale));
      index_t endX = std::min(inverseMask.width() * 1.0, startX + std::ceil(tile.size.x * scale));
      index_t startY = std::max(0.0, std::floor(tile.start.y * scale));
      index_t endY = std::min(inverseMask.height() * 1.0, startY + std::ceil(tile.size.y * scale));
      bool pass = true;
      ZImgRegion region(startX, endX, startY, endY);
      for (auto rit = ZImgRegionIterator<uint8_t>(inverseMask, region); !rit.isAtEnd(); rit += 1) {
        if (*rit > 0) {
          pass = false;
          break;
        }
      }
      if (!pass) {
        continue;
      }

      imgs.push_back(readCZITile(inputFileStream, tile));
    }
  }
  return ZImg::cat(imgs, Dimension::Z);
}

ZImg ZImgZeissCZI::correctShading(const QString& filename,
                                  size_t ch,
                                  size_t scene,
                                  const ZImg& modelZ,
                                  const ZImg& modelV,
                                  ZImgZeissCZI::CorrectionMode cm)
{
  CHECK(modelZ.isType<double>() && modelV.isType<double>() && modelZ.isSameSize(modelV));
  clearInternalState();

  std::ifstream inputFileStream = openIFStream(filename, std::ios_base::in | std::ios_base::binary);

  SegmentHeader sh;
  readStructFromFileStream(sh, inputFileStream);

  if (std::strncmp(sh.id.data(), "ZISRAWFILE", sh.id.size() - 1) != 0) {
    throw ZException("incorrect czi file header");
  }
  FileHeader fh;
  readStructFromFileStream(fh, inputFileStream);
  if (fh.updatePending) {
    throw ZException("can not read czi file with pending update");
  }

  std::vector<ZImgInfo> infos;
  detectInfos(infos, inputFileStream, fh);

  if (scene >= infos.size()) {
    throw ZException("invalid scene");
  }

  if (ch >= infos[scene].numChannels) {
    throw ZException("invalid channel");
  }

  ZImgInfo info = infos[scene];
  info.numChannels = 1;

  ZImg img(info);
  double meanV = 0;
  double meanZ = 0;
  if (cm == CorrectionMode::IntensityRangeCorrected || cm == CorrectionMode::ZeroLightPreserved) {
    meanV = parallel_mean(modelV.channelData<double>(0), modelV.channelData<double>(0) + modelV.channelVoxelNumber());
  }
  if (cm == CorrectionMode::ZeroLightPreserved) {
    meanZ = parallel_mean(modelZ.channelData<double>(0), modelZ.channelData<double>(0) + modelZ.channelVoxelNumber());
  }
  for (const auto& tile : m_sceneTiles[scene]) {
    if (tile.ratio == 1_uz && tile.start.c == static_cast<index_t>(ch)) {
      std::optional<ZCziPixelMask> mask;
      ZImg origtile = readCZITile(inputFileStream, tile, &mask);
      ZImg tileImg = origtile.castTo<double>();
      origtile.clear();
      if (tileImg.isSameSize(modelV)) {
        switch (cm) {
          case CorrectionMode::ZeroLightPreserved:
            tileImg = (tileImg - modelZ) / modelV * meanV + meanZ;
            break;
          case CorrectionMode::IntensityRangeCorrected:
            tileImg = (tileImg - modelZ) / modelV * meanV;
            break;
          case CorrectionMode::Direct:
            tileImg = (tileImg - modelZ) / modelV;
            break;
          default:
            throw ZException("invalid correction mode");
            break;
        }
      } else {
        throw ZException("model type or size doesn't match image tile");
      }
      if (mask) {
        tileImg = tileImg.castTo(info.voxelFormat, info.bytesPerVoxel);
      }
      pasteCZI(img, tileImg, ZVoxelCoordinate(tile.start.x, tile.start.y, tile.start.z, 0, tile.start.t), mask);
    }
  }
  return img;
}

bool ZImgZeissCZI::supportRead() const
{
  return true;
}

bool ZImgZeissCZI::supportWrite() const
{
  return false;
}

QString ZImgZeissCZI::shortName() const
{
  return "CZI";
}

QString ZImgZeissCZI::fullName() const
{
  return "Carl Zeiss CZI";
}

QStringList ZImgZeissCZI::extensions() const
{
  QStringList res;
  res << "czi";
  return res;
}

void ZImgZeissCZI::readInfo(const QString& filename,
                            std::vector<ZImgInfo>& infos,
                            std::vector<std::vector<std::shared_ptr<ZImgSubBlock>>>* subBlocks)
{
#ifdef DUMP_CZI_INFO
  logLongString(toString(filename));
#endif
  clearInternalState();

  std::ifstream inputFileStream = openIFStream(filename, std::ios_base::in | std::ios_base::binary);

  SegmentHeader sh;
  readStructFromFileStream(sh, inputFileStream);

  if (std::strncmp(sh.id.data(), "ZISRAWFILE", sh.id.size() - 1) != 0) {
    throw ZException("incorrect czi file header");
  }
  FileHeader fh;
  readStructFromFileStream(fh, inputFileStream);
  if (fh.updatePending) {
    throw ZException("can not read czi file with pending update");
  }

  detectInfos(infos, inputFileStream, fh);

  // Keep a common base level when scenes may be concatenated. The planar
  // tile index cannot describe the other scenes' stacked sub-blocks.
  if (subBlocks && !std::ranges::all_of(m_sceneTiles, hasOnlyPlanarTiles)) {
    createDefaultSubBlocks(filename, infos, subBlocks, FileFormat::ZeissCZI);
  } else if (subBlocks) {
    subBlocks->resize(infos.size());
    for (size_t s = 0; s < infos.size(); ++s) {
      const auto& tiles = m_sceneTiles[s];
      for (auto it = tiles.begin(); it != tiles.end();) {
        const auto next = std::find_if(it, tiles.end(), [&](const CZITile& tile) {
          return planeKey(tile) != planeKey(*it);
        });
        auto plane = std::make_shared<const std::vector<CZITile>>(it, next);
        for (size_t first = 0; first < plane->size();) {
          size_t end = first + 1;
          while (end < plane->size() && footprintKey((*plane)[end]) == footprintKey((*plane)[first]) &&
                 (*plane)[end].start.c != (*plane)[end - 1].start.c) {
            ++end;
          }
          (*subBlocks)[s].push_back(
            std::make_shared<ZImgCZISubBlock>(filename, plane, first, end, infos[s].numChannels));
          first = end;
        }
        it = next;
      }
    }
  }

  for (const auto& info : infos) {
    VLOG(1) << info;
  }
  VLOG(1) << "";
}

void ZImgZeissCZI::readMetadata(const QString& filename, ZImgMetadata& meta, size_t /*scene*/)
{
  ZImgMetatag tag("metadata", toString(filename));
  meta.attachToTopLevel(tag);
}

void ZImgZeissCZI::readThumbnail(const QString& /*filename*/,
                                 ZImgThumbernail& /*thumbnail*/,
                                 const ZImgRegion& /*region*/,
                                 size_t /*scene*/)
{
  // todo
}

void ZImgZeissCZI::readImg(const QString& filename,
                           ZImg& img,
                           const ZImgRegion& region,
                           size_t scene,
                           size_t xRatio,
                           size_t yRatio,
                           size_t zRatio,
                           const ZImgReadOptions& readOptions)
{
  clearInternalState();

  std::ifstream inputFileStream = openIFStream(filename, std::ios_base::in | std::ios_base::binary);

  SegmentHeader sh;
  readStructFromFileStream(sh, inputFileStream);

  if (std::strncmp(sh.id.data(), "ZISRAWFILE", sh.id.size() - 1) != 0) {
    throw ZException("incorrect czi file header");
  }
  FileHeader fh;
  readStructFromFileStream(fh, inputFileStream);
  if (fh.updatePending) {
    throw ZException("can not read czi file with pending update");
  }

  std::vector<ZImgInfo> infos;
  detectInfos(infos, inputFileStream, fh);

  if (scene >= infos.size()) {
    throw ZException("invalid scene");
  }
  ZImgInfo& info = infos[scene];

  if (region.isEmpty() || !region.isValid(info)) {
    throw ZException(fmt::format("Invalid image region. Image info: '{}', region: '{}'", info, region));
  }

  ZImgRegion rgn = region;
  rgn.resolveRegionEnd(info);

  std::set<size_t> pyRatios;
  for (const auto& tile : m_sceneTiles[scene]) {
    CHECK(tile.ratio >= 1);
    pyRatios.insert(tile.ratio);
  }

  CHECK(xRatio >= 1 && yRatio >= 1 && zRatio >= 1);
  size_t readRatio = 0;
  for (auto r : pyRatios) {
    if (r <= xRatio && r <= yRatio) {
      readRatio = r;
    } else {
      break;
    }
  }

  double scale = 1.0 / readRatio;

  if (rgn.containsWholeImg(info)) {
    if (readRatio > 1) {
      info.width = std::ceil(info.width * scale);
      info.height = std::ceil(info.height * scale);
      info.voxelSizeX /= scale;
      info.voxelSizeY /= scale;
    }
    img = ZImg(info);
    for (const auto& tile : m_sceneTiles[scene]) {
      if (tile.ratio == readRatio) {
        std::optional<ZCziPixelMask> mask;
        ZImg tileImg = readCZITile(inputFileStream, tile, &mask);
        ZVoxelCoordinate start = tile.start;
        if (readRatio > 1) {
          start.x = std::round(start.x * scale);
          start.y = std::round(start.y * scale);
        }
        pasteCZI(img, tileImg, start, mask);
      }
      if (tile.ratio > readRatio) {
        break;
      }
    }
  } else {
    ZImgInfo resInfo = rgn.clip(info);
    if (readRatio > 1) {
      resInfo.width = std::ceil(resInfo.width * scale);
      resInfo.height = std::ceil(resInfo.height * scale);
      resInfo.voxelSizeX /= scale;
      resInfo.voxelSizeY /= scale;
    }
    img = ZImg(resInfo);
    // Full-resolution extraction of a unique acquisition footprint is
    // used for restitching. Ambiguous or masked ROIs need normal composition.
    bool extract = readOptions.allowAcquisitionTile && xRatio == 1 && yRatio == 1 && zRatio == 1 &&
                   hasOnlyPlanarTiles(m_sceneTiles[scene]);
    if (extract) {
      std::set<std::tuple<index_t, index_t, index_t>> planes;
      for (const auto& tile : m_sceneTiles[scene]) {
        if (tile.ratio != readRatio) {
          break;
        }
        if (tile.start.x != rgn.start.x || tile.start.y != rgn.start.y || tile.start.x + tile.size.x != rgn.end.x ||
            tile.start.y + tile.size.y != rgn.end.y || tile.start.z < rgn.start.z || tile.start.z >= rgn.end.z ||
            tile.start.t < rgn.start.t || tile.start.t >= rgn.end.t || tile.start.c < rgn.start.c ||
            tile.start.c >= rgn.end.c) {
          continue;
        }
        if (!planes.emplace(tile.start.z, tile.start.t, tile.start.c).second) {
          extract = false;
          break;
        }
        std::optional<ZCziPixelMask> mask;
        auto tileImg = readCZITile(inputFileStream, tile, &mask);
        if (mask || tileImg.numChannels() != 1) {
          extract = false;
          break;
        }
        img.pasteImg(tileImg, tile.start - rgn.start);
      }
      extract = extract && planes.size() == resInfo.depth * resInfo.numChannels * resInfo.numTimes;
      if (!extract && !planes.empty()) {
        img = ZImg(resInfo);
      }
    }
    if (!extract) {
      // Start with the pyramid pixel containing the first requested voxel.
      const auto step = static_cast<index_t>(readRatio);
      auto origin = rgn.start;
      origin.x -= origin.x % step;
      origin.y -= origin.y % step;
      auto end = rgn.end;
      end.x = origin.x + resInfo.sWidth() * step;
      end.y = origin.y + resInfo.sHeight() * step;
      ZBBox<ZVoxelCoordinate> imgBox(origin, end - 1);
      for (const auto& tile : m_sceneTiles[scene]) {
        if (tile.ratio == readRatio) {
          ZBBox<ZVoxelCoordinate> tileBox(tile.start, tile.start + tile.size - 1);
          if (imgBox.conjoint(tileBox)) {
            std::optional<ZCziPixelMask> mask;
            ZImg tileImg = readCZITile(inputFileStream, tile, &mask);
            ZVoxelCoordinate start = tile.start - origin;
            start.x /= step;
            start.y /= step;
            pasteCZI(img, tileImg, start, mask);
          }
        }
        if (tile.ratio > readRatio) {
          break;
        }
      }
    }
  }

  if (readOptions.includeMetadata) {
    ZImgMetatag tag("metadata", toString(filename));
    img.metadataRef().attachToTopLevel(tag);
  }

  if (xRatio != readRatio || yRatio != readRatio || zRatio > 1) {
    img.zoom(1.0 * readRatio / xRatio, 1.0 * readRatio / yRatio, 1.0 / zRatio);
  }
}

void ZImgZeissCZI::clearInternalState()
{
  m_metadataXmlString.clear();
  m_hasVoxelSizeInfo = false;
  m_voxelSizeX = -1;
  m_voxelSizeY = -1;
  m_voxelSizeZ = -1;
  m_hasChannelInfo = false;
  m_channelColors.clear();
  m_channelNames.clear();
  m_channelPixelType.clear();
  m_channelValidBitCount.clear();
  m_hasSceneInfo = false;
  m_sceneCenterX.clear();
  m_sceneCenterY.clear();

  m_channelColorsFromDisplaySettings.clear();
  m_channelNamesFromDisplaySettings.clear();
  m_shouldSeparateChannelsToDifferentScenes = false;

  m_sceneTiles.clear();
  m_sceneStart.clear();
  m_sceneEnd.clear();
}

int64_t ZImgZeissCZI::checkFilename(const QString& filename)
{
  QFileInfo fi(filename);
  if (!fi.exists() || !fi.isFile()) {
    throw ZException("File does not exist");
  }
  int64_t filesize = fi.size();
  if (filesize < 16 + 8 + 8 + 512) {
    throw ZException("Invalid CZI file", ZException::Option::CheckErrno);
  }
  return filesize;
}

void ZImgZeissCZI::readCZIInfo(const std::string& xmlString)
{
  // QXmlStreamReader takes any QIODevice.
  QXmlStreamReader xml(QByteArray::fromRawData(xmlString.data(), xmlString.size()));

  // We'll parse the XML until we reach end of it.
  while (!xml.atEnd() && !xml.hasError()) {
    /* Read next element.*/
    QXmlStreamReader::TokenType token = xml.readNext();
    // If token is just StartDocument, we'll go to next.
    if (token == QXmlStreamReader::StartDocument) {
      continue;
    }
    // If token is StartElement, we'll see if we can read it.
    if (token == QXmlStreamReader::StartElement) {
      if (xml.name() != QString("Metadata")) {
        continue;
      }
      parseMetadata(xml);
      break;
    }
  }
  // Error handling.
  if (xml.hasError()) {
    throw ZException(fmt::format("error parsing czi metadata xml: {}", xml.errorString()));
  }
  xml.clear();
}

void ZImgZeissCZI::parseMetadata(QXmlStreamReader& xml)
{
  CHECK(xml.isStartElement() && xml.name() == QString("Metadata"));

  while (xml.readNextStartElement()) {
    if (xml.name() == QString("Information")) {
      while (xml.readNextStartElement()) {
        if (xml.name() == QString("Image")) {
          while (xml.readNextStartElement()) {
            if (xml.name() == QString("Dimensions")) {
              while (xml.readNextStartElement()) {
                if (xml.name() == QString("Channels")) {
                  while (xml.readNextStartElement()) {
                    if (xml.name() == QString("Channel")) {
                      parseChannel(xml);
                    } else {
                      xml.skipCurrentElement();
                    }
                  }
                } else if (xml.name() == QString("S")) {
                  while (xml.readNextStartElement()) {
                    if (xml.name() == QString("Scenes")) {
                      while (xml.readNextStartElement()) {
                        if (xml.name() == QString("Scene")) {
                          parseScene(xml);
                        } else {
                          xml.skipCurrentElement();
                        }
                      }
                    } else {
                      xml.skipCurrentElement();
                    }
                  }
                } else {
                  xml.skipCurrentElement();
                }
              }
            } else {
              xml.skipCurrentElement();
            }
          }
        } else {
          xml.skipCurrentElement();
        }
      }
    } else if (xml.name() == QString("Scaling")) {
      while (xml.readNextStartElement()) {
        if (xml.name() == QString("Items")) {
          while (xml.readNextStartElement()) {
            if (xml.name() == QString("Distance")) {
              parseDistance(xml);
            } else {
              xml.skipCurrentElement();
            }
          }
        } else {
          xml.skipCurrentElement();
        }
      }
    } else if (xml.name() == QString("DisplaySetting")) {
      while (xml.readNextStartElement()) {
        if (xml.name() == QString("Channels")) {
          while (xml.readNextStartElement()) {
            if (xml.name() == QString("Channel")) {
              parseDisplaySettingChannel(xml);
            } else {
              xml.skipCurrentElement();
            }
          }
        } else {
          xml.skipCurrentElement();
        }
      }
    } else {
      xml.skipCurrentElement();
    }
  }

  if (m_voxelSizeX > 0 && m_voxelSizeY > 0) {
    m_hasVoxelSizeInfo = true;
    m_voxelSizeX *= 1e6;
    m_voxelSizeY *= 1e6;
    m_voxelSizeZ = m_voxelSizeZ <= 0 ? 1 : (m_voxelSizeZ * 1e6);
    // VLOG(1) << m_voxelSizeX << " " << m_voxelSizeY << " " << m_voxelSizeZ;
  }

  if (m_channelColors.size() < m_channelNames.size()) {
    m_channelColors.clear();
  }
  if (m_channelPixelType.size() < m_channelNames.size()) {
    m_channelPixelType.clear();
  }
  if (m_channelValidBitCount.size() < m_channelNames.size()) {
    m_channelValidBitCount.clear();
  }
  if (m_channelColorsFromDisplaySettings.size() < m_channelNamesFromDisplaySettings.size()) {
    m_channelColorsFromDisplaySettings.clear();
  }

  if (m_channelNamesFromDisplaySettings.size() == m_channelNames.size()) {
    for (size_t i = 0; i < m_channelNames.size(); ++i) {
      if (m_channelNames[i].empty()) {
        m_channelNames[i] = m_channelNamesFromDisplaySettings[i];
      }
    }
    if (m_channelColors.empty() && !m_channelColorsFromDisplaySettings.empty()) {
      m_channelColors = m_channelColorsFromDisplaySettings;
    }
  }
  //  for (size_t i=0; i<channelNames.size(); ++i) {
  //    LOG(INFO) << channelNames[i] << " " << channelIs12Bit[i] << " " << channelPixelType[i];
  //  }
  // channels have different data types
  for (size_t i = 1; i < m_channelPixelType.size(); ++i) {
    if (m_channelPixelType[i] != m_channelPixelType[0]) {
      m_shouldSeparateChannelsToDifferentScenes = true;
      break;
    }
  }
  // more than 1 channel and each channel contains BGR image
  if (!m_shouldSeparateChannelsToDifferentScenes && m_channelPixelType.size() > 1 &&
      pixelTypeIsBGR(m_channelPixelType[0])) {
    m_shouldSeparateChannelsToDifferentScenes = true;
  }

  if (!m_channelNames.empty()) {
    m_hasChannelInfo = true;
  }

  if (!m_sceneCenterX.empty() && m_sceneCenterX.size() == m_sceneCenterY.size()) {
    m_hasSceneInfo = true;
  }
}

void ZImgZeissCZI::parseChannel(QXmlStreamReader& xml)
{
  QString name;
  bool hasColor = false;
  col4 col;
  bool hasPixelType = false;
  int pixelType = -1;
  bool hasBC = false;
  int bc = 0;

  QXmlStreamAttributes attributes = xml.attributes();
  if (attributes.hasAttribute("Name")) {
    name = attributes.value("Name").toString();
  }

  bool ok;
  while (xml.readNextStartElement()) {
    if (xml.name() == QString("Color")) {
      QString colorStr = xml.readElementText();
      if (colorStr.startsWith("#")) {
        colorStr = colorStr.mid(1);
      }
      if (colorStr.size() == 8) {
        colorStr = colorStr.mid(2);
      }
      if (colorStr.size() == 6) {
        int32_t color = colorStr.toInt(&ok, 16);
        if (ok) {
          col = std::bit_cast<col4>(color);
          col.a = 255;
          std::swap(col.r, col.b);
          hasColor = true;
        } else {
          LOG(WARNING) << "can not parse czi channel color " << colorStr;
        }
      }
    } else if (xml.name() == QString("PixelType")) {
      QString pixelTypeStr = xml.readElementText();
      if (pixelTypeStr.isEmpty()) {
        throw ZException("Can not parse czi channel pixel type");
      } else if (pixelTypeStr.compare("Gray8", Qt::CaseInsensitive) == 0) {
        pixelType = 0;
      } else if (pixelTypeStr.compare("Gray16", Qt::CaseInsensitive) == 0) {
        pixelType = 1;
      } else if (pixelTypeStr.compare("Gray32Float", Qt::CaseInsensitive) == 0) {
        pixelType = 2;
      } else if (pixelTypeStr.compare("Bgr24", Qt::CaseInsensitive) == 0) {
        pixelType = 3;
      } else if (pixelTypeStr.compare("Bgr48", Qt::CaseInsensitive) == 0) {
        pixelType = 4;
      } else if (pixelTypeStr.compare("Bgr96Float", Qt::CaseInsensitive) == 0) {
        pixelType = 8;
      } else if (pixelTypeStr.compare("Bgra32", Qt::CaseInsensitive) == 0) {
        pixelType = 9;
      } else if (pixelTypeStr.compare("Gray64ComplexFloat", Qt::CaseInsensitive) == 0) {
        pixelType = 10;
      } else if (pixelTypeStr.compare("Gray192ComplexFloat", Qt::CaseInsensitive) == 0) {
        pixelType = 11;
      } else if (pixelTypeStr.compare("Gray32", Qt::CaseInsensitive) == 0) {
        pixelType = 12;
      } else if (pixelTypeStr.compare("Gray64", Qt::CaseInsensitive) == 0) {
        pixelType = 13;
      } else {
        throw ZException(fmt::format("Not supported czi pixel type: {}", pixelTypeStr));
      }
      hasPixelType = true;
    } else if (xml.name() == QString("ComponentBitCount")) {
      bc = xml.readElementText().toInt(&ok);
      if (!ok) {
        throw ZException("Can not parse czi bit count");
      }
      hasBC = true;
    } else {
      xml.skipCurrentElement();
    }
  }

  m_channelNames.push_back(name.toStdString());
  if (hasBC) {
    m_channelValidBitCount.push_back(bc);
  }
  if (hasPixelType) {
    m_channelPixelType.push_back(pixelType);
  }
  if (hasColor) {
    m_channelColors.push_back(col);
  }
}

void ZImgZeissCZI::parseScene(QXmlStreamReader& xml)
{
  bool ok;
  while (xml.readNextStartElement()) {
    if (xml.name() == QString("CenterPosition")) {
      QString centerPositionStr = xml.readElementText();
      QStringList nums = centerPositionStr.split(",");
      if (nums.size() != 2) {
        return;
      }
      double sceneCenterX = nums[0].toDouble(&ok);
      if (!ok) {
        return;
      }
      double sceneCenterY = nums[1].toDouble(&ok);
      if (!ok) {
        return;
      }
      m_sceneCenterX.push_back(sceneCenterX);
      m_sceneCenterY.push_back(sceneCenterY);
    } else {
      xml.skipCurrentElement();
    }
  }
}

void ZImgZeissCZI::parseDistance(QXmlStreamReader& xml)
{
  QXmlStreamAttributes attributes = xml.attributes();
  if (attributes.hasAttribute("Id")) {
    bool ok;
    if (attributes.value("Id").toString() == "X") {
      while (xml.readNextStartElement()) {
        if (xml.name() == QString("Value")) {
          m_voxelSizeX = xml.readElementText().toDouble(&ok);
          if (!ok) {
            throw ZException("Can not parse Distance X");
          }
        } else {
          xml.skipCurrentElement();
        }
      }
    } else if (attributes.value("Id").toString() == "Y") {
      while (xml.readNextStartElement()) {
        if (xml.name() == QString("Value")) {
          m_voxelSizeY = xml.readElementText().toDouble(&ok);
          if (!ok) {
            throw ZException("Can not parse Distance Y");
          }
        } else {
          xml.skipCurrentElement();
        }
      }
    } else if (attributes.value("Id").toString() == "Z") {
      while (xml.readNextStartElement()) {
        if (xml.name() == QString("Value")) {
          m_voxelSizeZ = xml.readElementText().toDouble(&ok);
          if (!ok) {
            throw ZException("Can not parse Distance Z");
          }
        } else {
          xml.skipCurrentElement();
        }
      }
    } else {
      xml.skipCurrentElement();
    }
  } else {
    throw ZException("missing items id attribute");
  }
}

void ZImgZeissCZI::parseDisplaySettingChannel(QXmlStreamReader& xml)
{
  QString name;
  bool hasColor = false;
  col4 col;

  QXmlStreamAttributes attributes = xml.attributes();
  if (attributes.hasAttribute("Name")) {
    name = attributes.value("Name").toString();
  }

  bool ok;
  while (xml.readNextStartElement()) {
    if (xml.name() == QString("Color")) {
      QString colorStr = xml.readElementText();
      if (colorStr.startsWith("#")) {
        colorStr = colorStr.mid(1);
      }
      if (colorStr.size() == 8) {
        colorStr = colorStr.mid(2);
      }
      if (colorStr.size() == 6) {
        int32_t color = colorStr.toInt(&ok, 16);
        if (ok) {
          col = std::bit_cast<col4>(color);
          col.a = 255;
          std::swap(col.r, col.b);
          hasColor = true;
        } else {
          LOG(WARNING) << "can not parse czi channel color " << colorStr;
        }
      }
    } else {
      xml.skipCurrentElement();
    }
  }

  m_channelNamesFromDisplaySettings.push_back(name.toStdString());
  if (hasColor) {
    m_channelColorsFromDisplaySettings.push_back(col);
  }
}

void ZImgZeissCZI::detectInfos(std::vector<ZImgInfo>& infos, std::ifstream& inputFileStream, FileHeader& fh)
{
  SegmentHeader sh;
  inputFileStream.seekg(fh.metaDataPosition);
  readStructFromFileStream(sh, inputFileStream);

  if (std::strncmp(sh.id.data(), "ZISRAWMETADATA", sh.id.size() - 1) == 0) {
    MetaDataSegment md;
    readStructFromFileStream(md, inputFileStream);
    std::vector<char> xmlBuffer(md.xmlSize);
    readStream(inputFileStream, xmlBuffer.data(), md.xmlSize);
    m_metadataXmlString = std::string(xmlBuffer.data(), md.xmlSize);

    readCZIInfo(m_metadataXmlString);
    VLOG(1) << m_metadataXmlString;
  } else {
    LOG(WARNING) << "no metadata in czi file";
  }

  inputFileStream.seekg(fh.directoryPosition);
  readStructFromFileStream(sh, inputFileStream);

  if (std::strncmp(sh.id.data(), "ZISRAWDIRECTORY", sh.id.size() - 1) != 0) {
    throw ZException("empty czi file");
  }
  subBlockDirectorySegment sd;
  readStructFromFileStream(sd, inputFileStream);
  if (sd.entryCount <= 0) {
    throw ZException("no data block in czi");
  }

  std::vector<CZITile> allTiles;
  std::map<int32_t, int32_t> chPixelType;
  int32_t idx = 0;
  while (idx < sd.entryCount) {
    CZITile tile;
    DirectoryEntryDV de;
    readStructFromFileStream(de, inputFileStream);
    std::vector<DimensionEntryDV1> dimensionEntries(de.dimensionCount);
    for (auto& dimE : dimensionEntries) {
      readStructFromFileStream(dimE, inputFileStream);
    }
    tile.compression = de.compression;
    tile.filePosition = de.filePosition;
    tile.pixelType = de.pixelType;
    if (de.pyramidType == 0) {
      tile.ratio = 1;
    }
    bool tileValid = true;
    for (auto& dimE : dimensionEntries) {
      QString dimStr = QString::fromUtf8(dimE.dimension.data(), 4);
      dimStr = dimStr.trimmed();
      dimStr.remove(QChar::Null);
      if (dimStr == "M") {
        // M enumerates sub-blocks, it is not a stored voxel dimension.
        if (dimE.start != std::numeric_limits<int32_t>::min() && dimE.start != std::numeric_limits<int32_t>::max()) {
          tile.mIndex = dimE.start;
        }
        continue;
      }
      if (dimE.size <= 0 || dimE.storedSize <= 0) {
        tileValid = false;
        break;
      }
      if (dimStr == "X") {
        tile.start.x = dimE.start;
        tile.size.x = dimE.size;
        if (de.pyramidType != 0) {
          size_t l = std::round(double(dimE.size) / dimE.storedSize);
          if (l < 2) {
            tileValid = false;
            break;
          }
          if (tile.ratio > 1_uz && tile.ratio != l) {
            throw ZException("level does not match");
          } else {
            tile.ratio = l;
          }
        } else if (dimE.storedSize != dimE.size) {
          tileValid = false;
          break;
        }
        tile.storedSize.x = dimE.storedSize;
        tile.dimensionOrder.push_back('X');
      } else if (dimStr == "Y") {
        tile.start.y = dimE.start;
        tile.size.y = dimE.size;
        if (de.pyramidType != 0) {
          size_t l = std::round(double(dimE.size) / dimE.storedSize);
          if (l < 2) {
            tileValid = false;
            break;
          }
          if (tile.ratio > 1_uz && tile.ratio != l) {
            throw ZException("level does not match");
          } else {
            tile.ratio = l;
          }
        } else if (dimE.storedSize != dimE.size) {
          tileValid = false;
          break;
        }
        tile.storedSize.y = dimE.storedSize;
        tile.dimensionOrder.push_back('Y');
      } else if (dimStr == "C") {
        tile.start.c = dimE.start;
        tile.size.c = dimE.size;
        tile.sceneIdx[5] = dimE.start;
        // check data type of each tile
        auto it = chPixelType.find(tile.start.c);
        if (it == chPixelType.end()) {
          chPixelType[tile.start.c] = tile.pixelType;
        } else if (it->second != tile.pixelType) {
          throw ZException("inconsistent czi channel pixel type");
        }

        tile.storedSize.c = dimE.storedSize;
        tile.dimensionOrder.push_back('C');
      } else if (dimStr == "Z") {
        tile.start.z = dimE.start;
        tile.size.z = dimE.size;
        tile.storedSize.z = dimE.storedSize;
        tile.dimensionOrder.push_back('Z');
      } else if (dimStr == "T") {
        tile.start.t = dimE.start;
        tile.size.t = dimE.size;
        tile.storedSize.t = dimE.storedSize;
        tile.dimensionOrder.push_back('T');
      } else if (dimStr == "R") { // V, H, I, S, R, C
        if (dimE.size != 1) {
          throw ZException("multiple rotations in one tile");
        }
        tile.sceneIdx[4] = dimE.start;
      } else if (dimStr == "S") { // V, H, I, S, R, C
        if (dimE.size != 1) {
          throw ZException("multiple scenes in one tile");
        }
        tile.sceneIdx[3] = dimE.start;
      } else if (dimStr == "I") { // V, H, I, S, R, C
        if (dimE.size != 1) {
          throw ZException("multiple illuminations in one tile");
        }
        tile.sceneIdx[2] = dimE.start;
      } else if (dimStr == "H") { // V, H, I, S, R, C
        if (dimE.size != 1) {
          throw ZException("multiple phases in one tile");
        }
        tile.sceneIdx[1] = dimE.start;
      } else if (dimStr == "V") { // V, H, I, S, R, C
        if (dimE.size != 1) {
          throw ZException("multiple views in one tile");
        }
        tile.sceneIdx[0] = dimE.start;
      }
    }

    if (tileValid) {
      // fix dimension order
      if (!tile.dimensionOrder.contains('T')) {
        tile.dimensionOrder.push_back('T');
      }
      if (!tile.dimensionOrder.contains('C')) {
        tile.dimensionOrder.push_back('C');
      }
      if (!tile.dimensionOrder.contains('Z')) {
        tile.dimensionOrder.push_back('Z');
      }
      if (!tile.dimensionOrder.contains('Y')) { // unlikely
        if (tile.dimensionOrder[0] == 'X') {
          tile.dimensionOrder.insert(1, 'Y');
        } else {
          tile.dimensionOrder.push_front('Y');
        }
      }
      if (!tile.dimensionOrder.contains('X')) { // unlikely
        tile.dimensionOrder.push_front('X');
      }

      allTiles.push_back(tile);
    }

    ++idx;
  }

  // we need to check again whether we can merge channels to a single image
  if (!m_shouldSeparateChannelsToDifferentScenes && chPixelType.size() > 1) {
    auto it = chPixelType.cbegin();
    int32_t pixelType = it->second;
    for (++it; it != chPixelType.cend(); ++it) {
      if (pixelType != it->second) {
        m_shouldSeparateChannelsToDifferentScenes = true;
        break;
      }
    }
  }
  // if we have more than 1 channel and each channel has multiple channel image, then we still need to separate channels
  // to scenes
  if (!m_shouldSeparateChannelsToDifferentScenes && chPixelType.size() > 1 &&
      pixelTypeIsBGR(chPixelType.cbegin()->second)) {
    m_shouldSeparateChannelsToDifferentScenes = true;
  }

  std::map<std::array<int32_t, 6>, std::vector<CZITile>> sceneIdxToTiles;
  for (auto& tile : allTiles) {
    if (!m_shouldSeparateChannelsToDifferentScenes) { // remove channel info from scene idx
      tile.sceneIdx[5] = 0;
    } else { // split channels to different scenes
      CHECK(tile.size.c == 1);
      tile.start.c = 0;
    }
    sceneIdxToTiles[tile.sceneIdx].push_back(tile);
  }

  int32_t channelStart = std::numeric_limits<int32_t>::max();
  if (m_shouldSeparateChannelsToDifferentScenes &&
      m_hasChannelInfo) { // find channel start to know how to map info from metadata to different scenes
    for (const auto& [sceneIdx, tiles] : sceneIdxToTiles) {
      channelStart = std::min(channelStart, sceneIdx.at(5));
    }
  }

  for (const auto& [sceneIdx, tiles] : sceneIdxToTiles) {
    ZVoxelCoordinate start(ZVoxelCoordinate::Init::Maximum);
    ZVoxelCoordinate end(ZVoxelCoordinate::Init::Minimum);

    for (const auto& tile : tiles) {
      if (tile.ratio != 1_uz) {
        continue;
      }
      start = min(start, tile.start);
      end = max(end, tile.start + tile.size);
    }

    for (size_t i = 0; i < start.size(); ++i) {
      if (start[i] == std::numeric_limits<int32_t>::max()) {
        start[i] = 0;
        end[i] = 1;
      }
    }

    ZImgInfo info;
    info.width = end.x - start.x;
    info.height = end.y - start.y;
    info.depth = end.z - start.z;
    info.numChannels = end.c - start.c;
    info.numTimes = end.t - start.t;

    if (m_hasVoxelSizeInfo) {
      info.voxelSizeX = m_voxelSizeX;
      info.voxelSizeY = m_voxelSizeY;
      info.voxelSizeZ = m_voxelSizeZ;
      info.voxelSizeUnit = VoxelSizeUnit::um;
    }

    int pixelType = tiles.at(0).pixelType;
    switch (pixelType) {
      case 0:
        info.bytesPerVoxel = 1;
        info.voxelFormat = VoxelFormat::Unsigned;
        break;
      case 1:
        info.bytesPerVoxel = 2;
        info.voxelFormat = VoxelFormat::Unsigned;
        break;
      case 2:
        info.bytesPerVoxel = 4;
        info.voxelFormat = VoxelFormat::Float;
        break;
      case 3:
        CHECK(info.numChannels == 1);
        info.numChannels = 3;
        info.bytesPerVoxel = 1;
        info.voxelFormat = VoxelFormat::Unsigned;
        break;
      case 4:
        CHECK(info.numChannels == 1);
        info.numChannels = 3;
        info.bytesPerVoxel = 2;
        info.voxelFormat = VoxelFormat::Unsigned;
        break;
      case 8:
        CHECK(info.numChannels == 1);
        info.numChannels = 3;
        info.bytesPerVoxel = 4;
        info.voxelFormat = VoxelFormat::Float;
        break;
      case 9:
        CHECK(info.numChannels == 1);
        info.numChannels = 4;
        info.lastChannelIsAlphaChannel = true;
        info.bytesPerVoxel = 1;
        info.voxelFormat = VoxelFormat::Unsigned;
        break;
      case 10:
        throw ZException("complex gray64 image not supported");
        break;
      case 11:
        throw ZException("complex bgr192 image not supported");
        break;
      case 12:
        info.bytesPerVoxel = 4;
        info.voxelFormat = VoxelFormat::Unsigned;
        break;
      case 13:
        info.bytesPerVoxel = 8;
        info.voxelFormat = VoxelFormat::Float;
        break;
      default:
        throw ZException("Wrong Pixel Type");
        break;
    }

    if (m_hasChannelInfo) {
      if (m_channelNames.size() == info.numChannels) {
        info.channelNames = m_channelNames;
      } else if (m_channelNames.size() > info.numChannels &&
                 info.numChannels == 1) { // channels are separated to different scenes
        CHECK(m_shouldSeparateChannelsToDifferentScenes);
        auto chIdx = sceneIdx.at(5) - channelStart;
        CHECK(chIdx >= 0);
        if (chIdx >= static_cast<int32_t>(m_channelNames.size())) {
          throw ZException("channel number does not match metadata");
        }
        info.channelNames.push_back(m_channelNames[chIdx]);
      }

      if (m_channelColors.size() == info.numChannels) {
        info.channelColors = m_channelColors;
      } else if (m_channelColors.size() > info.numChannels &&
                 info.numChannels == 1) { // channels are separated to different scenes
        CHECK(m_shouldSeparateChannelsToDifferentScenes);
        auto chIdx = sceneIdx.at(5) - channelStart;
        CHECK(chIdx >= 0);
        if (chIdx >= static_cast<int32_t>(m_channelColors.size())) {
          throw ZException("channel number does not match metadata");
        }
        info.channelColors.push_back(m_channelColors[chIdx]);
      }

      if (info.bytesPerVoxel == 2 && info.voxelFormat == VoxelFormat::Unsigned) {
        if (m_channelValidBitCount.size() == 1 || m_channelValidBitCount.size() == info.numChannels) {
          // set 12bit flag if all channels are 12 bit
          info.validBitCount = m_channelValidBitCount[0];
          for (size_t iidx = 1; iidx < m_channelValidBitCount.size(); ++iidx) {
            info.validBitCount = std::max(info.validBitCount, m_channelValidBitCount[iidx]);
          }
        } else if (m_channelValidBitCount.size() > info.numChannels &&
                   info.numChannels == 1) { // channels are separated to different scenes
          CHECK(m_shouldSeparateChannelsToDifferentScenes);
          auto chIdx = sceneIdx.at(5) - channelStart;
          CHECK(chIdx >= 0);
          if (chIdx >= static_cast<int32_t>(m_channelValidBitCount.size())) {
            throw ZException("channel number does not match metadata");
          }
          info.validBitCount = m_channelValidBitCount[chIdx];
        }
      }
    }

    info.createDefaultDescriptions();
    infos.push_back(info);

    m_sceneStart.push_back(start);
    m_sceneEnd.push_back(end);
    m_sceneTiles.emplace_back();
    for (CZITile tile : tiles) {
      for (size_t i = 0; i < tile.start.size(); ++i) {
        if (tile.start[i] == std::numeric_limits<int32_t>::max()) {
          tile.start[i] = 0;
          tile.size[i] = 1;
        }
      }
      tile.start -= start;
      if (tile.ratio > 1) {
        // Align once in scene space. A cropped read must use the same
        // decoded pixel bounds as a full read, even at half-pixel origins.
        const auto step = static_cast<index_t>(tile.ratio);
        tile.start.x = std::llround(double(tile.start.x) / step) * step;
        tile.start.y = std::llround(double(tile.start.y) / step) * step;
        tile.size.x = tile.storedSize.x * step;
        tile.size.y = tile.storedSize.y * step;
      }
      if (pixelTypeIsBGR(tile.pixelType)) {
        // Packed BGR occupies one stored component group, but a logical
        // channel crop can intersect any of its decoded RGB(A) channels.
        tile.size.c = tile.pixelType == 9 ? 4 : 3;
      }
      m_sceneTiles.back().push_back(std::move(tile));
    }
    removeIncompleteOverviews(m_sceneTiles.back());
    // Like libCZI's scaling accessor, use M only at native resolution.
    // Stable ties preserve directory order, including unindexed tiles.
    // Only planar tiles can be grouped by starting T and Z. Stacks can
    // overlap on later planes and must retain priority across starts.
    const auto compare = [groupPlanes = hasOnlyPlanarTiles(m_sceneTiles.back())](const CZITile& a, const CZITile& b) {
      if (a.ratio != b.ratio) {
        return a.ratio < b.ratio;
      }
      if (groupPlanes && planeKey(a) != planeKey(b)) {
        return planeKey(a) < planeKey(b);
      }
      return a.ratio == 1 && a.mIndex < b.mIndex;
    };
    std::stable_sort(m_sceneTiles.back().begin(), m_sceneTiles.back().end(), compare);

#ifdef DUMP_CZI_INFO
    for (size_t j = 0; j < 20; ++j) {
      LOG(INFO) << "";
    }
    for (const auto& tile : m_sceneTiles.back()) {
      LOG(INFO) << tile.ratio << " " << tile.start << " " << tile.size << " " << tile.storedSize;
    }
#endif
  }

  if (m_hasSceneInfo) {
    if (m_sceneCenterX.size() == infos.size()) {
      for (size_t i = 0; i < infos.size(); ++i) {
        infos[i].position.push_back(m_sceneCenterX[i]);
        infos[i].position.push_back(m_sceneCenterY[i]);
      }
    }
  }
}

std::string ZImgZeissCZI::toString(const QString& filename)
{
  int64_t filesize = checkFilename(filename);

  std::ifstream inputFileStream = openIFStream(filename, std::ios_base::in | std::ios_base::binary);

  std::string str("\n");
  dumpCZIStream(inputFileStream, filesize, 0, str, 0);
  return str;
}

void ZImgZeissCZI::dumpCZIStream(std::ifstream& inputFileStream,
                                 int64_t filesize,
                                 int64_t offset,
                                 std::string& str,
                                 index_t indent)
{
  int64_t nextSegPos = offset;
  do {
    inputFileStream.seekg(nextSegPos);
    SegmentHeader sh;
    readStructFromFileStream(sh, inputFileStream);
    dumpSegmentInfo(sh, inputFileStream, str, indent);
    nextSegPos += compactSize<SegmentHeader>() + sh.allocatedSize;
  } while (nextSegPos - offset < filesize - 1);
}

void ZImgZeissCZI::dumpSegmentInfo(const SegmentHeader& sh,
                                   std::ifstream& inputFileStream,
                                   std::string& str,
                                   index_t indent)
{
  if (std::strncmp(sh.id.data(), "ZISRAWFILE", sh.id.size() - 1) == 0) {
    dumpFileHeaderSegment(inputFileStream, str, indent);
  } else if (std::strncmp(sh.id.data(), "ZISRAWDIRECTORY", sh.id.size() - 1) == 0) {
    dumpSubBlockDirectory(inputFileStream, str, indent);
  } else if (std::strncmp(sh.id.data(), "ZISRAWSUBBLOCK", sh.id.size() - 1) == 0) {
    dumpSubBlockSegment(inputFileStream, str, indent);
  } else if (std::strncmp(sh.id.data(), "ZISRAWMETADATA", sh.id.size() - 1) == 0) {
    dumpMetadataSegment(inputFileStream, str, indent);
  } else if (std::strncmp(sh.id.data(), "ZISRAWATTACH", sh.id.size() - 1) == 0) {
    dumpAttachmentSegment(inputFileStream, str, indent);
  } else if (std::strncmp(sh.id.data(), "ZISRAWATTDIR", sh.id.size() - 1) == 0) {
    dumpAttachmentDirectory(inputFileStream, str, indent);
  } else if (std::strncmp(sh.id.data(), "DELETED", sh.id.size() - 1) == 0) {
    std::string ind(indent, ' ');
    fmt::format_to(std::back_inserter(str), "{}Deleted Segment\n\n", ind);
  } else {
    throw ZException("Invalid Segment ID");
  }
}

void ZImgZeissCZI::dumpFileHeaderSegment(std::ifstream& inputFileStream, std::string& str, index_t indent)
{
  std::string ind(indent, ' ');
  FileHeader fh;
  readStructFromFileStream(fh, inputFileStream);
  fmt::format_to(std::back_inserter(str), "{}FileHeaderSegment\n", ind);
  fmt::format_to(std::back_inserter(str), "{}Major: {}\n", ind, fh.major);
  fmt::format_to(std::back_inserter(str), "{}Minor: {}\n", ind, fh.minor);
  fmt::format_to(std::back_inserter(str), "{}PrimaryFileGuid: {}\n", ind, boost::uuids::to_string(fh.primaryFileGuid));
  fmt::format_to(std::back_inserter(str), "{}FileGuid: {}\n", ind, boost::uuids::to_string(fh.fileGuid));
  fmt::format_to(std::back_inserter(str), "{}FilePart: {}\n", ind, fh.filePart);
  fmt::format_to(std::back_inserter(str), "{}DirectoryPosition: {}\n", ind, fh.directoryPosition);
  fmt::format_to(std::back_inserter(str), "{}MetadataPosition: {}\n", ind, fh.metaDataPosition);
  fmt::format_to(std::back_inserter(str), "{}UpdatePending: {}\n", ind, fh.updatePending > 0);
  fmt::format_to(std::back_inserter(str), "{}AttachmentDirectoryPosition: {}\n", ind, fh.attachmentDirectoryPosition);

  str += "\n";
}

void ZImgZeissCZI::dumpMetadataSegment(std::ifstream& inputFileStream, std::string& str, index_t indent)
{
  std::string ind(indent, ' ');
  MetaDataSegment md;
  readStructFromFileStream(md, inputFileStream);
  fmt::format_to(std::back_inserter(str), "{}MetadataSegment\n", ind);
  fmt::format_to(std::back_inserter(str), "{}XmlSize: {}\n", ind, md.xmlSize);
  fmt::format_to(std::back_inserter(str), "{}AttachmentSize: {}\n", ind, md.attachmentSize);
  std::vector<char> xmlBuffer(md.xmlSize);
  readStream(inputFileStream, xmlBuffer.data(), md.xmlSize);
  fmt::format_to(std::back_inserter(str), "{}XML: {}\n", ind, std::string_view(xmlBuffer.data(), md.xmlSize));

  str += "\n";
}

void ZImgZeissCZI::dumpSubBlockSegment(std::ifstream& inputFileStream, std::string& str, index_t indent)
{
  std::string ind(indent, ' ');
  SubBlockSegment sb;
  readStructFromFileStream(sb, inputFileStream);
  fmt::format_to(std::back_inserter(str), "{}SubBlockSegment\n", ind);
  fmt::format_to(std::back_inserter(str), "{}MetadataSize: {}\n", ind, sb.metaDataSize);
  fmt::format_to(std::back_inserter(str), "{}AttachmentSize: {}\n", ind, sb.attachmentSize);
  fmt::format_to(std::back_inserter(str), "{}DataSize: {}\n", ind, sb.dataSize);
  std::vector<DimensionEntryDV1> dimensionEntries(sb.directoryEntry.dimensionCount);
  for (auto& dimE : dimensionEntries) {
    readStructFromFileStream(dimE, inputFileStream);
  }
  dumpDirectoryEntry(sb.directoryEntry, str, indent);
  for (auto& dimensionEntrie : dimensionEntries) {
    dumpDimensionEntry(dimensionEntrie, str, indent);
  }
  index_t directoryEntrySize =
    compactSize<DirectoryEntryDV>() + compactSize<DimensionEntryDV1>() * sb.directoryEntry.dimensionCount;
  auto fill = std::max(0_z, 256 - directoryEntrySize - 16);
  if (fill > 0) {
    inputFileStream.seekg(fill, std::ios_base::cur);
  }
  std::vector<char> xmlBuffer(sb.metaDataSize);
  readStream(inputFileStream, xmlBuffer.data(), sb.metaDataSize);
  fmt::format_to(std::back_inserter(str), "{}Metadata: {}\n", ind, std::string_view(xmlBuffer.data(), sb.metaDataSize));
  // followed by data and attachment

  //  QString filename = "~/Downloads/czi_tile_dump_2.tif";
  //  if (!QFile::exists(filename)) {
  //    std::vector<uint8_t> fileBuf(sb.dataSize);
  //    readStream(inputFileStream, fileBuf.data(), sb.dataSize);
  //    ZImgInfo info;
  //    m_jxrReader.readInfo(fileBuf.data(), fileBuf.size(), info);
  //    ZImg img(info);
  //    m_jxrReader.readImg(fileBuf.data(), fileBuf.size(), img.channelData<uint8_t>(0));
  //    img.save(filename);
  //  }

  str += "\n";
}

void ZImgZeissCZI::dumpDirectoryEntry(const DirectoryEntryDV& de, std::string& str, index_t indent)
{
  std::string ind(indent, ' ');
  fmt::format_to(std::back_inserter(str), "{}SchemaType: {}{}\n", ind, de.schemaType[0], de.schemaType[1]);
  if (de.schemaType[0] != 'D' || de.schemaType[1] != 'V') {
    fmt::format_to(std::back_inserter(str), "{}Not Supported Directory Entry Schema Type\n", ind);
    return;
  }
  std::string_view pixelTypeStr;
  switch (de.pixelType) {
    case 0:
      pixelTypeStr = "Gray8";
      break;
    case 1:
      pixelTypeStr = "Gray16";
      break;
    case 2:
      pixelTypeStr = "Gray32Float";
      break;
    case 3:
      pixelTypeStr = "Bgr24";
      break;
    case 4:
      pixelTypeStr = "Bgr48";
      break;
    case 8:
      pixelTypeStr = "Bgr96Float";
      break;
    case 9:
      pixelTypeStr = "Bgra32";
      break;
    case 10:
      pixelTypeStr = "Gray64ComplexFloat";
      break;
    case 11:
      pixelTypeStr = "Bgr192ComplexFloat";
      break;
    case 12:
      pixelTypeStr = "Gray32 (32 Bit integer)";
      break;
    case 13:
      pixelTypeStr = "Gray64 (Double precision floating point)";
      break;
    default:
      pixelTypeStr = "Unknown";
      throw ZException("Unknown Pixel Type");
      break;
  }
  fmt::format_to(std::back_inserter(str), "{}PixelType: {}\n", ind, pixelTypeStr);
  fmt::format_to(std::back_inserter(str), "{}FilePosition: {}\n", ind, de.filePosition);
  fmt::format_to(std::back_inserter(str), "{}FilePart: {}\n", ind, de.filePart);
  std::string_view compressionStr;
  switch (de.compression) {
    case 0:
      compressionStr = "Uncompressed";
      break;
    case 2:
      compressionStr = "LZW";
      break;
    case 1:
      compressionStr = "JpgFile";
      break;
    case 4:
      compressionStr = "JpegXrFile";
      break;
  }
  if (compressionStr.empty()) {
    fmt::format_to(std::back_inserter(str), "{}Compression: Unknown ({})\n", ind, de.compression);
  } else {
    fmt::format_to(std::back_inserter(str), "{}Compression: {}\n", ind, compressionStr);
  }
  std::string_view pyramidTypeStr;
  switch (de.pyramidType) {
    case 0:
      pyramidTypeStr = "None";
      break;
    case 1:
      pyramidTypeStr = "SingleSubblock";
      break;
    case 2:
      pyramidTypeStr = "Multisubblock";
      break;
  }
  if (pyramidTypeStr.empty()) {
    fmt::format_to(std::back_inserter(str), "{}PyramidType: Unknown ({})\n", ind, de.pyramidType);
  } else {
    fmt::format_to(std::back_inserter(str), "{}PyramidType: {}\n", ind, pyramidTypeStr);
  }
  fmt::format_to(std::back_inserter(str), "{}DimensionCount: {}\n", ind, de.dimensionCount);
}

void ZImgZeissCZI::dumpDimensionEntry(const DimensionEntryDV1& de, std::string& str, index_t indent)
{
  std::string ind(indent, ' ');
  fmt::format_to(std::back_inserter(str),
                 "{}Dimension: {}; Start: {}; Size: {}; StartCoordinate: {}; StoredSize: {}\n",
                 ind,
                 de.dimension.data(),
                 de.start,
                 de.size,
                 de.startCoordinate,
                 de.storedSize);
}

void ZImgZeissCZI::dumpSubBlockDirectory(std::ifstream& inputFileStream, std::string& str, index_t indent)
{
  std::string ind(indent, ' ');
  subBlockDirectorySegment sd;
  readStructFromFileStream(sd, inputFileStream);
  fmt::format_to(std::back_inserter(str), "{}SubBlockDirectorySegment\n", ind);
  fmt::format_to(std::back_inserter(str), "{}EntryCount: {}\n", ind, sd.entryCount);

  int32_t idx = 0;
  while (idx < sd.entryCount) {
    fmt::format_to(std::back_inserter(str), "{}Entry {}:\n", ind, idx);
    DirectoryEntryDV de;
    readStructFromFileStream(de, inputFileStream);
    std::vector<DimensionEntryDV1> dimensionEntries(de.dimensionCount);
    for (auto& dimE : dimensionEntries) {
      readStructFromFileStream(dimE, inputFileStream);
    }
    dumpDirectoryEntry(de, str, indent);
    for (auto& dimensionEntry : dimensionEntries) {
      dumpDimensionEntry(dimensionEntry, str, indent);
    }
    ++idx;
  }

  str += "\n";
}

void ZImgZeissCZI::dumpAttachmentSegment(std::ifstream& inputFileStream, std::string& str, index_t indent)
{
  std::string ind(indent, ' ');
  AttachmentSegment as;
  readStructFromFileStream(as, inputFileStream);
  fmt::format_to(std::back_inserter(str), "{}AttachmentSegment\n", ind);
  fmt::format_to(std::back_inserter(str), "{}DataSize: {}\n", ind, as.dataSize);
  dumpAttachmentEntry(as.attachmentEntry, str, indent);
  if (std::strncmp(as.attachmentEntry.name.data(), "Experiment", as.attachmentEntry.name.size()) == 0 ||
      std::strncmp(as.attachmentEntry.name.data(), "HardwareSetting", as.attachmentEntry.name.size()) == 0 ||
      std::strncmp(as.attachmentEntry.name.data(), "MVM", as.attachmentEntry.name.size()) == 0) {
    std::vector<char> xmlBuffer(as.dataSize);
    readStream(inputFileStream, xmlBuffer.data(), as.dataSize);
    fmt::format_to(std::back_inserter(str), "{}Data: {}\n", ind, std::string_view(xmlBuffer.data(), as.dataSize));
  } else if (std::strncmp(as.attachmentEntry.name.data(), "TimeStamps", as.attachmentEntry.name.size()) == 0) {
    TimeStampSegment ts;
    readStructFromFileStream(ts, inputFileStream);
    fmt::format_to(std::back_inserter(str), "{}Size: {}\n", ind, ts.size);
    fmt::format_to(std::back_inserter(str), "{}NumberTimeStamps: {}\n", ind, ts.numberTimeStamps);
    if (ts.numberTimeStamps > 0) {
      std::vector<double> timeStamps(ts.numberTimeStamps);
      readStream(inputFileStream, timeStamps.data(), 8 * ts.numberTimeStamps);
      fmt::format_to(std::back_inserter(str), "{}TimeStamps (s): {}\n", ind, fmt::join(timeStamps, " "));
    }
  } else if (std::strncmp(as.attachmentEntry.name.data(), "EventList", as.attachmentEntry.name.size()) == 0) {
    EventListSegment el;
    readStructFromFileStream(el, inputFileStream);
    fmt::format_to(std::back_inserter(str), "{}Size: {}\n", ind, el.size);
    fmt::format_to(std::back_inserter(str), "{}NumberEvents: {}\n", ind, el.numberEvents);
    if (el.numberEvents > 0) {
      int32_t eventIdx = 0;
      while (eventIdx < el.numberEvents) {
        EventListEntry ele;
        readStructFromFileStream(ele, inputFileStream);
        std::vector<char> descriptionBuffer(ele.descriptionSize);
        readStream(inputFileStream, descriptionBuffer.data(), ele.descriptionSize);
        fmt::format_to(std::back_inserter(str), "{}Size: {}\n", ind, ele.size);
        fmt::format_to(std::back_inserter(str), "{}Time (s): {}\n", ind, ele.time);
        std::string_view eventTypeStr;
        switch (ele.eventType) {
          case 0:
            eventTypeStr = "Experimental annotation";
            break;
          case 1:
            eventTypeStr = "The time interval has changed";
            break;
          case 2:
            eventTypeStr = "Start of a bleach operation";
            break;
          case 3:
            eventTypeStr = "End of a bleach operation";
            break;
          case 4:
            eventTypeStr = "A trigger signal was detected on the user port of the electronic module.";
            break;
        }
        if (eventTypeStr.empty()) {
          fmt::format_to(std::back_inserter(str), "{}EventType: Unknown Type ({})\n", ind, ele.eventType);
        } else {
          fmt::format_to(std::back_inserter(str), "{}EventType: {}\n", ind, eventTypeStr);
        }
        fmt::format_to(std::back_inserter(str), "{}DescriptionSize: {}\n", ind, ele.descriptionSize);
        fmt::format_to(std::back_inserter(str),
                       "{}Description: {}\n",
                       ind,
                       std::string_view(descriptionBuffer.data(), ele.descriptionSize));
        ++eventIdx;
      }
    }
  } else if (std::strncmp(as.attachmentEntry.name.data(), "FocusPositions", as.attachmentEntry.name.size()) == 0) {
    FocusPositions fp;
    readStructFromFileStream(fp, inputFileStream);
    fmt::format_to(std::back_inserter(str), "{}Size: {}\n", ind, fp.size);
    fmt::format_to(std::back_inserter(str), "{}NumberPositions: {}\n", ind, fp.numberPositions);
    if (fp.numberPositions > 0) {
      std::vector<double> positions(fp.numberPositions);
      readStream(inputFileStream, positions.data(), 8 * fp.numberPositions);
      fmt::format_to(std::back_inserter(str), "{}Positions (um): {}\n", ind, fmt::join(positions, " "));
    }
  } else if (std::strncmp(as.attachmentEntry.name.data(), "Label", as.attachmentEntry.name.size()) == 0 ||
             std::strncmp(as.attachmentEntry.name.data(), "Prescan", as.attachmentEntry.name.size()) == 0 ||
             std::strncmp(as.attachmentEntry.name.data(), "SlidePreview", as.attachmentEntry.name.size()) == 0) {
    dumpCZIStream(inputFileStream, as.dataSize, inputFileStream.tellg(), str, indent + 4);
  }

  str += "\n";
}

void ZImgZeissCZI::dumpAttachmentEntry(const AttachmentEntryA1& ae, std::string& str, index_t indent)
{
  std::string ind(indent, ' ');
  fmt::format_to(std::back_inserter(str), "{}SchemaType: {}{}\n", ind, ae.schemaType[0], ae.schemaType[1]);
  if (ae.schemaType[0] != 'A' || ae.schemaType[1] != '1') {
    fmt::format_to(std::back_inserter(str), "{}Not Supported Attachment Entry Schema Type\n", ind);
    return;
  }
  fmt::format_to(std::back_inserter(str), "{}FilePosition: {}\n", ind, ae.filePosition);
  fmt::format_to(std::back_inserter(str), "{}FilePart: {}\n", ind, ae.filePart);
  fmt::format_to(std::back_inserter(str), "{}ContentGuid: {}\n", ind, boost::uuids::to_string(ae.contentGuid));
  fmt::format_to(std::back_inserter(str), "{}ContentFileType: {}\n", ind, ae.contentFileType.data());
  fmt::format_to(std::back_inserter(str), "{}Name: {}\n", ind, ae.name.data());
}

void ZImgZeissCZI::dumpAttachmentDirectory(std::ifstream& inputFileStream, std::string& str, index_t indent)
{
  std::string ind(indent, ' ');
  AttachmentDirectorySegment ad;
  readStructFromFileStream(ad, inputFileStream);
  fmt::format_to(std::back_inserter(str), "{}AttachmentDirectorySegment\n", ind);
  fmt::format_to(std::back_inserter(str), "{}EntryCount: {}\n", ind, ad.entryCount);
  std::vector<AttachmentEntryA1> entries(ad.entryCount);
  for (auto& aea : entries) {
    readStructFromFileStream(aea, inputFileStream);
  }
  for (size_t i = 0; i < entries.size(); ++i) {
    fmt::format_to(std::back_inserter(str), "{}Entry {}:\n", ind, i);
    dumpAttachmentEntry(entries[i], str, indent);
  }

  str += "\n";
}

} // namespace nim
