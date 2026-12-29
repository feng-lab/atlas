#include "zvulkanpagedimageblockuploader.h"
#include "zcommandlineflags.h"

#include "z3drenderervulkanbackend.h"
#include "z3dimg.h"
#include "z3dperfcollector.h"
#include "z3drenderglobalstate.h"
#include "zbenchtimer.h"
#include "zcancellation.h"
#include "zexception.h"
#include "zlog.h"
#include "zrenderthreadexecutor_tls.h"
#include "zvulkandevice.h"
#include "zvulkanresidencymanager.h"
#include "zvulkantexture.h"

#include <folly/CancellationToken.h>
#include <folly/OperationCancelled.h>
#include <folly/MPMCQueue.h>
#include <folly/ScopeGuard.h>
#include <folly/coro/FutureUtil.h>
#include <folly/executors/GlobalExecutor.h>
#include <folly/executors/ThreadPoolExecutor.h>

#include <boost/unordered/unordered_flat_set.hpp>
#include <algorithm>
#include <chrono>
#include <limits>
#include <optional>
#include <tuple>
#include <utility>

ABSL_DECLARE_FLAG(bool, atlas_vk_partial_page_table);
ABSL_DECLARE_FLAG(uint32_t, atlas_log_folly_global_executor_status_interval_in_seconds);
ABSL_DECLARE_FLAG(uint32_t, atlas_3d_paging_queue_poll_interval_ms);

ABSL_FLAG(uint64_t,
          atlas_vk_paging_upload_batch_bytes,
          16ull * 1024 * 1024,
          "Target staging bytes per Vulkan volume upload. Each batch contains at least one padded brick "
          "or one packed XY plane.");

