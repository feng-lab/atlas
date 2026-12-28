#include "z3dimg.h"
#include "z3dpagedinterpolation.h"
#include "z3dpagedshader.h"
#include "zcommandlineflags.h"

#include "z3dshaderprogram.h"
#include "z3dgpuinfo.h"
#include "z3dperfcollector.h"
#include "z3drenderglobalstate.h"
#include "z3dtexture.h"
#include "z3dvolumerefinement.h"
#include "zvulkanimageblockuploader.h"
#include "zbenchtimer.h"
#include "zcancellation.h"
#include "zcpuinfo.h"
#include "zimgcache.h"
#include "zpagingmemory.h"
#include "zneuroglancerprecomputed.h"
#include <folly/OperationCancelled.h>
#include <folly/coro/Collect.h>
#include <folly/concurrency/UnboundedQueue.h>
#include <folly/MPMCQueue.h>
#include <folly/executors/ThreadPoolExecutor.h>
#include <folly/coro/BlockingWait.h>
#include <folly/coro/FutureUtil.h>
#include <boost/unordered/unordered_flat_set.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <chrono>
#include <cstddef>
#include <exception>
#include <limits>
#include <memory>
#include <string>
#include <utility>
#include <vector>

ABSL_FLAG(uint32_t,
          atlas_log_folly_global_executor_status_interval_in_seconds,
          5,
          "Interval in seconds for logging folly global executor status during waiting, default is 5");

ABSL_FLAG(
  uint32_t,
  atlas_3d_paging_queue_poll_interval_ms,
  50,
  "Polling interval in milliseconds while waiting for 3D paging block reads (lower improves cancellation responsiveness), default is 50ms");

ABSL_FLAG(
  uint32_t,
  atlas_ng_precomputed_3d_max_concurrent_block_reads,
  256,
  "Maximum number of concurrent Neuroglancer block read tasks during 3D paging (limits network pressure and speeds up cancellation), default is 256");

ABSL_FLAG(uint32_t,
          atlas_3d_paging_lod_stats_log_interval_ms,
          500,
          "Minimum interval in milliseconds between rate-limited per-LOD paging statistics logs, default is 500ms");

ABSL_FLAG(uint32_t,
          atlas_number_of_blocks_to_use_PBO_threashold,
          0,
          "Use PBO when number of blocks to upload is larger than this threshold, default is 0");

ABSL_FLAG(uint32_t,
          atlas_3d_preview_max_dimension,
          512,
          "Maximum per-axis dimension of the preloaded 3D preview volume when paging is active. "
          "This does not affect whether a volume is considered GPU-fit; that decision still uses "
          "getDataScaleForTexture().");

ABSL_FLAG(
  uint32_t,
  atlas_image_block_size,
  64,
  "define the width, height, and depth of image blocks in the 3D image cache system, can be 64 (default), 128, 256 or 512");

ABSL_DECLARE_FLAG(double, atlas_image_cache_memory_proportion);
ABSL_DECLARE_FLAG(double, atlas_image_region_cache_memory_proportion);

