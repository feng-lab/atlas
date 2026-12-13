#include "z3dcompositor.h"
#include "z3dgpuinfo.h"
#include "z3dimg.h"
#include "z3drendererbase.h"
#include "z3drenderervulkanbackend.h"
#include "z3drenderglobalstate.h"
#include "z3drenderingengine.h"
#include "z3dtiledescriptor.h"
#include "zbenchtimer.h"
#include "zcancellation.h"
#include "zcommandlineflags.h"
#include "zdoc.h"
#include "zimgdoc.h"
#include "zimgpack.h"
#include "zjson.h"
#include "zlog.h"
#include "zrenderthreadexecutor_tls.h"
#include "zswc.h"
#include "zswcdoc.h"
#include "zvulkanbindlessdescriptorset.h"
#include "zvulkanbuffer.h"
#include "zvulkancontext.h"
#include "zvulkandescriptorpool.h"
#include "zvulkandescriptorset.h"
#include "zvulkandevice.h"
#include "zvulkanlinearscript.h"
#include "zvulkanpagedimageblockuploader.h"
#include "zvulkanpipelinecontext_raii.h"
#include "zvulkanrenderconversions.h"
#include "zvulkanresidencymanager.h"
#include "zvulkanshader.h"
#include "zvulkantexture.h"

#include <absl/flags/flag.h>
#include <folly/ScopeGuard.h>
#include <gtest/gtest.h>

#include <QApplication>
#include <QImage>
#include <QSignalSpy>
#include <QTemporaryDir>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

ABSL_DECLARE_FLAG(nim::RenderBackend, atlas_default_render_backend);

namespace nim {
namespace {

bool vulkanSmokeEnabled()
{
  const char* enabled = std::getenv("ATLAS_ENABLE_VULKAN_SMOKE_TEST");
  return enabled != nullptr && std::string_view(enabled) == "1";
}

std::unique_ptr<QApplication> makeSmokeTestApplicationIfNeeded()
{
  if (QApplication::instance() != nullptr) {
    return {};
  }

#if defined(__linux__)
  static int argc = 3;
  static char arg0[] = "zvulkantileworkerpooltest";
  static char arg1[] = "-platform";
  static char arg2[] = "offscreen";
  static char* argv[] = {arg0, arg1, arg2, nullptr};
#else
  static int argc = 1;
  static char arg0[] = "zvulkantileworkerpooltest";
  static char* argv[] = {arg0, nullptr};
#endif
  return std::make_unique<QApplication>(argc, argv);
}

class DroppedUnflushedNodesWarningCapture final : public absl::LogSink
{
public:
  DroppedUnflushedNodesWarningCapture()
  {
    addLogSink(this);
  }

  ~DroppedUnflushedNodesWarningCapture() override
  {
    removeLogSink(this);
  }

  void Send(const absl::LogEntry& entry) override
  {
    static constexpr std::string_view kWarning =
      "ZVulkanLinearScript dropping unflushed nodes during exception unwinding";
    if (entry.log_severity() >= absl::LogSeverity::kWarning &&
        std::string(entry.text_message_with_prefix()).find(kWarning) != std::string::npos) {
      m_count.fetch_add(1u, std::memory_order_relaxed);
    }
  }

  [[nodiscard]] size_t count() const
  {
    return m_count.load(std::memory_order_relaxed);
  }

private:
  std::atomic<size_t> m_count = 0u;
};

void runCancelledLinearScriptFlush(Z3DRendererBase& renderer,
                                   Z3DRendererVulkanBackend& backend,
                                   bool& preRecordRan,
                                   bool& commandRan,
                                   std::weak_ptr<int>& keepAliveSentinel,
                                   bool& keepAliveReleasedBeforeUnwind)
{
  ZVulkanLinearScript script(renderer, backend, "cancelled_pre_frame_test");
  script.preRecord("cancelled_pre_record", {}, [&](Z3DRendererVulkanBackend&, Z3DRendererBase&) {
    preRecordRan = true;
  });
  script.commandsInSubmission("cancelled_deferred_commands", {}, [&](Z3DRendererVulkanBackend&) {
    commandRan = true;
  });

  auto sentinel = std::make_shared<int>(1);
  keepAliveSentinel = sentinel;
  script.keepAlive(std::move(sentinel));

  Z3DRenderGlobalState::instance().requestCancellation();
  try {
    // Ordinary commands are an immediate safe-point flush, matching the
    // compositor readback enqueue path that exposed the misleading warning.
    script.commands("cancelled_command_flush", {}, [](Z3DRendererVulkanBackend&) {});
  }
  catch (const ZCancellationException&) {
    keepAliveReleasedBeforeUnwind = keepAliveSentinel.expired();
    throw;
  }
}

enum class WorkerExecution
{
  SameAdapterBatch,
  DistinctDevicesBatch
};

TEST(ZVulkanLinearScriptTest, CancelledPreFrameFlushDiscardsPendingWorkWithoutWarning)
{
  if (!vulkanSmokeEnabled()) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_VULKAN_SMOKE_TEST=1 with a Vulkan ICD to run the linear-script smoke";
  }

  auto ownedApplication = makeSmokeTestApplicationIfNeeded();