namespace nim {

namespace {

// Recreating the backing can succeed before staging or uploading its contents fails.
// The recorded generation only describes an initialized image.
bool hasMetadataContents(const ZVulkanTexture& texture)
{
  return texture.resident() && texture.layout() != vk::ImageLayout::eUndefined;
}

vk::SamplerCreateInfo makeNearestSampler()
{
  vk::SamplerCreateInfo sampler{};
  sampler.magFilter = vk::Filter::eNearest;
  sampler.minFilter = vk::Filter::eNearest;
  sampler.mipmapMode = vk::SamplerMipmapMode::eNearest;
  sampler.addressModeU = vk::SamplerAddressMode::eClampToEdge;
  sampler.addressModeV = vk::SamplerAddressMode::eClampToEdge;
  sampler.addressModeW = vk::SamplerAddressMode::eClampToEdge;
  sampler.unnormalizedCoordinates = false;
  sampler.borderColor = vk::BorderColor::eIntOpaqueBlack;
  sampler.compareEnable = false;
  sampler.anisotropyEnable = false;
  sampler.maxAnisotropy = 1.0f;
  sampler.minLod = 0.0f;
  sampler.maxLod = 0.0f;
  return sampler;
}

std::unique_ptr<ZVulkanTexture> createUint3DTexture(ZVulkanDevice& device, glm::uvec3 size, bool allowMetadataReadback)
{
  if (size.x == 0u || size.y == 0u || size.z == 0u) {
    return nullptr;
  }

  auto usage = vk::ImageUsageFlagBits::eSampled | vk::ImageUsageFlagBits::eTransferDst;
  // Only the GPU consistency test needs to read these textures back.
  if (allowMetadataReadback) {
    usage |= vk::ImageUsageFlagBits::eTransferSrc;
  }
  auto info = ZVulkanTexture::CreateInfo::make3D(size.x,
                                                 size.y,
                                                 size.z,
                                                 vk::Format::eR32G32B32A32Uint,
                                                 usage,
                                                 vk::MemoryPropertyFlagBits::eDeviceLocal,
                                                 1u,
                                                 false,
                                                 vk::ImageLayout::eShaderReadOnlyOptimal);
  info.createDefaultSampler = false;
  info.residencyClassHint = ZVulkanTexture::ResidencyClassHint::PagedImageMetadataTexture;
  info.samplerInfo = makeNearestSampler();
  return device.createTexture(info);
}

} // namespace

ZVulkanPagedImageBlockUploader::ZVulkanPagedImageBlockUploader(ZVulkanDevice& device, bool allowMetadataReadback)
  : m_device(device)
  , m_allowMetadataReadback(allowMetadataReadback)
  , m_aliveFlag(std::make_shared<std::atomic_bool>(true))
{
  m_metadataProviderId = m_device.residencyManager().registerResourceProvider(ZVulkanResidencyManager::ResourceProvider{
    .resourceClass = ZVulkanResidencyManager::ResourceClass::PagedImageMetadataTexture,
    .priority = 0,
    .owner = this,
    .label = "paged_image_metadata",
    .collectCandidates =
      [this](const ZVulkanResidencyManager::ReclaimRequest&) {
        return metadataEvictionCandidates();
      },
    .evictCandidate =
      [this](const ZVulkanResidencyManager::EvictionCandidate& candidate,
             const ZVulkanResidencyManager::ReclaimRequest& request) {
        return evictMetadataCandidate(candidate, request.reason);
      },
    .report =
      [this]() {
        return metadataMemoryReport();
      },
  });
}

ZVulkanPagedImageBlockUploader::~ZVulkanPagedImageBlockUploader()
{
  if (m_metadataProviderId != 0u) {
    m_device.residencyManager().unregisterResourceProvider(m_metadataProviderId);
    m_metadataProviderId = 0u;
  }

  std::vector<const Z3DImg*> owners;
  {
    std::scoped_lock lock(m_mutex);
    owners.reserve(m_resources.size());
    for (const auto& [image, _] : m_resources) {
      owners.push_back(image);
    }

    // Mark callbacks inactive before dropping the uploader so late Z3DImg
    // destruction callbacks do not touch this uploader after it is gone.
    m_aliveFlag->store(false, std::memory_order_relaxed);
    m_resources.clear();
  }

  // The residency manager owns the paged image-cache textures. If we are being
  // destroyed during a Vulkan -> OpenGL backend switch, the corresponding Z3DImg
  // objects may outlive this uploader, so their destruction callbacks can no
  // longer be relied upon to release residency-managed textures.
  //
  // Invariant: backend-switch / teardown paths must have drained Vulkan work
  // first via preBackendSwitch()/flushForTeardown(), so no managed cache owned
  // by these images remains pinned when releaseOwner() runs below.
  for (const Z3DImg* owner : owners) {
    m_device.residencyManager().releaseOwner(owner);
  }
}

void ZVulkanPagedImageBlockUploader::ensureImageResources(Z3DImg& image)
{
  // Prepare every channel at attach and after structural scale changes.
  // The residency manager still acquires each R8 brick cache on demand.
  std::unique_lock lock(m_mutex);
  for (size_t channel = 0; channel < image.numChannels(); ++channel) {
    ensureChannelResourcesLocked(image, channel, lock);
  }
}

void ZVulkanPagedImageBlockUploader::invalidatePageCaches(Z3DImg& image, size_t channel)
{
  std::scoped_lock lock(m_mutex);
  auto imageIt = m_resources.find(&image);
  if (imageIt == m_resources.end()) {
    return;
  }

  CHECK_LT(channel, imageIt->second.channels.size()) << "Paged-image cache invalidation channel out of range";
  auto& resources = imageIt->second.channels[channel];
  CHECK_EQ(resources.pageDirectoryPinCount, 0u) << "Cannot invalidate pinned Vulkan page directory metadata";
  CHECK_EQ(resources.pageTableCachePinCount, 0u) << "Cannot invalidate pinned Vulkan page-table metadata";

  resources.pageDirectoryUploaded = false;
  resources.pageTableCacheUploaded = false;
  resources.deferred.reset();
  resources.pageDirectoryUploadedGeneration = 0u;
  resources.pageTableCacheUploadedGeneration = 0u;
}

size_t ZVulkanPagedImageBlockUploader::readAndUploadImageBlocks(
  Z3DImg& image,
  size_t channel,
  const std::vector<std::tuple<glm::uvec4, glm::uvec4*>>& pendingTasks,
  ZVulkanPageTableUpdate& update,
  const folly::CancellationToken& cancellationToken,
  ZBenchTimer& timer)
{
  if (pendingTasks.empty()) {
    return 0;
  }

  ensureImageResources(image);

  CHECK(channel <= static_cast<size_t>(std::numeric_limits<uint32_t>::max())) << "Channel index too large";
  const auto channelIndex = static_cast<uint32_t>(channel);
  auto& residency = m_device.residencyManager();
  const auto cacheSize = image.imageCacheSize(channel);
  ZVulkanTexture* imageCacheTexture = residency.pagedImageCacheTexture(image, channelIndex, cacheSize);

  CHECK(imageCacheTexture) << "Vulkan image cache texture missing for channel " << channel;

  auto cpuExecutor = folly::getGlobalCPUExecutor();
  auto* threadPool = dynamic_cast<folly::ThreadPoolExecutor*>(cpuExecutor.get());
  CHECK(threadPool != nullptr);

  const glm::uvec3 extent = image.imageBlockExtent();
  const size_t bytesPerBlock = image.imageBlockByteSize();
  const ZImgInfo resInfo(extent.x, extent.y, extent.z, 1);

  // All copies finish before the caller publishes metadata, even when
  // cancellation or a read error unwinds this fill.
  ZVulkanTexture::R8Uploads uploads(*imageCacheTexture);
  struct ReadyBlock
  {
    glm::uvec4 key;
    glm::uvec4* entry;
    std::shared_ptr<const ZImg> imageBlock;
    bool fromShadow;
  };
  CHECK_GT(bytesPerBlock, 0u);
  const uint64_t stagingBytes =
    std::min<uint64_t>(absl::GetFlag(FLAGS_atlas_vk_paging_upload_batch_bytes), m_device.maxMemoryAllocationSize());
  const size_t capacity = std::min<size_t>(pendingTasks.size(), std::max<uint64_t>(1u, stagingBytes / bytesPerBlock));
  std::vector<ReadyBlock> batch;
  std::vector<ZVulkanTexture::R8BlockUpload> copies;
  boost::unordered_flat_set<glm::uvec3> slots;
  batch.reserve(capacity);
  copies.reserve(capacity);
  slots.reserve(capacity);
  size_t uploadedBlockCount = 0;
  const auto flushBatch = [&]() {
    if (batch.empty()) {
      return;
    }
    // Once mapping starts, finish this batch before honouring cancellation.
    // Page metadata is still private to the CPU until all batches finish.
    maybeCancel(cancellationToken);
    const auto submit = [&]() {
      const auto start = update.measure ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
      // Slot assignment follows LRU order. Only reorder the disjoint copies
      // so adjacent X slots can share a transfer even after eviction.
      std::ranges::sort(copies, {}, [](const auto& copy) {
        const auto& p = copy.offset;
        return std::tuple(p.z, p.y, p.x);
      });
      uploads.upload({extent.x, extent.y, extent.z}, copies);
      if (update.measure) {
        update.brickMs += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
      }
      copies.clear();
      slots.clear();
    };
    for (const auto& block : batch) {
      CHECK(block.entry);
      image.mapImageBlockToCache(channel, block.key, *block.entry, update);
      const glm::uvec3 pos(*block.entry);
      CHECK(pos % extent == glm::uvec3(0));
      // A copy command must never contain overlapping destination regions.
      if (!slots.insert(pos).second) {
        submit();
        slots.insert(pos);
      }
      const auto data =
        std::span<const uint8_t>(block.imageBlock->channelData<uint8_t>(0), block.imageBlock->byteNumber());
      copies.push_back({
        {static_cast<int32_t>(pos.x), static_cast<int32_t>(pos.y), static_cast<int32_t>(pos.z)},
        data
      });
    }
    submit();

    size_t hostHits = 0;
    for (auto& block : batch) {
      if (block.fromShadow) {
        residency.recordPagedImageCacheBlockRestoredFromShadow(image, channelIndex, block.key, extent);
        ++hostHits;
      } else {
        residency.recordPagedImageCacheBlockUpload(image, channelIndex, block.key, extent, std::move(block.imageBlock));
      }
    }
    if (hostHits && Z3DPerfCollector::enabled()) {
      Z3DPerfCollector::instance().noteHostRestores(hostHits);
    }
    uploadedBlockCount += batch.size();
    batch.clear();
  };
  const auto finishUploads = [&]() {
    flushBatch();
    const auto start = update.measure ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
    uploads.wait();
    if (update.measure) {
      update.brickMs += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    }
    timer.recordEvent("image blocks uploading");
  };
  const auto enqueue = [&](ReadyBlock block) {
    batch.push_back(std::move(block));
    if (batch.size() == capacity) {
      flushBatch();
    }
  };

  // Preserve shadow-first order, then fill any spare slots with source reads.
  std::vector<std::tuple<glm::uvec4, glm::uvec4*>> sourcePendingTasks;
  sourcePendingTasks.reserve(pendingTasks.size());
  // Commit the first full batch before a source read can cancel the fill.
  // Later batches can hide local read latency without changing slot order.
  const bool canOverlap = !image.imgPack().isNeuroglancerPrecomputed() && pendingTasks.size() > 2 * capacity;
  std::vector<ReadyBlock> deferredShadows;
  for (const auto& task : pendingTasks) {
    maybeCancel(cancellationToken);
    const auto& [key, entry] = task;
    if (auto shadow = residency.findPagedImageCacheBlockShadow(image, channelIndex, key, extent)) {
      ReadyBlock block{key, entry, std::move(shadow), /*fromShadow=*/true};
      if (canOverlap && uploadedBlockCount) {
        deferredShadows.push_back(std::move(block));
      } else {
        enqueue(std::move(block));
      }
    } else {
      sourcePendingTasks.push_back(task);
    }
  }
  const auto restoreDeferred = [&]() {
    for (auto& block : deferredShadows) {
      maybeCancel(cancellationToken);
      enqueue(std::move(block));
    }
    deferredShadows.clear();
  };
  // Worker concurrency limits active reads, not completed results. Allow at
  // most one batch of source pixels to queue while restoring host blocks.
  if (sourcePendingTasks.empty() || sourcePendingTasks.size() > capacity || deferredShadows.size() < capacity) {
    restoreDeferred();
  }
  if (sourcePendingTasks.empty()) {
    finishUploads();
    return 0;
  }

  folly::UMPSCQueue<std::tuple<size_t, std::shared_ptr<ZImg>, std::optional<std::string>>, true> imgQueue;
  // A cancelled producer can exit without enqueuing a result. Wake the
  // consumer immediately, but still join all readers before destroying the queue.
  const size_t cancelledIndex = sourcePendingTasks.size();
  folly::CancellationCallback wakeConsumer(cancellationToken, [&]() noexcept {
    imgQueue.enqueue(std::make_tuple(cancelledIndex, std::shared_ptr<ZImg>{}, std::optional<std::string>{}));
  });
  const auto maxLocalReads = threadPool->numThreads();
  auto readFuture = folly::coro::toFuture(
    folly::coro::co_withCancellation(
      cancellationToken,
      image.readImageBlocksToQueueAsync(channel, sourcePendingTasks, resInfo, imgQueue, timer, maxLocalReads)),
    cpuExecutor);
  // The reader coroutine captures references to imgQueue/pendingTasks/timer. If we return early (e.g. cancellation),
  // we must wait for it to finish so background tasks don't enqueue into a destroyed queue, corrupting memory.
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
      // Cancellation is expected during progressive rendering. Avoid noisy logs.
      VLOG(2) << "Vulkan paged-image block reader cancelled.";
      return;
    }
    LOG(ERROR) << "Vulkan paged-image block reader failed: " << result.exception().what();
  });

  // Install the reader guard first since a restore can throw or be cancelled.
  restoreDeferred();

  struct PendingReadResult
  {
    std::shared_ptr<ZImg> imageBlock;
    std::optional<std::string> failureMessage;
  };

  size_t emptyBlockCount = 0;
  size_t completedReads = 0;
  size_t processedReads = 0;
  std::vector<std::optional<PendingReadResult>> readyResults(sourcePendingTasks.size());
  std::tuple<size_t, std::shared_ptr<ZImg>, std::optional<std::string>> elem;
  auto lastLog = std::chrono::steady_clock::now();

  // Cache-slot assignment affects later eviction decisions, so commit completed
  // reads in request order while still allowing the reads themselves to run in parallel.
  auto processReadyPrefix = [&]() {
    while (processedReads < readyResults.size() && readyResults[processedReads].has_value()) {
      const auto taskIndex = processedReads;
      auto& result = *readyResults[taskIndex];
      const auto& [pageTableEntryKey, pageTableEntryPtr] = sourcePendingTasks[taskIndex];

      if (result.failureMessage.has_value()) {
        // Keep the slot unmapped so the next discovery can retry the read.
        image.recordPagingFailure(pageTableEntryKey, *result.failureMessage);
      } else if (!result.imageBlock) {
        ++emptyBlockCount;
        *pageTableEntryPtr = image.emptyPageTableEntry();
      } else {
        enqueue({pageTableEntryKey, pageTableEntryPtr, std::move(result.imageBlock), /*fromShadow=*/false});
      }

      readyResults[taskIndex].reset();
      ++processedReads;
    }
  };

  while (processedReads < sourcePendingTasks.size()) {
    maybeCancel(cancellationToken);

    if (imgQueue.try_dequeue_until(
          elem,
          std::chrono::steady_clock::now() +
            std::chrono::milliseconds(absl::GetFlag(FLAGS_atlas_3d_paging_queue_poll_interval_ms)))) {
      const auto taskIndex = std::get<0>(elem);
      if (taskIndex == cancelledIndex) {
        CHECK(cancellationToken.isCancellationRequested());
        throw ZCancellationException();
      }
      CHECK_LT(taskIndex, sourcePendingTasks.size()) << "Vulkan block reader returned an out-of-range task index";
      CHECK(!readyResults[taskIndex].has_value()) << "Vulkan block reader returned a duplicate task index";
      readyResults[taskIndex] =
        PendingReadResult{.imageBlock = std::move(std::get<1>(elem)), .failureMessage = std::move(std::get<2>(elem))};
      ++completedReads;
      processReadyPrefix();
    } else if (readFuture.isReady() && imgQueue.size() == 0) {
      // Reader finished but no more blocks will arrive. Break to surface the underlying error
      // (or crash if it finished "successfully" but failed to enqueue all blocks).
      break;
    }

    if (std::chrono::steady_clock::now() - lastLog >=
        std::chrono::seconds(absl::GetFlag(FLAGS_atlas_log_folly_global_executor_status_interval_in_seconds))) {
      auto stats = threadPool->getPoolStats();
      LOG(INFO) << fmt::format(
        "pending/total task count: {}/{}, active/idle thread count: {}/{}, ready/remaining blocks: {}/{}",
        stats.pendingTaskCount,
        stats.totalTaskCount,
        stats.activeThreadCount,
        stats.idleThreadCount,
        completedReads - processedReads,
        sourcePendingTasks.size() - processedReads);
      lastLog = std::chrono::steady_clock::now();
    }
  }

  // Ensure the reader finished and propagate any unexpected failures.
  std::move(readFuture).get();
  processReadyPrefix();
  CHECK_EQ(processedReads, sourcePendingTasks.size()) << "Vulkan block reader ended before delivering all blocks";

  finishUploads();
  VLOG(2) << "Uploaded " << uploadedBlockCount << " image blocks to Vulkan image cache.";
  return emptyBlockCount;
}