namespace nim {

namespace {

constexpr std::array<uint32_t, 4> kSupportedImageBlockNominalSizes{64u, 128u, 256u, 512u};
constexpr uint32_t kDefaultImageBlockNominalSize = kSupportedImageBlockNominalSizes.front();

bool isSupportedImageBlockNominalSize(uint32_t imageBlockSize)
{
  return std::ranges::find(kSupportedImageBlockNominalSizes, imageBlockSize) != kSupportedImageBlockNominalSizes.end();
}

uint32_t normalizeImageBlockNominalSize(uint32_t imageBlockSize)
{
  if (isSupportedImageBlockNominalSize(imageBlockSize)) {
    return imageBlockSize;
  }

  LOG(INFO) << fmt::format("atlas_image_block_size {} is not supported, use {}",
                           imageBlockSize,
                           kDefaultImageBlockNominalSize);
  return kDefaultImageBlockNominalSize;
}

std::vector<uint32_t> imageBlockNominalSizeCandidates(uint32_t imageBlockSize)
{
  const auto first = std::ranges::find(kSupportedImageBlockNominalSizes, imageBlockSize);
  CHECK(first != kSupportedImageBlockNominalSizes.end()) << "unsupported normalized image block size";
  return std::vector<uint32_t>(first, kSupportedImageBlockNominalSizes.end());
}

std::string formatImageBlockNominalSizes(const std::vector<uint32_t>& imageBlockSizes)
{
  fmt::memory_buffer buffer;
  for (uint32_t imageBlockSize : imageBlockSizes) {
    if (buffer.size() != 0u) {
      fmt::format_to(std::back_inserter(buffer), ", ");
    }
    fmt::format_to(std::back_inserter(buffer), "{}", imageBlockSize);
  }
  return fmt::to_string(buffer);
}

bool equalUvec3(const glm::uvec3& lhs, const glm::uvec3& rhs)
{
  return lhs.x == rhs.x && lhs.y == rhs.y && lhs.z == rhs.z;
}

std::unique_ptr<Z3DTexture> createChannelTexture(const ZImg& image)
{
  glm::uvec3 dimensions(image.width(), image.height(), image.depth());

  GLenum format = GL_RED;
  GLint internalFormat = GLint(GL_R8);
  GLenum dataType = GL_UNSIGNED_BYTE;

  if (image.isType<uint8_t>()) {
    internalFormat = GLint(GL_R8);
    dataType = GL_UNSIGNED_BYTE;
  } else if (image.isType<uint16_t>()) {
    internalFormat = GLint(GL_R16);
    dataType = GL_UNSIGNED_SHORT;
  } else if (image.isType<float>()) {
    internalFormat = GLint(GL_R32F);
    dataType = GL_FLOAT;
  } else {
    LOG(ERROR) << "Unsupported volume voxel format for channel texture.";
    return nullptr;
  }

  // Raycasting, colormap slices and paged previews share this linear sampler.
  // Changing a filter on bind would also change subsequent draws using this texture.
  // For 3D resident volumes, prefer an explicit zero border to avoid driver-dependent
  // edge replication differences during linear filtering in the fast raycaster path.
  // Keep 2D textures on edge clamp so we do not change slice/image behavior here.
  const GLint wrap = dimensions.z > 1 ? GLint(GL_CLAMP_TO_BORDER) : GLint(GL_CLAMP_TO_EDGE);
  auto texture = std::make_unique<Z3DTexture>(internalFormat,
                                              dimensions,
                                              format,
                                              dataType,
                                              image.channelData(0),
                                              GLint(GL_LINEAR),
                                              GLint(GL_LINEAR),
                                              wrap);
  if (wrap == GLint(GL_CLAMP_TO_BORDER)) {
    texture->setBorderColor(glm::vec4(0.0f));
  }
  return texture;
}

std::array<size_t, 3> bestRatioAtMost(const std::vector<std::array<size_t, 3>>& candidates,
                                      const std::array<size_t, 3>& requested)
{
  std::array<size_t, 3> best = {1, 1, 1};
  size_t bestSum = 3;
  for (const auto& ratio : candidates) {
    if (ratio[0] <= requested[0] && ratio[1] <= requested[1] && ratio[2] <= requested[2]) {
      const size_t sum = ratio[0] + ratio[1] + ratio[2];
      if (sum > bestSum) {
        best = ratio;
        bestSum = sum;
      }
    }
  }
  return best;
}

double cappedAxisScale(size_t dim, uint32_t maxDim)
{
  CHECK_GT(maxDim, 0u) << "atlas_3d_preview_max_dimension must be > 0";
  return dim <= maxDim ? 1.0 : static_cast<double>(maxDim) / static_cast<double>(dim);
}

std::shared_ptr<const ZImg> sharedR8Channel(const std::shared_ptr<const ZImg>& source, size_t channel)
{
  CHECK(source);
  if (source->numChannels() == 1 && source->validBitCount() == 0) {
    return source;
  }

  // createView borrows its pixels. Histogram and upload consumers can outlive
  // both the cache entry and the volume that requested this channel.
  struct ChannelView
  {
    std::shared_ptr<const ZImg> owner;
    ZImg view;
  };
  auto storage = std::make_shared<ChannelView>(source, source->createView(static_cast<index_t>(channel), 0));
  // Match convertTo<uint8_t>() without changing the source's valid bit count.
  storage->view.infoRef().setVoxelFormat<uint8_t>();
  return {storage, &storage->view};
}

} // namespace

Z3DImg::Z3DImg(const ZImgPack& imgPack,
               const glm::vec3& scale,
               const std::vector<glm::dvec2>& displayRanges,
               Z3DPagingCacheBudget pagingCacheBudget)
  : m_imgPack(imgPack)
  , m_channelDisplayRanges(displayRanges)
  , m_pagingCacheBudget(pagingCacheBudget)
{
  for (const auto& dr : m_channelDisplayRanges) {
    VLOG(1) << dr;
  }
  const ZImgInfo& info = m_imgPack.imgInfo();
  double fitWidthScale = 1.0;
  double fitHeightScale = 1.0;
  double fitDepthScale = 1.0;
  // Keep the resident-vs-paged decision tied to actual GPU-fit limits, not the preview heuristic.
  Z3DGpuInfo::instance()
    .getDataScaleForTexture(info.width, info.height, info.depth, fitWidthScale, fitHeightScale, fitDepthScale);
  m_isVolumeDownsampled = fitWidthScale != 1.0 || fitHeightScale != 1.0 || fitDepthScale != 1.0;

  m_widthScale = fitWidthScale;
  m_heightScale = fitHeightScale;
  m_depthScale = fitDepthScale;
  if (m_isVolumeDownsampled && info.depth > 1) {
    // For paged 3D data, keep the preview policy separate from the resident-fit decision.
    // The fit scales answer "does the full volume fit the GPU natively?".
    // The preview scales answer "how large should the fast preview volume be?".
    // Reusing fitScale for preview can make extreme-aspect volumes unnecessarily tiny.
    const uint32_t previewMaxDimension = absl::GetFlag(FLAGS_atlas_3d_preview_max_dimension);
    m_widthScale = cappedAxisScale(info.width, previewMaxDimension);
    m_heightScale = cappedAxisScale(info.height, previewMaxDimension);
    m_depthScale = cappedAxisScale(info.depth, previewMaxDimension);
  }

  VLOG(1) << "3D image fit scales: (" << fitWidthScale << ", " << fitHeightScale << ", " << fitDepthScale
          << "), preview scales: (" << m_widthScale << ", " << m_heightScale << ", " << m_depthScale
          << "), paged=" << m_isVolumeDownsampled;

  m_volumeDimension = glm::uvec3(info.width * m_widthScale, info.height * m_heightScale, info.depth * m_depthScale);
  m_volumeSpacing = glm::vec3(1.f / m_widthScale, 1.f / m_heightScale, 1.f / m_depthScale);

  m_nChannels = m_imgPack.imgInfo().numChannels;
  m_volumeGenerations.assign(m_nChannels, 0);
  m_pageCacheGenerations.assign(m_nChannels, 0);
  m_PBO.reset();
  m_lastPagingLodStatsLogTimes.assign(m_nChannels, std::chrono::steady_clock::time_point{});

#if 0
  // shader limit is 20 channels
  // limited by Max FS Texture Image Units
  // see https://www.opengl.org/wiki/Shader#Resource_limitations
  size_t maxPossibleChannels = std::min(20, (Z3DGpuInfoInstance.maxTextureImageUnits() - 4) / 2);
#else
  size_t maxPossibleChannels = Z3DGpuInfo::instance().maxArrayTextureLayers();
#endif
  if (m_nChannels > maxPossibleChannels) {
    QString errMsg =
      QString("Due to hardware limit, only first %1 channels of this image will be shown").arg(maxPossibleChannels);
    LOG(WARNING) << errMsg;
    m_nChannels = maxPossibleChannels;
  }

  if (m_isVolumeDownsampled) {
    const uint32_t imageBlockSize = normalizeImageBlockNominalSize(absl::GetFlag(FLAGS_atlas_image_block_size));
    m_imageBlockSize = glm::uvec3(imageBlockSize) - m_imageBlockSizePad;

    setScale(scale);

    const double readShare = 1.0 - ZPagingMemory::transientReservePercent / 100.0 -
                             absl::GetFlag(FLAGS_atlas_image_cache_memory_proportion) -
                             absl::GetFlag(FLAGS_atlas_image_region_cache_memory_proportion);
    const auto calculatedBlockUploadingBatchSize =
      std::round(ZCpuInfo::instance().nPhysicalRAM * readShare / (1.9 * 1024 * 1024 * 1024)) * 100.;
    m_blockUploadingBatchSize = static_cast<size_t>(std::clamp(calculatedBlockUploadingBatchSize, 100., 32768.));
    LOG(INFO) << fmt::format("use block uploading batch size: {}", m_blockUploadingBatchSize);
  }
}

Z3DImg::~Z3DImg()
{
  for (auto& callback : m_destructionCallbacks) {
    if (callback) {
      callback();
    }
  }
}

std::string Z3DImg::samplerType() const
{
  if (is3DData()) {
    return "sampler3D";
  }

  return "sampler2D";
}

std::shared_ptr<const ZImg> Z3DImg::channelImageShared(size_t c) const
{
  CHECK_LT(c, m_channelResources.size());
  CHECK(m_channelResources[c].image != nullptr);
  return m_channelResources[c].image;
}

Z3DTexture* Z3DImg::channelTexture(size_t c) const
{
  CHECK_LT(c, m_channelResources.size());
  auto& channel = const_cast<Z3DImg*>(this)->m_channelResources[c];
  CHECK(channel.image != nullptr);
  const uint64_t generation = c < m_volumeGenerations.size() ? m_volumeGenerations[c] : 0;
  if (!channel.texture || channel.textureGeneration != generation) {
    channel.texture = createChannelTexture(*channel.image);
    CHECK(channel.texture != nullptr) << "Failed to create channel texture.";
    channel.textureGeneration = generation;
  }
  return channel.texture.get();
}

glm::uvec3 Z3DImg::channelDimensions(size_t c) const
{
  CHECK_LT(c, m_channelResources.size());
  return m_channelResources[c].dimensions;
}

uint64_t Z3DImg::volumeGeneration(size_t c) const
{
  if (c < m_volumeGenerations.size()) {
    return m_volumeGenerations[c];
  }
  return 0;
}

void Z3DImg::addDestructionCallback(std::function<void()> callback)
{
  m_destructionCallbacks.emplace_back(std::move(callback));
}

glm::uvec3 Z3DImg::imageCacheSize() const
{
  return m_imageCacheNumBlocks * imageBlockExtent();
}

glm::uvec3 Z3DImg::imageCacheSize(size_t c) const
{
  return m_channelCacheLayouts[c].grid * imageBlockExtent();
}

size_t Z3DImg::imageBlockByteSize() const
{
  const glm::uvec3 extent = imageBlockExtent();
  const ZImgInfo info(extent.x, extent.y, extent.z, 1);
  return info.byteNumber();
}

void Z3DImg::setScale(const glm::vec3& scale)
{
  if (!m_isVolumeDownsampled) {
    return;
  }

  const ZImgInfo& info = m_imgPack.imgInfo();

  // Invariant: the paging LOD hierarchy should be stable for datasets that provide
  // physical voxel spacing. Many pyramidal formats use anisotropic steps (e.g. 2x2x1)
  // to respect voxel sizes; tying LOD generation to a user-controlled transform scale
  // can cause ratio mismatches and unnecessary resampling.
  //
  // Therefore:
  // - If voxel size is available, derive LOD anisotropy from voxelSize{X,Y,Z}.
  // - Otherwise (no physical spacing), preserve legacy behavior and derive anisotropy
  //   from the user-provided scale.
  const bool hasPhysicalVoxelSize =
    info.voxelSizeUnit != VoxelSizeUnit::none && std::isfinite(info.voxelSizeX) && std::isfinite(info.voxelSizeY) &&
    std::isfinite(info.voxelSizeZ) && info.voxelSizeX > 0.0 && info.voxelSizeY > 0.0 && info.voxelSizeZ > 0.0;

  glm::dvec3 imgDim = glm::dvec3(info.width, info.height, info.depth);
  glm::dvec3 relativeResolution = [&]() -> glm::dvec3 {
    if (hasPhysicalVoxelSize) {
      const double xy = std::max(info.voxelSizeX, info.voxelSizeY);
      CHECK(std::isfinite(xy) && xy > 0.0);
      return glm::dvec3(xy, xy, info.voxelSizeZ);
    }
    return glm::dvec3(glm::abs(scale));
  }();
  // make x and y scales same
  relativeResolution.x = std::max(relativeResolution.x, relativeResolution.y);
  relativeResolution.y = relativeResolution.x;

  double minRes = std::min(std::min(relativeResolution.x, relativeResolution.y), relativeResolution.z);
  relativeResolution /= minRes;

  std::vector<size_t> sortedIndex = argSort(&relativeResolution[0], &relativeResolution[0] + 3);
  const std::vector<size_t> baseStayRounds = [&]() {
    std::vector<size_t> stayRounds(3, 0);
    CHECK(relativeResolution[sortedIndex[0]] == 1.0);
    for (size_t i = 1; i < 3; ++i) {
      double res = relativeResolution[sortedIndex[0]];
      while (true) {
        if (res * 2 < relativeResolution[sortedIndex[i]]) {
          res *= 2;
          ++stayRounds[sortedIndex[i]];
        } else {
          if ((res * 2 - relativeResolution[sortedIndex[i]]) < (relativeResolution[sortedIndex[i]] - res)) {
            ++stayRounds[sortedIndex[i]];
          }
          break;
        }
      }
    }
    return stayRounds;
  }();

  const auto buildLevelScales = [&](size_t requestedNumLevels) {
    std::vector<glm::uvec3> out;
    out.resize(requestedNumLevels);
    std::vector<size_t> stayRounds = baseStayRounds;
    for (size_t l = 0; l < requestedNumLevels; ++l) {
      if (l == 0) {
        out[l] = glm::uvec3(1, 1, 1);
      } else {
        if (stayRounds[sortedIndex[2]] > stayRounds[sortedIndex[1]]) {
          --stayRounds[sortedIndex[2]];
          out[l][sortedIndex[2]] = out[l - 1][sortedIndex[2]];
          out[l][sortedIndex[1]] = out[l - 1][sortedIndex[1]] * 2;
          out[l][sortedIndex[0]] = out[l - 1][sortedIndex[0]] * 2;
        } else if (stayRounds[sortedIndex[2]] > 0) {
          CHECK(stayRounds[sortedIndex[2]] == stayRounds[sortedIndex[1]]);
          --stayRounds[sortedIndex[2]];
          --stayRounds[sortedIndex[1]];
          out[l][sortedIndex[2]] = out[l - 1][sortedIndex[2]];
          out[l][sortedIndex[1]] = out[l - 1][sortedIndex[1]];
          out[l][sortedIndex[0]] = out[l - 1][sortedIndex[0]] * 2;
        } else {
          out[l] = out[l - 1] * 2_u32;
        }
      }
      CHECK(out[l].x == out[l].y);
    }
    return out;
  };

  // Determine the effective number of LOD levels after clamping the coarsest
  // level to the preloaded downsampled volume (m_volumeDimension).
  const glm::vec3 absScale = glm::abs(scale);
  const glm::vec3 candidateVolumeVoxelWorldDimension = absScale * m_volumeSpacing;
  const float candidateVolumeVoxelWorldSize = std::max(std::max(candidateVolumeVoxelWorldDimension.x,
                                                                candidateVolumeVoxelWorldDimension.y),
                                                       candidateVolumeVoxelWorldDimension.z);

  const auto clampToPreview = [&](const glm::uvec3& levelScale) {
    if (hasPhysicalVoxelSize) {
      // Physical-resolution mode: clamp based purely on voxel-downsample factors, independent of
      // user transform scale. This keeps the paging hierarchy stable.
      const glm::vec3 levelScaleF(levelScale);
      return levelScaleF.x >= m_volumeSpacing.x && levelScaleF.y >= m_volumeSpacing.y &&
             levelScaleF.z >= m_volumeSpacing.z;
    }
    const glm::vec3 voxelWorldDim = absScale * glm::vec3(levelScale);
    const float voxelWorldSize = std::min(std::min(voxelWorldDim.x, voxelWorldDim.y), voxelWorldDim.z);
    return voxelWorldSize > candidateVolumeVoxelWorldSize;
  };

  enum class LayoutFailure
  {
    None,
    BlockIdDomain,
    PageDirectoryTexture
  };

  struct PagingLayout
  {
    uint32_t nominalImageBlockSize = 0;
    glm::uvec3 imageBlockSize = glm::uvec3(0);
    size_t numLevels = 1;
    size_t numImageBlocks = 0;
    size_t numPageTableBlocks = 0;
    glm::uvec3 pageDirectorySize = glm::uvec3(0);
    std::vector<glm::uvec3> levelScales;
    std::vector<glm::uvec3> imageDimensions;
    std::vector<glm::uvec3> pageTableDimensions;
    std::vector<glm::uvec3> pageDirectoryDimensions;
    std::vector<glm::uvec3> posToBlockIDs;
    std::vector<glm::uvec3> pageDirectoryBases;
    std::vector<glm::vec3> voxelWorldDimensions;
    std::vector<float> voxelWorldSizes;
    LayoutFailure failure = LayoutFailure::None;
    std::string failureMessage;
  };

  const auto failLayout = [](PagingLayout& layout, LayoutFailure failure, std::string message) {
    layout.failure = failure;
    layout.failureMessage = std::move(message);
    return layout;
  };

  const auto buildLayout = [&](uint32_t nominalImageBlockSize) {
    PagingLayout layout;
    layout.nominalImageBlockSize = nominalImageBlockSize;
    layout.imageBlockSize = glm::uvec3(nominalImageBlockSize) - m_imageBlockSizePad;

    glm::dvec3 scaledImgDim = imgDim * relativeResolution;
    const glm::dvec3 levels = glm::ceil(glm::log2(scaledImgDim / glm::dvec3(layout.imageBlockSize))) + 1.0;
    const double maxLevels = std::max(std::max(levels.x, levels.y), levels.z);
    CHECK(std::isfinite(maxLevels) && maxLevels > 0.0) << "invalid 3D paging LOD count";
    const size_t requestedNumLevels = static_cast<size_t>(maxLevels);

    layout.numLevels = requestedNumLevels;
    layout.levelScales = buildLevelScales(requestedNumLevels);
    layout.imageDimensions.resize(requestedNumLevels);
    layout.pageTableDimensions.resize(requestedNumLevels);
    layout.pageDirectoryDimensions.resize(requestedNumLevels);
    layout.posToBlockIDs.resize(requestedNumLevels);
    layout.pageDirectoryBases.resize(requestedNumLevels);
    layout.voxelWorldDimensions.resize(requestedNumLevels);
    layout.voxelWorldSizes.resize(requestedNumLevels);

    constexpr uint64_t maxBlockId = std::numeric_limits<uint32_t>::max();
    const uint32_t max3DTextureSize = Z3DGpuInfo::instance().max3DTextureSize();

    for (size_t l = 0; l < requestedNumLevels; ++l) {
      const glm::uvec3& levelScale = layout.levelScales[l];
      layout.voxelWorldDimensions[l] = absScale * glm::vec3(levelScale);
      layout.voxelWorldSizes[l] = std::min(std::min(layout.voxelWorldDimensions[l].x, layout.voxelWorldDimensions[l].y),
                                           layout.voxelWorldDimensions[l].z);

      if (clampToPreview(levelScale)) {
        layout.numLevels = l + 1;
        layout.imageDimensions[l] = m_volumeDimension;
        layout.voxelWorldDimensions[l] = candidateVolumeVoxelWorldDimension;
        layout.voxelWorldSizes[l] = candidateVolumeVoxelWorldSize;
        layout.pageTableDimensions[l] = glm::uvec3(0);
        layout.pageDirectoryDimensions[l] = glm::uvec3(0);
        if (layout.numImageBlocks >= maxBlockId) {
          return failLayout(
            layout,
            LayoutFailure::BlockIdDomain,
            fmt::format("3D paging needs {} logical image blocks before preview level {}", layout.numImageBlocks, l));
        }
        layout.posToBlockIDs[l] = glm::uvec3(static_cast<uint32_t>(1 + layout.numImageBlocks), 0, 0);
        layout.pageDirectoryBases[l] = glm::uvec3(std::numeric_limits<uint32_t>::max());
        break;
      }

      const std::array<uint64_t, 3> imageDimensions = {
        (static_cast<uint64_t>(info.width) + levelScale.x - 1u) / levelScale.x,
        (static_cast<uint64_t>(info.height) + levelScale.y - 1u) / levelScale.y,
        (static_cast<uint64_t>(info.depth) + levelScale.z - 1u) / levelScale.z};
      if (imageDimensions[0] > std::numeric_limits<uint32_t>::max() ||
          imageDimensions[1] > std::numeric_limits<uint32_t>::max() ||
          imageDimensions[2] > std::numeric_limits<uint32_t>::max()) {
        return failLayout(layout,
                          LayoutFailure::BlockIdDomain,
                          fmt::format("3D paging level {} image dimensions ({}, {}, {}) exceed 32-bit metadata fields",
                                      l,
                                      imageDimensions[0],
                                      imageDimensions[1],
                                      imageDimensions[2]));
      }
      layout.imageDimensions[l] = glm::uvec3(static_cast<uint32_t>(imageDimensions[0]),
                                             static_cast<uint32_t>(imageDimensions[1]),
                                             static_cast<uint32_t>(imageDimensions[2]));

      const std::array<uint64_t, 3> pageTableDimensions = {
        (imageDimensions[0] + layout.imageBlockSize.x - 1u) / layout.imageBlockSize.x,
        (imageDimensions[1] + layout.imageBlockSize.y - 1u) / layout.imageBlockSize.y,
        (imageDimensions[2] + layout.imageBlockSize.z - 1u) / layout.imageBlockSize.z};
      if (pageTableDimensions[0] > std::numeric_limits<uint32_t>::max() ||
          pageTableDimensions[1] > std::numeric_limits<uint32_t>::max() ||
          pageTableDimensions[2] > std::numeric_limits<uint32_t>::max()) {
        return failLayout(
          layout,
          LayoutFailure::BlockIdDomain,
          fmt::format("3D paging level {} page-table dimensions ({}, {}, {}) exceed 32-bit metadata fields",
                      l,
                      pageTableDimensions[0],
                      pageTableDimensions[1],
                      pageTableDimensions[2]));
      }
      layout.pageTableDimensions[l] = glm::uvec3(static_cast<uint32_t>(pageTableDimensions[0]),
                                                 static_cast<uint32_t>(pageTableDimensions[1]),
                                                 static_cast<uint32_t>(pageTableDimensions[2]));

      const std::array<uint64_t, 3> pageDirectoryDimensions = {
        (pageTableDimensions[0] + m_pageTableBlockSize.x - 1u) / m_pageTableBlockSize.x,
        (pageTableDimensions[1] + m_pageTableBlockSize.y - 1u) / m_pageTableBlockSize.y,
        (pageTableDimensions[2] + m_pageTableBlockSize.z - 1u) / m_pageTableBlockSize.z};
      if (pageDirectoryDimensions[0] > std::numeric_limits<uint32_t>::max() ||
          pageDirectoryDimensions[1] > std::numeric_limits<uint32_t>::max() ||
          pageDirectoryDimensions[2] > std::numeric_limits<uint32_t>::max()) {
        return failLayout(
          layout,
          LayoutFailure::PageDirectoryTexture,
          fmt::format("3D paging level {} page-directory dimensions ({}, {}, {}) exceed 32-bit metadata fields",
                      l,
                      pageDirectoryDimensions[0],
                      pageDirectoryDimensions[1],
                      pageDirectoryDimensions[2]));
      }
      if (pageDirectoryDimensions[0] > max3DTextureSize || pageDirectoryDimensions[1] > max3DTextureSize ||
          pageDirectoryDimensions[2] > max3DTextureSize) {
        return failLayout(
          layout,
          LayoutFailure::PageDirectoryTexture,
          fmt::format("3D paging level {} page-directory dimensions ({}, {}, {}) exceed max 3D texture size {}",
                      l,
                      pageDirectoryDimensions[0],
                      pageDirectoryDimensions[1],
                      pageDirectoryDimensions[2],
                      max3DTextureSize));
      }
      layout.pageDirectoryDimensions[l] = glm::uvec3(static_cast<uint32_t>(pageDirectoryDimensions[0]),
                                                     static_cast<uint32_t>(pageDirectoryDimensions[1]),
                                                     static_cast<uint32_t>(pageDirectoryDimensions[2]));

      if (pageTableDimensions[0] != 0u && pageTableDimensions[1] > maxBlockId / pageTableDimensions[0]) {
        return failLayout(layout,
                          LayoutFailure::BlockIdDomain,
                          fmt::format("3D paging level {} block-ID Z stride exceeds the 32-bit block-ID domain", l));
      }
      const uint64_t blockIDStrideZ = pageTableDimensions[0] * pageTableDimensions[1];
      if (blockIDStrideZ > maxBlockId) {
        return failLayout(
          layout,
          LayoutFailure::BlockIdDomain,
          fmt::format("3D paging level {} block-ID Z stride {} exceeds the 32-bit block-ID domain", l, blockIDStrideZ));
      }
      if (blockIDStrideZ != 0u && pageTableDimensions[2] > std::numeric_limits<uint64_t>::max() / blockIDStrideZ) {
        return failLayout(layout,
                          LayoutFailure::BlockIdDomain,
                          fmt::format("3D paging level {} logical image block count overflows 64-bit accounting", l));
      }
      const uint64_t levelImageBlocks = blockIDStrideZ * pageTableDimensions[2];
      if (levelImageBlocks >= maxBlockId - layout.numImageBlocks) {
        return failLayout(layout,
                          LayoutFailure::BlockIdDomain,
                          fmt::format("3D paging needs {} logical image blocks by level {}",
                                      layout.numImageBlocks + levelImageBlocks,
                                      l));
      }

      const uint64_t firstBlockID = uint64_t{layout.numImageBlocks} + 1u;
      layout.numImageBlocks += static_cast<size_t>(levelImageBlocks);
      layout.numPageTableBlocks += size_t(layout.pageDirectoryDimensions[l].x) * layout.pageDirectoryDimensions[l].y *
                                   layout.pageDirectoryDimensions[l].z;

      layout.posToBlockIDs[l] = glm::uvec3(static_cast<uint32_t>(firstBlockID),
                                           layout.pageTableDimensions[l].x,
                                           static_cast<uint32_t>(blockIDStrideZ));
      if (l == 0) {
        layout.pageDirectoryBases[l] = glm::uvec3(0, 0, 0);
      } else if (l == 1) {
        layout.pageDirectoryBases[l] = layout.pageDirectoryBases[l - 1];
        layout.pageDirectoryBases[l][sortedIndex[1]] += layout.pageDirectoryDimensions[l - 1][sortedIndex[1]];
      } else {
        layout.pageDirectoryBases[l] = layout.pageDirectoryBases[l - 1];
        layout.pageDirectoryBases[l][sortedIndex[0]] += layout.pageDirectoryDimensions[l - 1][sortedIndex[0]];
      }
      layout.pageDirectorySize =
        glm::max(layout.pageDirectorySize, layout.pageDirectoryBases[l] + layout.pageDirectoryDimensions[l]);
      if (layout.pageDirectorySize.x > max3DTextureSize || layout.pageDirectorySize.y > max3DTextureSize ||
          layout.pageDirectorySize.z > max3DTextureSize) {
        return failLayout(layout,
                          LayoutFailure::PageDirectoryTexture,
                          fmt::format("3D paging page-directory size ({}, {}, {}) exceeds max 3D texture size {}",
                                      layout.pageDirectorySize.x,
                                      layout.pageDirectorySize.y,
                                      layout.pageDirectorySize.z,
                                      max3DTextureSize));
      }
    }

    layout.levelScales.resize(layout.numLevels);
    layout.imageDimensions.resize(layout.numLevels);
    layout.pageTableDimensions.resize(layout.numLevels);
    layout.pageDirectoryDimensions.resize(layout.numLevels);
    layout.posToBlockIDs.resize(layout.numLevels);
    layout.pageDirectoryBases.resize(layout.numLevels);
    layout.voxelWorldDimensions.resize(layout.numLevels);
    layout.voxelWorldSizes.resize(layout.numLevels);
    return layout;
  };

  const uint32_t startingNominalImageBlockSize = m_imageBlockSize.x + m_imageBlockSizePad.x;
  const std::vector<uint32_t> nominalImageBlockSizeCandidates =
    imageBlockNominalSizeCandidates(startingNominalImageBlockSize);

  PagingLayout selectedLayout;
  PagingLayout lastFailedLayout;
  bool hasSelectedLayout = false;
  bool hasFailedLayout = false;
  for (const uint32_t nominalImageBlockSize : nominalImageBlockSizeCandidates) {
    PagingLayout candidateLayout = buildLayout(nominalImageBlockSize);
    if (candidateLayout.failure == LayoutFailure::None) {
      selectedLayout = std::move(candidateLayout);
      hasSelectedLayout = true;
      break;
    }
    lastFailedLayout = std::move(candidateLayout);
    hasFailedLayout = true;
  }

  if (!hasSelectedLayout) {
    const std::string triedBlockSizes = formatImageBlockNominalSizes(nominalImageBlockSizeCandidates);
    const std::string reason =
      hasFailedLayout ? lastFailedLayout.failureMessage : "no block-size candidates were tried";
    throw ZException(
      fmt::format("Image ({}) is not supported by 3D paging with atlas_image_block_size candidate(s) [{}]: {}",
                  info,
                  triedBlockSizes,
                  reason));
  }

  if (selectedLayout.nominalImageBlockSize != startingNominalImageBlockSize) {
    const std::string failedReason =
      hasFailedLayout ? lastFailedLayout.failureMessage : "the previous block size failed";
    LOG(WARNING) << fmt::format(
      "Promoting 3D image paging block size from {} to {} because {}. This preserves full-resolution paging "
      "correctness but uses larger bricks.",
      startingNominalImageBlockSize,
      selectedLayout.nominalImageBlockSize,
      failedReason);
  }

  auto isStructureIdentical = [&](const PagingLayout& layout) -> bool {
    if (!equalUvec3(m_imageBlockSize, layout.imageBlockSize) || m_levelScales.empty() ||
        layout.numLevels != m_numLevels) {
      return false;
    }
    for (size_t l = 0; l < layout.numLevels; ++l) {
      if (!equalUvec3(m_levelScales[l], layout.levelScales[l])) {
        return false;
      }
    }
    return true;
  };

  // Fast path: if the LOD hierarchy itself doesn't change, keep page tables / caches intact
  // and only update the world-size metadata used by shaders.
  if (isStructureIdentical(selectedLayout)) {
    if (glm::all(glm::epsilonEqual(candidateVolumeVoxelWorldDimension, m_volumeVoxelWorldDimension, 1e-6f))) {
      return;
    }
    m_volumeVoxelWorldDimension = candidateVolumeVoxelWorldDimension;
    m_volumeVoxelWorldSize = candidateVolumeVoxelWorldSize;
    m_voxelWorldDimensions = selectedLayout.voxelWorldDimensions;
    m_voxelWorldSizes = selectedLayout.voxelWorldSizes;
    return;
  }

  m_imageBlockSize = selectedLayout.imageBlockSize;
  m_numLevels = selectedLayout.numLevels;
  m_volumeVoxelWorldDimension = candidateVolumeVoxelWorldDimension;
  m_volumeVoxelWorldSize = candidateVolumeVoxelWorldSize;
  LOG(INFO) << "volumeDimension: " << m_volumeDimension << " volumeVoxelWorldDimension: " << m_volumeVoxelWorldDimension
            << " volumeVoxelWorldSize: " << m_volumeVoxelWorldSize;

  m_pageDirectorySize = selectedLayout.pageDirectorySize;
  m_levelScales = std::move(selectedLayout.levelScales);
  m_imageDimensions = std::move(selectedLayout.imageDimensions);
  m_pageTableDimensions = std::move(selectedLayout.pageTableDimensions);
  m_pageDirectoryDimensions = std::move(selectedLayout.pageDirectoryDimensions);
  m_posToBlockIDs = std::move(selectedLayout.posToBlockIDs);
  m_pageDirectoryBases = std::move(selectedLayout.pageDirectoryBases);
  m_voxelWorldDimensions = std::move(selectedLayout.voxelWorldDimensions);
  m_voxelWorldSizes = std::move(selectedLayout.voxelWorldSizes);

  m_maxPagedBlockID = static_cast<uint32_t>(selectedLayout.numImageBlocks);
  m_numPageTableBlocks = selectedLayout.numPageTableBlocks;
  LOG(INFO) << "pageDirectorySize: " << m_pageDirectorySize << " numPageTableBlocks: " << m_numPageTableBlocks
            << " numImageBlocks: " << selectedLayout.numImageBlocks << " maxPagedBlockID: " << m_maxPagedBlockID;

  rebuildPagingCaches();

  for (size_t l = 0; l < m_numLevels; ++l) {
    LOG(INFO) << l << " pageDirectoryDimension: " << m_pageDirectoryDimensions[l]
              << " m_pageDirectoryBases: " << m_pageDirectoryBases[l]
              << " pageTableDimension: " << m_pageTableDimensions[l] << " imageDimension: " << m_imageDimensions[l]
              << " levelScale: " << m_levelScales[l] << " posToBlockID: " << m_posToBlockIDs[l]
              << " voxelWorldDimension: " << m_voxelWorldDimensions[l] << " voxelWorldSize: " << m_voxelWorldSizes[l];
  }
}

void Z3DImg::setBlockIDGeometryUniforms(Z3DShaderProgram& shader) const
{
  shader.setUniformArray("image_dimensions", m_imageDimensions.data(), m_numLevels);
  shader.setUniformArray("voxel_world_sizes", m_voxelWorldSizes.data(), m_numLevels);
  shader.setUniform("image_block_size", m_imageBlockSize);
  shader.setUniformArray("pos_to_block_ids", m_posToBlockIDs.data(), m_numLevels);
}

void Z3DImg::bindFullResBlockIDsShader(Z3DShaderProgram& shader, size_t c) const
{
  const_cast<Z3DImg*>(this)->ensureGLPagingTexturesForChannel(c);
  CHECK(m_channelPageDirectoryTextures[c] != nullptr);
  CHECK(m_channelPageTableCacheTextures[c] != nullptr);

  shader.setUniformArray("page_directory_bases", m_pageDirectoryBases.data(), m_numLevels);
  shader.setUniform("page_table_block_size", m_pageTableBlockSize);
  setBlockIDGeometryUniforms(shader);

  shader.bindTexture("page_directory", m_channelPageDirectoryTextures[c].get());
  shader.bindTexture("page_table_cache", m_channelPageTableCacheTextures[c].get());
}

uint32_t Z3DImg::maxPagedBlockID() const
{
  return m_maxPagedBlockID;
}

glm::vec4 Z3DImg::pagedSamplingParameters(size_t c) const
{
  const glm::uvec3 extent = imageCacheSize(c);
  CHECK(glm::all(glm::greaterThan(extent, glm::uvec3(0u)))) << "Invalid image cache size " << extent;
  const float steps = Z3DPagedInterpolation::stepsPerVoxel(extent, m_highPrecisionPagedInterpolation);
  VLOG(1) << "Paged interpolation: cache=" << extent << " highPrecision=" << m_highPrecisionPagedInterpolation
          << " stepsPerVoxel=" << steps;
  return glm::vec4(1.f / glm::vec3(extent), steps);
}

Z3DShaderProgram& Z3DImg::bindFullResRenderShader(Z3DPagedShader& variants, size_t c)
{
  ensureGLPagingTexturesForChannel(c);
  return variants.bind(pagedSamplingParameters(c));
}

void Z3DImg::bindFullResRenderTextures(Z3DShaderProgram& shader, size_t c) const
{
  CHECK(m_channelPageDirectoryTextures[c] != nullptr);
  CHECK(m_channelPageTableCacheTextures[c] != nullptr);
  CHECK(m_channelImageCacheTextures[c] != nullptr);

  shader.setUniformArray("page_directory_bases", m_pageDirectoryBases.data(), m_numLevels);
  shader.setUniform("page_table_block_size", m_pageTableBlockSize);
  shader.setUniformArray("image_dimensions", m_imageDimensions.data(), m_numLevels);
  shader.setUniformArray("voxel_world_sizes", m_voxelWorldSizes.data(), m_numLevels);
  shader.setUniform("image_block_size", m_imageBlockSize);
  CHECK(m_channelImageCacheTextures[c]->dimension() == imageCacheSize());

  shader.bindTexture("page_directory", m_channelPageDirectoryTextures[c].get());
  shader.bindTexture("page_table_cache", m_channelPageTableCacheTextures[c].get());
  shader.bindTexture("image_cache", m_channelImageCacheTextures[c].get());

  Z3DTexture* texture = channelTexture(c);
  CHECK(texture != nullptr) << "Missing channel texture for channel " << c;
  shader.bindTexture("volume", texture);
}

glm::uvec4 Z3DImg::pageTableEntryKeyForBlock(uint32_t blockID) const
{
  size_t level = 0;
  while (level + 1 < m_numLevels && blockID >= m_posToBlockIDs[level + 1].x) {
    ++level;
  }
  CHECK(level + 1 < m_numLevels);

  glm::uvec4 pageTableEntryKey(blockID, 0, 0, level);
  pageTableEntryKey.x -= m_posToBlockIDs[level].x;
  pageTableEntryKey.z = pageTableEntryKey.x / m_posToBlockIDs[level].z;
  pageTableEntryKey.x -= pageTableEntryKey.z * m_posToBlockIDs[level].z;
  pageTableEntryKey.y = pageTableEntryKey.x / m_posToBlockIDs[level].y;
  pageTableEntryKey.x -= pageTableEntryKey.y * m_posToBlockIDs[level].y;
  CHECK(glm::all(glm::lessThan(pageTableEntryKey.xyz(), m_pageTableDimensions[level])))
    << blockID << " " << pageTableEntryKey << " " << m_pageTableDimensions[level];
  return pageTableEntryKey;
}

void Z3DImg::preferResidentMipBlocks(std::span<uint32_t> ids, size_t channel) const
{
  const auto capacity = maxCachedImages();
  if (!m_hasSufficientPageTableCacheSpace || numCachedImages(channel) != capacity || ids.size() <= capacity ||
      ids.size() - capacity > capacity) {
    return;
  }

  // A missing table defers its requests until after mapped tables. Only
  // change the first window when later fills can honor either sorted end.
  const auto& tables = *m_channelPageTableCacheManagers[channel];
  if (!std::ranges::all_of(ids, [&](uint32_t id) {
        return tables.exists(pageTableEntryKeyForBlock(id) / glm::uvec4(m_pageTableBlockSize, 1));
      })) {
    return;
  }
  const auto& cache = *m_channelImageCacheManagers[channel];
  std::stable_partition(ids.begin(), ids.end(), [&](uint32_t id) {
    return cache.exists(pageTableEntryKeyForBlock(id));
  });
}

Z3DImg::PageFillResult Z3DImg::updateAndUploadPageDirectoryCaches(const std::vector<uint32_t>& missingBlockIDs,
                                                                  size_t c,
                                                                  const folly::CancellationToken& cancellationToken,
                                                                  ZBenchTimer& bt,
                                                                  uint32_t roundIndex)
{
  const uint32_t prevRound = m_activeReadStatsRound;
  m_activeReadStatsRound = roundIndex;
  auto roundGuard = folly::makeGuard([this, prevRound]() { m_activeReadStatsRound = prevRound; });

  const auto statsContext = ZImgReadStatsContext{static_cast<uint32_t>(c), roundIndex};
  const bool measurePaging = m_vulkanImageBlockUploader && Z3DPerfCollector::enabled();
  const auto pagingStart = measurePaging ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
  const auto immediateStart =
    measurePaging ? Z3DPerfCollector::instance().immediateStats() : Z3DPerfCollector::ImmediateStats{};

  if (missingBlockIDs.empty()) {
    if (m_readStatsSink) {
      ZImgPagingRoundSummary summary;
      summary.missingBlocks = 0;
      summary.processedMissingBlocks = 0;
      summary.skippedMissingBlocks = 0;
      summary.alreadyMappedBlocks = 0;
      summary.emptyBlocksMarked = 0;
      summary.blocksQueuedForRead = 0;
      summary.emptyBlocksRead = 0;
      summary.filledAllMissingBlocks = true;
      m_readStatsSink->on3dPagingRoundSummary(statsContext, summary);
    }
    LOG(INFO) << "no missing blocks";
    return {.filled = true, .evictedPageTable = false};
  }

  if (!m_vulkanImageBlockUploader) {
    ensureGLPagingTexturesForChannel(c);
  }

  if (VLOG_IS_ON(1) && c < m_lastPagingLodStatsLogTimes.size()) {
    const auto now = std::chrono::steady_clock::now();
    const auto interval = std::chrono::milliseconds(absl::GetFlag(FLAGS_atlas_3d_paging_lod_stats_log_interval_ms));
    if (now - m_lastPagingLodStatsLogTimes[c] >= interval) {
      m_lastPagingLodStatsLogTimes[c] = now;

      std::vector<size_t> missingPerLevel;
      missingPerLevel.resize(m_numLevels, 0);
      size_t totalMissingPaged = 0;
      for (auto blockID : missingBlockIDs) {
        size_t level = 0;
        while (level + 1 < m_numLevels && blockID >= m_posToBlockIDs[level + 1].x) {
          ++level;
        }
        if (level + 1 < m_numLevels) {
          ++missingPerLevel[level];
          ++totalMissingPaged;
        }
      }

      std::string msg = fmt::format("Z3DImg paging LOD demand: channel {} total {} missing blocks",
                                    c,
                                    totalMissingPaged);
      if (m_imgPack.isNeuroglancerPrecomputed()) {
        auto vol = m_imgPack.neuroglancerVolumeShared();
        std::vector<std::array<size_t, 3>> candidates = vol->availableRatios();
        candidates.push_back({1, 1, 1});

        for (size_t l = 0; l + 1 < m_numLevels; ++l) {
          const size_t count = missingPerLevel[l];
          if (count == 0) {
            continue;
          }
          const double pct = totalMissingPaged > 0 ? (100.0 * static_cast<double>(count) / totalMissingPaged) : 0.0;

          const std::array<size_t, 3> requested = {m_levelScales[l].x, m_levelScales[l].y, m_levelScales[l].z};
          const std::array<size_t, 3> readRatio = bestRatioAtMost(candidates, requested);
          QString scaleKey = QStringLiteral("<unknown>");
          if (auto idxOpt = vol->scaleIndexForRatio(readRatio)) {
            scaleKey = vol->scales().at(*idxOpt).key;
          }

          msg += fmt::format(" | L{}: {} ({:.0f}%) req [{},{},{}] read [{},{},{}] ('{}')",
                             l,
                             count,
                             pct,
                             requested[0],
                             requested[1],
                             requested[2],
                             readRatio[0],
                             readRatio[1],
                             readRatio[2],
                             scaleKey);
        }
      } else {
        for (size_t l = 0; l + 1 < m_numLevels; ++l) {
          const size_t count = missingPerLevel[l];
          if (count == 0) {
            continue;
          }
          const double pct = totalMissingPaged > 0 ? (100.0 * static_cast<double>(count) / totalMissingPaged) : 0.0;
          msg += fmt::format(" | L{}: {} ({:.0f}%) ratio [{},{},{}]",
                             l,
                             count,
                             pct,
                             m_levelScales[l].x,
                             m_levelScales[l].y,
                             m_levelScales[l].z);
        }
      }

      VLOG(1) << msg;
    }
  }

  if (m_vulkanImageBlockUploader) {
    prepareVulkanImageCache(c, missingBlockIDs.size());
  }
  const auto numBlocksToRead = numCachedImages(c);
  LOG(INFO) << "total " << numBlocksToRead << " need " << missingBlockIDs.size();

  ZVulkanPageTableUpdate update;
  if (m_vulkanImageBlockUploader) {
    update.beginFill(*this, c);
  }
  checkPageSystemError(c, true);

  maybeCancel(cancellationToken);

  size_t count = 0;
  size_t alreadyMapped = 0;
  size_t alreadyEmpty = 0;
  size_t emptyBlockCount = 0;
  auto imageBlockSize = m_imageBlockSize + m_imageBlockSizePad;

  // pageDirectoryEntryKey, pageDirectoryEntry*, pageTableEntryKey
  std::vector<std::tuple<glm::uvec4, glm::uvec4*, glm::uvec4>> pendingBlocks;
  std::vector<std::tuple<glm::uvec4, glm::uvec4*>> pendingTasks; // pageTableEntryKey, pageTableEntry*
  // used to make sure used page table block will not be swapped out
  boost::unordered_flat_set<glm::uvec4> usedPageDirectoryEntryKeys;

#ifdef ATLAS_CHECK_CACHE
  boost::unordered_flat_set<glm::uvec3> usedPageDirectoryEntry;
  m_usedPageTableEntry.clear();
#endif

  // IDs whose page table is absent are processed in the second pass. Give
  // them their place in the window before later mapped tables can fill it.
  const bool rotating = volume_refinement::needsRotatingWindow(missingBlockIDs.size(), numBlocksToRead, roundIndex);
  for (auto blockID : missingBlockIDs) {
    if (rotating && alreadyMapped + pendingTasks.size() + pendingBlocks.size() >= numBlocksToRead) {
      break;
    }
    const auto pageTableEntryKey = pageTableEntryKeyForBlock(blockID);
    auto pageDirectoryEntryKey = pageTableEntryKey / glm::uvec4(m_pageTableBlockSize, 1);
    auto pageDirectoryEntryCoord = m_pageDirectoryBases[pageDirectoryEntryKey.w] + pageDirectoryEntryKey.xyz();
#ifdef ATLAS_CHECK_CACHE
    CHECK(glm::all(glm::lessThan(pageDirectoryEntryCoord, m_pageDirectorySize)));
#endif
    auto pageDirectoryEntryPtr =
      &m_channelPageDirectories[c][pageDirectoryEntryCoord.z * m_pageDirectorySize.y * m_pageDirectorySize.x +
                                   pageDirectoryEntryCoord.y * m_pageDirectorySize.x + pageDirectoryEntryCoord.x];

    if (pageDirectoryEntryPtr->w == m_emptyFlag) { // page table is empty block
      CHECK(false); // empty page table is not supported yet
      ++emptyBlockCount;
      ++count;
      continue;
    } else if (pageDirectoryEntryPtr->w > 0) { // page table mapped
      usedPageDirectoryEntryKeys.insert(pageDirectoryEntryKey);
#ifdef ATLAS_CHECK_CACHE
      usedPageDirectoryEntry.insert(pageDirectoryEntryPtr->xyz());
#endif

      auto pageTableEntryCoord = pageDirectoryEntryPtr->xyz() + pageTableEntryKey.xyz() % m_pageTableBlockSize;
#ifdef ATLAS_CHECK_CACHE
      CHECK(glm::all(glm::lessThan(pageTableEntryCoord, m_pageTableCacheSize)));
#endif
      auto pageTableEntryPtr =
        &m_channelPageTableCaches[c][pageTableEntryCoord.z * m_pageTableCacheSize.y * m_pageTableCacheSize.x +
                                     pageTableEntryCoord.y * m_pageTableCacheSize.x + pageTableEntryCoord.x];

      if (pageTableEntryPtr->w != m_emptyFlag && alreadyMapped + pendingTasks.size() >= numBlocksToRead) {
        break; // All image slots are reserved for this draw.
      }
      if (pageTableEntryPtr->w != 0) { // image block already mapped or is empty block
        if (pageTableEntryPtr->w == m_emptyFlag) {
          // Slice discovery includes known-empty bricks so their page tables
          // remain mapped. These entries consume no image slots.
          ++alreadyEmpty;
        } else {
          m_channelImageCacheManagers[c]->touch(pageTableEntryKey);
          ++alreadyMapped;
#ifdef ATLAS_CHECK_CACHE
          m_usedPageTableEntry.insert(pageTableEntryPtr->xyz());
#endif
        }
      } else { // page table mapped but image block is not mapped
        // increase pageDirectoryEntryPtr now, upload image blocks and update page table block later in pendingTasks
        ++pageDirectoryEntryPtr->w;
        // Reserve coverage before reads. An empty result writes the same
        // entry, while a failed read leaves it safely unmapped.
        update.mark(pageTableEntryCoord);
        if (isImageBlockEmpty(c, pageTableEntryKey, imageBlockSize)) {
          *pageTableEntryPtr = m_emptyPageTableEntry;
          ++emptyBlockCount;
        } else {
          // pageTableEntryPtr->w must be 0 here
          pendingTasks.push_back(std::make_tuple(pageTableEntryKey, pageTableEntryPtr));
        }
      }
      ++count;
    } else { // pageDirectoryEntryPtr.w == 0, page table not mapped
      pendingBlocks.push_back(std::make_tuple(pageDirectoryEntryKey, pageDirectoryEntryPtr, pageTableEntryKey));
    }
  }

  if (!m_hasSufficientPageTableCacheSpace) {
    for (const auto& pageDirectoryEntryKey : usedPageDirectoryEntryKeys) {
      // VLOG(1) << pageDirectoryEntryKey;
      m_channelPageTableCacheManagers[c]->touch(pageDirectoryEntryKey);
    }
  }
  auto numAvailablePageCacheBlock =
    std::ssize(*m_channelPageTableCacheManagers[c]) - std::ssize(usedPageDirectoryEntryKeys);
  clearAndDeallocate(usedPageDirectoryEntryKeys);

  VLOG(2) << "numAvailablePageCacheBlock: " << numAvailablePageCacheBlock;

  bool allocatedPageTable = false;
  bool evictedPageTable = false;
  for (const auto& [pageDirectoryEntryKey, pageDirectoryEntryPtr, pageTableEntryKey] : pendingBlocks) {
    if (alreadyMapped + pendingTasks.size() >= numBlocksToRead) {
      break;
    }

    if (pageDirectoryEntryPtr->w > 0) {
      // page table mapped in this for loop by earlier blocks, but image block is not mapped, will add a pendingTask
      ++pageDirectoryEntryPtr->w;
    } else {
      // pageDirectoryEntryPtr->w == 0, page table not mapped
      if (numAvailablePageCacheBlock > 0) {
        allocatedPageTable = true;
        // VLOG(2) << pageDirectoryEntryKey;
        if (insertPageTableBlockToCache(c, pageDirectoryEntryKey, *pageDirectoryEntryPtr)) {
          evictedPageTable = true;
          // Reassigning this physical block also clears the old owner's entries.
          update.mark(glm::uvec3(*pageDirectoryEntryPtr), true);
        }
#ifdef ATLAS_CHECK_CACHE
        CHECK(!usedPageDirectoryEntry.contains(pageDirectoryEntryPtr->xyz())) << *pageDirectoryEntryPtr;
        usedPageDirectoryEntry.insert(pageDirectoryEntryPtr->xyz());
#endif
        // after insertion, pageDirectoryEntryPtr->w == 1 (not count as mapped page tables), will add a pendingTask
        ++pageDirectoryEntryPtr->w;
        --numAvailablePageCacheBlock;
      } else {
        LOG(INFO) << "no space for new page table block, skip the current image block";
        continue; // later image block in pendingBlocks might already have mapped page table so continue to process
      }
    }

    auto pageTableEntryCoord = pageDirectoryEntryPtr->xyz() + pageTableEntryKey.xyz() % m_pageTableBlockSize;
    auto pageTableEntryPtr =
      &m_channelPageTableCaches[c][pageTableEntryCoord.z * m_pageTableCacheSize.y * m_pageTableCacheSize.x +
                                   pageTableEntryCoord.y * m_pageTableCacheSize.x + pageTableEntryCoord.x];
    update.mark(pageTableEntryCoord);
    if (isImageBlockEmpty(c, pageTableEntryKey, imageBlockSize)) {
      *pageTableEntryPtr = m_emptyPageTableEntry;
      ++emptyBlockCount;
    } else {
      // pageTableEntryPtr->w must be 0 here
      CHECK(pageTableEntryPtr->w == 0) << *pageTableEntryPtr;
      pendingTasks.push_back(std::make_tuple(pageTableEntryKey, pageTableEntryPtr));
    }
    ++count;
  }
  VLOG(2) << "pendingTasks size: " << pendingTasks.size();
  clearAndDeallocate(pendingBlocks);
  bt.recordEvent("update cache system");

  //  for (size_t i = 0; i < pendingTasks.size(); ++i) {
  //    const auto& pageTableEntryKey = std::get<0>(pendingTasks[i]);
  //    glm::uvec4 blockImagePos = pageTableEntryKey * glm::uvec4(m_imageBlockSize, 1);
  //    auto imageBlockSize = m_imageBlockSize;
  //    VLOG(1) << m_levelScales[blockImagePos.x].x * blockImagePos.y << " "
  //              << m_levelScales[blockImagePos.x].x * blockImagePos.z << " "
  //              << m_levelScales[blockImagePos.x].z * blockImagePos.w << " "
  //              << m_levelScales[blockImagePos.x].x * imageBlockSize.x << " "
  //              << m_levelScales[blockImagePos.x].x * imageBlockSize.y << " "
  //              << m_levelScales[blockImagePos.x].z * imageBlockSize.z;
  //  }

  size_t readEmptyBlockCount = 0;
  size_t failedBlockCount = 0;
  if (!pendingTasks.empty() || emptyBlockCount > 0) { // we have changed the cache system
    const auto finishPageUpdate = [&, this](bool cancelled) {
      // Directory counts reserve an entry for each queued read. Reconcile unmapped
      // entries after failed or cancelled reads before publishing either texture.
      checkPageSystemError(c, false);
      if (cancelled && m_vulkanImageBlockUploader) {
        // With existing tables, reservations were the only writes unless a
        // requested entry became mapped or empty. Reconciliation undid them.
        // Keep the resident generation in that case. Otherwise the next bind
        // must publish both textures, including any completed upload batches.
        if (allocatedPageTable || emptyBlockCount > 0 || std::ranges::any_of(pendingTasks, [](const auto& task) {
              return std::get<1>(task)->w != 0u;
            })) {
          bumpPageCacheGeneration(c);
          m_vulkanImageBlockUploader->deferPageTableUpdate(*this, c, std::move(update));
        }
        return;
      }
      bumpPageCacheGeneration(c);
      if (m_vulkanImageBlockUploader) {
        m_vulkanImageBlockUploader->uploadPageCaches(*this, c, update, bt);
      } else {
        m_channelPageDirectoryTextures[c]->updateImage(m_channelPageDirectories[c].data());
        update.directoryBytes = static_cast<uint64_t>(pageDirectoryView(c).size_bytes());

        m_channelPageTableCacheTextures[c]->updateImage(m_channelPageTableCaches[c].data());
        update.tableBytes = static_cast<uint64_t>(pageTableCacheView(c).size_bytes());
        bt.recordEvent("upload page table");
      }
      if (m_readStatsSink) {
        m_readStatsSink->onGpuUploadBytes(statsContext,
                                          ZImgGpuUploadKind::PageDirectory,
                                          update.directoryBytes,
                                          /*blocks=*/0);
        m_readStatsSink->onGpuUploadBytes(statsContext,
                                          ZImgGpuUploadKind::PageTableCache,
                                          update.tableBytes,
                                          /*blocks=*/0);
      }
    };

    try {
      if (!pendingTasks.empty()) {
        readEmptyBlockCount = m_vulkanImageBlockUploader
                                ? m_vulkanImageBlockUploader
                                    ->readAndUploadImageBlocks(*this, c, pendingTasks, update, cancellationToken, bt)
                                : readAndUploadImageBlocksGL(c, pendingTasks, cancellationToken, bt);
        // Failed reads stay unmapped so discovery can request them again.
        failedBlockCount = static_cast<size_t>(std::ranges::count_if(pendingTasks, [](const auto& task) {
          return std::get<1>(task)->w == 0u;
        }));
      }
      if (m_vulkanImageBlockUploader) {
        maybeCancel(cancellationToken);
      }
    }
    catch (const ZCancellationException&) {
      finishPageUpdate(true);
      throw;
    }
    catch (const folly::OperationCancelled&) {
      finishPageUpdate(true);
      throw ZCancellationException();
    }
    catch (...) {
      // A failed transfer may have assigned slots without filling them.
      // Invalidate those mappings instead of publishing from a scope guard.
      resetCacheSystem(c);
      throw;
    }
    finishPageUpdate(false);
  }

  CHECK_LE(readEmptyBlockCount + failedBlockCount, pendingTasks.size());
  const size_t uploadedBlocks = pendingTasks.size() - readEmptyBlockCount - failedBlockCount;
  if (measurePaging) {
    const auto transfers = Z3DPerfCollector::instance().immediateStats().since(immediateStart);
    const double elapsedMs =
      std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - pagingStart).count();
    CHECK_LE(transfers.hostRestores, uploadedBlocks);
    LOG(INFO) << fmt::format(
      "VK paging: frame={} channel={} round={} generation={} demand={} processed={} mapped={} empty={} host_hits={} "
      "reads={} failed={} committed={} uploads={} regions={} bytes={} waits={} wait_ms={:.3f} elapsed_ms={:.3f}",
      Z3DRenderGlobalState::instance().currentRenderFrameToken(),
      c,
      roundIndex,
      pageCacheGeneration(c),
      missingBlockIDs.size(),
      count,
      alreadyMapped,
      alreadyEmpty + emptyBlockCount + readEmptyBlockCount,
      transfers.hostRestores,
      pendingTasks.size() - transfers.hostRestores,
      failedBlockCount,
      uploadedBlocks,
      transfers.uploads,
      transfers.uploadRegions,
      transfers.uploadBytes,
      transfers.submissions,
      transfers.waitMs,
      elapsedMs);
  }
  if (update.measure) {
    m_vulkanImageBlockUploader->logPagingMemory(*this, c, roundIndex, update);
  }
  LOG(INFO) << fmt::format(
    "filled {} blocks ({} already mapped, {} already empty, {} newly empty, read {} blocks ({} empty, {} failed))",
    count - failedBlockCount,
    alreadyMapped,
    alreadyEmpty,
    emptyBlockCount,
    pendingTasks.size(),
    readEmptyBlockCount,
    failedBlockCount);

#ifdef ATLAS_CHECK_CACHE
  CHECK_EQ(m_usedPageTableEntry.size(), alreadyMapped + uploadedBlocks);
#endif