  absl::FlagSaver flagSaver;
  absl::SetFlag(&FLAGS_atlas_default_render_backend, RenderBackend::Vulkan);

  ZDoc doc;
  auto canonical = std::make_unique<Z3DRenderingEngine>(doc);
  canonical->init();

  auto& renderer = canonical->compositor().rendererBase();
  auto* backend = dynamic_cast<Z3DRendererVulkanBackend*>(renderer.backend());
  ASSERT_NE(backend, nullptr);
  ASSERT_FALSE(renderer.isVulkanFrameActive());

  auto& globalState = Z3DRenderGlobalState::instance();
  const auto checkpoint = globalState.idleCancellationCheckpoint();
  ASSERT_TRUE(checkpoint.has_value());
  auto cancellationSource = globalState.tryAcquireCancellationSource(*checkpoint);
  ASSERT_NE(cancellationSource, nullptr);
  auto releaseCancellationSource = folly::makeGuard([&]() {
    globalState.releaseCancellationSource(cancellationSource);
  });

  bool preRecordRan = false;
  bool commandRan = false;
  std::weak_ptr<int> keepAliveSentinel;
  bool keepAliveReleasedBeforeUnwind = false;
  DroppedUnflushedNodesWarningCapture warningCapture;

  EXPECT_THROW(runCancelledLinearScriptFlush(renderer,
                                             *backend,
                                             preRecordRan,
                                             commandRan,
                                             keepAliveSentinel,
                                             keepAliveReleasedBeforeUnwind),
               ZCancellationException);

  EXPECT_FALSE(preRecordRan);
  EXPECT_FALSE(commandRan);
  EXPECT_TRUE(keepAliveReleasedBeforeUnwind);
  EXPECT_TRUE(keepAliveSentinel.expired());
  EXPECT_FALSE(renderer.isVulkanFrameActive());
  EXPECT_EQ(warningCapture.count(), 0u);

  globalState.releaseCancellationSource(cancellationSource);
  releaseCancellationSource.dismiss();
  canonical.reset();
  EXPECT_EQ(currentRenderThreadExecutorOrNull(), nullptr);
}

TEST(ZVulkanBlockIdCompactionTest, ParallelFlushPreservesCollidingIds)
{
  if (!vulkanSmokeEnabled()) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_VULKAN_SMOKE_TEST=1 with a Vulkan ICD to run the block-ID smoke";
  }

  auto ownedApplication = makeSmokeTestApplicationIfNeeded();
  ZVulkanContext context;
  auto device = context.createDevice();
  ASSERT_NE(device, nullptr);
  device->prepareBindlessDescriptorState();

  // Fill an entire workgroup with distinct IDs that collide in the low ten bits.
  // The partial group repeats IDs within and across pixels and includes both sentinels.
  constexpr uint32_t kWidth = 16u;
  constexpr uint32_t kHeight = kWidth + 1u;
  constexpr uint32_t kFullGroup = kWidth * kWidth * 4u;
  constexpr uint32_t kDistinct = kFullGroup + kWidth;
  constexpr auto blockId = [](uint32_t i) {
    return 1u + kFullGroup * i;
  };
  constexpr uint32_t kMaxId = blockId(kDistinct - 1u);
  std::array<uint32_t, kWidth * kHeight * 4u> pixels{};
  for (uint32_t i = 0; i < kFullGroup; ++i) {
    pixels[i] = blockId(i);
  }
  for (uint32_t x = 0; x < kWidth; ++x) {
    auto* pixel = pixels.data() + kFullGroup + 4u * x;
    pixel[0] = pixel[1] = blockId(kFullGroup + x);
    pixel[2] = blockId(kFullGroup + (x + 1u) % kWidth);
    pixel[3] = x == 0u ? 0xffffffffu : 0u;
  }
  using Usage = vk::ImageUsageFlagBits;
  auto input = device->createTexture(kWidth,
                                     kHeight,
                                     vk::Format::eR32G32B32A32Uint,
                                     Usage::eSampled | Usage::eStorage | Usage::eTransferDst,
                                     vk::MemoryPropertyFlagBits::eDeviceLocal);
  input->uploadData(pixels.data(), sizeof(pixels), vk::ImageLayout::eGeneral);
  auto frame = device->frameExecutor().beginFrame();
  device->beginBindlessFrameSlot(frame);
  auto& table = device->bindlessSampledImagesForFrame(frame);
  const uint32_t sampledIndex =
    table.registerTexture({.kind = ZVulkanBindlessDescriptorSet::Kind::UTexture2D, .texture = input.get()});