bool ZVulkanPagedImageBlockUploader::ChannelResources::prepareTableUpdate(ZVulkanPageTableUpdate& update,
                                                                          uint64_t generation)
{
  auto earlier = std::exchange(deferred, std::nullopt);
  if (!update.partial || !pageTableCacheUploaded || !hasMetadataContents(*pageTableCache) ||
      update.previousGeneration + 1u != generation) {
    return false;
  }
  if (earlier && earlier->generation == update.previousGeneration) {
    update.includeEarlierChanges(earlier->changes);
  }
  return pageTableCacheUploadedGeneration == update.previousGeneration;
}

void ZVulkanPagedImageBlockUploader::deferPageTableUpdate(Z3DImg& image,
                                                          size_t channel,
                                                          ZVulkanPageTableUpdate&& update)
{
  // Cancellation must not allocate GPU resources or submit work. Keep only
  // the affected coordinates. The next upload reads the latest CPU entries.
  std::scoped_lock lock(m_mutex);
  auto it = m_resources.find(&image);
  if (it == m_resources.end()) {
    return; // No backing to patch on the first bind.
  }
  CHECK_LT(channel, it->second.channels.size());
  auto& slot = it->second.channels[channel];
  const auto generation = image.pageCacheGeneration(channel);
  if (slot.prepareTableUpdate(update, generation)) {
    slot.deferred = ChannelResources::DeferredUpdate{generation, std::move(update)};
  }
}