  const bool filledAllMissingBlocks = count == missingBlockIDs.size() && failedBlockCount == 0;
  if (m_readStatsSink) {
    if (!pendingTasks.empty()) {
      m_readStatsSink->onGpuUploadBytes(statsContext,
                                        ZImgGpuUploadKind::ImageBlocks,
                                        uploadedBlocks * imageBlockByteSize(),
                                        uploadedBlocks);
    }
    ZImgPagingRoundSummary summary;
    summary.missingBlocks = missingBlockIDs.size();
    summary.processedMissingBlocks = count;
    summary.skippedMissingBlocks = (count < missingBlockIDs.size()) ? (missingBlockIDs.size() - count) : 0;
    summary.alreadyMappedBlocks = alreadyMapped;
    summary.emptyBlocksMarked = emptyBlockCount;
    summary.blocksQueuedForRead = pendingTasks.size();
    summary.emptyBlocksRead = readEmptyBlockCount;
    summary.filledAllMissingBlocks = filledAllMissingBlocks;
    m_readStatsSink->on3dPagingRoundSummary(statsContext, summary);
  }

  return {.filled = filledAllMissingBlocks, .evictedPageTable = evictedPageTable, .failedBlockCount = failedBlockCount};
}

Z3DImg::PageFillResult Z3DImg::fillSlicePages(const std::vector<uint32_t>& blockIds,
                                              size_t channel,
                                              const folly::CancellationToken& cancellationToken,
                                              ZBenchTimer& timer)
{
  const auto fill = updateAndUploadPageDirectoryCaches(blockIds, channel, cancellationToken, timer);
  maybeCancel(cancellationToken);
  if (!fill.filled && fill.failedBlockCount == 0) {
    const auto& pages = m_pageTableCacheNumBlocks;
    m_pendingSliceCapacityWarning = fmt::format(
      "Slice paging capacity exceeded for channel {} ({} requested blocks, {} image slots, {} page table slots).",
      channel,
      blockIds.size(),
      numCachedImages(channel),
      size_t(pages.x) * pages.y * pages.z);
  }
  return fill;
}