  // All three shaders can share the same layout. The sampled variant uses only binding 0 of set 1.
  constexpr auto stage = vk::ShaderStageFlagBits::eCompute;
  const std::array bindings{
    vk::DescriptorSetLayoutBinding{0u, vk::DescriptorType::eStorageBuffer, 1u, stage},
    vk::DescriptorSetLayoutBinding{1u, vk::DescriptorType::eStorageImage,  1u, stage}
  };
  vk::raii::DescriptorSetLayout ioLayout(
    context.device(),
    vk::DescriptorSetLayoutCreateInfo{.bindingCount = bindings.size(), .pBindings = bindings.data()});
  const std::array layouts{device->bindlessSampledImageDescriptorSetLayout(), *ioLayout};
  const vk::PushConstantRange range{.stageFlags = stage, .size = 6u * sizeof(uint32_t)};
  vk::raii::PipelineLayout layout(context.device(),
                                  vk::PipelineLayoutCreateInfo{.setLayoutCount = layouts.size(),
                                                               .pSetLayouts = layouts.data(),
                                                               .pushConstantRangeCount = 1u,
                                                               .pPushConstantRanges = &range});
  auto pool = device->createTransientDescriptorPool();
  using Method = VulkanBlockIdCompactionMethod;
  const auto verify = [&](Method method, uint32_t maxId) {
    SCOPED_TRACE(std::string(blockIdCompactionMethodName(method)));
    SCOPED_TRACE(maxId);
    const bool mark = method == Method::AppendStorageParallelFlushGpuUnique;
    constexpr uint32_t kHeaderWords = 1u + 8u; // Count or presence flag, then eight attachment counts.
    constexpr uint32_t kAttachment = 1u;
    const uint32_t capacity = mark ? maxId / 32u + 1u : static_cast<uint32_t>(pixels.size());
    const uint32_t words = kHeaderWords + capacity;
    using BufferUsage = vk::BufferUsageFlagBits;
    using Memory = vk::MemoryPropertyFlagBits;
    const size_t bytes = words * sizeof(uint32_t);
    // Match the renderer's device-local atomics and separate host readback.
    auto output =
      device->createBuffer(bytes,
                           BufferUsage::eStorageBuffer | BufferUsage::eTransferSrc | BufferUsage::eTransferDst,
                           Memory::eDeviceLocal);
    auto staging = device->createBufferInPool(bytes,
                                              BufferUsage::eTransferDst,
                                              Memory::eHostVisible | Memory::eHostCoherent | Memory::eHostCached,
                                              device->readbackStagingPool());
    auto io = device->createDescriptorSet(*pool, *ioLayout);
    io->updateStorageBuffer(0u, *output);
    io->updateStorageImage(1u, *input);
    const std::array sets{table.descriptorSet(), io->descriptorSet()};
    const auto spirv =
      ZVulkanShader::readSPIRVFile(ZVulkanShader::spirvResourcePath(blockIdCompactionShaderFile(method)));
    vk::raii::ShaderModule module(
      context.device(),
      vk::ShaderModuleCreateInfo{.codeSize = spirv.size() * sizeof(uint32_t), .pCode = spirv.data()});
    const vk::PipelineShaderStageCreateInfo shader{.stage = stage, .module = *module, .pName = "main"};
    vk::raii::Pipeline pipeline(context.device(),
                                nullptr,
                                vk::ComputePipelineCreateInfo{.stage = shader, .layout = *layout});
    const std::array push{kWidth, kHeight, kWidth, capacity, kAttachment, mark ? maxId : sampledIndex};
    device->frameExecutor().executeImmediate([&](vk::raii::CommandBuffer& cmd) {
      using Stage = vk::PipelineStageFlagBits2;
      using Access = vk::AccessFlagBits2;
      const auto barrier = [&](vk::MemoryBarrier2 dependency) {
        cmd.pipelineBarrier2(vk::DependencyInfo{.memoryBarrierCount = 1u, .pMemoryBarriers = &dependency});
      };
      cmd.fillBuffer(output->buffer(), 0u, bytes, 0u);
      barrier({.srcStageMask = Stage::eTransfer,
               .srcAccessMask = Access::eTransferWrite,
               .dstStageMask = Stage::eComputeShader,
               .dstAccessMask = Access::eShaderRead | Access::eShaderWrite});
      ZVulkanPipelineCommandRecorder recorder(cmd);
      recorder.recordComputePass({.pipeline = &pipeline,
                                  .pipelineLayout = &layout,
                                  .descriptorSets = sets,
                                  .pushConstantsData = push.data(),
                                  .pushConstantsSize = sizeof(push),
                                  .pushConstantsStages = stage,
                                  .groupY = 2u});
      barrier({.srcStageMask = Stage::eComputeShader | Stage::eTransfer,
               .srcAccessMask = Access::eShaderWrite | Access::eTransferWrite,
               .dstStageMask = Stage::eTransfer,
               .dstAccessMask = Access::eTransferRead});
      cmd.copyBuffer(output->buffer(), staging->buffer(), vk::BufferCopy{.size = bytes});
      barrier({.srcStageMask = Stage::eTransfer,
               .srcAccessMask = Access::eTransferWrite,
               .dstStageMask = Stage::eHost,
               .dstAccessMask = Access::eHostRead});
    });

    auto mapping = staging->mapRange(0u, bytes);
    auto* result = mapping.as<uint32_t>();
    std::vector<uint32_t> expected(words);
    for (uint32_t i = 0; i < kDistinct; ++i) {
      const uint32_t id = blockId(i);
      if (id > maxId) {
        expected[1] = 0x80000000u; // Invalid block-ID flag in counts[0].
        continue;
      }
      ++expected[1u + kAttachment];
      if (mark) {
        expected[0] = 1u;
        expected[kHeaderWords + id / 32u] |= 1u << (id % 32u);
      } else {
        expected[kHeaderWords + i] = id;
        ++expected[0];
      }
    }
    if (!mark) {
      // Workgroups append in arbitrary order. Sort only the expected payload
      // length so even a corrupt GPU count cannot extend the mapped range.
      std::sort(result + kHeaderWords, result + kHeaderWords + expected[0]);
    }
    const auto [want, got] = std::mismatch(expected.begin(), expected.end(), result);
    if (want != expected.end()) {
      ADD_FAILURE() << "SSBO word " << (want - expected.begin()) << " expected " << *want << " but got " << *got;
    }
  };
  verify(Method::AppendStorageParallelFlushGpuUnique, kMaxId);
  verify(Method::AppendStorageParallelFlushGpuUnique, kMaxId - 1u);
  verify(Method::AppendStorageParallelFlush, kMaxId);
  verify(Method::AppendSampledParallelFlush, kMaxId);
}