void ZVulkanPagedImageBlockUploader::uploadPageCaches(Z3DImg& image,
                                                      size_t channel,
                                                      ZVulkanPageTableUpdate& update,
                                                      ZBenchTimer& timer)
{
  VLOG(2) << "Uploading page caches for channel " << channel;
  // Metadata allocation can reclaim memory. Evicting this channel's R8
  // backing would invalidate the very generation we are publishing.
  auto protection = m_device.residencyManager().protectResidentPagedImageCache(image, channel);
  ZVulkanTexture* pageDirectory = nullptr;
  ZVulkanTexture* pageTableCache = nullptr;
  const uint64_t pageCacheGeneration = image.pageCacheGeneration(channel);

  {
    std::unique_lock lock(m_mutex);
    auto& resources = ensureChannelResourcesLocked(image, channel, lock);
    pageDirectory = resources.pageDirectory.get();
    pageTableCache = resources.pageTableCache.get();
  }

  VLOG(2) << "Uploading page directory and page table cache textures";

  auto pageDirectorySpan = image.pageDirectoryView(channel);
  if (pageDirectory && !pageDirectorySpan.empty()) {
    {
      std::scoped_lock lock(m_mutex);
      auto& resources = ensureImageResourcesLocked(image);
      CHECK_LT(channel, resources.channels.size());
      uint32_t& pinCount = resources.channels[channel].pageDirectoryPinCount;
      CHECK_LT(pinCount, std::numeric_limits<uint32_t>::max()) << "Paged-image directory upload pin count overflow";
      ++pinCount;
    }
    auto uploadPinGuard = folly::makeGuard([this, &image, channel]() {
      unpinMetadataTexture(&image, channel, false);
    });

    if (!pageDirectory->resident()) {
      pageDirectory->recreateDeviceResources();
    }
    const auto start = update.measure ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
    pageDirectory->uploadData(pageDirectorySpan.data(),
                              pageDirectorySpan.size_bytes(),
                              vk::ImageLayout::eShaderReadOnlyOptimal);
    if (update.measure) {
      update.directoryMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    }
    update.directoryBytes = pageDirectorySpan.size_bytes();
    std::scoped_lock lock(m_mutex);
    auto& resources = ensureImageResourcesLocked(image);
    CHECK_LT(channel, resources.channels.size());
    resources.channels[channel].pageDirectoryUploaded = true;
    resources.channels[channel].pageDirectoryUploadedGeneration = pageCacheGeneration;
    resources.channels[channel].pageDirectoryLastUsedTick = m_usageTick++;
  }

  auto pageTableSpan = image.pageTableCacheView(channel);
  if (pageTableCache && !pageTableSpan.empty()) {
    // Consume any contiguous changes while pinning the destination. Until
    // the transfer succeeds a retry must assume its contents are unknown.
    {
      std::scoped_lock lock(m_mutex);
      auto& resources = ensureImageResourcesLocked(image);
      CHECK_LT(channel, resources.channels.size());
      auto& slot = resources.channels[channel];
      update.usedPartial = slot.prepareTableUpdate(update, pageCacheGeneration);
      slot.pageTableCacheUploaded = false;
      uint32_t& pinCount = slot.pageTableCachePinCount;
      CHECK_LT(pinCount, std::numeric_limits<uint32_t>::max()) << "Paged-image page-table upload pin count overflow";
      ++pinCount;
    }
    auto uploadPinGuard = folly::makeGuard([this, &image, channel]() {
      unpinMetadataTexture(&image, channel, true);
    });

    if (!pageTableCache->resident()) {
      pageTableCache->recreateDeviceResources();
    }
    const auto start = update.measure ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
    if (update.usedPartial) {
      update.tableBytes =
        pageTableCache->uploadPageTableRegions(pageTableSpan.data(), pageTableSpan.size_bytes(), update);
      // A changed box can cover the whole texture, e.g. a one-block cache.
      update.usedPartial = update.tableBytes < pageTableSpan.size_bytes();
    } else {
      pageTableCache->uploadData(pageTableSpan.data(),
                                 pageTableSpan.size_bytes(),
                                 vk::ImageLayout::eShaderReadOnlyOptimal);
      update.tableBytes = pageTableSpan.size_bytes();
    }
    if (update.measure) {
      update.tableMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    }
    std::scoped_lock lock(m_mutex);
    auto& resources = ensureImageResourcesLocked(image);
    CHECK_LT(channel, resources.channels.size());
    resources.channels[channel].pageTableCacheUploaded = true;
    resources.channels[channel].pageTableCacheUploadedGeneration = pageCacheGeneration;
    resources.channels[channel].pageTableCacheLastUsedTick = m_usageTick++;
  }

  timer.recordEvent("upload page table");
}