// #define ATLAS_uploadImageCache_USE_MPMCQueue

void Z3DImg::setChannelDisplayRanges(const std::vector<glm::dvec2>& displayRanges)
{
  CHECK_EQ(m_imgPack.imgInfo().numChannels, displayRanges.size());
  // A local pack represents one snapshot. Remote chunks can become available
  // between reads, including after a sparse miss or an incomplete preview.
  const bool refreshAll = m_channelResources.empty() || m_imgPack.isNeuroglancerPrecomputed();
  if (!refreshAll && displayRanges == m_channelDisplayRanges) {
    return;
  }

  const auto cancellationToken = Z3DRenderGlobalState::instance().currentCancellationToken();
  // Read a native-size RAM snapshot in place. The pack owns these pixels,
  // so only independently owned channel images may outlive this call.
  const bool useSource = !m_isVolumeDownsampled && !m_imgPack.isDiskCached();
  ZImgPack::PreviewBuildResult preview;
  if (!useSource) {
    try {
      auto task = folly::coro::co_withCancellation(
        cancellationToken,
        m_imgPack.resizedImgCachedAsync(m_volumeDimension.x, m_volumeDimension.y, m_volumeDimension.z, 0));
      preview = folly::coro::blockingWait(folly::coro::co_withExecutor(folly::getGlobalCPUExecutor(), std::move(task)));
    }
    catch (const folly::OperationCancelled&) {
      throw ZCancellationException();
    }
    CHECK(preview.image);
  }
  const auto& img = useSource ? m_imgPack.img() : *preview.image;

  // Switching between shared and converted storage replaces every CPU view.
  // Otherwise one unchanged channel would keep the whole source alive.
  const auto canShare = [&](const auto& ranges) {
    return preview.image && img.isType<uint8_t>() && img.numChannels() == m_nChannels &&
           std::ranges::all_of(ranges, [](const glm::dvec2& range) {
             return range == glm::dvec2(0., 255.);
           });
  };
  const bool sharePixels = canShare(displayRanges);
  const bool storageChanged = sharePixels != canShare(m_channelDisplayRanges);
  const auto pixelsChanged = [&](size_t c) {
    return refreshAll || displayRanges[c] != m_channelDisplayRanges[c];
  };

  // Finish cancellable work before publishing any ranges or invalidating mappings.
  std::vector<std::shared_ptr<const ZImg>> replacements(m_nChannels);
  for (size_t c = 0; c < m_nChannels; ++c) {
    if (!storageChanged && !pixelsChanged(c)) {
      continue;
    }
    maybeCancel(cancellationToken);
    if (sharePixels) {
      replacements[c] = sharedR8Channel(preview.image, c);
    } else {
      const auto range = displayRanges[c];
      const auto view = img.createView(static_cast<index_t>(c), 0);
      if (view.isType<uint8_t>() && range == glm::dvec2(0., 255.)) {
        // Copy the channel once without zero-filling a conversion buffer first.
        auto copy = std::make_shared<ZImg>(view);
        copy->infoRef().setVoxelFormat<uint8_t>();
        replacements[c] = std::move(copy);
      } else {
        replacements[c] = std::make_shared<ZImg>(view.convertTo<uint8_t>(range.x, range.y));
      }
    }
  }
  maybeCancel(cancellationToken);

  m_channelResources.resize(m_nChannels);
  for (size_t c = 0; c < m_nChannels; ++c) {
    if (replacements[c]) {
      auto& channel = m_channelResources[c];
      channel.image = std::move(replacements[c]);
      channel.dimensions = glm::uvec3(img.width(), img.height(), img.depth());
    }
    // GPU generations describe pixel contents, independent of CPU ownership.
    if (pixelsChanged(c)) {
      ++m_volumeGenerations[c];
      if (m_isVolumeDownsampled) {
        resetCacheSystem(c);
      }
    }
  }
  m_channelDisplayRanges = displayRanges;
  m_previewWarning = std::move(preview.warning);
}