TEST(ZVulkanImagePagingTest, ReuseEvictedBlocksOnlyWithMatchingConversion)
{
  if (!vulkanSmokeEnabled()) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_VULKAN_SMOKE_TEST=1 with a Vulkan ICD to run the image paging smoke";
  }
  auto ownedApplication = makeSmokeTestApplicationIfNeeded();
  absl::FlagSaver flagSaver;
  ASSERT_TRUE(setCommandLineOption("atlas_image_block_size", "64"));
  ASSERT_TRUE(setCommandLineOption("atlas_3d_preview_max_dimension", "512"));
  ZVulkanContext context;
  auto device = context.createDevice();
  ASSERT_NE(device, nullptr);
  ZVulkanPagedImageBlockUploader uploader(*device);

  // Exceed the 3D texture width without needing a large source or a large GPU cache.
  QTemporaryDir directory;
  ASSERT_TRUE(directory.isValid());
  const auto path = directory.filePath(QStringLiteral("gradient.tif"));
  ZImg source(ZImgInfo(Z3DGpuInfo::instance().max3DTextureSize() + 1u, 32, 8, 1, 1, sizeof(uint16_t)));
  for (size_t z = 0; z < source.depth(); ++z) {
    for (size_t y = 0; y < source.height(); ++y) {
      for (size_t x = 0; x < source.width(); ++x) {
        *source.data<uint16_t>(x, y, z) = static_cast<uint16_t>(16384 + x * 4 + z * 512);
      }
    }
  }
  source.save(path, FileFormat::Tiff);
  ZImgPack pack(ZImgSource(path, ZImgRegion(), 0, FileFormat::Tiff));

  // One padded R8 brick and one page-table block. Each new brick replaces the previous slot.
  constexpr Z3DPagingCacheBudget budget{64u * 64 * 64, 32u * 32 * 32 * sizeof(glm::uvec4)};
  const std::vector<glm::dvec2> rangeA{
    {0., 65535.}
  };
  const std::vector<glm::dvec2> rangeB{
    {0., 32768.}
  };
  Z3DImg image(pack, glm::vec3(1.f), rangeA, budget);
  ASSERT_TRUE(image.isVolumeDownsampled());
  ASSERT_GE(image.maxPagedBlockID(), 2u);
  ASSERT_EQ(image.numCachedImages(0), 1u);
  image.attachVulkanImageBlockUploader(&uploader);
  image.setChannelDisplayRanges(rangeA);

  const auto readBrick = [&](Z3DImg& owner, uint32_t x, size_t level = 0) {
    ZBenchTimer timer;
    const uint32_t id = owner.posToBlockIDsLevels().at(level).x + x;
    const auto fill = owner.updateAndUploadPageDirectoryCaches({id}, 0, {}, timer);
    EXPECT_TRUE(fill.filled);
    EXPECT_EQ(fill.failedBlockCount, 0u);
    std::vector<uint8_t> bytes(owner.imageBlockByteSize());
    uploader.imageCacheTexture(owner, 0)->downloadData(bytes.data(), bytes.size());
    return bytes;
  };

  const auto firstA = readBrick(image, 0);
  image.setChannelDisplayRanges(rangeB);
  std::vector<uint8_t> shadow;
  const auto copyFirstShadow = [&]() {
    return device->residencyManager().copyPagedImageCacheBlockShadow(image,
                                                                     0,
                                                                     glm::uvec4(0),
                                                                     image.imageBlockExtent(),
                                                                     shadow);
  };
  EXPECT_FALSE(copyFirstShadow());
  const auto firstB = readBrick(image, 0);
  EXPECT_NE(firstB, firstA);
  const auto secondB = readBrick(image, 1);
  EXPECT_NE(secondB, firstB);
  EXPECT_EQ(readBrick(image, 0), firstB);

  // Evict the whole GPU backing and require the restored image to agree with a fresh B owner.
  using Manager = ZVulkanResidencyManager;
  const auto generation = image.pageCacheGeneration(0);
  const auto reclaimed = device->residencyManager().reclaimMemory({
    .requestClass = Manager::ResourceClass::PagedImageCacheR8,
    .force = true,
    .reason = "display_range_test",
    .scope = Manager::ReclaimScope::RequestedClassOnly,
  });
  ASSERT_EQ(reclaimed.resourcesReleased, 1u);
  ASSERT_GT(image.pageCacheGeneration(0), generation);
  ASSERT_TRUE(copyFirstShadow());
  EXPECT_EQ(shadow, firstB);
  Z3DImg reference(pack, glm::vec3(1.f), rangeB, budget);
  reference.attachVulkanImageBlockUploader(&uploader);
  reference.setChannelDisplayRanges(rangeB);
  for (const uint32_t x : {0u, 1u}) {
    SCOPED_TRACE(x);
    const auto expected = readBrick(reference, x);
    EXPECT_EQ(x == 0 ? firstB : secondB, expected);
    EXPECT_EQ(readBrick(image, x), expected);
  }

  // Without physical spacing metadata the transform also determines the source sampling at each LOD.
  const auto isotropic = readBrick(image, 0, 1);
  const glm::vec3 anisotropicScale(1.f, 1.f, 4.f);
  image.setScale(anisotropicScale);
  ASSERT_NE(image.pageSourceScale(1), reference.pageSourceScale(1));
  const auto anisotropic = readBrick(image, 0, 1);
  EXPECT_NE(anisotropic, isotropic);
  reference.setScale(anisotropicScale);
  EXPECT_EQ(anisotropic, readBrick(reference, 0, 1));
}