void ZVulkanPagedImageBlockUploader::logPagingMemory(const Z3DImg& image,
                                                     size_t channel,
                                                     uint32_t round,
                                                     const ZVulkanPageTableUpdate& update) const
{
  // Sample after the timed fill, outside the uploader lock. Memory providers
  // include this uploader, and walking the process-wide region cache costs CPU.
  CHECK_LT(channel, image.numChannels());
  CHECK_LE(channel, std::numeric_limits<uint32_t>::max());
  const auto stats = m_device.residencyManager().pagingMemoryStats(
    ZVulkanResidencyManager::TextureKey{&image,
                                        ZVulkanResidencyManager::TextureKind::PagedImageCacheR8,
                                        static_cast<uint32_t>(channel)});
  size_t boxes = 0;
  size_t covered = 0;
  for (const auto& box : update.boxes) {
    if (box.end.x != 0) {
      const auto size = box.end - box.begin;
      ++boxes;
      covered += size_t(size.x) * size.y * size.z * sizeof(glm::uvec4);
    }
  }
  LOG(INFO) << fmt::format(
    "VK paging memory: frame={} channel={} round={} generation={} brick_ms={:.3f} directory_ms={:.3f} table_ms={:.3f} "
    "directory_bytes={} table_bytes={} full_table_bytes={} boxes={} box_bytes={} partial={} "
    "shadow_refs={} shadow_blocks={} shadow_bytes={} region_refs={} region_blocks={} region_bytes={} "
    "shared_blocks={} shared_bytes={} unique_host_bytes={} gpu_budget={} gpu_resident={} gpu_cache={} gpu_metadata={} "
    "gpu_scratch={} upload_arena={} immediate_staging={} readback={} "
    "channel_shadow_bytes={} channel_shared_bytes={} region_evictions={} region_evicted_bytes={} "
    "source_tile_bytes={} source_tile_evictions={} source_tile_evicted_bytes={}",
    Z3DRenderGlobalState::instance().currentRenderFrameToken(),
    channel,
    round,
    image.pageCacheGeneration(channel),
    update.brickMs,
    update.directoryMs,
    update.tableMs,
    update.directoryBytes,
    update.tableBytes,
    image.pageTableCacheView(channel).size_bytes(),
    boxes,
    covered,
    update.usedPartial,
    stats.shadowBlocks,
    stats.uniqueShadowBlocks,
    stats.shadowBytes,
    stats.regionBlocks,
    stats.uniqueRegionBlocks,
    stats.regionBytes,
    stats.sharedBlocks,
    stats.sharedBytes,
    stats.uniqueHostBytes,
    stats.gpuBudgetBytes,
    stats.gpuResidentBytes,
    stats.gpuImageCacheBytes,
    stats.gpuMetadataBytes,
    stats.gpuScratchBytes,
    stats.gpuUploadBytes,
    stats.gpuImmediateUploadBytes,
    stats.gpuReadbackBytes,
    stats.channelShadowBytes,
    stats.channelSharedBytes,
    stats.regionEvictions,
    stats.regionEvictedBytes,
    stats.sourceTileBytes,
    stats.sourceTileEvictions,
    stats.sourceTileEvictedBytes);
}

ZVulkanTexture* ZVulkanPagedImageBlockUploader::pageDirectoryTexture(Z3DImg& image, size_t channel)
{
  ZVulkanTexture* texture = nullptr;
  {
    std::unique_lock lock(m_mutex);
    auto& resources = ensureChannelResourcesLocked(image, channel, lock);
    resources.pageDirectoryLastUsedTick = m_usageTick++;
    texture = resources.pageDirectory.get();
  }
  if (texture != nullptr) {
    ensurePageDirectoryResident(image, channel, *texture);
    pinMetadataTextureForActiveSubmission(image, channel, false, *texture);
  }
  return texture;
}