bool Z3DImg::insertPageTableBlockToCache(size_t c,
                                         const glm::uvec4& pageDirectoryEntryKey,
                                         glm::uvec4& pageDirectoryEntryRef)
{
#ifdef ATLAS_CHECK_CACHE
  CHECK(!m_channelPageTableCacheManagers[c]->exists(pageDirectoryEntryKey))
    << pageDirectoryEntryKey << " " << m_channelPageTableCacheManagers[c]->get(pageDirectoryEntryKey) << " "
    << pageDirectoryEntryRef;
#endif
  glm::uvec4 erasedKey;
  glm::uvec3 pageTableBlockCachePos = m_channelPageTableCacheManagers[c]->insert(pageDirectoryEntryKey, erasedKey);
  // when page table mapped but no image blocks is mapped yet, pageDirectoryEntry.w == 1
  pageDirectoryEntryRef = glm::uvec4(pageTableBlockCachePos, 1);

  const bool evicted = erasedKey.x != std::numeric_limits<uint32_t>::max();
  if (evicted) {
    CHECK(!m_hasSufficientPageTableCacheSpace) << "page table block swapped out" << pageDirectoryEntryKey << erasedKey;
    for (size_t z = 0; z < m_pageTableBlockSize.z; ++z) {
      for (size_t y = 0; y < m_pageTableBlockSize.y; ++y) {
        std::fill_n(
          &m_channelPageTableCaches[c]
                                   [(pageTableBlockCachePos.z + z) * m_pageTableCacheSize.y * m_pageTableCacheSize.x +
                                    (pageTableBlockCachePos.y + y) * m_pageTableCacheSize.x + pageTableBlockCachePos.x],
          m_pageTableBlockSize.x,
          glm::uvec4(0));
      }
    }

    glm::uvec3 erasedKeyPageDirectoryEntryCoord = m_pageDirectoryBases[erasedKey.w] + erasedKey.xyz();
    glm::uvec4& erasedKeyPageDirectoryEntry =
      m_channelPageDirectories[c][erasedKeyPageDirectoryEntryCoord.z * m_pageDirectorySize.y * m_pageDirectorySize.x +
                                  erasedKeyPageDirectoryEntryCoord.y * m_pageDirectorySize.x +
                                  erasedKeyPageDirectoryEntryCoord.x];
    erasedKeyPageDirectoryEntry.w = 0;
  }
  return evicted;
}

void Z3DImg::switchRendererBackend(RenderBackend backend, Z3DPagingCacheBudget budget)
{
  // The previous backend may already have destroyed the uploader. Drop all context-bound state.
  m_vulkanImageBlockUploader = nullptr;
  m_PBO.reset();
  if (backend == RenderBackend::Vulkan) {
    for (auto& channel : m_channelResources) {
      channel.texture.reset();
      channel.textureGeneration = 0;
    }
    m_channelPageDirectoryTextures.clear();
    m_channelPageTableCacheTextures.clear();
    m_channelImageCacheTextures.clear();
  }
  if (!m_isVolumeDownsampled) {
    return; // Dense images have no paging state.
  }

  // CPU mappings refer to voxel data held by the old GPU textures. Invalidate them unconditionally.
  m_pagingCacheBudget = budget;
  rebuildPagingCaches();
  if (backend == RenderBackend::OpenGL) {
    for (size_t c = 0; c < m_nChannels; ++c) {
      ensureGLPagingTexturesForChannel(c);
    }
  }
}

void Z3DImg::insertImageBlockToCache(size_t c,
                                     const glm::uvec4& pageTableEntryKey,
                                     glm::uvec4& pageTableEntryRef,
                                     /*nullable*/ ZVulkanPageTableUpdate* update)
{
  // auto hasher = boost::hash<glm::uvec4>();
  // VLOG(1) << hasher(pageTableEntryKey);
#ifdef ATLAS_CHECK_CACHE
  // A page table can be evicted before its image slots. The image cache reuses
  // the slot for the same key if it is still resident when the table returns.
  CHECK_EQ(pageTableEntryRef.w, 0u);
  if (m_hasSufficientPageTableCacheSpace) {
    CHECK(!m_channelImageCacheManagers[c]->exists(pageTableEntryKey))
      << pageTableEntryKey << " " << m_channelImageCacheManagers[c]->get(pageTableEntryKey) << " " << pageTableEntryRef;
  }
#endif
  glm::uvec4 erasedKey;
  glm::uvec3 imageBlockCachePos = m_channelImageCacheManagers[c]->insert(pageTableEntryKey, erasedKey);
#ifdef ATLAS_CHECK_CACHE
  CHECK(m_usedPageTableEntry.insert(imageBlockCachePos).second) << imageBlockCachePos;
#endif
  // VLOG(1) << c << " " <<  pageTableEntryKey << " " << erasedKey << " " << imageBlockCachePos;
  pageTableEntryRef = glm::uvec4(imageBlockCachePos, 1);
  // VLOG(1) << blockKey << " " << erasedKey << " " << m_posToBlockIDs[level] << " " << blockID << " " <<
  // level;
  if (erasedKey.x != std::numeric_limits<uint32_t>::max()) { // valid
    unmapImageBlock(c, erasedKey, update);
  }
}