TEST(ZVulkanImagePagingTest, MipKeepsTheFrontmostEqualPeakAcrossRounds)
{
  if (!vulkanSmokeEnabled()) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_VULKAN_SMOKE_TEST=1 with a Vulkan ICD to run the image paging smoke";
  }
  auto ownedApplication = makeSmokeTestApplicationIfNeeded();
  absl::FlagSaver flagSaver;
  absl::SetFlag(&FLAGS_atlas_default_render_backend, RenderBackend::Vulkan);
  ASSERT_TRUE(setCommandLineOption("atlas_image_block_size", "64"));
  ASSERT_TRUE(setCommandLineOption("atlas_volume_rendering_maximum_round", "100"));

  // A 60-voxel interior gives this ray 39 blocks, more than the 32 IDs a single
  // discovery pass can request. An opaque slice separates the two equal peaks.
  QTemporaryDir directory;
  ASSERT_TRUE(directory.isValid());
  const QString path = directory.filePath(QStringLiteral("peaks.tif"));
  ZImg volume(ZImgInfo(2305, 48, 48));
  volume.fill(1);
  for (size_t z = 0; z < volume.depth(); ++z) {
    for (size_t y = 0; y < volume.height(); ++y) {
      const uint8_t peak = y % 2 == 0 ? 101 : 100;
      std::fill_n(volume.data<uint8_t>(100, y, z), 6, peak);
      std::fill_n(volume.data<uint8_t>(1150, y, z), 5, 25);
      std::fill_n(volume.data<uint8_t>(2185, y, z), 6, peak);
    }
  }
  volume.save(path, FileFormat::Tiff);
  ZDoc doc;
  QString error;
  const size_t id = doc.imgDoc().loadFile(path, error);
  ASSERT_NE(id, 0u) << error.toStdString();
  doc.imgDoc().setImgChannelColor(id, 0, col4(255, 255, 255));

  Z3DRenderingEngine engine(doc);
  engine.init();
  engine.setOutputSize(glm::uvec2(421));
  engine.globalParas().transparencyMethod.select(QStringLiteral("Weighted Average"));
  json::object state;
  engine.write(id, state);
  state["Full Resolution Rendering Bool"] = true;
  state["Compositing StringIntOption"] = "MIP Opaque";
  state["Sampling Rate Float"] = 1.0;
  state["Channel 1 Display Range DoubleSpan"] = json::array{0.0, 255.0};
  state["Show X Slice Bool"] = true;
  state["X Slice Position Int"] = 1152;
  engine.read(id, state);
  // The center ray samples 100.25 at both peaks. Saving the first peak in a
  // single UNORM16 channel rounds it down, so the rear peak wins on resume.
  engine.camera().setCamera({-1600.f, 23.75f, 24.f}, {1152.f, 23.75f, 24.f}, {0.f, 0.f, 1.f});
  engine.camera().setFrustum(glm::radians(10.f), 1.f, 1.f, 5000.f);
  const QString output = directory.filePath(QStringLiteral("peaks.png"));
  ASSERT_TRUE(engine.takeFixedSizeScreenShot(output, 421, 421));
  const QImage pixels(output);
  ASSERT_EQ(pixels.size(), QSize(421, 421));
  EXPECT_NEAR(pixels.pixelColor(210, 210).red(), 100, 1);
}