ZVulkanTexture* ZVulkanPagedImageBlockUploader::pageTableTexture(Z3DImg& image, size_t channel)
{
  ZVulkanTexture* texture = nullptr;
  {
    std::unique_lock lock(m_mutex);
    auto& resources = ensureChannelResourcesLocked(image, channel, lock);
    resources.pageTableCacheLastUsedTick = m_usageTick++;
    texture = resources.pageTableCache.get();
  }
  if (texture != nullptr) {
    ensurePageTableResident(image, channel, *texture);
    pinMetadataTextureForActiveSubmission(image, channel, true, *texture);
  }
  return texture;
}

ZVulkanTexture* ZVulkanPagedImageBlockUploader::imageCacheTexture(Z3DImg& image, size_t channel)
{
  // Ensure per-image resources exist (page directory/table) and register owner cleanup.
  {
    std::unique_lock lock(m_mutex);
    ensureChannelResourcesLocked(image, channel, lock);
  }

  CHECK(channel <= static_cast<size_t>(std::numeric_limits<uint32_t>::max())) << "Channel index too large";
  const glm::uvec3 cacheSize = image.imageCacheSize(channel);
  ZVulkanTexture* tex =
    m_device.residencyManager().pagedImageCacheTexture(image, static_cast<uint32_t>(channel), cacheSize);
  if (auto* backend = Z3DRendererVulkanBackend::current()) {
    backend->pinTextureForActiveSubmission(tex);
  }
  return tex;
}

void ZVulkanPagedImageBlockUploader::ensurePageDirectoryResident(Z3DImg& image, size_t channel, ZVulkanTexture& texture)
{
  const uint64_t pageCacheGeneration = image.pageCacheGeneration(channel);
  {
    std::scoped_lock lock(m_mutex);
    auto& resources = ensureImageResourcesLocked(image);
    CHECK_LT(channel, resources.channels.size());
    auto& slot = resources.channels[channel];
    if (hasMetadataContents(texture) && slot.pageDirectoryUploaded &&
        slot.pageDirectoryUploadedGeneration == pageCacheGeneration) {
      return;
    }
    slot.pageDirectoryUploaded = false;
  }

  auto protection = m_device.residencyManager().protectResidentPagedImageCache(image, channel);
  {
    std::scoped_lock lock(m_mutex);
    auto& resources = ensureImageResourcesLocked(image);
    CHECK_LT(channel, resources.channels.size());
    uint32_t& pinCount = resources.channels[channel].pageDirectoryPinCount;
    CHECK_LT(pinCount, std::numeric_limits<uint32_t>::max()) << "Paged-image directory restore pin count overflow";
    ++pinCount;
  }
  auto restorePinGuard = folly::makeGuard([this, &image, channel]() {
    unpinMetadataTexture(&image, channel, false);
  });

  if (!texture.resident()) {
    texture.recreateDeviceResources();
  }
  auto pageDirectorySpan = image.pageDirectoryView(channel);
  CHECK(!pageDirectorySpan.empty()) << "Paged-image directory restore source is empty";
  texture.uploadData(pageDirectorySpan.data(), pageDirectorySpan.size_bytes(), vk::ImageLayout::eShaderReadOnlyOptimal);

  std::scoped_lock lock(m_mutex);
  auto& resources = ensureImageResourcesLocked(image);
  CHECK_LT(channel, resources.channels.size());
  resources.channels[channel].pageDirectoryUploaded = true;
  resources.channels[channel].pageDirectoryUploadedGeneration = pageCacheGeneration;
  resources.channels[channel].pageDirectoryLastUsedTick = m_usageTick++;
}

void ZVulkanPagedImageBlockUploader::ensurePageTableResident(Z3DImg& image, size_t channel, ZVulkanTexture& texture)
{
  const uint64_t pageCacheGeneration = image.pageCacheGeneration(channel);
  {
    std::scoped_lock lock(m_mutex);
    auto& resources = ensureImageResourcesLocked(image);
    CHECK_LT(channel, resources.channels.size());
    auto& slot = resources.channels[channel];
    if (hasMetadataContents(texture) && slot.pageTableCacheUploaded &&
        slot.pageTableCacheUploadedGeneration == pageCacheGeneration) {
      return;
    }
  }

  auto protection = m_device.residencyManager().protectResidentPagedImageCache(image, channel);
  std::optional<ChannelResources::DeferredUpdate> deferred;
  {
    std::scoped_lock lock(m_mutex);
    auto& resources = ensureImageResourcesLocked(image);
    CHECK_LT(channel, resources.channels.size());
    auto& slot = resources.channels[channel];
    if (slot.deferred && slot.deferred->generation == pageCacheGeneration && slot.pageTableCacheUploaded &&
        slot.pageTableCacheUploadedGeneration == slot.deferred->changes.previousGeneration &&
        hasMetadataContents(texture) && absl::GetFlag(FLAGS_atlas_vk_partial_page_table)) {
      deferred = std::move(slot.deferred);
    }
    slot.deferred.reset();
    slot.pageTableCacheUploaded = false;
    uint32_t& pinCount = slot.pageTableCachePinCount;
    CHECK_LT(pinCount, std::numeric_limits<uint32_t>::max()) << "Paged-image page-table restore pin count overflow";
    ++pinCount;
  }
  auto restorePinGuard = folly::makeGuard([this, &image, channel]() {
    unpinMetadataTexture(&image, channel, true);
  });

  if (!texture.resident()) {
    texture.recreateDeviceResources();
  }
  auto pageTableSpan = image.pageTableCacheView(channel);
  CHECK(!pageTableSpan.empty()) << "Paged-image page-table restore source is empty";
  if (deferred) {
    texture.uploadPageTableRegions(pageTableSpan.data(), pageTableSpan.size_bytes(), deferred->changes);
  } else {
    texture.uploadData(pageTableSpan.data(), pageTableSpan.size_bytes(), vk::ImageLayout::eShaderReadOnlyOptimal);
  }

  std::scoped_lock lock(m_mutex);
  auto& resources = ensureImageResourcesLocked(image);
  CHECK_LT(channel, resources.channels.size());
  resources.channels[channel].pageTableCacheUploaded = true;
  resources.channels[channel].pageTableCacheUploadedGeneration = pageCacheGeneration;
  resources.channels[channel].pageTableCacheLastUsedTick = m_usageTick++;
}