void Z3DImg::unmapImageBlock(size_t c, const glm::uvec4& erasedKey, /*nullable*/ ZVulkanPageTableUpdate* update)
{
  glm::uvec4 erasedKeyPageDirectoryEntryKey = erasedKey / glm::uvec4(m_pageTableBlockSize, 1);
  glm::uvec3 erasedKeyPageDirectoryEntryCoord =
    m_pageDirectoryBases[erasedKeyPageDirectoryEntryKey.w] + erasedKeyPageDirectoryEntryKey.xyz();
  glm::uvec4& erasedKeyPageDirectoryEntry =
    m_channelPageDirectories[c][erasedKeyPageDirectoryEntryCoord.z * m_pageDirectorySize.y * m_pageDirectorySize.x +
                                erasedKeyPageDirectoryEntryCoord.y * m_pageDirectorySize.x +
                                erasedKeyPageDirectoryEntryCoord.x];

#ifdef ATLAS_CHECK_CACHE
  CHECK(erasedKeyPageDirectoryEntry.w != m_emptyFlag) << erasedKeyPageDirectoryEntry;
  if (m_hasSufficientPageTableCacheSpace) {
    CHECK(erasedKeyPageDirectoryEntry.w > 1)
      << erasedKeyPageDirectoryEntry; // should be mapped and has at least one image block so > 1
  }
#endif
  if (erasedKeyPageDirectoryEntry.w > 0) {
    glm::uvec3 erasedKeyPageTableEntryCoord =
      erasedKeyPageDirectoryEntry.xyz() + erasedKey.xyz() % m_pageTableBlockSize;
    glm::uvec4& erasedKeyPageTableEntry =
      m_channelPageTableCaches[c][erasedKeyPageTableEntryCoord.z * m_pageTableCacheSize.y * m_pageTableCacheSize.x +
                                  erasedKeyPageTableEntryCoord.y * m_pageTableCacheSize.x +
                                  erasedKeyPageTableEntryCoord.x];
#ifdef ATLAS_CHECK_CACHE
    CHECK(erasedKeyPageTableEntry.w != m_emptyFlag) << erasedKeyPageTableEntry;
    if (m_hasSufficientPageTableCacheSpace) {
      CHECK(erasedKeyPageTableEntry.w > 0) << erasedKeyPageTableEntry;
    }
#endif
    if (erasedKeyPageTableEntry.w > 0) {
#ifdef ATLAS_CHECK_CACHE
      CHECK(erasedKeyPageTableEntry.w == 1) << erasedKeyPageTableEntry;
#endif
      if (update) {
        update->mark(erasedKeyPageTableEntryCoord);
      }
      erasedKeyPageTableEntry.w = 0;
      --erasedKeyPageDirectoryEntry.w;
      CHECK(erasedKeyPageDirectoryEntry.w >= 1);
    }
  }
}

folly::coro::Task<void>
Z3DImg::readImageBlockToBufferAsync(size_t c,
                                    const std::vector<std::tuple<glm::uvec4, glm::uvec4*>>& pendingTasks,
                                    size_t taskIdx,
                                    const ZImgInfo& resInfo,
                                    uint8_t* buffer,
                                    std::optional<std::string>* failureMessage) const
{
  auto cancellationToken = co_await folly::coro::co_current_cancellation_token;
  maybeCancel(cancellationToken);

  const auto& pageTableEntryKey = std::get<0>(pendingTasks[taskIdx]);
  auto pageTableEntryPtr = std::get<1>(pendingTasks[taskIdx]);
  glm::uvec4 blockImagePos = pageTableEntryKey * glm::uvec4(m_imageBlockSize, 1);
  const auto statsContext = ZImgReadStatsContext{static_cast<uint32_t>(c), m_activeReadStatsRound};
  try {
    auto img = co_await m_imgPack.readRegionToImgAsync(m_levelScales[blockImagePos.w].x,
                                                       m_levelScales[blockImagePos.w].z,
                                                       index_t(blockImagePos.x) - index_t(m_imageBlockSizePad.x) / 2,
                                                       index_t(blockImagePos.y) - index_t(m_imageBlockSizePad.y) / 2,
                                                       index_t(blockImagePos.z) - index_t(m_imageBlockSizePad.z) / 2,
                                                       c,
                                                       0,
                                                       resInfo,
                                                       m_channelDisplayRanges[c].x,
                                                       m_channelDisplayRanges[c].y,
                                                       m_readStatsSink,
                                                       statsContext);

    maybeCancel(cancellationToken);
    if (!img) {
      *pageTableEntryPtr = m_emptyPageTableEntry;
    } else {
      std::copy_n(img->channelData(0), resInfo.byteNumber(), buffer + taskIdx * resInfo.byteNumber());
    }
  }
  catch (const ZCancellationException&) {
    throw;
  }
  catch (const folly::OperationCancelled&) {
    throw;
  }
  catch (const std::exception& e) {
    *failureMessage = e.what();
  }
}

folly::coro::Task<void>
Z3DImg::readImageBlocksToBufferAsync(size_t c,
                                     const std::vector<std::tuple<glm::uvec4, glm::uvec4*>>& pendingTasks,
                                     const ZImgInfo& resInfo,
                                     uint8_t* buffer,
                                     std::vector<std::optional<std::string>>& failureMessages) const
{
  auto cancellationToken = co_await folly::coro::co_current_cancellation_token;
  maybeCancel(cancellationToken);

  size_t effectiveBatchSize = m_blockUploadingBatchSize;
  if (m_imgPack.isNeuroglancerPrecomputed()) {
    effectiveBatchSize =
      std::min(effectiveBatchSize,
               static_cast<size_t>(absl::GetFlag(FLAGS_atlas_ng_precomputed_3d_max_concurrent_block_reads)));
  }
  CHECK(effectiveBatchSize > 0);

  size_t taskIdx = 0;
  while (taskIdx < pendingTasks.size()) {
    maybeCancel(cancellationToken);

    size_t numberOfTasks = std::min(effectiveBatchSize, pendingTasks.size() - taskIdx);

    std::vector<folly::coro::TaskWithExecutor<void>> blockTasks;
    blockTasks.reserve(numberOfTasks);
    size_t finalTaskIdx = taskIdx + numberOfTasks;
    for (; taskIdx < finalTaskIdx; ++taskIdx) {
      blockTasks.push_back(folly::coro::co_withExecutor(
        folly::getGlobalCPUExecutor(),
        readImageBlockToBufferAsync(c, pendingTasks, taskIdx, resInfo, buffer, &failureMessages[taskIdx])));
    }
    co_await folly::coro::collectAllRange(std::move(blockTasks));
    if (m_imgPack.isDiskCached() && !m_imgPack.isNeuroglancerPrecomputed()) {
      ZImgCache::trimAfterReadBatch();
    }
    maybeCancel(cancellationToken);
    LOG(INFO) << fmt::format("finish block {}", taskIdx);
  }
}

template<typename QueueType>
folly::coro::Task<void>
Z3DImg::readImageBlockToQueueAsync(size_t c,
                                   const std::vector<std::tuple<glm::uvec4, glm::uvec4*>>& pendingTasks,
                                   size_t taskIdx,
                                   const ZImgInfo& resInfo,
                                   QueueType& queue) const
{
  auto cancellationToken = co_await folly::coro::co_current_cancellation_token;
  maybeCancel(cancellationToken);

  const auto& pageTableEntryKey = std::get<0>(pendingTasks[taskIdx]);
  glm::uvec4 blockImagePos = pageTableEntryKey * glm::uvec4(m_imageBlockSize, 1);
  const auto statsContext = ZImgReadStatsContext{static_cast<uint32_t>(c), m_activeReadStatsRound};
  try {
    auto img = co_await m_imgPack.readRegionToImgAsync(m_levelScales[blockImagePos.w].x,
                                                       m_levelScales[blockImagePos.w].z,
                                                       index_t(blockImagePos.x) - index_t(m_imageBlockSizePad.x) / 2,
                                                       index_t(blockImagePos.y) - index_t(m_imageBlockSizePad.y) / 2,
                                                       index_t(blockImagePos.z) - index_t(m_imageBlockSizePad.z) / 2,
                                                       c,
                                                       0,
                                                       resInfo,
                                                       m_channelDisplayRanges[c].x,
                                                       m_channelDisplayRanges[c].y,
                                                       m_readStatsSink,
                                                       statsContext);

    maybeCancel(cancellationToken);
    queue.enqueue(std::make_tuple(taskIdx, std::move(img), std::optional<std::string>{}));
  }
  catch (const ZCancellationException&) {
    throw;
  }
  catch (const folly::OperationCancelled&) {
    throw;
  }
  catch (const std::exception& e) {
    queue.enqueue(std::make_tuple(taskIdx, std::shared_ptr<ZImg>{}, std::optional<std::string>(e.what())));
  }
}

template<typename QueueType>
folly::coro::Task<void>
Z3DImg::readImageBlocksToQueueAsync(size_t c,
                                    const std::vector<std::tuple<glm::uvec4, glm::uvec4*>>& pendingTasks,
                                    const ZImgInfo& resInfo,
                                    QueueType& queue,
                                    ZBenchTimer& bt,
                                    size_t maxConcurrentLocalReads) const
{
  auto cancellationToken = co_await folly::coro::co_current_cancellation_token;
  maybeCancel(cancellationToken);

  size_t effectiveBatchSize = m_blockUploadingBatchSize;
  if (m_imgPack.isNeuroglancerPrecomputed()) {
    effectiveBatchSize =
      std::min(effectiveBatchSize,
               static_cast<size_t>(absl::GetFlag(FLAGS_atlas_ng_precomputed_3d_max_concurrent_block_reads)));
  }
  CHECK(effectiveBatchSize > 0);

  size_t taskIdx = 0;
  while (taskIdx < pendingTasks.size()) {
    maybeCancel(cancellationToken);

    const size_t numberOfTasks = std::min(effectiveBatchSize, pendingTasks.size() - taskIdx);
    std::vector<folly::coro::TaskWithExecutor<void>> blockTasks;
    blockTasks.reserve(numberOfTasks);

    const size_t finalTaskIdx = taskIdx + numberOfTasks;
    for (; taskIdx < finalTaskIdx; ++taskIdx) {
      maybeCancel(cancellationToken);
      blockTasks.push_back(
        folly::coro::co_withExecutor(folly::getGlobalCPUExecutor(),
                                     readImageBlockToQueueAsync(c, pendingTasks, taskIdx, resInfo, queue)));
    }

    // Each local brick can fan out into many tile reads. Keep the pool
    // busy without queuing an entire batch of tiles ahead of cancellation.
    if (maxConcurrentLocalReads && numberOfTasks > maxConcurrentLocalReads && !m_imgPack.isNeuroglancerPrecomputed()) {
      co_await folly::coro::collectAllWindowed(std::move(blockTasks), maxConcurrentLocalReads);
    } else {
      co_await folly::coro::collectAllRange(std::move(blockTasks));
    }
    if (m_imgPack.isDiskCached() && !m_imgPack.isNeuroglancerPrecomputed()) {
      ZImgCache::trimAfterReadBatch();
    }
  }

  maybeCancel(cancellationToken);
  LOG(INFO) << "image blocks reading finished.";
  bt.recordEvent("image blocks reading");
}