TEST(ZVulkanImageDepthTest, OpaqueSliceOccludesOnlyTheVolumeBehindIt)
{
  if (!vulkanSmokeEnabled()) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_VULKAN_SMOKE_TEST=1 with a Vulkan ICD to run the image depth smoke";
  }
  auto ownedApplication = makeSmokeTestApplicationIfNeeded();
  absl::FlagSaver flagSaver;
  absl::SetFlag(&FLAGS_atlas_default_render_backend, RenderBackend::Vulkan);

  QTemporaryDir directory;
  ASSERT_TRUE(directory.isValid());
  const QString source = directory.filePath(QStringLiteral("slabs.tif"));
  ZImg volume(ZImgInfo(256, 192, 64));
  volume.fill(0);
  // The camera looks along +Z. The left bright slab is in front of the
  // opaque slice at Z=32 and the right bright slab is behind it.
  for (size_t dz = 0; dz < 5; ++dz) {
    std::fill_n(volume.data<uint8_t>(0, 0, 30 + dz), 256 * 192, 80);
    for (size_t y = 24; y < 168; ++y) {
      std::fill_n(volume.data<uint8_t>(28, y, 11 + dz), 86, 220);
      std::fill_n(volume.data<uint8_t>(142, y, 49 + dz), 86, 220);
    }
  }
  volume.save(source);
  ZDoc doc;
  QString error;
  const size_t id = doc.imgDoc().loadFile(source, error);
  ASSERT_NE(id, 0u) << error.toStdString();
  doc.imgDoc().setImgChannelColor(id, 0, col4(255, 255, 255));

  Z3DRenderingEngine engine(doc);
  engine.init();
  engine.setOutputSize(glm::uvec2(320, 240));
  json::object state;
  engine.write(id, state);
  ASSERT_TRUE(state.contains("ViewObjType"));
  state["Compositing StringIntOption"] = "MIP Opaque";
  state["Channel 1 Display Range DoubleSpan"] = json::array{0.0, 255.0};
  state["Show Z Slice Bool"] = true;
  state["Z Slice Position Int"] = 32;
  engine.camera().setCamera({128.f, 96.f, -255.f}, {128.f, 96.f, 32.f}, {0.f, -1.f, 0.f});

  for (bool stayOnTop : {false, true}) {
    SCOPED_TRACE(stayOnTop);
    state["Stay On Top Bool"] = stayOnTop;
    engine.read(id, state);
    for (const auto& mode : {QStringLiteral("Weighted Average"), QStringLiteral("Weighted Blended")}) {
      SCOPED_TRACE(mode.toStdString());
      engine.globalParas().transparencyMethod.select(mode);
      const QString output =
        directory.filePath(mode + (stayOnTop ? QStringLiteral("-top.png") : QStringLiteral(".png")));
      ASSERT_TRUE(engine.takeFixedSizeScreenShot(output, 320, 240));
      const QImage pixels(output);
      ASSERT_EQ(pixels.size(), QSize(320, 240));
      EXPECT_NEAR(pixels.pixelColor(100, 120).red(), 220, 1);
      EXPECT_NEAR(pixels.pixelColor(220, 120).red(), 80, 1);
    }
  }

  // The non-OIT overlay used to abort when sampling its own render target.
  // Only require a successful capture here, independent of blend quality.
  engine.globalParas().transparencyMethod.select(QStringLiteral("Blend Delayed"));
  ASSERT_TRUE(engine.takeFixedSizeScreenShot(directory.filePath(QStringLiteral("delayed-top.png")), 320, 240));
}