void ZVulkanPagedImageBlockUploader::pinMetadataTextureForActiveSubmission(Z3DImg& image,
                                                                           size_t channel,
                                                                           bool pageTable,
                                                                           ZVulkanTexture& texture)
{
  auto* backend = Z3DRendererVulkanBackend::current();
  if (backend == nullptr) {
    return;
  }

  const bool inserted =
    backend->pinExternalResidencyResourceForActiveSubmission(&texture, [this, image = &image, channel, pageTable]() {
      unpinMetadataTexture(image, channel, pageTable);
    });
  if (!inserted) {
    return;
  }

  std::scoped_lock lock(m_mutex);
  auto& resources = ensureImageResourcesLocked(image);
  CHECK_LT(channel, resources.channels.size());
  uint32_t& pinCount =
    pageTable ? resources.channels[channel].pageTableCachePinCount : resources.channels[channel].pageDirectoryPinCount;
  CHECK_LT(pinCount, std::numeric_limits<uint32_t>::max()) << "Paged-image metadata pin count overflow";
  ++pinCount;
}

void ZVulkanPagedImageBlockUploader::unpinMetadataTexture(const Z3DImg* image, size_t channel, bool pageTable)
{
  CHECK(image != nullptr) << "Paged-image metadata unpin requires an image owner";

  std::scoped_lock lock(m_mutex);
  auto imageIt = m_resources.find(image);
  CHECK(imageIt != m_resources.end()) << "Paged-image metadata unpin lost image resources";
  CHECK_LT(channel, imageIt->second.channels.size()) << "Paged-image metadata unpin channel out of range";
  uint32_t& pinCount = pageTable ? imageIt->second.channels[channel].pageTableCachePinCount
                                 : imageIt->second.channels[channel].pageDirectoryPinCount;
  CHECK_GT(pinCount, 0u) << "Paged-image metadata pin count underflow";
  --pinCount;
}

ZVulkanPagedImageBlockUploader::ChannelResources&
ZVulkanPagedImageBlockUploader::ensureChannelResourcesLocked(Z3DImg& image,
                                                             size_t channel,
                                                             std::unique_lock<std::mutex>& lock)
{
  const auto current = [&]() -> ChannelResources& {
    auto& resources = ensureImageResourcesLocked(image);
    CHECK_LT(channel, resources.channels.size());
    return resources.channels[channel];
  };
  // Allocation can synchronously reclaim another image's R8 cache and
  // call invalidatePageCaches(). Release the lock for each allocation so
  // the broker can also account for the directory when sizing the table.
  const auto pdSize = image.pageDirectorySize();
  const auto ptSize = image.pageTableCacheSize();
  if (auto& existing = current(); existing.pageDirectorySize == pdSize && existing.pageTableCacheSize == ptSize) {
    return existing;
  }
  if (current().pageDirectorySize != pdSize) {
    lock.unlock();
    auto directory = createUint3DTexture(m_device, pdSize, m_allowMetadataReadback);
    lock.lock();
    auto& resources = current();
    if (resources.pageDirectorySize != pdSize) {
      CHECK_EQ(resources.pageDirectoryPinCount, 0u);
      resources.pageDirectory = std::move(directory);
      resources.pageDirectorySize = pdSize;
      resources.pageDirectoryUploaded = false;
      resources.pageDirectoryUploadedGeneration = 0u;
      resources.pageDirectoryLastUsedTick = m_usageTick++;
    }
  }

  if (current().pageTableCacheSize != ptSize) {
    lock.unlock();
    auto table = createUint3DTexture(m_device, ptSize, m_allowMetadataReadback);
    lock.lock();
    auto& resources = current();
    if (resources.pageTableCacheSize != ptSize) {
      CHECK_EQ(resources.pageTableCachePinCount, 0u);
      resources.pageTableCache = std::move(table);
      resources.pageTableCacheSize = ptSize;
      resources.pageTableCacheUploaded = false;
      resources.deferred.reset();
      resources.pageTableCacheUploadedGeneration = 0u;
      resources.pageTableCacheLastUsedTick = m_usageTick++;
    }
  }
  return current();
}

std::vector<ZVulkanResidencyManager::EvictionCandidate>
ZVulkanPagedImageBlockUploader::metadataEvictionCandidates() const
{
  std::vector<ZVulkanResidencyManager::EvictionCandidate> candidates;
  if (currentRenderThreadExecutorOrNull() == nullptr || m_device.frameExecutor().inFlightCount() != 0u) {
    return candidates;
  }

  std::unique_lock lock(m_mutex, std::try_to_lock);
  if (!lock.owns_lock()) {
    return candidates;
  }
  for (const auto& resourceEntry : m_resources) {
    const Z3DImg* image = resourceEntry.first;
    const ImageResources& resources = resourceEntry.second;
    for (size_t channel = 0; channel < resources.channels.size(); ++channel) {
      const auto& channelResources = resources.channels[channel];
      auto addCandidate = [&](const std::unique_ptr<ZVulkanTexture>& texture,
                              bool pageTable,
                              uint64_t lastUsedTick,
                              uint32_t pinCount,
                              std::string_view labelKind) {
        if (!texture || !texture->resident()) {
          return;
        }
        const uint64_t residentBytes = texture->allocationSizeBytes();
        if (residentBytes == 0u) {
          return;
        }
        candidates.push_back(ZVulkanResidencyManager::EvictionCandidate{
          .resourceClass = ZVulkanResidencyManager::ResourceClass::PagedImageMetadataTexture,
          .priority = 0,
          .residentBytes = residentBytes,
          .lastUsedEpoch = lastUsedTick,
          .pinCount = pinCount,
          .restoreAvailable = true,
          .userKey0 = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(image)),
          .userKey1 = (static_cast<uint64_t>(channel) << 1u) | (pageTable ? 1u : 0u),
          .label = fmt::format("paged_image_{} owner={} channel={}", labelKind, fmt::ptr(image), channel)});
      };
      addCandidate(channelResources.pageDirectory,
                   false,
                   channelResources.pageDirectoryLastUsedTick,
                   channelResources.pageDirectoryPinCount,
                   "page_directory");
      addCandidate(channelResources.pageTableCache,
                   true,
                   channelResources.pageTableCacheLastUsedTick,
                   channelResources.pageTableCachePinCount,
                   "page_table");
    }
  }
  return candidates;
}