size_t Z3DImg::readAndUploadImageBlocksGL(size_t c,
                                          const std::vector<std::tuple<glm::uvec4, glm::uvec4*>>& pendingTasks,
                                          const folly::CancellationToken& cancellationToken,
                                          ZBenchTimer& bt)
{
  CHECK(!m_vulkanImageBlockUploader);

  const auto imageBlockSize = imageBlockExtent();
  const ZImgInfo resInfo(imageBlockSize.x, imageBlockSize.y, imageBlockSize.z, 1);
  const size_t blockSizeInByte = resInfo.byteNumber();
  ensureGLPagingTexturesForChannel(c);
  CHECK(m_channelImageCacheTextures[c] != nullptr);

  size_t emptyBlockCount = 0;

  maybeCancel(cancellationToken);

  LOG(INFO) << "reading " << pendingTasks.size() << " image blocks...";
  if (VLOG_IS_ON(1)) {
    std::vector<size_t> perLevel;
    perLevel.resize(m_numLevels, 0);
    for (const auto& task : pendingTasks) {
      const glm::uvec4& pageTableEntryKey = std::get<0>(task);
      CHECK(pageTableEntryKey.w < m_numLevels) << pageTableEntryKey.w << " " << m_numLevels;
      ++perLevel[pageTableEntryKey.w];
    }

    if (m_imgPack.isNeuroglancerPrecomputed()) {
      auto vol = m_imgPack.neuroglancerVolumeShared();
      std::vector<std::array<size_t, 3>> candidates = vol->availableRatios();
      candidates.push_back({1, 1, 1});

      std::string msg = fmt::format("Z3DImg paging (Neuroglancer): channel {} batch {} blocks", c, pendingTasks.size());
      for (size_t level = 0; level < perLevel.size(); ++level) {
        if (perLevel[level] == 0) {
          continue;
        }
        const std::array<size_t, 3> requested = {m_levelScales[level].x, m_levelScales[level].y, m_levelScales[level].z};
        const std::array<size_t, 3> readRatio = bestRatioAtMost(candidates, requested);
        QString scaleKey = QStringLiteral("<unknown>");
        if (auto idxOpt = vol->scaleIndexForRatio(readRatio)) {
          scaleKey = vol->scales().at(*idxOpt).key;
        }

        msg += fmt::format(" | L{}: {} blocks, req [{},{},{}], read [{},{},{}] (scale '{}')",
                           level,
                           perLevel[level],
                           requested[0],
                           requested[1],
                           requested[2],
                           readRatio[0],
                           readRatio[1],
                           readRatio[2],
                           scaleKey);
      }
      VLOG(1) << msg;
    } else {
      std::string msg = fmt::format("Z3DImg paging: channel {} batch {} blocks", c, pendingTasks.size());
      for (size_t level = 0; level < perLevel.size(); ++level) {
        if (perLevel[level] == 0) {
          continue;
        }
        msg += fmt::format(" | L{}: {} blocks, ratio [{},{},{}]",
                           level,
                           perLevel[level],
                           m_levelScales[level].x,
                           m_levelScales[level].y,
                           m_levelScales[level].z);
      }
      VLOG(1) << msg;
    }
  }

  auto cpuExecutor = folly::getGlobalCPUExecutor();
  auto p = dynamic_cast<folly::ThreadPoolExecutor*>(cpuExecutor.get());
  CHECK(p);

  //  if (auto p = dynamic_cast<folly::CPUThreadPoolExecutor*>(cpuExecutor.get()); p) {
  //    VLOG(1) << "number of priorities: " << static_cast<int>(p->getNumPriorities());
  //  }

  uint8_t* pboPtr = nullptr;
  std::vector<uint8_t> pboLocalBuffer;
  if (pendingTasks.size() >= absl::GetFlag(FLAGS_atlas_number_of_blocks_to_use_PBO_threashold)) {
    if (!m_PBO) {
      m_PBO = std::make_unique<Z3DVertexBufferObject>();
    }
    m_PBO->bind(GL_PIXEL_UNPACK_BUFFER);
    glBufferData(GL_PIXEL_UNPACK_BUFFER, blockSizeInByte * pendingTasks.size(), nullptr, GL_STREAM_DRAW);
    pboPtr = (uint8_t*)glMapBuffer(GL_PIXEL_UNPACK_BUFFER, GL_WRITE_ONLY);
    if (!pboPtr) {
      LOG(WARNING) << "glMapBuffer failed on PBO";
    } else {
      pboLocalBuffer.resize(blockSizeInByte * pendingTasks.size());
    }
  }
  auto pboGuard = folly::makeGuard([=, this]() {
    if (m_PBO) {
      m_PBO->release(GL_PIXEL_UNPACK_BUFFER);
    }
  });

  if (!pboPtr) {
    maybeCancel(cancellationToken);

    folly::UMPSCQueue<std::tuple<size_t, std::shared_ptr<ZImg>, std::optional<std::string>>, true> imgQueue;
#if 1
    // auto f = folly::coro::co_withCancellation(cancellationToken,
    //                                           readImageBlocksToQueueAsync(c, pendingTasks, resInfo, imgQueue, bt))
    //            .scheduleOn(folly::getGlobalCPUExecutor())
    //            .start();
    auto readFuture = folly::coro::toFuture(
      folly::coro::co_withCancellation(cancellationToken,
                                       readImageBlocksToQueueAsync(c, pendingTasks, resInfo, imgQueue, bt)),
      folly::getGlobalCPUExecutor());
    // The reader coroutine captures references to imgQueue/pendingTasks/bt. If we return early (cancellation),
    // ensure it is drained before those locals go out of scope to avoid use-after-free memory corruption.
    auto readFutureGuard = folly::makeGuard([&]() {
      if (!readFuture.valid()) {
        return;
      }
      readFuture.wait();
      if (!readFuture.hasException()) {
        return;
      }
      const auto& result = readFuture.result();
      if (result.hasException<ZCancellationException>() || result.hasException<folly::OperationCancelled>()) {
        VLOG(2) << "3D paging block reader cancelled.";
        return;
      }
      LOG(ERROR) << "3D paging block reader failed: " << result.exception().what();
    });
#else
    std::vector<folly::Future<folly::Unit>> blockFutures;
    blockFutures.reserve(pendingTasks.size());
    for (size_t i = 0; i < pendingTasks.size(); ++i) {
      const auto& pageTableEntryKey = std::get<0>(pendingTasks[i]);
      glm::uvec4 blockImagePos = pageTableEntryKey * glm::uvec4(m_imageBlockSize, 1);
      blockFutures.push_back(folly::via(cpuExecutor, [=, this, &imgQueue, &resInfo]() {
        return m_imgPack
          .readRegionToImg(m_levelScales[blockImagePos.w].x,
                           m_levelScales[blockImagePos.w].z,
                           index_t(blockImagePos.x) - index_t(m_imageBlockSizePad.x) / 2,
                           index_t(blockImagePos.y) - index_t(m_imageBlockSizePad.y) / 2,
                           index_t(blockImagePos.z) - index_t(m_imageBlockSizePad.z) / 2,
                           c,
                           0,
                           resInfo,
                           m_channelDisplayRanges[c].x,
                           m_channelDisplayRanges[c].y,
                           cancellationToken)
          .thenValueInline([=, &imgQueue](std::shared_ptr<ZImg>&& img) {
            maybeCancel(cancellationToken);
            imgQueue.enqueue(std::make_tuple(i, std::move(img)));
          });
      }));
    }
    auto f = folly::collect(blockFutures).via(cpuExecutor).thenValue([=, &bt](auto&&) {
      maybeCancel(cancellationToken);
      LOG(INFO) << "image blocks reading finished.";
      bt.recordEvent("image blocks reading");
    });
#endif

    maybeCancel(cancellationToken);

    std::tuple<size_t, std::shared_ptr<ZImg>, std::optional<std::string>> elem;
    auto lastLogTime = std::chrono::steady_clock::now();
    const auto queuePollInterval =
      std::chrono::milliseconds(absl::GetFlag(FLAGS_atlas_3d_paging_queue_poll_interval_ms));
    const auto executorStatusLogInterval =
      std::chrono::seconds(absl::GetFlag(FLAGS_atlas_log_folly_global_executor_status_interval_in_seconds));
    int remainingBlocksToUpload = static_cast<int>(pendingTasks.size());
    while (remainingBlocksToUpload > 0) {
      maybeCancel(cancellationToken);

      if (imgQueue.try_dequeue_until(elem, std::chrono::steady_clock::now() + queuePollInterval)) {
        const auto& [pageTableEntryKey, pageTableEntryPtr] = pendingTasks[std::get<0>(elem)];
        if (std::get<2>(elem).has_value()) {
          recordPagingFailure(pageTableEntryKey, *std::get<2>(elem));
        } else if (!std::get<1>(elem)) {
          ++emptyBlockCount;
          *pageTableEntryPtr = m_emptyPageTableEntry;
        } else {
          insertImageBlockToCache(c, pageTableEntryKey, *pageTableEntryPtr);
          m_channelImageCacheTextures[c]->updateSubImage(pageTableEntryPtr->xyz(),
                                                         imageBlockSize,
                                                         std::get<1>(elem)->channelData(0));
        }
        --remainingBlocksToUpload;
      } else if (readFuture.isReady() && imgQueue.size() == 0) {
        // Reader finished but no more blocks will arrive. Break to surface the underlying error
        // (or crash if it finished "successfully" but failed to enqueue all blocks).
        break;
      }
      if (std::chrono::steady_clock::now() - lastLogTime >= executorStatusLogInterval) {
        auto poolStats = p->getPoolStats();
        LOG(INFO) << fmt::format(
          "pending/total task count: {}/{}, active/idle thread count: {}/{}, ready/remaining blocks: {}/{}",
          poolStats.pendingTaskCount,
          poolStats.totalTaskCount,
          poolStats.activeThreadCount,
          poolStats.idleThreadCount,
          imgQueue.size(),
          remainingBlocksToUpload);
        lastLogTime = std::chrono::steady_clock::now();
      }
    }
    // Ensure the reader finished and propagate any unexpected failures.
    std::move(readFuture).get();
    CHECK(remainingBlocksToUpload == 0) << "3D paging block reader ended before delivering all blocks";
    bt.recordEvent("image blocks uploading");
  } else {
    // use PBO
    std::vector<std::optional<std::string>> failureMessages;
    { // scope for glUnmapBuffer(GL_PIXEL_UNPACK_BUFFER);
      auto bufferGuard = folly::makeGuard([]() {
        glUnmapBuffer(GL_PIXEL_UNPACK_BUFFER);
      });

      maybeCancel(cancellationToken);

      CHECK(m_blockUploadingBatchSize > 0);
      failureMessages.resize(pendingTasks.size());

#if 1
      try {
        folly::coro::blockingWait(folly::coro::co_withCancellation(
          cancellationToken,
          readImageBlocksToBufferAsync(c, pendingTasks, resInfo, pboLocalBuffer.data(), failureMessages)));

        for (size_t i = 0; i < pendingTasks.size(); ++i) {
          if (failureMessages[i].has_value()) {
            recordPagingFailure(std::get<0>(pendingTasks[i]), *failureMessages[i]);
          }
        }
      }
      catch (const folly::OperationCancelled&) {
        // co_withCancellation reports cancellation via folly::OperationCancelled.
        // Translate to Atlas' cancellation type so higher-level paging/rendering
        // code can handle it consistently.
        throw ZCancellationException();
      }
#else
      size_t taskIdx = 0;
      while (taskIdx < pendingTasks.size()) {
        maybeCancel(cancellationToken);

        size_t numberOfTasks = std::min(m_blockUploadingBatchSize, pendingTasks.size() - taskIdx);
        std::vector<folly::Future<folly::Unit>> blockFutures;
        blockFutures.reserve(numberOfTasks);
        size_t finalTaskIdx = taskIdx + numberOfTasks;
        for (; taskIdx < finalTaskIdx; ++taskIdx) {
          const auto& pageTableEntryKey = std::get<0>(pendingTasks[taskIdx]);
          auto pageTableEntryPtr = std::get<1>(pendingTasks[taskIdx]);
          glm::uvec4 blockImagePos = pageTableEntryKey * glm::uvec4(m_imageBlockSize, 1);
          blockFutures.push_back(folly::via(cpuExecutor, [=, this, &resInfo, &pboLocalBuffer]() {
            return m_imgPack
              .readRegionToImg(m_levelScales[blockImagePos.w].x,
                               m_levelScales[blockImagePos.w].z,
                               index_t(blockImagePos.x) - index_t(m_imageBlockSizePad.x) / 2,
                               index_t(blockImagePos.y) - index_t(m_imageBlockSizePad.y) / 2,
                               index_t(blockImagePos.z) - index_t(m_imageBlockSizePad.z) / 2,
                               c,
                               0,
                               resInfo,
                               m_channelDisplayRanges[c].x,
                               m_channelDisplayRanges[c].y,
                               cancellationToken)
              .thenValueInline([=, this, &pboLocalBuffer](std::shared_ptr<ZImg>&& img) {
                maybeCancel(cancellationToken);
                if (!img) {
                  *pageTableEntryPtr = m_emptyPageTableEntry;
                } else {
                  std::copy_n(img->channelData(0), blockSizeInByte, pboLocalBuffer.data() + taskIdx * blockSizeInByte);
                }
              });
          }));
        }
        auto f = folly::collect(blockFutures).via(cpuExecutor).thenValueInline([=](auto&&) {
          maybeCancel(cancellationToken);
          LOG(INFO) << fmt::format("finish block {}", taskIdx);
        });

        const auto executorStatusLogInterval =
          std::chrono::seconds(absl::GetFlag(FLAGS_atlas_log_folly_global_executor_status_interval_in_seconds));
        while (!f.wait(executorStatusLogInterval).isReady()) {
          maybeCancel(cancellationToken);

          auto poolStats = p->getPoolStats();
          LOG(INFO) << fmt::format("pending/total task count: {}/{}, active/idle thread count: {}/{}",
                                   poolStats.pendingTaskCount,
                                   poolStats.totalTaskCount,
                                   poolStats.activeThreadCount,
                                   poolStats.idleThreadCount);
        }
      }
#endif

      maybeCancel(cancellationToken);

      //      if (true) {
      //        auto [minv, maxv] = std::ranges::minmax_element(pboLocalBuffer);
      //        if (*maxv > 200) {
      //          CHECK(false) << *maxv << " " << *minv;
      //        }
      //      }
      std::copy_n(pboLocalBuffer.data(), pboLocalBuffer.size(), pboPtr);
      clearAndDeallocate(pboLocalBuffer);
      LOG(INFO) << "image blocks reading finished.";
      bt.recordEvent("image blocks reading to PBO");
    }

    for (size_t i = 0; i < pendingTasks.size(); ++i) {
      maybeCancel(cancellationToken);

      const auto& [pageTableEntryKey, pageTableEntryPtr] = pendingTasks[i];
      if (failureMessages[i].has_value()) {
        continue; // No valid pixel data was written to this PBO region.
      }
      if (pageTableEntryPtr->w == m_emptyFlag) {
        ++emptyBlockCount;
        continue;
      }
      insertImageBlockToCache(c, pageTableEntryKey, *pageTableEntryPtr);
      m_channelImageCacheTextures[c]->updateSubImage(pageTableEntryPtr->xyz(),
                                                     imageBlockSize,
                                                     (const void*)(i * blockSizeInByte));
    }
    bt.recordEvent("PBO uploading");
  }

  return emptyBlockCount;
}

void Z3DImg::setVulkanImageBlockUploader(ZVulkanImageBlockUploader* uploader)
{
  m_vulkanImageBlockUploader = uploader;
  if (m_vulkanImageBlockUploader) {
    m_vulkanImageBlockUploader->ensureImageResources(*this);
  }
}

void Z3DImg::prepareVulkanImageCache(size_t c, size_t demand)
{
  auto& layout = m_channelCacheLayouts[c];
  layout.peakDemand = std::max(layout.peakDemand, demand);
  if (demand <= numCachedImages(c) || layout.grid == m_imageCacheNumBlocks) {
    return;
  }

  // Discovery has completed and the fill has not taken any page pointers yet.
  // Drop physical slots only. Discovery skipped known-empty pages, so clearing
  // them here could leave holes in an otherwise complete draw.
  auto replacement =
    std::make_unique<Z3DBlockCache<glm::uvec4>>(imageBlockExtent(), m_imageCacheNumBlocks, m_invalidKey);
  m_channelImageCacheManagers[c]->forEachKey([&](const auto& key) {
    unmapImageBlock(c, key, nullptr);
  });
  m_channelImageCacheManagers[c] = std::move(replacement);
  layout.grid = m_imageCacheNumBlocks;
  bumpPageCacheGeneration(c);
  m_vulkanImageBlockUploader->invalidatePageCaches(*this, c);
  // Even a fill containing only known-empty pages can trigger growth.
  // Replace the old backing before the pending draw protects it.
  (void)m_vulkanImageBlockUploader->imageCacheTexture(*this, c);
  VLOG(1) << "Restored Vulkan image cache for channel " << c << " to " << layout.grid << " for " << demand << " blocks";
}

void Z3DImg::invalidateVulkanPagedImageCache(size_t c, size_t shadowBlocks)
{
  CHECK(m_isVolumeDownsampled) << "Vulkan paged image-cache invalidation requires paged image state";
  CHECK_LT(c, m_nChannels) << "Vulkan paged image-cache invalidation channel out of range";

  // Only reconsider the allocation when its backing is already being
  // reclaimed. Include distinct uploads across views as well as peak demand.
  auto& layout = m_channelCacheLayouts[c];
  layout.peakDemand = std::max(layout.peakDemand, shadowBlocks);
  layout.grid =
    Z3DPagingCacheBudget::imageGridAfterEviction(m_imageCacheNumBlocks, imageBlockExtent(), layout.peakDemand);
  resetCacheSystem(c);
  if (m_vulkanImageBlockUploader) {
    m_vulkanImageBlockUploader->invalidatePageCaches(*this, c);
  }

  VLOG(1) << "Invalidated Vulkan paged image-cache mappings for channel " << c << " next grid=" << layout.grid;
}