void runPpllTileWorkerSmoke(WorkerExecution execution)
{
  if (!vulkanSmokeEnabled()) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_VULKAN_SMOKE_TEST=1 with a Vulkan ICD to run the complete-engine worker smoke";
  }

  auto ownedApplication = makeSmokeTestApplicationIfNeeded();

  absl::FlagSaver flagSaver;
  absl::SetFlag(&FLAGS_atlas_default_render_backend, RenderBackend::Vulkan);

  ZDoc doc;
  ZSwc swc;
  swc.addLine({glm::dvec3(-30.0, -20.0, 0.0), glm::dvec3(0.0, 30.0, 0.0), glm::dvec3(30.0, -20.0, 0.0)}, 4.0);
  const size_t swcId = doc.swcDoc().addSwcFromMemory(std::move(swc), QStringLiteral("worker_parity.swc"));
  ZSwc translucentSwc;
  translucentSwc.addLine({glm::dvec3(-30.0, 15.0, -8.0), glm::dvec3(0.0, -25.0, -8.0), glm::dvec3(30.0, 15.0, -8.0)},
                         4.0);
  const size_t translucentSwcId =
    doc.swcDoc().addSwcFromMemory(std::move(translucentSwc), QStringLiteral("worker_parity_translucent.swc"));

  auto canonical = std::make_unique<Z3DRenderingEngine>(doc);
  canonical->init();
  canonical->globalParas().transparencyMethod.select(QStringLiteral("Per-Pixel Fragment List (PPLL Exact)"));

  std::array<ZVulkanDeviceSupport::DeviceSelection, 2u> distinctWorkerSelections;
  if (execution == WorkerExecution::DistinctDevicesBatch) {
    std::vector<ZVulkanDeviceSupport::DeviceSelection> distinctSelections;
    for (const auto& selection : canonical->compatibleVulkanTileWorkerSelections()) {
      const bool duplicateUuid =
        std::any_of(distinctSelections.begin(), distinctSelections.end(), [&](const auto& known) {
          return known.expectedDeviceUuid == selection.expectedDeviceUuid;
        });
      if (!duplicateUuid) {
        distinctSelections.push_back(selection);
      }
    }
    if (distinctSelections.size() < distinctWorkerSelections.size()) {
      GTEST_SKIP()
        << "The distinct-device worker smoke requires two devices in the canonical planning-compatible worker set";
    }
    std::copy_n(distinctSelections.begin(), distinctWorkerSelections.size(), distinctWorkerSelections.begin());
  }

  constexpr uint32_t kReferenceWidth = 65u;
  constexpr uint32_t kReferenceHeight = 63u;
  constexpr uint32_t kTileExtent = 32u;
  constexpr uint32_t kGuardPixels = 4u;
  const glm::uvec2 referenceExtent(kReferenceWidth, kReferenceHeight);
  canonical->setOutputSize(referenceExtent);
  const float untransformedXMaximum = canonical->globalParas().globalXCut.maximum();
  ZQtExecutor* const canonicalExecutor = &canonical->renderThreadExecutor();
  ASSERT_EQ(currentRenderThreadExecutorOrNull(), canonicalExecutor);

  json::object canonicalSwcState;
  canonical->write(swcId, canonicalSwcState);
  ASSERT_TRUE(canonicalSwcState.contains("ViewObjType"));
  ASSERT_TRUE(canonicalSwcState.contains("Coord Transform 3DTransform"));
  auto& transformState = canonicalSwcState.at("Coord Transform 3DTransform").as_object();
  transformState["Translation Vec3"] = json::value_from(glm::vec3(11.0f, -7.0f, 5.0f));
  canonical->read(swcId, canonicalSwcState);
  canonicalSwcState.clear();
  canonical->write(swcId, canonicalSwcState);

  constexpr double kTranslucentOpacity = 0.45;
  json::object canonicalTranslucentSwcState;
  canonical->write(translucentSwcId, canonicalTranslucentSwcState);
  ASSERT_TRUE(canonicalTranslucentSwcState.contains("ViewObjType"));
  ASSERT_TRUE(canonicalTranslucentSwcState.contains("Coord Transform 3DTransform"));
  ASSERT_TRUE(canonicalTranslucentSwcState.contains("Opacity Float"));
  auto& translucentTransformState = canonicalTranslucentSwcState.at("Coord Transform 3DTransform").as_object();
  translucentTransformState["Translation Vec3"] = json::value_from(glm::vec3(11.0f, -7.0f, 5.0f));
  canonicalTranslucentSwcState["Opacity Float"] = kTranslucentOpacity;
  canonical->read(translucentSwcId, canonicalTranslucentSwcState);
  canonicalTranslucentSwcState.clear();
  canonical->write(translucentSwcId, canonicalTranslucentSwcState);

  // Frame the transformed bounds so the transformed-only cut below remains visible.
  canonical->resetCamera();

  const float transformedXMaximum = canonical->globalParas().globalXCut.maximum();
  ASSERT_GT(transformedXMaximum, untransformedXMaximum);
  const float transformedOnlyCutLower = (untransformedXMaximum + transformedXMaximum) * 0.5f;
  canonical->globalParas().globalXCut.setMode(ZCutSpanParameter::Mode::Absolute);
  canonical->globalParas().globalXCut.setPins(false, false);
  canonical->globalParas().globalXCut.set(glm::vec2(transformedOnlyCutLower, transformedXMaximum));
  ASSERT_GT(canonical->globalParas().globalXCut.get().x, untransformedXMaximum)
    << "The regression cut must be outside an unsynchronized worker's provisional scene bounds";

  json::object canonicalGeneralState;
  canonical->write(canonicalGeneralState);

  QTemporaryDir outputDirectory;
  ASSERT_TRUE(outputDirectory.isValid());
  const QString canonicalOpaqueOnlyPath = outputDirectory.filePath(QStringLiteral("canonical_opaque_only.png"));
  const QString canonicalBeforePath = outputDirectory.filePath(QStringLiteral("canonical_before_worker.png"));
  const QString canonicalTiledPath = outputDirectory.filePath(QStringLiteral("canonical_tiled.png"));
  const QString workerTiledPath = outputDirectory.filePath(QStringLiteral("worker_tiled.png"));
  const QString canonicalAfterPath = outputDirectory.filePath(QStringLiteral("canonical_after_worker.png"));
  QSignalSpy canonicalRenderingErrors(canonical.get(), &Z3DRenderingEngine::renderingError);

  json::object opaqueOnlyTranslucentSwcState = canonicalTranslucentSwcState;
  opaqueOnlyTranslucentSwcState["Opacity Float"] = 0.0;
  canonical->read(translucentSwcId, opaqueOnlyTranslucentSwcState);
  canonical->takeFixedSizeScreenShot(canonicalOpaqueOnlyPath,
                                     kReferenceWidth,
                                     kReferenceHeight,
                                     Z3DScreenShotType::MonoView);
  ASSERT_TRUE(canonicalRenderingErrors.empty());

  canonical->read(translucentSwcId, canonicalTranslucentSwcState);
  canonical->takeFixedSizeScreenShot(canonicalBeforePath,
                                     kReferenceWidth,
                                     kReferenceHeight,
                                     Z3DScreenShotType::MonoView);
  ASSERT_TRUE(canonicalRenderingErrors.empty());

  const ZImg canonicalOpaqueOnlyPixels = ZImg::readImgPixelsOnly(canonicalOpaqueOnlyPath);
  const ZImg canonicalBeforePixels = ZImg::readImgPixelsOnly(canonicalBeforePath);
  ASSERT_FALSE(canonicalBeforePixels == canonicalOpaqueOnlyPixels)
    << "The PPLL smoke scene must contain a visible translucent contribution";

  const auto tiles = makeZ3DTileDescriptors(referenceExtent, glm::uvec2(kTileExtent), kGuardPixels);
  ASSERT_EQ(tiles.size(), 6u);
  canonical->takeFixedSizeScreenShot(canonicalTiledPath,
                                     kReferenceWidth,
                                     kReferenceHeight,
                                     Z3DScreenShotType::MonoView,
                                     static_cast<int>(kTileExtent),
                                     static_cast<int>(kGuardPixels));
  ASSERT_TRUE(canonicalRenderingErrors.empty());
  const ZImg canonicalTiledPixels = ZImg::readImgPixelsOnly(canonicalTiledPath);

  if (execution == WorkerExecution::DistinctDevicesBatch) {
    canonical->configureVulkanTileWorkers(distinctWorkerSelections);
  } else {
    const auto canonicalSelection = canonical->activeVulkanDeviceSelection();
    canonical->configureVulkanTileWorkers(std::span(&canonicalSelection, 1u));
  }
  canonical->takeFixedSizeScreenShot(workerTiledPath,
                                     kReferenceWidth,
                                     kReferenceHeight,
                                     Z3DScreenShotType::MonoView,
                                     static_cast<int>(kTileExtent),
                                     static_cast<int>(kGuardPixels));
  ASSERT_TRUE(canonicalRenderingErrors.empty());
  const ZImg assembled = ZImg::readImgPixelsOnly(workerTiledPath);
  EXPECT_FALSE(assembled == canonicalOpaqueOnlyPixels)
    << "The worker result must retain the scene's translucent contribution";
  if (execution == WorkerExecution::SameAdapterBatch) {
    EXPECT_TRUE(assembled == canonicalTiledPixels)
      << "assembled=" << assembled.info() << ", canonical_tiled=" << canonicalTiledPixels.info();
  } else {
    ASSERT_TRUE(assembled.isSameType(canonicalTiledPixels));
    ASSERT_TRUE(assembled.isSameSize(canonicalTiledPixels));
    size_t mismatchedBytes = 0u;
    int maximumByteDifference = 0;
    for (size_t byteIndex = 0u; byteIndex < assembled.timeByteNumber(); ++byteIndex) {
      const int difference = std::abs(static_cast<int>(assembled.timeData(0u)[byteIndex]) -
                                      static_cast<int>(canonicalTiledPixels.timeData(0u)[byteIndex]));
      mismatchedBytes += difference != 0 ? 1u : 0u;
      maximumByteDifference = std::max(maximumByteDifference, difference);
    }
    testing::Test::RecordProperty("cross_device_mismatched_bytes", mismatchedBytes);
    testing::Test::RecordProperty("cross_device_maximum_byte_difference", maximumByteDifference);
  }
  EXPECT_EQ(currentRenderThreadExecutorOrNull(), canonicalExecutor);

  canonical->takeFixedSizeScreenShot(canonicalAfterPath,
                                     kReferenceWidth,
                                     kReferenceHeight,
                                     Z3DScreenShotType::MonoView);
  EXPECT_TRUE(canonicalRenderingErrors.empty());

  const ZImg canonicalAfterPixels = ZImg::readImgPixelsOnly(canonicalAfterPath);
  EXPECT_TRUE(canonicalAfterPixels == canonicalBeforePixels)
    << "canonical_after=" << canonicalAfterPixels.info() << ", canonical_before=" << canonicalBeforePixels.info();

  json::object canonicalGeneralStateAfter;
  canonical->write(canonicalGeneralStateAfter);
  EXPECT_EQ(canonicalGeneralStateAfter, canonicalGeneralState);
  json::object canonicalSwcStateAfter;
  canonical->write(swcId, canonicalSwcStateAfter);
  EXPECT_EQ(canonicalSwcStateAfter, canonicalSwcState);
  json::object canonicalTranslucentSwcStateAfter;
  canonical->write(translucentSwcId, canonicalTranslucentSwcStateAfter);
  EXPECT_EQ(canonicalTranslucentSwcStateAfter, canonicalTranslucentSwcState);

  canonical.reset();
  EXPECT_EQ(currentRenderThreadExecutorOrNull(), nullptr);
}

TEST(ZVulkanTileWorkerPoolTest, CanonicalAdapterPpllBatchPreservesParityAndCanonicalEngine)
{
  runPpllTileWorkerSmoke(WorkerExecution::SameAdapterBatch);
}

TEST(ZVulkanTileWorkerPoolTest, DistinctPhysicalDevicesCompleteBatchAndPreserveCanonicalEngine)
{
  runPpllTileWorkerSmoke(WorkerExecution::DistinctDevicesBatch);
}

} // namespace
} // namespace nim