ZVulkanResidencyManager::ReclaimStats
ZVulkanPagedImageBlockUploader::evictMetadataCandidate(const ZVulkanResidencyManager::EvictionCandidate& candidate,
                                                       std::string_view reason)
{
  ZVulkanResidencyManager::ReclaimStats stats{};
  if (candidate.resourceClass != ZVulkanResidencyManager::ResourceClass::PagedImageMetadataTexture ||
      candidate.userKey0 == 0u) {
    return stats;
  }
  if (currentRenderThreadExecutorOrNull() == nullptr || m_device.frameExecutor().inFlightCount() != 0u) {
    return stats;
  }

  const auto* image = reinterpret_cast<const Z3DImg*>(static_cast<uintptr_t>(candidate.userKey0));
  const size_t channel = static_cast<size_t>(candidate.userKey1 >> 1u);
  const bool pageTable = (candidate.userKey1 & 1u) != 0u;

  std::scoped_lock lock(m_mutex);
  auto imageIt = m_resources.find(image);
  if (imageIt == m_resources.end() || channel >= imageIt->second.channels.size()) {
    return stats;
  }
  auto& resources = imageIt->second.channels[channel];
  auto& texture = pageTable ? resources.pageTableCache : resources.pageDirectory;
  const uint32_t pinCount = pageTable ? resources.pageTableCachePinCount : resources.pageDirectoryPinCount;
  if (!texture || !texture->resident() || pinCount > 0u) {
    return stats;
  }

  const uint64_t releasedBytes = texture->allocationSizeBytes();
  texture->releaseDeviceResources();
  if (pageTable) {
    resources.deferred.reset();
    resources.pageTableCacheUploaded = false;
  }
  stats.resourcesReleased = 1u;
  stats.bytesReleased = releasedBytes;
  VLOG(1) << fmt::format("VK paged-image metadata evict: kind={} owner={} channel={} bytes={}B reason='{}'",
                         pageTable ? "page_table" : "page_directory",
                         fmt::ptr(image),
                         channel,
                         releasedBytes,
                         reason.empty() ? "<unspecified>" : std::string(reason));
  return stats;
}

ZVulkanResidencyManager::ResourceReport ZVulkanPagedImageBlockUploader::metadataMemoryReport() const
{
  ZVulkanResidencyManager::ResourceReport report{};
  report.resourceClass = ZVulkanResidencyManager::ResourceClass::PagedImageMetadataTexture;
  report.label = "paged_image_metadata";

  std::unique_lock lock(m_mutex, std::try_to_lock);
  if (!lock.owns_lock()) {
    return report;
  }
  for (const auto& [_, resources] : m_resources) {
    for (const auto& channelResources : resources.channels) {
      for (const auto* texture : {channelResources.pageDirectory.get(), channelResources.pageTableCache.get()}) {
        if (texture == nullptr || !texture->resident()) {
          continue;
        }
        report.residentObjects++;
        if ((texture == channelResources.pageDirectory.get() && channelResources.pageDirectoryPinCount > 0u) ||
            (texture == channelResources.pageTableCache.get() && channelResources.pageTableCachePinCount > 0u)) {
          report.pinnedObjects++;
        }
        report.residentBytes += texture->allocationSizeBytes();
      }
    }
  }
  return report;
}

ZVulkanPagedImageBlockUploader::ImageResources&
ZVulkanPagedImageBlockUploader::ensureImageResourcesLocked(Z3DImg& image)
{
  auto it = m_resources.find(&image);
  if (it == m_resources.end()) {
    ImageResources resources;
    resources.channels.resize(image.numChannels());
    auto [inserted, _] = m_resources.emplace(&image, std::move(resources));
    it = inserted;
  }

  if (!it->second.destructionRegistered) {
    std::weak_ptr<std::atomic_bool> alive = m_aliveFlag;
    ZVulkanPagedImageBlockUploader* self = this;
    ZVulkanDevice* dev = &m_device;
    image.addDestructionCallback([alive, self, dev, key = &image]() {
      auto alivePtr = alive.lock();
      if (!alivePtr || !alivePtr->load(std::memory_order_relaxed)) {
        return;
      }
      if (dev) {
        dev->residencyManager().releaseOwner(key);
      }
      std::scoped_lock guard(self->m_mutex);
      self->m_resources.erase(key);
    });
    it->second.destructionRegistered = true;
  }

  if (it->second.channels.size() != image.numChannels()) {
    it->second.channels.resize(image.numChannels());
  }
  return it->second;
}

const ZVulkanPagedImageBlockUploader::ImageResources*
ZVulkanPagedImageBlockUploader::findImageResourcesLocked(const Z3DImg& image) const
{
  auto it = m_resources.find(&image);
  if (it == m_resources.end()) {
    return nullptr;
  }
  return &it->second;
}

} // namespace nim