void Z3DImg::clearPendingPagingWarnings()
{
  m_failedPageReads = 0;
  m_pendingSliceCapacityWarning.reset();
}

std::optional<std::string> Z3DImg::takePendingSliceCapacityWarning()
{
  return std::exchange(m_pendingSliceCapacityWarning, std::nullopt);
}

std::optional<std::string> Z3DImg::takePendingPagingWarning()
{
  if (m_failedPageReads == 0) {
    return std::nullopt;
  }
  const size_t count = m_failedPageReads;
  m_failedPageReads = 0;
  return fmt::format("Could not read {} image block{} after retries. See the log for details.",
                     count,
                     count == 1 ? "" : "s");
}

void Z3DImg::recordPagingFailure(const glm::uvec4& pageTableEntryKey, std::string errorMessage)
{
  LOG(WARNING) << "3D paging exhausted retries for unmapped block " << pageTableEntryKey << " " << errorMessage;
  ++m_failedPageReads;
}

void Z3DImg::checkPageSystemError(size_t c, bool strict)
{
#ifdef ATLAS_CHECK_CACHE
  boost::unordered_flat_set<glm::uvec3> usedPageDirectoryEntry;
  boost::unordered_flat_set<glm::uvec3> usedPageTableEntry;
#endif
  auto imageBlockSize = m_imageBlockSize + m_imageBlockSizePad;
  VLOG(2) << "checkPageSystemError enter: strict=" << strict << ", channel=" << c << ", pdSize=" << m_pageDirectorySize
          << ", ptSize=" << m_pageTableCacheSize << ", ibSize=" << imageBlockSize;
  for (size_t i = 0; i < m_channelPageDirectories[c].size(); ++i) {
    if (m_channelPageDirectories[c][i].w == 0) {
      continue;
    }
    CHECK(m_channelPageDirectories[c][i].w != m_emptyFlag);

    glm::uvec3 pdLoc;
    pdLoc.x = i;
    pdLoc.z = pdLoc.x / m_pageDirectorySize.x / m_pageDirectorySize.y;
    pdLoc.x -= pdLoc.z * m_pageDirectorySize.x * m_pageDirectorySize.y;
    pdLoc.y = pdLoc.x / m_pageDirectorySize.x;
    pdLoc.x -= pdLoc.y * m_pageDirectorySize.x;

    size_t level = 100000;

    for (size_t l = 0; l < m_numLevels; ++l) {
      if (glm::all(glm::greaterThanEqual(pdLoc, m_pageDirectoryBases[l])) &&
          glm::all(glm::lessThan(pdLoc, m_pageDirectoryBases[l] + m_pageDirectoryDimensions[l]))) {
        level = l;
        pdLoc -= m_pageDirectoryBases[l];
        break;
      }
    }

    CHECK(level + 1 < m_numLevels);

    glm::uvec4 pageTableKey(pdLoc, level);
    CHECK(m_channelPageTableCacheManagers[c]->exists(pageTableKey));
    CHECK(m_channelPageTableCacheManagers[c]->get(pageTableKey) == m_channelPageDirectories[c][i].xyz());
    CHECK(
      glm::all(glm::lessThanEqual(m_channelPageDirectories[c][i].xyz() + m_pageTableBlockSize, m_pageTableCacheSize)));
#ifdef ATLAS_CHECK_CACHE
    CHECK(!usedPageDirectoryEntry.contains(m_channelPageDirectories[c][i].xyz()));
    usedPageDirectoryEntry.insert(m_channelPageDirectories[c][i].xyz());
#endif

    uint32_t numValidEntry = 0;
    uint32_t numEmptyEntry = 0;
    for (size_t z = 0; z < m_pageTableBlockSize.z; ++z) {
      for (size_t y = 0; y < m_pageTableBlockSize.y; ++y) {
        for (size_t x = 0; x < m_pageTableBlockSize.x; ++x) {
          glm::uvec4 pageTableEntry =
            m_channelPageTableCaches[c][(m_channelPageDirectories[c][i].z + z) * m_pageTableCacheSize.y *
                                          m_pageTableCacheSize.x +
                                        (m_channelPageDirectories[c][i].y + y) * m_pageTableCacheSize.x +
                                        m_channelPageDirectories[c][i].x + x];
          if (pageTableEntry.w > 0) {
            ++numValidEntry;
            if (pageTableEntry.w != m_emptyFlag) {
              glm::uvec4 imageCacheKey(glm::uvec3(x, y, z) + pdLoc * m_pageTableBlockSize, level);
              CHECK(m_channelImageCacheManagers[c]->exists(imageCacheKey)) << imageCacheKey;
              CHECK(m_channelImageCacheManagers[c]->get(imageCacheKey) == pageTableEntry.xyz());
              // Use CPU-known cache dimensions instead of GL texture dims to avoid
              // dereferencing GL textures in Vulkan mode.
              {
                const glm::uvec3 cacheDims = imageCacheSize(c);
                CHECK(glm::all(glm::lessThanEqual(pageTableEntry.xyz() + imageBlockSize, cacheDims)));
              }
#ifdef ATLAS_CHECK_CACHE
              CHECK(!usedPageTableEntry.contains(pageTableEntry.xyz()));
              usedPageTableEntry.insert(pageTableEntry.xyz());
#endif
            } else {
              ++numEmptyEntry;
            }
          }
        }
      }
    }
    if (strict) {
      CHECK(numValidEntry + 1 == m_channelPageDirectories[c][i].w)
        << numValidEntry << " " << m_channelPageDirectories[c][i].w << " " << i << " " << numEmptyEntry;
    } else {
      CHECK(numValidEntry + 1 <= m_channelPageDirectories[c][i].w)
        << numValidEntry << " " << m_channelPageDirectories[c][i].w << " " << i << " " << numEmptyEntry;
      if (numValidEntry + 1 != m_channelPageDirectories[c][i].w) {
        VLOG(1) << "Releasing page directory reservations for failed or cancelled reads";
        m_channelPageDirectories[c][i].w = numValidEntry + 1;
      }
    }
  }
  VLOG(2) << "checkPageSystemError finished: channel=" << c;
}

void Z3DImg::rebuildPagingCaches()
{
  CHECK(m_isVolumeDownsampled);
  m_imageCacheNumBlocks = m_pagingCacheBudget.imageGrid(imageBlockExtent(), m_maxPagedBlockID);
  m_pageTableCacheNumBlocks = m_pagingCacheBudget.pageTableGrid(m_pageTableBlockSize, m_numPageTableBlocks);
  m_pageTableCacheSize = m_pageTableCacheNumBlocks * m_pageTableBlockSize;
  m_hasSufficientPageTableCacheSpace =
    size_t(m_pageTableCacheNumBlocks.x) * m_pageTableCacheNumBlocks.y * m_pageTableCacheNumBlocks.z >=
    m_numPageTableBlocks;
  LOG(INFO) << "maxMemoryForImageCache: " << m_pagingCacheBudget.imageBytes
            << " maxMemoryForPageTableCache: " << m_pagingCacheBudget.pageTableBytes;
  LOG(INFO) << "imageCacheSize: " << imageCacheSize() << " imageCacheNumBlocks: " << m_imageCacheNumBlocks
            << " pageTableCacheSize: " << m_pageTableCacheSize
            << " pageTableCacheNumBlocks: " << m_pageTableCacheNumBlocks;

  m_channelPageDirectories.resize(m_nChannels);
  m_channelPageTableCaches.resize(m_nChannels);
  m_channelPageTableCacheManagers.resize(m_nChannels);
  m_channelImageCacheManagers.resize(m_nChannels);
  m_channelCacheLayouts.assign(m_nChannels, ChannelCacheLayout{m_imageCacheNumBlocks});
  m_glPagingTexturesDirty.resize(m_nChannels);
#ifdef ATLAS_CHECK_CACHE
  m_usedPageTableEntry.clear();
#endif
  for (size_t c = 0; c < m_nChannels; ++c) {
    resetCacheSystem(c);
  }

  // A structural scale change can resize the grids while Vulkan is attached.
  if (m_vulkanImageBlockUploader) {
    m_vulkanImageBlockUploader->ensureImageResources(*this);
  }
}

void Z3DImg::resetCacheSystem(size_t c)
{
  m_channelPageTableCacheManagers[c] =
    std::make_unique<Z3DBlockCache<glm::uvec4>>(m_pageTableBlockSize, m_pageTableCacheNumBlocks, m_invalidKey);
  m_channelImageCacheManagers[c] =
    std::make_unique<Z3DBlockCache<glm::uvec4>>(imageBlockExtent(), m_channelCacheLayouts[c].grid, m_invalidKey);
  m_channelPageDirectories[c].assign(size_t(m_pageDirectorySize.x) * m_pageDirectorySize.y * m_pageDirectorySize.z,
                                     glm::uvec4(0));
  m_channelPageTableCaches[c].assign(size_t(m_pageTableCacheSize.x) * m_pageTableCacheSize.y * m_pageTableCacheSize.z,
                                     glm::uvec4(0));
  bumpPageCacheGeneration(c);
  // Range changes and paging invalidation can run without a GL context. Rehydrate only on GL use.
  m_glPagingTexturesDirty[c] = 1u;
}

void Z3DImg::ensureGLPagingTexturesForChannel(size_t c)
{
  CHECK(m_isVolumeDownsampled);
  CHECK_LT(c, m_nChannels);
  CHECK(m_vulkanImageBlockUploader == nullptr) << "GL paging textures requested while Vulkan uploader is active";

  if (m_glPagingTexturesDirty.size() < m_nChannels) {
    m_glPagingTexturesDirty.resize(m_nChannels, true);
  }
  if (m_channelPageDirectoryTextures.size() < m_nChannels) {
    m_channelPageDirectoryTextures.resize(m_nChannels);
  }
  if (m_channelPageTableCacheTextures.size() < m_nChannels) {
    m_channelPageTableCacheTextures.resize(m_nChannels);
  }
  if (m_channelImageCacheTextures.size() < m_nChannels) {
    m_channelImageCacheTextures.resize(m_nChannels);
  }

  CHECK_LT(c, m_channelPageDirectories.size());
  CHECK_LT(c, m_channelPageTableCaches.size());

  CHECK(m_pageDirectorySize.x > 0u && m_pageDirectorySize.y > 0u && m_pageDirectorySize.z > 0u) << m_pageDirectorySize;
  CHECK(m_pageTableCacheSize.x > 0u && m_pageTableCacheSize.y > 0u && m_pageTableCacheSize.z > 0u) << m_pageTableCacheSize;

  const glm::uvec3 imageBlockTotal = m_imageBlockSize + m_imageBlockSizePad;
  const glm::uvec3 imageCacheDimensions = m_imageCacheNumBlocks * imageBlockTotal;
  CHECK(imageCacheDimensions.x > 0u && imageCacheDimensions.y > 0u && imageCacheDimensions.z > 0u) << imageCacheDimensions;

  const bool shouldRecreate = m_glPagingTexturesDirty[c] != 0u;
  if (shouldRecreate) {
    m_channelPageDirectoryTextures[c].reset();
    m_channelPageTableCacheTextures[c].reset();
    m_channelImageCacheTextures[c].reset();
  }

  if (!m_channelPageDirectoryTextures[c] || m_channelPageDirectoryTextures[c]->dimension() != m_pageDirectorySize) {
    m_channelPageDirectoryTextures[c] = std::make_unique<Z3DTexture>(GL_TEXTURE_3D,
                                                                     GLint(GL_RGBA32UI),
                                                                     m_pageDirectorySize,
                                                                     GL_RGBA_INTEGER,
                                                                     GL_UNSIGNED_INT,
                                                                     m_channelPageDirectories[c].data(),
                                                                     GLint(GL_NEAREST),
                                                                     GLint(GL_NEAREST));
  }

  if (!m_channelPageTableCacheTextures[c] || m_channelPageTableCacheTextures[c]->dimension() != m_pageTableCacheSize) {
    m_channelPageTableCacheTextures[c] = std::make_unique<Z3DTexture>(GL_TEXTURE_3D,
                                                                      GLint(GL_RGBA32UI),
                                                                      m_pageTableCacheSize,
                                                                      GL_RGBA_INTEGER,
                                                                      GL_UNSIGNED_INT,
                                                                      m_channelPageTableCaches[c].data(),
                                                                      GLint(GL_NEAREST),
                                                                      GLint(GL_NEAREST));
  }

  if (!m_channelImageCacheTextures[c] || m_channelImageCacheTextures[c]->dimension() != imageCacheDimensions) {
    m_channelImageCacheTextures[c] = std::make_unique<Z3DTexture>(GLint(GL_R8),
                                                                  imageCacheDimensions,
                                                                  GL_RED,
                                                                  GL_UNSIGNED_BYTE,
                                                                  nullptr,
                                                                  GLint(GL_LINEAR),
                                                                  GLint(GL_LINEAR),
                                                                  GLint(GL_CLAMP_TO_BORDER));
    m_channelImageCacheTextures[c]->setBorderColor(glm::vec4(0.0f));
    m_channelImageCacheTextures[c]->clearImage();
  }

  m_glPagingTexturesDirty[c] = 0u;
}

void Z3DImg::ensurePageCacheGenerations()
{
  if (m_pageCacheGenerations.size() != m_nChannels) {
    m_pageCacheGenerations.resize(m_nChannels, 0);
  }
}

void Z3DImg::bumpPageCacheGeneration(size_t c)
{
  ensurePageCacheGenerations();
  CHECK_LT(c, m_pageCacheGenerations.size());
  ++m_pageCacheGenerations[c];
}

} // namespace nim

template folly::coro::Task<void> nim::Z3DImg::readImageBlockToQueueAsync<
  folly::UMPSCQueue<std::tuple<size_t, std::shared_ptr<nim::ZImg>, std::optional<std::string>>, true>>(
  size_t,
  const std::vector<std::tuple<glm::uvec4, glm::uvec4*>>&,
  size_t,
  const nim::ZImgInfo&,
  folly::UMPSCQueue<std::tuple<size_t, std::shared_ptr<nim::ZImg>, std::optional<std::string>>, true>&) const;

template folly::coro::Task<void> nim::Z3DImg::readImageBlocksToQueueAsync<
  folly::UMPSCQueue<std::tuple<size_t, std::shared_ptr<nim::ZImg>, std::optional<std::string>>, true>>(
  size_t,
  const std::vector<std::tuple<glm::uvec4, glm::uvec4*>>&,
  const nim::ZImgInfo&,
  folly::UMPSCQueue<std::tuple<size_t, std::shared_ptr<nim::ZImg>, std::optional<std::string>>, true>&,
  nim::ZBenchTimer&,
  size_t) const;
