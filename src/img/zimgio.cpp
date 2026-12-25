#include "zimgio.h"
#include "zcommandlineflags.h"

#include "zimgsliceprovider.h"
#include "zimgblockprovider.h"
#include "zimgv3draw.h"
#include "zimgometiff.h"
#include "zimgtiff.h"
#include "zimgzeisslsm.h"
#include "zimgzeissczi.h"
#include "zimgjpeg.h"
#include "zimgjpegxr.h"
#include "zimgpng.h"
#include "zimgopenimageio.h"
#include "zimgmetaimage.h"
#include "zimgitkimage.h"
#include "zimgbioformats.h"
#include "zimghdf5.h"
#include "zimgleica.h"
#include "zioutils.h"
#include "zcancellation.h"
#include <algorithm>
#include <array>
#include <set>
#include <folly/Executor.h>
#include <folly/executors/GlobalExecutor.h>
#include <folly/coro/Collect.h>
#include <folly/coro/BlockingWait.h>

ABSL_FLAG(bool,
          zimg_use_multithreaded_image_sequence_reading,
          true,
          "Use multithreading for image sequence reading, default is true");

namespace nim {

ZImgIO& ZImgIO::instance()
{
  thread_local ZImgIO imgIO;
  return imgIO;
}

ZImgIO::ZImgIO()
{
  m_ioFormats[FileFormat::Vaa3DRaw] = std::make_unique<ZImgV3DRaw>();
  m_ioFormats[FileFormat::OmeTiff] = std::make_unique<ZImgOmeTiff>();
  m_ioFormats[FileFormat::Tiff] = std::make_unique<ZImgTiff>();
  m_ioFormats[FileFormat::ZeissLsm] = std::make_unique<ZImgZeissLsm>();
  m_ioFormats[FileFormat::ZeissCZI] = std::make_unique<ZImgZeissCZI>();
  m_ioFormats[FileFormat::Jpeg] = std::make_unique<ZImgJpeg>();
  m_ioFormats[FileFormat::JpegXR] = std::make_unique<ZImgJpegXR>();
  m_ioFormats[FileFormat::Png] = std::make_unique<ZImgPng>();
  m_ioFormats[FileFormat::MetaImage] = std::make_unique<ZImgMetaImage>();
  m_ioFormats[FileFormat::ITKImage] = std::make_unique<ZImgITKImage>();
  m_ioFormats[FileFormat::HDF5Img] = std::make_unique<ZImgHDF5>();
  m_ioFormats[FileFormat::Leica] = std::make_unique<ZImgLeica>();
  m_ioFormats[FileFormat::OpenImageIO] = std::make_unique<ZImgOpenImageIO>();
  m_ioFormats[FileFormat::BioFormats] = std::make_unique<ZImgBioFormats>();
}

void ZImgIO::readInfos(const QString& filename,
                       std::vector<ZImgInfo>& res,
                       std::vector<std::vector<std::shared_ptr<ZImgSubBlock>>>* subBlocks,
                       FileFormat format)
{
  res.clear();

  if (format == FileFormat::Unknown) {
    std::vector<ZImgFormat*> readers = getSupportedReader(filename);
    if (readers.empty()) {
      throw ZException(fmt::format("File {} is not supported", filename));
    } else {
      std::string error;
      for (auto reader : readers) {
        try {
          std::vector<ZImgInfo> tmpInfo;
          if (subBlocks) {
            subBlocks->clear();
          }
          reader->readInfo(filename, tmpInfo, subBlocks);
          if (!tmpInfo.empty()) {
            tmpInfo.swap(res);
            return;
          } else {
            throw ZException("empty image");
          }
        }
        catch (const ZException& e) {
          fmt::format_to(std::back_inserter(error),
                         "\nTry read file {} as '{}' format, failed: {}",
                         filename,
                         reader->fullName(),
                         e.what());
        }
      }
      throw ZException(error);
    }
  } else {
    auto it = m_ioFormats.find(format);
    if (it == m_ioFormats.end()) {
      throw ZException(fmt::format("Read format '{}' is not supported", static_cast<int>(format)));
    }
    CHECK(it->second);
    if (!it->second->supportRead()) {
      throw ZException(fmt::format("Read format '{}' is not supported", it->second->fullName()));
    }
    try {
      std::vector<ZImgInfo> tmpInfo;
      if (subBlocks) {
        subBlocks->clear();
      }
      it->second->readInfo(filename, tmpInfo, subBlocks);
      if (!tmpInfo.empty()) {
        tmpInfo.swap(res);
        return;
      }
      throw ZException("empty image");
    }
    catch (const ZException& e) {
      throw ZException(
        fmt::format("Try read file {} as '{}' format, failed: {}", filename, it->second->fullName(), e.what()));
    }
  }
}

folly::coro::Task<std::tuple<std::vector<ZImgInfo>, std::vector<std::vector<std::shared_ptr<ZImgSubBlock>>>>>
readOneFileInfoAsync(const QString& filename,
                     Dimension catDim,
                     bool catScenes,
                     std::vector<ZImgInfo>& res,
                     std::vector<std::vector<std::shared_ptr<ZImgSubBlock>>>* subBlocks,
                     FileFormat format,
                     bool expandXY)
{
  auto token = co_await folly::coro::co_current_cancellation_token;
  maybeCancel(token);

  std::vector<ZImgInfo> tmpInfo;
  std::vector<std::vector<std::shared_ptr<ZImgSubBlock>>> tmpSubBlocks;
  ZImgIO::instance().readInfos(filename, tmpInfo, subBlocks ? &tmpSubBlocks : nullptr, format);
  if (tmpInfo.empty()) {
    throw ZException(fmt::format("Read sequence failed: img {} is empty", filename));
  }
  if (catScenes) {
    for (const auto& info : tmpInfo) {
      // check whether type match
      if (!info.isSameType(res[0])) {
        throw ZException(
          fmt::format("Read sequence failed: image type don't match, can not cat Img {} <{}> to Img 0 <{}>",
                      filename,
                      info,
                      res[0]));
      }
      // check whether dimension size match
      for (auto dim : ZImgInfo::dimensions()) {
        if (expandXY) {
          if (dim != Dimension::X && dim != Dimension::Y && dim != catDim && info.size(dim) != res[0].size(dim)) {
            throw ZException(
              fmt::format("Read sequence failed: image dimension don't match, can not cat Img {} <{}> to Img 0 <{}>",
                          filename,
                          info,
                          res[0]));
          }
        } else {
          if (dim != catDim && info.size(dim) != res[0].size(dim)) {
            throw ZException(
              fmt::format("Read sequence failed: image dimension don't match, can not cat Img {} <{}> to Img 0 <{}>",
                          filename,
                          info,
                          res[0]));
          }
        }
      }
    }
  } else {
    // check whether number of scenes match
    if (tmpInfo.size() != res.size()) {
      throw ZException("Read sequence failed: images have different number of scenes");
    }
    for (size_t s = 0; s < res.size(); ++s) {
      // check whether type match
      if (!tmpInfo[s].isSameType(res[s])) {
        throw ZException(
          fmt::format("Read sequence failed: image type don't match, can not cat Img {} <{}> to Img 0 <{}>",
                      filename,
                      tmpInfo[s],
                      res[s]));
      }
      // check whether dimension size match
      for (auto dim : ZImgInfo::dimensions()) {
        if (expandXY) {
          if (dim != Dimension::X && dim != Dimension::Y && dim != catDim && res[s].size(dim) != tmpInfo[s].size(dim)) {
            throw ZException(
              fmt::format("Read sequence failed: image dimension don't match, can not cat Img {} <{}> to Img 0 <{}>",
                          filename,
                          tmpInfo[s],
                          res[s]));
          }
        } else {
          if (dim != catDim && res[s].size(dim) != tmpInfo[s].size(dim)) {
            throw ZException(
              fmt::format("Read sequence failed: image dimension don't match, can not cat Img {} <{}> to Img 0 <{}>",
                          filename,
                          tmpInfo[s],
                          res[s]));
          }
        }
      }
    }
  }
  co_return std::make_tuple(std::move(tmpInfo), std::move(tmpSubBlocks));
}

void collectFileInfo(
  const std::vector<std::tuple<std::vector<ZImgInfo>, std::vector<std::vector<std::shared_ptr<ZImgSubBlock>>>>>&
    infoTuple,
  const QStringList& fileList,
  Dimension catDim,
  bool catScenes,
  std::vector<ZImgInfo>& res,
  std::vector<std::vector<std::shared_ptr<ZImgSubBlock>>>* subBlocks,
  bool expandXY)
{
  // A joined image chooses one resolution for the entire requested region.
  // Taking the union would leave a blank plane wherever a contributor lacks
  // that overview. Keep the common levels and fall back to a finer one.
  using Level = std::array<size_t, 3>;
  const auto levelOf = [](const auto& tile) {
    return Level{tile->xRatio, tile->yRatio, tile->zRatio};
  };
  const auto levelsOf = [&](const auto& tiles, const ZImgInfo& info) {
    std::set<Level> levels;
    for (const auto& tile : tiles) {
      // A floor-sized overview can end before the next contributor's
      // first sample. Require a tile reaching the end along the join axis.
      if ((catDim == Dimension::X && tile->xRatio > 1 && tile->x + tile->width < info.sWidth()) ||
          (catDim == Dimension::Y && tile->yRatio > 1 && tile->y + tile->height < info.sHeight()) ||
          (catDim == Dimension::Z && tile->zRatio > 1 && tile->z + tile->depth < info.sDepth())) {
        continue;
      }
      levels.insert(levelOf(tile));
    }
    return levels;
  };

  const bool joinTiles = subBlocks && catDim != Dimension::C && (!infoTuple.empty() || (catScenes && res.size() > 1));
  const size_t outputs = catScenes ? 1 : res.size();
  for (size_t dst = 0; dst < outputs; ++dst) {
    auto& info = res[dst];
    auto common = joinTiles ? levelsOf((*subBlocks)[dst], info) : std::set<Level>{};
    const auto append = [&](const ZImgInfo& next, const std::vector<std::shared_ptr<ZImgSubBlock>>* tiles) {
      if (tiles) {
        const auto levels = levelsOf(*tiles, next);
        std::erase_if(common, [&](const auto& level) {
          return !levels.contains(level);
        });
        const auto offset = info.ssize(catDim);
        // Place the contributor at the first sample on the global grid at
        // or beyond its native start. Rounding after subtracting a crop
        // origin can move the same tile by one pixel at a half-step join.
        const auto levelOffset = [offset](size_t ratio) {
          const auto step = static_cast<index_t>(ratio);
          CHECK(step > 0);
          const auto remainder = offset % step;
          return remainder == 0 ? offset : offset + (step - remainder);
        };
        for (const auto& tile : *tiles) {
          switch (catDim) {
            case Dimension::X:
              tile->x += levelOffset(tile->xRatio);
              break;
            case Dimension::Y:
              tile->y += levelOffset(tile->yRatio);
              break;
            case Dimension::Z:
              tile->z += levelOffset(tile->zRatio);
              break;
            case Dimension::T:
              tile->t += offset;
              break;
            default:
              break;
          }
          (*subBlocks)[dst].push_back(tile);
        }
      }
      info.setSize(catDim, info.size(catDim) + next.size(catDim));
      if (expandXY) {
        info.width = std::max(info.width, next.width);
        info.height = std::max(info.height, next.height);
      }
    };

    if (catScenes) {
      for (size_t s = 1; s < res.size(); ++s) {
        append(res[s], joinTiles ? &(*subBlocks)[s] : nullptr);
      }
    }
    for (const auto& [infos, blocks] : infoTuple) {
      if (catScenes) {
        for (size_t s = 0; s < infos.size(); ++s) {
          append(infos[s], joinTiles ? &blocks[s] : nullptr);
        }
      } else {
        append(infos[dst], joinTiles ? &blocks[dst] : nullptr);
      }
    }
    if (joinTiles) {
      std::erase_if((*subBlocks)[dst], [&](const auto& tile) {
        return !common.contains(levelOf(tile));
      });
    }
  }
  res.resize(outputs);
  if (joinTiles) {
    subBlocks->resize(outputs);
  }

  // destroy all and build simple one
  if (subBlocks && catDim == Dimension::C) {
    subBlocks->clear();
    subBlocks->resize(res.size());
    for (size_t s = 0; s < res.size(); ++s) {
      for (index_t t = 0; t < res[s].sNumTimes(); ++t) {
        for (index_t z = 0; z < res[s].sDepth(); ++z) {
          (*subBlocks)[s].emplace_back(std::make_shared<ZImgTileSubBlock>(ZImgSource(
            fileList,
            catDim,
            catScenes,
            ZImgRegion(ZVoxelCoordinate(0, 0, z, 0, t),
                       ZVoxelCoordinate(res[s].sWidth(), res[s].sHeight(), z + 1, res[s].sNumChannels(), t + 1)),
            s)));
        }
      }
    }
  }

  // VLOG(1) << "image sequence reading finished.";
}

void ZImgIO::readInfos(const QStringList& fileList,
                       Dimension catDim,
                       bool catScenes,
                       std::vector<ZImgInfo>& res,
                       std::vector<std::vector<std::shared_ptr<ZImgSubBlock>>>* subBlocks,
                       FileFormat format,
                       bool expandXY)
{
  if (fileList.size() == 1 && !catScenes) {
    readInfos(fileList[0], res, subBlocks, format);
    return;
  }
  if (fileList.empty()) {
    throw ZException("Read sequence failed: empty file list");
  }

  readInfos(fileList[0], res, subBlocks, format);
  if (res.empty()) {
    throw ZException("Read sequence failed: img 0 is empty");
  }
  if (expandXY) {
    CHECK(catDim != Dimension::X && catDim != Dimension::Y);
  }

  if (catScenes) {
    for (size_t s = 1; s < res.size(); ++s) {
      // check whether type match
      if (!res[s].isSameType(res[0])) {
        throw ZException(fmt::format("Read sequence failed: image type don't match, can not cat Img <{}> to Img 0 <{}>",
                                     res[s],
                                     res[0]));
      }
      // check whether dimension size match
      for (auto dim : ZImgInfo::dimensions()) {
        if (expandXY) {
          if (dim != Dimension::X && dim != Dimension::Y && dim != catDim && res[s].size(dim) != res[0].size(dim)) {
            throw ZException(
              fmt::format("Read sequence failed: image dimension don't match, can not cat Img <{}> to Img 0 <{}>",
                          res[s],
                          res[0]));
          }
        } else {
          if (dim != catDim && res[s].size(dim) != res[0].size(dim)) {
            throw ZException(
              fmt::format("Read sequence failed: image dimension don't match, can not cat Img <{}> to Img 0 <{}>",
                          res[s],
                          res[0]));
          }
        }
      }
    }
  }

  // Paged tile reads can occupy every CPU worker. A worker must not wait for
  // metadata tasks queued to its own pool, so collect those reads inline.
  const auto caller = folly::getExecutorBlockingContext();
  if (absl::GetFlag(FLAGS_zimg_use_multithreaded_image_sequence_reading) &&
      (!caller || caller->ex != folly::getGlobalCPUExecutor().get())) {
    std::vector<folly::coro::TaskWithExecutor<
      std::tuple<std::vector<ZImgInfo>, std::vector<std::vector<std::shared_ptr<ZImgSubBlock>>>>>>
      tasks;
    for (int i = 1; i < fileList.size(); ++i) {
      tasks.push_back(folly::coro::co_withExecutor(
        folly::getGlobalCPUExecutor(),
        readOneFileInfoAsync(fileList[i], catDim, catScenes, res, subBlocks, format, expandXY)));
    }

    auto infoTuple = folly::coro::blockingWait(folly::coro::collectAllRange(std::move(tasks)));
    collectFileInfo(infoTuple, fileList, catDim, catScenes, res, subBlocks, expandXY);
  } else {
    std::vector<
      folly::coro::Task<std::tuple<std::vector<ZImgInfo>, std::vector<std::vector<std::shared_ptr<ZImgSubBlock>>>>>>
      tasks;
    for (int i = 1; i < fileList.size(); ++i) {
      tasks.push_back(readOneFileInfoAsync(fileList[i], catDim, catScenes, res, subBlocks, format, expandXY));
    }

    auto infoTuple = folly::coro::blockingWait(folly::coro::collectAllRange(std::move(tasks)));
    collectFileInfo(infoTuple, fileList, catDim, catScenes, res, subBlocks, expandXY);
  }
}

void ZImgIO::readInfo(const ZImgSource& imgSource,
                      ZImgInfo& info,
                      std::vector<std::shared_ptr<ZImgSubBlock>>* subBlocks)
{
  if (imgSource.filenames.size() == 1 && !imgSource.catScenes) {
    std::vector<ZImgInfo> res;
    std::vector<std::vector<std::shared_ptr<ZImgSubBlock>>> tmpSubBlocks;
    readInfos(imgSource.filenames[0], res, subBlocks ? &tmpSubBlocks : nullptr, imgSource.format);
    if (imgSource.scene >= res.size()) {
      throw ZException("invalid scene");
    }
    info = res[imgSource.scene];
    info = imgSource.region.clip(info);
    if (subBlocks) {
      *subBlocks = tmpSubBlocks[imgSource.scene];
    }
  } else if (!imgSource.filenames.empty()) {
    std::vector<ZImgInfo> res;
    std::vector<std::vector<std::shared_ptr<ZImgSubBlock>>> tmpSubBlocks;
    readInfos(imgSource.filenames,
              imgSource.catDim,
              imgSource.catScenes,
              res,
              subBlocks ? &tmpSubBlocks : nullptr,
              imgSource.format,
              imgSource.expandXY);
    if (imgSource.scene >= res.size()) {
      throw ZException("invalid scene");
    }
    info = res[imgSource.scene];
    info = imgSource.region.clip(info);
    if (subBlocks) {
      *subBlocks = tmpSubBlocks[imgSource.scene];
    }
  } else {
    throw ZException("invalid image source");
  }
}

std::vector<std::vector<ZImgRegion>> ZImgIO::getInternalSubRegions(const QString& filename, FileFormat format)
{
  std::vector<ZImgInfo> infos;
  std::vector<std::vector<std::shared_ptr<ZImgSubBlock>>> subBlocks;
  readInfos(filename, infos, &subBlocks, format);
  std::vector<std::vector<ZImgRegion>> res(infos.size());
  for (size_t i = 0; i < res.size(); ++i) {
    auto& blocks = subBlocks[i];
    const auto& info = infos[i];
    std::set<std::tuple<index_t, index_t, index_t, index_t, index_t, index_t, index_t>> tiles;
    for (const auto& block : blocks) {
      if (block->xRatio != 1 || block->yRatio != 1 || block->zRatio != 1) {
        continue;
      }
      tiles.emplace(block->t, block->x, block->y, block->width, block->height, block->z, block->depth);
    }
    auto lastTile = std::tuple<index_t, index_t, index_t, index_t, index_t, index_t, index_t>();
    for (const auto& tile : tiles) {
      auto [t, x, y, width, height, z, depth] = tile;
      if (res[i].empty()) {
        ZVoxelCoordinate startC(x, y, z, 0, t);
        ZVoxelCoordinate endC(x + width, y + height, z + depth, info.sNumChannels(), t + 1);
        res[i].emplace_back(startC, endC);
        lastTile = tile;
        continue;
      }
      auto [lt, lx, ly, lwidth, lheight, lz, ldepth] = lastTile;
      if (lt == t && lx == x && ly == y && lwidth == width && lheight == height) {
        auto& rgn = res[i].back();
        if (z != rgn.end.z) {
          throw ZException("z jumping");
        } else {
          rgn.end.z += depth;
        }
      } else {
        ZVoxelCoordinate startC(x, y, z, 0, t);
        ZVoxelCoordinate endC(x + width, y + height, z + depth, info.sNumChannels(), t + 1);
        res[i].emplace_back(startC, endC);
        lastTile = tile;
      }
    }
  }
  return res;
}

void ZImgIO::readMetadata(const ZImgSource& imgSource, ZImgMetadata& meta)
{
  meta.clear();

  if (imgSource.format == FileFormat::Unknown) {
    for (const auto& filename : imgSource.filenames) {
      std::vector<ZImgFormat*> readers = getSupportedReader(filename);
      if (readers.empty()) {
        throw ZException(fmt::format("File {} is not supported", filename));
      } else {
        std::string error;
        for (auto reader : readers) {
          try {
            ZImgMetadata tmpMeta;
            reader->readMetadata(filename, tmpMeta, imgSource.catScenes ? 0 : imgSource.scene);
            meta.merge(tmpMeta);
            return;
          }
          catch (const ZException& e) {
            fmt::format_to(std::back_inserter(error),
                           "\nTry read file {} as '{}' format, failed: {}",
                           filename,
                           reader->fullName(),
                           e.what());
          }
        }
        throw ZException(error);
      }
    }
  } else {
    auto it = m_ioFormats.find(imgSource.format);
    if (it == m_ioFormats.end()) {
      throw ZException(fmt::format("Read format '{}' is not supported", static_cast<int>(imgSource.format)));
    }
    CHECK(it->second);
    if (!it->second->supportRead()) {
      throw ZException(fmt::format("Read format '{}' is not supported", it->second->fullName()));
    }
    for (const auto& filename : imgSource.filenames) {
      try {
        ZImgMetadata tmpMeta;
        it->second->readMetadata(filename, tmpMeta, imgSource.catScenes ? 0 : imgSource.scene);
        meta.merge(tmpMeta);
        return;
      }
      catch (const ZException& e) {
        throw ZException(
          fmt::format("Try read file {} as '{}' format, failed: {}", filename, it->second->fullName(), e.what()));
      }
    }
  }
}

void ZImgIO::readThumbnail(const QString& filename,
                           ZImgThumbernail& thumbnail,
                           const ZImgRegion& region,
                           size_t scene,
                           FileFormat format)
{
  thumbnail.clear();

  if (format == FileFormat::Unknown) {
    std::vector<ZImgFormat*> readers = getSupportedReader(filename);
    if (readers.empty()) {
      throw ZException(fmt::format("File {} is not supported", filename));
    } else {
      std::string error;
      for (auto reader : readers) {
        try {
          ZImgThumbernail tmpThumbnail;
          reader->readThumbnail(filename, tmpThumbnail, region, scene);
          tmpThumbnail.swap(thumbnail);
          return;
        }
        catch (const ZException& e) {
          fmt::format_to(std::back_inserter(error),
                         "\nTry read file {} as '{}' format, failed: {}",
                         filename,
                         reader->fullName(),
                         e.what());
        }
      }
      throw ZException(error);
    }
  } else {
    auto it = m_ioFormats.find(format);
    if (it == m_ioFormats.end()) {
      throw ZException(fmt::format("Read format '{}' is not supported", static_cast<int>(format)));
    }
    CHECK(it->second);
    if (!it->second->supportRead()) {
      throw ZException(fmt::format("Read format '{}' is not supported", it->second->fullName()));
    }
    try {
      ZImgThumbernail tmpThumbnail;
      it->second->readThumbnail(filename, tmpThumbnail, region, scene);
      tmpThumbnail.swap(thumbnail);
      return;
    }
    catch (const ZException& e) {
      throw ZException(
        fmt::format("Try read file {} as '{}' format, failed: {}", filename, it->second->fullName(), e.what()));
    }
  }
}

void ZImgIO::readImg(const QString& filename,
                     ZImg& img,
                     const ZImgRegion& region,
                     size_t scene,
                     size_t xRatio,
                     size_t yRatio,
                     size_t zRatio,
                     FileFormat format,
                     const ZImgReadOptions& readOptions)
{
  img.clear();

  if (format == FileFormat::Unknown) {
    std::vector<ZImgFormat*> readers = getSupportedReader(filename);
    if (readers.empty()) {
      throw ZException(fmt::format("File {} is not supported", filename));
    } else {
      std::string error;
      for (auto reader : readers) {
        try {
          ZImg tmpImg;
          reader->readImg(filename, tmpImg, region, scene, xRatio, yRatio, zRatio, readOptions);
          tmpImg.swap(img);
          return;
        }
        catch (const ZException& e) {
          fmt::format_to(std::back_inserter(error),
                         "\nTry read file {} as '{}' format, failed: {}",
                         filename,
                         reader->fullName(),
                         e.what());
        }
      }
      throw ZException(error);
    }
  } else {
    auto it = m_ioFormats.find(format);
    if (it == m_ioFormats.end()) {
      throw ZException(fmt::format("Read format '{}' is not supported", static_cast<int>(format)));
    }
    CHECK(it->second);
    if (!it->second->supportRead()) {
      throw ZException(fmt::format("Read format '{}' is not supported", it->second->fullName()));
    }
    try {
      ZImg tmpImg;
      it->second->readImg(filename, tmpImg, region, scene, xRatio, yRatio, zRatio, readOptions);
      tmpImg.swap(img);
      return;
    }
    catch (const ZException& e) {
      throw ZException(
        fmt::format("Try read file {} as '{}' format, failed: {}", filename, it->second->fullName(), e.what()));
    }
  }
}

void ZImgIO::readImgPixelsOnly(const QString& filename,
                               ZImg& img,
                               const ZImgRegion& region,
                               size_t scene,
                               size_t xRatio,
                               size_t yRatio,
                               size_t zRatio,
                               FileFormat format)
{
  readImg(filename, img, region, scene, xRatio, yRatio, zRatio, format, ZImgReadOptions::pixelsOnly());
}

void ZImgIO::readImg(const QStringList& fileList,
                     Dimension catDim,
                     bool catScenes,
                     ZImg& img,
                     size_t scene,
                     size_t xRatio,
                     size_t yRatio,
                     size_t zRatio,
                     FileFormat format,
                     bool expandXY,
                     bool expandWithMaxValue,
                     const ZImgReadOptions& readOptions)
{
  if (fileList.size() == 1 && !catScenes) {
    readImg(fileList[0], img, ZImgRegion(), scene, xRatio, yRatio, zRatio, format, readOptions);
    return;
  }

  std::vector<ZImgInfo> infos;
  readInfos(fileList, catDim, catScenes, infos, nullptr, format, expandXY);
  if (scene >= infos.size()) {
    throw ZException("invalid scene for image sequence");
  }
  ZImgInfo& info = infos[scene];

  std::vector<ZImg> imgs;
  std::vector<ZImgSource> imgSources;
  if (catScenes) {
    for (const auto& fn : fileList) {
      std::vector<ZImgInfo> fninfos;
      readInfos(fn, fninfos);
      for (size_t s = 0; s < fninfos.size(); ++s) {
        imgSources.emplace_back(fn, ZImgRegion(), s, format);
      }
    }
  } else {
    for (const auto& fn : fileList) {
      imgSources.emplace_back(fn, ZImgRegion(), scene, format);
    }
  }

  imgs.resize(imgSources.size());
  const ZImgReadOptions intermediateReadOptions = ZImgReadOptions::mosaicPixels();
  for (size_t i = 0; i < imgs.size(); ++i) {
    readImg(imgSources[i], imgs[i], 1, 1, 1, intermediateReadOptions);
    if (expandXY && (imgs[i].width() < info.width || imgs[i].height() < info.height)) {
      auto widthPadBefore = (info.sWidth() - imgs[i].sWidth()) / 2;
      auto widthPadAfter = (info.sWidth() - imgs[i].sWidth()) - widthPadBefore;
      auto heightPadBefore = (info.sHeight() - imgs[i].sHeight()) / 2;
      auto heightPadAfter = (info.sHeight() - imgs[i].sHeight()) - heightPadBefore;
      if (info.voxelFormat == VoxelFormat::Float) {
        double min;
        double max;
        imgs[i].computeMinMax(min, max);
        imgs[i] = imgs[i].cropWithPad(ZVoxelCoordinate(-widthPadBefore, -heightPadBefore, 0, 0, 0),
                                      imgs[i].endCoord() + ZVoxelCoordinate(widthPadAfter, heightPadAfter),
                                      PadOption::Constant,
                                      expandWithMaxValue ? max : min);
      } else if (info.voxelFormat == VoxelFormat::Unsigned) {
        uint64_t min;
        uint64_t max;
        imgs[i].computeMinMax(min, max);
        imgs[i] = imgs[i].cropWithPad(ZVoxelCoordinate(-widthPadBefore, -heightPadBefore, 0, 0, 0),
                                      imgs[i].endCoord() + ZVoxelCoordinate(widthPadAfter, heightPadAfter),
                                      PadOption::Constant,
                                      expandWithMaxValue ? max : min);
      } else {
        int64_t min;
        int64_t max;
        imgs[i].computeMinMax(min, max);
        imgs[i] = imgs[i].cropWithPad(ZVoxelCoordinate(-widthPadBefore, -heightPadBefore, 0, 0, 0),
                                      imgs[i].endCoord() + ZVoxelCoordinate(widthPadAfter, heightPadAfter),
                                      PadOption::Constant,
                                      expandWithMaxValue ? max : min);
      }
    }
  }

  if (imgs.size() == 1) {
    img.swap(imgs[0]);
  } else if (imgs.size() > 1) {
    ZImg catImg = ZImg::cat(imgs, catDim);
    img.swap(catImg);
  }

  CHECK(xRatio >= 1 && yRatio >= 1 && zRatio >= 1);
  if (xRatio > 1 || yRatio > 1 || zRatio > 1) {
    img.zoom(1.0 / xRatio, 1.0 / yRatio, 1.0 / zRatio);
  }
}

void ZImgIO::readImg(const QStringList& fileList,
                     Dimension catDim,
                     bool catScenes,
                     const ZImgRegion& regionIn,
                     ZImg& img,
                     size_t scene,
                     size_t xRatio,
                     size_t yRatio,
                     size_t zRatio,
                     FileFormat format,
                     bool expandXY,
                     bool expandWithMaxValue,
                     const ZImgReadOptions& readOptions)
{
  if (fileList.size() == 1 && !catScenes) {
    readImg(fileList[0], img, regionIn, scene, xRatio, yRatio, zRatio, format, readOptions);
    return;
  }

  if (regionIn.isDefault()) {
    readImg(fileList,
            catDim,
            catScenes,
            img,
            scene,
            xRatio,
            yRatio,
            zRatio,
            format,
            expandXY,
            expandWithMaxValue,
            readOptions);
    return;
  }

  std::vector<ZImgInfo> infos;
  readInfos(fileList, catDim, catScenes, infos, nullptr, format, expandXY);
  if (infos.size() <= scene) {
    throw ZException("invalid scene for image sequence");
  }
  ZImgInfo& info = infos[scene];
  if (regionIn.isEmpty() || !regionIn.isValid(info)) {
    throw ZException(fmt::format("Invalid image region. Image info: '{}', region: '{}'", info, regionIn));
  }
  ZImgRegion region = regionIn;
  region.resolveRegionEnd(info);

  std::vector<ZImg> imgs;
  std::vector<ZImgSource> imgSources;
  std::vector<ZImgInfo> sliceInfos;
  if (catScenes) {
    for (const auto& fn : fileList) {
      std::vector<ZImgInfo> fninfos;
      readInfos(fn, fninfos);
      for (size_t s = 0; s < fninfos.size(); ++s) {
        imgSources.emplace_back(fn, ZImgRegion(), s, format);
        sliceInfos.push_back(fninfos[s]);
      }
    }
  } else {
    for (const auto& fn : fileList) {
      std::vector<ZImgInfo> fninfos;
      readInfos(fn, fninfos);
      imgSources.emplace_back(fn, ZImgRegion(), scene, format);
      sliceInfos.push_back(fninfos[scene]);
    }
  }
  imgs.resize(imgSources.size());

  const ZImgReadOptions intermediateReadOptions = ZImgReadOptions::mosaicPixels();
  index_t sliceCatDimStart = 0;
  index_t sliceCatDimEnd = 0;
  for (size_t i = 0; i < imgs.size(); ++i) {
    ZImgInfo& sliceInfo = sliceInfos[i];
    sliceCatDimStart = i == 0 ? 0 : sliceCatDimEnd;
    sliceCatDimEnd = sliceCatDimStart + sliceInfo.ssize(catDim);
    if (sliceCatDimStart >= region.end[std::to_underlying(catDim)] ||
        sliceCatDimEnd <= region.start[std::to_underlying(catDim)]) {
      continue;
    }
    ZImgRegion sliceRegion = region;
    if (region.start[std::to_underlying(catDim)] > sliceCatDimStart) {
      sliceRegion.start[std::to_underlying(catDim)] = region.start[std::to_underlying(catDim)] - sliceCatDimStart;
    } else {
      sliceRegion.start[std::to_underlying(catDim)] = 0;
    }
    if (region.end[std::to_underlying(catDim)] < sliceCatDimEnd) {
      sliceRegion.end[std::to_underlying(catDim)] =
        sliceInfo.ssize(catDim) - (sliceCatDimEnd - region.end[std::to_underlying(catDim)]);
    } else {
      sliceRegion.end[std::to_underlying(catDim)] = sliceInfo.ssize(catDim);
    }

    if (expandXY && (sliceInfo.width < info.width || sliceInfo.height < info.height)) {
      auto widthPadBefore = (info.sWidth() - sliceInfo.sWidth()) / 2;
      auto heightPadBefore = (info.sHeight() - sliceInfo.sHeight()) / 2;
      ZImgRegion sliceRegionFullXY = sliceRegion;
      sliceRegionFullXY.start.x = 0;
      sliceRegionFullXY.end.x = -1;
      sliceRegionFullXY.start.y = 0;
      sliceRegionFullXY.end.y = -1;
      auto imgSource = imgSources[i];
      imgSource.region = sliceRegionFullXY;
      readImg(imgSource, imgs[i], 1, 1, 1, intermediateReadOptions);
      if (info.voxelFormat == VoxelFormat::Float) {
        double min;
        double max;
        imgs[i].computeMinMax(min, max);
        imgs[i] = imgs[i].cropWithPad(sliceRegion.start + ZVoxelCoordinate(-widthPadBefore, -heightPadBefore),
                                      sliceRegion.end + ZVoxelCoordinate(-widthPadBefore, -heightPadBefore),
                                      PadOption::Constant,
                                      expandWithMaxValue ? max : min);
      } else if (info.voxelFormat == VoxelFormat::Unsigned) {
        uint64_t min;
        uint64_t max;
        imgs[i].computeMinMax(min, max);
        imgs[i] = imgs[i].cropWithPad(sliceRegion.start + ZVoxelCoordinate(-widthPadBefore, -heightPadBefore),
                                      sliceRegion.end + ZVoxelCoordinate(-widthPadBefore, -heightPadBefore),
                                      PadOption::Constant,
                                      expandWithMaxValue ? max : min);
      } else {
        int64_t min;
        int64_t max;
        imgs[i].computeMinMax(min, max);
        imgs[i] = imgs[i].cropWithPad(sliceRegion.start + ZVoxelCoordinate(-widthPadBefore, -heightPadBefore),
                                      sliceRegion.end + ZVoxelCoordinate(-widthPadBefore, -heightPadBefore),
                                      PadOption::Constant,
                                      expandWithMaxValue ? max : min);
      }
    } else {
      auto imgSource = imgSources[i];
      imgSource.region = sliceRegion;
      readImg(imgSource, imgs[i], 1, 1, 1, intermediateReadOptions);
    }
  }

  if (imgs.size() == 1) {
    img.swap(imgs[0]);
  } else if (imgs.size() > 1) {
    ZImg catImg = ZImg::cat(imgs, catDim);
    img.swap(catImg);
  }

  CHECK(xRatio >= 1 && yRatio >= 1 && zRatio >= 1);
  // todo: bug here, check if img info is correct
  if (xRatio > 1 || yRatio > 1 || zRatio > 1) {
    img.zoom(1.0 / xRatio, 1.0 / yRatio, 1.0 / zRatio);
  }
}

void ZImgIO::readImg(const ZImgSource& imgSource,
                     ZImg& img,
                     size_t xRatio,
                     size_t yRatio,
                     size_t zRatio,
                     const ZImgReadOptions& readOptions)
{
  if (imgSource.filenames.size() == 1 && !imgSource.catScenes) {
    readImg(imgSource.filenames[0],
            img,
            imgSource.region,
            imgSource.scene,
            xRatio,
            yRatio,
            zRatio,
            imgSource.format,
            readOptions);
  } else if (!imgSource.filenames.empty()) {
    readImg(imgSource.filenames,
            imgSource.catDim,
            imgSource.catScenes,
            imgSource.region,
            img,
            imgSource.scene,
            xRatio,
            yRatio,
            zRatio,
            imgSource.format,
            imgSource.expandXY,
            imgSource.expandWithMaxValue,
            readOptions);
  } else {
    throw ZException("invalid image source");
  }
}

void ZImgIO::readImgPixelsOnly(const ZImgSource& imgSource, ZImg& img, size_t xRatio, size_t yRatio, size_t zRatio)
{
  readImg(imgSource, img, xRatio, yRatio, zRatio, ZImgReadOptions::pixelsOnly());
}

void ZImgIO::writeImg(const QString& filename, const ZImg& img, FileFormat format, const ZImgWriteParameters& paras)
{
  if (img.isEmpty()) {
    throw ZException("Can not write empty image.");
  }

  if (format == FileFormat::Unknown) {
    std::vector<ZImgFormat*> writers = getSupportedWriter(filename);
    if (writers.empty()) {
      throw ZException(fmt::format("Write file {} is not supported", filename));
    } else {
      std::string error;
      for (auto writer : writers) {
        try {
          if (filename.endsWith(".mhd", Qt::CaseInsensitive)) {
            writer->writeImg(filename, img, paras);
          } else {
            auto tfn = getTemporaryFilename(filename);
            writer->writeImg(tfn, img, paras);
            renameFile(tfn, filename);
          }
          return;
        }
        catch (const ZException& e) {
          fmt::format_to(std::back_inserter(error),
                         "\nTry write {} as '{}' format, failed: {}",
                         filename,
                         writer->fullName(),
                         e.what());
        }
      }
      throw ZException(error);
    }
  } else {
    auto it = m_ioFormats.find(format);
    if (it == m_ioFormats.end()) {
      throw ZException(fmt::format("Write format '{}' is not supported", static_cast<int>(format)));
    }
    CHECK(it->second);
    if (!it->second->supportWrite()) {
      throw ZException(fmt::format("Write format '{}' is not supported", it->second->fullName()));
    }
    try {
      if (format == FileFormat::MetaImage) {
        it->second->writeImg(filename, img, paras);
      } else {
        auto tfn = getTemporaryFilename(filename);
        it->second->writeImg(tfn, img, paras);
        renameFile(tfn, filename);
      }
      return;
    }
    catch (const ZException& e) {
      throw ZException(
        fmt::format("Try write file {} as '{}' format, failed: {}", filename, it->second->fullName(), e.what()));
    }
  }
}

void ZImgIO::writeImg(const QString& filename,
                      const ZImgSliceProvider& img,
                      FileFormat format,
                      const ZImgWriteParameters& paras)
{
  if (img.imgInfo().isEmpty()) {
    throw ZException("Can not write empty image.");
  }

  if (format == FileFormat::Unknown) {
    std::vector<ZImgFormat*> writers = getSupportedWriter(filename);
    if (writers.empty()) {
      throw ZException(fmt::format("Write file {} is not supported", filename));
    } else {
      std::string error;
      for (auto writer : writers) {
        try {
          if (filename.endsWith(".mhd", Qt::CaseInsensitive)) {
            writer->writeImg(filename, img, paras);
          } else {
            auto tfn = getTemporaryFilename(filename);
            writer->writeImg(tfn, img, paras);
            renameFile(tfn, filename);
          }
          return;
        }
        catch (const ZException& e) {
          fmt::format_to(std::back_inserter(error),
                         "\nTry write {} as '{}' format, failed: {}",
                         filename,
                         writer->fullName(),
                         e.what());
        }
      }
      throw ZException(error);
    }
  } else {
    auto it = m_ioFormats.find(format);
    if (it == m_ioFormats.end()) {
      throw ZException(fmt::format("Write format '{}' is not supported", static_cast<int>(format)));
    }
    CHECK(it->second);
    if (!it->second->supportWrite()) {
      throw ZException(fmt::format("Write format '{}' is not supported", it->second->fullName()));
    }
    try {
      if (format == FileFormat::MetaImage) {
        it->second->writeImg(filename, img, paras);
      } else {
        auto tfn = getTemporaryFilename(filename);
        it->second->writeImg(tfn, img, paras);
        renameFile(tfn, filename);
      }
      return;
    }
    catch (const ZException& e) {
      throw ZException(
        fmt::format("Try write file {} as '{}' format, failed: {}", filename, it->second->fullName(), e.what()));
    }
  }
}

void ZImgIO::writeImg(const QString& filename,
                      const ZImgBlockProvider& img,
                      FileFormat format,
                      const ZImgWriteParameters& paras)
{
  if (img.imgInfo().isEmpty()) {
    throw ZException("Can not write empty image.");
  }

  if (format == FileFormat::Unknown) {
    std::vector<ZImgFormat*> writers = getSupportedWriter(filename);
    if (writers.empty()) {
      throw ZException(fmt::format("Write file {} is not supported", filename));
    } else {
      std::string error;
      for (auto writer : writers) {
        try {
          if (filename.endsWith(".mhd", Qt::CaseInsensitive)) {
            writer->writeImg(filename, img, paras);
          } else {
            auto tfn = getTemporaryFilename(filename);
            writer->writeImg(tfn, img, paras);
            renameFile(tfn, filename);
          }
          return;
        }
        catch (const ZException& e) {
          fmt::format_to(std::back_inserter(error),
                         "\nTry write {} as '{}' format, failed: {}",
                         filename,
                         writer->fullName(),
                         e.what());
        }
      }
      throw ZException(error);
    }
  } else {
    auto it = m_ioFormats.find(format);
    if (it == m_ioFormats.end()) {
      throw ZException(fmt::format("Write format '{}' is not supported", static_cast<int>(format)));
    }
    CHECK(it->second);
    if (!it->second->supportWrite()) {
      throw ZException(fmt::format("Write format '{}' is not supported", it->second->fullName()));
    }
    try {
      if (format == FileFormat::MetaImage) {
        it->second->writeImg(filename, img, paras);
      } else {
        auto tfn = getTemporaryFilename(filename);
        it->second->writeImg(tfn, img, paras);
        renameFile(tfn, filename);
      }
      return;
    }
    catch (const ZException& e) {
      throw ZException(
        fmt::format("Try write file {} as '{}' format, failed: {}", filename, it->second->fullName(), e.what()));
    }
  }
}

void ZImgIO::getQtReadNameFilter(QStringList& filters, std::vector<FileFormat>& formats) const
{
  filters.clear();
  formats.clear();
  formats.push_back(FileFormat::Unknown); // for filter 'all'

  QString all = "Images";
  QStringList lst;
  for (const auto& fmt : m_ioFormats) {
    if (fmt.second->supportRead()) {
      QString filter = QString("*.") + fmt.second->extensions().join(" *.");
      lst.push_back(filter);

      filter = fmt.second->fullName() + QString(" (*.") + fmt.second->extensions().join(" *.") + QString(")");
      filters.push_back(filter);
      formats.push_back(fmt.first);
    }
  }
  all += " (";
  all += lst.join(" ");
  all += ")";
  filters.prepend(all);
}

QStringList ZImgIO::readExtensions() const
{
  QStringList extensions;
  for (const auto& fmt : m_ioFormats) {
    if (!fmt.second || !fmt.second->supportRead()) {
      continue;
    }
    for (const QString& ext : fmt.second->extensions()) {
      const QString trimmed = ext.trimmed();
      if (trimmed.isEmpty()) {
        continue;
      }
      bool exists = false;
      for (const auto& existing : extensions) {
        if (existing.compare(trimmed, Qt::CaseInsensitive) == 0) {
          exists = true;
          break;
        }
      }
      if (!exists) {
        extensions.push_back(trimmed);
      }
    }
  }
  std::sort(extensions.begin(), extensions.end(), [](const QString& a, const QString& b) {
    return a.compare(b, Qt::CaseInsensitive) < 0;
  });
  return extensions;
}

void ZImgIO::getQtWriteNameFilter(QStringList& filters,
                                  std::vector<FileFormat>& formats,
                                  std::vector<Compression>& comps) const
{
  filters.clear();
  formats.clear();
  comps.clear();
  for (const auto& fmt : m_ioFormats) {
    if (fmt.second->supportWrite()) {
      QString filter = fmt.second->fullName() + QString(" (*.") + fmt.second->extensions().join(" *.") + QString(")");
      if (fmt.first == FileFormat::OmeTiff || fmt.first == FileFormat::Tiff) {
        QString flt = QString("LZW Compressed ") + filter; // todo: use custom dialog and set compression as option
        filters.push_back(flt);
        formats.push_back(fmt.first);
        comps.push_back(Compression::LZW);
        flt = QString("ADOBE DEFLATE Compressed ") + filter;
        filters.push_back(flt);
        formats.push_back(fmt.first);
        comps.push_back(Compression::ADOBE_DEFLATE);
      }
      if (fmt.first == FileFormat::MetaImage) {
        QString flt = QString("Compressed ") + filter; // todo: use custom dialog and set compression as option
        filters.push_back(flt);
        formats.push_back(fmt.first);
        comps.push_back(Compression::AUTO);
        filters.push_back(filter);
        formats.push_back(fmt.first);
        comps.push_back(Compression::NONE);
      } else {
        filters.push_back(filter);
        formats.push_back(fmt.first);
        comps.push_back(Compression::AUTO);
      }
    }
  }
}

bool ZImgIO::fileExtensionReadSupported(const QString& filename) const
{
  for (const auto& fmt : m_ioFormats) {
    if (fmt.second->canRead(filename)) {
      return true;
    }
  }
  return false;
}

bool ZImgIO::fileExtensionWriteSupported(const QString& filename) const
{
  for (const auto& fmt : m_ioFormats) {
    if (fmt.second->canWrite(filename)) {
      return true;
    }
  }
  return false;
}

std::vector<ZImgFormat*> ZImgIO::getSupportedReader(const QString& filename) const
{
  std::vector<ZImgFormat*> res;
  for (const auto& fmt : m_ioFormats) {
    if (fmt.second->canRead(filename)) {
      res.push_back(fmt.second.get());
    }
  }
  return res;
}

std::vector<ZImgFormat*> ZImgIO::getSupportedWriter(const QString& filename) const
{
  std::vector<ZImgFormat*> res;
  for (const auto& fmt : m_ioFormats) {
    if (fmt.second->canWrite(filename)) {
      res.push_back(fmt.second.get());
    }
  }
  return res;
}

} // namespace nim
