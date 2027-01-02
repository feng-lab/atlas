#include "z3danimation.h"
#include "z3dcanvas.h"
#include "z3dcanvaseventlistener.h"
#include "z3dcompositor.h"
#include "z3dgpuinfo.h"
#include "z3dimg.h"
#include "z3dimgfilter.h"
#include "z3dlinerenderer.h"
#include "z3dmainwindow.h"
#include "z3dmeshrenderer.h"
#include "z3dperfcollector.h"
#include "z3dregionannotationview.h"
#include "z3drendererbackend.h"
#include "z3drendererbase.h"
#include "z3drenderervulkanbackend.h"
#include "z3drenderglobalstate.h"
#include "z3drenderingengine.h"
#include "z3drendertarget.h"
#include "z3dscratchresourcepool.h"
#include "z3dswcview.h"
#include "z3dtexture.h"
#include "z3dtexturecopyrenderer.h"
#include "z3dvertexbufferobject.h"
#include "z3dtiledescriptor.h"
#include "z3dtransferfunction.h"
#include "z3dtransformparameter.h"
#include "z3dvolumerefinement.h"
#include "zbenchtimer.h"
#include "zcancellation.h"
#include "zcolormap.h"
#include "zcommandlineflags.h"
#include "zdoc.h"
#include "zexception.h"
#include "zimgdoc.h"
#include "zimgpack.h"
#include "zimgreadstats.h"
#include "zjson.h"
#include "zlog.h"
#include "zmainwindow.h"
#include "zmeshdoc.h"
#include "zregionannotationdoc.h"
#include "zneuroglancerexternalsource.h"
#include "zneuroglancerremotecontext.h"
#include "zparameter.h"
#include "zrenderthreadexecutor_tls.h"
#include "zscenejsonio.h"
#include "zswc.h"
#include "zpunctadoc.h"
#include "zswcdoc.h"
#include "zswcpack.h"
#include "ztracesettings.h"
#include "zseedtrace.h"
#include "zbackgroundtaskmanager.h"
#include "zview.h"
#include "zvulkanppllstorage.h"
#include "zvulkanbindlessdescriptorset.h"
#include "zvulkanblockidplan.h"
#include "zvulkanbuffer.h"
#include "zvulkancontext.h"
#include "zvulkandescriptorpool.h"
#include "zvulkandescriptorset.h"
#include "zvulkandevice.h"
#include "zvulkanframeexecutor.h"
#include "zvulkanlinearscript.h"
#include "zvulkanmeshstreamcoordinator.h"
#include "zvulkanpackedvolumeupdater.h"
#include "zvulkanpagedimageblockuploader.h"
#include "zvulkanpipelinecontext_raii.h"
#include "zvulkanproxyvertexinput.h"
#include "zvulkanquadgroup.h"
#include "zvulkanrenderconversions.h"
#include "zvulkanresidencymanager.h"
#include "zvulkanshader.h"
#include "zvulkanstreamcachecoordinator.h"
#include "zvulkantexture.h"

#include <absl/flags/flag.h>
#include <folly/ScopeGuard.h>
#include <gtest/gtest.h>

#include <QApplication>
#include <QMessageBox>
#include <QDoubleSpinBox>
#include <QContextMenuEvent>
#include <QDialog>
#include <QEvent>
#include <QGraphicsPixmapItem>
#include <QImage>
#include <QKeyEvent>
#include <QMenu>
#include <QMouseEvent>
#include <QOffscreenSurface>
#include <QPainter>
#include <QResizeEvent>
#include <QSemaphore>
#include <QSignalSpy>
#include <QSpinBox>
#include <QSurfaceFormat>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>
#include <QTimer>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <future>
#include <limits>
#include <map>
#include <set>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

ABSL_DECLARE_FLAG(nim::RenderBackend, atlas_default_render_backend);
ABSL_DECLARE_FLAG(bool, atlas_volume_rendering_linear_dvr_opacity);
ABSL_DECLARE_FLAG(bool, atlas_vk_copy_yflip_in_shader);
ABSL_DECLARE_FLAG(int32_t, atlas_ddp_max_passes);
ABSL_DECLARE_FLAG(int32_t, atlas_vk_ddp_cpu_chunk_passes);
ABSL_DECLARE_FLAG(bool, atlas_vk_ddp_indirect_count);
ABSL_DECLARE_FLAG(uint64_t, atlas_mesh_preferred_triangle_budget_per_segment);

namespace nim {
namespace {

bool vulkanSmokeEnabled()
{
  const char* enabled = std::getenv("ATLAS_ENABLE_VULKAN_SMOKE_TEST");
  return enabled != nullptr && std::string_view(enabled) == "1";
}

std::unique_ptr<QApplication> makeSmokeTestApplicationIfNeeded(RenderBackend backend = RenderBackend::Vulkan)
{
  if (QApplication::instance() != nullptr) {
    return {};
  }

  if (backend == RenderBackend::OpenGL) {
    QCoreApplication::setAttribute(Qt::AA_UseDesktopOpenGL);
#if defined(__APPLE__) && defined(ATLAS_USE_CORE_PROFILE)
    // Match the application's core context before creating the first offscreen surface.
    QSurfaceFormat format;
    format.setVersion(3, 3);
    format.setProfile(QSurfaceFormat::CoreProfile);
    QSurfaceFormat::setDefaultFormat(format);
#endif
  }

  static char arg0[] = "zvulkantileworkerpooltest";
  // Qt removes its platform arguments. Recreate the list for each new application.
  static int argc;
  static std::array<char*, 4> argv;
  argc = 1;
  argv = {arg0, nullptr};
#if defined(__linux__)
  // Let OpenGL use the system's GL-capable Qt platform plugin.
  if (backend == RenderBackend::Vulkan) {
    static char arg1[] = "-platform";
    static char arg2[] = "offscreen";
    argc = 3;
    argv = {arg0, arg1, arg2, nullptr};
  }
#endif
  return std::make_unique<QApplication>(argc, argv.data());
}

class ScopedLogCapture final : public absl::LogSink
{
public:
  explicit ScopedLogCapture(std::string_view message, absl::LogSeverity minimumSeverity = absl::LogSeverity::kWarning)
    : m_message(message)
    , m_minimumSeverity(minimumSeverity)
  {
    addLogSink(this);
  }

  ~ScopedLogCapture() override
  {
    removeLogSink(this);
  }

  void Send(const absl::LogEntry& entry) override
  {
    if (entry.log_severity() >= m_minimumSeverity && entry.text_message().find(m_message) != std::string_view::npos) {
      m_count.fetch_add(1u, std::memory_order_relaxed);
    }
  }

  [[nodiscard]] size_t count() const
  {
    return m_count.load(std::memory_order_relaxed);
  }

private:
  const std::string m_message;
  const absl::LogSeverity m_minimumSeverity;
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

TEST(Z3DRenderingEngineTest, VulkanAndOpenGLCanSwitchRepeatedly)
{
  if (!vulkanSmokeEnabled() || qEnvironmentVariable("ATLAS_ENABLE_OPENGL_SMOKE_TEST") != QStringLiteral("1")) {
    GTEST_SKIP() << "Enable both GPU smoke tests to switch between Vulkan and OpenGL";
  }
  auto app = makeSmokeTestApplicationIfNeeded(RenderBackend::OpenGL);
  absl::FlagSaver flags;
  absl::SetFlag(&FLAGS_atlas_default_render_backend, RenderBackend::Vulkan);
  ZDoc doc;
  Z3DRenderingEngine engine(doc);
  engine.init();
  QTemporaryDir directory;
  ASSERT_TRUE(directory.isValid());
  QSignalSpy errors(&engine, &Z3DRenderingEngine::renderingError);
  auto& parameters = engine.globalParas();
  for (int round = 0; round < 2; ++round) {
    for (const auto backend : {RenderBackend::OpenGL, RenderBackend::Vulkan}) {
      // Leave a frame ready as if the canvas notification were still queued.
      engine.setOutputSize({128u, 96u});
      engine.compositor().setReadbackCompletionPolicy(ReadbackCompletionPolicy::WaitForCompletion);
      engine.renderFast();
      ASSERT_TRUE(engine.hasNewRenderingFlag());
      const auto name = enumToQString(backend);
      parameters.renderBackend.select(name);
      ASSERT_EQ(engine.compositor().rendererBase().activeBackend(), backend);
      EXPECT_FALSE(engine.hasNewRenderingFlag());
      EXPECT_EQ(Z3DGpuInfo::instance().capsBackend(), backend);
      const auto path = directory.filePath(QStringLiteral("%1-%2.png").arg(name).arg(round));
      ASSERT_TRUE(engine.takeFixedSizeScreenShot(path, 128, 96));
      EXPECT_EQ(QImage(path).size(), QSize(128, 96));
      EXPECT_TRUE(errors.isEmpty());
    }
  }
}

TEST(Z3DRenderingEngineTest, OpenGLRecoversUnavailableVulkanUnlessExportRequiresIt)
{
  if (qEnvironmentVariable("ATLAS_ENABLE_OPENGL_SMOKE_TEST") != QStringLiteral("1")) {
    GTEST_SKIP() << "Requires the OpenGL smoke tests";
  }
  auto app = makeSmokeTestApplicationIfNeeded(RenderBackend::OpenGL);
  absl::FlagSaver flags;
  absl::SetFlag(&FLAGS_atlas_default_render_backend, RenderBackend::Vulkan);
  QTemporaryDir directory;
  ASSERT_TRUE(directory.isValid());
  // Current and older Vulkan loaders use different driver override variables.
  const auto drivers = qgetenv("VK_DRIVER_FILES");
  const auto icds = qgetenv("VK_ICD_FILENAMES");
  auto restoreDrivers = folly::makeGuard([&]() {
    drivers.isNull() ? qunsetenv("VK_DRIVER_FILES") : qputenv("VK_DRIVER_FILES", drivers);
    icds.isNull() ? qunsetenv("VK_ICD_FILENAMES") : qputenv("VK_ICD_FILENAMES", icds);
  });
  const auto missing = directory.filePath("missing.json").toUtf8();
  ASSERT_TRUE(qputenv("VK_DRIVER_FILES", missing));
  ASSERT_TRUE(qputenv("VK_ICD_FILENAMES", missing));

  ZDoc doc;
  {
    Z3DRenderingEngine engine(doc);
    QSignalSpy errors(&engine, &Z3DRenderingEngine::renderingError);
    QSignalSpy warnings(&engine, &Z3DRenderingEngine::renderingWarning);
    engine.init();
    if (engine.compositor().rendererBase().activeBackend() == RenderBackend::Vulkan) {
      GTEST_SKIP() << "The Vulkan loader ignored the driver override";
    }
    ASSERT_EQ(engine.compositor().rendererBase().activeBackend(), RenderBackend::OpenGL);
    EXPECT_EQ(warnings.count(), 1);
    EXPECT_TRUE(engine.takeFixedSizeScreenShot(directory.filePath("fallback.png"), 128, 96));
    EXPECT_TRUE(errors.isEmpty());
  }
  Z3DRenderingEngine engine(doc);
  EXPECT_THROW(engine.init(Z3DRenderingEngine::BackendFallback::Forbid), ZException);
}

TEST(Z3DRenderingEngineTest, VulkanSurvivesUnavailableOpenGL)
{
  if (!vulkanSmokeEnabled()) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_VULKAN_SMOKE_TEST=1 to test backend initialization failure";
  }
  auto app = makeSmokeTestApplicationIfNeeded();
  QOffscreenSurface surface;
  surface.create();
  try {
    Z3DContext probe(surface);
    if (probe.makeCurrent()) {
      GTEST_SKIP() << "Requires a Qt platform without OpenGL context support";
    }
  }
  catch (const ZException&) {
    // Context creation itself can fail on a headless Qt platform.
  }

  absl::FlagSaver flags;
  ZDoc doc;
  absl::SetFlag(&FLAGS_atlas_default_render_backend, RenderBackend::OpenGL);
  {
    Z3DRenderingEngine engine(doc);
    EXPECT_THROW(engine.init(), ZException);
  }
  {
    Z3DCanvas canvas(QString(), 128, 128);
    canvas.setDoc(&doc);
    Z3DRenderingEngine engine(doc);
    QSignalSpy failed(&engine, &Z3DRenderingEngine::canvasInitializationFailed);
    QSignalSpy ready(&engine, &Z3DRenderingEngine::initialized);
    const auto size = canvas.physicalSize();
    engine.initAndAttachToCanvas(&canvas, size.x, size.y, 128, 128, canvas.devicePixelRatio());
    ASSERT_EQ(failed.count(), 1);
    EXPECT_FALSE(failed.front().front().toString().isEmpty());
    EXPECT_EQ(ready.count(), 0);
  }

  absl::SetFlag(&FLAGS_atlas_default_render_backend, RenderBackend::Vulkan);
  Z3DRenderingEngine engine(doc);
  engine.init();
  auto& parameters = engine.globalParas();
  const auto ppll = QStringLiteral("Per-Pixel Fragment List (PPLL Exact)");
  parameters.transparencyMethod.select(ppll);
  QTemporaryDir directory;
  ASSERT_TRUE(directory.isValid());
  const auto before = directory.filePath(QStringLiteral("before.png"));
  const auto after = directory.filePath(QStringLiteral("after.png"));
  ASSERT_TRUE(engine.takeFixedSizeScreenShot(before, 128, 96));

  QSignalSpy errors(&engine, &Z3DRenderingEngine::renderingError);
  parameters.renderBackend.select(enumToQString(RenderBackend::OpenGL));
  ASSERT_EQ(errors.size(), 1);
  EXPECT_EQ(parameters.renderBackend.get(), enumToQString(RenderBackend::Vulkan));
  EXPECT_EQ(parameters.transparencyMethod.get(), ppll);
  EXPECT_EQ(engine.compositor().rendererBase().activeBackend(), RenderBackend::Vulkan);
  EXPECT_EQ(Z3DGpuInfo::instance().capsBackend(), RenderBackend::Vulkan);
  ASSERT_TRUE(engine.takeFixedSizeScreenShot(after, 128, 96));
  EXPECT_FALSE(QImage(before).isNull());
  EXPECT_EQ(QImage(before), QImage(after));
  EXPECT_EQ(errors.size(), 1);
}

TEST(Z3DRenderingEngineTest, VulkanClosingStartingViewEndsWaitAndIgnoresQueuedReady)
{
  if (!vulkanSmokeEnabled()) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_VULKAN_SMOKE_TEST=1 to test 3D window startup";
  }
  auto app = makeSmokeTestApplicationIfNeeded();
  absl::FlagSaver flags;
  absl::SetFlag(&FLAGS_atlas_default_render_backend, RenderBackend::Vulkan);
  ZMainWindow owner(QStringLiteral("test"));
  QSignalSpy ready(&owner, &ZMainWindow::window3DReady);
  // Queue the close before the rendering thread can post its initialized notification.
  QTimer::singleShot(0, &owner, [&owner]() {
    if (auto* window = owner.get3DWindow()) {
      window->close();
    }
  });
  owner.ensure3DWindow();
  std::unique_ptr<Z3DMainWindow> window(owner.get3DWindow());
  ASSERT_NE(window, nullptr);
  window->setAttribute(Qt::WA_DeleteOnClose, false);
  EXPECT_FALSE(window->waitUntilReady());
  QCoreApplication::sendPostedEvents(window.get(), QEvent::MetaCall);
  EXPECT_TRUE(ready.isEmpty());
  EXPECT_EQ(owner.get3DWindow(), nullptr);
  EXPECT_EQ(window->engine(), nullptr);
}

TEST(Z3DRenderingEngineTest, VulkanSceneWith2DOnlyObjectsKeepsThe3DWindowAndAppliesGlobalSettings)
{
  if (!vulkanSmokeEnabled()) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_VULKAN_SMOKE_TEST=1 to test scene restoration";
  }
  auto app = makeSmokeTestApplicationIfNeeded();
  absl::FlagSaver flags;
  absl::SetFlag(&FLAGS_atlas_default_render_backend, RenderBackend::Vulkan);
  ZDoc doc;
  ZView view(doc);
  QString error;
  json::object scene = json::parse(R"({"100":{"View3D":{}},"101":{"View3D":{}}})").as_object();
  const std::map<size_t, size_t> idMap{
    {100, 200}
  };
  auto views = ZSceneJsonIO::readViews(scene, idMap, view, error);
  ASSERT_EQ(views.size(), 1u);
  EXPECT_EQ(views.front().objectId, 200u);
  EXPECT_TRUE(views.front().settings.empty());

  Z3DRenderingEngine engine(doc);
  engine.init();
  QSignalSpy errors(&engine, &Z3DRenderingEngine::renderingError);
  EXPECT_TRUE(engine.applyScene3D(std::move(views)));
  json::object general;
  engine.write(general);
  auto& axis = general.at("Compositor").as_object().at("Show Axis Bool").as_bool();
  axis = !axis;
  scene.at("100").as_object().at("View3D") = {
    {"Visible Bool", true}
  };
  scene["View3DGeneral"] = general;
  EXPECT_TRUE(engine.applyScene3D(ZSceneJsonIO::readViews(scene, idMap, view, error)));
  json::object saved;
  engine.write(saved);
  EXPECT_EQ(saved.at("Compositor").as_object().at("Show Axis Bool").as_bool(), axis);
  EXPECT_TRUE(error.isEmpty());
  EXPECT_TRUE(errors.isEmpty());
}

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
  ScopedLogCapture warningCapture("ZVulkanLinearScript dropping unflushed nodes during exception unwinding");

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

TEST(ZVulkanQuadGroupTest, SegmentLimitIncludesPaddingAndTailKeepsLogicalCount)
{
  // Eleven records fit, but nine logical primitives would fetch twelve records.
  EXPECT_EQ(vulkan::quadSegmentCapacity(11 * sizeof(glm::vec4), false), 8u);
  EXPECT_EQ(vulkan::quadSegmentCapacity(19 * sizeof(glm::vec4), true), 16u);

  glm::ivec4 clip(1, 3, 0, 0);
  for (uint32_t count = 5; count <= 8; ++count) {
    EXPECT_EQ(vulkan::quadGroupCount(count), 2u);
    vulkan::setQuadGroupTail(clip, count);
    EXPECT_EQ(clip, glm::ivec4(1, 3, 1, count - 4));
  }
  // Rounding up the maximum logical segment count must not wrap to zero.
  constexpr auto largest = std::numeric_limits<uint32_t>::max();
  EXPECT_EQ(vulkan::quadGroupCount(largest), largest / 4 + 1);
}

TEST(ZVulkanQuadGroupTest, GroupedColumnsAdvanceOnlyForInstanceRecords)
{
  using Rate = vk::VertexInputRate;
  const ZVulkanProxyVertexInput<4> input(true, {Rate::eInstance, Rate::eInstance, Rate::eVertex, Rate::eVertex});
  const auto state = input.state();
  ASSERT_EQ(state.vertexBindingDescriptionCount, 4u);
  ASSERT_EQ(state.vertexAttributeDescriptionCount, 16u);
  for (uint32_t i = 0; i < state.vertexAttributeDescriptionCount; ++i) {
    SCOPED_TRACE(i);
    const auto& attr = state.pVertexAttributeDescriptions[i];
    EXPECT_EQ(attr.location, i);
    ASSERT_EQ(attr.binding, i / 4);
    const bool constant = attr.binding >= 2;
    const auto& binding = state.pVertexBindingDescriptions[attr.binding];
    EXPECT_EQ(binding.inputRate, constant ? Rate::eVertex : Rate::eInstance);
    EXPECT_EQ(binding.stride, (constant ? 1u : 4u) * sizeof(glm::vec4));
    EXPECT_EQ(attr.offset, (constant ? 0u : i % 4) * sizeof(glm::vec4));
  }
}

TEST(ZVulkanStaticStreamTest, ReclaimSkipsTheStreamBeingUpdatedWithoutChangingItsAge)
{
  using Backend = Z3DRendererVulkanBackend;
  using Domain = Backend::StaticPressureDomain;
  ZVulkanStaticStreamUsageTracker tracker(Backend::StaticCacheOwner::Mesh);
  tracker.touch(1, 2);
  tracker.touch(2, 3);
  const auto victim = [&](Domain domain) {
    const auto candidate = tracker.oldestEvictableStaticStream(domain, 4, [](uint64_t, Domain) {
      return 64u;
    });
    return candidate ? candidate->streamKey : 0u;
  };
  EXPECT_EQ(victim(Domain::Index), 1u);
  {
    // Index allocation can request eviction after the vertex slices for
    // this same replacement have already been allocated.
    const auto guard = tracker.protectDuringUpdate(1);
    EXPECT_EQ(victim(Domain::Index), 2u);
    tracker.eraseStream(2);
    EXPECT_EQ(victim(Domain::Vertex), 0u);
    EXPECT_EQ(victim(Domain::Index), 0u);
  }
  tracker.touch(2, 3);
  EXPECT_EQ(victim(Domain::Vertex), 1u);
  {
    const auto guard = tracker.protectDuringUpdate(1);
    tracker.touch(1, 4);
  }
  EXPECT_EQ(victim(Domain::Vertex), 2u);
}

TEST(ZVulkanStaticStreamTest, StreamLookupIncludesAllSegmentsAndMaterials)
{
  // Like a sphere appearance key, the default material sorts after false.
  struct Key
  {
    uint64_t streamKey;
    uint32_t segment;
    bool dynamicMaterial = true;
    auto operator<=>(const Key&) const = default;
  };
  using Domain = Z3DRendererVulkanBackend::StaticPressureDomain;
  ZVulkanStreamCacheCoordinator<Key, size_t, size_t> cache;
  constexpr auto last = std::numeric_limits<uint64_t>::max();
  constexpr auto target = last - 1;
  const std::array keys{
    Key{1, 0},
    Key{target, 0, false},
    Key{target, 0},
    Key{target, 2},
    Key{last, 1}
  };
  for (size_t i = 0; i < keys.size(); ++i) {
    cache.ensureEntry(keys[i]) = i + 1;
    cache.markPendingCopy(keys[i]);
    cache.rememberPendingUploadBinding(keys[i], i + 1);
  }
  auto bytes = [&](uint64_t stream) {
    return cache.staticBytesForStream(stream, Domain::Vertex, [](size_t size, Domain) {
      return size;
    });
  };
  EXPECT_EQ(bytes(target - 1), 0u);
  EXPECT_EQ(bytes(target), 9u);
  std::vector<size_t> released;
  auto release = [&](size_t size) {
    released.push_back(size);
  };
  cache.evictStream(target, release);
  cache.evictStream(target, release);
  EXPECT_EQ(released, (std::vector<size_t>{2, 3, 4}));
  for (const auto& key : keys) {
    const bool retained = key.streamKey != target;
    EXPECT_EQ(cache.findEntry(key) != nullptr, retained);
    EXPECT_EQ(cache.findPendingUpload(key) != nullptr, retained);
    EXPECT_EQ(cache.hasPendingCopy(key), retained);
  }
  cache.evictStream(last, release);
  EXPECT_EQ(bytes(last), 0u);
  EXPECT_EQ(bytes(1), 1u);
  EXPECT_EQ(released, (std::vector<size_t>{2, 3, 4, 5}));
}

TEST(ZVulkanScratchTest, DeferredTargetChecksBudgetOnlyWhenBackingIsNeeded)
{
  if (!vulkanSmokeEnabled()) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_VULKAN_SMOKE_TEST=1 to run the scratch allocation smoke";
  }
  auto ownedApplication = makeSmokeTestApplicationIfNeeded();
  absl::FlagSaver flags;
  absl::SetFlag(&FLAGS_atlas_default_render_backend, RenderBackend::Vulkan);
  ASSERT_TRUE(setCommandLineOption("atlas_vk_residency_budget_bytes", std::to_string(256u * 1024 * 1024)));
  ZDoc doc;
  Z3DRenderingEngine engine(doc);
  engine.init();
  auto* backend = dynamic_cast<Z3DRendererVulkanBackend*>(engine.compositor().rendererBase().backend());
  ASSERT_NE(backend, nullptr);
  auto& pool = backend->scratchPool();
  const auto& residency = backend->device().residencyManager();
  ASSERT_TRUE(residency.strictBudgetActive());
  const auto initial = residency.allocationPressureFor(0).usageBytes;
  // Even the color attachment alone exceeds the budget. Describing it
  // should neither reclaim other resources nor allocate the backing.
  auto lease = pool.acquireTempRenderTarget2D(glm::uvec2(6144u),
                                              ScratchFormat::RGBA16,
                                              ScratchFormat::Depth32F,
                                              RenderBackend::Vulkan);
  ASSERT_TRUE(lease);
  auto* color = lease.colorAttachment(0);
  ASSERT_NE(color, nullptr);
  EXPECT_FALSE(color->resident());
  EXPECT_EQ(residency.allocationPressureFor(0).usageBytes, initial);
  const std::array uses{
    Z3DScratchResourcePool::VulkanScratchTextureUse{color, false}
  };
  EXPECT_THROW((void)pool.prepareVulkanScratchTexturesForPass(uses, "oversized"), ZException);
  EXPECT_FALSE(color->resident());
  EXPECT_EQ(residency.allocationPressureFor(0).usageBytes, initial);
}

TEST(ZVulkanScratchTest, FinalColorReadbackDoesNotAllocateDepth)
{
  if (!vulkanSmokeEnabled()) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_VULKAN_SMOKE_TEST=1 to test final readback scratch storage";
  }
  auto ownedApplication = makeSmokeTestApplicationIfNeeded();
  ZVulkanContext context;
  auto device = context.createDevice();
  ASSERT_NE(device, nullptr);
  Z3DScratchResourcePool pool(RenderBackend::Vulkan);
  pool.setVulkanDevice(device.get());
  const glm::uvec2 size{53u, 37u};
  const uint64_t colorBytes = size.x * size.y * 4u;
  {
    auto target = pool.acquireVulkanColorReadbackTarget(size);
    ASSERT_NE(target.colorAttachment(0), nullptr);
    EXPECT_EQ(target.colorAttachment(0)->format(), vk::Format::eR8G8B8A8Unorm);
    EXPECT_EQ(target.depthAttachmentTexture(), nullptr);
    EXPECT_EQ(target.estimatedBytes(), colorBytes);
    const std::array writes{
      Z3DScratchResourcePool::VulkanScratchTextureUse{target.colorAttachment(0), false}
    };
    auto guard = pool.prepareVulkanScratchTexturesForPass(writes, "final color readback");
    EXPECT_EQ(pool.vulkanScratchBackingReport().residentBytes, colorBytes);
  }
  // An ordinary RGBA8 target of the same size still needs depth for picking.
  auto picking = pool.acquireTempRenderTarget2D(size, ScratchFormat::RGBA8, ScratchFormat::Depth32F);
  EXPECT_NE(picking.depthAttachmentTexture(), nullptr);
  EXPECT_EQ(picking.estimatedBytes(), 2u * colorBytes);
}

TEST(ZVulkanScratchTest, PeelingRetainsFinalInputsUntilTheNextInitialization)
{
  if (!vulkanSmokeEnabled()) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_VULKAN_SMOKE_TEST=1 to run the peel lifetime smoke";
  }
  auto ownedApplication = makeSmokeTestApplicationIfNeeded();
  ZVulkanContext context;
  auto device = context.createDevice();
  ASSERT_NE(device, nullptr);
  Z3DScratchResourcePool pool(RenderBackend::Vulkan);
  pool.setVulkanDevice(device.get());
  const glm::uvec2 size{53u, 37u};
  auto lease = pool.acquireDualDepthPeelRenderTarget(size, RenderBackend::Vulkan);
  using Use = Z3DScratchResourcePool::VulkanScratchTextureUse;
  const std::array init{
    Use{lease.colorAttachment(0), false}
  };
  const auto full = lease.estimatedBytes();
  const uint64_t finalBytes = size.x * size.y * (8u + 8u + 4u);
  for (auto front : {1u, 4u}) {
    {
      auto guard = pool.prepareVulkanScratchTexturesForPass(init, "peel initialization");
      EXPECT_EQ(pool.vulkanScratchBackingReport().residentBytes, full);
    }
    const std::array keep{lease.colorAttachment(front), lease.colorAttachment(5), lease.colorAttachment(6)};
    lease.discardVulkanBacking(keep);
    const std::array inputs{Use{keep[0]}, Use{keep[1]}, Use{keep[2]}};
    const auto final = pool.estimateVulkanScratchTexturesForPass(inputs);
    EXPECT_EQ(final.hotTotalBytes, finalBytes);
    EXPECT_EQ(final.missingBytes, 0u);
    auto guard = pool.prepareVulkanScratchTexturesForPass(inputs, "peel final");
    EXPECT_EQ(pool.vulkanScratchBackingReport().residentBytes, finalBytes);
    EXPECT_EQ(pool.vulkanScratchBackingReport().protectedSlots, 1u);
    EXPECT_FALSE(lease.colorAttachment(0)->resident());
    for (auto* input : keep) {
      EXPECT_TRUE(input->resident());
    }
    const auto next = pool.estimateVulkanScratchTexturesForPass(init);
    EXPECT_EQ(next.hotTotalBytes, full);
    EXPECT_EQ(next.missingBytes, full - finalBytes);
  }
}

TEST(ZVulkanStaticStreamTest, StrictBudgetAllocatesOnlyTheRequestedArena)
{
  if (!vulkanSmokeEnabled()) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_VULKAN_SMOKE_TEST=1 to run the static arena smoke";
  }
  auto ownedApplication = makeSmokeTestApplicationIfNeeded();
  absl::FlagSaver flags;
  absl::SetFlag(&FLAGS_atlas_default_render_backend, RenderBackend::Vulkan);
  ASSERT_TRUE(setCommandLineOption("atlas_vk_residency_budget_bytes", std::to_string(256u * 1024 * 1024)));
  ZDoc doc;
  Z3DRenderingEngine engine(doc);
  engine.init();
  auto* backend = dynamic_cast<Z3DRendererVulkanBackend*>(engine.compositor().rendererBase().backend());
  ASSERT_NE(backend, nullptr);
  auto& residency = backend->device().residencyManager();
  ASSERT_TRUE(residency.strictBudgetActive());
  const auto segmentCount = [&] {
    size_t count = 0;
    for (const auto& report : residency.memoryReports()) {
      if (report.resourceClass == ZVulkanResidencyManager::ResourceClass::StaticGeometry) {
        count += report.residentObjects;
      }
    }
    return count;
  };

  // A tiny vertex request still needs a complete segment. Leave enough room
  // for the smaller index segment only, without sacrificing scratch targets.
  ASSERT_EQ(segmentCount(), 0u);
  constexpr uint64_t mib = 1024u * 1024u;
  const auto initial = residency.allocationPressureFor(0).usageBytes;
  ASSERT_TRUE(setCommandLineOption("atlas_vk_residency_budget_bytes", std::to_string(initial + 16 * mib)));
  EXPECT_FALSE(backend->allocateStaticVB(3 * sizeof(glm::vec3)));
  EXPECT_EQ(segmentCount(), 0u);
  auto indices = backend->allocateStaticIB(3 * sizeof(uint32_t));
  ASSERT_TRUE(indices);
  EXPECT_EQ(segmentCount(), 1u);

  ASSERT_TRUE(setCommandLineOption("atlas_vk_residency_budget_bytes", std::to_string(initial + 256 * mib)));
  auto vertices = backend->allocateStaticVB(3 * sizeof(glm::vec3));
  ASSERT_TRUE(vertices);
  EXPECT_EQ(segmentCount(), 2u);

  // Both existing segments have spare space. Suballocation needs no additional
  // physical memory even when the budget has no headroom for new buffers.
  const auto used = residency.allocationPressureFor(0).usageBytes;
  ASSERT_TRUE(setCommandLineOption("atlas_vk_residency_budget_bytes", std::to_string(used)));
  ASSERT_TRUE(residency.allocationPressureFor(1).needsReclaim());
  auto moreVertices = backend->allocateStaticVB(3 * sizeof(glm::vec3));
  auto moreIndices = backend->allocateStaticIB(3 * sizeof(uint32_t));
  EXPECT_TRUE(moreVertices);
  EXPECT_TRUE(moreIndices);
  EXPECT_EQ(residency.allocationPressureFor(0).usageBytes, used);
  EXPECT_EQ(segmentCount(), 2u);
  backend->releaseStaticSlice(moreIndices);
  backend->releaseStaticSlice(moreVertices);
  backend->releaseStaticSlice(indices);
  backend->releaseStaticSlice(vertices);
}

TEST(ZVulkanLinearScriptTest, StrictUploadsPackLaterGroupsTogether)
{
  if (!vulkanSmokeEnabled()) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_VULKAN_SMOKE_TEST=1 to run the upload packing smoke";
  }
  auto ownedApplication = makeSmokeTestApplicationIfNeeded();
  absl::FlagSaver flags;
  absl::SetFlag(&FLAGS_atlas_default_render_backend, RenderBackend::Vulkan);
  ASSERT_TRUE(setCommandLineOption("atlas_vk_residency_budget_bytes", std::to_string(256u * 1024 * 1024)));
  ZDoc doc;
  Z3DRenderingEngine engine(doc);
  engine.init();
  auto& renderer = engine.compositor().rendererBase();
  auto* backend = dynamic_cast<Z3DRendererVulkanBackend*>(renderer.backend());
  ASSERT_NE(backend, nullptr);
  Z3DRenderGlobalState::instance().beginNewRenderFrameToken(false);
  ZVulkanLinearScript script(renderer, *backend, "upload_packing");
  script.commands("upload", {}, [](Z3DRendererVulkanBackend& active) {
    active.requireCompletionSafePointWaitForActiveSubmission();
    // Each group leaves too little space in the initial page for a second one.
    constexpr size_t bytes = 768u * 1024;
    std::array<Z3DRendererVulkanBackend::UploadSlice, 16> slices{};
    size_t pages = 0;
    for (size_t i = 0; i < slices.size(); ++i) {
      auto& slice = slices[i];
      slice = active.suballocateUpload(bytes, 16);
      ASSERT_NE(slice.mapped, nullptr);
      if (i == 0 || slice.buffer != slices[i - 1].buffer) {
        ++pages;
      } else {
        EXPECT_GE(slice.offset, slices[i - 1].offset + bytes);
      }
      static_cast<uint8_t*>(slice.mapped)[0] = static_cast<uint8_t>(i);
    }
    EXPECT_GT(pages, 1u);
    EXPECT_LT(pages, slices.size());
    for (size_t i = 0; i < slices.size(); ++i) {
      EXPECT_EQ(static_cast<uint8_t*>(slices[i].mapped)[0], i);
    }
  });
}

TEST(ZVulkanLinearScriptTest, ReadbackBackingFollowsConcurrentConsumers)
{
  if (!vulkanSmokeEnabled()) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_VULKAN_SMOKE_TEST=1 to run the readback allocation smoke";
  }
  auto ownedApplication = makeSmokeTestApplicationIfNeeded();
  absl::FlagSaver flags;
  absl::SetFlag(&FLAGS_atlas_default_render_backend, RenderBackend::Vulkan);
  ZDoc doc;
  Z3DRenderingEngine engine(doc);
  engine.init();
  auto& renderer = engine.compositor().rendererBase();
  auto* backend = dynamic_cast<Z3DRendererVulkanBackend*>(renderer.backend());
  ASSERT_NE(backend, nullptr);
  auto& device = backend->device();
  constexpr size_t bytes = 4096;
  const std::array<uint8_t, bytes> contents{};
  auto source =
    device.createBuffer(bytes,
                        vk::BufferUsageFlagBits::eTransferSrc,
                        vk::MemoryPropertyFlagBits::eHostVisible | vk::MemoryPropertyFlagBits::eHostCoherent);
  source->copyData(contents.data(), bytes);
  Z3DRenderGlobalState::instance().beginNewRenderFrameToken(false);
  ZVulkanLinearScript script(renderer, *backend, "readback_growth");
  std::vector<Z3DRendererVulkanBackend::EndOfFrameBufferReadbackTicket> tickets;
  const auto read = [&](size_t size) {
    script.commands("readback", {}, [&](Z3DRendererVulkanBackend& active) {
      active.requireCompletionSafePointWaitForActiveSubmission();
      tickets.push_back(active.requestEndOfFrameBufferReadbackTicket(*source, 0, size, "readback_growth"));
    });
  };
  const auto check = [&](uint32_t buffers, uint64_t capacity) {
    for (const auto& report : device.residencyManager().memoryReports()) {
      if (report.resourceClass == ZVulkanResidencyManager::ResourceClass::ReadbackStaging) {
        EXPECT_EQ(report.residentObjects, buffers);
        EXPECT_EQ(report.residentBytes, capacity);
        EXPECT_EQ(report.pinnedObjects, tickets.size());
        return;
      }
    }
    FAIL() << "Missing readback provider";
  };
  read(bytes);
  check(1, bytes);
  // The first producer has finished, but its consumer still holds the slot.
  read(4);
  check(2, bytes + 4);
  tickets.clear();
  // Reversing the order must not grow either slot.
  read(4);
  read(bytes);
  check(2, bytes + 4);
  tickets.clear();
  read(bytes);
  check(2, bytes + 4);
  // Grow the small slot only when both larger reads overlap.
  read(bytes);
  check(2, 2 * bytes);
  tickets.clear();
  check(2, 2 * bytes);
}

TEST(ZVulkanLinearScriptTest, CompletedUploadPagesCanFollowSynchronousWorkAcrossSlots)
{
  if (!vulkanSmokeEnabled()) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_VULKAN_SMOKE_TEST=1 to run the upload reuse smoke";
  }
  auto ownedApplication = makeSmokeTestApplicationIfNeeded();
  absl::FlagSaver flags;
  absl::SetFlag(&FLAGS_atlas_default_render_backend, RenderBackend::Vulkan);
  ASSERT_TRUE(setCommandLineOption("atlas_vk_frames_in_flight", "2"));
  ZDoc doc;
  Z3DRenderingEngine engine(doc);
  engine.init();
  auto& renderer = engine.compositor().rendererBase();
  auto* backend = dynamic_cast<Z3DRendererVulkanBackend*>(renderer.backend());
  ASSERT_NE(backend, nullptr);
  Z3DRenderGlobalState::instance().beginNewRenderFrameToken(/*collectPerf=*/false);
  ZVulkanLinearScript script(renderer, *backend, "upload_reuse_test");
  std::array<void*, 2> slotsUsed{};
  std::array<vk::Buffer, 2> buffers{};
  for (size_t i = 0; i < slotsUsed.size(); ++i) {
    script.commands("upload", {}, [&](Z3DRendererVulkanBackend& active) {
      slotsUsed[i] = active.activeFrameKey();
      active.requireCompletionSafePointWaitForActiveSubmission();
      const auto first = active.suballocateUpload(16);
      ASSERT_NE(first.mapped, nullptr);
      EXPECT_EQ(first.offset, 0u);
      buffers[i] = first.buffer;
      const auto second = active.suballocateUpload(16);
      EXPECT_TRUE(first.buffer == second.buffer);
      EXPECT_GE(second.offset, first.offset + first.size);
    });
    ASSERT_FALSE(backend->hasInFlightFrames());
  }
  EXPECT_NE(slotsUsed[0], slotsUsed[1]);
  EXPECT_TRUE(buffers[0] == buffers[1]);

  // Hold the other slot in flight until the allocation decision is made.
  // The executor keeps the marker even if the GPU finishes immediately.
  script.commands("overlap", {}, [&](Z3DRendererVulkanBackend& active) {
    active.requireCompletionSafePointWaitForActiveSubmission();
    auto& executor = active.device().frameExecutor();
    auto frame = executor.beginFrame();
    auto& cmd = frame.commandBuffer();
    cmd.begin(vk::CommandBufferBeginInfo{});
    cmd.end();
    const vk::CommandBuffer raw = *cmd;
    const vk::SubmitInfo submit{.commandBufferCount = 1, .pCommandBuffers = &raw};
    active.device().context().graphicsQueue().submit(submit, *frame.fence());
    executor.markSubmitted(frame);
    EXPECT_EQ(executor.inFlightCount(), 1u);
    const auto separate = active.suballocateUpload(16);
    EXPECT_TRUE(separate.buffer != buffers[1]);
    executor.waitForCompletion(frame);
  });
}

TEST(ZVulkanLinearScriptTest, PersistentUniformsWaitForSlotReuse)
{
  if (!vulkanSmokeEnabled()) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_VULKAN_SMOKE_TEST=1 to run the uniform reuse smoke";
  }
  auto app = makeSmokeTestApplicationIfNeeded();
  absl::FlagSaver flags;
  absl::SetFlag(&FLAGS_atlas_default_render_backend, RenderBackend::Vulkan);
  ASSERT_TRUE(setCommandLineOption("atlas_vk_frames_in_flight", "2"));
  ZDoc doc;
  Z3DRenderingEngine engine(doc);
  engine.init();
  auto& renderer = engine.compositor().rendererBase();
  auto* backend = dynamic_cast<Z3DRendererVulkanBackend*>(renderer.backend());
  ASSERT_NE(backend, nullptr);
  Z3DRenderGlobalState::instance().beginNewRenderFrameToken(/*collectPerf=*/false);
  ZVulkanLinearScript script(renderer, *backend, "uniform_reuse");
  LinePayload keyed{};
  keyed.streamKey = 1;
  const LinePayload unkeyed{};
  struct Slot
  {
    vk::DeviceSize live;
    size_t bytes;
  };
  std::unordered_map<void*, Slot> slotsUsed;
  for (int pass = 0; pass < 8; ++pass) {
    SCOPED_TRACE(pass);
    script.commands("reuse", {}, [&](Z3DRendererVulkanBackend& active) {
      auto* slot = active.activeFrameKey();
      auto [it, firstVisit] = slotsUsed.try_emplace(slot);
      auto& state = it->second;
      if (firstVisit) {
        state.live = active.suballocatePersistentUniformFor<MaterialUBOStd140>(keyed).offset;
      }
      // An eviction can occur after recording a draw, before it runs. Keep
      // that draw, the live stream, and both unkeyed draws disjoint.
      const auto evicted = active.suballocatePersistentUniformFor<MaterialUBOStd140>(keyed);
      active.retirePersistentMaterial(slot, evicted.offset);
      const auto a = active.suballocatePersistentUniformFor<MaterialUBOStd140>(unkeyed);
      const auto b = active.suballocatePersistentUniformFor<MaterialUBOStd140>(unkeyed);
      EXPECT_EQ((std::unordered_set<vk::DeviceSize>{state.live, evicted.offset, a.offset, b.offset}).size(), 4u);
      if (firstVisit) {
        state.bytes = active.activePersistentUniformHighWatermark();
      }
      EXPECT_EQ(active.activePersistentUniformHighWatermark(), state.bytes);
    });
  }
  EXPECT_EQ(slotsUsed.size(), 2u);
}

TEST(ZVulkanLinearScriptTest, DDPDrawArgumentsKeepDistinctSlotsAcrossBufferGrowth)
{
  if (!vulkanSmokeEnabled()) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_VULKAN_SMOKE_TEST=1 to run the DDP argument staging smoke";
  }
  auto ownedApplication = makeSmokeTestApplicationIfNeeded();
  absl::FlagSaver flags;
  absl::SetFlag(&FLAGS_atlas_default_render_backend, RenderBackend::Vulkan);
  ZDoc doc;
  Z3DRenderingEngine engine(doc);
  engine.init();
  auto& renderer = engine.compositor().rendererBase();
  auto* backend = dynamic_cast<Z3DRendererVulkanBackend*>(renderer.backend());
  ASSERT_NE(backend, nullptr);
  Z3DRenderGlobalState::instance().beginNewRenderFrameToken(/*collectPerf=*/false);
  ZVulkanLinearScript script(renderer, *backend, "ddp_arguments_test");
  std::map<vk::Buffer, vk::DeviceSize> pageEnds;
  script.commands("stage_draws", {}, [&](Z3DRendererVulkanBackend& active) {
    active.requireCompletionSafePointWaitForActiveSubmission();
    // Stage only. This also runs on devices without indirect draw counts.
    const auto stage = [&](const auto& command) {
      const auto slot = active.stageDDPArgs(command);
      ASSERT_TRUE(slot.buffer);
      EXPECT_EQ(slot.offset % sizeof(uint32_t), 0u);
      // Offsets can restart at zero only on a different backing buffer.
      auto [page, inserted] = pageEnds.try_emplace(slot.buffer);
      if (inserted) {
        EXPECT_EQ(slot.offset, 0u);
      }
      EXPECT_GE(slot.offset, page->second);
      page->second = slot.offset + sizeof(command);
    };
    // Overflow both the initial 64-indexed-command page and its doubled successor.
    constexpr uint32_t drawsPerType = 128;
    for (uint32_t i = 0; i < drawsPerType; ++i) {
      SCOPED_TRACE(i);
      stage(vk::DrawIndexedIndirectCommand{.indexCount = 3, .instanceCount = 1, .firstIndex = 3 * i});
      stage(vk::DrawIndirectCommand{.vertexCount = 3, .instanceCount = 1, .firstVertex = 3 * i});
    }
  });
  EXPECT_GE(pageEnds.size(), 3u);
}

TEST(ZVulkanLinearScriptTest, SynchronousWaitDrainsAfterOtherCompletionFails)
{
  if (!vulkanSmokeEnabled()) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_VULKAN_SMOKE_TEST=1 to run the synchronous completion smoke";
  }
  auto ownedApplication = makeSmokeTestApplicationIfNeeded();
  absl::FlagSaver flags;
  absl::SetFlag(&FLAGS_atlas_default_render_backend, RenderBackend::Vulkan);
  ASSERT_TRUE(setCommandLineOption("atlas_vk_frames_in_flight", "2"));
  bool earlierCompletionRan = false;
  int waitedSlotReleases = 0;
  ZDoc doc;
  Z3DRenderingEngine engine(doc);
  engine.init();
  auto& renderer = engine.compositor().rendererBase();
  auto* backend = dynamic_cast<Z3DRendererVulkanBackend*>(renderer.backend());
  ASSERT_NE(backend, nullptr);
  Z3DRenderGlobalState::instance().beginNewRenderFrameToken(/*collectPerf=*/false);
  ZVulkanLinearScript script(renderer, *backend, "synchronous_completion");

  auto overlap = [&](Z3DRendererVulkanBackend& active) {
    active.requireCompletionSafePointWaitForActiveSubmission();
    ASSERT_TRUE(active.pinExternalResidencyResourceForActiveSubmission(&waitedSlotReleases, [&] {
      ++waitedSlotReleases;
    }));
    auto& executor = active.device().frameExecutor();
    auto earlier = executor.beginFrame();
    auto& cmd = earlier.commandBuffer();
    cmd.begin(vk::CommandBufferBeginInfo{});
    cmd.end();
    executor.scheduleAfterCompletion(earlier, [&] {
      earlierCompletionRan = true;
      throw ZException("Earlier completion failed");
    });
    const vk::CommandBuffer raw = *cmd;
    const vk::SubmitInfo submit{.commandBufferCount = 1, .pCommandBuffers = &raw};
    active.device().context().graphicsQueue().submit(submit, *earlier.fence());
    executor.markSubmitted(earlier);
    // Observe the fence but leave its callback for the synchronous submission's first poll.
    executor.waitForFenceOrTimeout(earlier, std::chrono::seconds(5));
  };
  EXPECT_THROW(script.commands("overlap", {}, overlap), ZException);
  EXPECT_TRUE(earlierCompletionRan);
  EXPECT_EQ(waitedSlotReleases, 1);
  EXPECT_FALSE(backend->hasInFlightFrames());
  EXPECT_FALSE(renderer.isVulkanFrameActive());
}

TEST(ZVulkanLinearScriptTest, MeshUploadReuseRequiresUnchangedBytes)
{
  if (!vulkanSmokeEnabled()) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_VULKAN_SMOKE_TEST=1 for the mesh upload smoke";
  }
  auto app = makeSmokeTestApplicationIfNeeded();
  absl::FlagSaver flags;
  absl::SetFlag(&FLAGS_atlas_default_render_backend, RenderBackend::Vulkan);
  ASSERT_TRUE(setCommandLineOption("atlas_vk_frames_in_flight", "2"));
  ZDoc doc;
  Z3DRenderingEngine engine(doc);
  engine.init();
  auto& renderer = engine.compositor().rendererBase();
  auto* backend = dynamic_cast<Z3DRendererVulkanBackend*>(renderer.backend());
  ASSERT_NE(backend, nullptr);
  Z3DRenderGlobalState::instance().beginNewRenderFrameToken(/*collectPerf=*/false);
  ZVulkanLinearScript script(renderer, *backend, "mesh_upload_reuse");
  ZVulkanMeshStreamCoordinator::CacheEntry entry;
  entry.latestState.vertexCount = 3;
  entry.latestState.posGen = 1;
  const auto state = entry.latestState;
  for (int i = 0; i < 3; ++i) {
    SCOPED_TRACE(i);
    script.commands("upload", {}, [&](Z3DRendererVulkanBackend& active) {
      active.requireCompletionSafePointWaitForActiveSubmission();
      const auto first = active.suballocateUpload(sizeof(uint32_t));
      const auto page = active.uploadPageUseForRange(first);
      auto* word = static_cast<uint32_t*>(first.mapped);
      ASSERT_NE(word, nullptr);
      EXPECT_NE(page.current, 0u);
      EXPECT_EQ(entry.canReuseUpload(state, page, first.offset), i == 1);
      if (i == 0) {
        entry.uploadPageUse = page.current;
        entry.uploadOffset = first.offset;
        *word = 42;
      } else if (i == 1) {
        EXPECT_EQ(*word, 42u);
        auto changed = state;
        ++changed.posGen;
        EXPECT_FALSE(entry.canReuseUpload(changed, page, first.offset));
        EXPECT_FALSE(entry.canReuseUpload(state, page, first.offset + 4));
        EXPECT_FALSE(entry.canReuseUpload(state, {}, first.offset));
        // Another stream uses this exact range for one submission.
        *word = 17;
      }
    });
  }
}

TEST(ZVulkanLinearScriptTest, RequiredGeometryUploadFailureAbortsRecording)
{
  if (!vulkanSmokeEnabled()) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_VULKAN_SMOKE_TEST=1 to run the geometry upload smoke";
  }
  auto ownedApplication = makeSmokeTestApplicationIfNeeded();
  absl::FlagSaver flags;
  absl::SetFlag(&FLAGS_atlas_default_render_backend, RenderBackend::Vulkan);
  ASSERT_TRUE(setCommandLineOption("atlas_vk_frames_in_flight", "2"));
  ASSERT_TRUE(setCommandLineOption("atlas_perf_mode", "off"));
  ASSERT_TRUE(setCommandLineOption("vk_reserve_upload_slices", "true"));
  ZDoc doc;
  Z3DRenderingEngine engine(doc);
  engine.init();
  auto& renderer = engine.compositor().rendererBase();
  auto* backend = dynamic_cast<Z3DRendererVulkanBackend*>(renderer.backend());
  ASSERT_NE(backend, nullptr);
  const size_t limit = backend->maxMonolithicGeometryStreamBytes();
  if (limit == std::numeric_limits<size_t>::max()) {
    GTEST_SKIP() << "No representable request exceeds the reported device buffer limit";
  }

  Z3DRenderGlobalState::instance().beginNewRenderFrameToken(/*collectPerf=*/false);
  ZVulkanLinearScript script(renderer, *backend, "geometry_upload_test");
  vk::Buffer completed;
  script.commands("prime_upload", {}, [&](Z3DRendererVulkanBackend& active) {
    active.requireCompletionSafePointWaitForActiveSubmission();
    completed = active.suballocateUpload(16).buffer;
  });
  bool reachedRequiredUpload = false;
  auto record = [&](Z3DRendererVulkanBackend& active) {
    // A group can span pages. An oversized hint must leave the frame usable.
    active.reserveUploadSlices({
      {limit, 1},
      {1,     1}
    });
    const auto first = active.suballocateUpload(16);
    ASSERT_NE(first.mapped, nullptr);
    EXPECT_TRUE(first.buffer == completed);
    EXPECT_EQ(first.size, 16u);
    EXPECT_EQ(active.suballocateUpload(0).size, 0u);
    // Force a real page refusal without trying to exhaust host or GPU memory.
    reachedRequiredUpload = true;
    active.suballocateUpload(limit + 1);
  };
  EXPECT_THROW(script.commands("required_geometry", {}, record), ZException);
  EXPECT_TRUE(reachedRequiredUpload);
  EXPECT_FALSE(renderer.isVulkanFrameActive());
  EXPECT_THROW(backend->device().ensureSubmissionUsable(), ZException);
}

TEST(ZVulkanDescriptorSetTest, RecreatedStorageBufferRefreshesBinding)
{
  if (!vulkanSmokeEnabled()) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_VULKAN_SMOKE_TEST=1 to run the buffer lifetime smoke";
  }
  auto ownedApplication = makeSmokeTestApplicationIfNeeded();
  ZVulkanContext context;
  auto device = context.createDevice();
  const vk::DescriptorSetLayoutBinding binding{0u,
                                               vk::DescriptorType::eStorageBuffer,
                                               1u,
                                               vk::ShaderStageFlagBits::eCompute};
  vk::raii::DescriptorSetLayout layout(context.device(),
                                       vk::DescriptorSetLayoutCreateInfo{.bindingCount = 1u, .pBindings = &binding});
  auto pool = device->createTransientDescriptorPool();
  auto set = device->createDescriptorSet(*pool, *layout);

  // Reuse the descriptor across equal-sized allocations, as in successive
  // transparency passes. The driver is free to recycle VkBuffer values.
  for (uint64_t iteration = 1; iteration <= 32; ++iteration) {
    auto buffer =
      device->createBuffer(4096, vk::BufferUsageFlagBits::eStorageBuffer, vk::MemoryPropertyFlagBits::eDeviceLocal);
    set->updateStorageBuffer(0u, *buffer);
    EXPECT_EQ(set->generation(), iteration);
    set->updateStorageBuffer(0u, *buffer);
    EXPECT_EQ(set->generation(), iteration);
  }
}

TEST(ZVulkanBlockIdCompactionTest, ScratchResidencyTracksActiveOutputsAcrossCaptureAndRefinement)
{
  if (!vulkanSmokeEnabled()) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_VULKAN_SMOKE_TEST=1 with a Vulkan ICD to run the block-ID scratch smoke";
  }
  auto ownedApplication = makeSmokeTestApplicationIfNeeded();
  ZVulkanContext context;
  auto device = context.createDevice();
  ASSERT_NE(device, nullptr);
  Z3DScratchResourcePool pool(RenderBackend::Vulkan);
  pool.setVulkanDevice(device.get());

  const glm::uvec2 extent{53u, 37u};
  const uint64_t scalarBytes = uint64_t{extent.x} * extent.y * sizeof(uint32_t);
  const uint64_t bytesPerOutput = 4u * scalarBytes;
  auto renderPass = [&](uint32_t count, ScratchFormat format = ScratchFormat::RGBA32UI) {
    SCOPED_TRACE(count);
    const bool scalar = format == ScratchFormat::R32UI;
    auto lease = scalar ? pool.acquireBlockIdRenderTarget(extent, 1, 1.0, RenderBackend::Vulkan, format)
                        : pool.acquireBlockIdRenderTarget(extent, static_cast<int>(count), 1.0);
    ASSERT_EQ(lease.attachments, count);
    ASSERT_EQ(lease.descriptor.attachments.size(), count);
    std::vector<Z3DScratchResourcePool::VulkanScratchTextureUse> uses;
    for (uint32_t i = 0; i < count; ++i) {
      ASSERT_NE(lease.colorAttachment(i), nullptr);
      EXPECT_EQ(lease.descriptor.attachments[i].format, format);
      EXPECT_EQ(lease.colorAttachment(i)->format(), scalar ? vk::Format::eR32Uint : vk::Format::eR32G32B32A32Uint);
      uses.push_back({.texture = lease.colorAttachment(i), .contentsRequired = false});
    }
    const auto estimate = pool.estimateVulkanScratchTexturesForPass(uses);
    EXPECT_EQ(estimate.hotImageCount, 1u);
    EXPECT_EQ(estimate.hotTotalBytes, scalar ? scalarBytes : count * bytesPerOutput);
    EXPECT_EQ(pool.vulkanScratchBackingReport().protectedSlots, 0u);
    {
      auto preparation = pool.prepareVulkanScratchTexturesForPass(uses, "block_id_scratch_test");
      ASSERT_TRUE(preparation.active());
      auto recording = std::move(preparation);
      EXPECT_FALSE(preparation.active());
      EXPECT_TRUE(recording.active());
      EXPECT_EQ(pool.vulkanScratchBackingReport().protectedSlots, 1u);
      EXPECT_EQ(pool.estimateVulkanScratchTexturesForPass(uses).missingBytes, 0u);
    }
    EXPECT_EQ(pool.vulkanScratchBackingReport().protectedSlots, 0u);
  };

  renderPass(8u);
  renderPass(2u);
  EXPECT_EQ(pool.vulkanScratchBackingReport().residentBytes, 2u * bytesPerOutput);
  renderPass(8u);
  EXPECT_EQ(pool.creationCounter(), 1u);
  EXPECT_EQ(pool.vulkanScratchBackingReport().residentBytes, 8u * bytesPerOutput);

  // Alternating slices and volumes should reuse both targets without
  // repeatedly dropping and rebuilding the volume's attachments.
  renderPass(1u, ScratchFormat::R32UI);
  EXPECT_EQ(pool.vulkanScratchBackingReport().residentBytes, 8u * bytesPerOutput + scalarBytes);
  const auto changes = pool.changeCounter();
  renderPass(8u);
  renderPass(1u, ScratchFormat::R32UI);
  EXPECT_EQ(pool.creationCounter(), 2u);
  EXPECT_EQ(pool.changeCounter(), changes);

  // A volume capped to one output must still use four lanes per pixel.
  renderPass(1u);
  renderPass(1u, ScratchFormat::R32UI);
  EXPECT_EQ(pool.creationCounter(), 2u);
  EXPECT_EQ(pool.vulkanScratchBackingReport().residentBytes, bytesPerOutput + scalarBytes);
  EXPECT_EQ(pool.vulkanScratchBackingReport().inUseSlots, 0u);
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
  std::array<uint32_t, kDistinct> distinctIds{};
  for (uint32_t i = 0; i < kDistinct; ++i) {
    distinctIds[i] = blockId(i);
  }
  std::array<uint32_t, kWidth * kHeight * 4u> pixels{};
  std::copy_n(distinctIds.begin(), kFullGroup, pixels.begin());
  for (uint32_t x = 0; x < kWidth; ++x) {
    auto* pixel = pixels.data() + kFullGroup + 4u * x;
    pixel[0] = pixel[1] = blockId(kFullGroup + x);
    pixel[2] = blockId(kFullGroup + (x + 1u) % kWidth);
    pixel[3] = x == 0u ? 0xffffffffu : 0u;
  }
  using Usage = vk::ImageUsageFlagBits;
  const auto makeInput = [&](vk::Format format) {
    return device->createTexture(kWidth,
                                 kHeight,
                                 format,
                                 Usage::eSampled | Usage::eStorage | Usage::eTransferDst,
                                 vk::MemoryPropertyFlagBits::eDeviceLocal);
  };
  auto volume = makeInput(vk::Format::eR32G32B32A32Uint);
  volume->uploadData(pixels.data(), sizeof(pixels), vk::ImageLayout::eGeneral);
  auto slice = makeInput(vk::Format::eR32Uint);
  auto frame = device->frameExecutor().beginFrame();
  device->beginBindlessFrameSlot(frame);
  auto& table = device->bindlessSampledImagesForFrame(frame);

  // The sampled variant uses only binding 0 of set 1.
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
  const auto verify = [&](Method method, ZVulkanTexture& input, uint32_t maxId, std::span<const uint32_t> ids) {
    SCOPED_TRACE(std::string(blockIdCompactionMethodName(method)));
    SCOPED_TRACE(maxId);
    const bool scalar = input.format() == vk::Format::eR32Uint;
    const uint32_t attachments = scalar ? 1u : 2u;
    const uint32_t lanes = scalar ? 1u : 4u;
    const bool mark = method == Method::AppendStorageParallelFlushGpuUnique;
    const bool bitset = mark || blockIdCompactionMethodIsDense(method);
    constexpr uint32_t kHeaderWords = 1u + 8u; // Output count, then eight attachment counts.
    const auto plan =
      ZVulkanBlockIdPlan::make(kWidth, kHeight, attachments, maxId, method, context.selectedDeviceSupport(), lanes);
    const uint32_t capacity = bitset ? plan.bitsetWords : plan.capacity;
    if (bitset) {
      ASSERT_EQ(capacity, maxId / 32u + 1u);
      ASSERT_GE(plan.outputBytes, (kHeaderWords + capacity) * sizeof(uint32_t));
    } else {
      ASSERT_EQ(capacity, attachments * kWidth * kHeight * lanes);
      ASSERT_EQ(plan.outputBytes, (kHeaderWords + capacity) * sizeof(uint32_t));
    }
    using BufferUsage = vk::BufferUsageFlagBits;
    using Memory = vk::MemoryPropertyFlagBits;
    const size_t bytes = plan.outputBytes;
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
    io->updateStorageImage(1u, input);
    const uint32_t sampledIndex =
      table.registerTexture({.kind = ZVulkanBindlessDescriptorSet::Kind::UTexture2D, .texture = &input});
    const std::array sets{table.descriptorSet(), io->descriptorSet()};
    const auto file = blockIdCompactionShaderFile(method, input.format());
    const auto spirv = ZVulkanShader::readSPIRVFile(ZVulkanShader::spirvResourcePath(file));
    vk::raii::ShaderModule module(
      context.device(),
      vk::ShaderModuleCreateInfo{.codeSize = spirv.size() * sizeof(uint32_t), .pCode = spirv.data()});
    const vk::PipelineShaderStageCreateInfo shader{.stage = stage, .module = *module, .pName = "main"};
    vk::raii::Pipeline pipeline(context.device(),
                                nullptr,
                                vk::ComputePipelineCreateInfo{.stage = shader, .layout = *layout});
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
      // Reuse the input to exercise identical IDs in two attachments sharing one output.
      for (uint32_t att = 0; att < attachments; ++att) {
        if (att != 0u) {
          barrier({.srcStageMask = Stage::eComputeShader,
                   .srcAccessMask = Access::eShaderWrite,
                   .dstStageMask = Stage::eComputeShader,
                   .dstAccessMask = Access::eShaderRead | Access::eShaderWrite});
        }
        const std::array push{kWidth, kHeight, kWidth, capacity, att, bitset ? maxId : sampledIndex};
        recorder.recordComputePass({.pipeline = &pipeline,
                                    .pipelineLayout = &layout,
                                    .descriptorSets = sets,
                                    .pushConstantsData = push.data(),
                                    .pushConstantsSize = sizeof(push),
                                    .pushConstantsStages = stage,
                                    .groupY = plan.groupsY});
      }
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
    std::vector<uint32_t> expected(bytes / sizeof(uint32_t));
    for (uint32_t att = 0; att < attachments; ++att) {
      for (const uint32_t id : ids) {
        if (id > maxId) {
          expected[mark ? 1u : 0u] |= 0x80000000u; // Mark reserves counts[0] for the invalid-ID flag.
          continue;
        }
        if (bitset) {
          expected[kHeaderWords + id / 32u] |= 1u << (id % 32u);
        } else {
          expected[kHeaderWords + expected[0]] = id;
        }
        if (method == Method::DenseBitsetFlagsReadback) {
          expected[0] |= 1u;
          expected[1u + att] = 1u;
        } else {
          ++expected[1u + att];
          if (!mark) {
            ++expected[0]; // The mark pass leaves the output count at zero for emit.
          }
        }
      }
    }
    if (!bitset) {
      // Workgroups append in arbitrary order. Sort only the expected payload
      // length so even a corrupt GPU count cannot extend the mapped range.
      std::sort(expected.begin() + kHeaderWords, expected.begin() + kHeaderWords + expected[0]);
      std::sort(result + kHeaderWords, result + kHeaderWords + expected[0]);
    }
    const auto [want, got] = std::mismatch(expected.begin(), expected.end(), result);
    if (want != expected.end()) {
      ADD_FAILURE() << "SSBO word " << (want - expected.begin()) << " expected " << *want << " but got " << *got;
    }
  };
  verify(Method::AppendStorageParallelFlushGpuUnique, *volume, kMaxId, distinctIds);
  verify(Method::AppendStorageParallelFlushGpuUnique, *volume, kMaxId - 1u, distinctIds);
  verify(Method::AppendStorageParallelFlush, *volume, kMaxId, distinctIds);
  verify(Method::AppendSampledParallelFlush, *volume, kMaxId, distinctIds);

  // Every lane is distinct within its workgroup, but IDs repeat across groups and
  // attachments. Raw append must return all 2176 entries even with only 1024 IDs.
  for (uint32_t i = 0; i < pixels.size(); ++i) {
    pixels[i] = 1u + i % kFullGroup;
  }
  volume->uploadData(pixels.data(), sizeof(pixels), vk::ImageLayout::eGeneral);
  verify(Method::AppendStorageParallelFlush, *volume, kFullGroup, pixels);
  verify(Method::AppendSampledParallelFlush, *volume, kFullGroup, pixels);

  // Fill the smaller scalar hash table with colliding IDs starting at 2.
  // The implicit alpha 1 of R32_UINT fetches and both sentinels must be absent.
  constexpr uint32_t kScalarGroup = kWidth * kWidth;
  std::array<uint32_t, kWidth * kHeight> scalarPixels{};
  auto scalarIds = std::span{scalarPixels}.first(kScalarGroup + 1u);
  for (uint32_t i = 0; i < scalarIds.size(); ++i) {
    scalarIds[i] = 2u + kScalarGroup * i;
  }
  scalarPixels.back() = 0xffffffffu;
  slice->uploadData(scalarPixels.data(), sizeof(scalarPixels), vk::ImageLayout::eGeneral);
  for (const auto method : {Method::AppendStorageParallelFlushGpuUnique,
                            Method::AppendStorageParallelFlush,
                            Method::AppendSampledParallelFlush,
                            Method::DenseBitsetReadback,
                            Method::DenseBitsetFlagsReadback}) {
    verify(method, *slice, scalarIds.back(), scalarIds);
  }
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
  // This test needs both owners to hit the same in-memory region cache.
  ASSERT_TRUE(setCommandLineOption("atlas_image_region_cache_memory_proportion", "0.3"));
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

  const auto firstShadow = [&]() {
    return device->residencyManager().findPagedImageCacheBlockShadow(image, 0, glm::uvec4(0), image.imageBlockExtent());
  };
  const auto shadowBytes = [](const ZImg& block) {
    return std::span<const uint8_t>(block.channelData<uint8_t>(0), block.byteNumber());
  };
  const auto firstA = readBrick(image, 0);
  const auto shadowA = firstShadow();
  ASSERT_TRUE(shadowA);
  EXPECT_EQ(firstShadow(), shadowA);
  image.setChannelDisplayRanges(rangeB);
  EXPECT_FALSE(firstShadow());
  const auto firstB = readBrick(image, 0);
  EXPECT_NE(firstB, firstA);
  // A pending upload retains the old pixels when a new conversion replaces the shadow.
  const auto shadowB = firstShadow();
  ASSERT_TRUE(shadowB);
  EXPECT_NE(shadowB, shadowA);
  EXPECT_TRUE(std::ranges::equal(shadowBytes(*shadowA), firstA));
  EXPECT_TRUE(std::ranges::equal(shadowBytes(*shadowB), firstB));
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
  EXPECT_EQ(firstShadow(), shadowB);
  Z3DImg reference(pack, glm::vec3(1.f), rangeB, budget);
  reference.attachVulkanImageBlockUploader(&uploader);
  reference.setChannelDisplayRanges(rangeB);
  for (const uint32_t x : {0u, 1u}) {
    SCOPED_TRACE(x);
    const auto expected = readBrick(reference, x);
    EXPECT_EQ(x == 0 ? firstB : secondB, expected);
    EXPECT_EQ(readBrick(image, x), expected);
  }

  EXPECT_EQ(firstShadow(), shadowB);

  // Both image owners share the two converted region-cache payloads, even
  // though each owner has just one GPU slot and keeps two logical shadows.
  const auto aliases = device->residencyManager().pagingMemoryStats();
  EXPECT_EQ(aliases.shadowBlocks, 4u);
  EXPECT_EQ(aliases.uniqueShadowBlocks, 2u);
  EXPECT_EQ(aliases.shadowBytes, 2u * image.imageBlockByteSize());
  EXPECT_EQ(aliases.sharedBlocks, 2u);
  EXPECT_EQ(aliases.sharedBytes, aliases.shadowBytes);
  EXPECT_EQ(aliases.uniqueHostBytes, aliases.regionBytes);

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

TEST(ZVulkanImagePagingTest, FirstMipWindowReusesMappedBricksWithoutDroppingRequests)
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
  QTemporaryDir directory;
  ASSERT_TRUE(directory.isValid());
  const auto path = directory.filePath(QStringLiteral("reuse.nim"));
  ZImg source(ZImgInfo(Z3DGpuInfo::instance().max3DTextureSize() + 1u, 8, 4));
  source.fill(42);
  source.save(path, FileFormat::HDF5Img);
  ZImgPack pack(ZImgSource(path, ZImgRegion(), 0, FileFormat::HDF5Img));
  constexpr Z3DPagingCacheBudget budget{2u * 64 * 64 * 64, 32u * 1024 * 1024};
  const std::vector<glm::dvec2> ranges{
    {0., 255.}
  };
  Z3DImg image(pack, glm::vec3(1.f), ranges, budget);
  ASSERT_EQ(image.numCachedImages(0), 2u);
  image.attachVulkanImageBlockUploader(&uploader);
  image.setChannelDisplayRanges(ranges);
  const auto base = image.posToBlockIDsLevels().front().x;
  ZBenchTimer timer;
  ASSERT_TRUE(image.updateAndUploadPageDirectoryCaches({base + 3, base + 1}, 0, {}, timer).filled);
  std::vector<uint32_t> ids{base, base + 1, base + 2, base + 3};
  image.preferResidentMipBlocks(ids, 0);
  EXPECT_EQ(ids, (std::vector<uint32_t>{base + 1, base + 3, base, base + 2}));
  const auto generation = image.pageCacheGeneration(0);
  EXPECT_FALSE(image.updateAndUploadPageDirectoryCaches(ids, 0, {}, timer).filled);
  EXPECT_EQ(image.pageCacheGeneration(0), generation);

  for (auto unchanged : {
         std::vector<uint32_t>{base, base + 1},
         std::vector<uint32_t>{base, base + 1, base + 2, base + 3, base + 4},
         std::vector<uint32_t>{base, base + 1, base + image.pageTableBlockSize().x}
  }) {
    const auto original = unchanged;
    image.preferResidentMipBlocks(unchanged, 0);
    EXPECT_EQ(unchanged, original);
  }
}

TEST(ZVulkanImagePagingTest, AllocateChannelMetadataAtAttachAndRestoreIndependently)
{
  if (!vulkanSmokeEnabled()) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_VULKAN_SMOKE_TEST=1 with a Vulkan ICD to run the image paging smoke";
  }
  auto ownedApplication = makeSmokeTestApplicationIfNeeded();
  absl::FlagSaver flagSaver;
  ASSERT_TRUE(setCommandLineOption("atlas_image_block_size", "64"));
  ASSERT_TRUE(setCommandLineOption("atlas_3d_preview_max_dimension", "512"));
  ASSERT_TRUE(setCommandLineOption("atlas_perf_mode", "light"));
  ASSERT_TRUE(setCommandLineOption("atlas_image_region_cache_memory_proportion", "0.3"));
  ZVulkanContext context;
  auto device = context.createDevice();
  ASSERT_NE(device, nullptr);
  ZVulkanPagedImageBlockUploader uploader(*device);

  QTemporaryDir directory;
  ASSERT_TRUE(directory.isValid());
  const auto path = directory.filePath(QStringLiteral("channels.nim"));
  ZImg source(ZImgInfo(Z3DGpuInfo::instance().max3DTextureSize() + 1u, 32, 8, 2));
  source.fill(0);
  constexpr std::array<uint8_t, 2> markers{61, 197};
  for (size_t c = 0; c < markers.size(); ++c) {
    *source.data<uint8_t>(10, 3, 2, c) = markers[c];
  }
  source.save(path, FileFormat::HDF5Img);
  ZImgPack pack(ZImgSource(path, ZImgRegion(), 0, FileFormat::HDF5Img));
  constexpr size_t edge = 64;
  constexpr size_t brickBytes = edge * edge * edge;
  constexpr Z3DPagingCacheBudget budget{brickBytes, 32u * 32 * 32 * sizeof(glm::uvec4)};
  const std::vector<glm::dvec2> ranges{
    {0., 255.},
    {0., 255.}
  };
  Z3DImg image(pack, glm::vec3(1.f), ranges, budget);
  ASSERT_TRUE(image.isVolumeDownsampled());
  ASSERT_EQ(image.numChannels(), markers.size());
  image.attachVulkanImageBlockUploader(&uploader);
  image.setChannelDisplayRanges(ranges);

  using Manager = ZVulkanResidencyManager;
  auto& residency = device->residencyManager();
  const auto metadataCount = [&] {
    size_t count = 0;
    for (const auto& report : residency.memoryReports()) {
      if (report.resourceClass == Manager::ResourceClass::PagedImageMetadataTexture) {
        count += report.residentObjects;
      }
    }
    return count;
  };
  const auto channelStats = [&](uint32_t c) {
    return residency.pagingMemoryStats(Manager::TextureKey{&image, Manager::TextureKind::PagedImageCacheR8, c});
  };
  const auto verify = [&](Z3DImg& owner, ZVulkanPagedImageBlockUploader& target, uint32_t c, size_t expectedRestores) {
    SCOPED_TRACE(c);
    auto& perf = Z3DPerfCollector::instance();
    ZBenchTimer timer;
    const auto before = perf.immediateStats();
    const auto fill = owner.updateAndUploadPageDirectoryCaches({owner.posToBlockIDsLevels().front().x}, c, {}, timer);
    ASSERT_TRUE(fill.filled);
    ASSERT_EQ(fill.failedBlockCount, 0u);
    EXPECT_EQ(perf.immediateStats().since(before).hostRestores, expectedRestores);
    std::vector<uint8_t> bytes(brickBytes);
    target.imageCacheTexture(owner, c)->downloadData(bytes.data(), bytes.size());
    // The two-texel halo shifts the marker into the single physical slot.
    EXPECT_EQ(bytes[((2u + 2) * edge + 3u + 2) * edge + 10u + 2], markers[c]);
  };

  constexpr size_t metadataPerImage = 2u * markers.size();
  EXPECT_EQ(metadataCount(), metadataPerImage);
  EXPECT_EQ(residency.pagingMemoryStats().gpuImageCacheBytes, 0u);
  ASSERT_NO_FATAL_FAILURE(verify(image, uploader, 0, 0));
  EXPECT_EQ(metadataCount(), metadataPerImage);
  EXPECT_EQ(channelStats(0).channelShadowBytes, brickBytes);
  EXPECT_EQ(channelStats(1).channelShadowBytes, 0u);
  {
    // Attaching another image leaves room for both metadata sets only
    // after the broker reclaims channel 0 and invalidates its mappings.
    Z3DImg second(pack, glm::vec3(1.f), ranges, budget);
    absl::FlagSaver budgetFlags;
    const auto stats = residency.pagingMemoryStats();
    ASSERT_GT(stats.gpuImageCacheBytes, 0u);
    const auto cap = stats.gpuResidentBytes - stats.gpuImageCacheBytes + stats.gpuMetadataBytes;
    ASSERT_TRUE(setCommandLineOption("atlas_vk_residency_budget_bytes", std::to_string(cap)));
    ASSERT_TRUE(setCommandLineOption("atlas_vk_residency_budget_ratio", "1"));
    ASSERT_TRUE(setCommandLineOption("atlas_vk_residency_budget_reserve_bytes", "0"));
    second.attachVulkanImageBlockUploader(&uploader);
    EXPECT_EQ(metadataCount(), 2u * metadataPerImage);
    EXPECT_EQ(residency.pagingMemoryStats().gpuImageCacheBytes, 0u);
    EXPECT_EQ(channelStats(0).channelShadowBytes, brickBytes);
  }
  EXPECT_EQ(metadataCount(), metadataPerImage);
  ASSERT_NO_FATAL_FAILURE(verify(image, uploader, 0, 1));
  ASSERT_NO_FATAL_FAILURE(verify(image, uploader, 1, 0));
  EXPECT_EQ(metadataCount(), metadataPerImage);
  EXPECT_EQ(channelStats(0).shadowBytes, 2 * brickBytes);
  // A second context has independent Vulkan residency, even on a machine
  // with a single physical GPU. Use a distinct adapter when available.
  auto selection = context.selectedDeviceSelection();
  for (size_t i = 0; i < context.deviceCount(); ++i) {
    if (context.deviceSupport(i).compatible() &&
        context.deviceSelection(i).expectedDeviceUuid != selection.expectedDeviceUuid) {
      selection = context.deviceSelection(i);
      break;
    }
  }
  RecordProperty("distinct_adapters",
                 selection.expectedDeviceUuid != context.selectedDeviceSelection().expectedDeviceUuid);
  ZVulkanContext peerContext(selection);
  auto peerDevice = peerContext.createDevice();
  ZVulkanPagedImageBlockUploader peerUploader(*peerDevice);
  Z3DImg peer(pack, glm::vec3(1.f), ranges, budget);
  peer.attachVulkanImageBlockUploader(&peerUploader);
  peer.setChannelDisplayRanges(ranges);
  auto& peerResidency = peerDevice->residencyManager();
  ASSERT_NO_FATAL_FAILURE(verify(peer, peerUploader, 1, 0));
  EXPECT_EQ(peerResidency.pagingMemoryStats().shadowBytes, brickBytes);
  const auto first = residency.findPagedImageCacheBlockShadow(image, 1, glm::uvec4(0), image.imageBlockExtent());
  ASSERT_TRUE(first);
  EXPECT_EQ(peerResidency.findPagedImageCacheBlockShadow(peer, 1, glm::uvec4(0), peer.imageBlockExtent()), first);
  EXPECT_EQ(channelStats(1).channelSharedBytes, brickBytes);
  const auto peerBytes = peerResidency.pagingMemoryStats().gpuImageCacheBytes;
  ASSERT_GT(peerBytes, 0u);

  const auto reclaimed = residency.reclaimMemory({.requestClass = Manager::ResourceClass::PagedImageCacheR8,
                                                  .force = true,
                                                  .reason = "channel_restore_test",
                                                  .scope = Manager::ReclaimScope::RequestedClassOnly});
  ASSERT_EQ(reclaimed.resourcesReleased, 2u);
  EXPECT_EQ(residency.pagingMemoryStats().gpuImageCacheBytes, 0u);
  EXPECT_EQ(peerResidency.pagingMemoryStats().gpuImageCacheBytes, peerBytes);
  ASSERT_NO_FATAL_FAILURE(verify(image, uploader, 1, 1));
  ASSERT_NO_FATAL_FAILURE(verify(image, uploader, 0, 1));
  EXPECT_EQ(metadataCount(), metadataPerImage);
}

TEST(ZVulkanImagePagingTest, EvictedChannelShrinksAndRegrowsWithoutLosingKnownEmptyPages)
{
  if (!vulkanSmokeEnabled()) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_VULKAN_SMOKE_TEST=1 with a Vulkan ICD to run the image paging smoke";
  }
  auto ownedApplication = makeSmokeTestApplicationIfNeeded();
  absl::FlagSaver flagSaver;
  constexpr uint32_t edge = 128;
  constexpr uint32_t interior = edge - 4;
  constexpr uint32_t fullSlots = 128;
  constexpr uint32_t smallSlots = fullSlots / 2;
  ASSERT_TRUE(setCommandLineOption("atlas_image_block_size", std::to_string(edge)));
  ASSERT_TRUE(setCommandLineOption("atlas_3d_preview_max_dimension", "512"));
  ASSERT_TRUE(setCommandLineOption("atlas_perf_mode", "light"));
  ZVulkanContext context;
  auto device = context.createDevice();
  ASSERT_NE(device, nullptr);
  ZVulkanPagedImageBlockUploader uploader(*device, /*allowMetadataReadback=*/true);

  // A thin volume spans the full cache with only two nonempty bricks.
  QTemporaryDir directory;
  ASSERT_TRUE(directory.isValid());
  const auto path = directory.filePath(QStringLiteral("adaptive.nim"));
  const auto width = std::max(Z3DGpuInfo::instance().max3DTextureSize() + 1u, fullSlots * interior);
  ZImg source(ZImgInfo(width, 8, 4, 2));
  source.fill(0);
  *source.data<uint8_t>(10, 3, 2, 0) = 61;
  *source.data<uint8_t>((smallSlots + 3) * interior + 10, 3, 2, 0) = 197;
  source.save(path, FileFormat::HDF5Img);
  ZImgPack pack(ZImgSource(path, ZImgRegion(), 0, FileFormat::HDF5Img));
  constexpr Z3DPagingCacheBudget budget{fullSlots * edge * edge * edge, 4u * 32 * 32 * 32 * sizeof(glm::uvec4)};
  const std::vector<glm::dvec2> ranges(2, glm::dvec2(0., 255.));
  Z3DImg image(pack, glm::vec3(1.f), ranges, budget);
  ASSERT_TRUE(image.isVolumeDownsampled());
  image.attachVulkanImageBlockUploader(&uploader);
  image.setChannelDisplayRanges(ranges);
  const auto ceiling = image.imageCacheSize();
  const auto otherGeneration = image.pageCacheGeneration(1);
  const auto base = image.posToBlockIDsLevels().front().x;
  const std::vector<uint32_t> narrow{base, base + 1};
  ZBenchTimer timer;
  auto& perf = Z3DPerfCollector::instance();
  const auto checkResident = [&](size_t slots) {
    EXPECT_TRUE(image.hasKnownEmptyBlocks(0));
    EXPECT_FALSE(image.hasKnownEmptyBlocks(1));
    const auto size = image.imageCacheSize(0);
    const auto extent = uploader.imageCacheTexture(image, 0)->extent();
    EXPECT_EQ(glm::uvec3(extent.width, extent.height, extent.depth), size);
    EXPECT_EQ(image.numCachedImages(0), slots);
    EXPECT_EQ(size.x * size.y * size.z, slots * image.imageBlockByteSize());
    EXPECT_EQ(image.pagedSamplingParameters(0), glm::vec4(1.f / glm::vec3(size), 8192.f));
    EXPECT_EQ(image.imageCacheSize(), ceiling);
    EXPECT_EQ(image.imageCacheSize(1), ceiling);
    EXPECT_EQ(image.numCachedImages(1), fullSlots);
    EXPECT_EQ(image.pageCacheGeneration(1), otherGeneration);
  };
  const auto evict = [&] {
    using Manager = ZVulkanResidencyManager;
    return device->residencyManager().reclaimMemory({.requestClass = Manager::ResourceClass::PagedImageCacheR8,
                                                     .force = true,
                                                     .reason = "adaptive_cache_test",
                                                     .scope = Manager::ReclaimScope::RequestedClassOnly});
  };

  EXPECT_FALSE(image.hasKnownEmptyBlocks(0));
  ASSERT_TRUE(image.updateAndUploadPageDirectoryCaches(narrow, 0, {}, timer).filled);
  checkResident(fullSlots);
  ASSERT_EQ(evict().resourcesReleased, 1u);
  EXPECT_FALSE(image.hasKnownEmptyBlocks(0));
  const auto before = perf.immediateStats();
  ASSERT_TRUE(image.updateAndUploadPageDirectoryCaches(narrow, 0, {}, timer).filled);
  EXPECT_EQ(perf.immediateStats().since(before).hostRestores, 1u);
  checkResident(smallSlots);
  ASSERT_EQ(image.pageTableCacheView(0)[1], image.emptyPageTableEntry());

  // Warm two sets of empty pages separately. Their union requires growth
  // without an R8 upload. The draw protects whatever backing the fill left.
  std::vector<uint32_t> wide;
  for (uint32_t x = 2; x <= smallSlots + 1; ++x) {
    wide.push_back(base + x);
  }
  ASSERT_TRUE(image.fillSlicePages(wide, 0, {}, timer).filled);
  wide.push_back(base + smallSlots + 2);
  ASSERT_TRUE(image.fillSlicePages({wide.back()}, 0, {}, timer).filled);
  checkResident(smallSlots);
  const auto fill = image.fillSlicePages(wide, 0, {}, timer);
  ASSERT_TRUE(fill.filled);
  ASSERT_EQ(fill.failedBlockCount, 0u);
  {
    auto protection = device->residencyManager().protectResidentPagedImageCache(image, 0);
    checkResident(fullSlots);
  }
  // Volume discovery omits the known-empty page at base + 1. Its marker
  // must survive the grid change and publication of both nonempty pages.
  const auto beforeRestore = perf.immediateStats();
  ASSERT_TRUE(image.updateAndUploadPageDirectoryCaches({base, base + smallSlots + 3}, 0, {}, timer).filled);
  EXPECT_EQ(perf.immediateStats().since(beforeRestore).hostRestores, 1u);
  const auto table = image.pageTableCacheView(0);
  ASSERT_EQ(table[1], image.emptyPageTableEntry());
  std::vector<std::byte> gpu(table.size_bytes());
  uploader.pageTableTexture(image, 0)->downloadData(gpu.data(), gpu.size());
  EXPECT_TRUE(std::ranges::equal(gpu, std::as_bytes(table)));

  // A later narrow view must not restart the shrink/grow cycle.
  ASSERT_EQ(evict().resourcesReleased, 1u);
  ASSERT_TRUE(image.updateAndUploadPageDirectoryCaches(narrow, 0, {}, timer).filled);
  ASSERT_EQ(evict().resourcesReleased, 1u);
  EXPECT_EQ(image.numCachedImages(0), fullSlots);
}

TEST(ZVulkanImagePagingTest, ResidentRangeEditReplacesTheRestoreSource)
{
  if (!vulkanSmokeEnabled()) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_VULKAN_SMOKE_TEST=1 with a Vulkan ICD to test resident volume uploads";
  }
  auto ownedApplication = makeSmokeTestApplicationIfNeeded();
  absl::FlagSaver flagSaver;
  ASSERT_TRUE(setCommandLineOption("atlas_perf_mode", "light"));
  ZVulkanContext context;
  auto device = context.createDevice();
  ASSERT_NE(device, nullptr);
  auto& residency = device->residencyManager();

  QTemporaryDir directory;
  ASSERT_TRUE(directory.isValid());
  const auto path = directory.filePath(QStringLiteral("resident.tif"));
  ZImg source(ZImgInfo(17, 13, 5)); // A whole R8 channel need not end on a four-byte boundary.
  std::fill_n(source.channelData(0), source.byteNumber(), 37);
  source.save(path, FileFormat::Tiff);
  ZImgPack pack(ZImgSource(path, ZImgRegion(), 0, FileFormat::Tiff));
  std::vector<glm::dvec2> ranges(1, glm::dvec2(0., 255.));
  constexpr uint64_t mib = 1024 * 1024;
  Z3DImg image(pack, glm::vec3(1.f), ranges, {64 * mib, mib});
  ASSERT_FALSE(image.isVolumeDownsampled());
  const auto bind = [&] {
    return residency.denseVolumeTexture(image, 0);
  };
  image.setChannelDisplayRanges(ranges);
  auto* texture = bind();
  ASSERT_NE(texture, nullptr);
  std::weak_ptr<const ZImg> original = image.channelImageShared(0);
  ranges.front().x = 37.;
  image.setChannelDisplayRanges(ranges);
  EXPECT_FALSE(original.expired());
  auto& perf = Z3DPerfCollector::instance();
  const auto before = perf.immediateStats();
  EXPECT_EQ(bind(), texture);
  EXPECT_TRUE(original.expired());
  EXPECT_EQ(bind(), texture);
  const auto transfers = perf.immediateStats().since(before);
  EXPECT_EQ(transfers.submissions, 1u);
  EXPECT_EQ(transfers.uploadBytes, source.byteNumber());

  // Change the CPU view again without binding it. Eviction must restore
  // the last uploaded generation until the new view is actually bound.
  std::weak_ptr<const ZImg> edited = image.channelImageShared(0);
  ranges.front().x = 0.;
  image.setChannelDisplayRanges(ranges);
  using Manager = ZVulkanResidencyManager;
  const auto reclaimed = residency.reclaimMemory({
    .requestClass = Manager::ResourceClass::DenseVolumeTexture,
    .force = true,
    .reason = "resident_range_test",
    .scope = Manager::ReclaimScope::RequestedClassOnly,
  });
  ASSERT_EQ(reclaimed.resourcesReleased, 1u);
  ASSERT_TRUE(residency.ensureResidentIfManaged(texture, "resident_range_restore"));
  EXPECT_FALSE(edited.expired());
  EXPECT_EQ(bind(), texture);
  EXPECT_TRUE(edited.expired());
  EXPECT_EQ(perf.immediateStats().since(before).uploads, 3u);
}

TEST(ZVulkanImagePagingTest, PackedVolumeTracksEveryChannelAcrossEviction)
{
  if (!vulkanSmokeEnabled()) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_VULKAN_SMOKE_TEST=1 to test packed volume residency";
  }
  auto ownedApplication = makeSmokeTestApplicationIfNeeded();
  absl::FlagSaver flags;
  ASSERT_TRUE(setCommandLineOption("atlas_perf_mode", "light"));
  ASSERT_TRUE(setCommandLineOption("atlas_vk_residency_budget_bytes", "0"));
  ASSERT_TRUE(setCommandLineOption("atlas_vk_residency_budget_ratio", "1"));
  ASSERT_TRUE(setCommandLineOption("atlas_vk_residency_budget_reserve_bytes", "0"));
  ZVulkanContext context;
  auto device = context.createDevice();
  ASSERT_NE(device, nullptr);
  using Manager = ZVulkanResidencyManager;
  auto& manager = device->residencyManager();
  auto& perf = Z3DPerfCollector::instance();
  QTemporaryDir directory;
  ASSERT_TRUE(directory.isValid());
  constexpr uint32_t width = 17, height = 9, depth = 5;
  constexpr size_t voxels = width * height * depth;
  bool testedPacked = false;
  for (const uint32_t channels : {2u, 3u, 4u, 5u}) {
    SCOPED_TRACE(channels);
    ZImg source(ZImgInfo(width, height, depth, channels));
    for (uint32_t c = 0; c < channels; ++c) {
      auto* data = source.channelData<uint8_t>(c);
      for (size_t i = 0; i < voxels; ++i) {
        data[i] = static_cast<uint8_t>(i + 31 * c);
      }
    }
    const auto path = directory.filePath(QStringLiteral("packed%1.nim").arg(channels));
    source.save(path, FileFormat::HDF5Img);
    ZImgPack pack(ZImgSource(path, ZImgRegion(), 0, FileFormat::HDF5Img));
    std::vector<glm::dvec2> ranges(channels, glm::dvec2(0., 255.));
    Z3DImg image(pack, glm::vec3(1.f), ranges, {});
    image.setChannelDisplayRanges(ranges);
    ASSERT_FALSE(image.isVolumeDownsampled());
    const bool packed = manager.usesPackedVolume(image);
    ASSERT_TRUE(channels <= 4 || !packed);
    if (!packed) {
      auto* first = manager.denseVolumeTexture(image, 0);
      EXPECT_EQ(first->format(), vk::Format::eR8Unorm);
      EXPECT_NE(first, manager.denseVolumeTexture(image, 1));
      continue;
    }
    testedPacked = true;
    // Four planes of staging hold two alternating two-plane slabs. The
    // final odd-sized plane must reuse the first half after its fence.
    const uint32_t lanes = channels == 2 ? 2u : 4u;
    const size_t planeBytes = width * height * lanes;
    ASSERT_TRUE(setCommandLineOption("atlas_vk_paging_upload_batch_bytes", std::to_string(4 * planeBytes)));
    auto before = perf.immediateStats();
    auto* texture = manager.denseVolumeTexture(image, channels - 1);
    ASSERT_NE(texture, nullptr);
    EXPECT_EQ(texture->format(), lanes == 2 ? vk::Format::eR8G8Unorm : vk::Format::eR8G8B8A8Unorm);
    EXPECT_EQ(manager.denseVolumeTexture(image, 0), texture);
    EXPECT_EQ(perf.immediateStats().since(before).uploads, 3u);
    const auto generation = texture->imageGeneration();
    const bool canUpdate = static_cast<bool>(texture->info().usage & vk::ImageUsageFlagBits::eStorage);
    if (canUpdate) {
      // Only the test waits. Prove the initial upload already started
      // compilation and even the first edit can replace one component.
      device->packedVolumeUpdater().waitForCompilation();
    }
    // Request through a different channel after each edit. The second edit
    // changes the generation tuple without increasing its maximum.
    for (const auto c : {channels - 1, 0u}) {
      ranges[c].y = 128.;
      image.setChannelDisplayRanges(ranges);
      before = perf.immediateStats();
      EXPECT_EQ(manager.denseVolumeTexture(image, channels - 1 - c), texture);
      EXPECT_EQ(perf.immediateStats().since(before).uploadBytes, canUpdate ? voxels : voxels * lanes);
      EXPECT_EQ(texture->imageGeneration(), generation);
    }
    const auto reclaimed = manager.reclaimMemory({.requestClass = Manager::ResourceClass::DenseVolumeTexture,
                                                  .force = true,
                                                  .reason = "packed_volume_test",
                                                  .scope = Manager::ReclaimScope::RequestedClassOnly});
    ASSERT_EQ(reclaimed.resourcesReleased, 1u);
    ASSERT_FALSE(texture->resident());
    before = perf.immediateStats();
    ASSERT_TRUE(manager.ensureResidentIfManaged(texture, "packed_volume_test"));
    EXPECT_GT(texture->imageGeneration(), generation);
    EXPECT_EQ(manager.denseVolumeTexture(image, 0), texture);
    EXPECT_EQ(perf.immediateStats().since(before).uploadBytes, voxels * lanes);

    // A simultaneous change to two components requires a full upload.
    ranges.front().y = ranges.back().y = 255.;
    image.setChannelDisplayRanges(ranges);
    before = perf.immediateStats();
    EXPECT_EQ(manager.denseVolumeTexture(image, 0), texture);
    EXPECT_EQ(perf.immediateStats().since(before).uploadBytes, voxels * lanes);

    // Production textures do not require transfer-source support. Check
    // the same uploads on a readable test texture where supported.
    auto info = texture->info();
    info.usage |= vk::ImageUsageFlagBits::eTransferSrc;
    try {
      (void)context.physicalDevice().getImageFormatProperties(info.format,
                                                              info.imageType,
                                                              info.tiling,
                                                              info.usage,
                                                              info.flags);
    }
    catch (const vk::FormatNotSupportedError&) {
      continue;
    }
    std::vector<const uint8_t*> planes;
    std::vector<uint8_t> expected(voxels * lanes, 0);
    for (uint32_t c = 0; c < channels; ++c) {
      planes.push_back(image.channelImageShared(c)->channelData<uint8_t>(0));
      for (size_t i = 0; i < voxels; ++i) {
        expected[i * lanes + c] = planes.back()[i];
      }
    }
    // Exercise a one-plane minimum, an unaligned RG8 midpoint, both
    // alternating offsets, a short final slab and a single whole upload.
    for (const size_t capacity : {0u, 2u, 3u, 4u, depth}) {
      SCOPED_TRACE(capacity);
      const size_t target = capacity * planeBytes;
      ASSERT_TRUE(setCommandLineOption("atlas_vk_paging_upload_batch_bytes", std::to_string(target)));
      auto probeInfo = info;
      if (capacity == 3u) {
        // Exercise a full replacement even on devices supporting storage images.
        probeInfo.usage &= ~vk::ImageUsageFlagBits::eStorage;
        probeInfo.flags = {};
      }
      auto probe = device->createTexture(probeInfo);
      const size_t previous = device->immediateUploadStagingBufferSize();
      before = perf.immediateStats();
      probe->uploadPackedVolume(planes);
      const auto transfers = perf.immediateStats().since(before);
      EXPECT_EQ(transfers.uploadBytes, expected.size());
      EXPECT_LE(device->immediateUploadStagingBufferSize(), std::max({previous, target, planeBytes}));
      if (capacity == depth) {
        EXPECT_EQ(transfers.uploads, 1u);
      }
      std::vector<uint8_t> actual(expected.size());
      probe->downloadData(actual.data(), actual.size());
      EXPECT_EQ(actual, expected);

      // Change every component in turn. Each readback must retain all earlier
      // edits, the untouched channels and the zero padding of RGB volumes.
      constexpr size_t alignedPlane = (width * height + 3u) & ~size_t{3};
      const auto editTarget = std::to_string(capacity * alignedPlane);
      ASSERT_TRUE(setCommandLineOption("atlas_vk_paging_upload_batch_bytes", editTarget));
      const bool expectCompute = static_cast<bool>(probeInfo.usage & vk::ImageUsageFlagBits::eStorage);
      std::array<std::array<uint8_t, voxels>, 4> edits;
      auto editedPlanes = planes;
      auto editedExpected = expected;
      for (uint32_t c = 0; c < channels; ++c) {
        SCOPED_TRACE(c);
        for (size_t i = 0; i < voxels; ++i) {
          edits[c][i] = static_cast<uint8_t>(255u - planes[c][i]);
          editedExpected[i * lanes + c] = edits[c][i];
        }
        editedPlanes[c] = edits[c].data();
        before = perf.immediateStats();
        probe->uploadPackedVolume(editedPlanes, c);
        EXPECT_EQ(perf.immediateStats().since(before).uploadBytes, expectCompute ? voxels : expected.size());
        EXPECT_EQ(probe->layout(), vk::ImageLayout::eShaderReadOnlyOptimal);
        probe->downloadData(actual.data(), actual.size());
        EXPECT_EQ(actual, editedExpected);
      }
    }
  }
  if (!testedPacked) {
    GTEST_SKIP() << "No tested packed volume format is available";
  }
}

TEST(ZVulkanImagePagingTest, R8UploadsJoinAdjacentBricksWithinEachRowAndSlice)
{
  if (!vulkanSmokeEnabled()) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_VULKAN_SMOKE_TEST=1 with a Vulkan ICD to run the image paging smoke";
  }
  auto ownedApplication = makeSmokeTestApplicationIfNeeded();
  absl::FlagSaver flagSaver;
  ASSERT_TRUE(setCommandLineOption("atlas_perf_mode", "light"));
  ZVulkanContext context;
  auto device = context.createDevice();
  ASSERT_NE(device, nullptr);
  constexpr vk::Extent3D volume{32, 4, 4};
  constexpr vk::Extent3D brick{4, 2, 2};
  constexpr size_t brickBytes = brick.width * brick.height * brick.depth;
  auto info = ZVulkanTexture::CreateInfo::make3D(volume.width, volume.height, volume.depth, vk::Format::eR8Unorm);
  info.usage |= vk::ImageUsageFlagBits::eTransferSrc;
  auto texture = device->createTexture(info);
  ASSERT_NE(texture, nullptr);
  std::vector<uint8_t> pixels(volume.width * volume.height * volume.depth, 0xa5);
  texture->uploadData(pixels.data(), pixels.size(), vk::ImageLayout::eShaderReadOnlyOptimal);

  // A gap separates two runs. The last two bricks advance by one brick in X
  // but change Y and then Z, so both must start a new copy.
  constexpr std::array<vk::Offset3D, 7> origins{
    {{0, 0, 0}, {4, 0, 0}, {8, 0, 0}, {16, 0, 0}, {20, 0, 0}, {24, 2, 0}, {28, 2, 2}}
  };
  std::array<std::array<uint8_t, brickBytes>, origins.size()> data{};
  std::array<ZVulkanTexture::R8BlockUpload, origins.size()> blocks{};
  auto expected = pixels;
  for (size_t i = 0; i < origins.size(); ++i) {
    const auto& pos = origins[i];
    blocks[i] = {pos, data[i]};
    for (size_t j = 0; j < brickBytes; ++j) {
      const size_t x = pos.x + j % brick.width;
      const size_t y = pos.y + j / brick.width % brick.height;
      const size_t z = pos.z + j / (brick.width * brick.height);
      data[i][j] = static_cast<uint8_t>(i * brickBytes + j);
      expected[(z * volume.height + y) * volume.width + x] = data[i][j];
    }
  }
  auto& perf = Z3DPerfCollector::instance();
  const auto before = perf.immediateStats();
  ZVulkanTexture::R8Uploads(*texture).upload(brick, blocks);
  const auto transfers = perf.immediateStats().since(before);
  EXPECT_EQ(transfers.submissions, 1u);
  EXPECT_EQ(transfers.uploads, 1u);
  EXPECT_EQ(transfers.uploadRegions, 4u);
  EXPECT_EQ(transfers.uploadBytes, blocks.size() * brickBytes);
  texture->downloadData(pixels.data(), pixels.size());
  EXPECT_EQ(pixels, expected);

  // Pack past the end of the staging buffer, changing each destination
  // on every pass. The last writes must survive wrapping to offset zero.
  const auto capacity = device->immediateUploadStagingBufferSize();
  ASSERT_EQ(capacity, pixels.size());
  {
    ZVulkanTexture::R8Uploads uploads(*texture);
    for (size_t i = 0; i < capacity / brickBytes + 2; ++i) {
      const size_t index = i % 2;
      ++data[index][0];
      uploads.upload(brick, std::span(blocks).subspan(index, 1));
    }
    ++data[2][0];
    uploads.upload(brick, std::span(blocks).subspan(2));
  }
  for (size_t i = 0; i < 3; ++i) {
    expected[i * brick.width] = data[i][0];
  }
  texture->downloadData(pixels.data(), pixels.size());
  EXPECT_EQ(pixels, expected);

  // A full-buffer transfer must wait before the next pack can reuse it.
  {
    ZVulkanTexture::R8Uploads uploads(*texture);
    const ZVulkanTexture::R8BlockUpload whole{
      {0, 0, 0},
      expected
    };
    uploads.upload(volume, std::span(&whole, 1));
    ++expected.back();
    uploads.upload(volume, std::span(&whole, 1));
  }
  EXPECT_EQ(device->immediateUploadStagingBufferSize(), capacity);
  texture->downloadData(pixels.data(), pixels.size());
  EXPECT_EQ(pixels, expected);

  // The second upload cannot start immediately after an odd-sized first copy.
  {
    ZVulkanTexture::R8Uploads uploads(*texture);
    constexpr std::array<uint8_t, 3> odd{31, 32, 33};
    for (int32_t x : {0, 3}) {
      const ZVulkanTexture::R8BlockUpload block{
        {x, 0, 0},
        odd
      };
      uploads.upload({3, 1, 1}, std::span(&block, 1));
      std::copy(odd.begin(), odd.end(), expected.begin() + x);
    }
  }
  texture->downloadData(pixels.data(), pixels.size());
  EXPECT_EQ(pixels, expected);
}

TEST(ZVulkanImagePagingTest, BatchesPreserveBrickOrderAcrossEmptyPagesAndEviction)
{
  if (!vulkanSmokeEnabled()) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_VULKAN_SMOKE_TEST=1 with a Vulkan ICD to run the image paging smoke";
  }
  auto ownedApplication = makeSmokeTestApplicationIfNeeded();
  absl::FlagSaver flagSaver;
  constexpr uint32_t edge = 64;
  constexpr size_t brickBytes = edge * edge * edge;
  ASSERT_TRUE(setCommandLineOption("atlas_perf_mode", "light"));
  ASSERT_TRUE(setCommandLineOption("atlas_image_block_size", std::to_string(edge)));
  ASSERT_TRUE(setCommandLineOption("atlas_vk_paging_upload_batch_bytes", std::to_string(2 * brickBytes)));
  ASSERT_TRUE(setCommandLineOption("atlas_vk_partial_page_table", "true"));
  ASSERT_TRUE(setCommandLineOption("atlas_3d_preview_max_dimension", "512"));
  ZVulkanContext context;
  auto device = context.createDevice();
  ASSERT_NE(device, nullptr);
  ZVulkanPagedImageBlockUploader uploader(*device, /*allowMetadataReadback=*/true);

  // Each brick has a unique marker away from the two-texel halo. Leave a
  // hole inside the first batch and request the other bricks out of order.
  constexpr std::array<uint32_t, 6> order{4, 2, 5, 0, 1, 3};
  constexpr uint32_t empty = 2;
  constexpr size_t uploads = order.size() - 1;
  QTemporaryDir directory;
  ASSERT_TRUE(directory.isValid());
  const auto path = directory.filePath(QStringLiteral("markers.tif"));
  constexpr uint32_t halo = 2;
  constexpr uint32_t interior = edge - 2 * halo;
  constexpr uint32_t tableEdge = 32;
  constexpr size_t tableBlockBytes = tableEdge * tableEdge * tableEdge * sizeof(glm::uvec4);
  const glm::uvec3 marker(10, 3, 2);
  // Three logical page-table blocks compete for two physical blocks.
  const auto width = std::max(Z3DGpuInfo::instance().max3DTextureSize() + 1u, (2 * tableEdge + 1) * interior);
  ZImg source(ZImgInfo(width, 32, 8));
  source.fill(0);
  for (uint32_t x = 0; x <= 13; ++x) {
    if (x != empty) {
      *source.data<uint8_t>(x * interior + marker.x, marker.y, marker.z) = static_cast<uint8_t>(17 + x);
    }
  }
  for (uint32_t x = tableEdge; x < tableEdge + order.size(); ++x) {
    *source.data<uint8_t>(x * interior + marker.x, marker.y, marker.z) = static_cast<uint8_t>(17 + x);
  }
  source.save(path, FileFormat::Tiff);
  ZImgPack pack(ZImgSource(path, ZImgRegion(), 0, FileFormat::Tiff));
  constexpr Z3DPagingCacheBudget budget{order.size() * brickBytes, 2 * tableBlockBytes};
  const std::vector<glm::dvec2> ranges{
    {0., 255.}
  };
  Z3DImg image(pack, glm::vec3(1.f), ranges, budget);
  ASSERT_TRUE(image.isVolumeDownsampled());
  ASSERT_EQ(image.imageCacheSize(), glm::uvec3(order.size() * edge, edge, edge));
  ASSERT_EQ(image.pageTableBlockSize(), glm::uvec3(tableEdge));
  ASSERT_EQ(image.pageTableCacheSize(), glm::uvec3(2 * tableEdge, tableEdge, tableEdge));
  image.attachVulkanImageBlockUploader(&uploader);
  image.setChannelDisplayRanges(ranges);
  std::vector<uint32_t> ids;
  for (uint32_t x : order) {
    ids.push_back(image.posToBlockIDsLevels().front().x + x);
  }

  const auto markerOffset = [&](uint32_t originX) {
    const auto pos = marker + halo;
    return (pos.z * edge + pos.y) * image.imageCacheSize().x + originX + pos.x;
  };
  auto& perf = Z3DPerfCollector::instance();
  const auto verifyMetadata = [&]() {
    // A lookup must not silently repair an incomplete publication before readback.
    const auto beforeBind = perf.immediateStats();
    const auto compare = [](ZVulkanTexture* texture, std::span<const glm::uvec4> cpu) {
      ASSERT_NE(texture, nullptr);
      std::vector<std::byte> actual(cpu.size_bytes());
      texture->downloadData(actual.data(), actual.size());
      EXPECT_TRUE(std::ranges::equal(actual, std::as_bytes(cpu)));
    };
    compare(uploader.pageDirectoryTexture(image, 0), image.pageDirectoryView(0));
    compare(uploader.pageTableTexture(image, 0), image.pageTableCacheView(0));
    EXPECT_EQ(perf.immediateStats().since(beforeBind).uploads, 0u);
  };
  const auto verify = [&](size_t expectedHostHits) {
    // Poison unused storage on both creation and recreation. Each mapped slot
    // must overwrite the full brick, including zero voxels and padding.
    auto* texture = uploader.imageCacheTexture(image, 0);
    ASSERT_NE(texture, nullptr);
    ASSERT_EQ(texture->layout(), vk::ImageLayout::eShaderReadOnlyOptimal);
    constexpr uint8_t poison = 0xa5;
    std::vector<uint8_t> pixels(order.size() * brickBytes, poison);
    texture->uploadData(pixels.data(), pixels.size(), vk::ImageLayout::eShaderReadOnlyOptimal);
    const auto generation = image.pageCacheGeneration(0);
    ZBenchTimer timer;
    const auto before = perf.immediateStats();
    const auto fill = image.updateAndUploadPageDirectoryCaches(ids, 0, {}, timer);
    const auto transfers = perf.immediateStats().since(before);
    ASSERT_TRUE(fill.filled);
    ASSERT_EQ(fill.failedBlockCount, 0u);
    EXPECT_GT(image.pageCacheGeneration(0), generation);
    const auto table = image.pageTableCacheView(0);
    const auto directoryView = image.pageDirectoryView(0);
    // Five R8 bricks in groups of 2, 2 and 1, plus both full metadata textures.
    EXPECT_EQ(transfers.hostRestores, expectedHostHits);
    EXPECT_EQ(transfers.submissions, 3u + 2u);
    EXPECT_EQ(transfers.uploads, 3u + 2u);
    EXPECT_EQ(transfers.uploadRegions, 3u + 2u);
    EXPECT_EQ(transfers.uploadBytes, uploads * brickBytes + table.size_bytes() + directoryView.size_bytes());
    EXPECT_EQ(directoryView.front().w, order.size() + 1u);
    EXPECT_EQ(table[empty], image.emptyPageTableEntry());

    std::vector<uint8_t> expected(order.size() * brickBytes);
    uint32_t slot = 0;
    for (uint32_t x : order) {
      if (x == empty) {
        continue;
      }
      EXPECT_EQ(table[x], glm::uvec4(slot * edge, 0, 0, 1));
      expected[markerOffset(slot * edge)] = static_cast<uint8_t>(17 + x);
      ++slot;
    }
    ASSERT_EQ(slot, uploads);
    // The empty page must leave the last physical slot untouched.
    for (size_t offset = uploads * edge; offset < expected.size(); offset += image.imageCacheSize().x) {
      std::fill_n(expected.data() + offset, edge, poison);
    }
    texture->downloadData(pixels.data(), pixels.size());
    EXPECT_EQ(pixels, expected);
    verifyMetadata();
  };
  ASSERT_NO_FATAL_FAILURE(verify(0));

  using Manager = ZVulkanResidencyManager;
  const Manager::ReclaimRequest reclaim{
    .requestClass = Manager::ResourceClass::PagedImageCacheR8,
    .force = true,
    .reason = "paging_batch_test",
    .scope = Manager::ReclaimScope::RequestedClassOnly,
  };
  auto& residency = device->residencyManager();
  const auto first = residency.pagingMemoryStats();
  EXPECT_EQ(first.shadowBlocks, uploads);
  EXPECT_EQ(first.shadowBytes, uploads * brickBytes);
  EXPECT_GT(first.gpuImageCacheBytes, 0u);
  EXPECT_GT(first.gpuMetadataBytes, 0u);
  EXPECT_GE(first.gpuResidentBytes, first.gpuImageCacheBytes + first.gpuMetadataBytes);
  EXPECT_GE(first.gpuImmediateUploadBytes, 2u * brickBytes);
  {
    auto protection = residency.protectResidentPagedImageCache(image, 0);
    EXPECT_EQ(residency.reclaimMemory(reclaim).resourcesReleased, 0u);
  }
  ASSERT_EQ(residency.reclaimMemory(reclaim).resourcesReleased, 1u);
  const auto evicted = residency.pagingMemoryStats();
  EXPECT_EQ(evicted.gpuImageCacheBytes, 0u);
  EXPECT_EQ(evicted.shadowBytes, first.shadowBytes);
  ASSERT_NO_FATAL_FAILURE(verify(uploads));

  // Pan to a disjoint view, replacing every GPU slot. The previous view
  // still exists in host shadows. Brick 12 has never been requested.
  const auto base = image.posToBlockIDsLevels().front().x;
  ZBenchTimer timer;
  const auto directoryBytes = image.pageDirectoryView(0).size_bytes();
  const std::vector<uint32_t> away{base + 6, base + 7, base + 8, base + 9, base + 10, base + 11};
  ASSERT_TRUE(setCommandLineOption("atlas_vk_paging_upload_batch_bytes", std::to_string(away.size() * brickBytes)));
  const auto beforePan = perf.immediateStats();
  ASSERT_TRUE(image.updateAndUploadPageDirectoryCaches(away, 0, {}, timer).filled);
  const auto pan = perf.immediateStats().since(beforePan);
  ASSERT_TRUE(setCommandLineOption("atlas_vk_paging_upload_batch_bytes", std::to_string(2 * brickBytes)));
  // The LRU wraps from slot 5 to 0. All six destinations form one X run.
  EXPECT_EQ(pan.submissions, 1u + 2u);
  EXPECT_EQ(pan.uploadRegions, 1u + 2u);
  // Old entries 0–5 and new entries 6–11 fit in one 12-texel box.
  EXPECT_EQ(pan.uploadBytes, away.size() * brickBytes + directoryBytes + 12u * sizeof(glm::uvec4));
  verifyMetadata();
  const auto panned = residency.pagingMemoryStats();
  EXPECT_EQ(panned.shadowBlocks, uploads + away.size());
  EXPECT_EQ(panned.shadowBytes, (uploads + away.size()) * brickBytes);
  const std::vector<uint32_t> back{base + 4, base + 5, base, base + 12};
  const auto table = image.pageTableCacheView(0);
  std::vector<uint8_t> pixels(order.size() * brickBytes);
  uploader.imageCacheTexture(image, 0)->downloadData(pixels.data(), pixels.size());
  for (size_t i = 0; i < away.size(); ++i) {
    const auto x = away[i] - base;
    const auto slot = (uploads + i) % order.size();
    ASSERT_EQ(table[x], glm::uvec4(slot * edge, 0, 0, 1));
    EXPECT_EQ(pixels[markerOffset(table[x].x)], 17u + x);
  }
  for (auto id : back) {
    ASSERT_EQ(table[id - base].w, 0u);
  }

  struct CancelOnRead final : ZImgReadStatsSink
  {
    folly::CancellationSource source;
    void onImgRegionBlockResolved(const ZImgReadStatsContext&, ZImgRegionBlockSource, size_t, bool) override
    {
      source.requestCancellation();
    }
  };
  const auto cancelOnRead = [&](const std::vector<uint32_t>& requests) {
    CancelOnRead cancel;
    image.setReadStatsSink(&cancel);
    auto clearSink = folly::makeGuard([&]() {
      image.setReadStatsSink(nullptr);
    });
    const auto token = cancel.source.getToken();
    ASSERT_THROW((void)image.updateAndUploadPageDirectoryCaches(requests, 0, token, timer), ZCancellationException);
    ASSERT_TRUE(token.isCancellationRequested());
  };

  // Cancelling a source-only miss in a mapped table leaves no changes to
  // publish. Verify both the CPU state and the next GPU binding.
  const auto generation = image.pageCacheGeneration(0);
  {
    const auto dir = image.pageDirectoryView(0);
    const std::vector<glm::uvec4> oldDirectory(dir.begin(), dir.end());
    const std::vector<glm::uvec4> oldTable(table.begin(), table.end());
    const auto before = perf.immediateStats();
    ASSERT_NO_FATAL_FAILURE(cancelOnRead({base + 12}));
    EXPECT_EQ(image.pageCacheGeneration(0), generation);
    EXPECT_TRUE(std::ranges::equal(oldDirectory, image.pageDirectoryView(0)));
    EXPECT_TRUE(std::ranges::equal(oldTable, image.pageTableCacheView(0)));
    EXPECT_EQ(perf.immediateStats().since(before).uploads, 0u);
    verifyMetadata();
  }

  // Two shadows fit in the first batch. Cancel while the third waits for
  // the only source read, before that read can enqueue its result.
  const auto beforeCancel = perf.immediateStats();
  ASSERT_NO_FATAL_FAILURE(cancelOnRead(back));
  const auto interrupted = perf.immediateStats().since(beforeCancel);
  EXPECT_EQ(interrupted.submissions, 1u);
  EXPECT_EQ(interrupted.uploadRegions, 2u);
  EXPECT_EQ(interrupted.uploadBytes, 2u * brickBytes);
  EXPECT_EQ(table[4].w, 1u);
  EXPECT_EQ(table[5].w, 1u);
  EXPECT_EQ(table[0].w, 0u);
  EXPECT_EQ(table[12].w, 0u);

  // A second cancellation with no progress must preserve the pending update.
  const auto interruptedGeneration = image.pageCacheGeneration(0);
  EXPECT_GT(interruptedGeneration, generation);
  ASSERT_NO_FATAL_FAILURE(cancelOnRead({base + 12}));
  EXPECT_EQ(image.pageCacheGeneration(0), interruptedGeneration);
  EXPECT_EQ(perf.immediateStats().since(beforeCancel).submissions, 1u);

  // Publish the reserved range 0–12, including displaced mappings, exactly once.
  for (unsigned expectedUploads : {2u, 0u}) {
    const auto beforeBind = perf.immediateStats();
    ASSERT_NE(uploader.pageDirectoryTexture(image, 0), nullptr);
    ASSERT_NE(uploader.pageTableTexture(image, 0), nullptr);
    const auto refresh = perf.immediateStats().since(beforeBind);
    EXPECT_EQ(refresh.uploads, expectedUploads);
    EXPECT_EQ(refresh.uploadBytes, expectedUploads ? directoryBytes + 13u * sizeof(glm::uvec4) : 0u);
  }
  verifyMetadata();

  // Retry the same view. Only the remaining shadow and one new source
  // brick need copying, together in one batch. Check actual GPU contents.
  const auto beforeRetry = perf.immediateStats();
  ASSERT_TRUE(image.updateAndUploadPageDirectoryCaches(back, 0, {}, timer).filled);
  const auto retry = perf.immediateStats().since(beforeRetry);
  EXPECT_EQ(retry.hostRestores, 1u);
  EXPECT_EQ(retry.submissions, 1u + 2u);
  EXPECT_EQ(retry.uploadRegions, 1u + 2u);
  EXPECT_EQ(retry.uploadBytes, 2u * brickBytes + directoryBytes + 13u * sizeof(glm::uvec4));
  verifyMetadata();
  uploader.imageCacheTexture(image, 0)->downloadData(pixels.data(), pixels.size());
  for (auto id : back) {
    const auto x = id - base;
    ASSERT_EQ(table[x].w, 1u);
    const size_t offset = markerOffset(table[x].x);
    ASSERT_LT(offset, pixels.size());
    EXPECT_EQ(pixels[offset], 17u + x);
  }

  // The broker only evicts metadata on the render thread. This isolated device
  // has no render executor, so release the idle backing directly as eviction
  // would. Losing the backing invalidates the pending regional update.
  auto* directoryTexture = uploader.pageDirectoryTexture(image, 0);
  auto* tableTexture = uploader.pageTableTexture(image, 0);
  ASSERT_NE(directoryTexture, nullptr);
  ASSERT_NE(tableTexture, nullptr);
  ASSERT_NO_FATAL_FAILURE(cancelOnRead({base + 3, base + 6, base + tableEdge}));
  ASSERT_EQ(table[3].w, 1u);
  ASSERT_EQ(table[6].w, 1u);
  directoryTexture->releaseDeviceResources();
  tableTexture->releaseDeviceResources();
  ASSERT_FALSE(directoryTexture->resident());
  ASSERT_FALSE(tableTexture->resident());
  // Simulate an interruption after recreation but before copying the table.
  // A resident allocation alone must never qualify for a partial update.
  tableTexture->recreateDeviceResources();
  const auto beforeRestore = perf.immediateStats();
  ASSERT_TRUE(image.updateAndUploadPageDirectoryCaches({base + 1}, 0, {}, timer).filled);
  const auto restore = perf.immediateStats().since(beforeRestore);
  EXPECT_EQ(restore.uploadBytes, brickBytes + directoryBytes + table.size_bytes());
  verifyMetadata();

  // A direct bind must also recover uninitialized backing at the same generation.
  directoryTexture->releaseDeviceResources();
  tableTexture->releaseDeviceResources();
  directoryTexture->recreateDeviceResources();
  tableTexture->recreateDeviceResources();
  const auto beforeRebind = perf.immediateStats();
  EXPECT_EQ(uploader.pageDirectoryTexture(image, 0), directoryTexture);
  EXPECT_EQ(uploader.pageTableTexture(image, 0), tableTexture);
  EXPECT_EQ(perf.immediateStats().since(beforeRebind).uploadBytes, directoryBytes + table.size_bytes());
  verifyMetadata();

  // A brick in the second table block displaces an image slot in the first.
  // Both disjoint entries must reach the GPU in one page-table submission.
  const auto beforeCross = perf.immediateStats();
  ASSERT_TRUE(image.updateAndUploadPageDirectoryCaches({base + tableEdge}, 0, {}, timer).filled);
  const auto cross = perf.immediateStats().since(beforeCross);
  EXPECT_EQ(cross.submissions, 3u);
  EXPECT_EQ(cross.uploadRegions, 4u);
  EXPECT_EQ(cross.uploadBytes, brickBytes + directoryBytes + 2u * sizeof(glm::uvec4));
  verifyMetadata();

  // Two interrupted shadow batches displace 0, 12, 3 and 6. A fill before
  // binding must publish their union with its own changes in one table copy.
  const auto beforeMerge = perf.immediateStats();
  ASSERT_NO_FATAL_FAILURE(cancelOnRead({base + 4, base + 5, base + tableEdge + 1}));
  ASSERT_NO_FATAL_FAILURE(cancelOnRead({base + 7, base + 8, base + tableEdge + 3}));
  EXPECT_EQ(perf.immediateStats().since(beforeMerge).uploadBytes, 4u * brickBytes);
  ASSERT_TRUE(image.updateAndUploadPageDirectoryCaches({base + tableEdge + 2}, 0, {}, timer).filled);
  const auto merged = perf.immediateStats().since(beforeMerge);
  EXPECT_EQ(merged.submissions, 3u + 2u);
  EXPECT_EQ(merged.uploadRegions, 3u + 1u + 2u);
  EXPECT_EQ(merged.uploadBytes, 5u * brickBytes + directoryBytes + (13u + 3u) * sizeof(glm::uvec4));
  verifyMetadata();

  // Reusing the first physical block for an empty page must clear all of
  // its old entries, including the known-empty marker outside the new box.
  ASSERT_EQ(table[empty], image.emptyPageTableEntry());
  const auto beforeReplace = perf.immediateStats();
  const auto replace = image.updateAndUploadPageDirectoryCaches({base + 2 * tableEdge}, 0, {}, timer);
  ASSERT_TRUE(replace.filled);
  EXPECT_TRUE(replace.evictedPageTable);
  EXPECT_EQ(table[empty], glm::uvec4(0u));
  EXPECT_EQ(perf.immediateStats().since(beforeReplace).uploadBytes, directoryBytes + tableBlockBytes);
  verifyMetadata();

  // The first table is now unmapped. Its requests must retain their turn
  // even though the six later IDs from the second table could fill the cache.
  std::vector<uint32_t> demand{base, base + 1, base + 3, base + 4, base + 5, base + 6, base + 7};
  for (uint32_t x = 0; x < order.size(); ++x) {
    demand.push_back(base + tableEdge + x);
  }
  const auto round = static_cast<uint32_t>(demand.size()); // Wrap to the first window.
  std::ranges::reverse(demand);
  volume_refinement::prioritizeBlockIds(demand, image.numCachedImages(0), round);
  // Explicit full publication must override eligibility for a partial update.
  ASSERT_TRUE(setCommandLineOption("atlas_vk_partial_page_table", "false"));
  const auto beforeFull = perf.immediateStats();
  const auto partial = image.updateAndUploadPageDirectoryCaches(demand, 0, {}, timer, round);
  const auto full = perf.immediateStats().since(beforeFull);
  EXPECT_EQ(full.submissions, 3u + 2u);
  EXPECT_EQ(full.uploadRegions, 3u + 2u);
  EXPECT_EQ(full.uploadBytes, order.size() * brickBytes + directoryBytes + table.size_bytes());
  EXPECT_FALSE(partial.filled);
  EXPECT_EQ(partial.failedBlockCount, 0u);
  EXPECT_EQ(image.pageDirectoryView(0).front().w, order.size() + 1u);
  verifyMetadata();

  // A display-range reset clears mappings outside the deferred boxes. The
  // original textures are still resident, but the generation gap requires a full copy.
  ASSERT_TRUE(setCommandLineOption("atlas_vk_partial_page_table", "true"));
  const auto beforeGap = perf.immediateStats();
  const auto publishedGeneration = image.pageCacheGeneration(0);
  ASSERT_NO_FATAL_FAILURE(cancelOnRead({base + 8, base + 9, base + tableEdge + 4}));
  ASSERT_EQ(perf.immediateStats().since(beforeGap).uploadBytes, 2u * brickBytes);
  const auto deferredGeneration = image.pageCacheGeneration(0);
  ASSERT_GT(deferredGeneration, publishedGeneration);
  image.setChannelDisplayRanges({
    {0., 128.}
  });
  ASSERT_GT(image.pageCacheGeneration(0), deferredGeneration);
  ASSERT_TRUE(directoryTexture->resident());
  ASSERT_TRUE(tableTexture->resident());
  const auto beforeResetBind = perf.immediateStats();
  EXPECT_EQ(uploader.pageDirectoryTexture(image, 0), directoryTexture);
  EXPECT_EQ(uploader.pageTableTexture(image, 0), tableTexture);
  EXPECT_EQ(perf.immediateStats().since(beforeResetBind).uploadBytes,
            directoryBytes + image.pageTableCacheView(0).size_bytes());
  verifyMetadata();

  // Five host hits span two full batches and a tail. Request a fresh brick
  // first and cancel from its reader. Only a complete prefix of host batches
  // can be visible, regardless of whether the reader beats the second batch.
  image.setChannelDisplayRanges(ranges);
  ASSERT_TRUE(image.updateAndUploadPageDirectoryCaches(ids, 0, {}, timer).filled);
  ASSERT_TRUE(image.updateAndUploadPageDirectoryCaches(away, 0, {}, timer).filled);
  const std::vector<uint32_t> mixed{base + 13, base + 4, base + 5, base, base + 1, base + 3};
  const auto beforeMixed = perf.immediateStats();
  ASSERT_NO_FATAL_FAILURE(cancelOnRead(mixed));
  const auto cancelled = perf.immediateStats().since(beforeMixed);
  ASSERT_TRUE(cancelled.hostRestores == 2u || cancelled.hostRestores == 4u);
  EXPECT_EQ(cancelled.uploadBytes, cancelled.hostRestores * brickBytes);
  const auto mixedTable = image.pageTableCacheView(0);
  EXPECT_EQ(mixedTable[13].w, 0u);
  for (size_t i = 1; i < mixed.size(); ++i) {
    EXPECT_EQ(mixedTable[mixed[i] - base].w, i <= cancelled.hostRestores ? 1u : 0u);
  }

  ASSERT_TRUE(image.updateAndUploadPageDirectoryCaches(mixed, 0, {}, timer).filled);
  EXPECT_EQ(perf.immediateStats().since(beforeMixed).hostRestores, 5u);
  verifyMetadata();
  uploader.imageCacheTexture(image, 0)->downloadData(pixels.data(), pixels.size());
  for (auto id : mixed) {
    const auto x = id - base;
    ASSERT_EQ(mixedTable[x].w, 1u);
    const auto offset = markerOffset(mixedTable[x].x);
    ASSERT_LT(offset, pixels.size());
    EXPECT_EQ(pixels[offset], 17u + x);
  }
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

  // A full-arena PageData range can violate the dynamic binding bounds even
  // when the shader reads the correct pixels from its much smaller slice.
  ASSERT_TRUE(setCommandLineOption("atlas_debug_vulkan", "true"));
  ScopedLogCapture invalidRange("VUID-vkCmdBindDescriptorSets-pDescriptorSets-01979");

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
  EXPECT_EQ(invalidRange.count(), 0u);
  const QImage pixels(output);
  ASSERT_EQ(pixels.size(), QSize(421, 421));
  EXPECT_NEAR(pixels.pixelColor(210, 210).red(), 100, 1);
}

double expectedDvrOpacity(double alpha, double rate)
{
  if (absl::GetFlag(FLAGS_atlas_volume_rendering_linear_dvr_opacity)) {
    return std::min(alpha / rate, 1.);
  }
  return 1. - std::pow(1. - alpha, 1. / rate);
}

// At roughly half the normal voxel frequency, the only contributing samples
// are a translucent red plane (48) and an opaque blue exit face (120).
// Scaling blue past full opacity must not give it extra weight over red.
void checkLowRateDvr(Z3DRenderingEngine& engine,
                     size_t id,
                     const json::object& state,
                     const QString& output,
                     float rate,
                     bool reverse)
{
  auto dvr = state;
  const glm::col4 clear(0, 0, 0, 0), red(255, 0, 0, 64), blue(0, 0, 255, 255);
  Z3DTransferFunctionParameter transfer(QStringLiteral("Transfer Function 1"));
  transfer.get().setKeys({ZColorMapKey(0., clear),
                          ZColorMapKey(0.1, clear),
                          ZColorMapKey(0.15, red),
                          ZColorMapKey(0.25, red),
                          ZColorMapKey(0.4, blue),
                          ZColorMapKey(1., blue)});
  dvr["Compositing StringIntOption"] = "Direct Volume Rendering";
  dvr["Sampling Rate Float"] = rate;
  dvr["Transfer Function 1 3DTransferFunction"] = transfer.jsonValue();
  engine.read(id, dvr);
  ASSERT_TRUE(engine.takeFixedSizeScreenShot(output, 65, 65));
  const QImage frame(output);
  ASSERT_EQ(frame.size(), QSize(65, 65));
  const auto color = frame.pixelColor(32, 32);
  const double expectedRed = reverse ? 0. : 255. * expectedDvrOpacity(64. / 255., rate);
  EXPECT_NEAR(color.red(), expectedRed, 2);
  EXPECT_NEAR(color.green(), 0, 1);
  EXPECT_NEAR(color.blue(), 255.f - expectedRed, 2);
  EXPECT_NEAR(color.alpha(), 255, 1);
  engine.read(id, state);
}

struct PagedEndpointCapture
{
  QImage forward;
  QImage reverse;
  bool hasBlockIdTarget = false;
};

void runPagedEndpointSmoke(RenderBackend backend, /*nullable*/ PagedEndpointCapture* capture = nullptr)
{
  auto ownedApplication = makeSmokeTestApplicationIfNeeded(backend);
  absl::FlagSaver flagSaver;
  absl::SetFlag(&FLAGS_atlas_default_render_backend, backend);
  if (backend == RenderBackend::OpenGL) {
    ASSERT_TRUE(setCommandLineOption("atlas_enable_benchmark_screen_space_sufficiency_audit", "true"));
  }
  ASSERT_TRUE(setCommandLineOption("atlas_volume_rendering_analytic_ray_setup", "true"));
  ASSERT_TRUE(setCommandLineOption("atlas_image_block_size", "128"));
  ASSERT_TRUE(setCommandLineOption("atlas_volume_rendering_maximum_round", "100"));
  ASSERT_TRUE(setCommandLineOption("atlas_perf_mode", "light"));
  ASSERT_TRUE(setCommandLineOption("atlas_log_3d_paging_frame_stats", "true"));

  // The first 32 bricks fill the discovery pass. Only the sample at t = 1
  // enters the 33rd brick. Its faint predecessor is in the previous brick.
  constexpr int width = 32 * (128 - 4) + 1;
  QTemporaryDir directory;
  ASSERT_TRUE(directory.isValid());
  const QString path = directory.filePath(QStringLiteral("endpoint.tif"));
  ZImg volume(ZImgInfo(width, 32, 32));
  volume.fill(1);
  for (size_t z = 0; z < volume.depth(); ++z) {
    for (size_t y = 0; y < volume.height(); ++y) {
      std::fill_n(volume.data<uint8_t>(width - 3, y, z), 2, 48);
      *volume.data<uint8_t>(width - 1, y, z) = 240;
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
  ASSERT_EQ(static_cast<RenderBackend>(engine.globalParas().renderBackend.associatedData()), backend);
  constexpr int size = 65;
  engine.setOutputSize(glm::uvec2(size));
  engine.globalParas().setDevicePixelRatio(1.f);
  engine.globalParas().transparencyMethod.select(QStringLiteral("Weighted Average"));
  json::object state;
  engine.write(id, state);
  state["Bound Box StringIntOption"] = "No Bound Box";
  state["Full Resolution Rendering Bool"] = true;
  state["Compositing StringIntOption"] = "MIP Opaque";
  constexpr float rate = 2048.f / width;
  state["Sampling Rate Float"] = rate;
  state["Channel 1 Display Range DoubleSpan"] = json::array{0., 255.};
  engine.read(id, state);

  // Reverse the camera after the cold render so the same face is sampled
  // first. The image face lies halfway between intensity 240 and the zero halo.
  for (const bool reverse : {false, true}) {
    SCOPED_TRACE(reverse);
    auto camera = engine.camera().get();
    camera.setProjectionType(Z3DCamera::ProjectionType::Orthographic);
    camera.setCamera({reverse ? width + 200.f : -200.f, 16.f, 16.f},
                     {reverse ? width - 16.f : 16.f, 16.f, 16.f},
                     {0.f, 0.f, 1.f});
    camera.setFrustum(glm::radians(5.f), 1.f, 1.f, 5000.f);
    engine.camera().set(camera);
    const QString output = directory.filePath(reverse ? QStringLiteral("first.png") : QStringLiteral("last.png"));
    const ScopedLogCapture allBricks(" blocks=33 page_directory=", absl::LogSeverity::kInfo);
    ASSERT_TRUE(engine.takeFixedSizeScreenShot(output, size, size));
    if (!reverse) {
      EXPECT_EQ(allBricks.count(), 1u);
      if (backend == RenderBackend::OpenGL) {
        // The far endpoint resumes with the previous color and depth still bound.
        EXPECT_EQ(engine.globalParas()
                    .scratchPool()
                    .scratchLiveCounts(backend, ScratchImageUsage::RaycastAccumulator)
                    .residentSlots,
                  2u);
      }
    }
    const QImage pixels(output);
    ASSERT_EQ(pixels.size(), QSize(size, size));
    EXPECT_NEAR(pixels.pixelColor(size / 2, size / 2).red(), 120, 1);
    if (!reverse && !capture) {
      // Keep the rays fixed but invalidate all converted bricks. The first
      // request list covers just 32 bricks. Replaying it must still upload
      // the new values and resume to discover the bright 33rd brick.
      auto edited = state;
      edited["Channel 1 Display Range DoubleSpan"] = json::array{0., 128.};
      engine.read(id, edited);
      ASSERT_TRUE(engine.takeFixedSizeScreenShot(output, size, size));
      EXPECT_EQ(allBricks.count(), 2u);
      EXPECT_NEAR(QImage(output).pixelColor(size / 2, size / 2).red(), 128, 1);
      engine.read(id, state);
    }
    if (capture) {
      (reverse ? capture->reverse : capture->forward) = pixels;
    } else {
      // Only the endpoint contributes. In the forward view the final brick
      // has just one sample, which must be composited before returning.
      Z3DTransferFunctionParameter red(QStringLiteral("Transfer Function 1"));
      red.get().setKeys({ZColorMapKey(0., glm::col4(0, 0, 0, 0)),
                         ZColorMapKey(0.25, glm::col4(0, 0, 0, 0)),
                         ZColorMapKey(0.4, glm::col4(255, 0, 0, 255)),
                         ZColorMapKey(1., glm::col4(255, 0, 0, 255))});
      auto dvr = state;
      dvr["Compositing StringIntOption"] = "Direct Volume Rendering";
      dvr["Transfer Function 1 3DTransferFunction"] = red.jsonValue();
      engine.read(id, dvr);
      ASSERT_TRUE(engine.takeFixedSizeScreenShot(output, size, size));
      const auto color = QImage(output).pixelColor(size / 2, size / 2);
      EXPECT_NEAR(color.red(), 255, 1);
      EXPECT_NEAR(color.green(), 0, 1);
      EXPECT_NEAR(color.blue(), 0, 1);
      checkLowRateDvr(engine, id, state, output, rate, reverse);
    }
  }
  if (backend == RenderBackend::OpenGL) {
    // A wide view selects the resident preview. Force the same preview
    // close up, where its voxels are too large for the screen pixels.
    for (const bool refine : {true, false}) {
      SCOPED_TRACE(refine);
      state["Full Resolution Rendering Bool"] = refine;
      engine.read(id, state);
      auto camera = engine.camera().get();
      camera.setCamera({width / 2.f, 16.f, -2048.f}, {width / 2.f, 16.f, 16.f}, {0.f, 1.f, 0.f});
      // Changing the camera also refits its clipping range. Zoom with the field of view.
      camera.setFrustum(glm::radians(refine ? 90.f : 3.f), 1.f, 1.f, 4096.f);
      engine.camera().set(camera);
      ASSERT_TRUE(engine.takeFixedSizeScreenShot(directory.filePath(QStringLiteral("preview.png")), size, size));
      ScreenSpaceSufficiencyAudit audit;
      std::string message;
      ASSERT_TRUE(engine.screenSpaceSufficiencyAuditForObject(id, audit, message)) << message;
      EXPECT_GT(audit.contributingSamples, 0u);
      EXPECT_EQ(audit.level0Samples, 0u);
      EXPECT_EQ(audit.level0LimitedSamples, 0u);
      EXPECT_EQ(audit.insufficientSamples, refine ? 0u : audit.contributingSamples);
    }
  }
  if (capture && backend == RenderBackend::Vulkan) {
    const auto candidates = engine.globalParas().scratchPool().vulkanScratchBackingCandidates(true);
    // The far endpoint needs a second round, so keep the first output as
    // input while the next round writes to a different accumulator.
    EXPECT_EQ(std::ranges::count_if(candidates,
                                    [](const auto& target) {
                                      return target.usage == ScratchImageUsage::RaycastAccumulator;
                                    }),
              2);
    for (const auto& target : candidates) {
      if (target.usage == ScratchImageUsage::RaycastAccumulator || target.usage == ScratchImageUsage::LayerArray) {
        EXPECT_FALSE(target.inUse) << target.label;
      }
    }
    capture->hasBlockIdTarget = std::ranges::any_of(candidates, [](const auto& candidate) {
      return candidate.usage == ScratchImageUsage::BlockId;
    });
  }
}

// The opacity setting is a startup flag. Construct a fresh engine per mode.
void checkDvrOpacityModes(const auto& run)
{
  absl::FlagSaver saver;
  for (bool linear : {false, true}) {
    SCOPED_TRACE(linear ? "linear" : "exponential");
    absl::SetFlag(&FLAGS_atlas_volume_rendering_linear_dvr_opacity, linear);
    ASSERT_NO_FATAL_FAILURE(run());
  }
}

TEST(Z3DImagePagingTest, OpenGLResumesAtLastRaySample)
{
  if (qEnvironmentVariable("ATLAS_ENABLE_OPENGL_SMOKE_TEST") != QStringLiteral("1")) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_OPENGL_SMOKE_TEST=1 to test paged ray endpoints";
  }
  checkDvrOpacityModes([] {
    runPagedEndpointSmoke(RenderBackend::OpenGL);
  });
}

TEST(ZVulkanImagePagingTest, ResumesAtLastRaySample)
{
  if (!vulkanSmokeEnabled()) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_VULKAN_SMOKE_TEST=1 to test paged ray endpoints";
  }
  checkDvrOpacityModes([] {
    runPagedEndpointSmoke(RenderBackend::Vulkan);
  });
}

void runResidentDvrEndpointSmoke(RenderBackend backend)
{
  auto ownedApplication = makeSmokeTestApplicationIfNeeded(backend);
  absl::FlagSaver flagSaver;
  absl::SetFlag(&FLAGS_atlas_default_render_backend, backend);
  QTemporaryDir directory;
  ASSERT_TRUE(directory.isValid());
  const auto path = directory.filePath(QStringLiteral("resident.tif"));
  // Step by one voxel, giving exactly 257 samples including both faces.
  // The last three straddle the 255-iteration inner loop boundary.
  ZImg volume(ZImgInfo(32, 32, 256));
  volume.fill(0);
  std::fill_n(volume.data<uint8_t>(0, 0, 254), 32 * 32, 96);
  std::fill_n(volume.data<uint8_t>(0, 0, 255), 32 * 32, 240);
  volume.save(path, FileFormat::Tiff);
  ZDoc doc;
  QString error;
  const auto id = doc.imgDoc().loadFile(path, error);
  ASSERT_NE(id, 0u) << error.toStdString();
  Z3DRenderingEngine engine(doc);
  engine.init();
  ASSERT_EQ(static_cast<RenderBackend>(engine.globalParas().renderBackend.associatedData()), backend);
  engine.globalParas().geometriesAAMode.select(QStringLiteral("None"));
  engine.read(json::object{
    {"Compositor", json::object{{"Show Axis Bool", false}, {"Show Background Bool", false}}}
  });

  // The three voxel faces interpolate to 48, 168 and 120 (zero border).
  // Half-opacity red and green over opaque blue give weights of 1/2, 1/4, 1/4.
  const glm::col4 red(255, 0, 0, 128), green(0, 255, 0, 128), blue(0, 0, 255, 255);
  Z3DTransferFunctionParameter transfer(QStringLiteral("Transfer Function 1"));
  transfer.get().setKeys({ZColorMapKey(0., glm::col4(0, 0, 0, 0)),
                          ZColorMapKey(0.15, red),
                          ZColorMapKey(0.25, red),
                          ZColorMapKey(0.4, blue),
                          ZColorMapKey(0.55, blue),
                          ZColorMapKey(0.6, green),
                          ZColorMapKey(1., green)});
  json::object state;
  engine.write(id, state);
  state["Compositing StringIntOption"] = "Direct Volume Rendering";
  state["Sampling Rate Float"] = 1.;
  state["Channel 1 Display Range DoubleSpan"] = json::array{0., 255.};
  state["Transfer Function 1 3DTransferFunction"] = transfer.jsonValue();
  engine.read(id, state);
  for (const bool reverse : {false, true}) {
    SCOPED_TRACE(reverse);
    auto camera = engine.camera().get();
    camera.setProjectionType(Z3DCamera::ProjectionType::Orthographic);
    camera.setCamera({16.f, 16.f, reverse ? 456.f : -200.f}, {16.f, 16.f, 128.f}, {0.f, -1.f, 0.f});
    camera.setFrustum(glm::radians(5.f), 1.f, 1.f, 1000.f);
    engine.camera().set(camera);
    const auto output = directory.filePath(QStringLiteral("dvr.png"));
    ASSERT_TRUE(engine.takeFixedSizeScreenShot(output, 65, 65));
    const auto color = QImage(output).pixelColor(32, 32);
    EXPECT_NEAR(color.alpha(), 255, 1);
    EXPECT_NEAR(color.red(), reverse ? 0 : 128, 2);
    EXPECT_NEAR(color.green(), reverse ? 0 : 64, 2);
    EXPECT_NEAR(color.blue(), reverse ? 255 : 63, 2);
    // Sampling every other face skips green and keeps both endpoints.
    checkLowRateDvr(engine, id, state, output, 0.5f, reverse);
    if (!reverse) {
      // At rates 2 and 4 the ray visits the voxel center with intensity 96
      // exactly once. Read the resulting opacity against a clear background.
      auto single = state;
      const glm::col4 faintRed(255, 0, 0, 192), clear(0, 0, 0, 0);
      transfer.get().setKeys({ZColorMapKey(0., clear),
                              ZColorMapKey(0.30, clear),
                              ZColorMapKey(0.35, faintRed),
                              ZColorMapKey(0.4, faintRed),
                              ZColorMapKey(0.44, clear),
                              ZColorMapKey(1., clear)});
      single["Transfer Function 1 3DTransferFunction"] = transfer.jsonValue();
      for (double rate : {2., 4.}) {
        SCOPED_TRACE(rate);
        single["Sampling Rate Float"] = rate;
        engine.read(id, single);
        ASSERT_TRUE(engine.takeFixedSizeScreenShot(output, 65, 65));
        const auto pixel = QImage(output).pixelColor(32, 32);
        EXPECT_NEAR(pixel.alpha(), 255. * expectedDvrOpacity(192. / 255., rate), 2);
      }

      // The first 254 faces sample zero. A new transfer function makes each
      // one faintly visible, while all three nonzero samples are transparent.
      const glm::col4 faintBlue(0, 0, 255, 1);
      transfer.get().setKeys({ZColorMapKey(0., faintBlue),
                              ZColorMapKey(0.05, faintBlue),
                              ZColorMapKey(0.1, clear),
                              ZColorMapKey(1., clear)});
      auto visibleZero = state;
      visibleZero["Transfer Function 1 3DTransferFunction"] = transfer.jsonValue();
      engine.read(id, visibleZero);
      ASSERT_TRUE(engine.takeFixedSizeScreenShot(output, 65, 65));
      const auto zeroPixel = QImage(output).pixelColor(32, 32);
      EXPECT_NEAR(zeroPixel.alpha(), 255. * (1. - std::pow(254. / 255., 254)), 2);
      EXPECT_NEAR(zeroPixel.blue(), 255, 2);

      // Bracket the first contribution at z = 254. Using the prefetched
      // position for depth would put the volume behind both slices.
      const ZColorMapParameter slice(QStringLiteral("Slice Channel 1 Colormap"),
                                     0.,
                                     1.,
                                     glm::col4(0, 255, 0, 255),
                                     glm::col4(0, 255, 0, 255));
      auto overlay = state;
      overlay["Slice Channel 1 Colormap ColorMap"] = slice.jsonValue();
      overlay["Show Z Slice Bool"] = true;
      for (int z : {253, 254}) {
        SCOPED_TRACE(z);
        overlay["Z Slice Position Int"] = z;
        engine.read(id, overlay);
        ASSERT_TRUE(engine.takeFixedSizeScreenShot(output, 65, 65));
        const auto pixel = QImage(output).pixelColor(32, 32);
        EXPECT_EQ(pixel, z == 253 ? QColor(0, 255, 0) : color);
      }
      engine.read(id, state);
    }
  }
}

TEST(Z3DImageDepthTest, OpenGLResidentDvrPreservesSampleOrderAcrossLoops)
{
  if (qEnvironmentVariable("ATLAS_ENABLE_OPENGL_SMOKE_TEST") != QStringLiteral("1")) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_OPENGL_SMOKE_TEST=1 to test resident DVR";
  }
  checkDvrOpacityModes([] {
    runResidentDvrEndpointSmoke(RenderBackend::OpenGL);
  });
}

TEST(ZVulkanImageDepthTest, ResidentDvrPreservesSampleOrderAcrossLoops)
{
  if (!vulkanSmokeEnabled()) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_VULKAN_SMOKE_TEST=1 to test resident DVR";
  }
  checkDvrOpacityModes([] {
    runResidentDvrEndpointSmoke(RenderBackend::Vulkan);
  });
}

void runResidentChannelSmoke(RenderBackend backend)
{
  auto ownedApplication = makeSmokeTestApplicationIfNeeded(backend);
  absl::FlagSaver flagSaver;
  absl::SetFlag(&FLAGS_atlas_default_render_backend, backend);
  QTemporaryDir directory;
  ASSERT_TRUE(directory.isValid());
  const auto output = directory.filePath(QStringLiteral("layers.png"));

  // At rate one each two-voxel slab has one full-intensity sample at its
  // shared face. The outer faces interpolate to at most 0.5 and stay clear.
  const std::array slabZ{24, 14, 4, 2};
  const std::array colors{glm::col4(0, 0, 255, 255),
                          glm::col4(0, 255, 0, 255),
                          glm::col4(255, 255, 0, 255),
                          glm::col4(0, 0, 255, 128)};
  const glm::col4 clear(0, 0, 0, 0), red(255, 0, 0, 128);
  for (size_t channels = 2; channels <= colors.size(); ++channels) {
    SCOPED_TRACE(channels);
    const auto path = directory.filePath(QStringLiteral("layers%1.nim").arg(channels));
    ZImg volume(ZImgInfo(32, 32, 32, channels));
    volume.fill(0);
    std::fill_n(volume.data<uint8_t>(0, 0, 4, 0), 2 * 32 * 32, 160);
    for (size_t c = 0; c < channels; ++c) {
      std::fill_n(volume.data<uint8_t>(0, 0, slabZ[c], c), 2 * 32 * 32, 255);
    }
    volume.save(path, FileFormat::HDF5Img);
    ZDoc doc;
    QString error;
    const auto id = doc.imgDoc().loadFile(path, error);
    ASSERT_NE(id, 0u) << error.toStdString();
    Z3DRenderingEngine engine(doc);
    engine.init();
    ASSERT_EQ(static_cast<RenderBackend>(engine.globalParas().renderBackend.associatedData()), backend);
    engine.globalParas().geometriesAAMode.select(QStringLiteral("None"));
    engine.read(json::object{
      {"Compositor", json::object{{"Show Axis Bool", false}, {"Show Background Bool", false}}}
    });
    json::object state;
    engine.write(id, state);
    state["Bound Box StringIntOption"] = "No Bound Box";
    state["Compositing StringIntOption"] = "Direct Volume Rendering";
    state["Sampling Rate Float"] = 1.;
    for (size_t c = 0; c < channels; ++c) {
      state["Show Channel " + std::to_string(c + 1) + " Bool"] = true;
      state["Channel " + std::to_string(c + 1) + " Display Range DoubleSpan"] = json::array{0., 255.};
      Z3DTransferFunctionParameter transfer(QStringLiteral("Transfer Function %1").arg(c + 1));
      transfer.get().setKeys({ZColorMapKey(0., clear),
                              ZColorMapKey(0.55, clear),
                              ZColorMapKey(0.6, red),
                              ZColorMapKey(0.7, red),
                              ZColorMapKey(0.9, colors[c]),
                              ZColorMapKey(1., colors[c])});
      transfer.write(state);
    }
    const auto checkCenter = [&](bool reverse, QColor expected) {
      SCOPED_TRACE(reverse);
      engine.read(id, state);
      auto camera = engine.camera().get();
      camera.setProjectionType(Z3DCamera::ProjectionType::Orthographic);
      camera.setCamera({16.f, 16.f, reverse ? 232.f : -200.f}, {16.f, 16.f, 16.f}, {0.f, -1.f, 0.f});
      camera.setFrustum(glm::radians(5.f), 1.f, 1.f, 1000.f);
      engine.camera().set(camera);
      ASSERT_TRUE(engine.takeFixedSizeScreenShot(output, 65, 65));
      const QImage image(output);
      ASSERT_EQ(image.size(), QSize(65, 65));
      const auto pixel = image.pixelColor(32, 32);
      EXPECT_NEAR(pixel.red(), expected.red(), 2);
      EXPECT_NEAR(pixel.green(), expected.green(), 2);
      EXPECT_NEAR(pixel.blue(), expected.blue(), 2);
      EXPECT_EQ(pixel.alpha(), 255);
    };

    // Red over blue completes channel 1 at red's depth, hiding the middle
    // green slab. Merging samples along the ray would give (128, 127, 0).
    // Yellow ties red's depth (componentwise max). Half-blue is nearest.
    const std::array forward{QColor(128, 0, 127), QColor(255, 255, 127), QColor(127, 127, 191)};
    const std::array hidden{QColor(0, 255, 0), QColor(255, 255, 0), QColor(127, 127, 128)};
    checkCenter(false, forward[channels - 2]);
    state["Show Channel 1 Bool"] = false;
    checkCenter(false, hidden[channels - 2]);
    state["Show Channel 1 Bool"] = true;
    checkCenter(true, QColor(0, 0, 255));

    // Green reaches maximum intensity before the rear blue peak. Stopping
    // the whole ray there would lose blue. Also isolate the last component.
    state["Compositing StringIntOption"] = "MIP Opaque";
    checkCenter(false, channels == 2 ? QColor(0, 255, 255) : QColor(255, 255, 255));
    const auto allChannels = state;
    for (size_t c = 1; c < channels; ++c) {
      state["Show Channel " + std::to_string(c) + " Bool"] = false;
    }
    const auto last = colors[channels - 1];
    checkCenter(false, QColor(last.r, last.g, last.b));

    state = allChannels;
    state["Compositing StringIntOption"] = "Direct Volume Rendering";
    Z3DTransferFunctionParameter invisible(QStringLiteral("Transfer Function 1"), 0., 1., clear, clear, 256);
    invisible.write(state);
    checkCenter(false, hidden[channels - 2]);
  }
}

TEST(Z3DImageDepthTest, OpenGLResidentDvrAndMipKeepChannelsIndependent)
{
  if (qEnvironmentVariable("ATLAS_ENABLE_OPENGL_SMOKE_TEST") != QStringLiteral("1")) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_OPENGL_SMOKE_TEST=1 to test multi-channel DVR and MIP";
  }
  runResidentChannelSmoke(RenderBackend::OpenGL);
}

TEST(ZVulkanImageDepthTest, ResidentDvrAndMipKeepChannelsIndependent)
{
  if (!vulkanSmokeEnabled()) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_VULKAN_SMOKE_TEST=1 to test multi-channel DVR and MIP";
  }
  runResidentChannelSmoke(RenderBackend::Vulkan);
}

TEST(ZVulkanImagePagingTest, ComputeDiscoveryMatchesRasterAcrossRoundsWithoutBlockIdTargets)
{
  if (!vulkanSmokeEnabled()) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_VULKAN_SMOKE_TEST=1 to compare paged discovery paths";
  }
  auto ownedApplication = makeSmokeTestApplicationIfNeeded();
  absl::FlagSaver flagSaver;
  ASSERT_TRUE(setCommandLineOption("atlas_vk_blockid_compaction_method", "append_storage_parallel_flush_gpu_unique"));
  ASSERT_TRUE(setCommandLineOption("atlas_benchmark_vk_blockid_compaction", "false"));
  ASSERT_TRUE(setCommandLineOption("atlas_blockid_rt_max_attachments", "8"));
  ASSERT_TRUE(setCommandLineOption("atlas_vk_residency_budget_bytes", "0"));

  // Use separate cold engines so a retained raster target cannot mask a compute allocation.
  // The 65 × 65 viewport exercises partial workgroups and the final brick needs a second pass.
  PagedEndpointCapture raster;
  ASSERT_TRUE(setCommandLineOption("atlas_vk_compute_blockid_discovery", "false"));
  ASSERT_NO_FATAL_FAILURE(runPagedEndpointSmoke(RenderBackend::Vulkan, &raster));
  EXPECT_TRUE(raster.hasBlockIdTarget);

  PagedEndpointCapture compute;
  const auto discovery = getCommandLineFlagInfoOrDie("atlas_vk_compute_blockid_discovery");
  ASSERT_TRUE(setCommandLineOption(discovery.name, discovery.defaultValue));
  ASSERT_NO_FATAL_FAILURE(runPagedEndpointSmoke(RenderBackend::Vulkan, &compute));
  EXPECT_FALSE(compute.hasBlockIdTarget);
  EXPECT_EQ(compute.forward, raster.forward);
  EXPECT_EQ(compute.reverse, raster.reverse);
}

void runRayProgressSpecializationSmoke(RenderBackend backend)
{
  auto ownedApplication = makeSmokeTestApplicationIfNeeded(backend);
  absl::FlagSaver flagSaver;
  absl::SetFlag(&FLAGS_atlas_default_render_backend, backend);
  if (backend == RenderBackend::OpenGL) {
    ASSERT_TRUE(setCommandLineOption("atlas_enable_benchmark_screen_space_sufficiency_audit", "true"));
  }
  // Leave no unused attachment. One ID in the only group is still complete.
  ASSERT_TRUE(setCommandLineOption("atlas_blockid_rt_max_attachments", "1"));
  ASSERT_TRUE(setCommandLineOption("atlas_vk_compute_blockid_discovery", "true"));
  ASSERT_TRUE(setCommandLineOption("atlas_vk_blockid_compaction_method", "append_storage_parallel_flush_gpu_unique"));
  ASSERT_TRUE(setCommandLineOption("atlas_benchmark_vk_blockid_compaction", "false"));
  ASSERT_TRUE(setCommandLineOption("atlas_volume_rendering_analytic_ray_setup", "true"));
  ASSERT_TRUE(setCommandLineOption("atlas_image_block_size", "64"));
  ASSERT_TRUE(setCommandLineOption("atlas_vk_residency_budget_bytes", std::to_string(768u * 1024 * 1024)));

  // The long X axis makes the guard necessary at high sampling rates. Look
  // along Z so both shader variants run on short rays in the same hierarchy.
  constexpr int width = 1 << 19;
  QTemporaryDir directory;
  ASSERT_TRUE(directory.isValid());
  const QString path = directory.filePath(QStringLiteral("thin.tif"));
  ZImg volume(ZImgInfo(width, 4, 4));
  volume.fill(0);
  std::fill_n(volume.data<uint8_t>(0, 0, 1), width * 4, 200);
  volume.save(path, FileFormat::Tiff);
  ZDoc doc;
  QString error;
  const size_t id = doc.imgDoc().loadFile(path, error);
  ASSERT_NE(id, 0u) << error.toStdString();
  doc.imgDoc().setImgChannelColor(id, 0, col4(255, 255, 255));
  Z3DRenderingEngine engine(doc);
  engine.init();
  ASSERT_EQ(static_cast<RenderBackend>(engine.globalParas().renderBackend.associatedData()), backend);
  constexpr int size = 65;
  engine.setOutputSize(glm::uvec2(size));
  engine.globalParas().setDevicePixelRatio(1.f);
  json::object state;
  engine.write(id, state);
  state["Bound Box StringIntOption"] = "No Bound Box";
  state["Full Resolution Rendering Bool"] = true;
  state["Compositing StringIntOption"] = "MIP Opaque";
  state["Channel 1 Display Range DoubleSpan"] = json::array{0., 255.};
  auto camera = engine.camera().get();
  camera.setProjectionType(Z3DCamera::ProjectionType::Orthographic);
  camera.setCamera({20.f, 2.f, -10.f}, {20.f, 2.f, 2.f}, {0.f, 1.f, 0.f});
  camera.setFrustum(glm::radians(5.f), 1.f, 1.f, 100.f);
  engine.camera().set(camera);

  // One sample per voxel lands on the two faces of the bright plane.
  // Twenty samples per voxel also reach its center.
  for (const float rate : {1.f, 20.f, 1.f}) {
    SCOPED_TRACE(rate);
    state["Sampling Rate Float"] = rate;
    engine.read(id, state);
    const QString output = directory.filePath(QStringLiteral("thin.png"));
    const ScopedLogCapture extraRound("channel 0 round 1", absl::LogSeverity::kInfo);
    ASSERT_TRUE(engine.takeFixedSizeScreenShot(output, size, size));
    EXPECT_EQ(extraRound.count(), 0u);
    const QImage pixels(output);
    ASSERT_EQ(pixels.size(), QSize(size, size));
    EXPECT_NEAR(pixels.pixelColor(size / 2, size / 2).red(), rate == 1.f ? 100 : 200, 1);
    // Each draw starts at zero even if the previous draw left a brighter peak.
    const auto& pool = engine.globalParas().scratchPool();
    EXPECT_EQ(pool.scratchLiveCounts(backend, ScratchImageUsage::RaycastAccumulator).residentSlots, 1u);
    if (backend == RenderBackend::OpenGL && rate == 20.f) {
      // Interpolating up the bright plane produces several successive MIP records per ray.
      ScreenSpaceSufficiencyAudit audit;
      std::string message;
      ASSERT_TRUE(engine.screenSpaceSufficiencyAuditForObject(id, audit, message)) << message;
      EXPECT_GT(audit.contributingPixels, 0u);
      EXPECT_GT(audit.contributingSamples, audit.contributingPixels);
      EXPECT_EQ(audit.level0Samples, audit.contributingSamples);
      EXPECT_EQ(audit.level0Pixels, audit.contributingPixels);
    }
  }
}

TEST(Z3DImagePagingTest, OpenGLRayProgressSpecializationFollowsSamplingRate)
{
  if (qEnvironmentVariable("ATLAS_ENABLE_OPENGL_SMOKE_TEST") != QStringLiteral("1")) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_OPENGL_SMOKE_TEST=1 to test ray progress specialization";
  }
  runRayProgressSpecializationSmoke(RenderBackend::OpenGL);
}

TEST(ZVulkanImagePagingTest, RayProgressSpecializationFollowsSamplingRate)
{
  if (!vulkanSmokeEnabled()) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_VULKAN_SMOKE_TEST=1 to test ray progress specialization";
  }
  runRayProgressSpecializationSmoke(RenderBackend::Vulkan);
}

void runZeroIntensitySmoke(RenderBackend backend)
{
  auto ownedApplication = makeSmokeTestApplicationIfNeeded(backend);
  absl::FlagSaver flagSaver;
  absl::SetFlag(&FLAGS_atlas_default_render_backend, backend);
  if (backend == RenderBackend::OpenGL) {
    ASSERT_TRUE(setCommandLineOption("atlas_enable_benchmark_screen_space_sufficiency_audit", "true"));
  }
  ASSERT_TRUE(setCommandLineOption("atlas_image_block_size", "128"));
  ASSERT_TRUE(setCommandLineOption("atlas_3d_preview_max_dimension", "512"));

  // Two slabs separated by a known-empty brick [124, 248), including its halo.
  // Looking along Z, the first slab keeps the left brick mapped even on rays
  // that see exactly the same zeros as the empty brick on the right.
  QTemporaryDir directory;
  ASSERT_TRUE(directory.isValid());
  const auto path = directory.filePath(QStringLiteral("zero.tif"));
  ZImg volume(ZImgInfo(4096, 32, 32));
  volume.fill(0);
  for (size_t z = 0; z < volume.depth(); ++z) {
    for (size_t y = 0; y < volume.height(); ++y) {
      std::fill_n(volume.data<uint8_t>(111, y, z), 2, 160);
      std::fill_n(volume.data<uint8_t>(255, y, z), 2, 255);
    }
  }
  volume.save(path, FileFormat::Tiff);
  ZDoc doc;
  QString error;
  const auto id = doc.imgDoc().loadFile(path, error);
  ASSERT_NE(id, 0u) << error.toStdString();
  doc.imgDoc().setImgChannelColor(id, 0, col4(255, 255, 255));
  Z3DRenderingEngine engine(doc);
  engine.init();
  ASSERT_EQ(static_cast<RenderBackend>(engine.globalParas().renderBackend.associatedData()), backend);
  engine.globalParas().geometriesAAMode.select(QStringLiteral("None"));
  engine.read(json::object{
    {"Compositor", json::object{{"Show Axis Bool", false}, {"Show Background Bool", false}}}
  });
  auto camera = engine.camera().get();
  camera.setProjectionType(Z3DCamera::ProjectionType::Orthographic);
  camera.setCamera({124.f, 16.f, -208.f}, {124.f, 16.f, 16.f}, {0.f, -1.f, 0.f});
  camera.setFrustum(glm::radians(24.f), 1.f, 1.f, 5000.f);
  engine.camera().set(camera);
  json::object state;
  engine.write(id, state);
  state["Full Resolution Rendering Bool"] = true;
  state["Bound Box StringIntOption"] = "No Bound Box";
  state["Channel 1 Display Range DoubleSpan"] = json::array{0., 255.};
  const auto output = directory.filePath(QStringLiteral("capture.png"));
  engine.setOutputSize(glm::uvec2(97));
  auto checkZero = [&](const char* mode, int alpha, double expectedAlpha, int rate = 1) {
    SCOPED_TRACE(mode);
    SCOPED_TRACE(alpha);
    SCOPED_TRACE(rate);
    auto config = state;
    config["Compositing StringIntOption"] = mode;
    config["Sampling Rate Float"] = rate;
    config["ISO Value Float"] = 0.5;
    const glm::col4 red(255, 0, 0, alpha);
    // A coarse preview can blend the neighboring slab into the test pixel.
    // Use a constant transfer function for its ISO hit-count check.
    const auto high = config.at("Full Resolution Rendering Bool").as_bool() ? glm::col4(0, 255, 0, 255) : red;
    const Z3DTransferFunctionParameter transfer(QStringLiteral("Transfer Function 1"), 0., 1., red, high, 256);
    config["Transfer Function 1 3DTransferFunction"] = transfer.jsonValue();
    engine.read(id, config);
    ASSERT_TRUE(engine.takeFixedSizeScreenShot(output, 97, 97));
    const QImage image(output);
    ASSERT_EQ(image.size(), QSize(97, 97));
    const auto mapped = image.pixelColor(24, 48);
    EXPECT_NEAR(mapped.alpha(), expectedAlpha, 2);
    EXPECT_EQ(image.pixelColor(72, 48), mapped);
    if (backend == RenderBackend::OpenGL && std::string_view(mode) == "ISO Surface") {
      // The first hit ends the ray, so each visible pixel must contribute exactly one sample.
      uint64_t hits = 0;
      for (int y = 0; y < image.height(); ++y) {
        for (int x = 0; x < image.width(); ++x) {
          hits += image.pixelColor(x, y).alpha() != 0;
        }
      }
      ScreenSpaceSufficiencyAudit audit;
      std::string message;
      ASSERT_TRUE(engine.screenSpaceSufficiencyAuditForObject(id, audit, message)) << message;
      EXPECT_EQ(audit.contributingPixels, hits);
      EXPECT_EQ(audit.contributingSamples, hits);
    }
  };
  // At rate one the slab has 33 samples, including both faces.
  for (int alpha : {8, 0, 255, 8}) {
    checkZero("Direct Volume Rendering", alpha, 255. * (1. - std::pow(1. - alpha / 255., 33.)));
  }
  checkZero("ISO Surface", 128, 255.);
  if (backend == RenderBackend::OpenGL) {
    // At rate two, 128 falls below the ISO band and 255 enters it.
    checkZero("ISO Surface", 128, 0., 2);
    checkZero("ISO Surface", 255, 255., 2);
    state["Full Resolution Rendering Bool"] = false;
    checkZero("ISO Surface", 255, 255., 2);
    state["Full Resolution Rendering Bool"] = true;
  }
  checkZero("X Ray", 4, 33. * 4.);
  // Cross two inner-loop boundaries while the ray stays inside one brick.
  state["High-precision paged interpolation Bool"] = true;
  checkZero("Direct Volume Rendering", 8, 255. * (1. - std::pow(1. - 8. / 255., 513. / 16.)), 16);

  // Along X, steps of 16 land at 112, then 128 through 240 in the empty
  // brick, then 256. Local MIP must stop at 128 before the brighter peak.
  camera.setCamera({-200.f, 16.f, 16.f}, {16.f, 16.f, 16.f}, {0.f, 0.f, 1.f});
  engine.camera().set(camera);
  state["Sampling Rate Float"] = 1. / 16.;
  auto checkPeak = [&](const char* mode, double threshold, int expectedPeak) {
    SCOPED_TRACE(mode);
    SCOPED_TRACE(threshold);
    state["Local MIP Threshold Float"] = threshold;
    state["Compositing StringIntOption"] = mode;
    engine.read(id, state);
    ASSERT_TRUE(engine.takeFixedSizeScreenShot(output, 97, 97));
    EXPECT_NEAR(QImage(output).pixelColor(48, 48).red(), expectedPeak, 1);
  };
  checkPeak("MIP Opaque", 0.5, 255);
  checkPeak("Local MIP Opaque", 0.5, 160);
  checkPeak("Local MIP Opaque", 0.75, 255);
  // A single sample at 170 2/3 lies in the empty brick. The very next
  // sample at 256 must still discover and render the brighter slab.
  state["Sampling Rate Float"] = 3. / 256.;
  checkPeak("MIP Opaque", 0.5, 255);
}

TEST(Z3DImagePagingTest, OpenGLZeroIntensityInEmptyBricks)
{
  if (qEnvironmentVariable("ATLAS_ENABLE_OPENGL_SMOKE_TEST") != QStringLiteral("1")) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_OPENGL_SMOKE_TEST=1 to test empty bricks";
  }
  runZeroIntensitySmoke(RenderBackend::OpenGL);
}

TEST(ZVulkanImagePagingTest, ZeroIntensityInEmptyBricks)
{
  if (!vulkanSmokeEnabled()) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_VULKAN_SMOKE_TEST=1 to test empty bricks";
  }
  runZeroIntensitySmoke(RenderBackend::Vulkan);
}

void runBrickLevelSmoke(RenderBackend backend)
{
  auto ownedApplication = makeSmokeTestApplicationIfNeeded(backend);
  absl::FlagSaver flagSaver;
  absl::SetFlag(&FLAGS_atlas_default_render_backend, backend);
  ASSERT_TRUE(setCommandLineOption("atlas_image_block_size", "256"));
  ASSERT_TRUE(setCommandLineOption("atlas_3d_preview_max_dimension", "512"));
  ASSERT_TRUE(setCommandLineOption("atlas_volume_rendering_sample_lod_transitions", "false"));

  // A looks down X. The center pixel spans 1.61 voxels at entry, 3.12 after
  // 255 half-voxel steps, and 4.61 at the next brick (x = 252). Discovery
  // visits levels 0 and 2. The peak at x = 162 still belongs to level 0.
  QTemporaryDir directory;
  ASSERT_TRUE(directory.isValid());
  const auto path = directory.filePath(QStringLiteral("levels.tif"));
  ZImg volume(ZImgInfo(4096, 32, 32));
  volume.fill(0);
  for (size_t z = 0; z < volume.depth(); ++z) {
    for (size_t y = 0; y < volume.height(); ++y) {
      std::fill_n(volume.data<uint8_t>(4, y, z), 12, 55);
      std::fill_n(volume.data<uint8_t>(162, y, z), 25, 231);
      std::fill_n(volume.data<uint8_t>(600, y, z), 32, 110);
    }
  }
  volume.save(path, FileFormat::Tiff);
  ZDoc doc;
  QString error;
  const auto id = doc.imgDoc().loadFile(path, error);
  ASSERT_NE(id, 0u) << error.toStdString();
  doc.imgDoc().setImgChannelColor(id, 0, col4(255, 255, 255));
  Z3DRenderingEngine engine(doc);
  engine.init();
  ASSERT_EQ(static_cast<RenderBackend>(engine.globalParas().renderBackend.associatedData()), backend);
  engine.globalParas().geometriesAAMode.select(QStringLiteral("None"));
  engine.read(json::object{
    {"Compositor", json::object{{"Show Axis Bool", false}, {"Show Background Bool", false}}}
  });
  json::object state;
  engine.write(id, state);
  state["Full Resolution Rendering Bool"] = true;
  state["Bound Box StringIntOption"] = "No Bound Box";
  state["Sampling Rate Float"] = 2.;
  state["Compositing StringIntOption"] = "MIP Opaque";
  state["Channel 1 Display Range DoubleSpan"] = json::array{0., 255.};
  const auto output = directory.filePath(QStringLiteral("capture.png"));
  auto capture = [&](float eyeX, QImage& pixels) {
    engine.camera().setCamera({eyeX, 16.f, 16.f}, {16.f, 16.f, 16.f}, {0.f, 0.f, 1.f});
    engine.camera().setFrustum(glm::radians(60.f), 1.f, 1.f, 5000.f);
    ASSERT_TRUE(engine.takeFixedSizeScreenShot(output, 97, 97));
    pixels = QImage(output);
    ASSERT_EQ(pixels.size(), QSize(97, 97));
  };
  for (bool empty : {false, true}) {
    SCOPED_TRACE(empty);
    if (empty) {
      // Turn the same brick into visible zero samples without a physical slot.
      state["Channel 1 Display Range DoubleSpan"] = json::array{250., 255.};
      state["Compositing StringIntOption"] = "Direct Volume Rendering";
      const glm::col4 faint(255, 0, 0, 1);
      const Z3DTransferFunctionParameter transfer(QStringLiteral("Transfer Function 1"), 0., 1., faint, faint, 256);
      state["Transfer Function 1 3DTransferFunction"] = transfer.jsonValue();
    }
    engine.read(id, state);
    QImage first, other, returned;
    ASSERT_NO_FATAL_FAILURE(capture(-135.f, first));
    // B starts at level 1. Its new pages must have no influence on A.
    ASSERT_NO_FATAL_FAILURE(capture(-220.f, other));
    ASSERT_NO_FATAL_FAILURE(capture(-135.f, returned));
    EXPECT_NE(first, other);
    EXPECT_EQ(first, returned);
    if (empty) {
      EXPECT_GT(first.pixelColor(48, 48).alpha(), 0);
    } else {
      EXPECT_NEAR(first.pixelColor(48, 48).red(), 231, 1);
    }
  }
}

TEST(Z3DImagePagingTest, OpenGLBrickLevelSurvivesInnerLoopBoundary)
{
  if (qEnvironmentVariable("ATLAS_ENABLE_OPENGL_SMOKE_TEST") != QStringLiteral("1")) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_OPENGL_SMOKE_TEST=1 to test brick-level selection";
  }
  runBrickLevelSmoke(RenderBackend::OpenGL);
}

TEST(ZVulkanImagePagingTest, BrickLevelSurvivesInnerLoopBoundary)
{
  if (!vulkanSmokeEnabled()) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_VULKAN_SMOKE_TEST=1 to test brick-level selection";
  }
  runBrickLevelSmoke(RenderBackend::Vulkan);
}

void runAnalyticGlobalCutSmoke(RenderBackend backend)
{
  auto ownedApplication = makeSmokeTestApplicationIfNeeded(backend);
  absl::FlagSaver flagSaver;
  absl::SetFlag(&FLAGS_atlas_default_render_backend, backend);
  ASSERT_TRUE(setCommandLineOption("atlas_volume_rendering_analytic_ray_setup", "true"));
  ASSERT_TRUE(setCommandLineOption("atlas_image_block_size", "64"));
  ASSERT_TRUE(setCommandLineOption("atlas_3d_preview_max_dimension", "512"));
  ASSERT_TRUE(setCommandLineOption("atlas_perf_mode", "light"));
  ASSERT_TRUE(setCommandLineOption("atlas_log_3d_paging_frame_stats", "true"));

  // Look along +X through three slabs. Both global planes are needed to isolate
  // the dim middle slab. The image exceeds the 2048-voxel resident texture limit.
  QTemporaryDir directory;
  ASSERT_TRUE(directory.isValid());
  const QString path = directory.filePath(QStringLiteral("slabs.tif"));
  ZImg volume(ZImgInfo(2305, 48, 48));
  volume.fill(1);
  for (size_t z = 0; z < volume.depth(); ++z) {
    for (size_t y = 0; y < volume.height(); ++y) {
      auto* row = volume.data<uint8_t>(0, y, z);
      std::fill_n(row + 600, 20, 220);
      std::fill_n(row + 1100, 20, 80);
      std::fill_n(row + 1220, 20, 160);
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
  ASSERT_EQ(static_cast<RenderBackend>(engine.globalParas().renderBackend.associatedData()), backend);
  constexpr int size = 321;
  engine.setOutputSize(glm::uvec2(size));
  engine.globalParas().setDevicePixelRatio(1.f);
  engine.globalParas().transparencyMethod.select(QStringLiteral("Weighted Average"));
  json::object state;
  engine.write(id, state);
  state["Full Resolution Rendering Bool"] = true;
  state["Compositing StringIntOption"] = "MIP Opaque";
  state["Channel 1 Display Range DoubleSpan"] = json::array{0.0, 255.0};
  engine.read(id, state);
  engine.camera().setCamera({-200.f, 24.f, 24.f}, {1152.f, 24.f, 24.f}, {0.f, 0.f, 1.f});
  engine.camera().setFrustum(glm::radians(10.f), 1.f, 1.f, 3000.f);

  auto& cut = engine.globalParas().globalXCut;
  cut.setMode(ZCutSpanParameter::Mode::Normalized);
  const auto checkPeak = [&](glm::dvec2 range, int expected) {
    cut.setNormalized(range / static_cast<double>(volume.width()));
    const QString output = directory.filePath(QStringLiteral("peak.png"));
    ASSERT_TRUE(engine.takeFixedSizeScreenShot(output, size, size));
    const QImage pixels(output);
    ASSERT_EQ(pixels.size(), QSize(size, size));
    EXPECT_NEAR(pixels.pixelColor(size / 2, size / 2).red(), expected, 1);
  };

  // The cold cut fits inside the single brick [1080, 1140). Verify block
  // discovery independently of the MIP shader, then move and clear the cut.
  {
    const ScopedLogCapture singleBrick(" blocks=1 page_directory=", absl::LogSeverity::kInfo);
    checkPeak({1090., 1130.}, 80);
    EXPECT_EQ(singleBrick.count(), 1u);
  }
  checkPeak({1210., 1250.}, 160);
  checkPeak({0., static_cast<double>(volume.width())}, 220);
}

TEST(Z3DImagePagingTest, OpenGLAnalyticGlobalCutClipsBlockDiscoveryAndMip)
{
  if (qEnvironmentVariable("ATLAS_ENABLE_OPENGL_SMOKE_TEST") != QStringLiteral("1")) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_OPENGL_SMOKE_TEST=1 with an OpenGL context to run the global cut smoke";
  }
  runAnalyticGlobalCutSmoke(RenderBackend::OpenGL);
}

TEST(ZVulkanImagePagingTest, AnalyticGlobalCutClipsBlockDiscoveryAndMip)
{
  if (!vulkanSmokeEnabled()) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_VULKAN_SMOKE_TEST=1 with a Vulkan ICD to run the global cut smoke";
  }
  runAnalyticGlobalCutSmoke(RenderBackend::Vulkan);
}

void runAnalyticSilhouetteSmoke(RenderBackend backend)
{
  auto ownedApplication = makeSmokeTestApplicationIfNeeded(backend);
  absl::FlagSaver flagSaver;
  absl::SetFlag(&FLAGS_atlas_default_render_backend, backend);
  ASSERT_TRUE(setCommandLineOption("atlas_volume_rendering_analytic_ray_setup", "true"));
  QTemporaryDir directory;
  ASSERT_TRUE(directory.isValid());
  const QString source = directory.filePath(QStringLiteral("cube.tif"));
  ZImg cube(ZImgInfo(64, 64, 64));
  cube.fill(255);
  *cube.data<uint8_t>(0, 0, 0) = 0;
  cube.save(source, FileFormat::Tiff);
  ZDoc doc;
  QString error;
  const size_t id = doc.imgDoc().loadFile(source, error);
  ASSERT_NE(id, 0u) << error.toStdString();
  doc.imgDoc().setImgChannelColor(id, 0, col4(255, 0, 0));

  Z3DRenderingEngine engine(doc);
  engine.init();
  ASSERT_EQ(static_cast<RenderBackend>(engine.globalParas().renderBackend.associatedData()), backend);
  constexpr int size = 256;
  engine.setOutputSize(glm::uvec2(size));
  engine.globalParas().geometriesAAMode.select(QStringLiteral("None"));
  engine.globalParas().transparencyMethod.select(QStringLiteral("Weighted Average"));
  json::object state;
  engine.write(id, state);
  state["Bound Box StringIntOption"] = "No Bound Box";
  state["Compositing StringIntOption"] = "MIP Opaque";
  state["Channel 1 Display Range DoubleSpan"] = json::array{0., 255.};
  engine.read(id, state);

  // Roll the view by 45 degrees. At each PNG pixel (x,x), the two window
  // coordinates sum to 256, so world X is the same small positive inset.
  // Combining the offset with one product first can punch holes in this edge.
  constexpr float inset = 0x1p-20f;
  auto camera = engine.camera().get();
  camera.setProjectionType(Z3DCamera::ProjectionType::Orthographic);
  camera.setFieldOfView(glm::radians(90.f));
  camera.setCamera({inset, 0.f, -64.f}, {inset, 0.f, 0.f}, {1.f, -1.f, 0.f});
  engine.camera().set(camera);
  const QString output = directory.filePath(QStringLiteral("silhouette.png"));
  ASSERT_TRUE(engine.takeFixedSizeScreenShot(output, size, size));
  const QImage pixels(output);
  ASSERT_EQ(pixels.size(), QSize(size, size));
  // Stay away from the corner. The red volume is distinct from the gray
  // background even where the linear filter samples the zero border.
  for (int x = 136; x < 160; ++x) {
    SCOPED_TRACE(x);
    const auto outside = pixels.pixelColor(x - 1, x);
    const auto edge = pixels.pixelColor(x, x);
    const auto inside = pixels.pixelColor(x + 1, x);
    EXPECT_NEAR(outside.red(), outside.green(), 1);
    EXPECT_GT(edge.red(), edge.green() + 64);
    EXPECT_GT(inside.red(), inside.green() + 64);
  }
}

TEST(Z3DImageDepthTest, OpenGLAnalyticSilhouetteKeepsDiagonalEdge)
{
  if (qEnvironmentVariable("ATLAS_ENABLE_OPENGL_SMOKE_TEST") != QStringLiteral("1")) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_OPENGL_SMOKE_TEST=1 to run the analytic silhouette smoke";
  }
  runAnalyticSilhouetteSmoke(RenderBackend::OpenGL);
}

TEST(ZVulkanImageDepthTest, AnalyticSilhouetteKeepsDiagonalEdge)
{
  if (!vulkanSmokeEnabled()) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_VULKAN_SMOKE_TEST=1 to run the analytic silhouette smoke";
  }
  runAnalyticSilhouetteSmoke(RenderBackend::Vulkan);
}

void runTileSpanningConeSmoke(RenderBackend backend)
{
  auto ownedApplication = makeSmokeTestApplicationIfNeeded(backend);
  absl::FlagSaver flagSaver;
  absl::SetFlag(&FLAGS_atlas_default_render_backend, backend);
  QTemporaryDir directory;
  ASSERT_TRUE(directory.isValid());
  ZDoc doc;
  ZSwc swc;
  swc.addLine({glm::dvec3(-30., -30., 0.), glm::dvec3(30., 30., 0.)}, 4.);
  constexpr float capZ = 8.f;
  swc.addLine({glm::dvec3(-20., 20., -capZ), glm::dvec3(-20., 20., capZ)}, 2.);
  const auto id = doc.swcDoc().addSwcFromMemory(std::move(swc), QStringLiteral("diagonal.swc"));
  Z3DRenderingEngine engine(doc);
  engine.init();
  ASSERT_EQ(static_cast<RenderBackend>(engine.globalParas().renderBackend.associatedData()), backend);
  constexpr int tile = 33;
  constexpr int size = 3 * tile;
  engine.setOutputSize(glm::uvec2(size));
  engine.globalParas().geometriesAAMode.select(QStringLiteral("None"));
  engine.read(json::object{
    {"Compositor", json::object{{"Show Axis Bool", false}, {"Show Background Bool", false}}}
  });
  json::object state;
  engine.write(id, state);
  state["Rendering Mode StringIntOption"] = "Cylinder";
  state["Bound Box StringIntOption"] = "No Bound Box";
  engine.read(id, state);
  engine.resetCamera();

  const QString full = directory.filePath(QStringLiteral("full.png"));
  const QString tiled = directory.filePath(QStringLiteral("tiled.png"));
  ASSERT_TRUE(engine.takeFixedSizeScreenShot(full, size, size));
  ASSERT_TRUE(engine.takeFixedSizeScreenShot(tiled, size, size, Z3DScreenShotType::MonoView, tile, 4));
  const QImage reference(full);
  const QImage result(tiled);
  ASSERT_EQ(reference.size(), QSize(size, size));
  ASSERT_EQ(result.size(), reference.size());
  // The projected bounds span the entire center tile including its border.
  // The diagonal covers the center while leaving the sides transparent.
  constexpr int center = size / 2;
  ASSERT_GT(qAlpha(reference.pixel(center, center)), 0);
  ASSERT_EQ(qAlpha(reference.pixel(tile, center)), 0);
  for (int y = tile; y < 2 * tile; ++y) {
    for (int x = tile; x < 2 * tile; ++x) {
      ASSERT_EQ(qAlpha(result.pixel(x, y)), qAlpha(reference.pixel(x, y))) << x << ", " << y;
    }
  }

  if (backend == RenderBackend::Vulkan) {
    // The background clears the shared target. The geometry pass must retain
    // its color while still clearing depth, even with separate pass scopes.
    absl::FlagSaver renderingFlags;
    ASSERT_TRUE(setCommandLineOption("atlas_vk_residency_budget_bytes", std::to_string(256u * 1024 * 1024)));
    engine.read(json::object{
      {"Compositor",
       json::object{{"Show Background Bool", true},
                    {"Background Mode StringIntOption", "Gradient"},
                    {"Gradient Orientation StringIntOption", "LeftToRight"},
                    {"First Color Vec4", json::array{1., 0., 0., 1.}},
                    {"Second Color Vec4", json::array{0., 0., 1., 1.}}}}
    });
    ASSERT_TRUE(setCommandLineOption("atlas_vk_linear_script_merge_rasters", "true"));
    ASSERT_TRUE(engine.takeFixedSizeScreenShot(full, size, size));
    const QImage gradient(full);
    ASSERT_EQ(gradient.size(), reference.size());
    EXPECT_EQ(gradient.pixel(center, center), reference.pixel(center, center));
    EXPECT_GT(qRed(gradient.pixel(tile, center)), qBlue(gradient.pixel(tile, center)));
    EXPECT_GT(qBlue(gradient.pixel(size - tile, center)), qRed(gradient.pixel(size - tile, center)));
    ASSERT_TRUE(setCommandLineOption("atlas_vk_linear_script_merge_rasters", "false"));
    ASSERT_TRUE(engine.takeFixedSizeScreenShot(tiled, size, size, Z3DScreenShotType::MonoView, tile, 4));
    EXPECT_EQ(QImage(tiled).copy(tile, tile, tile, tile), gradient.copy(tile, tile, tile, tile));
    engine.read(json::object{
      {"Compositor", json::object{{"Show Background Bool", false}}}
    });
  }

  // A ray parallel to the second cylinder has no side intersection. Its
  // front cap must still produce a visible surface at the correct depth.
  engine.setOutputSize(glm::uvec2(size));
  auto camera = engine.camera().get();
  camera.setProjectionType(Z3DCamera::ProjectionType::Orthographic);
  camera.setFieldOfView(glm::radians(45.f));
  camera.setCamera({-20.f, 20.f, 80.f}, {-20.f, 20.f, 0.f}, {0.f, 1.f, 0.f});
  engine.camera().set(camera);
  const auto capFile = directory.filePath(QStringLiteral("cap.png"));
  ASSERT_TRUE(engine.takeFixedSizeScreenShot(capFile, size, size));
  const QImage cap(capFile);
  ASSERT_EQ(cap.size(), QSize(size, size));
  EXPECT_GT(qAlpha(cap.pixel(center, center)), 0);
  EXPECT_EQ(qAlpha(cap.pixel(center + 8, center)), 0);
  auto& picking = engine.globalParas().pickingManager;
  EXPECT_EQ(picking.pickingObjectAtWidgetPos({center, center}).objectId, id);
  const auto& view = engine.camera().get();
  const float depth = (view.eye().z - capZ - view.nearDist()) / (view.farDist() - view.nearDist());
  EXPECT_NEAR(picking.depthAtWidgetPos({center, center}), depth, 1e-5f);

  // The upper end now lies behind the eye, but the ray through the center
  // still hits the cylinder wall. Its proxy must survive near-plane clipping.
  camera.setProjectionType(Z3DCamera::ProjectionType::Perspective);
  camera.setCamera({-15.f, 20.f, 4.f}, {-20.f, 20.f, 0.f}, {0.f, 1.f, 0.f});
  engine.camera().set(camera);
  const auto closeFile = directory.filePath(QStringLiteral("close.png"));
  const auto closeTiles = directory.filePath(QStringLiteral("close-tiles.png"));
  ASSERT_TRUE(engine.takeFixedSizeScreenShot(closeFile, size, size));
  const QImage closeView(closeFile);
  ASSERT_EQ(closeView.size(), QSize(size, size));
  EXPECT_GT(qAlpha(closeView.pixel(center, center)), 0);
  EXPECT_EQ(picking.pickingObjectAtWidgetPos({center, center}).objectId, id);
  ASSERT_TRUE(engine.takeFixedSizeScreenShot(closeTiles, size, size, Z3DScreenShotType::MonoView, tile, 4));
  EXPECT_TRUE(QImage(closeTiles) == closeView);
}

TEST(Z3DGeometryTest, OpenGLConeSpanningTileRemainsVisible)
{
  if (qEnvironmentVariable("ATLAS_ENABLE_OPENGL_SMOKE_TEST") != QStringLiteral("1")) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_OPENGL_SMOKE_TEST=1 to run the tiled cone smoke";
  }
  runTileSpanningConeSmoke(RenderBackend::OpenGL);
}

TEST(Z3DGeometryTest, VulkanConeSpanningTileRemainsVisible)
{
  if (!vulkanSmokeEnabled()) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_VULKAN_SMOKE_TEST=1 to run the tiled cone smoke";
  }
  runTileSpanningConeSmoke(RenderBackend::Vulkan);
}

void checkSharedPointPick(Z3DRenderingEngine& engine, RenderBackend backend, glm::ivec2 hit, size_t id)
{
  struct Listener : Z3DCanvasEventListener
  {
    Listener(Z3DPickingManager& manager, bool accept)
      : picking(manager)
      , accepts(accept)
    {}
    Z3DPickingManager& picking;
    bool accepts;
    std::vector<Z3DPickingManager::PickingObject> results;
    void onEvent(QEvent* event, int, int) override
    {
      ASSERT_EQ(event->type(), QEvent::MouseButtonPress);
      const auto pos = static_cast<QMouseEvent*>(event)->pos();
      results.push_back(picking.pickingObjectAtWidgetPos({pos.x(), pos.y()}));
      event->setAccepted(accepts);
    }
  };
  auto& picking = engine.globalParas().pickingManager;
  Listener first(picking, false);
  Listener second(picking, true);
  engine.addEventListenerToFront(second);
  engine.addEventListenerToFront(first);
  auto& perf = Z3DPerfCollector::instance();
  // An accepted event must release the sample. A second press at the
  // same location gets a fresh read even when the first hit background.
  for (const auto pixel : {hit, hit, hit - glm::ivec2(0, 1), hit - glm::ivec2(0, 1)}) {
    const QPoint pos(pixel.x, pixel.y);
    QMouseEvent press(QEvent::MouseButtonPress, pos, pos, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    const auto before = perf.immediateStats();
    QCoreApplication::sendEvent(&engine, &press);
    EXPECT_TRUE(press.isAccepted());
    if (backend == RenderBackend::Vulkan) {
      EXPECT_EQ(perf.immediateStats().since(before).submissions, 1u);
    }
  }
  engine.removeEventListener(first);
  engine.removeEventListener(second);
  ASSERT_EQ(first.results.size(), 4u);
  EXPECT_EQ(first.results, second.results);
  EXPECT_EQ(first.results[0].objectId, id);
  EXPECT_EQ(first.results[1], first.results[0]);
  EXPECT_EQ(first.results[2].object, nullptr);
  EXPECT_EQ(first.results[3].object, nullptr);

  const auto miss = hit - glm::ivec2(0, 1);
  const auto before = perf.immediateStats();
  EXPECT_EQ(picking.pickingObjectAtWidgetPos(miss).object, nullptr);
  if (backend == RenderBackend::Vulkan) {
    EXPECT_EQ(perf.immediateStats().since(before).submissions, 1u);
  }
  const auto scope = picking.scopedInputEvent();
  EXPECT_EQ(picking.pickingObjectAtWidgetPos(hit).objectId, id);
  EXPECT_EQ(picking.pickingObjectAtWidgetPos(miss).object, nullptr);
  EXPECT_EQ(picking.pickingObjectAtWidgetPos(hit).objectId, id);
}

void runSubpixelGeometrySmoke(RenderBackend backend)
{
  auto ownedApplication = makeSmokeTestApplicationIfNeeded(backend);
  absl::FlagSaver flagSaver;
  ASSERT_TRUE(setCommandLineOption("atlas_perf_mode", "light"));
  absl::SetFlag(&FLAGS_atlas_default_render_backend, backend);
  QTemporaryDir directory;
  ASSERT_TRUE(directory.isValid());
  constexpr int tile = 33;
  constexpr int size = 3 * tile;
  constexpr int center = size / 2;
  // Four world units per pixel at z = 0. The line and the isolated node
  // barely cover sample centers at a tile edge. The other node falls in a gap.
  ZDoc doc;
  ZSwc swc;
  auto root = swc.appendRoot(SwcNode(1, 3, -100., 0.45, 0., 0.5, -1));
  swc.appendChild(root, SwcNode(2, 3, 100., 0.45, 0., 0.5, 1));
  swc.appendRoot(SwcNode(3, 3, -64.45, 64., 0., 0.5, -1));
  swc.appendRoot(SwcNode(4, 3, 66., 64., 0., 0.5, -1));
  const auto id = doc.swcDoc().addSwcFromMemory(std::move(swc), QStringLiteral("thin.swc"));
  Z3DRenderingEngine engine(doc);
  engine.init();
  ASSERT_EQ(static_cast<RenderBackend>(engine.globalParas().renderBackend.associatedData()), backend);
  engine.globalParas().setDevicePixelRatio(1.f);
  engine.globalParas().geometriesAAMode.select(QStringLiteral("None"));
  engine.setOutputSize(glm::uvec2(size));
  engine.read(json::object{
    {"Compositor", json::object{{"Show Axis Bool", false}, {"Show Background Bool", false}}}
  });
  json::object state;
  engine.write(id, state);
  state["Rendering Mode StringIntOption"] = "Normal";
  state["Bound Box StringIntOption"] = "No Bound Box";
  engine.read(id, state);
  auto camera = engine.camera().get();
  camera.setProjectionType(Z3DCamera::ProjectionType::Perspective);
  camera.setFieldOfView(glm::radians(45.f));
  const float distance = 2.f * size / std::tan(glm::radians(22.5f));
  camera.setCamera({0.f, 0.f, distance}, {0.f, 0.f, 0.f}, {0.f, 1.f, 0.f});
  engine.camera().set(camera);

  const auto full = directory.filePath(QStringLiteral("full.png"));
  const auto tiled = directory.filePath(QStringLiteral("tiled.png"));
  ASSERT_TRUE(engine.takeFixedSizeScreenShot(full, size, size));
  const QImage image(full);
  ASSERT_EQ(image.size(), QSize(size, size));
  auto& picking = engine.globalParas().pickingManager;
  for (const auto pixel : {glm::ivec2(tile, center), glm::ivec2(tile, tile)}) {
    EXPECT_GT(qAlpha(image.pixel(pixel.x, pixel.y)), 0);
    EXPECT_EQ(qAlpha(image.pixel(pixel.x, pixel.y - 1)), 0);
    EXPECT_EQ(picking.pickingObjectAtWidgetPos(pixel).objectId, id);
    EXPECT_GT(picking.depthAtWidgetPos(pixel), 0.f);
    EXPECT_LT(picking.depthAtWidgetPos(pixel), 1.f);
  }
  checkSharedPointPick(engine, backend, {tile, center}, id);
  EXPECT_EQ(qAlpha(image.pixel(2 * tile - 1, tile)), 0);
  EXPECT_EQ(qAlpha(image.pixel(2 * tile, tile)), 0);
  ASSERT_TRUE(engine.takeFixedSizeScreenShot(tiled, size, size, Z3DScreenShotType::MonoView, tile, 4));
  EXPECT_TRUE(QImage(tiled) == image);
}

TEST(Z3DGeometryTest, OpenGLSubpixelSphereAndCone)
{
  if (qEnvironmentVariable("ATLAS_ENABLE_OPENGL_SMOKE_TEST") != QStringLiteral("1")) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_OPENGL_SMOKE_TEST=1 to run the subpixel geometry smoke";
  }
  runSubpixelGeometrySmoke(RenderBackend::OpenGL);
}

TEST(Z3DGeometryTest, VulkanSubpixelSphereAndCone)
{
  if (!vulkanSmokeEnabled()) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_VULKAN_SMOKE_TEST=1 to run the subpixel geometry smoke";
  }
  runSubpixelGeometrySmoke(RenderBackend::Vulkan);
}

void runTiledGeometryShadingSmoke(RenderBackend backend)
{
  auto ownedApplication = makeSmokeTestApplicationIfNeeded(backend);
  absl::FlagSaver flagSaver;
  absl::SetFlag(&FLAGS_atlas_default_render_backend, backend);
  QTemporaryDir directory;
  ASSERT_TRUE(directory.isValid());

  // Large world coordinates expose errors from projecting the proxy corners.
  // Keep isolated nodes on both sides of the cut, away from the cone.
  const glm::vec3 center(35000.f);
  const glm::vec3 sphere = center + glm::vec3(24.f, -16.f, 11.f);
  const glm::vec3 retained = center + glm::vec3(-24.f, 16.f, 11.f);
  ZDoc doc;
  ZSwc swc;
  auto root = swc.appendRoot(SwcNode(1, 3, center.x - 36., center.y - 22., center.z - 7., 3., -1));
  swc.appendChild(root, SwcNode(2, 3, center.x + 36., center.y + 22., center.z + 7., 7., 1));
  swc.appendRoot(SwcNode(3, 3, sphere.x, sphere.y, sphere.z, 9., -1));
  swc.appendRoot(SwcNode(4, 3, retained.x, retained.y, retained.z, 9., -1));
  const auto id = doc.swcDoc().addSwcFromMemory(std::move(swc), QStringLiteral("taper.swc"));
  Z3DRenderingEngine engine(doc);
  engine.init();
  ASSERT_EQ(static_cast<RenderBackend>(engine.globalParas().renderBackend.associatedData()), backend);
  engine.globalParas().setDevicePixelRatio(1.f);
  engine.read(json::object{
    {"Compositor", json::object{{"Show Axis Bool", false}, {"Show Background Bool", false}}}
  });
  json::object state;
  engine.write(id, state);
  state["Rendering Mode StringIntOption"] = "Normal";
  state["Bound Box StringIntOption"] = "No Bound Box";
  engine.read(id, state);

  // Odd dimensions, partial tiles on both axes and a guard outside the image.
  constexpr int width = 173;
  constexpr int height = 113;
  constexpr int tile = 59;
  constexpr int border = 7;
  using Projection = Z3DCamera::ProjectionType;
  auto check = [&](const QString& name, Projection projection, bool stereo, const QString& aa) {
    SCOPED_TRACE(name.toStdString());
    engine.setOutputSize(glm::uvec2(width, height));
    engine.globalParas().geometriesAAMode.select(aa);
    auto camera = engine.camera().get();
    camera.setProjectionType(projection);
    camera.setFieldOfView(glm::radians(45.f));
    camera.setCamera(center + glm::vec3(0.f, 0.f, 128.f), center, {0.f, 1.f, 0.f});
    engine.camera().set(camera);
    const auto type = stereo ? Z3DScreenShotType::FullSideBySideStereoView : Z3DScreenShotType::MonoView;
    const auto full = directory.filePath(name + QStringLiteral("-full.png"));
    const auto tiled = directory.filePath(name + QStringLiteral("-tiled.png"));
    ASSERT_TRUE(engine.takeFixedSizeScreenShot(full, width, height, type));
    const QImage reference(full);
    ASSERT_EQ(reference.size(), QSize(stereo ? 2 * width : width, height));
    // Query on the rendering thread while the full-frame targets are still current.
    // Picking uses output pixels even when the color pass is supersampled.
    auto& picking = engine.globalParas().pickingManager;
    if (stereo) {
      ASSERT_NE(reference.copy(0, 0, width, height), reference.copy(width, 0, width, height));
    } else {
      ASSERT_TRUE(backend == RenderBackend::Vulkan ? picking.hasVulkanTarget() : picking.hasGlTarget());
      const glm::ivec2 background(width / 2, height / 4);
      ASSERT_EQ(qAlpha(reference.pixel(background.x, background.y)), 0);
      EXPECT_EQ(picking.pickingObjectAtWidgetPos(background), Z3DPickingManager::PickingObject{});
      EXPECT_FLOAT_EQ(picking.depthAtWidgetPos(background), 1.f);
    }
    for (int i = 0; i < (stereo ? 2 : 1); ++i) {
      const auto eye = stereo ? (i == 0 ? LeftEye : RightEye) : MonoEye;
      for (const auto& point : {center, sphere}) {
        const auto p = engine.camera().get().worldToScreen(point, {0, 0, width, height}, eye);
        const glm::ivec2 pixel(static_cast<int>(p.x), height - 1 - static_cast<int>(p.y));
        ASSERT_GT(qAlpha(reference.pixel(i * width + pixel.x, pixel.y)), 0);
        if (!stereo) {
          SCOPED_TRACE(pixel.x);
          const auto hit = picking.pickingObjectAtWidgetPos(pixel);
          EXPECT_EQ(hit.objectId, id);
          EXPECT_EQ(hit.object, &doc.swcDoc().swcPack(id));
          const auto depth = picking.depthAtWidgetPos(pixel);
          EXPECT_GT(depth, 0.f);
          EXPECT_LT(depth, 1.f);
        }
      }
    }
    if (projection == Projection::Orthographic) {
      // Change only fog on the same streams. The segment midpoint sees the
      // cone alone, and the isolated node sees the sphere alone. Use the
      // picked surface depth rather than the node center for attenuation.
      auto& parameters = engine.globalParas();
      parameters.fogTopColor.set({1.f, 0.f, 0.f});
      parameters.fogBottomColor.set({1.f, 0.f, 0.f});
      parameters.fogRange.set({32, 160});
      constexpr float density = 0.005f;
      parameters.fogDensity.set(density);
      const auto checkFog = [&](const QString& mode, auto transmission) {
        SCOPED_TRACE(mode.toStdString());
        parameters.fogMode.select(mode);
        ASSERT_TRUE(engine.takeFixedSizeScreenShot(full, width, height, type));
        const QImage fogged(full);
        ASSERT_EQ(fogged.size(), reference.size());
        const auto& view = engine.camera().get();
        const glm::ivec4 viewport(0, 0, width, height);
        for (const auto& point : {center, sphere}) {
          const auto p = view.worldToScreen(point, viewport);
          const glm::ivec2 pixel(static_cast<int>(p.x), height - 1 - static_cast<int>(p.y));
          SCOPED_TRACE(pixel.x);
          EXPECT_EQ(picking.pickingObjectAtWidgetPos(pixel).objectId, id);
          const auto depth = picking.depthAtWidgetPos(pixel);
          const auto hit = view.screenToWorld({pixel.x + 0.5f, height - pixel.y - 0.5f, depth}, viewport);
          const auto t = transmission(view.eye().z - hit.z);
          const auto clear = reference.pixelColor(pixel.x, pixel.y);
          const auto actual = fogged.pixelColor(pixel.x, pixel.y);
          ASSERT_LT(clear.red(), 200);
          EXPECT_EQ(actual.alpha(), clear.alpha());
          EXPECT_NEAR(actual.red(), clear.red() * t + 255.f * (1.f - t), 3);
        }
      };
      checkFog(QStringLiteral("Linear"), [](float z) {
        return (160.f - z) / (160.f - 32.f);
      });
      checkFog(QStringLiteral("Exponential"), [](float z) {
        return std::exp(-density * z);
      });
      checkFog(QStringLiteral("Squared Exponential"), [](float z) {
        return std::exp(-density * density * z * z);
      });
      parameters.fogMode.select(QStringLiteral("None"));
    }
    ASSERT_TRUE(engine.takeFixedSizeScreenShot(tiled, width, height, type, tile, border));
    const QImage result(tiled);
    ASSERT_EQ(result.size(), reference.size());
    for (int y = 0; y < height; ++y) {
      for (int x = 0; x < result.width(); ++x) {
        ASSERT_EQ(result.pixel(x, y), reference.pixel(x, y)) << x << ", " << y;
      }
    }
  };
  check(QStringLiteral("perspective"), Projection::Perspective, false, QStringLiteral("None"));
  check(QStringLiteral("supersampled"), Projection::Perspective, false, QStringLiteral("2x2"));
  check(QStringLiteral("orthographic"), Projection::Orthographic, false, QStringLiteral("None"));
  check(QStringLiteral("stereo"), Projection::Perspective, true, QStringLiteral("2x2"));

  // Both DDP passes and both PPLL passes must agree on the cut. Compare
  // each method to its own uncut image after restoring the same streams.
  state["Opacity Float"] = 0.5;
  engine.read(id, state);
  engine.globalParas().geometriesAAMode.select(QStringLiteral("None"));
  // An oblique view exposes changes in the eye-space proxy calculations.
  auto oblique = engine.camera().get();
  oblique.setCamera(center + glm::vec3(42.f, -13.f, 128.f), center, {0.f, 1.f, 0.f});
  engine.camera().set(oblique);
  std::vector<QString> methods{QStringLiteral("Dual Depth Peeling")};
  if (backend == RenderBackend::Vulkan) {
    methods.push_back(QStringLiteral("Per-Pixel Fragment List (PPLL Exact)"));
  }
  for (const auto& method : methods) {
    SCOPED_TRACE(method.toStdString());
    auto& transparency = engine.globalParas().transparencyMethod;
    transparency.select(method);
    ASSERT_TRUE(transparency.isSelected(method));
    const auto output = directory.filePath(method + QStringLiteral(".png"));
    ASSERT_TRUE(engine.takeFixedSizeScreenShot(output, width, height));
    const QImage uncut(output);
    ASSERT_EQ(uncut.size(), QSize(width, height));
    auto& cut = engine.globalParas().globalXCut;
    cut.setMode(ZCutSpanParameter::Mode::Normalized);
    // Activate clipping without rejecting any node center or segment midpoint.
    cut.setNormalized({0., 0.99});
    ASSERT_GT(cut.upperValue(), center.x + 36.f);
    ASSERT_LT(cut.upperValue(), cut.maximum());
    ASSERT_TRUE(engine.takeFixedSizeScreenShot(output, width, height));
    EXPECT_EQ(QImage(output), uncut);

    // SWC cuts evaluate spheres at their centers and cones at their midpoints.
    auto checkUpperCut = [&](int axis, float upper) {
      ASSERT_TRUE(engine.takeFixedSizeScreenShot(output, width, height));
      const QImage clipped(output);
      ASSERT_EQ(clipped.size(), uncut.size());
      for (const auto& point : {retained, center, sphere}) {
        const auto p = engine.camera().get().worldToScreen(point, {0, 0, width, height});
        const QPoint pixel(static_cast<int>(p.x), height - 1 - static_cast<int>(p.y));
        EXPECT_GT(qAlpha(uncut.pixel(pixel)), 0);
        EXPECT_EQ(qAlpha(clipped.pixel(pixel)), point[axis] <= upper ? qAlpha(uncut.pixel(pixel)) : 0);
      }
    };
    cut.setNormalized({0., 0.35});
    ASSERT_GT(cut.upperValue(), retained.x);
    ASSERT_LT(cut.upperValue(), center.x);
    checkUpperCut(0, cut.upperValue());
    cut.setNormalized({0., 1.});
    ASSERT_TRUE(engine.takeFixedSizeScreenShot(output, width, height));
    EXPECT_EQ(QImage(output), uncut);

    // With six local and six global planes the upper global Z cut is
    // plane twelve. Use it alone to reject the isolated nodes, then the cone.
    json::object original;
    engine.write(id, original);
    auto inner = original;
    for (const auto* key : {"X Cut FloatSpan", "Y Cut FloatSpan", "Z Cut FloatSpan"}) {
      const auto& span = original.at(key).as_array();
      inner[key] = json::array{span[0].to_number<double>() + 1., span[1].to_number<double>() - 1.};
    }
    engine.read(id, inner);
    auto& yCut = engine.globalParas().globalYCut;
    auto& zCut = engine.globalParas().globalZCut;
    for (auto* axis : {&cut, &yCut, &zCut}) {
      axis->setMode(ZCutSpanParameter::Mode::Normalized);
      axis->setNormalized({0.01, 0.99});
    }
    ASSERT_TRUE(engine.takeFixedSizeScreenShot(output, width, height));
    EXPECT_EQ(QImage(output), uncut);
    zCut.setNormalized({0.01, 0.5});
    ASSERT_GT(zCut.upperValue(), center.z);
    ASSERT_LT(zCut.upperValue(), sphere.z);
    checkUpperCut(2, zCut.upperValue());
    zCut.setNormalized({0.01, 0.25});
    ASSERT_LT(zCut.upperValue(), center.z);
    checkUpperCut(2, zCut.upperValue());
    engine.read(id, original);
    for (auto* axis : {&cut, &yCut, &zCut}) {
      axis->setNormalized({0., 1.});
    }
  }

  // Only the orientation arrows remain. Their own camera should never
  // place them behind scene fog, even when the overlay crosses tiles.
  state["Visible Bool"] = false;
  engine.read(id, state);
  engine.read(json::object{
    {"Compositor",
     json::object{{"Show Axis Bool", true},
                  {"Axis Region Ratio Float", 0.8},
                  {"Mode StringIntOption", "Arrow"},
                  {"Show Background Bool", false}}}
  });
  const auto path = directory.filePath(QStringLiteral("axis.png"));
  const auto captureAxis = [&]() {
    EXPECT_TRUE(engine.takeFixedSizeScreenShot(path, width, height, Z3DScreenShotType::MonoView, tile, border));
    return QImage(path);
  };
  const QImage axis = captureAxis();
  ASSERT_EQ(axis.size(), QSize(width, height));
  int covered = 0;
  for (int y = 0; y < height; ++y) {
    for (int x = 0; x < width; ++x) {
      covered += qAlpha(axis.pixel(x, y)) > 0;
    }
  }
  ASSERT_GT(covered, 0);
  engine.globalParas().fogMode.select(QStringLiteral("Linear"));
  EXPECT_EQ(captureAxis(), axis);
}

void setPpllTestLighting(Z3DRenderingEngine& engine)
{
  // Unit diffuse lighting makes each facing triangle contribute its vertex color.
  auto& params = engine.globalParas();
  params.fogMode.select(QStringLiteral("None"));
  params.lightCount.set(1);
  params.lightPositions.front()->set(glm::vec4(0, 0, 1, 0));
  params.lightDiffuses.front()->set(glm::vec4(1.f));
  params.lightAmbients.front()->set(glm::vec4(0.f));
  params.lightSpeculars.front()->set(glm::vec4(0.f));
  params.sceneAmbient.set(glm::vec4(0.f));
}

void runPpllScanSmoke(bool strictExport)
{
  if (!vulkanSmokeEnabled()) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_VULKAN_SMOKE_TEST=1 to run the PPLL scan smoke";
  }
  auto ownedApplication = makeSmokeTestApplicationIfNeeded();
  absl::FlagSaver flags;
  absl::SetFlag(&FLAGS_atlas_default_render_backend, RenderBackend::Vulkan);
  if (strictExport) {
    ASSERT_TRUE(setCommandLineOption("run_export_3d_animation", "true"));
    ASSERT_TRUE(setCommandLineOption("atlas_vk_residency_budget_bytes", std::to_string(256u * 1024 * 1024)));
  }
  QTemporaryDir directory;
  ASSERT_TRUE(directory.isValid());

  // The strict memory test needs three half-opaque layers covering every pixel.
  constexpr float eyeZ = 130.f;
  const float fov = glm::radians(15.f);
  ZDoc doc;
  ZMesh mesh;
  std::vector<glm::vec3> vertices;
  for (float z : {0.f, 1.f, 2.f}) {
    vertices.insert(vertices.end(),
                    {
                      {-100.f, -100.f, z},
                      {100.f,  -100.f, z},
                      {0.f,    100.f,  z}
    });
  }
  if (!strictExport) {
    // Cover two blue layers with red on the left. Project the edge a quarter
    // of the image height right of center, clear of samples even at 1x1.
    const float edge = 0.5f * (eyeZ - 2.f) * std::tan(0.5f * fov);
    vertices[6] = {-100.f, 0.f, 2.f};
    vertices[7] = {edge, -100.f, 2.f};
    vertices[8] = {edge, 100.f, 2.f};
    std::vector<glm::vec4> colors(6, glm::vec4(0, 0, 1, 1));
    colors.insert(colors.end(), 3, glm::vec4(1, 0, 0, 1));
    mesh.setColors(colors);
  }
  mesh.setVertices(std::move(vertices));
  mesh.setIndices({0, 1, 2, 3, 4, 5, 6, 7, 8});
  mesh.generateNormals();
  const auto id = doc.meshDoc().addMeshFromExternalSource(mesh, QStringLiteral("layers"), {}, json::object{});
  Z3DRenderingEngine engine(doc);
  engine.init();
  engine.read(json::object{
    {"Compositor", json::object{{"Show Axis Bool", false}, {"Show Background Bool", false}}}
  });
  json::object state;
  engine.write(id, state);
  state["Bound Box StringIntOption"] = "No Bound Box";
  state["Opacity Float"] = 0.5;
  if (!strictExport) {
    state["Color Mode StringIntOption"] = "Mesh Color";
    setPpllTestLighting(engine);
  }
  engine.read(id, state);
  engine.globalParas().geometriesAAMode.select(QStringLiteral("None"));
  engine.globalParas().transparencyMethod.select(QStringLiteral("Per-Pixel Fragment List (PPLL Exact)"));
  auto camera = engine.camera().get();
  camera.setFieldOfView(fov);
  camera.setCamera({0.f, 0.f, eyeZ}, {0.f, 0.f, 0.f}, {0.f, 1.f, 0.f});
  engine.camera().set(camera);

  const auto path = directory.filePath(QStringLiteral("layers.png"));
  if (strictExport) {
    using Manager = ZVulkanResidencyManager;
    auto& residency = engine.globalParas().scratchPool().ensureVulkanDevice().residencyManager();
    auto idleBytes = [&]() {
      uint64_t bytes = 0;
      for (const auto& report : residency.memoryReports()) {
        if (report.label == "renderer_ppll_idle") {
          EXPECT_EQ(report.resourceClass, Manager::ResourceClass::ScratchBacking);
          EXPECT_EQ(report.pinnedObjects, 0u);
          bytes += report.residentBytes;
        }
      }
      return bytes;
    };
    // One 112.5 MiB list fits, but charging a second copy plus the scan
    // buffers and render target would force unnecessary subdivision.
    constexpr int edge = 640;
    engine.globalParas().geometriesAAMode.select(QStringLiteral("2x2"));
    const ScopedLogCapture retries("ATLAS_EXPORT_REGION_RETRY", absl::LogSeverity::kInfo);
    ASSERT_TRUE(engine.takeFixedSizeScreenShot(path, edge, edge));
    const QImage original(path);
    ASSERT_EQ(original.size(), QSize(edge, edge));
    EXPECT_NEAR(qAlpha(original.pixel(0, 0)), 223, 1);
    const auto capacity = idleBytes();
    ASSERT_GT(capacity, 0u);
    auto& cut = engine.globalParas().globalZCut;
    cut.setMode(ZCutSpanParameter::Mode::Normalized);
    cut.setNormalized({0., 0.25});
    ASSERT_TRUE(engine.takeFixedSizeScreenShot(path, edge, edge));
    EXPECT_NEAR(qAlpha(QImage(path).pixel(0, 0)), 128, 1);
    EXPECT_EQ(idleBytes(), capacity);
    cut.setNormalized({0., 1.});
    ASSERT_TRUE(engine.takeFixedSizeScreenShot(path, edge, edge));
    EXPECT_EQ(QImage(path), original);
    EXPECT_EQ(retries.count(), 0u);

    (void)residency.reclaimMemory({.requestClass = Manager::ResourceClass::ScratchBacking,
                                   .requestedBytes = capacity,
                                   .reason = "ppll_idle_reclaim",
                                   .scope = Manager::ReclaimScope::RequestedClassOnly});
    EXPECT_EQ(idleBytes(), 0u);
    // Change the cut so the engine must render again after reclamation.
    cut.setNormalized({0., 0.25});
    ASSERT_TRUE(engine.takeFixedSizeScreenShot(path, edge, edge));
    EXPECT_NEAR(qAlpha(QImage(path).pixel(0, 0)), 128, 1);
    EXPECT_LT(idleBytes(), capacity);
    cut.setNormalized({0., 1.});
    ASSERT_TRUE(engine.takeFixedSizeScreenShot(path, edge, edge));
    EXPECT_EQ(idleBytes(), capacity);
    EXPECT_EQ(QImage(path), original);
    EXPECT_EQ(retries.count(), 0u);
    ASSERT_TRUE(engine.takeFixedSizeScreenShot(path, 864, 864));
    const auto subdivisions = retries.count();
    EXPECT_GT(subdivisions, 0u);
    ASSERT_TRUE(engine.takeFixedSizeScreenShot(path, edge, edge));
    EXPECT_EQ(retries.count(), subdivisions);
    EXPECT_EQ(QImage(path), original);
    return;
  }

  // At width 257 each row shifts the color transition by one scan lane.
  // The final block has just one list, bounded by the scan total. Shrinking
  // back to one pixel exercises reuse of the larger buffers.
  for (const auto size : {QSize(15, 17), QSize(16, 16), QSize(257, 257), QSize(1, 1)}) {
    SCOPED_TRACE(size.width());
    engine.setOutputSize(glm::uvec2(size.width(), size.height()));
    ASSERT_TRUE(engine.takeFixedSizeScreenShot(path, size.width(), size.height()));
    const QImage image(path);
    ASSERT_EQ(image.size(), size);
    for (int y = 0; y < size.height(); ++y) {
      for (int x = 0; x < size.width(); ++x) {
        const bool redFront = x + 0.5f < 0.5f * size.width() + 0.25f * size.height();
        const auto pixel = image.pixelColor(x, y);
        // The red layer contributes 1/2 and the blue layers behind it 3/8.
        // PNG stores straight RGB, so the red and blue fractions are 4/7 and 3/7.
        ASSERT_NEAR(pixel.alpha(), redFront ? 223 : 191, 1) << x << ", " << y;
        ASSERT_NEAR(pixel.red(), redFront ? 146 : 0, 2) << x << ", " << y;
        ASSERT_NEAR(pixel.blue(), redFront ? 109 : 255, 2) << x << ", " << y;
        ASSERT_EQ(pixel.green(), 0) << x << ", " << y;
      }
    }
  }
}

TEST(Z3DGeometryTest, VulkanPpllCoversLastPixelOfScanBlocks)
{
  runPpllScanSmoke(false);
}

TEST(Z3DGeometryTest, VulkanPpllReusesAndReclaimsCompletedFragments)
{
  runPpllScanSmoke(true);
}

TEST(Z3DGeometryTest, VulkanSubdividesTransparencyBeforeSubmission)
{
  if (!vulkanSmokeEnabled()) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_VULKAN_SMOKE_TEST=1 to run the transparency export smoke";
  }
  auto ownedApplication = makeSmokeTestApplicationIfNeeded();
  absl::FlagSaver flags;
  absl::SetFlag(&FLAGS_atlas_default_render_backend, RenderBackend::Vulkan);
  ASSERT_TRUE(setCommandLineOption("atlas_vk_residency_budget_bytes", std::to_string(256u * 1024 * 1024)));
  QTemporaryDir directory;
  ASSERT_TRUE(directory.isValid());

  // Four overlapping spheres make fragment storage dominate the PPLL count buffers.
  ZDoc doc;
  ZSwc swc;
  for (int i = 0; i < 4; ++i) {
    swc.appendRoot(SwcNode(i + 1, 3, 0., 0., 2. * i, 48., -1));
  }
  const auto id = doc.swcDoc().addSwcFromMemory(std::move(swc), QStringLiteral("transparent.swc"));
  // The opaque depth source must coexist with the peeling attachments.
  ZMesh mesh;
  mesh.setVertices(std::vector<glm::vec3>{
    {-32.f, 0.f,  60.f},
    {-12.f, 0.f,  60.f},
    {-12.f, 20.f, 60.f}
  });
  mesh.setIndices({0, 1, 2});
  mesh.generateNormals();
  const auto opaqueId = doc.meshDoc().addMeshFromExternalSource(mesh, QStringLiteral("opaque"), {}, json::object{});
  Z3DRenderingEngine engine(doc);
  engine.init();
  engine.read(json::object{
    {"Compositor", json::object{{"Show Axis Bool", false}, {"Show Background Bool", false}}}
  });
  json::object state;
  engine.write(id, state);
  state["Rendering Mode StringIntOption"] = "Normal";
  state["Bound Box StringIntOption"] = "No Bound Box";
  state["Opacity Float"] = 0.5;
  engine.read(id, state);
  json::object opaque;
  engine.write(opaqueId, opaque);
  opaque["Bound Box StringIntOption"] = "No Bound Box";
  opaque["Opacity Float"] = 1.;
  engine.read(opaqueId, opaque);
  // The scene and peeling targets fit in 256 MiB at this size. Including
  // the resolve and readback targets must trigger subdivision up front.
  constexpr int size = 1008;
  constexpr int border = 16;
  engine.setOutputSize(glm::uvec2(size));
  engine.globalParas().geometriesAAMode.select(QStringLiteral("2x2"));
  auto camera = engine.camera().get();
  camera.setFieldOfView(glm::radians(45.f));
  camera.setCamera({0.f, 0.f, 128.f}, {0.f, 0.f, 0.f}, {0.f, 1.f, 0.f});
  engine.camera().set(camera);

  for (const auto& mode :
       {QStringLiteral("Dual Depth Peeling"), QStringLiteral("Per-Pixel Fragment List (PPLL Exact)")}) {
    SCOPED_TRACE(mode.toStdString());
    engine.globalParas().transparencyMethod.select(mode);
    const auto output = directory.filePath(mode + QStringLiteral(".png"));
    const auto reference = directory.filePath(mode + QStringLiteral("-reference.png"));
    constexpr auto mono = Z3DScreenShotType::MonoView;
    const ScopedLogCapture retries("ATLAS_EXPORT_REGION_RETRY", absl::LogSeverity::kInfo);
    const ScopedLogCapture preflight("dual depth peeling preflight", absl::LogSeverity::kInfo);
    ASSERT_TRUE(engine.takeFixedSizeScreenShot(output, size, size, mono, size, border));
    ASSERT_GT(retries.count(), 0u);
    EXPECT_EQ(preflight.count() > 0, mode == QStringLiteral("Dual Depth Peeling"));
    const QImage image(output);
    ASSERT_EQ(image.size(), QSize(size, size));
    EXPECT_GT(image.pixelColor(size / 2, size / 2).alpha(), 0);
    // Same device, same child projections, now directly requested by the caller.
    ASSERT_TRUE(engine.takeFixedSizeScreenShot(reference, size, size, mono, size / 2, border));
    EXPECT_EQ(QImage(reference), image);
  }

  // Two equal parent tiles fit the scratch estimate, but the opaque mesh
  // also needs a vertex arena. Only the first attempt should draw it before
  // subdividing. Raising the budget must immediately allow the parent again.
  engine.globalParas().transparencyMethod.select(QStringLiteral("Dual Depth Peeling"));
  constexpr int tile = 944;
  const auto capture = [&](const QString& name, int edge) {
    return engine
      .takeFixedSizeScreenShot(directory.filePath(name), tile * 2, tile, Z3DScreenShotType::MonoView, edge, border);
  };
  const ScopedLogCapture retries("ATLAS_EXPORT_REGION_RETRY", absl::LogSeverity::kInfo);
  const ScopedLogCapture preflight("dual depth peeling preflight", absl::LogSeverity::kInfo);
  ASSERT_TRUE(capture(QStringLiteral("retry.png"), tile));
  EXPECT_EQ(retries.count(), 2u);
  EXPECT_EQ(preflight.count(), 1u);
  ASSERT_TRUE(capture(QStringLiteral("children.png"), tile / 2));
  EXPECT_EQ(QImage(directory.filePath(QStringLiteral("retry.png"))),
            QImage(directory.filePath(QStringLiteral("children.png"))));
  // The full tile now fits with the opaque mesh and the previous output,
  // but retaining every peel attachment through resolve would evict geometry.
  ASSERT_TRUE(setCommandLineOption("run_export_3d_scene", "true"));
  ASSERT_TRUE(setCommandLineOption("atlas_vk_residency_budget_bytes", std::to_string(288u * 1024 * 1024)));
  ASSERT_TRUE(capture(QStringLiteral("tight.png"), tile));
  EXPECT_EQ(retries.count(), 2u);
  auto* backend = dynamic_cast<Z3DRendererVulkanBackend*>(engine.compositor().rendererBase().backend());
  ASSERT_NE(backend, nullptr);
  uint64_t retained = 0;
  for (const auto& report : backend->device().residencyManager().memoryReports()) {
    if (report.resourceClass == ZVulkanResidencyManager::ResourceClass::StaticGeometry) {
      retained += report.residentBytes;
    }
  }
  EXPECT_GT(retained, 0u);
  ASSERT_TRUE(setCommandLineOption("atlas_vk_residency_budget_bytes", std::to_string(512u * 1024 * 1024)));
  ASSERT_TRUE(capture(QStringLiteral("larger-budget.png"), tile));
  EXPECT_EQ(retries.count(), 2u);
  EXPECT_EQ(QImage(directory.filePath(QStringLiteral("tight.png"))),
            QImage(directory.filePath(QStringLiteral("larger-budget.png"))));
}

TEST(Z3DGeometryTest, OpenGLTiledSphereAndConeShading)
{
  if (qEnvironmentVariable("ATLAS_ENABLE_OPENGL_SMOKE_TEST") != QStringLiteral("1")) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_OPENGL_SMOKE_TEST=1 to run the tiled geometry smoke";
  }
  runTiledGeometryShadingSmoke(RenderBackend::OpenGL);
}

TEST(Z3DGeometryTest, VulkanTiledSphereAndConeShading)
{
  if (!vulkanSmokeEnabled()) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_VULKAN_SMOKE_TEST=1 to run the tiled geometry smoke";
  }
  runTiledGeometryShadingSmoke(RenderBackend::Vulkan);
}

void runSwcClippingSmoke(RenderBackend backend)
{
  auto app = makeSmokeTestApplicationIfNeeded(backend);
  absl::FlagSaver flags;
  absl::SetFlag(&FLAGS_atlas_default_render_backend, backend);
  QTemporaryDir directory;
  ASSERT_TRUE(directory.isValid());
  ZDoc doc;
  ZSwc swc;
  // A distant sphere, a close one under the left eye and an offscreen
  // segment crossing the eye plane all belong to the same bounding box.
  swc.appendRoot(SwcNode(1, 3, 20., 0., 0., 8., -1));
  swc.appendRoot(SwcNode(2, 3, -10., 0., 592., 1., -1));
  auto root = swc.appendRoot(SwcNode(3, 3, 80., 0., 590., 1., -1));
  swc.appendChild(root, SwcNode(4, 3, 80., 0., 610., 1., 3));
  const auto id = doc.swcDoc().addSwcFromMemory(std::move(swc), QStringLiteral("clipping.swc"));
  Z3DRenderingEngine engine(doc);
  engine.init();
  ASSERT_EQ(static_cast<RenderBackend>(engine.globalParas().renderBackend.associatedData()), backend);
  constexpr int size = 129;
  constexpr int center = size / 2;
  engine.setOutputSize(glm::uvec2(size));
  engine.globalParas().setDevicePixelRatio(1.f);
  engine.globalParas().geometriesAAMode.select(QStringLiteral("None"));
  engine.read(json::object{
    {"Compositor", json::object{{"Show Axis Bool", false}, {"Show Background Bool", false}}}
  });
  json::object state;
  engine.write(id, state);
  state["Rendering Mode StringIntOption"] = "Normal";
  state["Bound Box StringIntOption"] = "No Bound Box";
  engine.read(id, state);

  auto camera = engine.camera().get();
  camera.setProjectionType(Z3DCamera::ProjectionType::Perspective);
  camera.setFieldOfView(glm::radians(45.f));
  camera.setCamera({20.f, 0.f, 600.f}, {20.f, 0.f, 0.f}, {0.f, 1.f, 0.f});
  camera.resetCameraNearFarPlane(engine.boundBoxOfObjs({id}));
  engine.camera().set(camera);
  const auto output = directory.filePath(QStringLiteral("clipping.png"));
  const auto checkPicking = [&](float frontDistance) {
    ASSERT_TRUE(engine.takeFixedSizeScreenShot(output, size, size));
    const auto& view = engine.camera().get();
    EXPECT_FLOAT_EQ(view.farDist(), camera.farDist());
    auto& picking = engine.globalParas().pickingManager;
    EXPECT_EQ(picking.pickingObjectAtWidgetPos({center, center}).objectId, id);
    const float depth = (1.f - view.nearDist() / frontDistance) * view.farDist() / (view.farDist() - view.nearDist());
    const float pickedDepth = picking.depthAtWidgetPos({center, center});
    EXPECT_NEAR(pickedDepth, depth, 1e-5f);
    const auto world = view.screenToWorld({center + 0.5f, center + 0.5f, pickedDepth}, {0, 0, size, size});
    EXPECT_NEAR(world.z, view.eye().z - frontDistance, 1e-3f);
    // The topmost covered row detects a one-pixel Y error in either picking path.
    const QImage image(output);
    ASSERT_FALSE(image.isNull());
    int y = 0;
    while (y < size && !qAlpha(image.pixel(center, y))) {
      ++y;
    }
    ASSERT_LT(y, size);
    EXPECT_EQ(picking.pickingObjectAtWidgetPos({center, y}).objectId, id);
    EXPECT_LT(picking.depthAtWidgetPos({center, y}), 1.f);
    const auto hits = picking.sortPickingObjectsByDistanceToPos({center, y}, 0, true);
    ASSERT_EQ(hits.size(), 1u);
    EXPECT_EQ(hits.front().objectId, id);
    EXPECT_FLOAT_EQ(picking.depthAtWidgetPos({center, 0}), 1.f);
  };
  checkPicking(592.f);
  const float tightened = engine.camera().get().nearDist();
  EXPECT_GT(tightened, 100.f);

  const QImage distant(output);
  // Both changes take place without moving the camera. Drawing the box
  // needs the full range. Translating the tree puts the close node on axis.
  state["Bound Box StringIntOption"] = "Bound Box";
  engine.read(id, state);
  ASSERT_TRUE(engine.takeFixedSizeScreenShot(output, size, size));
  EXPECT_FLOAT_EQ(engine.camera().get().nearDist(), camera.nearDist());
  state["Bound Box StringIntOption"] = "No Bound Box";
  auto& transform = state.at("Coord Transform 3DTransform").as_object();
  transform["Translation Vec3"] = json::value_from(glm::vec3(30.f, 0.f, 0.f));
  engine.read(id, state);
  checkPicking(7.f);
  const QImage nearby(output);
  transform["Translation Vec3"] = json::value_from(glm::vec3(0.f));
  engine.read(id, state);
  checkPicking(592.f);
  EXPECT_FLOAT_EQ(engine.camera().get().nearDist(), tightened);

  // The camera track precedes the transform. Clipping must see the final
  // transform before the first tile and tighten again on the return frame.
  {
    // At this distance from the center only the close sphere is visible.
    constexpr int sampleX = center + 10;
    ASSERT_EQ(qAlpha(distant.pixel(sampleX, center)), 0);
    ASSERT_GT(qAlpha(nearby.pixel(sampleX, center)), 0);
    Z3DAnimation animation(doc);
    animation.bindView(&engine);
    animation.addKeyFrame(0.);
    transform["Translation Vec3"] = json::value_from(glm::vec3(30.f, 0.f, 0.f));
    engine.read(id, state);
    animation.addKeyFrame(1.);
    transform["Translation Vec3"] = json::value_from(glm::vec3(0.f));
    engine.read(id, state);
    animation.addKeyFrame(2.);
    QSignalSpy errors(&engine, &Z3DRenderingEngine::renderingError);
    constexpr int movieSize = size + 1; // Even dimensions for animation export.
    for (int tileSize : {movieSize, 80}) {
      SCOPED_TRACE(tileSize);
      QTemporaryDir frames;
      ASSERT_TRUE(frames.isValid());
      const QString folder = frames.path();
      engine.export3DAnimation(&animation,
                               {},
                               1,
                               0,
                               3,
                               glm::ivec2(movieSize),
                               true,
                               Z3DScreenShotType::MonoView,
                               &folder,
                               true,
                               tileSize,
                               16);
      ASSERT_TRUE(errors.isEmpty());
      const auto files = QDir(folder).entryList({QStringLiteral("*.png")}, QDir::Files);
      ASSERT_EQ(files.size(), 3);
      for (int i = 0; i < 3; ++i) {
        const QImage image(frames.filePath(files[i]));
        ASSERT_EQ(image.size(), QSize(movieSize, movieSize));
        EXPECT_GT(qAlpha(image.pixel(center, center)), 0);
        EXPECT_EQ(qAlpha(image.pixel(sampleX, center)) > 0, i == 1);
      }
      EXPECT_FLOAT_EQ(engine.camera().get().nearDist(), tightened);
    }
  }

  auto& pack = doc.swcDoc().swcPack(id);
  pack.setSelectedNodes({pack.rootNodes().front()});
  EXPECT_FLOAT_EQ(engine.camera().get().nearDist(), camera.nearDist());
  pack.setSelectedNodes({});
  EXPECT_FLOAT_EQ(engine.camera().get().nearDist(), tightened);

  // An edit can change the closest surface independently of camera movement.
  // Put the close isolated root beyond the first search group.
  ZSwc edited;
  for (int i = 1; i <= 256; ++i) {
    edited.appendRoot(SwcNode(i, 3, 80., double(i), 0., 8., -1));
  }
  edited.appendRoot(SwcNode(257, 3, 20., 0., 592., 1., -1));
  pack.replaceSwcWithUndo(QStringLiteral("Add nearby node"), std::move(edited));
  checkPicking(7.f);
  pack.undoStack()->undo();
  checkPicking(592.f);
  EXPECT_FLOAT_EQ(engine.camera().get().nearDist(), tightened);

  // The 600-unit convergence distance places the left eye at x = -10.
  // The close node is outside the central frustum and fills the left center.
  engine.camera().setCamera({0.f, 0.f, 600.f}, {0.f, 0.f, 0.f}, {0.f, 1.f, 0.f});
  const auto stereo = Z3DScreenShotType::FullSideBySideStereoView;
  ASSERT_TRUE(engine.takeFixedSizeScreenShot(output, size, size, stereo));
  const QImage reference(output);
  ASSERT_EQ(reference.size(), QSize(2 * size, size));
  EXPECT_GT(qAlpha(reference.pixel(center, center)), 0);
  EXPECT_EQ(qAlpha(reference.pixel(size + center, center)), 0);
  // Stereo has one picking target. It must describe the right eye, even
  // when the previous mono frame and the left eye both hit the tree.
  auto& picking = engine.globalParas().pickingManager;
  EXPECT_EQ(picking.objectAtWidgetPos({center, center}), nullptr);
  EXPECT_EQ(picking.depthAtWidgetPos({center, center}), 1.f);
  const auto tiled = directory.filePath(QStringLiteral("clipping-tiles.png"));
  ASSERT_TRUE(engine.takeFixedSizeScreenShot(tiled, size, size, stereo, 65, 4));
  EXPECT_EQ(QImage(tiled), reference);

  // The first triangle covers the center even though its vertices and box
  // center are offscreen. The closer triangle makes a single mesh box too
  // broad to advance the near plane, but lies entirely beyond the right eye.
  engine.camera().set(camera);
  ZMesh mesh;
  mesh.setVertices(std::vector<glm::vec3>{
    {16.f,  -4.f, 597.f  },
    {24.f,  -4.f, 597.f  },
    {20.f,  16.f, 597.f  },
    {98.f,  -1.f, 599.75f},
    {102.f, -1.f, 599.75f},
    {100.f, 1.f,  599.75f}
  });
  mesh.setIndices({0, 1, 2, 3, 4, 5});
  mesh.generateNormals();
  const auto meshId = doc.meshDoc().addMeshFromExternalSource(mesh, QStringLiteral("near mesh"), {}, json::object{});
  const float meshNear = engine.camera().get().nearDist();
  EXPECT_GT(meshNear, camera.nearDist());
  EXPECT_LT(meshNear, 3.f);
  EXPECT_FLOAT_EQ(engine.camera().get().farDist(), camera.farDist());
  ASSERT_TRUE(engine.takeFixedSizeScreenShot(output, size, size));
  EXPECT_EQ(engine.globalParas().pickingManager.pickingObjectAtWidgetPos({center, center}).objectId, meshId);

  // The mesh now covers only the left eye. Reusing a mono-only near plane
  // would leave that eye looking through the mesh at the distant sphere.
  json::object meshState;
  engine.write(meshId, meshState);
  auto& meshTransform = meshState.at("Coord Transform 3DTransform").as_object();
  meshTransform["Translation Vec3"] = json::value_from(glm::vec3(-10.f, 0.f, 0.f));
  engine.read(meshId, meshState);
  EXPECT_FLOAT_EQ(engine.camera().get().nearDist(), meshNear);
  ASSERT_TRUE(engine.takeFixedSizeScreenShot(output, size, size, stereo));
  const QImage stereoMesh(output);
  EXPECT_GT(qAlpha(stereoMesh.pixel(center + 20, center)), 0);
  EXPECT_EQ(qAlpha(stereoMesh.pixel(size + center + 20, center)), 0);
  ASSERT_TRUE(engine.takeFixedSizeScreenShot(tiled, size, size, stereo, 65, 4));
  EXPECT_EQ(QImage(tiled), stereoMesh);

  meshTransform["Translation Vec3"] = json::value_from(glm::vec3(-40.f, 0.f, 0.f));
  engine.read(meshId, meshState);
  EXPECT_FLOAT_EQ(engine.camera().get().nearDist(), tightened);
  meshState["Wireframe Option StringIntOption"] = "With Wireframe";
  engine.read(meshId, meshState);
  EXPECT_FLOAT_EQ(engine.camera().get().nearDist(), camera.nearDist());
  meshState["Wireframe Option StringIntOption"] = "No Wireframe";
  engine.read(meshId, meshState);
  EXPECT_FLOAT_EQ(engine.camera().get().nearDist(), tightened);
  meshState["Glow Bool"] = true;
  engine.read(meshId, meshState);
  EXPECT_FLOAT_EQ(engine.camera().get().nearDist(), camera.nearDist());
  meshState["Glow Bool"] = false;
  engine.read(meshId, meshState);
  EXPECT_FLOAT_EQ(engine.camera().get().nearDist(), tightened);

  // Aliases have independent transforms. Replacing two triangles with one
  // changes both filters, which receive their notifications in sequence.
  const auto alias = doc.meshDoc().makeAlias(meshId);
  EXPECT_FLOAT_EQ(engine.camera().get().nearDist(), meshNear);
  ZMesh replacement;
  replacement.setVertices(std::vector<glm::vec3>{
    {56, -4, 597},
    {64, -4, 597},
    {60, 4,  597}
  });
  replacement.generateNormals();
  doc.meshDoc().replaceMeshGeometry(meshId, replacement);
  EXPECT_FLOAT_EQ(engine.camera().get().nearDist(), meshNear);
  ASSERT_TRUE(engine.takeFixedSizeScreenShot(output, size, size));
  EXPECT_EQ(engine.globalParas().pickingManager.pickingObjectAtWidgetPos({center, center}).objectId, meshId);
  doc.setObjVisible(meshId, false);
  EXPECT_FLOAT_EQ(engine.camera().get().nearDist(), tightened);
  doc.setObjVisible(alias, false);
  checkPicking(592.f);
  EXPECT_FLOAT_EQ(engine.camera().get().nearDist(), tightened);
}

TEST(Z3DGeometryTest, OpenGLSwcClippingProtectsStereoAndPicking)
{
  if (qEnvironmentVariable("ATLAS_ENABLE_OPENGL_SMOKE_TEST") != QStringLiteral("1")) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_OPENGL_SMOKE_TEST=1 to run the SWC clipping smoke";
  }
  runSwcClippingSmoke(RenderBackend::OpenGL);
}

TEST(Z3DGeometryTest, VulkanSwcClippingProtectsStereoAndPicking)
{
  if (!vulkanSmokeEnabled()) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_VULKAN_SMOKE_TEST=1 to run the SWC clipping smoke";
  }
  runSwcClippingSmoke(RenderBackend::Vulkan);
}

void runSwcScaleSmoke(RenderBackend backend)
{
  auto app = makeSmokeTestApplicationIfNeeded(backend);
  absl::FlagSaver flags;
  absl::SetFlag(&FLAGS_atlas_default_render_backend, backend);
  QTemporaryDir directory;
  ASSERT_TRUE(directory.isValid());
  ZDoc doc;
  ZSwc swc;
  swc.appendRoot(SwcNode(1, 3, 0., 0., 0., 10., -1));
  const auto id = doc.swcDoc().addSwcFromMemory(std::move(swc), QStringLiteral("scale.swc"));
  Z3DRenderingEngine engine(doc);
  engine.init();
  ASSERT_EQ(static_cast<RenderBackend>(engine.globalParas().renderBackend.associatedData()), backend);
  constexpr int size = 129;
  constexpr int center = size / 2;
  engine.setOutputSize(glm::uvec2(size));
  engine.globalParas().setDevicePixelRatio(1.f);
  engine.globalParas().geometriesAAMode.select(QStringLiteral("None"));
  engine.read(json::object{
    {"Compositor", json::object{{"Show Axis Bool", false}, {"Show Background Bool", false}}}
  });
  engine.camera().setCamera({0.f, 0.f, 100.f}, {0.f, 0.f, 0.f}, {0.f, 1.f, 0.f});
  json::object state;
  engine.write(id, state);
  state["Rendering Mode StringIntOption"] = "Normal";
  state["Bound Box StringIntOption"] = "No Bound Box";
  engine.read(id, state);
  const auto output = directory.filePath(QStringLiteral("sphere.png"));
  const auto checkSurface = [&](float radius) {
    ASSERT_TRUE(engine.takeFixedSizeScreenShot(output, size, size));
    const auto& view = engine.camera().get();
    EXPECT_LT(view.nearDist(), 100.f - radius);
    EXPECT_GT(view.farDist(), 100.f + radius);
    auto& picking = engine.globalParas().pickingManager;
    EXPECT_EQ(picking.pickingObjectAtWidgetPos({center, center}).objectId, id);
    const float depth =
      (1.f - view.nearDist() / (100.f - radius)) * view.farDist() / (view.farDist() - view.nearDist());
    EXPECT_NEAR(picking.depthAtWidgetPos({center, center}), depth, 1e-5f);
  };
  checkSurface(10.f);
  const QImage reference(output);
  ASSERT_FALSE(reference.isNull());
  // Scaling only the centers along Z leaves this sphere at the origin unchanged.
  auto& transform = state.at("Coord Transform 3DTransform").as_object();
  transform["Scale Vec3"] = json::value_from(glm::vec3(1.f, 1.f, .1f));
  engine.read(id, state);
  checkSurface(10.f);
  EXPECT_EQ(QImage(output), reference);

  // Editing uses a separate drawing mode and must also respect the size control.
  state["Rendering Mode StringIntOption"] = "Sphere";
  state["Size Scale Float"] = 1.5;
  engine.read(id, state);
  checkSurface(15.f);

  // Move a single node between the outer columns of a 3x3 grid. Only
  // its world-space radius reaches the center tile. Empty tiles before
  // and after the node must stay clear even when an entire layer is skipped.
  constexpr int tile = size / 3;
  const auto tiled = directory.filePath(QStringLiteral("sphere-tiles.png"));
  state["Rendering Mode StringIntOption"] = "Normal";
  state["Size Scale Float"] = 1.;
  transform["Scale Vec3"] = json::value_from(glm::vec3(.1f));
  engine.globalParas().transparencyMethod.select(backend == RenderBackend::Vulkan
                                                   ? QStringLiteral("Per-Pixel Fragment List (PPLL Exact)")
                                                   : QStringLiteral("Dual Depth Peeling"));
  for (bool onTop : {false, true}) {
    SCOPED_TRACE(onTop);
    state["Stay On Top Bool"] = onTop;
    state["Opacity Float"] = onTop ? 0.5 : 1.;
    for (int side : {-1, 1}) {
      SCOPED_TRACE(side);
      transform["Translation Vec3"] = json::value_from(glm::vec3(side * 20.f, 0.f, 0.f));
      engine.read(id, state);
      ASSERT_TRUE(engine.takeFixedSizeScreenShot(output, size, size));
      const QImage full(output);
      ASSERT_EQ(full.size(), QSize(size, size));
      const int edge = center + side * (tile / 2);
      EXPECT_NEAR(qAlpha(full.pixel(edge, center)), onTop ? 128 : 255, 1);
      EXPECT_EQ(qAlpha(full.pixel(center, center)), 0);
      EXPECT_EQ(engine.globalParas().pickingManager.pickingObjectAtWidgetPos({edge, center}).objectId, id);
      const auto nearPlane = engine.camera().get().nearDist();
      ASSERT_TRUE(engine.takeFixedSizeScreenShot(tiled, size, size, Z3DScreenShotType::MonoView, tile, 4));
      EXPECT_EQ(QImage(tiled), full);
      EXPECT_FLOAT_EQ(engine.camera().get().nearDist(), nearPlane);
    }
  }
}

TEST(Z3DGeometryTest, OpenGLSwcClippingPreservesWorldRadii)
{
  if (qEnvironmentVariable("ATLAS_ENABLE_OPENGL_SMOKE_TEST") != QStringLiteral("1")) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_OPENGL_SMOKE_TEST=1 to run the SWC scaling smoke";
  }
  runSwcScaleSmoke(RenderBackend::OpenGL);
}

TEST(Z3DGeometryTest, VulkanSwcClippingPreservesWorldRadii)
{
  if (!vulkanSmokeEnabled()) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_VULKAN_SMOKE_TEST=1 to run the SWC scaling smoke";
  }
  runSwcScaleSmoke(RenderBackend::Vulkan);
}

void runQueuedSwcAnimationSmoke(RenderBackend backend)
{
  auto app = makeSmokeTestApplicationIfNeeded(backend);
  absl::FlagSaver flags;
  absl::SetFlag(&FLAGS_atlas_default_render_backend, backend);
  QTemporaryDir directory;
  ASSERT_TRUE(directory.isValid());
  ZDoc doc;
  ZSwc swc;
  swc.appendRoot(SwcNode(1, 3, 0., 0., 0., 8., -1));
  swc.appendRoot(SwcNode(2, 3, -30., 0., 592., 1., -1));
  const auto id = doc.swcDoc().addSwcFromMemory(std::move(swc), QStringLiteral("scrub.swc"));

  QThread thread;
  auto* engine = new Z3DRenderingEngine(doc);
  engine->moveToThread(&thread);
  QObject::connect(&thread, &QThread::finished, engine, &QObject::deleteLater);
  thread.start();
  const auto cleanup = folly::makeGuard([&] {
    QMetaObject::invokeMethod(engine,
                              &Z3DRenderingEngine::drainVulkanFrameExecutorForTeardown,
                              Qt::BlockingQueuedConnection);
    thread.quit();
    thread.wait();
  });
  constexpr int size = 129;
  const auto output = directory.filePath(QStringLiteral("scrub.png"));
  const auto capture = [&] {
    EXPECT_TRUE(engine->takeFixedSizeScreenShot(output, size, size));
    return QImage(output);
  };
  QMetaObject::invokeMethod(
    engine,
    [&] {
      engine->init();
      ASSERT_EQ(static_cast<RenderBackend>(engine->globalParas().renderBackend.associatedData()), backend);
      engine->setOutputSize(glm::uvec2(size));
      engine->globalParas().setDevicePixelRatio(1.f);
      engine->globalParas().geometriesAAMode.select(QStringLiteral("None"));
    },
    Qt::BlockingQueuedConnection);

  // At B the transform brings the nearby node onto the moving camera's axis.
  Z3DAnimation animation(doc);
  animation.bindView(engine);
  std::array<Z3DCamera, 2> cameras;
  std::array<QImage, 2> images;
  for (int i : {0, 1}) {
    QMetaObject::invokeMethod(
      engine,
      [&] {
        json::object state;
        engine->write(id, state);
        state["Rendering Mode StringIntOption"] = "Normal";
        state["Bound Box StringIntOption"] = "No Bound Box";
        auto& transform = state.at("Coord Transform 3DTransform").as_object();
        transform["Translation Vec3"] = json::value_from(glm::vec3(32.f * i, 0.f, 0.f));
        engine->read(id, state);
        engine->camera().setCamera({2.f * i, 0.f, 600.f + i}, {2.f * i, 0.f, 0.f}, {0.f, 1.f, 0.f});
        images[i] = capture();
        cameras[i] = engine->camera().get();
      },
      Qt::BlockingQueuedConnection);
    ASSERT_FALSE(images[i].isNull());
    ASSERT_TRUE(animation.addKeyFrame(i));
  }
  ASSERT_GT(cameras[0].nearDist(), cameras[1].nearDist());
  ASSERT_NE(images[0], images[1]);

  QSemaphore resume;
  QSemaphore observed;
  const auto scrub = [&](int i) {
    animation.setCurrentTime(i);
    QMetaObject::invokeMethod(
      engine,
      [&, i] {
        const auto& view = engine->camera().get();
        EXPECT_EQ(view.eye(), cameras[i].eye());
        EXPECT_FLOAT_EQ(view.nearDist(), cameras[i].nearDist());
        EXPECT_FLOAT_EQ(view.farDist(), cameras[i].farDist());
        EXPECT_EQ(capture(), images[i]);
        observed.release();
      },
      Qt::QueuedConnection);
  };
  // Queue all three seeks behind a busy engine. An immediate key capture
  // must see the last A, even though the engine started at B.
  QMetaObject::invokeMethod(
    engine,
    [&] {
      EXPECT_TRUE(resume.tryAcquire(1, 5000)) << "Scrubbing must not block the UI on the engine";
    },
    Qt::QueuedConnection);
  scrub(0);
  scrub(1);
  scrub(0);
  resume.release();
  ASSERT_TRUE(animation.addKeyFrame(0.));
  EXPECT_EQ(observed.available(), 3);
  scrub(1);
  scrub(0);
  QMetaObject::invokeMethod(engine, [] {}, Qt::BlockingQueuedConnection);
  EXPECT_EQ(observed.available(), 5);
}

TEST(Z3DGeometryTest, OpenGLQueuedSwcScrubAndKeyCapture)
{
  if (qEnvironmentVariable("ATLAS_ENABLE_OPENGL_SMOKE_TEST") != QStringLiteral("1")) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_OPENGL_SMOKE_TEST=1 to run the SWC timeline smoke";
  }
  runQueuedSwcAnimationSmoke(RenderBackend::OpenGL);
}

TEST(Z3DGeometryTest, VulkanQueuedSwcScrubAndKeyCapture)
{
  if (!vulkanSmokeEnabled()) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_VULKAN_SMOKE_TEST=1 to run the SWC timeline smoke";
  }
  runQueuedSwcAnimationSmoke(RenderBackend::Vulkan);
}

TEST(Z3DGeometryTest, SwcAppendKeepsIdsAndSelectionAcrossForkUndo)
{
  auto app = makeSmokeTestApplicationIfNeeded();
  ZDoc doc;
  ZSwc swc;
  auto root = swc.appendRoot(SwcNode(1, 0, 0, 0, 0, 1, -1));
  swc.appendChild(root, SwcNode(std::numeric_limits<int64_t>::max(), 0, 1, 0, 0, 1, 1));
  const auto id = doc.swcDoc().addUnsavedTrace(std::move(swc));
  auto& pack = doc.swcDoc().swcPack(id);
  pack.setLocked(false);
  ASSERT_EQ(pack.decomposedNodes().size(), 2u);
  pack.setSelectedNodes({pack.decomposedNodes()[1]});
  const SwcNode point(0, 0, 2, 1, 0, 1);
  pack.appendNodes({
    {0, point},
    {2, point},
    {1, point},
    {2, point}
  });
  ASSERT_EQ(pack.undoStack()->count(), 1);
  const auto verify = [&] {
    ASSERT_EQ(pack.decomposedNodes().size(), 6u);
    std::set<int64_t> ids;
    for (auto it = pack.swc().begin(); it != pack.swc().end(); ++it) {
      EXPECT_GT(it->id, 0);
      EXPECT_TRUE(ids.insert(it->id).second);
      EXPECT_EQ(it->parentID, ZSwc::parentID(it));
    }
    EXPECT_EQ(pack.swc().begin()->id, 1);
    ASSERT_EQ(pack.selectedNodes().size(), 1u);
    EXPECT_EQ((*pack.selectedNodes().begin())->id, std::numeric_limits<int64_t>::max());
  };
  verify();
  pack.undoStack()->undo();
  ASSERT_EQ(pack.decomposedNodes().size(), 2u);
  pack.undoStack()->redo();
  verify();
}

TEST(Z3DGeometryTest, SwcSeedTracePreservesConcurrentEdits)
{
  auto app = makeSmokeTestApplicationIfNeeded();
  QTemporaryDir dir;
  ASSERT_TRUE(dir.isValid());
  const auto path = dir.filePath(QStringLiteral("tube.tif"));
  ZImg signal(ZImgInfo(64, 128, 32));
  signal.fill(0);
  for (int z = 0; z < 32; ++z) {
    for (int y = 16; y < 112; ++y) {
      for (int x = 0; x < 64; ++x) {
        const int d2 = (x - 32) * (x - 32) + (z - 16) * (z - 16);
        signal.setValue(std::round(240 * std::exp(-d2 / 12.)), x, y, z);
      }
    }
  }
  signal.save(path, FileFormat::Tiff);
  ZDoc doc;
  QString error;
  const auto imageId =
    doc.imgDoc().loadFile(json::value_from(ZImgSource(path, ZImgRegion(), 0, FileFormat::Tiff)), error);
  ASSERT_NE(imageId, 0u) << error.toStdString();
  doc.traceSettings().setZToXYRatioOverrideForSelection(imageId, 0, 1.);
  ZSwc tree;
  auto root = tree.appendRoot(SwcNode(1, 1, 32, 4, 16, 2));
  tree.appendChild(root, SwcNode(2, 0, 32, 19, 16, 2));
  const auto id = doc.swcDoc().addUnsavedTrace(std::move(tree));
  auto& pack = doc.swcDoc().swcPack(id);
  pack.setLocked(false);
  QTimer dismiss;
  QObject::connect(&dismiss, &QTimer::timeout, [&] {
    if (auto* message = qobject_cast<QMessageBox*>(QApplication::activeModalWidget())) {
      ADD_FAILURE() << message->text().toStdString();
      message->reject();
    }
  });
  dismiss.start(100);
  using State = ZBackgroundTask::State;
  const SeedTraceTarget target{id, &pack};
  const auto start = [&] {
    startSeedTraceInteractive(doc,
                              QStringLiteral("Trace"),
                              imageId,
                              doc.imgDoc().imgPackShared(imageId),
                              0,
                              0,
                              {32, 64, 16},
                              {},
                              target,
                              false);
    EXPECT_TRUE(doc.traceSettings().traceInProgress());
  };
  const auto completed = [&](State expected) {
    return QTest::qWaitFor(
             [&] {
               return !doc.traceSettings().traceInProgress();
             },
             10000) &&
           !doc.backgroundTaskManager().tasks().empty() &&
           doc.backgroundTaskManager().tasks().back()->state() == expected;
  };
  // The worker always queues completion to this thread. Apply the competing
  // edit before processing events, regardless of how fast the tracer runs.
  start();
  pack.appendNodes({
    {0, SwcNode(3, 0, 26, 6, 16, 2)}
  });
  const auto revision = pack.nodeRevision();
  EXPECT_TRUE(completed(State::Cancelled));
  EXPECT_EQ(pack.nodeRevision(), revision);
  EXPECT_EQ(pack.undoStack()->index(), 1);
  ASSERT_EQ(pack.swc().size(), 3u);
  EXPECT_EQ(pack.decomposedNodes().back()->x, 26.);
  start();
  pack.undoStack()->undo();
  ASSERT_TRUE(completed(State::Cancelled));
  EXPECT_TRUE(pack.undoStack()->canRedo());

  start();
  pack.setLocked(true);
  ASSERT_TRUE(completed(State::Cancelled));
  EXPECT_EQ(pack.swc().size(), 2u);
  pack.setLocked(false);

  // Cancel after the worker finishes, before its queued result is installed.
  start();
  const auto cancel = QObject::connect(&doc.traceSettings(), &ZTraceSettings::changed, &doc, [&] {
    if (!doc.traceSettings().traceInProgress()) {
      doc.backgroundTaskManager().tasks().back()->requestCancel();
    }
  });
  ASSERT_TRUE(completed(State::Cancelled));
  QObject::disconnect(cancel);
  EXPECT_TRUE(pack.undoStack()->canRedo());
  EXPECT_EQ(pack.swc().size(), 2u);

  // The menu predates this edit. Activation must take the current tree.
  auto first = pack.decomposedNodes().front();
  auto changed = *first;
  changed.type = 4;
  pack.updateNodes(
    {
      {first, changed}
  },
    QStringLiteral("Edit type"));
  start();
  ASSERT_TRUE(completed(State::Succeeded));
  EXPECT_GT(pack.swc().size(), 2u);
  EXPECT_EQ(pack.decomposedNodes().front()->type, 4);
  pack.undoStack()->undo();
  EXPECT_EQ(pack.swc().size(), 2u);
  EXPECT_EQ(pack.decomposedNodes().front()->type, 4);
  pack.undoStack()->undo();
  EXPECT_EQ(pack.decomposedNodes().front()->type, 1);
}

TEST(Z3DGeometryTest, SwcExtensionPreviewPreservesSelectionAndMatchesGui)
{
  auto app = makeSmokeTestApplicationIfNeeded();
  QTemporaryDir dir;
  ASSERT_TRUE(dir.isValid());
  const auto path = dir.filePath(QStringLiteral("branch.tif"));
  ZImg signal(ZImgInfo(40, 16, 5));
  signal.fill(0);
  std::fill_n(signal.data<uint8_t>(4, 8, 2), 32, 255);
  signal.save(path, FileFormat::Tiff);
  ZDoc doc;
  QString error;
  const ZImgSource source(path, ZImgRegion(), 0, FileFormat::Tiff);
  const auto imageId = doc.imgDoc().loadFile(json::value_from(source), error);
  ASSERT_NE(imageId, 0u) << error.toStdString();
  doc.traceSettings().setZToXYRatioOverrideForSelection(imageId, 0, 1.);

  // Unsaved roots share an ID. Preview from the second root while the first is selected.
  ZSwc tree;
  tree.appendRoot(SwcNode(0, 0, 4., 3., 2., 1., -1));
  tree.appendRoot(SwcNode(0, 0, 4., 8., 2., 1., -1));
  const auto id = doc.swcDoc().addUnsavedTrace(std::move(tree));
  auto& pack = doc.swcDoc().swcPack(id);
  EXPECT_FALSE(pack.undoStack()->isClean());
  EXPECT_FALSE(ZSwc::canWriteFile(pack.path()));
  pack.setLocked(false);
  const auto& nodes = pack.decomposedNodes();
  const glm::dvec3 target(35., 8., 2.);
  using Method = ZSwcPack::ExtensionMethod;
  for (const auto method : {Method::Plain, Method::Smart}) {
    doc.traceSettings().setSourceSelection(std::nullopt, 0);
    pack.setSelectedNodes({nodes[0]});
    const auto revision = pack.nodeRevision();
    const auto compute = pack.prepareExtension(1, {target}, 1.5, method, imageId, 0, 0);
    ASSERT_TRUE(compute);
    const auto chain = std::async(std::launch::async, compute, std::function<bool()>{}).get();
    ASSERT_FALSE(chain.empty());
    if (method == Method::Plain) {
      ASSERT_EQ(chain.size(), 1u);
      EXPECT_EQ(chain.front().radius, 1.5);
    }
    EXPECT_FALSE(doc.traceSettings().sourceImageId());
    EXPECT_EQ(pack.nodeRevision(), revision);
    ASSERT_EQ(nodes.size(), 2u);
    ASSERT_EQ(pack.selectedNodes().size(), 1u);
    EXPECT_TRUE(pack.selectedNodes().contains(nodes[0]));
    EXPECT_EQ(pack.undoStack()->index(), 0);

    const auto checkAttachment = [&] {
      ASSERT_EQ(nodes.size(), 2u + chain.size());
      for (size_t i = 0; i < chain.size(); ++i) {
        const auto child = nodes[i + 2];
        EXPECT_TRUE(ZSwc::parent(child) == nodes[i + 1]);
        EXPECT_DOUBLE_EQ(child->x, chain[i].x);
        EXPECT_DOUBLE_EQ(child->y, chain[i].y);
        EXPECT_DOUBLE_EQ(child->z, chain[i].z);
        EXPECT_DOUBLE_EQ(child->radius, chain[i].radius);
      }
      ASSERT_EQ(pack.selectedNodes().size(), 1u);
      EXPECT_TRUE(pack.selectedNodes().contains(nodes.back()));
      EXPECT_EQ(pack.undoStack()->count(), 1);
    };
    pack.applyExtension(1, chain, method);
    checkAttachment();
    const auto appliedRevision = pack.nodeRevision();
    EXPECT_GT(appliedRevision, revision);
    pack.undoStack()->undo();
    EXPECT_GT(pack.nodeRevision(), appliedRevision);
    ASSERT_EQ(nodes.size(), 2u);
    ASSERT_EQ(pack.selectedNodes().size(), 1u);
    EXPECT_TRUE(pack.selectedNodes().contains(nodes[0]));

    pack.setSelectedNodes({nodes[1]});
    if (method == Method::Plain) {
      pack.extendSelectedNodePlain(target, 1.5);
    } else {
      doc.traceSettings().setSourceSelection(imageId, 0);
      pack.extendSelectedNodeSmartLegacyLike(target, 1.5, 0);
    }
    checkAttachment();
    pack.undoStack()->undo();
  }

  // Ordinary GUI processing smooths the fractional Z of this reviewed endpoint.
  const glm::dvec3 reviewed(34.75, 8.125, 2.375);
  const auto pinned = pack.prepareExtension(1, {reviewed}, 1.5, Method::SmartPinned, imageId, 0, 0, 5.);
  ASSERT_TRUE(pinned);
  const auto fitted = pinned({});
  ASSERT_GT(fitted.size(), 1u);
  EXPECT_EQ(fitted.back().x, reviewed.x);
  EXPECT_EQ(fitted.back().y, reviewed.y);
  EXPECT_EQ(fitted.back().z, reviewed.z);
  const glm::dvec3 nearParent(4.25, 8., 2.);
  const auto sameVoxel = pack.prepareExtension(1, {nearParent}, 1., Method::SmartPinned, imageId, 0, 0);
  ASSERT_TRUE(sameVoxel);
  EXPECT_TRUE(sameVoxel({}).empty());
  ASSERT_EQ(nodes.size(), 2u);

  // A cancelled or failed second leg must never expose a partial proposal.
  const glm::dvec3 via(18.125, 8., 2.25);
  const auto route = pack.prepareExtension(1, {via, reviewed}, 1.5, Method::SmartPinned, imageId, 0, 0, 5.);
  ASSERT_TRUE(route);
  int checks = 0;
  EXPECT_TRUE(route([&] {
                return ++checks == 2;
              }).empty());
  EXPECT_EQ(checks, 2);
  const glm::dvec3 nearVia(18.25, 8., 2.);
  const auto failed = pack.prepareExtension(1, {via, nearVia}, 1.5, Method::SmartPinned, imageId, 0, 0);
  ASSERT_TRUE(failed);
  EXPECT_TRUE(failed({}).empty());
  const auto chain = route({});
  ASSERT_GT(chain.size(), 1u);
  EXPECT_EQ(std::count_if(chain.begin(),
                          chain.end(),
                          [&](const SwcNode& n) {
                            return glm::dvec3(n.x, n.y, n.z) == via;
                          }),
            1);
  EXPECT_EQ(glm::dvec3(chain.back().x, chain.back().y, chain.back().z), reviewed);
  ASSERT_EQ(nodes.size(), 2u);
  pack.applyExtension(1, chain, Method::SmartPinned);
  EXPECT_EQ(nodes.size(), chain.size() + 2);
  pack.undoStack()->undo();
  ASSERT_EQ(nodes.size(), 2u);

  const auto work = pack.prepareExtension(1, {target}, 1.5, Method::Smart, imageId, 0, 0);
  ASSERT_TRUE(work);
  const auto copy = dir.filePath(QStringLiteral("copy.tif"));
  EXPECT_THROW(doc.imgDoc().imgPackShared(imageId)->save(copy, FileFormat::Tiff, ZImgWriteParameters()), ZException);
  EXPECT_FALSE(QFileInfo::exists(copy));
  doc.removeObjsNoPrompt({id, imageId});
  EXPECT_FALSE(work({}).empty());
}

TEST(Z3DGeometryTest, SwcCanvasActionsTargetThePickedUnsavedNode)
{
  auto app = makeSmokeTestApplicationIfNeeded();
  ZDoc doc;
  const size_t id = doc.swcDoc().addSwcFromMemory(ZSwc{}, QStringLiteral("actions.swc"));
  auto& pack = doc.swcDoc().swcPack(id);
  pack.setLocked(false);
  Z3DRenderingEngine engine(doc);
  Z3DCanvas canvas(QString(), 128, 128);
  canvas.setDoc(&doc);
  const auto pick = [&](size_t index) {
    return Z3DSwcNodePick{&pack, id, pack.nodeRevision(), index};
  };
  pack.addIsolatedNodeLegacyLike({0., 0., 0.}, 5.);
  canvas.request3dSwcAddNeuronNode(pick(0), 22., 0., 0., 5.);
  const auto& nodes = pack.decomposedNodes();
  ASSERT_EQ(nodes.size(), 2u);
  ASSERT_EQ(nodes[0]->id, nodes[1]->id);
  const double firstX = nodes[0]->x;
  const double secondX = nodes[1]->x;
  const auto trigger = [&](const QString& text) {
    auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
    ASSERT_NE(menu, nullptr);
    for (auto* action : menu->actions()) {
      if (action->text() == text) {
        ASSERT_TRUE(action->isEnabled());
        menu->close();
        action->trigger();
        return;
      }
    }
    FAIL() << "Missing SWC action " << text.toStdString();
  };

  const auto stale = pick(1);
  canvas.showSwcNodeContextMenu({}, stale);
  ASSERT_EQ(pack.selectedNodes().size(), 1u);
  EXPECT_TRUE(pack.selectedNodes().contains(nodes[1]));
  trigger(QStringLiteral("Delete"));
  ASSERT_EQ(nodes.size(), 1u);
  EXPECT_EQ(nodes[0]->x, firstX);
  pack.undoStack()->undo();
  ASSERT_EQ(nodes.size(), 2u);
  pack.setSelectedNodes({nodes[0]});
  canvas.showSwcNodeContextMenu({}, stale);
  EXPECT_EQ(QApplication::activePopupWidget(), nullptr);
  EXPECT_TRUE(pack.selectedNodes().contains(nodes[0]));

  pack.setSelectedNodes({nodes[0], nodes[1]});
  canvas.showSwcNodeContextMenu({}, pick(1));
  EXPECT_EQ(pack.selectedNodes().size(), 2u);
  pack.setSelectedNodes({nodes[1]});
  EXPECT_EQ(QApplication::activePopupWidget(), nullptr);

  canvas.request3dSwcPlainExtend(pick(0), 5., 0., 0., 1.);
  ASSERT_EQ(nodes.size(), 2u);
  // The type dialog edits a copy and must preserve the exact selection.
  canvas.showSwcNodeContextMenu({}, pick(0));
  QTimer::singleShot(0, &canvas, [&] {
    auto* dlg = canvas.findChild<QDialog*>();
    ASSERT_NE(dlg, nullptr);
    auto* spin = dlg->findChild<QSpinBox*>();
    if (spin) {
      spin->setValue(7);
    }
    dlg->accept();
  });
  trigger(QStringLiteral("Change type"));
  EXPECT_EQ(nodes[0]->type, 7);
  EXPECT_NE(nodes[1]->type, 7);
  EXPECT_TRUE(pack.selectedNodes().contains(nodes[0]));
  pack.undoStack()->undo();

  // Repeated moves of one node merge. Switching between zero-ID nodes starts a new step.
  pack.setSelectedNodes({nodes[0]});
  pack.translateSelectedNodesLegacyLike(1., 0., 0.);
  pack.translateSelectedNodesLegacyLike(2., 0., 0.);
  pack.setSelectedNodes({nodes[1]});
  pack.translateSelectedNodesLegacyLike(4., 0., 0.);
  pack.undoStack()->undo();
  EXPECT_EQ(nodes[0]->x, firstX + 3.);
  EXPECT_EQ(nodes[1]->x, secondX);
  pack.undoStack()->undo();
  EXPECT_EQ(nodes[0]->x, firstX);

  const size_t alias = doc.swcDoc().makeAlias(id);
  canvas.showSwcNodeContextMenu({}, {&pack, alias, pack.nodeRevision(), 1});
  doc.removeObjsNoPrompt({alias});
  EXPECT_EQ(QApplication::activePopupWidget(), nullptr);
  canvas.showSwcNodeContextMenu({}, {&pack, alias, pack.nodeRevision(), 0});
  EXPECT_TRUE(pack.selectedNodes().contains(nodes[1]));

  canvas.setRenderingEngine(&engine);
  // A removed connection source cannot consume the next view's context menu.
  const auto connectView = doc.swcDoc().makeAlias(id);
  canvas.showSwcNodeContextMenu({}, {&pack, connectView, pack.nodeRevision(), 0});
  trigger(QStringLiteral("Connect to"));
  QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
  doc.removeObjsNoPrompt({connectView});
  canvas.showSwcNodeContextMenu({}, pick(0));
  trigger(QStringLiteral("Connect to"));
  canvas.request3dSwcConnectToTarget(stale);
  ASSERT_EQ(pack.rootNodes().size(), 2u);
  canvas.showSwcNodeContextMenu({}, pick(0));
  trigger(QStringLiteral("Connect to"));
  canvas.request3dSwcConnectToTarget(pick(1));
  ASSERT_EQ(pack.rootNodes().size(), 1u);
  pack.undoStack()->undo();
  EXPECT_EQ(pack.rootNodes().size(), 2u);
  canvas.setRenderingEngine(nullptr);

  // An alias shares the selected node. Volume clicks must count it once
  // and must never extend a different tree if selection changes.
  QTemporaryDir dir;
  ASSERT_TRUE(dir.isValid());
  const auto path = dir.filePath(QStringLiteral("trace.tif"));
  ZImg(ZImgInfo(32, 32, 4)).save(path, FileFormat::Tiff);
  QString error;
  const ZImgSource source(path, ZImgRegion(), 0, FileFormat::Tiff);
  const auto imageId = doc.imgDoc().loadFile(json::value_from(source), error);
  ASSERT_NE(imageId, 0u) << error.toStdString();
  doc.traceSettings().setSourceSelection(imageId, 0);
  const auto secondView = doc.swcDoc().makeAlias(id);
  pack.setSelectedNodes({nodes[0]});
  canvas.showSwcNodeContextMenu({}, {&pack, secondView, pack.nodeRevision(), 0});
  trigger(QStringLiteral("Extend"));
  const auto extend = [&] {
    canvas.pointInVolumeLeftClicked({}, imageId, 0, 8.f, 4.f, 1.f, Qt::ControlModifier);
  };
  extend();
  ASSERT_EQ(nodes.size(), 3u);
  const auto otherId = doc.swcDoc().addSwcFromMemory(ZSwc{}, QStringLiteral("other.swc"));
  auto& other = doc.swcDoc().swcPack(otherId);
  other.setLocked(false);
  other.addIsolatedNodeLegacyLike({1., 1., 1.}, 1.);
  other.setSelectedNodes({other.decomposedNodes().front()});
  pack.setSelectedNodes({});
  extend();
  EXPECT_EQ(other.decomposedNodes().size(), 1u);

  // Only locking the active tree ends the gesture. Unlocking must not resume it.
  other.setSelectedNodes({});
  other.setLocked(true);
  pack.setSelectedNodes({nodes[0]});
  extend();
  ASSERT_EQ(nodes.size(), 4u);
  pack.setLocked(true);
  pack.setLocked(false);
  extend();
  EXPECT_EQ(nodes.size(), 4u);
}

TEST(Z3DGeometryTest, SwcMenuRejectsReusedDocumentIds)
{
  auto app = makeSmokeTestApplicationIfNeeded();
  ZDoc doc;
  Z3DCanvas canvas(QString(), 128, 128);
  canvas.setDoc(&doc);
  ZSwc original;
  original.appendRoot(SwcNode(1, 3, 0., 0., 0., 5., -1));
  original.appendRoot(SwcNode(2, 3, 22., 0., 0., 5., -1));
  const auto id = doc.swcDoc().addSwcFromMemory(std::move(original), QStringLiteral("original.swc"));
  auto& pack = doc.swcDoc().swcPack(id);
  const Z3DSwcNodePick oldPick{&pack, id, pack.nodeRevision(), 1};
  doc.removeAllObjs();

  ZSwc replacement;
  replacement.appendRoot(SwcNode(1, 3, 0., 0., 0., 5., -1));
  const auto newId = doc.swcDoc().addSwcFromMemory(std::move(replacement), QStringLiteral("replacement.swc"));
  auto& current = doc.swcDoc().swcPack(newId);
  current.setLocked(false);
  canvas.showSwcNodeContextMenu({}, oldPick);
  EXPECT_TRUE(current.selectedNodes().empty());
  EXPECT_EQ(QApplication::activePopupWidget(), nullptr);
}

void runQueuedSwcEditSmoke(RenderBackend backend)
{
  auto app = makeSmokeTestApplicationIfNeeded(backend);
  absl::FlagSaver flags;
  absl::SetFlag(&FLAGS_atlas_default_render_backend, backend);
  QTemporaryDir directory;
  ASSERT_TRUE(directory.isValid());
  ZDoc doc;
  const SwcNode centerNode(11, 3, 0., 0., 0., 10., -1);
  const SwcNode otherNode(22, 3, 22., 0., 0., 5., -1);
  ZSwc tree;
  tree.appendRoot(centerNode);
  tree.appendRoot(otherNode);
  const auto id = doc.swcDoc().addSwcFromMemory(std::move(tree), QStringLiteral("select.swc"));
  auto& pack = doc.swcDoc().swcPack(id);
  pack.setLocked(false);

  QThread thread;
  auto* engine = new Z3DRenderingEngine(doc);
  engine->moveToThread(&thread);
  QObject::connect(&thread, &QThread::finished, engine, &QObject::deleteLater);
  thread.start();
  const auto cleanup = folly::makeGuard([&] {
    QMetaObject::invokeMethod(engine,
                              &Z3DRenderingEngine::drainVulkanFrameExecutorForTeardown,
                              Qt::BlockingQueuedConnection);
    thread.quit();
    thread.wait();
  });

  constexpr int size = 129;
  constexpr int center = size / 2;
  Z3DSwcFilter* filter = nullptr;
  QMetaObject::invokeMethod(
    engine,
    [&] {
      engine->init();
      ASSERT_EQ(static_cast<RenderBackend>(engine->globalParas().renderBackend.associatedData()), backend);
      engine->setOutputSize(glm::uvec2(size));
      engine->globalParas().setDevicePixelRatio(1.f);
      engine->globalParas().geometriesAAMode.select(QStringLiteral("None"));
      engine->applyView3DForId(id,
                               json::object{
                                 {"Rendering Mode StringIntOption", "Sphere"      },
                                 {"Bound Box StringIntOption",      "No Bound Box"}
      });
      engine->camera().setCamera({0.f, 0.f, 100.f}, {0.f, 0.f, 0.f}, {0.f, 1.f, 0.f});
      for (const auto& view : engine->objViews()) {
        if (auto* swcs = dynamic_cast<Z3DSwcView*>(view.get())) {
          filter = swcs->idToFilter().at(id).get();
        }
      }
    },
    Qt::BlockingQueuedConnection);
  ASSERT_NE(filter, nullptr);

  const auto clickCenter = [&] {
    const QPointF pos(center, center);
    QMouseEvent press(QEvent::MouseButtonPress, pos, pos, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QMouseEvent release(QEvent::MouseButtonRelease, pos, pos, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
    QMetaObject::invokeMethod(
      engine,
      [&] {
        ASSERT_TRUE(engine->takeFixedSizeScreenShot(directory.filePath(QStringLiteral("pick.png")), size, size));
        filter->onEvent(&press, size, size);
        filter->onEvent(&release, size, size);
        EXPECT_TRUE(release.isAccepted());
      },
      Qt::BlockingQueuedConnection);
  };
  // Finish refreshes from the last edit before mutating the tree again.
  const auto drainRefresh = [&] {
    QMetaObject::invokeMethod(engine, [] {}, Qt::BlockingQueuedConnection);
  };

  // Hold the UI event loop until the clicked node occupies a different array slot.
  clickCenter();
  EXPECT_TRUE(pack.selectedNodes().empty());
  ZSwc reordered;
  reordered.appendRoot(otherNode);
  reordered.appendRoot(centerNode);
  pack.replaceSwcWithUndo(QStringLiteral("Reorder"), std::move(reordered));
  drainRefresh();
  QCoreApplication::sendPostedEvents(&pack, QEvent::MetaCall);
  EXPECT_TRUE(pack.selectedNodes().empty());

  // New, unsaved nodes share ID zero. Pick the second one, then delete it.
  ZSwc unsaved;
  unsaved.appendRoot(otherNode)->id = 0;
  unsaved.appendRoot(centerNode)->id = 0;
  pack.replaceSwcWithUndo(QStringLiteral("Unsaved nodes"), std::move(unsaved));
  clickCenter();
  QCoreApplication::sendPostedEvents(&pack, QEvent::MetaCall);
  ASSERT_EQ(pack.selectedNodes().size(), 1u);
  EXPECT_EQ((*pack.selectedNodes().begin())->x, centerNode.x);

  QKeyEvent remove(QEvent::KeyPress, Qt::Key_Delete, Qt::NoModifier);
  QMetaObject::invokeMethod(
    engine,
    [&] {
      filter->onEvent(&remove, size, size);
    },
    Qt::BlockingQueuedConnection);
  EXPECT_EQ(pack.decomposedNodes().size(), 2u);
  QCoreApplication::sendPostedEvents(&pack, QEvent::MetaCall);
  drainRefresh();
  ASSERT_EQ(pack.decomposedNodes().size(), 1u);
  EXPECT_EQ(pack.decomposedNodes().front()->x, otherNode.x);
  pack.undoStack()->undo();
  ASSERT_EQ(pack.decomposedNodes().size(), 2u);

  // These signals travel through the engine to the UI. Neither may collapse
  // the second zero-ID node onto the first one.
  std::optional<Z3DSwcNodePick> menuPick;
  std::optional<Z3DSwcNodePick> connectPick;
  QObject::connect(engine, &Z3DRenderingEngine::showSwcNodeContextMenu, &doc, [&](QPoint, Z3DSwcNodePick pick) {
    menuPick = pick;
  });
  QObject::connect(engine, &Z3DRenderingEngine::request3dSwcConnectToTarget, &doc, [&](Z3DSwcNodePick pick) {
    connectPick = pick;
  });
  QMetaObject::invokeMethod(
    engine,
    [&] {
      ASSERT_TRUE(engine->takeFixedSizeScreenShot(directory.filePath(QStringLiteral("menu.png")), size, size));
      const QPoint pos(center, center);
      QContextMenuEvent menu(QContextMenuEvent::Mouse, pos, pos);
      filter->onEvent(&menu, size, size);
      filter->setInteractionMode(Z3DSwcFilter::InteractionMode::ConnectSwcNode);
    },
    Qt::BlockingQueuedConnection);
  clickCenter();
  QCoreApplication::sendPostedEvents(&doc, QEvent::MetaCall);
  for (const auto& pick : {menuPick, connectPick}) {
    ASSERT_TRUE(pick);
    EXPECT_EQ(pick->pack.data(), &pack);
    EXPECT_EQ(pick->objectId, id);
    EXPECT_EQ(pick->revision, pack.nodeRevision());
    EXPECT_EQ(pick->nodeIndex, 1u);
  }
  QMetaObject::invokeMethod(
    engine,
    [&] {
      filter->setInteractionMode(Z3DSwcFilter::InteractionMode::Select);
    },
    Qt::BlockingQueuedConnection);

  // The target disappeared before delivery. Preserve the current selection.
  clickCenter();
  ZSwc replacement;
  replacement.appendRoot(otherNode)->selected = true;
  pack.replaceSwcWithUndo(QStringLiteral("Remove clicked node"), std::move(replacement));
  drainRefresh();
  QCoreApplication::sendPostedEvents(&pack, QEvent::MetaCall);
  ASSERT_EQ(pack.selectedNodes().size(), 1u);
  EXPECT_EQ((*pack.selectedNodes().begin())->id, otherNode.id);

  // The original view and its alias share the selection but have different transforms.
  const auto alias = doc.swcDoc().makeAlias(id);
  QMetaObject::invokeMethod(
    engine,
    [&] {
      json::object state;
      engine->write(id, state);
      auto& transform = state.at("Coord Transform 3DTransform").as_object();
      transform["Scale Vec3"] = json::value_from(glm::vec3(2.f, 1.f, 1.f));
      engine->read(id, state);
    },
    Qt::BlockingQueuedConnection);
  Z3DCanvas canvas(QString(), size, size);
  canvas.setDoc(&doc);
  canvas.setRenderingEngine(engine);
  const auto detach = folly::makeGuard([&] {
    canvas.setRenderingEngine(nullptr);
  });
  const auto activate = [&](size_t viewId, const QString& label) {
    canvas.showSwcNodeContextMenu({}, {&pack, viewId, pack.nodeRevision(), 0});
    auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
    ASSERT_NE(menu, nullptr);
    for (auto* action : menu->actions()) {
      if (action->text() == label) {
        ASSERT_TRUE(action->isEnabled());
        ASSERT_FALSE(action->isChecked());
        menu->close();
        action->trigger();
        drainRefresh();
        return;
      }
    }
    FAIL() << "Missing SWC action " << label.toStdString();
  };
  const auto move = QStringLiteral("Move Selected (Shift+Mouse)");
  activate(id, move);
  canvas.on3dObjectsMoved(8., 0., 0.);
  drainRefresh();
  EXPECT_DOUBLE_EQ(pack.decomposedNodes().front()->x, otherNode.x + 4.);
  activate(alias, move);
  canvas.on3dObjectsMoved(8., 0., 0.);
  drainRefresh();
  EXPECT_DOUBLE_EQ(pack.decomposedNodes().front()->x, otherNode.x + 12.);
  activate(id, QStringLiteral("Add neuron node"));
  activate(alias, QStringLiteral("Extend"));
  using Mode = Z3DSwcFilter::InteractionMode;
  const auto expectMode = [&](Mode mode, bool moving) {
    QMetaObject::invokeMethod(
      engine,
      [&] {
        EXPECT_EQ(filter->interactionMode(), mode);
        EXPECT_EQ(engine->globalParas().interactionHandler.isMovingObjects(), moving);
      },
      Qt::BlockingQueuedConnection);
  };
  expectMode(Mode::Select, false);

  // The popup is gone, but the active view still owns the Shift-drag gesture.
  activate(id, move);
  QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
  doc.removeObjsNoPrompt({alias});
  expectMode(Mode::Select, true);
  pack.setLocked(true);
  expectMode(Mode::Select, false);
  pack.setLocked(false);

  activate(id, QStringLiteral("Add neuron node"));
  expectMode(Mode::AddSwcNode, false);
  pack.setLocked(true);
  expectMode(Mode::Select, false);
  pack.setLocked(false);

  // Removing the active alias must release the gesture even while its tree survives.
  const auto activeAlias = doc.swcDoc().makeAlias(id);
  activate(activeAlias, move);
  expectMode(Mode::Select, true);
  QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
  doc.removeObjsNoPrompt({activeAlias});
  expectMode(Mode::Select, false);
  canvas.on3dObjectsMoved(8., 0., 0.);
  EXPECT_DOUBLE_EQ(pack.decomposedNodes().front()->x, otherNode.x + 12.);
}

TEST(Z3DGeometryTest, OpenGLQueuedSwcSelectionRejectsStalePicks)
{
  if (qEnvironmentVariable("ATLAS_ENABLE_OPENGL_SMOKE_TEST") != QStringLiteral("1")) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_OPENGL_SMOKE_TEST=1 to run the SWC editing smoke";
  }
  runQueuedSwcEditSmoke(RenderBackend::OpenGL);
}

TEST(Z3DGeometryTest, VulkanQueuedSwcSelectionRejectsStalePicks)
{
  if (!vulkanSmokeEnabled()) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_VULKAN_SMOKE_TEST=1 to run the SWC editing smoke";
  }
  runQueuedSwcEditSmoke(RenderBackend::Vulkan);
}

void runTiledBackgroundSmoke(RenderBackend backend)
{
  auto ownedApplication = makeSmokeTestApplicationIfNeeded(backend);
  absl::FlagSaver flagSaver;
  absl::SetFlag(&FLAGS_atlas_default_render_backend, backend);
  QTemporaryDir directory;
  ASSERT_TRUE(directory.isValid());
  ZDoc doc;
  Z3DRenderingEngine engine(doc);
  engine.init();
  ASSERT_EQ(static_cast<RenderBackend>(engine.globalParas().renderBackend.associatedData()), backend);

  // The middle pixel lies exactly halfway along the ramp. Normalizing
  // within a guarded tile first can round an entire row or column down.
  constexpr int size = 113;
  constexpr int tile = 45;
  constexpr int border = 8;
  const auto full = directory.filePath(QStringLiteral("full.png"));
  const auto tiled = directory.filePath(QStringLiteral("tiled.png"));
  auto check = [&](const char* direction, const QString& aa, QPoint red, QPoint blue) {
    SCOPED_TRACE(direction);
    engine.setOutputSize(glm::uvec2(size));
    engine.read(json::object{
      {"Compositor",
       json::object{{"Show Axis Bool", false},
                    {"Show Background Bool", true},
                    {"Background Mode StringIntOption", "Gradient"},
                    {"Gradient Orientation StringIntOption", direction},
                    {"First Color Vec4", json::array{1., 0., 0., 1.}},
                    {"Second Color Vec4", json::array{0., 0., 1., 1.}}}}
    });
    engine.globalParas().geometriesAAMode.select(aa);
    ASSERT_TRUE(engine.takeFixedSizeScreenShot(full, size, size));
    const QImage reference(full);
    ASSERT_EQ(reference.size(), QSize(size, size));
    EXPECT_GT(qRed(reference.pixel(red)), 250);
    EXPECT_GT(qBlue(reference.pixel(blue)), 250);
    ASSERT_TRUE(engine.takeFixedSizeScreenShot(tiled, size, size, Z3DScreenShotType::MonoView, tile, border));
    EXPECT_TRUE(QImage(tiled) == reference);
  };
  check("LeftToRight", QStringLiteral("None"), {0, 0}, {size - 1, 0});
  check("RightToLeft", QStringLiteral("2x2"), {size - 1, 0}, {0, 0});
  check("TopToBottom", QStringLiteral("None"), {0, 0}, {0, size - 1});
  check("BottomToTop", QStringLiteral("2x2"), {0, size - 1}, {0, 0});
}

TEST(Z3DGeometryTest, OpenGLTiledGradientBackground)
{
  if (qEnvironmentVariable("ATLAS_ENABLE_OPENGL_SMOKE_TEST") != QStringLiteral("1")) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_OPENGL_SMOKE_TEST=1 to run the tiled background smoke";
  }
  runTiledBackgroundSmoke(RenderBackend::OpenGL);
}

TEST(Z3DGeometryTest, VulkanTiledGradientBackground)
{
  if (!vulkanSmokeEnabled()) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_VULKAN_SMOKE_TEST=1 to run the tiled background smoke";
  }
  runTiledBackgroundSmoke(RenderBackend::Vulkan);
}

void expectVisibleMipAndSlice(const QImage& pixels)
{
  // View A alternates between the gray MIP and the opaque green slice.
  // Check both in the interior of one row, away from the bounding box.
  bool grayMip = false;
  bool greenSlice = false;
  const int y = pixels.height() / 2;
  for (int x = pixels.width() / 4; x < 3 * pixels.width() / 4; ++x) {
    const QRgb pixel = pixels.pixel(x, y);
    grayMip |= qRed(pixel) > 0 && qRed(pixel) == qGreen(pixel) && qRed(pixel) == qBlue(pixel);
    greenSlice |= qGreen(pixel) > 0 && qRed(pixel) == 0 && qBlue(pixel) == 0;
  }
  EXPECT_TRUE(grayMip);
  EXPECT_TRUE(greenSlice);
}

void savePagedMipAndSliceFixture(const QString& path, bool hiddenFirstChannel = false)
{
  // Two disjoint views each span five 252-voxel brick interiors along X.
  const size_t channel = hiddenFirstChannel ? 1u : 0u;
  ZImg volume(ZImgInfo(2520, 160, 64, channel + 1));
  volume.fill(1);
  for (size_t y = 0; y < volume.height(); ++y) {
    for (size_t z = 0; z < volume.depth(); ++z) {
      auto* row = volume.data<uint8_t>(0, y, z, channel);
      std::fill_n(row + 1260, 1260, 48);
      if (z >= 30 && z <= 34) {
        std::fill_n(row, 1260, 24);
      }
      // High-contrast slopes on either side of the opaque slice expose even
      // small changes in filtering at a fractional sample position.
      if (z == 12 || z == 50) {
        for (size_t x = 0; x < 1260; ++x) {
          row[x] = (x + y + (z == 50)) % 2 == 0 ? 16 : 240;
        }
      }
    }
  }
  volume.save(path, hiddenFirstChannel ? FileFormat::HDF5Img : FileFormat::Tiff);
}

void configureMipAndSlice(json::object& state, int sliceZ = 32, double samplingRate = 1.0)
{
  // Color makes a change in visibility detectable even at equal intensities.
  const ZColorMapParameter greenSlice(QStringLiteral("Slice Channel 1 Colormap"),
                                      0.0,
                                      1.0,
                                      glm::col4(0, 0, 0, 255),
                                      glm::col4(0, 255, 0, 255));
  state["Full Resolution Rendering Bool"] = true;
  state["Compositing StringIntOption"] = "MIP Opaque";
  state["Sampling Rate Float"] = samplingRate;
  state["Channel 1 Display Range DoubleSpan"] = json::array{0.0, 255.0};
  state["Show Z Slice Bool"] = true;
  state["Z Slice Position Int"] = sliceZ;
  state["Slice Channel 1 Colormap ColorMap"] = greenSlice.jsonValue();
}

void copyReadyFrame(const Z3DRenderingEngine& engine, RenderBackend backend, QImage& frame, Z3DEye eye = MonoEye)
{
  const auto* buffer = eye == LeftEye    ? engine.leftReadyLocalBuffer()
                       : eye == RightEye ? engine.rightReadyLocalBuffer()
                                         : engine.monoReadyLocalBuffer();
  ASSERT_NE(buffer, nullptr);
  const glm::uvec2 size = engine.outputSize();
  ASSERT_EQ(buffer->width, size.x);
  ASSERT_EQ(buffer->height, size.y);
  // Match the canvas formats and detach before the next frame reuses the readback slot.
  if (backend == RenderBackend::Vulkan) {
    ASSERT_TRUE(buffer->externalStride == 0 || buffer->externalStride == size.x * 4);
    ASSERT_NE(buffer->external, nullptr);
    frame = QImage(buffer->external, size.x, size.y, QImage::Format_RGBA8888_Premultiplied).copy();
  } else {
    ASSERT_GE(buffer->data.size(), size.x * size.y * 4);
    frame = QImage(buffer->data.data(), size.x, size.y, QImage::Format_ARGB32_Premultiplied).copy();
  }
  ASSERT_FALSE(frame.isNull());
}

enum class NavigationMode
{
  Headless,
  Immediate,
  Smooth
};

void checkCanvasRefinement(Z3DRenderingEngine& engine, Z3DCanvas& canvas, RenderBackend backend, NavigationMode mode)
{
  QSignalSpy errors(&engine, &Z3DRenderingEngine::renderingError);
  QSignalSpy progress(&engine, &Z3DRenderingEngine::progressChanged);
  QSignalSpy frames(&engine, &Z3DRenderingEngine::renderingFinished);
  const auto complete = [&]() {
    // The final pass must itself report completion before render() closes the indicator.
    return !frames.isEmpty() && progress.size() >= 2 && progress.at(progress.size() - 2).at(0).toInt() == 100 &&
           progress.last().at(0).toInt() == 100;
  };
  QCoreApplication::sendPostedEvents(&canvas, QEvent::MetaCall);
  ASSERT_TRUE(QTest::qWaitFor(complete, 10000));
  ASSERT_TRUE(errors.isEmpty());

  // A window-size capture leaves the canvas dimensions unchanged. Neither
  // eye may be published to the mono canvas, even if its ready buffer is reused.
  if (mode == NavigationMode::Smooth) {
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    QImage before, after;
    ASSERT_NO_FATAL_FAILURE(copyReadyFrame(engine, backend, before));
    frames.clear();
    const auto path = directory.filePath(QStringLiteral("window.png"));
    engine.takeScreenShot(path, Z3DScreenShotType::FullSideBySideStereoView);
    ASSERT_TRUE(errors.isEmpty());
    ASSERT_EQ(QImage(path).size(), QSize(before.width() * 2, before.height()));
    EXPECT_TRUE(frames.isEmpty());
    progress.clear();
    ASSERT_TRUE(QTest::qWaitFor(complete, 10000));
    ASSERT_NO_FATAL_FAILURE(copyReadyFrame(engine, backend, after));
    EXPECT_EQ(before, after);
  }

  const auto mouse = [&](QEvent::Type type, int x) {
    const QPoint position(x, 40);
    QMouseEvent event(type,
                      position,
                      canvas.viewport()->mapToGlobal(position),
                      type == QEvent::MouseMove ? Qt::NoButton : Qt::LeftButton,
                      type == QEvent::MouseButtonRelease ? Qt::NoButton : Qt::LeftButton,
                      Qt::ShiftModifier);
    QApplication::sendEvent(canvas.viewport(), &event);
    QCoreApplication::sendPostedEvents(&engine, type);
  };
#if !defined(ATLAS_USE_OPENGLWIDGET)
  const auto* item = qgraphicsitem_cast<QGraphicsPixmapItem*>(canvas.scene()->items().value(0));
  ASSERT_NE(item, nullptr);
  const auto displayed = [&](const QImage& frame) {
    const bool flip = backend == RenderBackend::OpenGL || !absl::GetFlag(FLAGS_atlas_vk_copy_yflip_in_shader);
    return (flip ? frame.flipped(Qt::Vertical) : frame).convertToFormat(QImage::Format_ARGB32_Premultiplied);
  };
#endif
  const auto preview = [&](QImage& image) {
    frames.clear();
    progress.clear();
    QCoreApplication::sendPostedEvents(&engine, QEvent::UpdateRequest);
    ASSERT_FALSE(frames.isEmpty());
    ASSERT_FALSE(progress.isEmpty());
    ASSERT_LT(progress.last().at(0).toInt(), 100);
    ASSERT_NO_FATAL_FAILURE(copyReadyFrame(engine, backend, image));
#if !defined(ATLAS_USE_OPENGLWIDGET)
    EXPECT_EQ(item->pixmap().devicePixelRatio(), canvas.devicePixelRatio());
    EXPECT_EQ(item->pixmap().toImage().convertToFormat(QImage::Format_ARGB32_Premultiplied), displayed(image));
#endif
    if (mode == NavigationMode::Immediate) {
      return;
    }
    // Deliver an older refinement request without running timers. It must
    // leave the moving view alone and preserve its pending refinement.
    frames.clear();
    QEvent stale(QEvent::LayoutRequest);
    QCoreApplication::sendEvent(&engine, &stale);
    EXPECT_TRUE(frames.isEmpty());
  };
  QImage first, second, resized;
  mouse(QEvent::MouseButtonPress, 120);
  mouse(QEvent::MouseMove, 128);
  ASSERT_NO_FATAL_FAILURE(preview(first));
  if (mode == NavigationMode::Immediate) {
    QCoreApplication::sendPostedEvents(&engine, QEvent::LayoutRequest);
    EXPECT_TRUE(complete()) << "With smoothing off, refine before release without a timer";
    mouse(QEvent::MouseButtonRelease, 128);
    EXPECT_TRUE(errors.isEmpty());
    return;
  }
#if !defined(ATLAS_USE_OPENGLWIDGET)
  // A snapshot retained outside the canvas must survive the next same-size update.
  const QPixmap snapshot = item->pixmap();
#endif
  mouse(QEvent::MouseMove, 144);
  ASSERT_NO_FATAL_FAILURE(preview(second));
  EXPECT_NE(first, second);
#if !defined(ATLAS_USE_OPENGLWIDGET)
  EXPECT_NE(snapshot.cacheKey(), item->pixmap().cacheKey());
  EXPECT_EQ(snapshot.toImage().convertToFormat(QImage::Format_ARGB32_Premultiplied), displayed(first));
#endif
  // A final delta on release must update the camera without restarting the motion timer.
  const auto previewEye = engine.camera().get().eye();
  mouse(QEvent::MouseButtonRelease, 152);
  EXPECT_NE(engine.camera().get().eye(), previewEye);
  QCoreApplication::sendPostedEvents(&engine, QEvent::LayoutRequest);
  ASSERT_TRUE(complete()) << "Release must resume refinement without waiting for the timer";

#if !defined(ATLAS_USE_OPENGLWIDGET)
  ASSERT_FALSE(item->pixmap().isNull());
  const auto originalKey = item->pixmap().cacheKey();
#endif
  auto& picking = engine.globalParas().pickingManager;
  const auto hasPicking = [&] {
    return backend == RenderBackend::Vulkan ? picking.hasVulkanTarget() : picking.hasGlTarget();
  };
  ASSERT_TRUE(hasPicking());
  const auto resize = [&](QSize size) {
    // A hidden canvas defers resize events.
    QResizeEvent event(size, canvas.size());
    canvas.resize(size);
    QApplication::sendEvent(canvas.viewport(), &event);
    const QSize pixels = size * canvas.devicePixelRatio();
    const glm::uvec2 expected(pixels.width(), pixels.height());
    EXPECT_EQ(canvas.physicalSize(), expected);
    EXPECT_EQ(engine.outputSize(), expected);
    EXPECT_FALSE(hasPicking());
  };
  for (const QSize size : {QSize(513, 161), QSize(514, 162)}) {
    resize(size);
#if !defined(ATLAS_USE_OPENGLWIDGET)
    EXPECT_EQ(item->pixmap().cacheKey(), originalKey);
    EXPECT_TRUE(item->sceneTransform().isIdentity());
#endif
  }
  ASSERT_NO_FATAL_FAILURE(preview(resized));
  EXPECT_TRUE(hasPicking());
  const auto physical = canvas.physicalSize();
  EXPECT_EQ(resized.size(), QSize(physical.x, physical.y));
#if !defined(ATLAS_USE_OPENGLWIDGET)
  EXPECT_EQ(item->pixmap().size(), resized.size());
  EXPECT_TRUE(item->sceneTransform().isIdentity());
#endif
  // Resize has no mouse release. Let the actual event loop resume refinement.
  ASSERT_TRUE(QTest::qWaitFor(complete, 10000));
  if (backend == RenderBackend::Vulkan) {
    auto& compositor = engine.compositor();
    ASSERT_TRUE(compositor.hasVolumeAndGeometryFilters());
    compositor.setReadbackCompletionPolicy(ReadbackCompletionPolicy::ReturnAfterSubmit);
    // Supersede previews without pumping the completion timer between moves.
    // Release at a different position while the latest update can be deferred.
    const auto startCamera = engine.camera().get();
    const auto& renderState = Z3DRenderGlobalState::instance();
    const auto* renderer = compositor.rendererBase().backend();
    mouse(QEvent::MouseButtonPress, 120);
    for (const int x : {128, 136, 144}) {
      mouse(QEvent::MouseMove, x);
      // A fast device may have already completed the previous preview.
      const bool pending = renderer->hasInFlightFrames() && progress.last().at(0).toInt() < 100;
      const auto token = renderState.currentRenderFrameToken();
      QCoreApplication::sendPostedEvents(&engine, QEvent::UpdateRequest);
      if (pending) {
        EXPECT_EQ(renderState.currentRenderFrameToken(), token);
      }
    }
    const auto lastMove = engine.camera().get().eye();
    frames.clear();
    progress.clear();
    mouse(QEvent::MouseButtonRelease, 152);
    const auto releasedCamera = engine.camera().get();
    ASSERT_NE(lastMove, releasedCamera.eye());
    // Progress can reach 100 before the final readback is ready.
    const auto published = [&] {
      return complete() && compositor.lastPublishedRenderFrameToken(MonoEye) == renderState.currentRenderFrameToken();
    };
    ASSERT_TRUE(QTest::qWaitFor(published, 10000));
    QImage released, reference;
    ASSERT_NO_FATAL_FAILURE(copyReadyFrame(engine, backend, released));

    compositor.setReadbackCompletionPolicy(ReadbackCompletionPolicy::WaitForCompletion);
    frames.clear();
    progress.clear();
    engine.camera().set(startCamera);
    engine.camera().set(releasedCamera);
    ASSERT_TRUE(QTest::qWaitFor(complete, 10000));
    ASSERT_NO_FATAL_FAILURE(copyReadyFrame(engine, backend, reference));
    EXPECT_EQ(released, reference);

    compositor.setReadbackCompletionPolicy(ReadbackCompletionPolicy::ReturnAfterSubmit);
    const auto previous = compositor.lastPublishedRenderFrameToken(MonoEye);
    resize({512, 160});
#if !defined(ATLAS_USE_OPENGLWIDGET)
    const auto submittedSize = canvas.physicalSize();
#endif
    QCoreApplication::sendPostedEvents(&engine, QEvent::UpdateRequest);
    // Resize again without pumping completions. The submitted preview must
    // have reached the canvas by the time its targets are replaced.
    resize({640, 128});
    EXPECT_GT(compositor.lastPublishedRenderFrameToken(MonoEye), previous);
#if !defined(ATLAS_USE_OPENGLWIDGET)
    EXPECT_EQ(item->pixmap().size(), QSize(submittedSize.x, submittedSize.y));
    EXPECT_TRUE(item->sceneTransform().isIdentity());
#endif
    compositor.setReadbackCompletionPolicy(ReadbackCompletionPolicy::WaitForCompletion);
    ASSERT_NO_FATAL_FAILURE(preview(resized));
    EXPECT_TRUE(QTest::qWaitFor(complete, 10000));
  }
#if !defined(ATLAS_USE_OPENGLWIDGET)
  const auto settledKey = item->pixmap().cacheKey();
  frames.clear();
  QTemporaryDir directory;
  ASSERT_TRUE(directory.isValid());
  const auto path = directory.filePath(QStringLiteral("tiled.png"));
  ASSERT_TRUE(engine.takeFixedSizeScreenShot(path, 513, 161, Z3DScreenShotType::MonoView, 256, 16));
  QCoreApplication::sendPostedEvents(&canvas, QEvent::MetaCall);
  EXPECT_TRUE(frames.isEmpty());
  EXPECT_EQ(item->pixmap().cacheKey(), settledKey);
  EXPECT_EQ(engine.outputSize(), canvas.physicalSize());
#endif
  EXPECT_TRUE(errors.isEmpty());
}

void runAnalyticInteractiveCameraSmoke(RenderBackend backend,
                                       NavigationMode mode = NavigationMode::Headless,
                                       bool hiddenFirstChannel = false,
                                       /*nullable*/ QImage* firstFrame = nullptr)
{
  auto ownedApplication = makeSmokeTestApplicationIfNeeded(backend);
  absl::FlagSaver flagSaver;
  absl::SetFlag(&FLAGS_atlas_default_render_backend, backend);
  if (backend == RenderBackend::OpenGL && mode == NavigationMode::Headless) {
    ASSERT_TRUE(setCommandLineOption("atlas_blockid_rt_max_attachments", "4"));
    ASSERT_TRUE(setCommandLineOption("atlas_volume_rendering_progressive_blockid_effective_attachments", "2"));
  }
  if (mode != NavigationMode::Headless) {
    ASSERT_TRUE(setCommandLineOption("atlas_3d_smooth_navigation", mode == NavigationMode::Smooth ? "true" : "false"));
  }
  ASSERT_TRUE(setCommandLineOption("atlas_volume_rendering_analytic_ray_setup", "true"));
  ASSERT_TRUE(setCommandLineOption("atlas_log_benchmark_render_timings", "true"));
  ASSERT_TRUE(setCommandLineOption("atlas_image_block_size", "256"));
  ASSERT_TRUE(setCommandLineOption("atlas_3d_preview_max_dimension", "512"));
  // Strict residency forces synchronous completion even for a submitted preview.
  const bool asyncCanvas = backend == RenderBackend::Vulkan && mode == NavigationMode::Smooth;
  const auto budgetBytes = asyncCanvas ? 0u : 768u * 1024 * 1024;
  ASSERT_TRUE(setCommandLineOption("atlas_vk_residency_budget_bytes", std::to_string(budgetBytes)));
  QTemporaryDir directory;
  ASSERT_TRUE(directory.isValid());
  const QString path =
    directory.filePath(hiddenFirstChannel ? QStringLiteral("interactive.nim") : QStringLiteral("interactive.tif"));
  savePagedMipAndSliceFixture(path, hiddenFirstChannel);
  ZDoc doc;
  QString error;
  const size_t id = doc.imgDoc().loadFile(path, error);
  ASSERT_NE(id, 0u) << error.toStdString();
  doc.imgDoc().setImgChannelColor(id, hiddenFirstChannel ? 1 : 0, col4(255, 255, 255));
  if (asyncCanvas) {
    // Exercise moving previews with both volume refinement and geometry.
    ZSwc swc;
    swc.addLine({glm::dvec3(1240., 60., -1.), glm::dvec3(1280., 100., -1.)}, 2.);
    doc.swcDoc().addSwcFromMemory(std::move(swc), QStringLiteral("preview.swc"));
  }

  std::unique_ptr<Z3DCanvas> canvas;
  Z3DRenderingEngine engine(doc);
  if (mode != NavigationMode::Headless) {
    canvas = std::make_unique<Z3DCanvas>(QString(), 384, 96);
    canvas->setDoc(&doc);
    const auto size = canvas->physicalSize();
    QSignalSpy initialized(&engine, &Z3DRenderingEngine::initialized);
    engine.initAndAttachToCanvas(canvas.get(), size.x, size.y, 384, 96, canvas->devicePixelRatio());
    ASSERT_EQ(initialized.count(), 1);
  } else {
    engine.init();
  }
  ASSERT_EQ(static_cast<RenderBackend>(engine.globalParas().renderBackend.associatedData()), backend);
  engine.compositor().setReadbackCompletionPolicy(ReadbackCompletionPolicy::WaitForCompletion);
  engine.globalParas().transparencyMethod.select(QStringLiteral("Weighted Average"));
  json::object state;
  engine.write(id, state);
  configureMipAndSlice(state);
  if (hiddenFirstChannel) {
    // Volume layer zero now samples source channel one. Slices still use both.
    state["Show Channel 1 Bool"] = false;
    state["Show Channel 2 Bool"] = true;
    state["Channel 2 Display Range DoubleSpan"] = json::array{0.0, 255.0};
    state["Slice Channel 2 Colormap ColorMap"] = state.at("Slice Channel 1 Colormap ColorMap");
  }
  engine.read(id, state);
  engine.camera().setFrustum(glm::radians(10.f), 1.f, 1.f, 2000.f);
  const auto moveTo = [&](float x) {
    engine.camera().setCamera({x, 80.f, -768.f}, {x, 80.f, 32.f}, {0.f, -1.f, 0.f});
  };

  if (canvas) {
    // Keep the boundary between the two halves visible. Inside the left
    // half the fine checkerboard averages to a spatially uniform preview.
    moveTo(1260.f);
    checkCanvasRefinement(engine, *canvas, backend, mode);
    return;
  }

  QSignalSpy progress(&engine, &Z3DRenderingEngine::progressChanged);
  QSignalSpy errors(&engine, &Z3DRenderingEngine::renderingError);
  const auto converge = [&](QImage& frame) {
    progress.clear();
    engine.clearNewRenderingFlag();
    QCoreApplication::removePostedEvents(&engine, QEvent::UpdateRequest);
    engine.renderFast();
    // Attaching the histogram image must not cancel the first preview.
    ASSERT_TRUE(engine.hasNewRenderingFlag());
    ASSERT_TRUE(errors.isEmpty());
    ASSERT_FALSE(progress.isEmpty());
    ASSERT_LT(progress.last().at(0).toInt(), 100);
    progress.clear();
    engine.render();
    ASSERT_TRUE(errors.isEmpty());
    // render() also emits a final 100 on cancellation. Require the last
    // progressive pass itself to have reached completion before that signal.
    ASSERT_GE(progress.size(), 2);
    ASSERT_EQ(progress.at(progress.size() - 2).at(0).toInt(), 100);
    copyReadyFrame(engine, backend, frame);
  };

  // Invalidate the view and the output extent separately. A screenshot would
  // bypass the interactive preview and refinement path under test.
  const glm::uvec2 originalSize(768u, 96u);
  engine.setOutputSize(originalSize);
  moveTo(630.f);
  QImage first, moved, resized, resizedReturn, restored;
  ASSERT_NO_FATAL_FAILURE(converge(first));
  expectVisibleMipAndSlice(first);
  if (firstFrame) {
    *firstFrame = first;
  }
  moveTo(1890.f);
  ASSERT_NO_FATAL_FAILURE(converge(moved));
  EXPECT_NE(first, moved);
  engine.setOutputSize(glm::uvec2(640u, 128u));
  ASSERT_NO_FATAL_FAILURE(converge(resized));
  EXPECT_EQ(resized.size(), QSize(640, 128));
  moveTo(630.f);
  ASSERT_NO_FATAL_FAILURE(converge(resizedReturn));
  EXPECT_NE(resized, resizedReturn);
  expectVisibleMipAndSlice(resizedReturn);
  engine.setOutputSize(originalSize);
  ASSERT_NO_FATAL_FAILURE(converge(restored));
  EXPECT_EQ(first, restored);

  if (backend == RenderBackend::OpenGL) {
    // Include free attachments retained for reuse after interactive rendering and capture.
    const auto attachmentCount = [&] {
      return engine.globalParas().scratchPool().scratchLiveCounts(backend, ScratchImageUsage::BlockId).residentTextures;
    };
    EXPECT_EQ(attachmentCount(), 2u);
    const auto output = directory.filePath(QStringLiteral("capture.png"));
    ASSERT_TRUE(engine.takeFixedSizeScreenShot(output, originalSize.x, originalSize.y));
    EXPECT_EQ(attachmentCount(), 4u);
    QImage afterCapture;
    moveTo(1890.f);
    ASSERT_NO_FATAL_FAILURE(converge(afterCapture));
    EXPECT_EQ(afterCapture, moved);
    moveTo(630.f);
    ASSERT_NO_FATAL_FAILURE(converge(afterCapture));
    EXPECT_EQ(afterCapture, first);
  }

  if (backend == RenderBackend::Vulkan) {
    // Repeat the resize at the same camera. Step one interactive frame at a
    // time so a discovery-only pass cannot hide inside render()'s retry loop.
    // This view fits in one round for the MIP and one per Z slice layer.
    using Manager = ZVulkanResidencyManager;
    auto& residency = engine.globalParas().scratchPool().ensureVulkanDevice().residencyManager();
    const auto evictPages = [&](size_t expectedCaches = 1) {
      const auto reclaimed = residency.reclaimMemory({
        .requestClass = Manager::ResourceClass::PagedImageCacheR8,
        .force = true,
        .reason = "interactive_resize_test",
        .scope = Manager::ReclaimScope::RequestedClassOnly,
      });
      ASSERT_EQ(reclaimed.resourcesReleased, expectedCaches);
      ASSERT_EQ(residency.pagingMemoryStats().gpuImageCacheBytes, 0u);
    };
    const auto step = [&](QImage& frame) {
      engine.clearNewRenderingFlag();
      progress.clear();
      engine.renderFast();
      ASSERT_TRUE(errors.isEmpty());
      ASSERT_TRUE(engine.hasNewRenderingFlag());
      ASSERT_GE(progress.size(), 2);
      copyReadyFrame(engine, backend, frame);
      // No accumulator is needed for the preview or after this one-round
      // volume has finished, even while the slice still needs refinement.
      for (const auto& target : engine.globalParas().scratchPool().vulkanScratchBackingCandidates(true)) {
        if (target.usage == ScratchImageUsage::RaycastAccumulator) {
          EXPECT_FALSE(target.inUse) << target.label;
        }
      }
    };

    engine.setOutputSize(glm::uvec2(resizedReturn.width(), resizedReturn.height()));
    // Start cold. A dense preview must not reacquire pages for any slice layer.
    ASSERT_NO_FATAL_FAILURE(evictPages(hiddenFirstChannel ? 2u : 1u));
    (void)residency.reclaimMemory({
      .requestClass = Manager::ResourceClass::PagedImageMetadataTexture,
      .force = true,
      .reason = "interactive_resize_test",
      .scope = Manager::ReclaimScope::RequestedClassOnly,
    });
    ASSERT_EQ(residency.pagingMemoryStats().gpuMetadataBytes, 0u);
    QImage preview, volume, complete;
    ASSERT_NO_FATAL_FAILURE(step(preview));
    ASSERT_LT(progress.last().at(0).toInt(), 100);
    ASSERT_NE(preview, resizedReturn);
    EXPECT_EQ(residency.pagingMemoryStats().gpuImageCacheBytes, 0u);
    EXPECT_EQ(residency.pagingMemoryStats().gpuMetadataBytes, 0u);

    // Reclaim pages at each compositor boundary between consumers.
    ASSERT_NO_FATAL_FAILURE(step(volume));
    ASSERT_LT(progress.last().at(0).toInt(), 100);
    ASSERT_NE(volume, preview) << "The volume discovery must publish its draw in the same frame";
    ASSERT_NO_FATAL_FAILURE(evictPages());
    if (hiddenFirstChannel) {
      QImage firstLayer;
      ASSERT_NO_FATAL_FAILURE(step(firstLayer));
      ASSERT_LT(progress.last().at(0).toInt(), 100);
      ASSERT_NO_FATAL_FAILURE(evictPages());
    }
    ASSERT_NO_FATAL_FAILURE(step(complete));
    ASSERT_EQ(progress.at(progress.size() - 2).at(0).toInt(), 100);
    ASSERT_EQ(progress.last().at(0).toInt(), 100);
    EXPECT_GT(residency.pagingMemoryStats().gpuImageCacheBytes, 0u);
    EXPECT_EQ(complete, resizedReturn);

    if (hiddenFirstChannel) {
      // Expand to two volume layers. A blocking capture starts with cleared
      // layers, while interactive refinement starts with both preview draws.
      state["Show Channel 1 Bool"] = true;
      state["Show Z Slice Bool"] = false;
      engine.read(id, state);
      QImage refined, captured;
      ASSERT_NO_FATAL_FAILURE(converge(refined));
      ASSERT_NO_FATAL_FAILURE(evictPages(2u));
      const QString output = directory.filePath(QStringLiteral("bothChannels.png"));
      ASSERT_TRUE(engine.takeFixedSizeScreenShot(output, resizedReturn.width(), resizedReturn.height()));
      EXPECT_GT(residency.pagingMemoryStats().gpuImageCacheBytes, 0u);
      copyReadyFrame(engine, backend, captured);
      EXPECT_EQ(captured, refined);
    }
  }
}

void checkPagedStereoRefinement(RenderBackend backend)
{
  auto application = makeSmokeTestApplicationIfNeeded(backend);
  absl::FlagSaver flagSaver;
  absl::SetFlag(&FLAGS_atlas_default_render_backend, backend);
  ASSERT_TRUE(setCommandLineOption("atlas_image_block_size", "256"));
  ASSERT_TRUE(setCommandLineOption("atlas_3d_preview_max_dimension", "512"));
  QTemporaryDir directory;
  ASSERT_TRUE(directory.isValid());
  const auto path = directory.filePath(QStringLiteral("stereo.tif"));
  const auto output = directory.filePath(QStringLiteral("pair.png"));
  savePagedMipAndSliceFixture(path);
  for (const auto* analytic : {"true", "false"}) {
    SCOPED_TRACE(analytic);
    ASSERT_TRUE(setCommandLineOption("atlas_volume_rendering_analytic_ray_setup", analytic));
    ZDoc doc;
    QString error;
    const auto id = doc.imgDoc().loadFile(path, error);
    ASSERT_NE(id, 0u) << error.toStdString();
    Z3DRenderingEngine engine(doc);
    engine.init();
    engine.compositor().setReadbackCompletionPolicy(ReadbackCompletionPolicy::WaitForCompletion);
    engine.globalParas().transparencyMethod.select(QStringLiteral("Weighted Average"));
    json::object state;
    engine.write(id, state);
    configureMipAndSlice(state);
    engine.read(id, state);
    engine.setOutputSize({768u, 96u});
    engine.camera().setFrustum(glm::radians(10.f), 1.f, 1.f, 2000.f);
    engine.camera().setCamera({630.f, 80.f, -768.f}, {630.f, 80.f, 32.f}, {0.f, -1.f, 0.f});
    QSignalSpy errors(&engine, &Z3DRenderingEngine::renderingError);
    QSignalSpy progress(&engine, &Z3DRenderingEngine::progressChanged);
    engine.renderFast(true);
    ASSERT_TRUE(engine.hasNewRenderingFlag());
    ASSERT_FALSE(progress.isEmpty());
    ASSERT_LT(progress.last().at(0).toInt(), 100);
    progress.clear();
    QCoreApplication::sendPostedEvents(&engine, QEvent::LayoutRequest);
    ASSERT_TRUE(errors.isEmpty());
    ASSERT_GE(progress.size(), 2);
    ASSERT_EQ(progress.at(progress.size() - 2).at(0).toInt(), 100);
    QImage left, right;
    ASSERT_NO_FATAL_FAILURE(copyReadyFrame(engine, backend, left, LeftEye));
    ASSERT_NO_FATAL_FAILURE(copyReadyFrame(engine, backend, right, RightEye));
    ASSERT_NE(left, right);

    // A blocking capture completes one eye before starting the other. Each
    // refined eye must agree even when preview and refinement alternate eyes.
    ASSERT_TRUE(engine.takeFixedSizeScreenShot(output, 768, 96, Z3DScreenShotType::FullSideBySideStereoView));
    QImage captured;
    ASSERT_NO_FATAL_FAILURE(copyReadyFrame(engine, backend, captured, LeftEye));
    EXPECT_EQ(captured, left);
    ASSERT_NO_FATAL_FAILURE(copyReadyFrame(engine, backend, captured, RightEye));
    EXPECT_EQ(captured, right);
  }
}

TEST(Z3DImagePagingTest, OpenGLPagedStereoRefinement)
{
  if (qEnvironmentVariable("ATLAS_ENABLE_OPENGL_SMOKE_TEST") != QStringLiteral("1")) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_OPENGL_SMOKE_TEST=1 for stereo paging";
  }
  checkPagedStereoRefinement(RenderBackend::OpenGL);
}

TEST(ZVulkanImagePagingTest, PagedStereoRefinement)
{
  if (!vulkanSmokeEnabled()) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_VULKAN_SMOKE_TEST=1 for stereo paging";
  }
  checkPagedStereoRefinement(RenderBackend::Vulkan);
}

TEST(Z3DImagePagingTest, OpenGLAnalyticInteractiveCameraMoveAndResize)
{
  if (qEnvironmentVariable("ATLAS_ENABLE_OPENGL_SMOKE_TEST") != QStringLiteral("1")) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_OPENGL_SMOKE_TEST=1 with an OpenGL context to run the interactive camera smoke";
  }
  runAnalyticInteractiveCameraSmoke(RenderBackend::OpenGL);
}

TEST(Z3DImagePagingTest, OpenGLVolumeDiscoveryCoversInteractiveViewportRegardlessOfTargetScale)
{
  if (qEnvironmentVariable("ATLAS_ENABLE_OPENGL_SMOKE_TEST") != QStringLiteral("1")) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_OPENGL_SMOKE_TEST=1 to compare interactive volume discovery";
  }
  auto application = makeSmokeTestApplicationIfNeeded(RenderBackend::OpenGL);
  absl::FlagSaver flags;
  QImage reference;
  for (const auto* scale : {"1.0", "0.5", "1.5"}) {
    SCOPED_TRACE(scale);
    ASSERT_TRUE(setCommandLineOption("atlas_blockid_rt_scale", scale));
    QImage frame;
    const ScopedLogCapture extraRound("channel 0 round 1", absl::LogSeverity::kInfo);
    ASSERT_NO_FATAL_FAILURE(
      runAnalyticInteractiveCameraSmoke(RenderBackend::OpenGL, NavigationMode::Headless, false, &frame));
    ASSERT_FALSE(frame.isNull());
    EXPECT_EQ(extraRound.count(), 0u);
    if (reference.isNull()) {
      reference = frame;
    } else {
      EXPECT_EQ(frame, reference);
    }
  }
}

TEST(ZVulkanImagePagingTest, AnalyticInteractiveCameraMoveAndResize)
{
  if (!vulkanSmokeEnabled()) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_VULKAN_SMOKE_TEST=1 with a Vulkan ICD to run the interactive camera smoke";
  }
  runAnalyticInteractiveCameraSmoke(RenderBackend::Vulkan);
}

TEST(ZVulkanImagePagingTest, VolumeDiscoveryCoversInteractiveViewportRegardlessOfTargetScale)
{
  if (!vulkanSmokeEnabled()) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_VULKAN_SMOKE_TEST=1 to compare interactive volume discovery";
  }
  auto ownedApplication = makeSmokeTestApplicationIfNeeded();
  absl::FlagSaver flagSaver;
  ASSERT_TRUE(setCommandLineOption("atlas_vk_blockid_compaction_method", "append_storage_parallel_flush_gpu_unique"));
  ASSERT_TRUE(setCommandLineOption("atlas_benchmark_vk_blockid_compaction", "false"));
  QImage reference;
  for (const auto& [compute, scale] : {
         std::pair{"false", "1.0"},
         std::pair{"true",  "0.5"},
         std::pair{"false", "1.5"}
  }) {
    SCOPED_TRACE(scale);
    ASSERT_TRUE(setCommandLineOption("atlas_vk_compute_blockid_discovery", compute));
    ASSERT_TRUE(setCommandLineOption("atlas_blockid_rt_scale", scale));
    QImage frame;
    ASSERT_NO_FATAL_FAILURE(
      runAnalyticInteractiveCameraSmoke(RenderBackend::Vulkan, NavigationMode::Headless, false, &frame));
    ASSERT_FALSE(frame.isNull());
    if (reference.isNull()) {
      reference = frame;
    } else {
      EXPECT_EQ(frame, reference);
    }
  }
}

TEST(ZVulkanImagePagingTest, HiddenFirstChannelSurvivesEvictionBetweenSliceLayers)
{
  if (!vulkanSmokeEnabled()) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_VULKAN_SMOKE_TEST=1 to run the multi-channel paging smoke";
  }
  runAnalyticInteractiveCameraSmoke(RenderBackend::Vulkan, NavigationMode::Headless, /*hiddenFirstChannel=*/true);
}

TEST(Z3DImagePagingTest, OpenGLCanvasMotionRefinesOnReleaseAndIdle)
{
  if (qEnvironmentVariable("ATLAS_ENABLE_OPENGL_SMOKE_TEST") != QStringLiteral("1")) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_OPENGL_SMOKE_TEST=1 with an OpenGL context to run the canvas smoke";
  }
  runAnalyticInteractiveCameraSmoke(RenderBackend::OpenGL, NavigationMode::Smooth);
}

TEST(ZVulkanImagePagingTest, CanvasMotionRefinesOnReleaseAndIdle)
{
  if (!vulkanSmokeEnabled()) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_VULKAN_SMOKE_TEST=1 with a Vulkan ICD to run the canvas smoke";
  }
  runAnalyticInteractiveCameraSmoke(RenderBackend::Vulkan, NavigationMode::Smooth);
}

TEST(Z3DImagePagingTest, OpenGLCanvasMotionCanRefineImmediately)
{
  if (qEnvironmentVariable("ATLAS_ENABLE_OPENGL_SMOKE_TEST") != QStringLiteral("1")) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_OPENGL_SMOKE_TEST=1 with an OpenGL context to run the canvas smoke";
  }
  runAnalyticInteractiveCameraSmoke(RenderBackend::OpenGL, NavigationMode::Immediate);
}

TEST(ZVulkanImagePagingTest, CanvasMotionCanRefineImmediately)
{
  if (!vulkanSmokeEnabled()) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_VULKAN_SMOKE_TEST=1 with a Vulkan ICD to run the canvas smoke";
  }
  runAnalyticInteractiveCameraSmoke(RenderBackend::Vulkan, NavigationMode::Immediate);
}

void checkAnimationExportSize(RenderBackend backend)
{
  auto ownedApplication = makeSmokeTestApplicationIfNeeded(backend);
  absl::FlagSaver flagSaver;
  absl::SetFlag(&FLAGS_atlas_default_render_backend, backend);
  ZDoc doc;
  Z3DCanvas canvas(QString(), 320, 180);
  canvas.setDoc(&doc);
  Z3DRenderingEngine engine(doc);
  const auto initial = canvas.physicalSize();
  QSignalSpy initialized(&engine, &Z3DRenderingEngine::initialized);
  engine.initAndAttachToCanvas(&canvas, initial.x, initial.y, 320, 180, canvas.devicePixelRatio());
  ASSERT_EQ(initialized.count(), 1);
  ASSERT_EQ(static_cast<RenderBackend>(engine.globalParas().renderBackend.associatedData()), backend);
  Z3DAnimation animation(doc);
  animation.bindView(&engine);
  QSignalSpy errors(&engine, &Z3DRenderingEngine::renderingError);

  // Simulate a fractional-scale resize followed by one participant's guarded render target.
  const glm::uvec2 fullSize(513, 321);
  canvas.canvasSizeChanged(fullSize.x, fullSize.y, 342, 214, 1.5);
  const auto region = makeZ3DFixedRegionDescriptors(fullSize, 2, 16).front().attachmentExtent();
  const auto checkFrame = [&](std::optional<glm::ivec2> customSize, QSize expected) {
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    const auto folder = directory.path();
    engine.setOutputSize(region);
    ASSERT_NE(engine.outputSize(), fullSize);
    engine.export3DAnimation(&animation, {}, 24, 0, 1, customSize, true, Z3DScreenShotType::MonoView, &folder, true);
    ASSERT_TRUE(errors.isEmpty());
    EXPECT_EQ(engine.outputSize(), fullSize);
    const auto frames = QDir(folder).entryList({QStringLiteral("*.png")}, QDir::Files);
    ASSERT_EQ(frames.size(), 1);
    EXPECT_EQ(QImage(directory.filePath(frames.front())).size(), expected);
  };

  // Video dimensions round up to even pixels for either size choice.
  ASSERT_NO_FATAL_FAILURE(checkFrame(std::nullopt, QSize(514, 322)));
  ASSERT_NO_FATAL_FAILURE(checkFrame(glm::ivec2(321, 157), QSize(322, 158)));
}

TEST(Z3DAnimationExportTest, OpenGLUsesFullCanvasOrCustomSize)
{
  if (qEnvironmentVariable("ATLAS_ENABLE_OPENGL_SMOKE_TEST") != QStringLiteral("1")) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_OPENGL_SMOKE_TEST=1 with an OpenGL context to test animation export";
  }
  checkAnimationExportSize(RenderBackend::OpenGL);
}

TEST(Z3DAnimationExportTest, VulkanUsesFullCanvasOrCustomSize)
{
  if (!vulkanSmokeEnabled()) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_VULKAN_SMOKE_TEST=1 with a Vulkan ICD to test animation export";
  }
  checkAnimationExportSize(RenderBackend::Vulkan);
}

void checkDirectAnimationWrites(RenderBackend backend)
{
  auto ownedApplication = makeSmokeTestApplicationIfNeeded(backend);
  absl::FlagSaver flags;
  absl::SetFlag(&FLAGS_atlas_default_render_backend, backend);
  ASSERT_TRUE(setCommandLineOption("output_image_name_prefix", "frame_"));
  ASSERT_TRUE(setCommandLineOption("output_image_name_field_width", "4"));
  QTemporaryDir directory;
  ASSERT_TRUE(directory.isValid());
  const auto folder = directory.path();
  QFile video(directory.filePath("previous.mp4"));
  ASSERT_TRUE(video.open(QIODevice::WriteOnly));
  ASSERT_EQ(video.write("previous"), 8);
  video.close();

  ZDoc doc;
  Z3DRenderingEngine engine(doc);
  engine.init();
  Z3DAnimation animation(doc);
  animation.bindView(&engine);
  animation.setDuration(1.);
  QSignalSpy errors(&engine, &Z3DRenderingEngine::renderingError);
  const auto render = [&](bool skipVideo, int tileSize = 320, int endFrame = 13) {
    engine.export3DAnimation(&animation,
                             video.fileName(),
                             24,
                             1,
                             endFrame,
                             glm::ivec2(320, 240),
                             true,
                             Z3DScreenShotType::MonoView,
                             &folder,
                             skipVideo,
                             tileSize,
                             16);
  };

  // Fail the last write. Encoding must wait for it before replacing an existing video.
  const auto last = directory.filePath("frame_0012.png");
  ASSERT_TRUE(QDir().mkdir(last));
  render(false);
  ASSERT_EQ(errors.size(), 1);
  EXPECT_TRUE(errors.takeFirst().front().toString().contains("frame_0012.png"));
  ASSERT_TRUE(video.open(QIODevice::ReadOnly));
  EXPECT_EQ(video.readAll(), QByteArray("previous"));
  video.close();
  ASSERT_TRUE(QDir().rmdir(last));

  // Cancel after handing off a frame, then immediately reuse the same paths.
  auto cancel = QObject::connect(&engine, &Z3DRenderingEngine::progressChanged, &animation, [&](int percent) {
    if (percent > 0 && percent < 100) {
      engine.cancelCapture();
    }
  });
  render(true);
  QObject::disconnect(cancel);
  ASSERT_EQ(errors.size(), 1);
  EXPECT_EQ(errors.takeFirst().front().toString(), QStringLiteral("cancelled"));
  render(true);
  ASSERT_TRUE(errors.isEmpty());
  ASSERT_EQ(QDir(folder).entryList({"frame_*.png"}, QDir::Files).size(), 12);
  for (int i = 1; i <= 12; ++i) {
    EXPECT_EQ(QImage(directory.filePath(QString("frame_%1.png").arg(i, 4, 10, QChar('0')))).size(), QSize(320, 240));
  }

  // Both kinds of worker receive a folder and skip encoding. Only a supervisor's
  // temporary frames should differ from ordinary PNG output.
  const auto first = directory.filePath("frame_0001.png");
  const auto reference = directory.filePath("reference.png");
  for (const auto& [tileSize, endFrame] : {
         std::pair{320, 2},
         std::pair{320, 3},
         std::pair{160, 3}
  }) {
    SCOPED_TRACE(tileSize);
    SCOPED_TRACE(endFrame);
    ASSERT_TRUE(setCommandLineOption("animation_worker_temporary_frames", "false"));
    render(true, tileSize, endFrame);
    ASSERT_TRUE(errors.isEmpty());
    ZImg(first).save(reference);
    QFile frame(first);
    QFile ordinary(reference);
    ASSERT_TRUE(frame.open(QIODevice::ReadOnly));
    ASSERT_TRUE(ordinary.open(QIODevice::ReadOnly));
    const auto retained = frame.readAll();
    EXPECT_EQ(retained, ordinary.readAll());
    frame.close();
    ASSERT_TRUE(setCommandLineOption("animation_worker_temporary_frames", "true"));
    render(true, tileSize, endFrame);
    ASSERT_TRUE(errors.isEmpty());
    ASSERT_TRUE(frame.open(QIODevice::ReadOnly));
    EXPECT_NE(frame.readAll(), retained);
    EXPECT_EQ(QImage(first), QImage(reference));
  }
}

TEST(Z3DAnimationExportTest, VulkanWaitsForDirectFrameWrites)
{
  if (!vulkanSmokeEnabled()) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_VULKAN_SMOKE_TEST=1 to test animation export";
  }
  checkDirectAnimationWrites(RenderBackend::Vulkan);
}

TEST(Z3DAnimationExportTest, OpenGLWaitsForDirectFrameWrites)
{
  if (qEnvironmentVariable("ATLAS_ENABLE_OPENGL_SMOKE_TEST") != QStringLiteral("1")) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_OPENGL_SMOKE_TEST=1 to test animation export";
  }
  checkDirectAnimationWrites(RenderBackend::OpenGL);
}

void runPagedCameraReturnSmoke(RenderBackend backend)
{
  auto ownedApplication = makeSmokeTestApplicationIfNeeded(backend);
  absl::FlagSaver flagSaver;
  absl::SetFlag(&FLAGS_atlas_default_render_backend, backend);
  ASSERT_TRUE(setCommandLineOption("atlas_perf_mode", "light"));
  ASSERT_TRUE(setCommandLineOption("atlas_image_block_size", "256"));
  ASSERT_TRUE(setCommandLineOption("atlas_log_3d_paging_frame_stats", "true"));

  QTemporaryDir directory;
  ASSERT_TRUE(directory.isValid());
  const QString path = directory.filePath(QStringLiteral("pan.tif"));
  savePagedMipAndSliceFixture(path);

  enum class LoadOrder
  {
    EvictAndRestore,
    AFirst,
    BFirst,
    SavedHighPrecision
  };
  constexpr auto precisionKey = "High-precision paged interpolation Bool";
  QImage reference;
  QImage highPrecisionReference;
  QImage highPrecisionPlanarReference;
  json::object savedHighPrecision;
  for (const auto order :
       {LoadOrder::EvictAndRestore, LoadOrder::AFirst, LoadOrder::BFirst, LoadOrder::SavedHighPrecision}) {
    const bool evict = order == LoadOrder::EvictAndRestore;
    const uint32_t budgetMiB = evict ? 768 : 1680;
    ASSERT_TRUE(setCommandLineOption("atlas_vk_residency_budget_bytes", std::to_string(budgetMiB * 1024 * 1024)));
    ASSERT_TRUE(setCommandLineOption("atlas_3d_preview_max_dimension", evict ? "512" : "1024"));
    // Verify the grid the renderer actually allocates under this device's budget.
    const ScopedLogCapture grid(evict ? "imageCacheNumBlocks: (8, 1, 1)" : "imageCacheNumBlocks: (5, 3, 1)",
                                absl::LogSeverity::kInfo);
    ZDoc doc;
    QString error;
    const size_t id = doc.imgDoc().loadFile(path, error);
    ASSERT_NE(id, 0u) << error.toStdString();
    doc.imgDoc().setImgChannelColor(id, 0, col4(255, 255, 255));

    Z3DRenderingEngine engine(doc);
    engine.init();
    ASSERT_EQ(static_cast<RenderBackend>(engine.globalParas().renderBackend.associatedData()), backend);
    constexpr int width = 768;
    constexpr int height = 96;
    engine.setOutputSize(glm::uvec2(width, height));
    engine.globalParas().transparencyMethod.select(QStringLiteral("Weighted Average"));
    json::object state;
    engine.write(id, state);
    ASSERT_TRUE(state.contains(precisionKey));
    EXPECT_FALSE(state.at(precisionKey).as_bool());
    configureMipAndSlice(state);
    engine.read(id, order == LoadOrder::SavedHighPrecision ? savedHighPrecision : state);
    engine.camera().setFrustum(glm::radians(10.f), 1.f, 1.f, 2000.f);

    // Change just the live parameter, without reapplying other scene settings.
    ZBoolParameter* precision = nullptr;
    for (auto* parameter : engine.parametersOfViewSetting(id)) {
      if (parameter->jsonKey() == QLatin1String(precisionKey)) {
        precision = dynamic_cast<ZBoolParameter*>(parameter);
        break;
      }
    }
    ASSERT_NE(precision, nullptr);
    EXPECT_TRUE(precision->isVisible());
    EXPECT_TRUE(precision->isEnabled());

    const auto captureCurrent = [&](const QString& name) {
      const QString output = directory.filePath(name);
      EXPECT_TRUE(engine.takeFixedSizeScreenShot(output, width, height));
      EXPECT_GT(grid.count(), 0u);
      const QImage pixels(output);
      EXPECT_EQ(pixels.size(), QSize(width, height));
      return pixels;
    };
    const auto capture = [&](float x, const QString& name) {
      engine.camera().setCamera({x, 80.f, -768.f}, {x, 80.f, 32.f}, {0.f, -1.f, 0.f});
      return captureCurrent(name);
    };
    // Equal cuts use the paged transfer-function shader. Isolate the
    // front checkerboard from both the volume raycast and the green slice.
    const auto capturePlanar = [&](const QString& name) {
      json::object planar;
      engine.write(id, planar);
      planar["Show Z Slice Bool"] = false;
      planar["Z Cut FloatSpan"] = json::array{12.5, 12.5};
      engine.read(id, planar);
      return captureCurrent(name);
    };
    // The activity summary is suppressed on a completely resident frame.
    // Check that the render still ran and found all five bricks mapped.
    const auto switchPrecision = [&](bool enabled, const QString& name) {
      const ScopedLogCapture warm("filled 5 blocks (5 already mapped", absl::LogSeverity::kInfo);
      const ScopedLogCapture uploads("  GPU uploads:", absl::LogSeverity::kInfo);
      precision->setValue(enabled);
      const QImage pixels = captureCurrent(name);
      EXPECT_GT(warm.count(), 0u);
      EXPECT_EQ(uploads.count(), 0u);
      return pixels;
    };

    // Explicit interpolation must also match a cold render on a different
    // cache layout, even if the driver's normal mode already uses it.
    if (order == LoadOrder::SavedHighPrecision) {
      json::object restored;
      engine.write(id, restored);
      EXPECT_TRUE(restored.at(precisionKey).as_bool());
      EXPECT_EQ(capture(630.f, QStringLiteral("coldPrecise.png")), highPrecisionReference);

      // A screenshot would switch out of progressive rendering and reset
      // the pending work. Compare the actual interactive buffers instead.
      engine.compositor().setReadbackCompletionPolicy(ReadbackCompletionPolicy::WaitForCompletion);
      QImage cold, preview, refined;
      copyReadyFrame(engine, backend, cold);
      QSignalSpy progress(&engine, &Z3DRenderingEngine::progressChanged);
      QSignalSpy errors(&engine, &Z3DRenderingEngine::renderingError);
      precision->setValue(false);
      engine.renderFast();
      ASSERT_TRUE(errors.isEmpty());
      ASSERT_FALSE(progress.isEmpty());
      ASSERT_LT(progress.last().at(0).toInt(), 100);
      copyReadyFrame(engine, backend, preview);
      ASSERT_NE(preview, cold);

      progress.clear();
      precision->setValue(true);
      engine.render();
      ASSERT_TRUE(errors.isEmpty());
      ASSERT_FALSE(progress.isEmpty());
      EXPECT_LT(progress.first().at(0).toInt(), 100);
      EXPECT_EQ(progress.last().at(0).toInt(), 100);
      copyReadyFrame(engine, backend, refined);
      EXPECT_EQ(refined, cold);

      // This engine's first planar draw starts in explicit mode.
      EXPECT_EQ(capturePlanar(QStringLiteral("firstPlanarPrecise.png")), highPrecisionPlanarReference);
      continue;
    }

    // A fresh 5 x 3 x 1 cache has room for both views. Load in opposite
    // orders to put A in different slots without any eviction.
    if (order == LoadOrder::AFirst) {
      reference = capture(630.f, QStringLiteral("first.png"));
      expectVisibleMipAndSlice(reference);
      continue;
    }
    if (order == LoadOrder::BFirst) {
      const QImage b = capture(1890.f, QStringLiteral("firstB.png"));
      ASSERT_NE(b, reference);
      EXPECT_EQ(capture(630.f, QStringLiteral("afterB.png")), reference);
      EXPECT_EQ(switchPrecision(true, QStringLiteral("afterBPrecise.png")), highPrecisionReference);
      EXPECT_EQ(switchPrecision(false, QStringLiteral("afterBNormal.png")), reference);
      continue;
    }

    // An 8 x 1 x 1 cache forces two displaced A bricks to be uploaded again.
    const QImage a = capture(630.f, QStringLiteral("a.png"));
    expectVisibleMipAndSlice(a);
    const QImage b = capture(1890.f, QStringLiteral("b.png"));
    ASSERT_NE(a, b);
    auto& perf = Z3DPerfCollector::instance();
    const auto beforeReturn = perf.immediateStats();
    // Both backends report completed image uploads in the frame summary,
    // regardless of where the CPU obtained the displaced bricks.
    const ScopedLogCapture twoUploads(" blocks=2 page_directory=", absl::LogSeverity::kInfo);
    const QImage again = capture(630.f, QStringLiteral("again.png"));
    EXPECT_EQ(twoUploads.count(), 1u);
    // Only the Vulkan uploader tracks restores from its host shadows.
    if (backend == RenderBackend::Vulkan) {
      EXPECT_EQ(perf.immediateStats().since(beforeReturn).hostRestores, 2u);
    }
    EXPECT_EQ(a, again);
    highPrecisionReference = switchPrecision(true, QStringLiteral("evictedPrecise.png"));
    expectVisibleMipAndSlice(highPrecisionReference);
    engine.write(id, savedHighPrecision);
    ASSERT_TRUE(savedHighPrecision.at(precisionKey).as_bool());
    EXPECT_EQ(switchPrecision(false, QStringLiteral("evictedNormal.png")), a);

    // Exercise both planar programs on the power-of-two grid. The two
    // interpolation modes can produce identical pixels on some devices.
    const QImage planar = capturePlanar(QStringLiteral("planar.png"));
    EXPECT_NE(planar, a);
    highPrecisionPlanarReference = switchPrecision(true, QStringLiteral("planarPrecise.png"));
    EXPECT_EQ(switchPrecision(false, QStringLiteral("planarNormal.png")), planar);
  }
}

TEST(ZVulkanImagePagingTest, CameraReturnPreservesPagedMipAndSliceAfterSlotReuse)
{
  if (!vulkanSmokeEnabled()) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_VULKAN_SMOKE_TEST=1 with a Vulkan ICD to run the camera-return smoke";
  }
  runPagedCameraReturnSmoke(RenderBackend::Vulkan);
}

TEST(Z3DImagePagingTest, OpenGLCameraReturnPreservesPagedMipAndSliceAfterSlotReuse)
{
  if (qEnvironmentVariable("ATLAS_ENABLE_OPENGL_SMOKE_TEST") != QStringLiteral("1")) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_OPENGL_SMOKE_TEST=1 with an OpenGL context to run the camera-return smoke";
  }
  runPagedCameraReturnSmoke(RenderBackend::OpenGL);
}

void checkPagedChannelRangeEdits(RenderBackend backend)
{
  auto application = makeSmokeTestApplicationIfNeeded(backend);
  absl::FlagSaver flags;
  absl::SetFlag(&FLAGS_atlas_default_render_backend, backend);
  ASSERT_TRUE(setCommandLineOption("atlas_image_block_size", "64"));
  ASSERT_TRUE(setCommandLineOption("atlas_log_3d_paging_frame_stats", "true"));
  QTemporaryDir directory;
  ASSERT_TRUE(directory.isValid());
  const auto path = directory.filePath(QStringLiteral("ranges.nim"));
  // Exceed the resident texture limit but keep the view inside a single
  // brick per channel. Both channels remain nonempty after the range edit.
  ZImg volume(ZImgInfo(2049, 16, 16, 2));
  volume.fill(96);
  // Only the red channel has an empty second brick, including its halo.
  for (size_t z = 0; z < volume.depth(); ++z) {
    for (size_t y = 0; y < volume.height(); ++y) {
      std::fill_n(volume.data<uint8_t>(58, y, z, 0), 64, 0);
    }
  }
  volume.save(path, FileFormat::HDF5Img);
  ZDoc doc;
  QString error;
  const auto id = doc.imgDoc().loadFile(path, error);
  ASSERT_NE(id, 0u) << error.toStdString();
  doc.imgDoc().setImgChannelColor(id, 0, col4(255, 0, 0));
  doc.imgDoc().setImgChannelColor(id, 1, col4(0, 255, 0));
  Z3DRenderingEngine engine(doc);
  engine.init();
  ASSERT_EQ(static_cast<RenderBackend>(engine.globalParas().renderBackend.associatedData()), backend);
  engine.globalParas().transparencyMethod.select(QStringLiteral("Weighted Average"));
  engine.camera().setCamera({30.f, 8.f, -72.f}, {30.f, 8.f, 8.f}, {0.f, -1.f, 0.f});
  engine.camera().setFrustum(glm::radians(10.f), 1.f, 1.f, 1000.f);
  json::object state;
  engine.write(id, state);
  state["Full Resolution Rendering Bool"] = true;
  state["Compositing StringIntOption"] = "MIP Opaque";
  state["Bound Box StringIntOption"] = "No Bound Box";
  const auto output = directory.filePath(QStringLiteral("range.png"));
  const auto capture = [&](double maximum, bool visible, int expectedBlocks) {
    state["Channel 1 Display Range DoubleSpan"] = json::array{0., maximum};
    state["Show Channel 1 Bool"] = visible;
    engine.read(id, state);
    const ScopedLogCapture uploads("  GPU uploads:", absl::LogSeverity::kInfo);
    const ScopedLogCapture blocks(" blocks=" + std::to_string(expectedBlocks) + " page_directory=",
                                  absl::LogSeverity::kInfo);
    EXPECT_TRUE(engine.takeFixedSizeScreenShot(output, 64, 64));
    EXPECT_EQ(uploads.count(), expectedBlocks == 0 ? 0u : 1u);
    EXPECT_EQ(blocks.count(), uploads.count());
    return QImage(output);
  };
  const auto initial = capture(255., true, 2);
  const auto edited = capture(128., true, 1);
  // A collapsed interval from a scene or a control must not invalidate
  // the current mapping or reach a zero-width transfer function.
  EXPECT_EQ(capture(0., true, 0), edited);
  ZDoubleSpanParameter* range = nullptr;
  for (auto* parameter : engine.parametersOfViewSetting(id)) {
    if (parameter->name() == QStringLiteral("Channel 1 Display Range")) {
      range = qobject_cast<ZDoubleSpanParameter*>(parameter);
    }
  }
  ASSERT_NE(range, nullptr);
  ASSERT_EQ(range->get(), glm::dvec2(0., 128.));
  std::unique_ptr<QWidget> widget(range->createWidget());
  const auto boxes = widget->findChildren<QDoubleSpinBox*>();
  ASSERT_EQ(boxes.size(), 2);
  boxes[1]->setValue(0.);
  EXPECT_EQ(boxes[1]->value(), 128.);
  EXPECT_EQ(boxes[0]->maximum(), 128.);
  EXPECT_EQ(range->get(), glm::dvec2(0., 128.));
  ASSERT_EQ(initial.size(), QSize(64, 64));
  ASSERT_EQ(edited.size(), initial.size());
  EXPECT_GT(qRed(edited.pixel(32, 32)), qRed(initial.pixel(32, 32)));
  EXPECT_GT(qGreen(edited.pixel(32, 32)), 0);
  const auto hidden = capture(128., false, 0);
  EXPECT_NE(hidden, edited);
  EXPECT_EQ(capture(255., false, 0), hidden);
  EXPECT_EQ(capture(255., true, 1), initial);

  // Interrupt refinement after the first channel. The new view straddles
  // two different bricks, so the previous request list cannot be reused.
  engine.compositor().setReadbackCompletionPolicy(ReadbackCompletionPolicy::WaitForCompletion);
  engine.setOutputSize(glm::uvec2(64u));
  engine.camera().setCamera({210.f, 8.f, -72.f}, {210.f, 8.f, 8.f}, {0.f, -1.f, 0.f});
  QSignalSpy progress(&engine, &Z3DRenderingEngine::progressChanged);
  engine.renderFast();
  engine.renderFast();
  ASSERT_FALSE(progress.isEmpty());
  EXPECT_LT(progress.last().at(0).toInt(), 100);
  engine.camera().setCamera({120.f, 8.f, -72.f}, {120.f, 8.f, 8.f}, {0.f, -1.f, 0.f});
  engine.render();
  QImage refined, captured;
  copyReadyFrame(engine, backend, refined);
  const auto both = capture(255., true, 0);
  copyReadyFrame(engine, backend, captured);
  EXPECT_EQ(refined, captured);

  // The red discovery now skips one known-empty brick. Invalidating
  // green alone must reload both of its bricks, including that one.
  state["Channel 2 Display Range DoubleSpan"] = json::array{0., 128.};
  const auto green = capture(255., true, 2);
  for (const int x : {8, 56}) {
    EXPECT_GT(qGreen(green.pixel(x, 32)), qGreen(both.pixel(x, 32)));
  }

  const auto constantPath = directory.filePath(QStringLiteral("constant.nim"));
  ZImg constant(ZImgInfo(16, 16, 16, 1, 1, 4, VoxelFormat::Float));
  constant.fill(42.f);
  constant.save(constantPath, FileFormat::HDF5Img);
  ZImgPack pack(ZImgSource(constantPath, ZImgRegion(), 0, FileFormat::HDF5Img));
  ASSERT_EQ(pack.rangeMin(), 42.);
  ASSERT_EQ(pack.rangeMax(), 42.);
  Z3DImgFilter filter(engine.globalParas());
  filter.setData(pack);
  const auto* span = qobject_cast<ZDoubleSpanParameter*>(filter.parameter(QStringLiteral("Channel 1 Display Range")));
  ASSERT_NE(span, nullptr);
  EXPECT_LT(span->lowerValue(), span->upperValue());
  EXPECT_GE(span->upperValue(), 42.);

  const auto invalidPath = directory.filePath(QStringLiteral("invalid-bounds.nim"));
  constant.fill(std::numeric_limits<float>::quiet_NaN());
  constant.save(invalidPath, FileFormat::HDF5Img);
  ZImgPack invalid(ZImgSource(invalidPath, ZImgRegion(), 0, FileFormat::HDF5Img));
  QSignalSpy errors(&filter, &Z3DImgFilter::renderingError);
  filter.setData(invalid);
  EXPECT_EQ(errors.count(), 1);
  EXPECT_FALSE(filter.isReady(MonoEye));
}

TEST(ZVulkanImagePagingTest, RangeEditsPreserveOtherChannels)
{
  if (!vulkanSmokeEnabled()) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_VULKAN_SMOKE_TEST=1 to test paged range edits";
  }
  checkPagedChannelRangeEdits(RenderBackend::Vulkan);
}

TEST(Z3DImagePagingTest, OpenGLRangeEditsPreserveOtherChannels)
{
  if (qEnvironmentVariable("ATLAS_ENABLE_OPENGL_SMOKE_TEST") != QStringLiteral("1")) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_OPENGL_SMOKE_TEST=1 to test paged range edits";
  }
  checkPagedChannelRangeEdits(RenderBackend::OpenGL);
}

TEST(Z3DImagePagingTest, OpenGLResidentChannelUploadsPreservePixelsAndUnpackBinding)
{
  if (qEnvironmentVariable("ATLAS_ENABLE_OPENGL_SMOKE_TEST") != QStringLiteral("1")) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_OPENGL_SMOKE_TEST=1 to test resident volume uploads";
  }
  auto app = makeSmokeTestApplicationIfNeeded(RenderBackend::OpenGL);
  absl::FlagSaver flags;
  absl::SetFlag(&FLAGS_atlas_default_render_backend, RenderBackend::OpenGL);
  ZDoc doc;
  Z3DRenderingEngine engine(doc);
  engine.init();

  QTemporaryDir directory;
  ASSERT_TRUE(directory.isValid());
  const auto path = directory.filePath(QStringLiteral("resident.tif"));
  // Odd row length, distinct consecutive planes and a partial final upload.
  ZImg source(ZImgInfo(513, 257, 71));
  auto* pixels = source.channelData(0);
  for (size_t i = 0; i < source.byteNumber(); ++i) {
    pixels[i] = static_cast<uint8_t>(i + i / source.width());
  }
  source.save(path, FileFormat::Tiff);
  ZImgPack pack(ZImgSource(path, ZImgRegion(), 0, FileFormat::Tiff));
  constexpr uint64_t mib = 1024 * 1024;
  std::vector<glm::dvec2> ranges(1, glm::dvec2(0., 255.));
  Z3DImg image(pack, glm::vec3(1.f), ranges, {64 * mib, mib});
  ASSERT_FALSE(image.isVolumeDownsampled());

  Z3DVertexBufferObject sentinel;
  sentinel.bind(GL_PIXEL_UNPACK_BUFFER);
  GLint expectedBinding = 0;
  glGetIntegerv(GL_PIXEL_UNPACK_BUFFER_BINDING, &expectedBinding);
  ASSERT_NE(expectedBinding, 0);
  std::vector<uint8_t> actual(source.byteNumber());
  for (const double lower : {0., 37., 0.}) {
    SCOPED_TRACE(lower);
    ranges.front().x = lower;
    image.setChannelDisplayRanges(ranges);
    const auto* texture = image.channelTexture(0);
    ASSERT_NE(texture, nullptr);
    GLint binding = 0;
    glGetIntegerv(GL_PIXEL_UNPACK_BUFFER_BINDING, &binding);
    EXPECT_EQ(binding, expectedBinding);
    texture->downloadTextureToBuffer(GL_RED, GL_UNSIGNED_BYTE, actual.data());
    const auto expected = image.channelImageShared(0);
    ASSERT_EQ(expected->channelByteNumber(), actual.size());
    EXPECT_TRUE(std::equal(actual.begin(), actual.end(), expected->channelData(0)));
  }
  sentinel.release(GL_PIXEL_UNPACK_BUFFER);
}

void runVolumeCapacitySmoke(bool compute, int size)
{
  auto ownedApplication = makeSmokeTestApplicationIfNeeded();
  absl::FlagSaver flagSaver;
  absl::SetFlag(&FLAGS_atlas_default_render_backend, RenderBackend::Vulkan);
  ASSERT_TRUE(setCommandLineOption("atlas_vk_residency_budget_bytes", std::to_string(256u * 1024 * 1024)));
  ASSERT_TRUE(setCommandLineOption("atlas_image_block_size", "256"));
  ASSERT_TRUE(setCommandLineOption("atlas_3d_preview_max_dimension", "512"));
  ASSERT_TRUE(setCommandLineOption("atlas_blockid_rt_max_attachments", "8"));
  ASSERT_TRUE(setCommandLineOption("atlas_vk_blockid_compaction_method", "append_storage_parallel_flush_gpu_unique"));
  ASSERT_TRUE(setCommandLineOption("atlas_benchmark_vk_blockid_compaction", "false"));
  ASSERT_TRUE(setCommandLineOption("atlas_vk_compute_blockid_discovery", compute ? "true" : "false"));
  ASSERT_TRUE(setCommandLineOption("atlas_volume_rendering_analytic_ray_setup", "true"));
  QTemporaryDir directory;
  ASSERT_TRUE(directory.isValid());
  const auto source = directory.filePath(QStringLiteral("volume.tif"));
  savePagedMipAndSliceFixture(source);
  ZDoc doc;
  QString error;
  const auto id = doc.imgDoc().loadFile(source, error);
  ASSERT_NE(id, 0u) << error.toStdString();
  Z3DRenderingEngine engine(doc);
  engine.init();
  ASSERT_EQ(static_cast<RenderBackend>(engine.globalParas().renderBackend.associatedData()), RenderBackend::Vulkan);
  engine.globalParas().transparencyMethod.select(QStringLiteral("Weighted Average"));
  engine.globalParas().geometriesAAMode.select(QStringLiteral("None"));
  json::object state;
  engine.write(id, state);
  configureMipAndSlice(state);
  state["Show Z Slice Bool"] = false;
  state["Bound Box StringIntOption"] = "No Bound Box";
  engine.read(id, state);
  engine.camera().setFrustum(glm::radians(10.f), 1.f, 1.f, 2000.f);
  engine.camera().setCamera({630.f, 80.f, -768.f}, {630.f, 80.f, 32.f}, {0.f, -1.f, 0.f});

  constexpr int border = 16;
  const auto capture = [&](const QString& name, int tile) {
    const auto path = directory.filePath(name);
    EXPECT_TRUE(engine.takeFixedSizeScreenShot(path, size, size, Z3DScreenShotType::MonoView, tile, border));
    return QImage(path);
  };
  const ScopedLogCapture retries("ATLAS_EXPORT_REGION_RETRY", absl::LogSeverity::kInfo);
  const QImage split = capture(QStringLiteral("split.png"), size);
  ASSERT_EQ(split.size(), QSize(size, size));
  EXPECT_GT(qGray(split.pixel(size / 2, size / 2)), 0);
  EXPECT_EQ(retries.count(), 1u);
  EXPECT_EQ(capture(QStringLiteral("manual.png"), size / 2), split);
  EXPECT_EQ(retries.count(), 1u);
  EXPECT_EQ(capture(QStringLiteral("repeat.png"), size), split);
  EXPECT_EQ(retries.count(), 2u);
}

TEST(ZVulkanImagePagingTest, SubdividesVolumeBeforeOversizedRasterDiscovery)
{
  if (!vulkanSmokeEnabled()) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_VULKAN_SMOKE_TEST=1 to run the volume capacity smoke";
  }
  // Eight raster outputs and the image cache fill the budget before the last accumulator is counted.
  runVolumeCapacitySmoke(/*compute=*/false, 1024);
}

TEST(ZVulkanImagePagingTest, SubdividesBeforeComputeDiscoveryWhenRefinementExceedsBudget)
{
  if (!vulkanSmokeEnabled()) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_VULKAN_SMOKE_TEST=1 to run the volume capacity smoke";
  }
  // Discovery fits without raster outputs. The two accumulators, channel layers
  // and merged output together exceed the space left by the image cache.
  runVolumeCapacitySmoke(/*compute=*/true, 1536);
}

void runSliceCaptureRetrySmoke(RenderBackend backend)
{
  auto ownedApplication = makeSmokeTestApplicationIfNeeded(backend);
  absl::FlagSaver flagSaver;
  absl::SetFlag(&FLAGS_atlas_default_render_backend, backend);
  ASSERT_TRUE(setCommandLineOption("atlas_image_block_size", "256"));
  ASSERT_TRUE(setCommandLineOption("atlas_3d_preview_max_dimension", "512"));
  QTemporaryDir directory;
  ASSERT_TRUE(directory.isValid());
  const QString source = directory.filePath(QStringLiteral("slice.tif"));
  // The width forces paging. Every visible brick has fine detail missing from the preview.
  ZImg volume(ZImgInfo(2520, 756, 16));
  volume.fill(1);
  for (size_t y = 0; y < volume.height(); ++y) {
    auto* row = volume.data<uint8_t>(0, y, 8);
    for (size_t x = 0; x < volume.width(); ++x) {
      row[x] = (x / 4 + y / 5) % 2 == 0 ? 32 : 224;
    }
  }
  volume.save(source, FileFormat::Tiff);

  constexpr int size = 512;
  constexpr auto mono = Z3DScreenShotType::MonoView;
  std::array<std::array<QImage, 2>, 2> references;
  for (const bool restricted : {false, true}) {
    // Both APIs honor this cache tier override. The two tiers fit sixteen and eight bricks.
    const uint32_t budgetMiB = restricted ? 768 : 1680;
    ASSERT_TRUE(setCommandLineOption("atlas_vk_residency_budget_bytes", std::to_string(budgetMiB * 1024 * 1024)));
    ZDoc doc;
    QString error;
    const size_t id = doc.imgDoc().loadFile(source, error);
    ASSERT_NE(id, 0u) << error.toStdString();
    doc.imgDoc().setImgChannelColor(id, 0, col4(255, 255, 255));
    Z3DRenderingEngine engine(doc);
    engine.init();
    ASSERT_EQ(static_cast<RenderBackend>(engine.globalParas().renderBackend.associatedData()), backend);
    engine.globalParas().transparencyMethod.select(QStringLiteral("Weighted Average"));
    engine.globalParas().geometriesAAMode.select(QStringLiteral("None"));
    engine.compositor().setReadbackCompletionPolicy(ReadbackCompletionPolicy::WaitForCompletion);
    QSignalSpy errors(&engine, &Z3DRenderingEngine::renderingError);
    json::object state;
    engine.write(id, state);
    configureMipAndSlice(state, 8);
    state["Bound Box StringIntOption"] = "No Bound Box";
    state["High-precision paged interpolation Bool"] = true;
    for (const bool planar : {false, true}) {
      SCOPED_TRACE(planar ? "transfer function" : "colormap");
      state["Show Channel 1 Bool"] = planar;
      state["Show Z Slice Bool"] = !planar;
      if (planar) {
        state["Z Cut FloatSpan"] = json::array{8.5, 8.5};
      }
      engine.setOutputSize(glm::uvec2(size));
      engine.read(id, state);
      // A 384 × 384 voxel view centered on a 252 × 252 brick also sees its eight neighbors.
      engine.camera().setCamera({1134.f, 378.f, -759.5f}, {1134.f, 378.f, 8.5f}, {0.f, -1.f, 0.f});
      engine.camera().setFrustum(2.f * std::atan(0.25f), 1.f, 1.f, 2000.f);
      const ScopedLogCapture retries("ATLAS_EXPORT_REGION_RETRY", absl::LogSeverity::kInfo);

      // The first 448-pixel tile still needs all nine bricks. Its neighbors test edge cropping.
      for (const int tile : {0, 448}) {
        SCOPED_TRACE(tile);
        const size_t before = retries.count();
        const QString name = QStringLiteral("slice-%1-%2-%3.png").arg(budgetMiB).arg(planar ? 1 : 0).arg(tile);
        const QString output = directory.filePath(name);
        // Use the exact same projections in the reference. Moving a rasterized
        // slice to another tile can change a color by one level on OpenGL.
        auto& reference = references[planar][tile != 0];
        constexpr int border = 16;
        if (!restricted) {
          const int half = (tile ? tile : size) / 2;
          ASSERT_TRUE(engine.takeFixedSizeScreenShot(output, size, size, mono, half, border));
          reference = QImage(output);
          ASSERT_EQ(reference.size(), QSize(size, size));
          if (tile) {
            // Only the bottom-left parent needs splitting. The top and right
            // edge tiles retain their original extents in the restricted run.
            ASSERT_TRUE(engine.takeFixedSizeScreenShot(output, size, size, mono, tile, border));
            const QImage edges(output);
            ASSERT_EQ(edges.size(), reference.size());
            QPainter painter(&reference);
            painter.setCompositionMode(QPainter::CompositionMode_Source);
            painter.drawImage(0, 0, edges, 0, 0, size, size - tile);
            painter.drawImage(tile, 0, edges, tile, 0, size - tile, size);
          }
          EXPECT_EQ(retries.count(), 0u);
          EXPECT_GT(std::abs(qGreen(reference.pixel(256, 256)) - qGreen(reference.pixel(260, 256))), 100);
        } else {
          QSignalSpy presented(&engine, &Z3DRenderingEngine::renderingFinished);
          ASSERT_TRUE(engine.takeFixedSizeScreenShot(output, size, size, mono, tile, border));
          ASSERT_EQ(retries.count(), before + 1);
          EXPECT_TRUE(presented.isEmpty());
          EXPECT_FALSE(engine.hasNewRenderingFlag());
          EXPECT_EQ(QImage(output), reference);
          if (!tile) {
            EXPECT_EQ(engine.outputSize(), glm::uvec2(size));
          }
        }
        ASSERT_TRUE(errors.isEmpty());
      }
      if (restricted) {
        // The same over-capacity view should still finish interactively with preview samples.
        const ScopedLogCapture capacity("Slice paging capacity exceeded");
        const size_t before = retries.count();
        engine.setOutputSize(glm::uvec2(size));
        engine.renderFast();
        engine.render();
        ASSERT_TRUE(errors.isEmpty());
        QImage interactive;
        ASSERT_NO_FATAL_FAILURE(copyReadyFrame(engine, backend, interactive));
        EXPECT_GT(capacity.count(), 0u);
        EXPECT_EQ(retries.count(), before);

        // Saving the current view must revalidate the interactive fallback.
        const QString saved = directory.filePath(QStringLiteral("current-%1.png").arg(planar ? 1 : 0));
        engine.takeScreenShot(saved, mono);
        ASSERT_TRUE(errors.isEmpty());
        EXPECT_GT(retries.count(), before);
        EXPECT_EQ(QImage(saved).size(), QSize(size, size));
        EXPECT_EQ(engine.outputSize(), glm::uvec2(size));
        EXPECT_FALSE(engine.hasNewRenderingFlag());
      }
    }

    if (restricted) {
      if (backend == RenderBackend::Vulkan) {
        // Exercise worker submission and readback even on a single-adapter machine.
        const auto selection = engine.activeVulkanDeviceSelection();
        engine.configureVulkanTileWorkers(std::span(&selection, 1u));
        const ScopedLogCapture retries("ATLAS_EXPORT_REGION_RETRY", absl::LogSeverity::kInfo);
        const QString path = directory.filePath(QStringLiteral("worker.png"));
        ASSERT_TRUE(engine.takeFixedSizeScreenShot(path, size, size, mono, 448, 16));
        EXPECT_EQ(retries.count(), 1u);
        EXPECT_EQ(QImage(path), references[1][1]);
        ASSERT_TRUE(errors.isEmpty());
      }
      // A guard this wide still spans the nine bricks at the smallest possible interior.
      const QString output = directory.filePath(QStringLiteral("protected.png"));
      ASSERT_TRUE(references[0][0].save(output));
      const ScopedLogCapture capacity("Slice paging capacity exceeded");
      EXPECT_FALSE(engine.takeFixedSizeScreenShot(output, size, size, mono, 64, 448));
      EXPECT_GT(capacity.count(), 0u);
      EXPECT_FALSE(errors.isEmpty());
      EXPECT_EQ(QImage(output), references[0][0]);
    }
  }
}

TEST(Z3DImagePagingTest, OpenGLRetriesOverCapacitySliceCaptures)
{
  if (qEnvironmentVariable("ATLAS_ENABLE_OPENGL_SMOKE_TEST") != QStringLiteral("1")) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_OPENGL_SMOKE_TEST=1 to run the slice capture smoke";
  }
  runSliceCaptureRetrySmoke(RenderBackend::OpenGL);
}

TEST(ZVulkanImagePagingTest, RetriesOverCapacitySliceCaptures)
{
  if (!vulkanSmokeEnabled()) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_VULKAN_SMOKE_TEST=1 to run the slice capture smoke";
  }
  runSliceCaptureRetrySmoke(RenderBackend::Vulkan);
}

TEST(Z3DImagePagingTest, OpenGLImageReplacementDisconnectsPreviousPack)
{
  if (qEnvironmentVariable("ATLAS_ENABLE_OPENGL_SMOKE_TEST") != QStringLiteral("1")) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_OPENGL_SMOKE_TEST=1 with an OpenGL context to run the replacement smoke";
  }
  auto ownedApplication = makeSmokeTestApplicationIfNeeded(RenderBackend::OpenGL);
  absl::FlagSaver flagSaver;
  absl::SetFlag(&FLAGS_atlas_default_render_backend, RenderBackend::OpenGL);
  ASSERT_TRUE(setCommandLineOption("atlas_3d_preview_max_dimension", "128"));
  QTemporaryDir directory;
  ASSERT_TRUE(directory.isValid());
  const QString path = directory.filePath(QStringLiteral("replacement.tif"));
  // The fixture exceeds the native 3D texture limit and exposes the full-resolution control.
  savePagedMipAndSliceFixture(path);

  // Both packs outlive the filter. Signal delivery is synchronous on the engine thread.
  ZImgPack original(ZImgSource(path, ZImgRegion(), 0, FileFormat::Tiff));
  ZImgPack replacement(ZImgSource(path, ZImgRegion(), 0, FileFormat::Tiff));
  ZDoc doc;
  Z3DRenderingEngine engine(doc);
  engine.init();
  int otherListenerCalls = 0;
  Z3DImgFilter filter(engine.globalParas());
  QSignalSpy errors(&filter, &Z3DImgFilter::renderingError);
  filter.setData(original);
  ASSERT_TRUE(errors.isEmpty());
  auto* fullResolution = dynamic_cast<ZBoolParameter*>(filter.parameter(QStringLiteral("Full Resolution Rendering")));
  ASSERT_NE(fullResolution, nullptr);
  ASSERT_TRUE(fullResolution->isEnabled());
  Q_EMIT original.enterSubregionView(128.f, 80.f, 8.f);
  ASSERT_TRUE(fullResolution->get());
  Q_EMIT original.exitSubregionView();
  ASSERT_FALSE(fullResolution->get());

  QObject::connect(&original, &ZImgPack::enterSubregionView, &filter, [&otherListenerCalls]() {
    ++otherListenerCalls;
  });
  filter.setData(replacement);
  ASSERT_TRUE(errors.isEmpty());
  ASSERT_FALSE(fullResolution->get());
  Q_EMIT original.enterSubregionView(128.f, 80.f, 8.f);
  EXPECT_EQ(otherListenerCalls, 1);
  EXPECT_FALSE(fullResolution->get());

  Q_EMIT replacement.enterSubregionView(128.f, 80.f, 8.f);
  ASSERT_TRUE(fullResolution->get());
  Q_EMIT original.exitSubregionView();
  EXPECT_TRUE(fullResolution->get());
  Q_EMIT replacement.exitSubregionView();
  EXPECT_FALSE(fullResolution->get());
  EXPECT_TRUE(errors.isEmpty());

  // Inspect both menu connections at teardown without opening a modal menu.
  EXPECT_FALSE(
    QObject::disconnect(&filter, &Z3DImgFilter::showImgContextMenu, &original, &ZImgPack::show3DImgContextMenu));
  EXPECT_TRUE(
    QObject::disconnect(&filter, &Z3DImgFilter::showImgContextMenu, &replacement, &ZImgPack::show3DImgContextMenu));
}

TEST(Z3DImagePagingTest, OpenGLPersistentLeasesBelongToTheirOwners)
{
  if (qEnvironmentVariable("ATLAS_ENABLE_OPENGL_SMOKE_TEST") != QStringLiteral("1")) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_OPENGL_SMOKE_TEST=1 with an OpenGL context to run the lease lifetime smoke";
  }
  auto ownedApplication = makeSmokeTestApplicationIfNeeded(RenderBackend::OpenGL);
  absl::FlagSaver flagSaver;
  absl::SetFlag(&FLAGS_atlas_default_render_backend, RenderBackend::OpenGL);
  ZDoc doc;
  Z3DRenderingEngine engine(doc);
  engine.init();

  // The engine's pool outlives both lease owners and the filter's renderer.
  using Lease = Z3DScratchResourcePool::RenderTargetLease;
  Lease retained;
  const glm::uvec2 size(32u, 32u);
  {
    Z3DImgFilter filter(engine.globalParas());
    auto& renderer = filter.rendererBase();
    renderer.acquirePersistentTempRenderTarget2D(retained, size);
    ASSERT_TRUE(retained);
    // A backend switch can still return all registered slots while the owners are live.
    renderer.releasePersistentLeases();
    ASSERT_FALSE(retained);
    renderer.acquirePersistentTempRenderTarget2D(retained, size);
    ASSERT_TRUE(retained);

    // Model a derived filter member that dies before its base. A separate allocation
    // makes a second visit from the base destructor detectable under AddressSanitizer.
    auto early = std::make_unique<Lease>();
    renderer.acquirePersistentTempRenderTarget2D(*early, size);
    ASSERT_TRUE(*early);
    auto* target = early->renderTarget;
    early.reset();
    auto reused = renderer.scratchPool().acquireTempRenderTarget2D(size);
    EXPECT_EQ(reused.renderTarget, target);
  }
  // Teardown must leave an owner that outlives the renderer in control of its slot.
  EXPECT_TRUE(retained);
}

TEST(Z3DImagePagingTest, OpenGLScaleChangeRefreshesPagedMipAndSliceLevels)
{
  if (qEnvironmentVariable("ATLAS_ENABLE_OPENGL_SMOKE_TEST") != QStringLiteral("1")) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_OPENGL_SMOKE_TEST=1 with an OpenGL context to run the scale smoke";
  }
  auto ownedApplication = makeSmokeTestApplicationIfNeeded(RenderBackend::OpenGL);
  absl::FlagSaver flagSaver;
  absl::SetFlag(&FLAGS_atlas_default_render_backend, RenderBackend::OpenGL);
  ASSERT_TRUE(setCommandLineOption("atlas_image_block_size", "256"));
  ASSERT_TRUE(setCommandLineOption("atlas_vk_residency_budget_bytes", std::to_string(1680u * 1024 * 1024)));
  QTemporaryDir directory;
  ASSERT_TRUE(directory.isValid());
  const QString path = directory.filePath(QStringLiteral("scale.tif"));
  savePagedMipAndSliceFixture(path);

  // Without physical spacing, changing Z scale from 1 to 4 takes the 2048 preview
  // from two levels to four. The 512 preview always has four, so it supplies a
  // same-device reference that never needs a LEVEL_COUNT change.
  std::array<QImage, 2> scaledReference;
  for (const bool changeDepth : {false, true}) {
    SCOPED_TRACE(changeDepth ? "two to four levels" : "four-level control");
    ASSERT_TRUE(setCommandLineOption("atlas_3d_preview_max_dimension", changeDepth ? "2048" : "512"));
    ZDoc doc;
    QString error;
    const size_t id = doc.imgDoc().loadFile(path, error);
    ASSERT_NE(id, 0u) << error.toStdString();
    doc.imgDoc().setImgChannelColor(id, 0, col4(255, 255, 255));
    Z3DRenderingEngine engine(doc);
    engine.init();
    ASSERT_EQ(static_cast<RenderBackend>(engine.globalParas().renderBackend.associatedData()), RenderBackend::OpenGL);
    // At this resolution the scaled view needs level 1 (2 x 2 x 1), which a
    // stale two-level shader would mistake for the resident preview.
    constexpr int width = 448;
    constexpr int height = 56;
    engine.setOutputSize(glm::uvec2(width, height));
    engine.globalParas().transparencyMethod.select(QStringLiteral("Weighted Average"));
    json::object state;
    engine.write(id, state);
    configureMipAndSlice(state);
    engine.read(id, state);
    engine.camera().setCamera({630.f, 80.f, -768.f}, {630.f, 80.f, 32.f}, {0.f, -1.f, 0.f});
    engine.camera().setFrustum(glm::radians(10.f), 1.f, 1.f, 2000.f);
    Z3DTransformParameter* transform = nullptr;
    ZBoolParameter* precision = nullptr;
    for (auto* parameter : engine.parametersOfViewSetting(id)) {
      if (parameter->jsonKey() == QStringLiteral("Coord Transform 3DTransform")) {
        transform = dynamic_cast<Z3DTransformParameter*>(parameter);
      } else if (parameter->jsonKey() == QStringLiteral("High-precision paged interpolation Bool")) {
        precision = dynamic_cast<ZBoolParameter*>(parameter);
      }
    }
    ASSERT_NE(transform, nullptr);
    ASSERT_NE(precision, nullptr);
    const auto captureBoth = [&]() {
      std::array<QImage, 2> pixels;
      for (size_t mode = 0; mode < pixels.size(); ++mode) {
        precision->setValue(mode != 0);
        const QString output = directory.filePath(QStringLiteral("frame.png"));
        EXPECT_TRUE(engine.takeFixedSizeScreenShot(output, width, height));
        pixels[mode] = QImage(output);
        EXPECT_EQ(pixels[mode].size(), QSize(width, height));
      }
      return pixels;
    };
    // Prime both programs. A return-only comparison can pass even if the
    // scaled frame was rendered entirely from the wrong preview.
    const auto initial = captureBoth();
    const ScopedLogCapture levelOne("levelScale: (2, 2, 1)", absl::LogSeverity::kInfo);
    transform->setScale({1.f, 1.f, 4.f});
    const auto scaled = captureBoth();
    EXPECT_GT(levelOne.count(), 0u);
    if (changeDepth) {
      EXPECT_EQ(scaled, scaledReference);
    } else {
      scaledReference = scaled;
    }
    transform->setScale({1.f, 1.f, 1.f});
    EXPECT_EQ(captureBoth(), initial);
  }
}

void runOrthographicSliceDepthSmoke(RenderBackend backend)
{
  auto ownedApplication = makeSmokeTestApplicationIfNeeded(backend);
  absl::FlagSaver flagSaver;
  absl::SetFlag(&FLAGS_atlas_default_render_backend, backend);
  QTemporaryDir directory;
  ASSERT_TRUE(directory.isValid());
  const QString source = directory.filePath(QStringLiteral("orthographic.tif"));
  ZImg volume(ZImgInfo(128, 96, 96));
  volume.fill(1);
  // Looking along +Z, the gray peak precedes the green slice on the left
  // and lies behind it on the right. Both peaks exceed the slice intensity.
  for (size_t dz = 0; dz < 3; ++dz) {
    std::fill_n(volume.data<uint8_t>(0, 0, 47 + dz), 128 * 96, 48);
    for (size_t y = 0; y < volume.height(); ++y) {
      std::fill_n(volume.data<uint8_t>(0, y, 44 + dz), 64, 211);
      std::fill_n(volume.data<uint8_t>(64, y, 51 + dz), 64, 183);
    }
  }
  // A separate plane below both MIP peaks. Black neighbors reveal any
  // interpolation along Z when sampling the center of this slice.
  std::fill_n(volume.data<uint8_t>(0, 0, 63), 128 * 96 * 3, 0);
  for (size_t y = 0; y < volume.height(); ++y) {
    std::fill_n(volume.data<uint8_t>(0, y, 64), 64, 16);
    std::fill_n(volume.data<uint8_t>(64, y, 64), 64, 144);
  }
  volume.save(source, FileFormat::Tiff);
  ZDoc doc;
  QString error;
  const size_t id = doc.imgDoc().loadFile(source, error);
  ASSERT_NE(id, 0u) << error.toStdString();
  doc.imgDoc().setImgChannelColor(id, 0, col4(255, 255, 255));

  Z3DRenderingEngine engine(doc);
  engine.init();
  ASSERT_EQ(static_cast<RenderBackend>(engine.globalParas().renderBackend.associatedData()), backend);
  engine.setOutputSize(glm::uvec2(320, 240));
  engine.globalParas().transparencyMethod.select(QStringLiteral("Weighted Average"));
  engine.globalParas().geometriesAAMode.select(QStringLiteral("None"));
  json::object state;
  engine.write(id, state);
  configureMipAndSlice(state, 48, 2.0);
  state["Bound Box StringIntOption"] = "No Bound Box";
  auto& transform = state.at("Coord Transform 3DTransform").as_object();
  // Changing the world unit must preserve visibility. Reflecting X must
  // exchange the two peaks even when the volume is clipped.
  for (const float xScale : {1.f, 0.001f, -1.f}) {
    SCOPED_TRACE(xScale);
    const float scale = std::abs(xScale);
    transform["Scale Vec3"] = json::array{xScale, scale, scale};
    engine.read(id, state);
    if (xScale < 0.f) {
      auto& cut = engine.globalParas().globalXCut;
      cut.setMode(ZCutSpanParameter::Mode::Normalized);
      cut.setNormalized({0.1, 0.9});
    }
    auto camera = engine.camera().get();
    camera.setProjectionType(Z3DCamera::ProjectionType::Orthographic);
    camera.setFieldOfView(glm::radians(30.f));
    camera.setCamera({xScale * 64.f, scale * 48.f, -scale * 94.f},
                     {xScale * 64.f, scale * 48.f, scale * 48.f},
                     {0.f, -1.f, 0.f});
    engine.camera().set(camera);
    ASSERT_TRUE(engine.camera().get().isOrthographicProjection());

    const QString output = directory.filePath(QStringLiteral("orthographic.png"));
    ASSERT_TRUE(engine.takeFixedSizeScreenShot(output, 320, 240));
    const QImage pixels(output);
    ASSERT_EQ(pixels.size(), QSize(320, 240));
    const auto front = pixels.pixelColor(xScale > 0.f ? 80 : 240, 120);
    const auto rear = pixels.pixelColor(xScale > 0.f ? 240 : 80, 120);
    EXPECT_NEAR(front.red(), 211, 2);
    EXPECT_NEAR(front.green(), 211, 2);
    EXPECT_NEAR(front.blue(), 211, 2);
    EXPECT_NEAR(rear.red(), 0, 2);
    EXPECT_NEAR(rear.green(), 48, 2);
    EXPECT_NEAR(rear.blue(), 0, 2);
    // A slice in the previous draw must not leave the volume on nearest
    // filtering. This pixel straddles the two slabs on the front side.
    const auto edge = pixels.pixelColor(xScale > 0.f ? 159 : 160, 120);
    EXPECT_GT(edge.red(), 100);
    EXPECT_LT(edge.red(), 165);

    if (xScale == 1.f) {
      // Weighted Blended has already tested both peaks against the slice.
      // Its estimated depth must not hide the foreground peak on resolve.
      engine.globalParas().transparencyMethod.select(QStringLiteral("Weighted Blended"));
      ASSERT_TRUE(engine.takeFixedSizeScreenShot(output, 320, 240));
      const QImage blended(output);
      ASSERT_EQ(blended.size(), QSize(320, 240));
      EXPECT_NEAR(blended.pixelColor(80, 120).red(), 211, 2);
      EXPECT_NEAR(blended.pixelColor(240, 120).red(), 0, 2);
      EXPECT_NEAR(blended.pixelColor(240, 120).green(), 48, 2);
      engine.globalParas().transparencyMethod.select(QStringLiteral("Weighted Average"));

      // The left peak maps to translucent red over the green slice.
      // Applying alpha twice during accumulation would halve the red value.
      const Z3DTransferFunctionParameter red(QStringLiteral("Transfer Function 1"),
                                             0.,
                                             1.,
                                             glm::col4(0, 0, 0, 0),
                                             glm::col4(255, 0, 0, 128),
                                             256);
      auto translucent = state;
      translucent["Compositing StringIntOption"] = "Maximum Intensity Projection";
      translucent["Transfer Function 1 3DTransferFunction"] = red.jsonValue();
      engine.read(id, translucent);
      for (const auto& mode : {QStringLiteral("Weighted Average"), QStringLiteral("Weighted Blended")}) {
        SCOPED_TRACE(mode.toStdString());
        engine.globalParas().transparencyMethod.select(mode);
        ASSERT_TRUE(engine.takeFixedSizeScreenShot(output, 320, 240));
        const QImage overlay(output);
        ASSERT_EQ(overlay.size(), QSize(320, 240));
        const auto pixel = overlay.pixelColor(80, 120);
        const float alpha = 211.f / 255.f * (128.f / 255.f);
        EXPECT_NEAR(pixel.red(), 211.f * alpha, 2);
        EXPECT_NEAR(pixel.green(), 48.f * (1.f - alpha), 2);
        EXPECT_NEAR(pixel.blue(), 0, 2);
      }
      engine.globalParas().transparencyMethod.select(QStringLiteral("Weighted Average"));

      auto sliceOnly = state;
      sliceOnly["Show Channel 1 Bool"] = false;
      sliceOnly["Z Slice Position Int"] = 64;
      engine.read(id, sliceOnly);
      engine.setOutputSize(glm::uvec2(320, 240));
      const float voxelsPerPixel = engine.camera().get().frustumNearPlaneSize().x / 320.f;
      ASSERT_TRUE(engine.takeFixedSizeScreenShot(output, 320, 240));
      const QImage slice(output);
      ASSERT_EQ(slice.size(), QSize(320, 240));
      // The view is centered halfway between voxel centers 63.5 and 64.5.
      // Check both flat regions and the linear ramp across their boundary.
      for (int x : {156, 158, 159, 160, 161, 163}) {
        SCOPED_TRACE(x);
        const float weight = std::clamp(0.5f + (x + 0.5f - 160.f) * voxelsPerPixel, 0.f, 1.f);
        const auto color = slice.pixelColor(x, 120);
        EXPECT_NEAR(color.red(), 0, 2);
        EXPECT_NEAR(color.green(), 16.f + 128.f * weight, 2);
        EXPECT_NEAR(color.blue(), 0, 2);
      }

      // Reload just the colormap on the same image. Both draws must replace
      // the previous GPU lookup table even though its dimensions are unchanged.
      auto redSlice = sliceOnly;
      const ZColorMapParameter redMap(QStringLiteral("Slice Channel 1 Colormap"),
                                      0.0,
                                      1.0,
                                      glm::col4(0, 0, 0, 255),
                                      glm::col4(255, 0, 0, 255));
      redSlice["Slice Channel 1 Colormap ColorMap"] = redMap.jsonValue();
      engine.read(id, redSlice);
      ASSERT_TRUE(engine.takeFixedSizeScreenShot(output, 320, 240));
      const auto redPixel = QImage(output).pixelColor(240, 120);
      EXPECT_NEAR(redPixel.red(), 144, 2);
      EXPECT_NEAR(redPixel.green(), 0, 2);
      engine.read(id, sliceOnly);
      ASSERT_TRUE(engine.takeFixedSizeScreenShot(output, 320, 240));
      EXPECT_EQ(QImage(output), slice);

      // The oblique slice crosses the right slab in front of its MIP peak.
      // Moving it out of the image must reveal the background or the peak,
      // even if the compositor reuses a target from the previous frame.
      auto oblique = sliceOnly;
      oblique["Show Z Slice Bool"] = false;
      oblique["Show Oblique Slice Bool"] = true;
      oblique["Oblique Slice Normal Vec3"] = json::array{0.001, 0., 1.};
      for (const bool showVolume : {false, true}) {
        SCOPED_TRACE(showVolume);
        oblique["Show Channel 1 Bool"] = showVolume;
        for (const double distance : {48.57, -10., 48.57}) {
          SCOPED_TRACE(distance);
          oblique["Oblique Slice Distance to Origin Float"] = distance;
          engine.read(id, oblique);
          ASSERT_TRUE(engine.takeFixedSizeScreenShot(output, 320, 240));
          const QImage result(output);
          ASSERT_EQ(result.size(), QSize(320, 240));
          const auto color = result.pixelColor(200, 120);
          if (distance > 0.) {
            EXPECT_NEAR(color.green(), 48, 2);
            EXPECT_NEAR(color.red(), 0, 2);
          } else if (showVolume) {
            EXPECT_NEAR(color.red(), 183, 2);
            EXPECT_NEAR(color.green(), 183, 2);
          } else {
            EXPECT_EQ(color.red(), color.green());
          }
        }
      }
    }
  }
}

TEST(Z3DImageDepthTest, OpenGLOrthographicSliceOccludesOnlyTheRearPeak)
{
  if (qEnvironmentVariable("ATLAS_ENABLE_OPENGL_SMOKE_TEST") != QStringLiteral("1")) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_OPENGL_SMOKE_TEST=1 with an OpenGL context to run the orthographic depth smoke";
  }
  runOrthographicSliceDepthSmoke(RenderBackend::OpenGL);
}

TEST(ZVulkanImageDepthTest, OrthographicSliceOccludesOnlyTheRearPeak)
{
  if (!vulkanSmokeEnabled()) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_VULKAN_SMOKE_TEST=1 with a Vulkan ICD to run the orthographic depth smoke";
  }
  runOrthographicSliceDepthSmoke(RenderBackend::Vulkan);
}

void runSupersampledMipEdgeSmoke(RenderBackend backend)
{
  auto app = makeSmokeTestApplicationIfNeeded(backend);
  absl::FlagSaver flags;
  absl::SetFlag(&FLAGS_atlas_default_render_backend, backend);
  QTemporaryDir directory;
  ASSERT_TRUE(directory.isValid());
  const auto source = directory.filePath(QStringLiteral("checker.tif"));
  // At the peak plane one voxel spans one output pixel. Checker transitions
  // cross both the full frame edges and the interior 40-pixel tile seams.
  ZImg volume(ZImgInfo(128, 112, 16));
  volume.fill(0);
  for (size_t z = 6; z < 10; ++z) {
    for (size_t y = 0; y < volume.height(); ++y) {
      auto* row = volume.data<uint8_t>(0, y, z);
      for (size_t x = 0; x < volume.width(); ++x) {
        row[x] = (x / 2 + y / 2) % 2 == 0 ? 32 : 224;
      }
    }
  }
  volume.save(source, FileFormat::Tiff);
  ZDoc doc;
  QString error;
  const auto id = doc.imgDoc().loadFile(source, error);
  ASSERT_NE(id, 0u) << error.toStdString();
  doc.imgDoc().setImgChannelColor(id, 0, col4(255, 255, 255));
  Z3DRenderingEngine engine(doc);
  engine.init();
  ASSERT_EQ(static_cast<RenderBackend>(engine.globalParas().renderBackend.associatedData()), backend);
  engine.setOutputSize(glm::uvec2(96, 80));
  engine.globalParas().geometriesAAMode.select(QStringLiteral("2x2"));
  json::object state;
  engine.write(id, state);
  state["Compositing StringIntOption"] = "MIP Opaque";
  state["Channel 1 Display Range DoubleSpan"] = json::array{0., 255.};
  state["Bound Box StringIntOption"] = "No Bound Box";
  engine.read(id, state);
  engine.camera().setCamera({64.f, 56.f, -152.f}, {64.f, 56.f, 8.f}, {0.f, -1.f, 0.f});
  engine.camera().setFrustum(2.f * std::atan(0.25f), 1.f, 1.f, 1000.f);
  const auto output = directory.filePath(QStringLiteral("mip.png"));
  const auto oit = backend == RenderBackend::Vulkan ? QStringLiteral("Per-Pixel Fragment List (PPLL Exact)")
                                                    : QStringLiteral("Dual Depth Peeling");
  for (const auto& mode : {oit, QStringLiteral("Blend Delayed")}) {
    SCOPED_TRACE(mode.toStdString());
    engine.globalParas().transparencyMethod.select(mode);
    ASSERT_TRUE(engine.takeFixedSizeScreenShot(output, 96, 80));
    const QImage full(output);
    ASSERT_EQ(full.size(), QSize(96, 80));
    ASSERT_GT(std::abs(qRed(full.pixel(0, 0)) - qRed(full.pixel(2, 0))), 40);
    ASSERT_TRUE(engine.takeFixedSizeScreenShot(output, 96, 80, Z3DScreenShotType::MonoView, 40, 4));
    const QImage tiled(output);
    ASSERT_EQ(tiled.size(), full.size());
    for (int y = 0; y < full.height(); ++y) {
      for (int x = 0; x < full.width(); ++x) {
        ASSERT_NEAR(qRed(tiled.pixel(x, y)), qRed(full.pixel(x, y)), 1) << x << ", " << y;
      }
    }
  }
}

TEST(Z3DImageDepthTest, OpenGLSupersampledMipMatchesAcrossTileAndFrameEdges)
{
  if (qEnvironmentVariable("ATLAS_ENABLE_OPENGL_SMOKE_TEST") != QStringLiteral("1")) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_OPENGL_SMOKE_TEST=1 to run the supersampled MIP smoke";
  }
  runSupersampledMipEdgeSmoke(RenderBackend::OpenGL);
}

TEST(ZVulkanImageDepthTest, SupersampledMipMatchesAcrossTileAndFrameEdges)
{
  if (!vulkanSmokeEnabled()) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_VULKAN_SMOKE_TEST=1 to run the supersampled MIP smoke";
  }
  runSupersampledMipEdgeSmoke(RenderBackend::Vulkan);
}

TEST(ZVulkanImageDepthTest, VolumeAndSliceMergeIncludeSeventeenthChannel)
{
  if (!vulkanSmokeEnabled()) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_VULKAN_SMOKE_TEST=1 to run the multi-channel merge smoke";
  }
  auto ownedApplication = makeSmokeTestApplicationIfNeeded();
  absl::FlagSaver flags;
  absl::SetFlag(&FLAGS_atlas_default_render_backend, RenderBackend::Vulkan);
  QTemporaryDir directory;
  ASSERT_TRUE(directory.isValid());
  const auto source = directory.filePath(QStringLiteral("channels.nim"));
  // All channels hit the same depths. Only the last adds green and blue.
  constexpr size_t channels = 17;
  ZImg volume(ZImgInfo(32, 32, 16, channels));
  volume.fill(0);
  for (size_t c = 0; c < channels; ++c) {
    for (size_t z = 6; z < 10; ++z) {
      for (size_t y = 8; y < 24; ++y) {
        std::fill_n(volume.data<uint8_t>(8, y, z, c), 16, 255);
      }
    }
  }
  volume.save(source, FileFormat::HDF5Img);
  ZDoc doc;
  QString error;
  const auto id = doc.imgDoc().loadFile(source, error);
  ASSERT_NE(id, 0u) << error.toStdString();
  for (size_t c = 0; c < channels; ++c) {
    doc.imgDoc().setImgChannelColor(id, c, c == channels - 1 ? col4(255, 255, 255) : col4(255, 0, 0));
  }
  Z3DRenderingEngine engine(doc);
  engine.init();
  ASSERT_EQ(static_cast<RenderBackend>(engine.globalParas().renderBackend.associatedData()), RenderBackend::Vulkan);
  engine.globalParas().transparencyMethod.select(QStringLiteral("Weighted Average"));
  engine.globalParas().geometriesAAMode.select(QStringLiteral("None"));
  engine.read(json::object{
    {"Compositor", json::object{{"Show Axis Bool", false}, {"Show Background Bool", false}}}
  });
  engine.camera().setCamera({16.f, 16.f, -72.f}, {16.f, 16.f, 8.f}, {0.f, -1.f, 0.f});
  engine.camera().setFrustum(2.f * std::atan(0.25f), 1.f, 1.f, 1000.f);
  json::object state;
  engine.write(id, state);
  state["Bound Box StringIntOption"] = "No Bound Box";
  const auto output = directory.filePath(QStringLiteral("merge.png"));
  for (const auto* mode : {"Maximum Intensity Projection", "Direct Volume Rendering"}) {
    SCOPED_TRACE(mode);
    state["Compositing StringIntOption"] = mode;
    QImage reference;
    for (bool all : {false, true}) {
      for (size_t c = 1; c <= channels; ++c) {
        state["Show Channel " + std::to_string(c) + " Bool"] = all || c == channels;
      }
      engine.read(id, state);
      ASSERT_TRUE(engine.takeFixedSizeScreenShot(output, 64, 64));
      const QImage image(output);
      ASSERT_EQ(image.size(), QSize(64, 64));
      if (!all) {
        ASSERT_GT(qBlue(image.pixel(32, 32)), 128);
        reference = image;
      } else {
        EXPECT_EQ(image, reference);
      }
    }
  }
  // Slices merge every channel independently of the volume visibility flags.
  for (size_t c = 1; c <= channels; ++c) {
    state["Show Channel " + std::to_string(c) + " Bool"] = false;
  }
  state["Show Z Slice Bool"] = true;
  state["Z Slice Position Int"] = 8;
  engine.read(id, state);
  ASSERT_TRUE(engine.takeFixedSizeScreenShot(output, 64, 64));
  const QImage slice(output);
  ASSERT_EQ(slice.size(), QSize(64, 64));
  EXPECT_GT(qBlue(slice.pixel(32, 32)), 128);
}

void setOrthographicTestView(Z3DRenderingEngine& engine, float eyeZ)
{
  engine.setOutputSize(glm::uvec2(320, 240));
  engine.globalParas().geometriesAAMode.select(QStringLiteral("None"));
  auto camera = engine.camera().get();
  camera.setProjectionType(Z3DCamera::ProjectionType::Orthographic);
  camera.setFieldOfView(glm::radians(30.f));
  camera.setCamera({64.f, 48.f, eyeZ}, {64.f, 48.f, 48.f}, {0.f, -1.f, 0.f});
  engine.camera().set(camera);
}

void setSphereTestView(Z3DRenderingEngine& engine)
{
  setOrthographicTestView(engine, -134.f);
  engine.globalParas().setDevicePixelRatio(1.f);
  json::object compositor;
  engine.compositor().write(compositor);
  compositor["Show Axis Bool"] = false;
  compositor["Show Background Bool"] = false;
  engine.compositor().read(compositor);
}

void runPunctaMaterialSmoke(RenderBackend backend, bool ellipsoids)
{
  auto app = makeSmokeTestApplicationIfNeeded(backend);
  absl::FlagSaver flags;
  absl::SetFlag(&FLAGS_atlas_default_render_backend, backend);
  // Split 7 + 4 so the second segment must restart at point seven in every stream.
  // The first sphere segment also exercises a full group plus a tail.
  const char* budget = ellipsoids ? "atlas_ellipsoid_preferred_instance_budget_per_segment"
                                  : "atlas_sphere_preferred_instance_budget_per_segment";
  ASSERT_TRUE(setCommandLineOption(budget, "7"));
  QTemporaryDir directory;
  ASSERT_TRUE(directory.isValid());
  ZDoc doc;
  std::list<ZPunctum> points;
  const std::array<col4, 3> colors{
    {{255, 0, 0}, {0, 255, 0}, {0, 0, 255}}
  };
  constexpr size_t count = 11;
  const auto center = [](size_t i) {
    return glm::vec3(24.f + 8.f * i, 48.f, 48.f);
  };
  for (size_t i = 0; i < count; ++i) {
    const auto p = center(i);
    auto& point = points.emplace_back(p.x, p.y, p.z, 3.);
    if (ellipsoids) {
      point.setRadii(i % 2 == 0 ? 3.5 : 1.25, i % 2 == 0 ? 1.25 : 3.5, 2.);
    }
    point.setColor(colors[i % colors.size()]);
    point.setMaxIntensity(20. + 20. * i);
  }
  const auto id =
    doc.punctaDoc().addPunctaFromExternalSource(ZPuncta(points), QStringLiteral("puncta"), QString{}, json::object{});
  const auto& originals = doc.punctaDoc().punctaPack(id).punctaPts();
  ASSERT_EQ(originals.size(), count);
  Z3DRenderingEngine engine(doc);
  engine.init();
  ASSERT_EQ(static_cast<RenderBackend>(engine.globalParas().renderBackend.associatedData()), backend);
  setSphereTestView(engine);
  json::object state;
  engine.write(id, state);
  state["Bound Box StringIntOption"] = "No Bound Box";
  state["Color Mode StringIntOption"] = "Original Point Color";
  const auto path = directory.filePath(QStringLiteral("puncta.png"));
  const auto draw = [&](bool dynamic, bool uniform = false) {
    SCOPED_TRACE(dynamic);
    state["Use Same Size Bool"] = uniform;
    state["Calculate Material Property From Intensity Bool"] = dynamic;
    engine.read(id, state);
    ASSERT_TRUE(engine.takeFixedSizeScreenShot(path, 320, 240));
    const QImage image(path);
    ASSERT_EQ(image.size(), QSize(320, 240));
    auto& picking = engine.globalParas().pickingManager;
    for (size_t i = 0; i < count; ++i) {
      SCOPED_TRACE(i);
      const int x = static_cast<int>(engine.camera().get().worldToScreen(center(i), {0, 0, 320, 240}).x);
      EXPECT_EQ(picking.pickingObjectAtWidgetPos({x, 120}).object, originals[i]);
      const auto pixel = image.pixel(x, 120);
      const std::array<int, 3> rgb{qRed(pixel), qGreen(pixel), qBlue(pixel)};
      EXPECT_GT(rgb[i % 3], rgb[(i + 1) % 3]);
      EXPECT_GT(rgb[i % 3], rgb[(i + 2) % 3]);
      if (ellipsoids) {
        // The projected radii are about 3 and 9 pixels, so a 5-pixel offset distinguishes them.
        // Alternating the long axis also tests the transform offset after the split.
        const glm::ivec2 alongX(x + 5, 120);
        const glm::ivec2 alongY(x, 125);
        if (uniform) {
          // Changing only the axes must also refresh an already resident stream.
          const glm::ivec2 outside(x + 7, 120);
          EXPECT_EQ(qAlpha(image.pixel(outside.x, outside.y)), 0);
          EXPECT_EQ(picking.pickingObjectAtWidgetPos(outside).object, nullptr);
          continue;
        }
        const auto hit = i % 2 == 0 ? alongX : alongY;
        const auto miss = i % 2 == 0 ? alongY : alongX;
        EXPECT_GT(qAlpha(image.pixel(hit.x, hit.y)), 0);
        EXPECT_EQ(qAlpha(image.pixel(miss.x, miss.y)), 0);
        EXPECT_EQ(picking.pickingObjectAtWidgetPos(hit).object, originals[i]);
        EXPECT_EQ(picking.pickingObjectAtWidgetPos(miss).object, nullptr);
      }
    }
  };
  draw(true);
  const QImage material(path);
  draw(false);
  EXPECT_NE(QImage(path), material);
  draw(true);
  EXPECT_EQ(QImage(path), material);
  if (ellipsoids) {
    draw(true, true);
    // The first draw uploads transient data. The second reads the promoted buffers.
    draw(true, true);
    EXPECT_NE(QImage(path), material);
    draw(true);
    EXPECT_EQ(QImage(path), material);
  }
}

TEST(Z3DGeometryTest, VulkanSegmentedSphereMaterialsAndPicking)
{
  if (!vulkanSmokeEnabled()) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_VULKAN_SMOKE_TEST=1 for the sphere material smoke";
  }
  runPunctaMaterialSmoke(RenderBackend::Vulkan, false);
}

TEST(Z3DGeometryTest, OpenGLSegmentedSphereMaterialsAndPicking)
{
  if (qEnvironmentVariable("ATLAS_ENABLE_OPENGL_SMOKE_TEST") != QStringLiteral("1")) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_OPENGL_SMOKE_TEST=1 for the sphere material smoke";
  }
  runPunctaMaterialSmoke(RenderBackend::OpenGL, false);
}

TEST(Z3DGeometryTest, VulkanSegmentedEllipsoidMaterialsAndPicking)
{
  if (!vulkanSmokeEnabled()) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_VULKAN_SMOKE_TEST=1 for the ellipsoid material smoke";
  }
  runPunctaMaterialSmoke(RenderBackend::Vulkan, true);
}

TEST(Z3DGeometryTest, OpenGLSegmentedEllipsoidMaterialsAndPicking)
{
  if (qEnvironmentVariable("ATLAS_ENABLE_OPENGL_SMOKE_TEST") != QStringLiteral("1")) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_OPENGL_SMOKE_TEST=1 for the ellipsoid material smoke";
  }
  runPunctaMaterialSmoke(RenderBackend::OpenGL, true);
}

void runSwcModeSwitchSmoke(RenderBackend backend)
{
  auto app = makeSmokeTestApplicationIfNeeded(backend);
  absl::FlagSaver flags;
  absl::SetFlag(&FLAGS_atlas_default_render_backend, backend);
  ASSERT_TRUE(setCommandLineOption("atlas_cone_preferred_instance_budget_per_segment", "1"));
  ASSERT_TRUE(setCommandLineOption("atlas_sphere_preferred_instance_budget_per_segment", "2"));
  QTemporaryDir directory;
  ASSERT_TRUE(directory.isValid());
  ZDoc doc;
  ZSwc swc;
  auto root = swc.appendRoot(SwcNode(1, 1, 64., 48., 48., 5., -1));
  swc.appendChild(root, SwcNode(2, 3, 32., 48., 48., 4., 1));
  swc.appendChild(root, SwcNode(3, 3, 96., 48., 48., 6., 1));
  const auto id = doc.swcDoc().addSwcFromMemory(std::move(swc), QStringLiteral("switch.swc"));
  auto& pack = doc.swcDoc().swcPack(id);
  Z3DRenderingEngine engine(doc);
  engine.init();
  ASSERT_EQ(static_cast<RenderBackend>(engine.globalParas().renderBackend.associatedData()), backend);
  setSphereTestView(engine);
  json::object state;
  engine.write(id, state);
  state["Bound Box StringIntOption"] = "No Bound Box";
  state["Color Vec4"] = json::array{0., 1., 0., 1.};
  state["Root Color Vec4"] = json::array{0., 0., 1., 1.};
  state["Leaf Color Vec4"] = json::array{1., 0., 0., 1.};
  const auto path = directory.filePath(QStringLiteral("switch.png"));
  auto& picking = engine.globalParas().pickingManager;
  const auto draw = [&](const char* mode, const char* colorMode) {
    SCOPED_TRACE(mode);
    SCOPED_TRACE(colorMode);
    state["Rendering Mode StringIntOption"] = mode;
    state["Color Mode StringIntOption"] = colorMode;
    engine.read(id, state);
    ASSERT_TRUE(engine.takeFixedSizeScreenShot(path, 320, 240));
    const QImage first(path);
    ASSERT_EQ(first.size(), QSize(320, 240));
    engine.compositor().invalidateResult();
    ASSERT_TRUE(engine.takeFixedSizeScreenShot(path, 320, 240));
    EXPECT_EQ(QImage(path), first);
  };

  // Change the number of color streams at fixed vertex count. The two
  // segments have opposite radius order, but both leaves must be red.
  draw("Normal", "Single Color");
  const QImage reference(path);
  EXPECT_GT(qGreen(reference.pixel(120, 120)), qRed(reference.pixel(120, 120)));
  EXPECT_EQ(picking.pickingObjectAtWidgetPos({160, 120}).object, &pack);
  // Recolor an already resident tree. Both cone segments and the independently
  // batched spheres must update while their shared picking ID stays valid.
  state["Color Vec4"] = json::array{1., 0., 0., 1.};
  draw("Normal", "Single Color");
  const QImage red(path);
  for (int x : {81, 120, 160, 200, 239}) {
    EXPECT_GT(qRed(red.pixel(x, 120)), qGreen(red.pixel(x, 120)));
    EXPECT_EQ(picking.pickingObjectAtWidgetPos({x, 120}).object, &pack);
  }

  // Edit just the color. Reapplying the whole view also signals a transform change.
  const auto parameters = engine.parametersOfViewSetting(id);
  const auto color = std::ranges::find(parameters, QStringLiteral("Color Vec4"), &ZParameter::jsonKey);
  ASSERT_NE(color, parameters.end());
  const auto depth = picking.depthAtWidgetPos({81, 120});
  state["Color Vec4"] = json::array{0., 1., 0., 1.};
  (*color)->read(state);
  const bool strictBudget =
    backend == RenderBackend::Vulkan &&
    engine.globalParas().scratchPool().ensureVulkanDevice().residencyManager().strictBudgetActive();
  EXPECT_EQ(picking.canReusePicking(MonoEye, {320, 240}), !strictBudget);
  EXPECT_FALSE(picking.canReusePicking(RightEye, {320, 240}));
  EXPECT_FALSE(picking.canReusePicking(MonoEye, {640, 480}));
  ASSERT_TRUE(engine.takeFixedSizeScreenShot(path, 320, 240));
  EXPECT_EQ(QImage(path), reference);
  EXPECT_EQ(picking.pickingObjectAtWidgetPos({81, 120}).object, &pack);
  EXPECT_FLOAT_EQ(picking.depthAtWidgetPos({81, 120}), depth);
  EXPECT_EQ(picking.pickingObjectAtWidgetPos({278, 120}).object, nullptr);

  // A second edit before the next frame must still move the picks. Translating
  // parallel to the image plane keeps the camera and depth range unchanged.
  const auto transform =
    std::ranges::find(parameters, QStringLiteral("Coord Transform 3DTransform"), &ZParameter::jsonKey);
  ASSERT_NE(transform, parameters.end());
  auto shiftedTransform = state.at("Coord Transform 3DTransform").as_object();
  shiftedTransform["Translation Vec3"] = json::value_from(glm::vec3(16.f, 0.f, 0.f));
  (*color)->readValue(json::array{1., 0., 0., 1.});
  (*transform)->readValue(shiftedTransform);
  EXPECT_FALSE(picking.canReusePicking(MonoEye, {320, 240}));
  ASSERT_TRUE(engine.takeFixedSizeScreenShot(path, 320, 240));
  const QImage translated(path);
  EXPECT_EQ(qAlpha(translated.pixel(81, 120)), 0);
  EXPECT_EQ(picking.pickingObjectAtWidgetPos({81, 120}).object, nullptr);
  EXPECT_GT(qRed(translated.pixel(278, 120)), qGreen(translated.pixel(278, 120)));
  EXPECT_EQ(picking.pickingObjectAtWidgetPos({278, 120}).object, &pack);

  draw("Normal", "Topology");
  const QImage gradient(path);
  for (int sign : {-1, 1}) {
    const auto inner = gradient.pixel(160 + sign * 20, 120);
    const auto outer = gradient.pixel(160 + sign * 60, 120);
    EXPECT_GT(qBlue(inner), qRed(inner));
    EXPECT_GT(qRed(outer), qBlue(outer));
  }
  draw("Normal", "Single Color");
  EXPECT_EQ(QImage(path), reference);
  draw("Cylinder", "Single Color");
  EXPECT_EQ(picking.pickingObjectAtWidgetPos({120, 120}).object, &pack);
  for (const char* mode : {"Line", "Sphere"}) {
    draw(mode, "Single Color");
    // The one-pixel connector picks the tree even when nodes are editable.
    const auto hits = picking.sortPickingObjectsByDistanceToPos({120, 120}, 2);
    ASSERT_EQ(hits.size(), 1u);
    EXPECT_EQ(hits.front().object, &pack);
  }
  for (const auto& node : pack.decomposedNodes()) {
    const int x = node->x < 64. ? 81 : node->x > 64. ? 239 : 160;
    EXPECT_EQ(picking.pickingObjectAtWidgetPos({x, 120}).object, &node);
  }
  // SWC nodes have their own default highlights even without a per-node material array.
  const QImage spheres(path);
  const auto originalState = state;
  state["Material Specular Vec4"] = json::array{0., 0., 0., 1.};
  state["Material Shininess Float"] = 1.;
  draw("Sphere", "Single Color");
  EXPECT_EQ(QImage(path), spheres);
  state = originalState;
  draw("Normal", "Single Color");
  EXPECT_EQ(QImage(path), reference);
  EXPECT_EQ(picking.pickingObjectAtWidgetPos({160, 120}).object, &pack);

  // Revisit the node colors, then replace the tree with one of the same
  // size. Both the active and inactive modes must forget the previous nodes.
  draw("Sphere", "Single Color");
  EXPECT_EQ(picking.pickingObjectAtWidgetPos({160, 120}).object, &pack.decomposedNodes().front());
  ZSwc moved;
  auto shifted = moved.appendRoot(SwcNode(1, 1, 64., 72., 48., 5., -1));
  moved.appendChild(shifted, SwcNode(2, 3, 32., 72., 48., 4., 1));
  moved.appendChild(shifted, SwcNode(3, 3, 96., 72., 48., 6., 1));
  pack.replaceSwcWithUndo(QStringLiteral("Move"), std::move(moved));
  for (const char* mode : {"Sphere", "Normal"}) {
    draw(mode, "Single Color");
    EXPECT_EQ(picking.pickingObjectAtWidgetPos({160, 120}).object, nullptr);
    EXPECT_EQ(qAlpha(QImage(path).pixel(120, 120)), 0);
  }
  pack.undoStack()->undo();
  draw("Normal", "Single Color");
  EXPECT_EQ(QImage(path), reference);

  // The first segment shrinks from two instances to one. The second vanishes.
  ZSwc isolated;
  isolated.appendRoot(SwcNode(1, 1, 64., 48., 48., 5., -1));
  pack.replaceSwcWithUndo(QStringLiteral("Isolate"), std::move(isolated));
  draw("Sphere", "Single Color");
  EXPECT_EQ(picking.pickingObjectAtWidgetPos({160, 120}).object, &pack.decomposedNodes().front());
  for (int x : {81, 239}) {
    EXPECT_EQ(picking.pickingObjectAtWidgetPos({x, 120}).object, nullptr);
    EXPECT_EQ(qAlpha(QImage(path).pixel(x, 120)), 0);
  }
  pack.undoStack()->undo();
  draw("Normal", "Single Color");
  EXPECT_EQ(QImage(path), reference);
}

TEST(Z3DGeometryTest, VulkanSwcModeSwitchPreservesColorsAndPicking)
{
  if (!vulkanSmokeEnabled()) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_VULKAN_SMOKE_TEST=1 for the SWC mode switch smoke";
  }
  runSwcModeSwitchSmoke(RenderBackend::Vulkan);
}

TEST(Z3DGeometryTest, OpenGLSwcModeSwitchPreservesColorsAndPicking)
{
  if (qEnvironmentVariable("ATLAS_ENABLE_OPENGL_SMOKE_TEST") != QStringLiteral("1")) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_OPENGL_SMOKE_TEST=1 for the SWC mode switch smoke";
  }
  runSwcModeSwitchSmoke(RenderBackend::OpenGL);
}

void runVolumeHandlePickingSmoke(RenderBackend backend)
{
  auto app = makeSmokeTestApplicationIfNeeded(backend);
  absl::FlagSaver flags;
  absl::SetFlag(&FLAGS_atlas_default_render_backend, backend);
  QTemporaryDir directory;
  ASSERT_TRUE(directory.isValid());
  ZDoc doc;
  const auto source = directory.filePath(QStringLiteral("volume.tif"));
  ZImg volume(ZImgInfo(128, 96, 96));
  volume.fill(128);
  volume.save(source, FileFormat::Tiff);
  QString error;
  const auto id = doc.imgDoc().loadFile(source, error);
  ASSERT_NE(id, 0u) << error.toStdString();
  Z3DRenderingEngine engine(doc);
  engine.init();
  setOrthographicTestView(engine, -134.f);
  auto& picking = engine.globalParas().pickingManager;
  const auto path = directory.filePath(QStringLiteral("volume.png"));
  // There are no geometry filters. The handle stays registered even when
  // hidden, so a stale color would still resolve to a live object.
  for (bool selected : {true, false, true}) {
    SCOPED_TRACE(selected);
    doc.setObjSelected(id, selected);
    ASSERT_TRUE(engine.takeFixedSizeScreenShot(path, 320, 240));
    const glm::ivec2 center(160, 120);
    EXPECT_EQ(picking.objectAtWidgetPos(center) != nullptr, selected);
    EXPECT_EQ(picking.sortPickingObjectsByDistanceToPos(center, 0).empty(), !selected);
    if (selected) {
      EXPECT_LT(picking.depthAtWidgetPos(center), 1.f);
    } else {
      EXPECT_EQ(picking.depthAtWidgetPos(center), 1.f);
    }
  }
}

TEST(Z3DGeometryTest, OpenGLClearsHiddenVolumeHandles)
{
  if (qEnvironmentVariable("ATLAS_ENABLE_OPENGL_SMOKE_TEST") != QStringLiteral("1")) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_OPENGL_SMOKE_TEST=1 for the volume picking smoke";
  }
  runVolumeHandlePickingSmoke(RenderBackend::OpenGL);
}

TEST(Z3DGeometryTest, VulkanClearsHiddenVolumeHandles)
{
  if (!vulkanSmokeEnabled()) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_VULKAN_SMOKE_TEST=1 for the volume picking smoke";
  }
  runVolumeHandlePickingSmoke(RenderBackend::Vulkan);
}

void runTwoVolumeTransparencySmoke(RenderBackend backend)
{
  auto ownedApplication = makeSmokeTestApplicationIfNeeded(backend);
  absl::FlagSaver flagSaver;
  absl::SetFlag(&FLAGS_atlas_default_render_backend, backend);
  QTemporaryDir directory;
  ASSERT_TRUE(directory.isValid());
  ZDoc doc;
  constexpr std::array<int, 3> peaks{16, 76, 48};
  const std::array colors{glm::col4(255, 0, 0, 128), glm::col4(0, 0, 255, 128), glm::col4(0, 255, 0, 128)};
  std::array<size_t, 3> ids{};
  for (size_t i = 0; i < ids.size(); ++i) {
    const QString source = directory.filePath(QStringLiteral("volume%1.tif").arg(i));
    ZImg volume(ZImgInfo(128, 96, 96));
    volume.fill(0);
    std::fill_n(volume.data<uint8_t>(0, 0, peaks[i]), 128 * 96, 255);
    // Keep an opaque green slice behind the peaks for either viewing direction.
    for (int z : {10, 85}) {
      std::fill_n(volume.data<uint8_t>(0, 0, z), 128 * 96, 48);
    }
    volume.save(source, FileFormat::Tiff);
    QString error;
    ids[i] = doc.imgDoc().loadFile(source, error);
    ASSERT_NE(ids[i], 0u) << error.toStdString();
  }

  Z3DRenderingEngine engine(doc);
  engine.init();
  auto& parameters = engine.globalParas();
  ASSERT_EQ(static_cast<RenderBackend>(parameters.renderBackend.associatedData()), backend);
  const QString output = directory.filePath(QStringLiteral("layers.png"));
  // Reverse depth without changing object order or transfer functions.
  for (const bool reverse : {false, true}) {
    SCOPED_TRACE(reverse);
    for (size_t i = 0; i < ids.size(); ++i) {
      json::object state;
      engine.write(ids[i], state);
      configureMipAndSlice(state, reverse ? 10 : 85, 2.);
      state["Show Z Slice Bool"] = i == 0;
      state["Visible Bool"] = i != 2;
      state["Bound Box StringIntOption"] = "No Bound Box";
      state["Compositing StringIntOption"] = "Maximum Intensity Projection";
      const Z3DTransferFunctionParameter color(QStringLiteral("Transfer Function 1"),
                                               0.,
                                               1.,
                                               glm::col4(0, 0, 0, 0),
                                               colors[i],
                                               256);
      state["Transfer Function 1 3DTransferFunction"] = color.jsonValue();
      engine.read(ids[i], state);
    }
    setOrthographicTestView(engine, reverse ? 190.f : -94.f);
    const auto checkLayers = [&](int nearValue, int farValue, int greenValue = 12) {
      ASSERT_TRUE(engine.takeFixedSizeScreenShot(output, 320, 240));
      const QImage pixels(output);
      ASSERT_EQ(pixels.size(), QSize(320, 240));
      const auto color = pixels.pixelColor(160, 120);
      EXPECT_NEAR(reverse ? color.blue() : color.red(), nearValue, 3);
      EXPECT_NEAR(reverse ? color.red() : color.blue(), farValue, 3);
      EXPECT_NEAR(color.green(), greenValue, 2);
    };
    // Dual peeling must preserve the front-to-back order of the two image layers.
    parameters.transparencyMethod.select(QStringLiteral("Dual Depth Peeling"));
    checkLayers(128, 64);
    // Two half-transparent layers cover 75% of the green slice.
    parameters.transparencyMethod.select(QStringLiteral("Weighted Average"));
    parameters.weightedBlendedDepthScale.set(1.f);
    checkLayers(96, 96);
    parameters.transparencyMethod.select(QStringLiteral("Weighted Blended"));
    // At distances of about 111 and 171 the inverse fourth-power weights
    // split the foreground roughly 85:15. At scale 4 both reach the minimum.
    checkLayers(163, 29);
    parameters.weightedBlendedDepthScale.set(4.f);
    checkLayers(96, 96);

    // A third depth requires a second peel. A deliberate one-peel limit
    // leaves the middle layer out. With two peels green is 64 plus 6 from
    // the opaque slice behind all three half-transparent volumes.
    json::object middle;
    engine.write(ids[2], middle);
    middle["Visible Bool"] = true;
    engine.read(ids[2], middle);
    absl::FlagSaver limits;
    absl::SetFlag(&FLAGS_atlas_ddp_max_passes, 2);
    parameters.transparencyMethod.select(QStringLiteral("Dual Depth Peeling"));
    checkLayers(128, 64);
    absl::SetFlag(&FLAGS_atlas_ddp_max_passes, 3);
    engine.compositor().invalidateResult();
    checkLayers(128, 32, 70);
  }

  // Keeping a second, fully transparent volume in the group forces the
  // general resolve. Hiding it must give exactly the same single red layer.
  // Pull back so the corners also exercise the uncovered far plane.
  setOrthographicTestView(engine, 332.f);
  parameters.transparencyMethod.select(backend == RenderBackend::Vulkan
                                         ? QStringLiteral("Per-Pixel Fragment List (PPLL Exact)")
                                         : QStringLiteral("Dual Depth Peeling"));
  json::object red, blue, green;
  engine.write(ids[0], red);
  engine.write(ids[1], blue);
  engine.write(ids[2], green);
  green["Visible Bool"] = false;
  engine.read(ids[2], green);
  const glm::col4 clear(0, 0, 0, 0);
  const Z3DTransferFunctionParameter empty(QStringLiteral("Transfer Function 1"), 0., 1., clear, clear, 256);
  blue["Transfer Function 1 3DTransferFunction"] = empty.jsonValue();
  const auto checkSingleLayer = [&](bool background, std::optional<int> slice, QColor expected) {
    SCOPED_TRACE(background);
    SCOPED_TRACE(testing::PrintToString(slice));
    red["Show Z Slice Bool"] = slice.has_value();
    if (slice) {
      red["Z Slice Position Int"] = *slice;
    }
    engine.read(ids[0], red);
    engine.read(json::object{
      {"Compositor",
       json::object{{"Show Axis Bool", false},
                    {"Show Background Bool", background},
                    {"Background Mode StringIntOption", "Gradient"},
                    {"First Color Vec4", json::array{0., 0., 1., 1.}},
                    {"Second Color Vec4", json::array{0., 0., 1., 1.}}}}
    });
    QImage reference;
    ZImg referenceDepth;
    for (const bool twoLayers : {true, false}) {
      blue["Visible Bool"] = twoLayers;
      engine.read(ids[1], blue);
      ASSERT_TRUE(engine.takeFixedSizeScreenShot(output, 320, 240));
      const QImage frame(output);
      ASSERT_EQ(frame.size(), QSize(320, 240));
      // Sample inside both layers, away from the selection handles.
      const auto color = frame.pixelColor(120, 90);
      EXPECT_NEAR(color.alpha(), expected.alpha(), 2);
      EXPECT_NEAR(color.red(), expected.red(), 2);
      EXPECT_NEAR(color.green(), expected.green(), 2);
      EXPECT_NEAR(color.blue(), expected.blue(), 2);
      const auto depthPath = directory.filePath(QStringLiteral("depth-%1-%2.tif").arg(background).arg(twoLayers));
      engine.saveCurrentFrameDepth(depthPath);
      ZImg depth(depthPath);
      ASSERT_EQ(depth.width(), 320u);
      ASSERT_EQ(depth.height(), 240u);
      const auto inside = *depth.data<uint32_t>(120, 90);
      EXPECT_GT(inside, 0u);
      EXPECT_LT(inside, *depth.data<uint32_t>(0, 0));
      if (twoLayers) {
        reference = frame;
        referenceDepth = std::move(depth);
      } else {
        EXPECT_EQ(frame, reference);
        EXPECT_EQ(depth, referenceDepth);
      }
    }
  };
  checkSingleLayer(false, std::nullopt, QColor(255, 0, 0, 128));
  checkSingleLayer(true, std::nullopt, QColor(128, 0, 127));
  if (backend == RenderBackend::Vulkan) {
    for (const auto& aa : {QStringLiteral("None"), QStringLiteral("2x2")}) {
      SCOPED_TRACE(aa.toStdString());
      parameters.geometriesAAMode.select(aa);
      // Supersampling only resolves output depth when an overlay needs it.
      doc.setObjSelected(ids[0], aa == QStringLiteral("2x2"));
      // Looking down -Z, the half-transparent red peak at 16 covers
      // half the green slice at 10 and is hidden by the slice at 85.
      checkSingleLayer(false, 10, QColor(128, 24, 0));
      checkSingleLayer(true, 85, QColor(0, 48, 0));
    }
  }
}

TEST(Z3DImageDepthTest, OpenGLTwoVolumesRespectDepthAndBlendScale)
{
  if (qEnvironmentVariable("ATLAS_ENABLE_OPENGL_SMOKE_TEST") != QStringLiteral("1")) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_OPENGL_SMOKE_TEST=1 to run the two-volume smoke";
  }
  runTwoVolumeTransparencySmoke(RenderBackend::OpenGL);
}

TEST(ZVulkanImageDepthTest, TwoVolumesRespectDepthAndBlendScale)
{
  if (!vulkanSmokeEnabled()) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_VULKAN_SMOKE_TEST=1 to run the two-volume smoke";
  }
  runTwoVolumeTransparencySmoke(RenderBackend::Vulkan);
}

TEST(ZVulkanImageDepthTest, SingleLayerRequiresStrictlyNearerDepth)
{
  if (!vulkanSmokeEnabled()) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_VULKAN_SMOKE_TEST=1 to test single-layer depth ties";
  }
  auto app = makeSmokeTestApplicationIfNeeded();
  absl::FlagSaver flags;
  absl::SetFlag(&FLAGS_atlas_default_render_backend, RenderBackend::Vulkan);
  ZDoc doc;
  Z3DRenderingEngine engine(doc);
  engine.init();
  auto& renderer = engine.compositor().rendererBase();
  auto* backend = dynamic_cast<Z3DRendererVulkanBackend*>(renderer.backend());
  ASSERT_NE(backend, nullptr);
  Z3DRenderGlobalState::instance().beginNewRenderFrameToken(/*collectPerf=*/false);
  const glm::uvec2 size(4, 1);
  renderer.frameState().updateViewportData(size);
  auto& pool = renderer.scratchPool();
  const auto acquire = [&] {
    return pool.acquireTempRenderTarget2D(size, ScratchFormat::RGBA8, ScratchFormat::Depth32F, RenderBackend::Vulkan);
  };
  auto image = acquire();
  auto opaque = acquire();
  auto target = acquire();

  // Upload exact depths to avoid projection rounding. Only the third pixel
  // is both visible and strictly in front, by one step in float precision.
  const glm::col4 red(128, 0, 0, 128), clear(0);
  const std::array colors{red, red, red, clear};
  const std::array depths{0.5f, 0.5f, 0.5f, 0.5f};
  const std::array occluders{std::nextafter(0.5f, 0.f), 0.5f, std::nextafter(0.5f, 1.f), 1.f};
  const auto upload = [&](ZVulkanTexture* texture, const auto& values) {
    const std::array writes{
      Z3DScratchResourcePool::VulkanScratchTextureUse{texture, false}
    };
    auto guard = pool.prepareVulkanScratchTexturesForPass(writes, "single_layer_input");
    texture->uploadData(values.data(), sizeof(values), vk::ImageLayout::eShaderReadOnlyOptimal);
    return AttachmentHandle{reinterpret_cast<uint64_t>(texture), 0, RenderBackend::Vulkan};
  };
  const auto color = upload(image.colorAttachment(0), colors);
  const auto depth = upload(image.depthAttachmentTexture(), depths);
  const auto opaqueDepth = upload(opaque.depthAttachmentTexture(), occluders);
  Z3DTextureCopyRenderer copy(renderer);
  ZVulkanLinearScript script(renderer, *backend, "single_layer_test");
  script.raster("single_layer", {}, [&] {
    renderer.setActiveSurfaceWithLoadStore(target, LoadOp::Clear, StoreOp::Store, LoadOp::Clear, StoreOp::Store);
    copy.enqueueSingleLayerResolve(MonoEye, color, depth, opaqueDepth);
  });
  script.flushAndWaitForCompletion("single_layer_readback");

  std::array<glm::col4, 4> result;
  std::array<float, 4> resultDepth;
  target.colorAttachment(0)->downloadData(result.data(), sizeof(result));
  target.depthAttachmentTexture()->downloadData(resultDepth.data(), sizeof(resultDepth));
  EXPECT_EQ(result, (std::array{clear, clear, red, clear}));
  EXPECT_EQ(resultDepth, (std::array{1.f, 1.f, 0.5f, 1.f}));
}

class MeshLodTestStore final : public ZRemoteObjectStore
{
public:
  bool splitRows = false;
  std::atomic<bool> fragmentAvailable = false;
  mutable std::atomic<int> fragmentRequests = 0;

  folly::coro::Task<std::optional<ZHttpGetBytesResult>> getBytes(ZHttpGetRequest request) const override
  {
    // Sequential Draco triangle with 10-bit positions (0,0,512), (512,1023,512), (1023,0,512).
    static const auto triangle = QByteArray::fromHex(
      "445241434f0202010000000103010001020101000503000001000101000b27014001000000f0ffff0100e0bf00000000000000ff030000");
    ZHttpGetBytesResult response;
    response.status = 200;
    response.source = ZHttpGetBytesSource::Network;
    if (request.url.ends_with("/info")) {
      constexpr std::string_view info =
        R"({"@type":"neuroglancer_multilod_draco","lod_scale_multiplier":1,"vertex_quantization_bits":10})";
      response.body.assign(info.begin(), info.end());
    } else if (request.url.ends_with("/42.index")) {
      // One stored LOD spanning the test view, optionally split into two
      // identical triangles in separate chunks at grid X = 0 and 3.
      const auto bits = [](float f) {
        return std::bit_cast<uint32_t>(f);
      };
      const auto bytes = static_cast<uint32_t>(triangle.size());
      std::vector<uint32_t> words{bits(splitRows ? 32 : 128), bits(96), bits(96), 0, 0, 0, 1, bits(1), 0, 0, 0};
      if (splitRows) {
        words.insert(words.end(), {2, 0, 3, 0, 0, 0, 0, bytes, bytes});
      } else {
        words.insert(words.end(), {1, 0, 0, 0, bytes});
      }
      for (const auto word : words) {
        for (unsigned shift = 0; shift < 32; shift += 8) {
          response.body.push_back(static_cast<uint8_t>(word >> shift));
        }
      }
    } else if (request.url.ends_with("/42")) {
      ++fragmentRequests;
      if (!fragmentAvailable) {
        co_return std::nullopt;
      }
      response.status = 206;
      response.body.assign(triangle.begin(), triangle.end());
      if (splitRows && request.exactByteRange && request.exactByteRange->length == 2 * response.body.size()) {
        response.body.insert(response.body.end(), triangle.begin(), triangle.end());
      }
    } else {
      co_return std::nullopt;
    }
    response.encodedBodyBytes = response.body.size();
    co_return response;
  }
};

auto addMeshLodTestSource(ZDoc& doc, const QString& root, bool splitRows = false)
{
  auto store = std::make_shared<MeshLodTestStore>();
  store->splitRows = splitRows;
  auto remote = ZNeuroglancerRemoteContext::create(std::chrono::seconds(1), store);
  const auto source = makeNeuroglancerMeshExternalSourceJson(root,
                                                             root + "mesh/",
                                                             42,
                                                             std::array<double, 3>{1, 1, 1},
                                                             std::array<int64_t, 3>{});
  ZMesh placeholder;
  doc.meshDoc().addMeshFromExternalSource(placeholder, root, {}, source, remote);
  return store;
}

using TestTriangle = std::array<glm::vec3, 3>;

// Decode the fixture's quantized vertices independently of the LOD loader.
TestTriangle meshLodTestTriangle(float x, float width)
{
  constexpr float midpoint = 512.f / 1023.f;
  constexpr float z = 96.f * midpoint;
  return TestTriangle{
    {{x, 0.f, z}, {x + width * midpoint, 96.f, z}, {x + width, 0.f, z}}
  };
}

// The fixtures below contain disjoint, single-layer triangles. Check both
// images against the projected edges, including gaps and the interiors of
// translucent surfaces. Clipping a triangle to a tile can change which side
// of an edge a sample falls on after rasterizer subpixel rounding.
void checkMeshCoverage(const QImage& full,
                       const QImage& tiled,
                       const Z3DCamera& camera,
                       Z3DEye eye,
                       const std::vector<TestTriangle>& triangles,
                       int samplesPerAxis,
                       double opacity)
{
  ASSERT_EQ(tiled.size(), full.size());
  const glm::ivec4 viewport(0, 0, full.width(), full.height());
  std::vector<std::array<glm::dvec3, 3>> edges;
  for (const auto& triangle : triangles) {
    std::array<glm::dvec2, 3> points;
    for (size_t i = 0; i < 3; ++i) {
      points[i] = glm::dvec2(camera.worldToScreen(triangle[i], viewport, eye));
    }
    // Inward unit normals for these counterclockwise screen triangles.
    auto& lines = edges.emplace_back();
    for (size_t i = 0; i < 3; ++i) {
      const auto side = points[(i + 1) % 3] - points[i];
      const auto normal = glm::normalize(glm::dvec2(-side.y, side.x));
      lines[i] = glm::dvec3(normal, -glm::dot(normal, points[i]));
    }
  }
  const double alphaPerSample = 255. * opacity / (samplesPerAxis * samplesPerAxis);
  // Allow uncertainty only within 1/16 of a raster pixel of an actual edge.
  const double epsilon = 1. / (16 * samplesPerAxis);
  for (int y = 0; y < full.height(); ++y) {
    for (int x = 0; x < full.width(); ++x) {
      int inside = 0, possible = 0;
      for (int j = 0; j < samplesPerAxis; ++j) {
        for (int i = 0; i < samplesPerAxis; ++i) {
          const glm::dvec3 p(x + (i + 0.5) / samplesPerAxis, full.height() - y - (j + 0.5) / samplesPerAxis, 1.);
          for (const auto& edge : edges) {
            const auto d = std::min({glm::dot(edge[0], p), glm::dot(edge[1], p), glm::dot(edge[2], p)});
            inside += d > epsilon;
            possible += d >= -epsilon;
          }
        }
      }
      const auto a = full.pixel(x, y);
      const auto b = tiled.pixel(x, y);
      for (auto pixel : {a, b}) {
        ASSERT_GE(qAlpha(pixel), std::floor(inside * alphaPerSample)) << x << ", " << y;
        ASSERT_LE(qAlpha(pixel), std::ceil(possible * alphaPerSample)) << x << ", " << y;
      }
      if (inside == possible || qAlpha(a) == qAlpha(b)) {
        ASSERT_EQ(a, b) << x << ", " << y;
      }
    }
  }
}

void runMeshLodTileFragments(RenderBackend backend)
{
  auto app = makeSmokeTestApplicationIfNeeded(backend);
  absl::FlagSaver flags;
  absl::SetFlag(&FLAGS_atlas_default_render_backend, backend);
  QTemporaryDir directory;
  ASSERT_TRUE(directory.isValid());
  ZDoc doc;
  auto store = addMeshLodTestSource(doc, QStringLiteral("https://example.invalid/fragments/"), true);
  store->fragmentAvailable = true;
  Z3DRenderingEngine engine(doc);
  engine.init();
  engine.read(json::object{
    {"Compositor", json::object{{"Show Axis Bool", false}, {"Show Background Bool", false}}}
  });
  setOrthographicTestView(engine, -134.f);
  auto camera = engine.camera().get();
  camera.setProjectionType(Z3DCamera::ProjectionType::Perspective);
  engine.camera().set(camera);

  // Each half needs a different fragment of the same mesh. Keep both
  // transforms intact as tiles reuse the frame's selected rows.
  const QString output = directory.filePath("fragments.png");
  ASSERT_TRUE(engine.takeFixedSizeScreenShot(output, 320, 240));
  const QImage reference(output);
  ASSERT_EQ(reference.size(), QSize(320, 240));
  const QString tiled = directory.filePath("tiled.png");
  ASSERT_TRUE(engine.takeFixedSizeScreenShot(tiled, 320, 240, Z3DScreenShotType::MonoView, 160, 16));
  const QImage assembled(tiled);
  ASSERT_EQ(assembled.size(), reference.size());
  // Check that both chunks and the gap are visible independently of the
  // camera used to project the expected edges.
  ASSERT_GT(qAlpha(reference.pixel(42, 120)), 0);
  ASSERT_EQ(qAlpha(reference.pixel(160, 120)), 0);
  ASSERT_GT(qAlpha(reference.pixel(278, 120)), 0);
  const std::vector<TestTriangle> fragments{meshLodTestTriangle(0.f, 32.f), meshLodTestTriangle(96.f, 32.f)};
  checkMeshCoverage(reference, assembled, camera, MonoEye, fragments, 1, 1.);
}

void runMeshLodBatchRetry(RenderBackend backend)
{
  auto app = makeSmokeTestApplicationIfNeeded(backend);
  absl::FlagSaver flags;
  absl::SetFlag(&FLAGS_atlas_default_render_backend, backend);
  QTemporaryDir directory;
  ASSERT_TRUE(directory.isValid());
  ZDoc doc;
  // Independent sources can have identical segment and row numbers.
  auto first = addMeshLodTestSource(doc, QStringLiteral("https://example.invalid/first/"));
  auto second = addMeshLodTestSource(doc, QStringLiteral("https://example.invalid/second/"));
  Z3DRenderingEngine engine(doc);
  engine.init();
  setOrthographicTestView(engine, -134.f);
  const QString output = directory.filePath("batch.png");
  ASSERT_FALSE(engine.takeFixedSizeScreenShot(output, 320, 240));
  EXPECT_FALSE(QFileInfo::exists(output));
  EXPECT_GT(first->fragmentRequests.load(), 0);
  EXPECT_GT(second->fragmentRequests.load(), 0);

  // Keep the successful second row even when the first is still missing.
  second->fragmentAvailable = true;
  ASSERT_FALSE(engine.takeFixedSizeScreenShot(output, 320, 240));
  EXPECT_FALSE(QFileInfo::exists(output));
  const int failedRequests = first->fragmentRequests.load();
  const int successfulRequests = second->fragmentRequests.load();
  second->fragmentAvailable = false;
  first->fragmentAvailable = true;
  ASSERT_TRUE(engine.takeFixedSizeScreenShot(output, 320, 240));
  EXPECT_GT(first->fragmentRequests.load(), failedRequests);
  EXPECT_EQ(second->fragmentRequests.load(), successfulRequests);
  EXPECT_EQ(QImage(output).size(), QSize(320, 240));
}

void runMeshLodExportSmoke(RenderBackend backend)
{
  auto app = makeSmokeTestApplicationIfNeeded(backend);
  absl::FlagSaver flags;
  absl::SetFlag(&FLAGS_atlas_default_render_backend, backend);
  QTemporaryDir directory;
  ASSERT_TRUE(directory.isValid());
  ZDoc doc;
  ZMesh placeholder;
  const QString root = QStringLiteral("https://example.invalid/lod-test/");
  auto store = std::make_shared<MeshLodTestStore>();
  auto remote = ZNeuroglancerRemoteContext::create(std::chrono::seconds(1), store);
  const auto source = makeNeuroglancerMeshExternalSourceJson(root,
                                                             root + "mesh/",
                                                             42,
                                                             std::array<double, 3>{1, 1, 1},
                                                             std::array<int64_t, 3>{});
  const auto id = doc.meshDoc().addMeshFromExternalSource(placeholder, QStringLiteral("missing"), {}, source, remote);
  Z3DRenderingEngine engine(doc);
  engine.init();
  engine.read(json::object{
    {"Compositor", json::object{{"Show Axis Bool", false}, {"Show Background Bool", false}}}
  });
  setOrthographicTestView(engine, -134.f);
  const QString output = directory.filePath("mesh.png");
  // Scene cuts can arrive before the manifest, then change again while
  // streaming. Saving at either point must preserve the latest values.
  json::object defaults;
  engine.write(id, defaults);
  auto cuts = defaults;
  cuts["X Cut FloatSpan"] = json::array{32., 64.};
  engine.read(id, cuts);
  cuts["X Cut FloatSpan"] = json::array{0., 96.};
  cuts["Y Cut FloatSpan"] = json::array{12., 84.};
  engine.read(id, cuts);
  const auto checkCuts = [&] {
    json::object saved;
    engine.write(id, saved);
    for (auto axis : {"X Cut FloatSpan", "Y Cut FloatSpan"}) {
      EXPECT_EQ(saved.at(axis), cuts.at(axis));
    }
  };
  checkCuts();
  EXPECT_FALSE(engine.takeFixedSizeScreenShot(output, 320, 240));
  EXPECT_FALSE(QFileInfo::exists(output));
  // A deferred manifest must contribute its full Z bounds to camera clipping
  // even before a fragment has been decoded or callbacks have run.
  EXPECT_GE(engine.camera().get().farDist(), 134.f + 96.f);
  checkCuts();
  engine.read(id, defaults);
  json::object state;
  engine.write(id, state);
  EXPECT_EQ(state.at("X Cut FloatSpan"), (json::array{-1., 129.}));
  EXPECT_EQ(state.at("Y Cut FloatSpan"), (json::array{-1., 97.}));
  EXPECT_EQ(state.at("Z Cut FloatSpan"), (json::array{-1., 97.}));
  state["Visible Bool"] = false;
  engine.read(id, state);
  const QString hidden = directory.filePath("hidden.png");
  ASSERT_TRUE(engine.takeFixedSizeScreenShot(hidden, 320, 240));

  state["Visible Bool"] = true;
  state["Mesh Color Vec4"] = json::array{1., 0., 0., 1.};
  state["Material Specular Vec4"] = json::array{0., 0., 0., 1.};
  engine.read(id, state);
  auto camera = engine.camera().get();
  camera.setCamera({1064, 48, -134}, {1064, 48, 48}, {0, -1, 0});
  engine.camera().set(camera);
  const QString away = directory.filePath("away.png");
  ASSERT_TRUE(engine.takeFixedSizeScreenShot(away, 320, 240));
  EXPECT_EQ(QImage(away), QImage(hidden));

  // The triangle lies outside the mono frustum but intersects just one eye.
  // Require the row even before it is available, then verify both edges after retry.
  camera.setProjectionType(Z3DCamera::ProjectionType::Perspective);
  camera.setFieldOfView(glm::radians(10.f));
  const auto lookPastMesh = [&](float x) {
    camera.setCamera({x, 3, -134}, {x, 3, 1066}, {0, -1, 0});
    engine.camera().set(camera);
  };
  lookPastMesh(158.f);
  ASSERT_TRUE(engine.takeFixedSizeScreenShot(away, 320, 240));
  EXPECT_EQ(QImage(away), QImage(hidden));
  const auto stereo = Z3DScreenShotType::FullSideBySideStereoView;
  EXPECT_FALSE(engine.takeFixedSizeScreenShot(output, 320, 240, stereo));

  store->fragmentAvailable = true;
  for (const bool left : {true, false}) {
    lookPastMesh(left ? 158.f : -30.f);
    ASSERT_TRUE(engine.takeFixedSizeScreenShot(output, 320, 240, stereo, 160, 16));
    const QImage pair(output);
    ASSERT_EQ(pair.size(), QSize(640, 240));
    EXPECT_EQ(pair.copy(left ? 320 : 0, 0, 320, 240), QImage(hidden));
    const auto pixel = pair.pixelColor(left ? 8 : 631, 120);
    EXPECT_GT(pixel.red(), pixel.blue());
    if (backend == RenderBackend::Vulkan) {
      ASSERT_TRUE(engine.takeFixedSizeScreenShot(output, 320, 240, stereo));
      EXPECT_EQ(pair, QImage(output));
    }
  }

  // Switch views without moving the camera. Only the right eye needs this row.
  engine.setOutputSize({320, 240});
  engine.compositor().setReadbackCompletionPolicy(ReadbackCompletionPolicy::WaitForCompletion);
  QImage mono, left, right, returned;
  engine.renderFast(false);
  ASSERT_NO_FATAL_FAILURE(copyReadyFrame(engine, backend, mono));
  engine.renderFast(true);
  ASSERT_NO_FATAL_FAILURE(copyReadyFrame(engine, backend, left, LeftEye));
  ASSERT_NO_FATAL_FAILURE(copyReadyFrame(engine, backend, right, RightEye));
  EXPECT_EQ(left, mono);
  EXPECT_GT(right.pixelColor(311, 120).red(), right.pixelColor(311, 120).blue());
  engine.renderFast(false);
  ASSERT_NO_FATAL_FAILURE(copyReadyFrame(engine, backend, returned));
  EXPECT_EQ(returned, mono);

  setOrthographicTestView(engine, -134.f);
  ASSERT_TRUE(engine.takeFixedSizeScreenShot(output, 320, 240));
  EXPECT_NE(QImage(output), QImage(hidden));
  EXPECT_EQ(engine.globalParas().pickingManager.pickingObjectAtWidgetPos({160, 120}).objectId, id);
  engine.compositor().invalidateResult();
  const QString repeat = directory.filePath("repeat.png");
  ASSERT_TRUE(engine.takeFixedSizeScreenShot(repeat, 320, 240));
  EXPECT_EQ(QImage(repeat), QImage(output));
  EXPECT_EQ(engine.globalParas().pickingManager.pickingObjectAtWidgetPos({160, 120}).objectId, id);
  state["Mesh Color Vec4"] = json::array{0., 0., 1., 1.};
  engine.read(id, state);
  const QString recolored = directory.filePath("recolored.png");
  ASSERT_TRUE(engine.takeFixedSizeScreenShot(recolored, 320, 240));
  EXPECT_GT(QImage(output).pixelColor(160, 120).red(), QImage(recolored).pixelColor(160, 120).red());
  EXPECT_GT(QImage(recolored).pixelColor(160, 120).blue(), QImage(output).pixelColor(160, 120).blue());

  // Both mono and stereo reuse each frame's mesh data across four tiles.
  // Interrupt each frame after its first tile, then reuse the same engine.
  QTemporaryDir frames;
  ASSERT_TRUE(frames.isValid());
  ASSERT_TRUE(setCommandLineOption("output_image_name_prefix", "frame_"));
  ASSERT_TRUE(setCommandLineOption("output_image_name_field_width", "4"));
  const QString folder = frames.path();
  std::vector<int> visits;
  size_t cancelAt = 1;
  Z3DAnimation animation(doc);
  animation.bindView(&engine);
  QSignalSpy errors(&engine, &Z3DRenderingEngine::renderingError);
  QObject::connect(&engine, &Z3DRenderingEngine::progressChanged, &animation, [&](int percent) {
    if (percent > 0 && percent < 99) {
      visits.push_back(static_cast<int>(std::lround(24 * animation.currentTime())));
      if (visits.size() == cancelAt) {
        engine.cancelCapture();
      }
    }
  });
  const auto render = [&](Z3DScreenShotType mode) {
    visits.clear();
    engine.export3DAnimation(&animation, {}, 24, 1, 3, glm::ivec2(320, 240), true, mode, &folder, true, 160, 16);
  };
  render(Z3DScreenShotType::MonoView);
  ASSERT_EQ(errors.size(), 1);
  EXPECT_EQ(errors.front().front().toString(), QStringLiteral("cancelled"));
  EXPECT_EQ(visits, (std::vector<int>{1}));
  EXPECT_TRUE(QDir(folder).isEmpty(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot));

  // A completed first frame may remain. Any pending writer must have joined
  // before the caller can reuse these paths.
  cancelAt = 5;
  errors.clear();
  render(Z3DScreenShotType::MonoView);
  ASSERT_EQ(errors.size(), 1);
  EXPECT_EQ(errors.takeFirst().front().toString(), QStringLiteral("cancelled"));
  EXPECT_EQ(visits, (std::vector<int>{1, 1, 1, 1, 2}));
  EXPECT_TRUE(QDir(folder).isEmpty(QDir::Dirs | QDir::Hidden | QDir::NoDotAndDotDot));
  const auto last = frames.filePath("frame_0002.png");
  EXPECT_FALSE(QFileInfo::exists(last));

  cancelAt = 0;
  ASSERT_TRUE(QDir().mkdir(last));
  render(Z3DScreenShotType::MonoView);
  ASSERT_EQ(errors.size(), 1);
  EXPECT_TRUE(errors.takeFirst().front().toString().contains("frame_0002.png"));
  ASSERT_TRUE(QDir().rmdir(last));
  render(Z3DScreenShotType::MonoView);
  ASSERT_TRUE(errors.isEmpty());
  EXPECT_EQ(visits, (std::vector<int>{1, 1, 1, 1, 2, 2, 2, 2}));
  const auto files = QDir(folder).entryList({QStringLiteral("*.png")}, QDir::Files);
  ASSERT_EQ(files.size(), 2);
  EXPECT_EQ(QImage(frames.filePath(files[0])), QImage(frames.filePath(files[1])));

  // Compare each animation to a still with the same tile crop. Rasterization
  // can round a projected triangle edge differently in the direct view.
  for (const auto mode : {Z3DScreenShotType::FullSideBySideStereoView, Z3DScreenShotType::HalfSideBySideStereoView}) {
    ASSERT_TRUE(engine.takeFixedSizeScreenShot(output, 320, 240, mode, 160, 16));
    const QImage tiled(output);
    ASSERT_EQ(tiled.size(), QSize(mode == stereo ? 640 : 320, 240));
    render(mode);
    ASSERT_TRUE(errors.isEmpty());
    EXPECT_EQ(visits, (std::vector<int>{1, 1, 1, 1, 2, 2, 2, 2}));
    for (const auto& file : files) {
      EXPECT_EQ(QImage(frames.filePath(file)), tiled);
    }
    // Exercise direct stereo assembly and saving with the same frame range.
    for (const auto& file : files) {
      ASSERT_TRUE(QFile::remove(frames.filePath(file)));
    }
    ASSERT_TRUE(engine.takeFixedSizeScreenShot(output, 320, 240, mode, 320, 16));
    const QImage direct(output);
    ASSERT_EQ(direct.size(), tiled.size());
    if (mode == stereo) {
      // Check both layouts against each eye's projection before half-width filtering.
      const auto triangle = meshLodTestTriangle(0.f, 128.f);
      for (auto eye : {LeftEye, RightEye}) {
        const QRect half(eye == LeftEye ? 0 : 320, 0, 320, 240);
        checkMeshCoverage(direct.copy(half), tiled.copy(half), engine.camera().get(), eye, {triangle}, 1, 1.);
      }
    }
    engine.export3DAnimation(&animation, {}, 24, 1, 3, glm::ivec2(320, 240), true, mode, &folder, true, 320, 16);
    ASSERT_TRUE(errors.isEmpty());
    for (const auto& file : files) {
      EXPECT_EQ(QImage(frames.filePath(file)), direct);
    }
  }
}

TEST(Z3DGeometryTest, VulkanMeshLodTileFragments)
{
  if (!vulkanSmokeEnabled()) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_VULKAN_SMOKE_TEST=1 for the mesh LOD export smoke";
  }
  runMeshLodTileFragments(RenderBackend::Vulkan);
}

TEST(Z3DGeometryTest, OpenGLMeshLodTileFragments)
{
  if (qEnvironmentVariable("ATLAS_ENABLE_OPENGL_SMOKE_TEST") != QStringLiteral("1")) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_OPENGL_SMOKE_TEST=1 for the mesh LOD export smoke";
  }
  runMeshLodTileFragments(RenderBackend::OpenGL);
}

TEST(Z3DGeometryTest, VulkanMeshLodBatchRetry)
{
  if (!vulkanSmokeEnabled()) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_VULKAN_SMOKE_TEST=1 for the mesh LOD export smoke";
  }
  runMeshLodBatchRetry(RenderBackend::Vulkan);
}

TEST(Z3DGeometryTest, OpenGLMeshLodBatchRetry)
{
  if (qEnvironmentVariable("ATLAS_ENABLE_OPENGL_SMOKE_TEST") != QStringLiteral("1")) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_OPENGL_SMOKE_TEST=1 for the mesh LOD export smoke";
  }
  runMeshLodBatchRetry(RenderBackend::OpenGL);
}

TEST(Z3DGeometryTest, VulkanMeshLodExportRequiresVisibleRows)
{
  if (!vulkanSmokeEnabled()) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_VULKAN_SMOKE_TEST=1 for the mesh LOD export smoke";
  }
  runMeshLodExportSmoke(RenderBackend::Vulkan);
}

TEST(Z3DGeometryTest, OpenGLMeshLodExportRequiresVisibleRows)
{
  if (qEnvironmentVariable("ATLAS_ENABLE_OPENGL_SMOKE_TEST") != QStringLiteral("1")) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_OPENGL_SMOKE_TEST=1 for the mesh LOD export smoke";
  }
  runMeshLodExportSmoke(RenderBackend::OpenGL);
}

void runExportPickingSmoke(RenderBackend backend)
{
  auto app = makeSmokeTestApplicationIfNeeded(backend);
  absl::FlagSaver flags;
  absl::SetFlag(&FLAGS_atlas_default_render_backend, backend);
  QTemporaryDir directory;
  ASSERT_TRUE(directory.isValid());
  QImage reference;
  QImage stereoReference;
  for (const auto* option : {"", "run_export_3d_scene", "run_export_3d_animation"}) {
    SCOPED_TRACE(option);
    absl::FlagSaver exportFlags;
    const bool exporting = *option != '\0';
    if (exporting) {
      ASSERT_TRUE(setCommandLineOption(option, "true"));
    }
    ZDoc doc;
    ZSwc swc;
    swc.appendRoot(SwcNode(1, 3, 64., 48., 48., 24., -1));
    const auto id = doc.swcDoc().addSwcFromMemory(std::move(swc), QStringLiteral("sphere.swc"));
    Z3DRenderingEngine engine(doc);
    engine.init();
    json::object state;
    engine.write(id, state);
    state["Rendering Mode StringIntOption"] = "Normal";
    state["Bound Box StringIntOption"] = "No Bound Box";
    state["Opacity Float"] = 0.5;
    engine.read(id, state);
    setOrthographicTestView(engine, -134.f);
    auto& params = engine.globalParas();
    params.geometriesAAMode.select(QStringLiteral("2x2"));
    params.transparencyMethod.select(backend == RenderBackend::Vulkan
                                       ? QStringLiteral("Per-Pixel Fragment List (PPLL Exact)")
                                       : QStringLiteral("Dual Depth Peeling"));
    const auto path = directory.filePath(QStringLiteral("sphere.png"));
    ASSERT_TRUE(engine.takeFixedSizeScreenShot(path, 320, 240));
    const QImage image(path);
    ASSERT_EQ(image.size(), QSize(320, 240));
    auto& picking = params.pickingManager;
    EXPECT_EQ(picking.hasGlTarget() || picking.hasVulkanTarget(), !exporting);
    if (exporting) {
      EXPECT_EQ(image, reference);
    } else {
      EXPECT_EQ(picking.pickingObjectAtWidgetPos({160, 120}).objectId, id);
      reference = image;
    }
    // Keep the size, camera and all parameters fixed across view switches.
    engine.clearNewRenderingFlag();
    ASSERT_TRUE(engine.takeFixedSizeScreenShot(path, 320, 240, Z3DScreenShotType::FullSideBySideStereoView));
    ASSERT_FALSE(engine.hasNewRenderingFlag());
    const QImage pair(path);
    ASSERT_NE(pair.copy(320, 0, 320, 240), image);
    ASSERT_TRUE(engine.takeFixedSizeScreenShot(path, 320, 240));
    EXPECT_EQ(QImage(path), image);
    ASSERT_TRUE(engine.takeFixedSizeScreenShot(path, 320, 240, Z3DScreenShotType::FullSideBySideStereoView));
    EXPECT_EQ(QImage(path), pair);

    if (backend == RenderBackend::Vulkan) {
      // The next export may reuse the same GPU target. Read back a changed
      // scene and both eyes, then verify the original mono frame again.
      state["Opacity Float"] = 0.25;
      engine.read(id, state);
      ASSERT_TRUE(engine.takeFixedSizeScreenShot(path, 320, 240));
      ASSERT_NE(QImage(path), image);
      ASSERT_TRUE(engine.takeFixedSizeScreenShot(path, 320, 240, Z3DScreenShotType::FullSideBySideStereoView));
      const QImage stereo(path);
      ASSERT_EQ(stereo.size(), QSize(640, 240));
      if (exporting) {
        EXPECT_EQ(stereo, stereoReference);
      } else {
        stereoReference = stereo;
      }
      state["Opacity Float"] = 0.5;
      engine.read(id, state);
      ASSERT_TRUE(engine.takeFixedSizeScreenShot(path, 320, 240));
      EXPECT_EQ(QImage(path), image);
    }
  }
}

TEST(Z3DGeometryTest, VulkanCommandLineExportsSkipPicking)
{
  if (!vulkanSmokeEnabled()) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_VULKAN_SMOKE_TEST=1 for the export picking smoke";
  }
  runExportPickingSmoke(RenderBackend::Vulkan);
}

TEST(Z3DGeometryTest, OpenGLCommandLineExportsSkipPicking)
{
  if (qEnvironmentVariable("ATLAS_ENABLE_OPENGL_SMOKE_TEST") != QStringLiteral("1")) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_OPENGL_SMOKE_TEST=1 for the export picking smoke";
  }
  runExportPickingSmoke(RenderBackend::OpenGL);
}

void runMeshReplacementSmoke(RenderBackend backend)
{
  auto app = makeSmokeTestApplicationIfNeeded(backend);
  absl::FlagSaver flags;
  absl::SetFlag(&FLAGS_atlas_default_render_backend, backend);
  QTemporaryDir directory;
  ASSERT_TRUE(directory.isValid());
  const auto plane = [](glm::vec4 color) {
    ZMesh mesh;
    mesh.setVertices(std::vector<glm::vec3>{
      {0,   48, 48},
      {128, 48, 48},
      {128, 96, 48},
      {0,   96, 48}
    });
    mesh.setIndices({2, 1, 0, 3, 2, 0});
    mesh.generateNormals();
    mesh.setColors(std::vector<glm::vec4>(4, color));
    return mesh;
  };
  auto red = plane({1, 0, 0, 1});
  auto replacement = plane({0, 0, 1, 1});
  ZDoc doc;
  const auto id = doc.meshDoc().addMeshFromExternalSource(red, QStringLiteral("plane"), {}, json::object{});
  ZMesh neighbor;
  neighbor.setVertices(std::vector<glm::vec3>{
    {0,   0,  48},
    {128, 0,  48},
    {64,  47, 48}
  });
  neighbor.setIndices({2, 1, 0});
  neighbor.generateNormals();
  const auto neighborId =
    doc.meshDoc().addMeshFromExternalSource(neighbor, QStringLiteral("neighbor"), {}, json::object{});
  Z3DRenderingEngine engine(doc);
  engine.init();
  json::object state;
  engine.write(id, state);
  state["Color Mode StringIntOption"] = "Mesh Color";
  state["Bound Box StringIntOption"] = "No Bound Box";
  engine.read(id, state);
  setOrthographicTestView(engine, -134.f);
  auto& params = engine.globalParas();
  params.fogMode.select(QStringLiteral("None"));
  const auto capture = [&](int index) {
    // Repaint the same view instead of returning a cached screenshot.
    engine.compositor().invalidateResult();
    const QString path = directory.filePath(QString::number(index) + ".png");
    EXPECT_TRUE(engine.takeFixedSizeScreenShot(path, 320, 240));
    QImage image(path);
    EXPECT_EQ(image.size(), QSize(320, 240));
    EXPECT_EQ(params.pickingManager.pickingObjectAtWidgetPos({200, 150}).objectId, id);
    EXPECT_EQ(params.pickingManager.pickingObjectAtWidgetPos({160, 60}).objectId, neighborId);
    return image;
  };
  // Bind the promoted geometry before swapping the mesh in place. A first
  // frame can use transient data even when later frames use cached attributes.
  const auto first = capture(0);
  ASSERT_FALSE(first.isNull());
  ASSERT_GT(first.pixelColor(200, 150).red(), 40);
  EXPECT_EQ(capture(1), first);
  doc.meshDoc().replaceMeshGeometry(id, replacement);
  const auto changed = capture(2);
  ASSERT_FALSE(changed.isNull());
  EXPECT_GT(changed.pixelColor(200, 150).blue(), 40);
  EXPECT_NE(changed, first);
  EXPECT_EQ(capture(3), changed);
  EXPECT_EQ(capture(4), changed);
  doc.meshDoc().replaceMeshGeometry(id, replacement);
  EXPECT_EQ(capture(5), first);
  EXPECT_EQ(capture(6), first);

  // A uniform color uses a different vertex layout on Vulkan. Switch back
  // after both layouts have been cached, checking picking on every capture.
  state["Color Mode StringIntOption"] = "Single Color";
  state["Mesh Color Vec4"] = json::array{0., 1., 0., 1.};
  engine.read(id, state);
  const auto uniform = capture(7);
  ASSERT_FALSE(uniform.isNull());
  EXPECT_GT(uniform.pixelColor(200, 150).green(), 40);
  EXPECT_NE(uniform, first);
  EXPECT_EQ(capture(8), uniform);
  state["Color Mode StringIntOption"] = "Mesh Color";
  engine.read(id, state);
  EXPECT_EQ(capture(9), first);

  // Split the same plane into an indexed quad and one unindexed triangle.
  // Both pieces must keep the source color and picking ID after replacement.
  absl::SetFlag(&FLAGS_atlas_mesh_preferred_triangle_budget_per_segment, uint64_t{2});
  ZMesh subdivided;
  subdivided.setVertices(std::vector<glm::vec3>{
    {0,   48, 48},
    {128, 48, 48},
    {128, 96, 48},
    {0,   96, 48},
    {64,  96, 48}
  });
  subdivided.setIndices({2, 1, 0, 4, 2, 0, 3, 4, 0});
  subdivided.generateNormals();
  subdivided.setColors(std::vector<glm::vec4>(5, glm::vec4(1, 0, 0, 1)));
  doc.meshDoc().replaceMeshGeometry(id, subdivided);
  EXPECT_EQ(capture(10), first);
  EXPECT_EQ(capture(11), first);
  for (int x : {60, 260}) {
    EXPECT_EQ(params.pickingManager.pickingObjectAtWidgetPos({x, 210}).objectId, id);
  }
}

TEST(Z3DGeometryTest, VulkanMeshReplacementRefreshesVertexColors)
{
  if (!vulkanSmokeEnabled()) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_VULKAN_SMOKE_TEST=1 for the Vulkan mesh replacement smoke";
  }
  runMeshReplacementSmoke(RenderBackend::Vulkan);
}

TEST(Z3DGeometryTest, OpenGLMeshReplacementRefreshesVertexColors)
{
  if (qEnvironmentVariable("ATLAS_ENABLE_OPENGL_SMOKE_TEST") != QStringLiteral("1")) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_OPENGL_SMOKE_TEST=1 for the OpenGL mesh replacement smoke";
  }
  runMeshReplacementSmoke(RenderBackend::OpenGL);
}

void runTranslucentSwcPeelingSmoke(RenderBackend backend)
{
  auto app = makeSmokeTestApplicationIfNeeded(backend);
  absl::FlagSaver flags;
  absl::SetFlag(&FLAGS_atlas_default_render_backend, backend);
  ASSERT_TRUE(setCommandLineOption("atlas_sphere_preferred_instance_budget_per_segment", "6"));
  ASSERT_TRUE(setCommandLineOption("atlas_cone_preferred_instance_budget_per_segment", "6"));
  QTemporaryDir directory;
  ASSERT_TRUE(directory.isValid());
  ZDoc doc;
  ZSwc swc;
  // Each row isolates a sphere and a tube. With six primitives per segment,
  // the 11 tubes and 33 spheres exercise tails of one, two and three quads.
  constexpr int rows = 11;
  const auto rowY = [](int i) {
    return 18.f + 6.f * i;
  };
  for (int i = 0; i < rows; ++i) {
    const auto y = rowY(i);
    swc.addLine({glm::dvec3(32., y, 48.)}, 2.);
    const double dx = i % 2 ? -20. : 20.;
    swc.addLine({glm::dvec3(64. - dx, y, 48.), glm::dvec3(64. + dx, y, 48.)}, 2.);
  }
  const auto id = doc.swcDoc().addSwcFromMemory(std::move(swc), QStringLiteral("peel.swc"));
  Z3DRenderingEngine engine(doc);
  engine.init();
  engine.read(json::object{
    {"Compositor", json::object{{"Show Axis Bool", false}, {"Show Background Bool", false}}}
  });
  json::object state;
  engine.write(id, state);
  state["Rendering Mode StringIntOption"] = "Normal";
  state["Bound Box StringIntOption"] = "No Bound Box";
  state["Color Mode StringIntOption"] = "Topology";
  state["Root Color Vec4"] = json::array{0., 0., 1., 1.};
  state["Leaf Color Vec4"] = json::array{1., 0., 0., 1.};
  state["Opacity Float"] = 0.5;
  engine.read(id, state);
  setOrthographicTestView(engine, -134.f);
  auto& params = engine.globalParas();
  params.setDevicePixelRatio(1.f);
  params.geometriesAAMode.select(QStringLiteral("2x2"));
  const auto path = directory.filePath(QStringLiteral("peel.png"));
  const auto pixelAt = [&](float x, float y) {
    const auto p = engine.camera().get().worldToScreen({x, y, 48.f}, {0, 0, 320, 240});
    return glm::ivec2(static_cast<int>(p.x), 239 - static_cast<int>(p.y));
  };
  const auto checkCoverage = [&](const QString& method) {
    SCOPED_TRACE(method.toStdString());
    params.transparencyMethod.select(method);
    ASSERT_TRUE(engine.takeFixedSizeScreenShot(path, 320, 240));
    const QImage image(path);
    ASSERT_EQ(image.size(), QSize(320, 240));
    EXPECT_EQ(image.pixelColor(0, 0).alpha(), 0);
    for (int i = 0; i < rows; ++i) {
      SCOPED_TRACE(i);
      const float y = rowY(i);
      // Missing lanes or padded copies change coverage even if their colors match.
      for (const auto& p : {pixelAt(32.f, y), pixelAt(64.f, y)}) {
        EXPECT_NEAR(image.pixelColor(p.x, p.y).alpha(), 128, 1);
        EXPECT_EQ(params.pickingManager.pickingObjectAtWidgetPos(p).objectId, id);
      }
      const float dx = i % 2 ? -10.f : 10.f;
      const auto root = pixelAt(64.f - dx, y);
      const auto leaf = pixelAt(64.f + dx, y);
      EXPECT_GT(qBlue(image.pixel(root.x, root.y)), qRed(image.pixel(root.x, root.y)));
      EXPECT_GT(qRed(image.pixel(leaf.x, leaf.y)), qBlue(image.pixel(leaf.x, leaf.y)));
    }
  };
  checkCoverage(QStringLiteral("Dual Depth Peeling"));
  if (backend == RenderBackend::Vulkan) {
    checkCoverage(QStringLiteral("Per-Pixel Fragment List (PPLL Exact)"));
  }

  // Start with peeling, then populate the other passes. A header change
  // must invalidate programs that are inactive at the time of the change.
  const std::array methods{QStringLiteral("Dual Depth Peeling"),
                           QStringLiteral("Weighted Average"),
                           QStringLiteral("Weighted Blended"),
                           QStringLiteral("Blend Delayed")};
  const std::array probes{pixelAt(32.f, 48.f), pixelAt(64.f, 48.f)};
  std::array<QImage, methods.size()> clear;
  params.fogRange.set({1, 10});
  params.fogTopColor.set({0.f, 1.f, 0.f});
  params.fogBottomColor.set({0.f, 1.f, 0.f});
  for (int pass = 0; pass < 3; ++pass) {
    SCOPED_TRACE(pass);
    params.fogMode.select(pass == 1 ? QStringLiteral("Linear") : QStringLiteral("None"));
    for (size_t i = 0; i < methods.size(); ++i) {
      SCOPED_TRACE(methods[i].toStdString());
      params.transparencyMethod.select(methods[i]);
      ASSERT_TRUE(engine.takeFixedSizeScreenShot(path, 320, 240));
      const QImage frame(path);
      ASSERT_EQ(frame.size(), QSize(320, 240));
      if (pass == 0) {
        clear[i] = frame;
      } else if (pass == 2) {
        EXPECT_EQ(frame, clear[i]);
      }
      for (const auto& p : probes) {
        EXPECT_EQ(params.pickingManager.pickingObjectAtWidgetPos(p).objectId, id);
        if (pass == 1) {
          const auto color = frame.pixelColor(p.x, p.y);
          EXPECT_EQ(color.alpha(), clear[i].pixelColor(p.x, p.y).alpha());
          EXPECT_GT(color.green(), color.red() + 60);
          EXPECT_GT(color.green(), color.blue() + 60);
        }
      }
    }
  }
}

TEST(Z3DGeometryTest, OpenGLPeelsTranslucentSwc)
{
  if (qEnvironmentVariable("ATLAS_ENABLE_OPENGL_SMOKE_TEST") != QStringLiteral("1")) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_OPENGL_SMOKE_TEST=1 for the OpenGL peeling smoke";
  }
  runTranslucentSwcPeelingSmoke(RenderBackend::OpenGL);
}

TEST(Z3DGeometryTest, VulkanPeelsTranslucentSwc)
{
  if (!vulkanSmokeEnabled()) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_VULKAN_SMOKE_TEST=1 for the Vulkan peeling smoke";
  }
  runTranslucentSwcPeelingSmoke(RenderBackend::Vulkan);
}

// Use the same translucent stack as the recovery test, with a cold volume
// competing for memory after its image layer has finished rendering.
void checkPpllBrickReclaim(Z3DRenderingEngine& engine)
{
  auto* backend = dynamic_cast<Z3DRendererVulkanBackend*>(engine.compositor().rendererBase().backend());
  ASSERT_NE(backend, nullptr);
  auto& residency = backend->device().residencyManager();
  ASSERT_TRUE(setCommandLineOption("atlas_image_block_size", "64"));
  QTemporaryDir directory;
  ASSERT_TRUE(directory.isValid());
  const auto path = directory.filePath(QStringLiteral("volume.tif"));
  const auto width = std::max(16385u, Z3DGpuInfo::instance().max3DTextureSize() + 1u);
  ZImg source(ZImgInfo(width, 8, 8));
  source.fill(127);
  source.save(path, FileFormat::Tiff);
  ZImgPack pack(ZImgSource(path, ZImgRegion(), 0, FileFormat::Tiff));
  constexpr uint64_t mib = 1024 * 1024;
  const std::vector<glm::dvec2> ranges{
    {0., 255.}
  };
  Z3DImg image(pack, glm::vec3(1.f), ranges, {64 * mib, mib});
  ASSERT_TRUE(image.isVolumeDownsampled());
  image.attachVulkanImageBlockUploader(&backend->sharedImageBlockUploader());
  image.setChannelDisplayRanges(ranges);
  const uint32_t block = image.posToBlockIDsLevels().front().x;
  ZBenchTimer timer;
  ASSERT_TRUE(image.updateAndUploadPageDirectoryCaches({block}, 0, {}, timer).filled);
  const auto generation = image.pageCacheGeneration(0);
  const auto used = residency.allocationPressureFor(0).usageBytes;
  ASSERT_TRUE(setCommandLineOption("atlas_vk_residency_budget_bytes", std::to_string(used + 32 * mib)));
  QSignalSpy errors(&engine, &Z3DRenderingEngine::renderingError);

  // Even releasing the 64 MiB cache cannot make room for 270 MiB of records.
  engine.setOutputSize({256, 192});
  engine.renderFast();
  ASSERT_EQ(errors.size(), 1);
  EXPECT_EQ(image.pageCacheGeneration(0), generation);
  errors.clear();

  // At half the extent the records need 67.5 MiB. The cache can now
  // bridge the gap, and the next volume pass can reuse the host brick.
  engine.setOutputSize({128, 96});
  engine.renderFast();
  ASSERT_TRUE(errors.isEmpty());
  QImage frame;
  ASSERT_NO_FATAL_FAILURE(copyReadyFrame(engine, RenderBackend::Vulkan, frame));
  EXPECT_EQ(frame.pixelColor(64, 48).alpha(), 255);
  EXPECT_GT(image.pageCacheGeneration(0), generation);
  EXPECT_TRUE(residency.findPagedImageCacheBlockShadow(image, 0, glm::uvec4(0), image.imageBlockExtent()));

  // Repeat at the same budget with a leased 48 MiB target. The 67.5 MiB
  // pass can run only if the target's contents are preserved on the host.
  auto& pool = backend->scratchPool();
  constexpr uint32_t edge = 2048;
  auto lease = pool.acquireTempRenderTarget2D(glm::uvec2(edge),
                                              ScratchFormat::RGBA16,
                                              ScratchFormat::Depth32F,
                                              RenderBackend::Vulkan);
  ASSERT_TRUE(lease);
  auto* color = lease.colorAttachment(0);
  using Use = Z3DScratchResourcePool::VulkanScratchTextureUse;
  std::vector<uint8_t> expected(edge * edge * 8u, 17);
  {
    const std::array writes{
      Use{color, false}
    };
    auto guard = pool.prepareVulkanScratchTexturesForPass(writes, "prepare cold target");
    color->uploadData(expected.data(), expected.size(), vk::ImageLayout::eShaderReadOnlyOptimal);
  }
  ASSERT_TRUE(residency.allocationPressureFor(128u * 96 * 240 * ZVulkanPPLLStorage::kFragmentStride).needsReclaim());
  engine.compositor().invalidateResult();
  engine.clearNewRenderingFlag();
  engine.renderFast();
  ASSERT_TRUE(errors.isEmpty());
  QImage repeated;
  ASSERT_NO_FATAL_FAILURE(copyReadyFrame(engine, RenderBackend::Vulkan, repeated));
  EXPECT_EQ(repeated, frame);
  EXPECT_FALSE(color->resident());
  auto guard = pool.prepareVulkanScratchTexturesForPass(std::array{Use{color}}, "restore cold target");
  std::vector<uint8_t> actual(expected.size());
  color->downloadData(actual.data(), actual.size());
  EXPECT_EQ(actual, expected);
}

void checkInteractivePpllRecovery(bool strictBudget)
{
  if (!vulkanSmokeEnabled()) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_VULKAN_SMOKE_TEST=1 to test interactive PPLL limits";
  }
  auto app = makeSmokeTestApplicationIfNeeded();
  absl::FlagSaver flags;
  absl::SetFlag(&FLAGS_atlas_default_render_backend, RenderBackend::Vulkan);
  if (strictBudget) {
    ASSERT_TRUE(setCommandLineOption("atlas_vk_residency_budget_bytes", std::to_string(256u * 1024 * 1024)));
  }

  // The records need 270 MiB at 256 x 192 and exceed UINT32_MAX bytes at
  // 1024 x 768. Only the small pixel buffers should be allocated for the count.
  ZMesh mesh;
  mesh.setVertices(std::vector<glm::vec3>{
    {-100, -100, 48},
    {64,   200,  48},
    {230,  -100, 48}
  });
  std::vector<uint32_t> indices;
  for (int i = 0; i < 240; ++i) {
    indices.insert(indices.end(), {0, 1, 2});
  }
  mesh.setIndices(indices);
  mesh.generateNormals();
  ZDoc doc;
  const auto id = doc.meshDoc().addMeshFromExternalSource(mesh, QStringLiteral("layers"), {}, json::object{});
  Z3DRenderingEngine engine(doc);
  engine.init();
  json::object state;
  engine.write(id, state);
  state["Bound Box StringIntOption"] = "No Bound Box";
  state["Opacity Float"] = 0.5;
  engine.read(id, state);
  setOrthographicTestView(engine, -50.f);
  engine.read(json::object{
    {"Compositor", json::object{{"Show Axis Bool", false}, {"Show Background Bool", false}}}
  });
  engine.compositor().setReadbackCompletionPolicy(ReadbackCompletionPolicy::WaitForCompletion);
  engine.globalParas().transparencyMethod.select(QStringLiteral("Per-Pixel Fragment List (PPLL Exact)"));
  QSignalSpy errors(&engine, &Z3DRenderingEngine::renderingError);
  engine.clearNewRenderingFlag();
  engine.setOutputSize(strictBudget ? glm::uvec2(256, 192) : glm::uvec2(1024, 768));
  QSignalSpy updates(&engine, &Z3DRenderingEngine::sceneParaUpdated);
  engine.renderFast();
  ASSERT_EQ(errors.size(), 1);
  const auto error = errors.takeFirst().at(0).toString();
  EXPECT_TRUE(error.contains("PPLL fragments") || (strictBudget && error.contains("PPLL store"))) << error;
  EXPECT_TRUE(error.contains("Reduce anti-aliasing"));
  EXPECT_FALSE(engine.hasNewRenderingFlag());
  EXPECT_TRUE(updates.isEmpty());

  engine.setOutputSize({64, 48});
  ASSERT_EQ(updates.count(), 1);
  engine.renderFast();
  ASSERT_TRUE(errors.isEmpty());
  QImage frame;
  ASSERT_NO_FATAL_FAILURE(copyReadyFrame(engine, RenderBackend::Vulkan, frame));
  EXPECT_EQ(frame.pixelColor(32, 24).alpha(), 255);
  if (strictBudget) {
    // A completed transparency pass must not reserve its scratch targets
    // against a later volume refinement or a switch back to PPLL.
    for (const auto& method : {QStringLiteral("Dual Depth Peeling"),
                               QStringLiteral("Weighted Average"),
                               QStringLiteral("Weighted Blended")}) {
      engine.globalParas().transparencyMethod.select(method);
      engine.clearNewRenderingFlag();
      engine.renderFast();
      ASSERT_TRUE(errors.isEmpty());
      ASSERT_NO_FATAL_FAILURE(copyReadyFrame(engine, RenderBackend::Vulkan, frame));
      for (const auto& slot : engine.globalParas().scratchPool().vulkanScratchBackingCandidates(true)) {
        if (slot.usage == ScratchImageUsage::DualDepthPeel || slot.usage == ScratchImageUsage::WeightedAverage ||
            slot.usage == ScratchImageUsage::WeightedBlended) {
          EXPECT_FALSE(slot.inUse) << slot.label;
        }
      }
    }
    engine.globalParas().transparencyMethod.select(QStringLiteral("Per-Pixel Fragment List (PPLL Exact)"));
    checkPpllBrickReclaim(engine);
  }
}

TEST(Z3DGeometryTest, VulkanPpllRecoversAfterInteractiveBufferLimit)
{
  checkInteractivePpllRecovery(false);
}

TEST(Z3DGeometryTest, VulkanPpllRecoversAfterInteractiveResidencyLimit)
{
  checkInteractivePpllRecovery(true);
}

void configurePpllStackScene(Z3DRenderingEngine& engine, size_t id, size_t opaqueId)
{
  engine.init();
  engine.read(json::object{
    {"Compositor", json::object{{"Show Axis Bool", false}, {"Show Background Bool", false}}}
  });
  for (const auto meshId : {id, opaqueId}) {
    json::object state;
    engine.write(meshId, state);
    state["Color Mode StringIntOption"] = "Mesh Color";
    state["Bound Box StringIntOption"] = "No Bound Box";
    state["Opacity Float"] = meshId == id ? 0.5 : 1.;
    engine.read(meshId, state);
  }
  setOrthographicTestView(engine, -280.f);
  auto& params = engine.globalParas();
  params.transparencyMethod.select(QStringLiteral("Per-Pixel Fragment List (PPLL Exact)"));
  setPpllTestLighting(engine);
  params.geometriesAAMode.select(QStringLiteral("None"));
}

TEST(Z3DGeometryTest, VulkanPpllSortsTransparentStacksAcrossDepths)
{
  if (!vulkanSmokeEnabled()) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_VULKAN_SMOKE_TEST=1 to test PPLL depth ordering";
  }
  auto app = makeSmokeTestApplicationIfNeeded();
  absl::FlagSaver flags;
  absl::SetFlag(&FLAGS_atlas_default_render_backend, RenderBackend::Vulkan);
  QTemporaryDir directory;
  ASSERT_TRUE(directory.isValid());

  // Each column has a red front half and a green back half. Submit the back
  // first and scale opacity so even the deepest stack has a visible rear.
  constexpr std::array counts{4, 8, 16, 31, 32, 33, 96, 64};
  const auto centerX = [](size_t column) {
    return 8.f + 16.f * static_cast<float>(column);
  };
  std::vector<glm::vec3> vertices;
  std::vector<glm::vec4> colors;
  std::vector<uint32_t> indices;
  for (size_t column = 0; column < counts.size(); ++column) {
    const float x = centerX(column);
    const int count = counts[column];
    const float alpha = 4.f / count;
    for (int layer = count - 1; layer >= 0; --layer) {
      const float z = 4.f + layer;
      const auto first = static_cast<uint32_t>(vertices.size());
      vertices.emplace_back(x - 7.f, 28.f, z);
      vertices.emplace_back(x, 68.f, z);
      vertices.emplace_back(x + 7.f, 28.f, z);
      colors.insert(colors.end(), 3, layer < count / 2 ? glm::vec4(1, 0, 0, alpha) : glm::vec4(0, 1, 0, alpha));
      indices.insert(indices.end(), {first, first + 1, first + 2});
    }
  }
  ZMesh stacks;
  stacks.setVertices(vertices);
  stacks.setColors(colors);
  stacks.setIndices(indices);
  stacks.generateNormals();
  // In the last stack the blue triangle hides all but the front 32 layers.
  constexpr float opaqueZ = 4.f + counts.back() / 2 - 0.5f;
  const float opaqueX = centerX(counts.size() - 1);
  ZMesh opaque;
  opaque.setVertices(std::vector<glm::vec3>{
    {opaqueX - 7.f, 28.f, opaqueZ},
    {opaqueX,       68.f, opaqueZ},
    {opaqueX + 7.f, 28.f, opaqueZ}
  });
  opaque.setColors(std::vector<glm::vec4>(3, glm::vec4(0, 0, 1, 1)));
  opaque.setIndices({0, 1, 2});
  opaque.generateNormals();
  ZDoc doc;
  const auto id = doc.meshDoc().addMeshFromExternalSource(stacks, QStringLiteral("stacks"), {}, json::object{});
  const auto opaqueId = doc.meshDoc().addMeshFromExternalSource(opaque, QStringLiteral("opaque"), {}, json::object{});
  Z3DRenderingEngine engine(doc);
  configurePpllStackScene(engine, id, opaqueId);
  // Shift the nonuniform stacks across scan lanes on each row and leave a
  // partial final block. One sample per pixel keeps the scan width explicit.
  constexpr int width = 321;
  constexpr int height = 241;
  const auto path = directory.filePath(QStringLiteral("stacks.png"));
  ASSERT_TRUE(engine.takeFixedSizeScreenShot(path, width, height));
  const QImage image(path);
  ASSERT_EQ(image.size(), QSize(width, height));
  for (size_t column = 0; column < counts.size(); ++column) {
    SCOPED_TRACE(column);
    const int count = counts[column];
    const bool occluded = column + 1 == counts.size();
    const double transmission = 1. - 2. / count;
    const double red = 1. - std::pow(transmission, count / 2);
    const double alpha = occluded ? 1. : 1. - std::pow(transmission, count);
    const auto center = engine.camera().get().worldToScreen({centerX(column), 48.f, 4.f}, {0, 0, width, height});
    ASSERT_GE(center.x, 0.f);
    ASSERT_LT(center.x, image.width());
    for (int y = height / 2 - 8; y <= height / 2 + 8; ++y) {
      SCOPED_TRACE(y);
      const QColor pixel = image.pixelColor(static_cast<int>(center.x), y);
      // PNG stores straight color after the premultiplied render target is quantized.
      EXPECT_NEAR(pixel.alpha(), 255. * alpha, 2.);
      EXPECT_NEAR(pixel.red(), 255. * red / alpha, 2.);
      EXPECT_NEAR(pixel.green(), occluded ? 0. : 255. * (alpha - red) / alpha, 2.);
      EXPECT_NEAR(pixel.blue(), occluded ? 255. * (1. - red) : 0., 2.);
    }
  }
}

TEST(Z3DGeometryTest, VulkanPpllCombinesCoincidentLayersSymmetrically)
{
  if (!vulkanSmokeEnabled()) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_VULKAN_SMOKE_TEST=1 to test PPLL depth ties";
  }
  auto app = makeSmokeTestApplicationIfNeeded();
  absl::FlagSaver flags;
  absl::SetFlag(&FLAGS_atlas_default_render_backend, RenderBackend::Vulkan);
  QTemporaryDir directory;
  ASSERT_TRUE(directory.isValid());

  // Pair each stack with the reverse submission order. Exercise both sides
  // of the private sort limit. The last two pairs have a distinct blue front
  // layer, and an opaque surface at the tied depth covers only the last pair.
  constexpr std::array counts{2, 3, 32, 33, 2, 2};
  constexpr float tiedZ = 4.f;
  // Exercise a shared opacity with different colors on both sort paths.
  const auto vertexAlpha = [](int count, int channel) {
    return count == 3 || count == 33 ? 0.5f : 0.25f * (channel + 1);
  };
  const auto centerX = [](size_t column) {
    return 9.f + 10.f * static_cast<float>(column);
  };
  std::vector<glm::vec3> vertices;
  std::vector<glm::vec4> colors;
  std::vector<uint32_t> indices;
  auto append = [&](float x, float z, glm::vec4 color) {
    const auto first = static_cast<uint32_t>(vertices.size());
    vertices.emplace_back(x - 4.f, 28.f, z);
    vertices.emplace_back(x, 68.f, z);
    vertices.emplace_back(x + 4.f, 28.f, z);
    colors.insert(colors.end(), 3, color);
    indices.insert(indices.end(), {first, first + 1, first + 2});
  };
  for (size_t column = 0; column < 2 * counts.size(); ++column) {
    const size_t pair = column / 2;
    const int count = counts[pair];
    for (int i = 0; i < count; ++i) {
      const int channel = (column % 2 == 0 ? i : count - 1 - i) % 3;
      glm::vec4 color(0.f);
      color[channel] = 1.f;
      color.a = vertexAlpha(count, channel);
      append(centerX(column), tiedZ, color);
    }
    if (pair >= counts.size() - 2) {
      append(centerX(column), tiedZ - 0.001f, {0.f, 0.f, 1.f, 1.f});
    }
  }
  ZMesh stacks;
  stacks.setVertices(vertices);
  stacks.setColors(colors);
  stacks.setIndices(indices);
  stacks.generateNormals();
  ZMesh opaque;
  opaque.setVertices(std::vector<glm::vec3>{
    {94.f,  28.f, tiedZ},
    {114.f, 68.f, tiedZ},
    {134.f, 28.f, tiedZ}
  });
  opaque.setColors(std::vector<glm::vec4>(3, glm::vec4(1, 0, 0, 1)));
  opaque.setIndices({0, 1, 2});
  opaque.generateNormals();
  ZDoc doc;
  const auto id = doc.meshDoc().addMeshFromExternalSource(stacks, QStringLiteral("stacks"), {}, json::object{});
  const auto opaqueId = doc.meshDoc().addMeshFromExternalSource(opaque, QStringLiteral("opaque"), {}, json::object{});
  Z3DRenderingEngine engine(doc);
  configurePpllStackScene(engine, id, opaqueId);
  constexpr int width = 320;
  constexpr int height = 240;
  const auto path = directory.filePath(QStringLiteral("ties.png"));
  ASSERT_TRUE(engine.takeFixedSizeScreenShot(path, width, height));
  const QImage image(path);
  ASSERT_EQ(image.size(), QSize(width, height));
  for (size_t pair = 0; pair < counts.size(); ++pair) {
    SCOPED_TRACE(pair);
    // The mesh opacity halves the vertex alphas. A coincident layer has
    // opacity-weighted straight color and the product of all transmissions.
    glm::dvec3 weights(0.);
    double transmission = 1.;
    for (int i = 0; i < counts[pair]; ++i) {
      const double opacity = 0.5 * vertexAlpha(counts[pair], i % 3);
      weights[i % 3] += opacity;
      transmission *= 1. - opacity;
    }
    double alpha = 1. - transmission;
    glm::dvec3 rgb = weights * (alpha / (weights.r + weights.g + weights.b));
    if (pair == counts.size() - 1) {
      alpha = 1.;
      rgb = {1., 0., 0.};
    }
    if (pair >= counts.size() - 2) {
      rgb = 0.5 * rgb + glm::dvec3(0., 0., 0.5);
      alpha = 0.5 * alpha + 0.5;
    }
    const auto sample = [&](size_t column) {
      const auto p = engine.camera().get().worldToScreen({centerX(column), 48.f, tiedZ}, {0, 0, width, height});
      return image.pixelColor(static_cast<int>(p.x), height / 2);
    };
    const auto pixel = sample(2 * pair);
    EXPECT_EQ(pixel, sample(2 * pair + 1));
    EXPECT_NEAR(pixel.alpha(), 255. * alpha, 2.);
    EXPECT_NEAR(pixel.red(), 255. * rgb.r / alpha, 2.);
    EXPECT_NEAR(pixel.green(), 255. * rgb.g / alpha, 2.);
    EXPECT_NEAR(pixel.blue(), 255. * rgb.b / alpha, 2.);
  }
}

void runTransparentRearPeelingSmoke(RenderBackend backend)
{
  auto app = makeSmokeTestApplicationIfNeeded(backend);
  absl::FlagSaver flags;
  absl::SetFlag(&FLAGS_atlas_default_render_backend, backend);
  QTemporaryDir directory;
  ASSERT_TRUE(directory.isValid());

  // Four transparent back layers leave a fifth visible layer inside the
  // depth interval after the first four peels. Every triangle covers the center.
  constexpr int visibleLayers = 5;
  constexpr double opacity = 0.45;
  std::vector<glm::vec3> vertices;
  std::vector<glm::vec4> colors;
  std::vector<uint32_t> indices;
  for (int layer = 0; layer < visibleLayers + 4; ++layer) {
    const float z = 8.f * (layer + 1);
    const auto first = static_cast<uint32_t>(vertices.size());
    vertices.emplace_back(8.f, 8.f, z);
    vertices.emplace_back(64.f, 88.f, z);
    vertices.emplace_back(120.f, 8.f, z);
    const glm::vec4 red(1.f, 0.f, 0.f, layer < visibleLayers ? 1.f : 0.f);
    colors.insert(colors.end(), 3, layer == 1 ? glm::vec4(0.f, 1.f, 0.f, 1.f) : red);
    indices.insert(indices.end(), {first, first + 1, first + 2});
  }
  ZMesh mesh;
  mesh.setVertices(vertices);
  mesh.setColors(colors);
  mesh.setIndices(indices);
  mesh.generateNormals();
  ZDoc doc;
  const auto id = doc.meshDoc().addMeshFromExternalSource(mesh, QStringLiteral("layers"), {}, json::object{});
  // At the right probe an opaque blue triangle leaves just red and green
  // in front. The distant triangle puts the blue one in front of the blend
  // quad's depth, which must have no effect on the green back contribution.
  ZMesh opaque;
  opaque.setVertices(std::vector<glm::vec3>{
    {68,  8,  20 },
    {68,  88, 20 },
    {120, 48, 20 },
    {68,  8,  550},
    {68,  88, 550},
    {120, 48, 550}
  });
  opaque.setIndices({0, 1, 2, 3, 4, 5});
  opaque.setColors(std::vector<glm::vec4>(6, glm::vec4(0.f, 0.f, 1.f, 1.f)));
  opaque.generateNormals();
  const auto opaqueId = doc.meshDoc().addMeshFromExternalSource(opaque, QStringLiteral("opaque"), {}, json::object{});
  Z3DRenderingEngine engine(doc);
  engine.init();
  engine.read(json::object{
    {"Compositor", json::object{{"Show Axis Bool", false}, {"Show Background Bool", false}}}
  });
  for (auto meshId : {id, opaqueId}) {
    json::object state;
    engine.write(meshId, state);
    state["Color Mode StringIntOption"] = "Mesh Color";
    state["Bound Box StringIntOption"] = "No Bound Box";
    state["Opacity Float"] = meshId == id ? opacity : 1.;
    engine.read(meshId, state);
  }
  setOrthographicTestView(engine, -134.f);
  engine.globalParas().fogMode.select(QStringLiteral("None"));
  engine.globalParas().transparencyMethod.select(QStringLiteral("Dual Depth Peeling"));
  const auto path = directory.filePath(QStringLiteral("layers.png"));
  ASSERT_TRUE(engine.takeFixedSizeScreenShot(path, 320, 240));
  const QImage image(path);
  ASSERT_EQ(image.size(), QSize(320, 240));
  const double expectedAlpha = 1. - std::pow(1. - opacity, visibleLayers);
  EXPECT_NEAR(image.pixelColor(160, 120).alpha(), 255. * expectedAlpha, 2.);
  const auto overOpaque = image.pixelColor(200, 120);
  EXPECT_EQ(overOpaque.alpha(), 255);
  EXPECT_GT(overOpaque.green(), 40);

  // A uniform material replaces the four zero-alpha vertex colors. Check
  // both endpoints and keep the last layer above the alpha tolerance.
  constexpr double uniformOpacity = 0.2;
  json::object uniform;
  engine.write(id, uniform);
  uniform["Color Mode StringIntOption"] = "Single Color";
  uniform["Mesh Color Vec4"] = json::array{0., 0., 1., 1.};
  uniform["Opacity Float"] = uniformOpacity;
  engine.read(id, uniform);
  ASSERT_TRUE(engine.takeFixedSizeScreenShot(path, 320, 240));
  const QImage recolored(path);
  ASSERT_EQ(recolored.size(), image.size());
  const auto center = recolored.pixelColor(160, 120);
  EXPECT_NEAR(center.alpha(), 255. * (1. - std::pow(1. - uniformOpacity, visibleLayers + 4)), 2.);
  EXPECT_GT(center.blue(), center.red() + 40);
}

TEST(Z3DGeometryTest, OpenGLPeelsPastTransparentBackLayers)
{
  if (qEnvironmentVariable("ATLAS_ENABLE_OPENGL_SMOKE_TEST") != QStringLiteral("1")) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_OPENGL_SMOKE_TEST=1 for the OpenGL peeling smoke";
  }
  runTransparentRearPeelingSmoke(RenderBackend::OpenGL);
}

TEST(Z3DGeometryTest, VulkanPeelsPastTransparentBackLayers)
{
  if (!vulkanSmokeEnabled()) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_VULKAN_SMOKE_TEST=1 for the Vulkan peeling smoke";
  }
  runTransparentRearPeelingSmoke(RenderBackend::Vulkan);
}

void runWideMeshCoverageSmoke(RenderBackend backend)
{
  auto app = makeSmokeTestApplicationIfNeeded(backend);
  absl::FlagSaver flags;
  absl::SetFlag(&FLAGS_atlas_default_render_backend, backend);
  QTemporaryDir directory;
  ASSERT_TRUE(directory.isValid());
  // Both ends of this shallow quad extend beyond the full image. A large
  // viewport translation can move its silhouette by several output rows.
  constexpr int width = 7680;
  constexpr int height = 128;
  const double fov = glm::radians(30.);
  constexpr float halfWidth = 6360.f;
  constexpr float leftZ = 145.f;
  constexpr float rightZ = 238.f;
  constexpr float top = -31.f;
  constexpr float bottom = 30.f;
  ZMesh mesh;
  mesh.setVertices(std::vector<glm::vec3>{
    {-halfWidth, top,    leftZ },
    {-halfWidth, bottom, leftZ },
    {halfWidth,  bottom, rightZ},
    {halfWidth,  top,    rightZ}
  });
  mesh.setIndices({0, 1, 2, 0, 2, 3});
  mesh.generateNormals();
  ZDoc doc;
  const auto id = doc.meshDoc().addMeshFromExternalSource(mesh, QStringLiteral("wide"), {}, json::object{});
  Z3DRenderingEngine engine(doc);
  engine.init();
  ASSERT_EQ(static_cast<RenderBackend>(engine.globalParas().renderBackend.associatedData()), backend);
  engine.globalParas().geometriesAAMode.select(QStringLiteral("2x2"));
  engine.read(json::object{
    {"Compositor", json::object{{"Show Axis Bool", false}, {"Show Background Bool", false}}}
  });
  json::object state;
  engine.write(id, state);
  state["Bound Box StringIntOption"] = "No Bound Box";
  engine.read(id, state);
  auto camera = engine.camera().get();
  camera.setProjectionType(Z3DCamera::ProjectionType::Perspective);
  camera.setCamera({0.f, 0.f, 0.f}, {0.f, 0.f, (leftZ + rightZ) / 2.f}, {0.f, -1.f, 0.f});
  camera.setFrustum(static_cast<float>(fov), 1.f, 1.f, 1000.f);
  engine.camera().set(camera);
  const auto path = directory.filePath(QStringLiteral("wide.png"));
  ASSERT_TRUE(engine.takeFixedSizeScreenShot(path, width, height, Z3DScreenShotType::MonoView, 1080, 16));
  const QImage image(path);
  ASSERT_EQ(image.size(), QSize(width, height));

  // Project the endpoints independently and interpolate in screen space.
  // Leave the row containing each edge unconstrained. The adjacent rows
  // have all four supersamples safely on one side of this nearly flat edge.
  const double focal = height * 0.5 / std::tan(fov * 0.5);
  const double left = width * 0.5 - halfWidth * focal / leftZ;
  const double right = width * 0.5 + halfWidth * focal / rightZ;
  for (int x = 0; x < width; ++x) {
    const double fraction = (x + 0.5 - left) / (right - left);
    const double scale = std::lerp(focal / leftZ, focal / rightZ, fraction);
    const int first = static_cast<int>(std::floor(height * 0.5 + top * scale));
    const int last = static_cast<int>(std::floor(height * 0.5 + bottom * scale));
    ASSERT_EQ(qAlpha(image.pixel(x, first - 1)), 0) << x;
    ASSERT_EQ(qAlpha(image.pixel(x, first + 1)), 255) << x;
    ASSERT_EQ(qAlpha(image.pixel(x, last - 1)), 255) << x;
    ASSERT_EQ(qAlpha(image.pixel(x, last + 1)), 0) << x;
  }

  // Warm the full-view draw and picking buffers. All vertices lie beyond
  // the left or right edge, but the translated quad crosses the lower half.
  engine.globalParas().setDevicePixelRatio(1.f);
  state["Color Mode StringIntOption"] = "Single Color";
  state["Mesh Color Vec4"] = json::array{1., 0., 0., 1.};
  state.at("Coord Transform 3DTransform").as_object()["Translation Vec3"] = json::array{0., 230., 0.};
  engine.read(id, state);
  const auto pan = [&](float y) {
    engine.camera().setCamera({0.f, y, 0.f}, {0.f, y, (leftZ + rightZ) / 2.f}, {0.f, -1.f, 0.f});
    EXPECT_TRUE(engine.takeFixedSizeScreenShot(path, 320, 240));
    return QImage(path);
  };
  auto& picking = engine.globalParas().pickingManager;
  const glm::ivec2 hit{160, 210};
  const auto partial = pan(170.f);
  ASSERT_EQ(partial.size(), QSize(320, 240));
  EXPECT_EQ(qAlpha(partial.pixel(160, 60)), 0);
  EXPECT_EQ(qAlpha(partial.pixel(hit.x, hit.y)), 255);
  EXPECT_EQ(picking.pickingObjectAtWidgetPos(hit).objectId, id);
  const auto depth = picking.depthAtWidgetPos(hit);
  EXPECT_LT(depth, 1.f);

  const auto outside = pan(0.f);
  ASSERT_EQ(outside.size(), partial.size());
  EXPECT_EQ(qAlpha(outside.pixel(hit.x, hit.y)), 0);
  EXPECT_EQ(picking.objectAtWidgetPos(hit), nullptr);
  EXPECT_FLOAT_EQ(picking.depthAtWidgetPos(hit), 1.f);

  EXPECT_EQ(pan(170.f), partial);
  EXPECT_EQ(picking.pickingObjectAtWidgetPos(hit).objectId, id);
  EXPECT_FLOAT_EQ(picking.depthAtWidgetPos(hit), depth);

  const auto parameters = engine.parametersOfViewSetting(id);
  const auto color = std::ranges::find(parameters, QStringLiteral("Mesh Color Vec4"), &ZParameter::jsonKey);
  ASSERT_NE(color, parameters.end());
  (*color)->readValue(json::array{0., 1., 0., 1.});
  const bool strictBudget =
    backend == RenderBackend::Vulkan &&
    engine.globalParas().scratchPool().ensureVulkanDevice().residencyManager().strictBudgetActive();
  EXPECT_EQ(picking.canReusePicking(MonoEye, {320, 240}), !strictBudget);
  ASSERT_TRUE(engine.takeFixedSizeScreenShot(path, 320, 240));
  const auto pixel = QImage(path).pixel(hit.x, hit.y);
  EXPECT_GT(qGreen(pixel), qRed(pixel));
  EXPECT_EQ(picking.pickingObjectAtWidgetPos(hit).objectId, id);
  EXPECT_FLOAT_EQ(picking.depthAtWidgetPos(hit), depth);
}

TEST(Z3DGeometryTest, OpenGLWideMeshPreservesProjectedEdges)
{
  if (qEnvironmentVariable("ATLAS_ENABLE_OPENGL_SMOKE_TEST") != QStringLiteral("1")) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_OPENGL_SMOKE_TEST=1 for the wide mesh smoke";
  }
  runWideMeshCoverageSmoke(RenderBackend::OpenGL);
}

TEST(Z3DGeometryTest, VulkanWideMeshPreservesProjectedEdges)
{
  if (!vulkanSmokeEnabled()) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_VULKAN_SMOKE_TEST=1 for the wide mesh smoke";
  }
  runWideMeshCoverageSmoke(RenderBackend::Vulkan);
}

TEST(Z3DGeometryTest, VulkanPeelsTransformedSlopingMesh)
{
  if (!vulkanSmokeEnabled()) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_VULKAN_SMOKE_TEST=1 for the Vulkan peeling smoke";
  }
  auto app = makeSmokeTestApplicationIfNeeded();
  absl::FlagSaver flags;
  absl::SetFlag(&FLAGS_atlas_default_render_backend, RenderBackend::Vulkan);
  QTemporaryDir directory;
  ASSERT_TRUE(directory.isValid());
  ZMesh mesh;
  const TestTriangle vertices{
    {{8.f, 8.f, 29.1f}, {64.f, 88.f, 40.3f}, {120.f, 8.f, 68.5f}}
  };
  mesh.setVertices(std::vector<glm::vec3>(vertices.begin(), vertices.end()));
  mesh.setIndices({0, 1, 2});
  mesh.generateNormals();
  ZDoc doc;
  const auto id = doc.meshDoc().addMeshFromExternalSource(mesh, QStringLiteral("slope"), {}, json::object{});
  Z3DRenderingEngine engine(doc);
  engine.init();
  engine.read(json::object{
    {"Compositor", json::object{{"Show Axis Bool", false}, {"Show Background Bool", false}}}
  });
  json::object state;
  engine.write(id, state);
  state["Bound Box StringIntOption"] = "No Bound Box";
  state["Opacity Float"] = 0.5;
  // Keep the material fixed and exclude view-dependent specular highlights
  // from the comparison of coverage across tiles.
  state["Color Mode StringIntOption"] = "Single Color";
  state["Mesh Color Vec4"] = json::array{1., 0., 0., 1.};
  state["Material Specular Vec4"] = json::array{0., 0., 0., 1.};
  auto& transform = state.at("Coord Transform 3DTransform").as_object();
  const glm::vec3 translation(0.7f, -1.3f, 2.2f);
  transform["Translation Vec3"] = json::array{translation.x, translation.y, translation.z};
  auto world = vertices;
  for (auto& point : world) {
    point += translation;
  }
  engine.read(id, state);
  setOrthographicTestView(engine, -134.f);
  auto camera = engine.camera().get();
  camera.setProjectionType(Z3DCamera::ProjectionType::Perspective);
  camera.setCamera({82.3f, 67.9f, -134.7f}, {64.f, 48.f, 48.f}, {0.f, -1.f, 0.f});
  engine.camera().set(camera);
  engine.globalParas().transparencyMethod.select(QStringLiteral("Dual Depth Peeling"));
  const auto path = directory.filePath(QStringLiteral("slope.png"));
  ASSERT_TRUE(engine.takeFixedSizeScreenShot(path, 320, 240));
  const QImage image(path);
  ASSERT_EQ(image.size(), QSize(320, 240));
  // The whole patch is inside one triangle. Any difference in projected
  // depths between initialization and peeling can lose its only layer.
  for (int y = 110; y < 130; ++y) {
    for (int x = 150; x < 170; ++x) {
      ASSERT_NEAR(image.pixelColor(x, y).alpha(), 127.5, 1.) << x << ", " << y;
    }
  }
  // Cross the sampled patch, with partial tiles on both far edges.
  ASSERT_TRUE(engine.takeFixedSizeScreenShot(path, 320, 240, Z3DScreenShotType::MonoView, 79, 7));
  checkMeshCoverage(image, QImage(path), camera, MonoEye, {world}, 1, 0.5);
  engine.globalParas().geometriesAAMode.select(QStringLiteral("2x2"));
  constexpr auto stereo = Z3DScreenShotType::FullSideBySideStereoView;
  ASSERT_TRUE(engine.takeFixedSizeScreenShot(path, 320, 240, stereo));
  const QImage pair(path);
  ASSERT_EQ(pair.size(), QSize(640, 240));
  EXPECT_NE(pair.copy(0, 0, 320, 240), pair.copy(320, 0, 320, 240));
  ASSERT_TRUE(engine.takeFixedSizeScreenShot(path, 320, 240, stereo, 113, 9));
  const QImage tiled(path);
  ASSERT_EQ(tiled.size(), pair.size());
  for (auto eye : {LeftEye, RightEye}) {
    const QRect half(eye == LeftEye ? 0 : 320, 0, 320, 240);
    checkMeshCoverage(pair.copy(half), tiled.copy(half), camera, eye, {world}, 2, 0.5);
  }
}

ZRegionAnnotationPack& addRegionMeshForTest(ZDoc& doc)
{
  // The compositor sees only the annotation filter. Its child mesh must
  // contribute all four layers to the same pass as the parent.
  auto& pack = doc.regionAnnotationDoc().currentRegionAnnotationPack();
  auto& annotation = pack.regionAnnotation();
  annotation.clear();
  RegionNode node(7, 0, 255, 0, 0, QStringLiteral("Region"), QStringLiteral("R"));
  node.mesh = std::make_shared<ZMesh>();
  std::vector<glm::vec3> vertices;
  std::vector<uint32_t> indices;
  for (float z : {24.f, 36.f, 48.f, 60.f}) {
    const auto i = static_cast<uint32_t>(vertices.size());
    vertices.insert(vertices.end(),
                    {
                      {44.f, 28.f, z},
                      {44.f, 68.f, z},
                      {84.f, 68.f, z},
                      {84.f, 28.f, z}
    });
    indices.insert(indices.end(), {i, i + 1, i + 2, i, i + 2, i + 3});
  }
  node.mesh->setVertices(vertices);
  node.mesh->setIndices(indices);
  node.mesh->generateNormals();
  annotation.annotationTree().appendRoot(node);
  ZROI roi;
  roi.newRect(16, QRectF(32, 16, 64, 64));
  roi.newRect(72, QRectF(32, 16, 64, 64));
  annotation.mergeROIToRegion(roi, node.id);
  return pack;
}

void runRegionMeshPassSmoke(RenderBackend backend)
{
  auto app = makeSmokeTestApplicationIfNeeded(backend);
  absl::FlagSaver flags;
  absl::SetFlag(&FLAGS_atlas_default_render_backend, backend);
  QTemporaryDir directory;
  ASSERT_TRUE(directory.isValid());
  ZDoc doc;
  auto& pack = addRegionMeshForTest(doc);
  Z3DRenderingEngine engine(doc);
  engine.init();
  engine.read(json::object{
    {"Compositor", json::object{{"Show Axis Bool", false}, {"Show Background Bool", false}}}
  });
  setOrthographicTestView(engine, -134.f);
  engine.globalParas().transparencyMethod.select(QStringLiteral("Dual Depth Peeling"));
  json::object state;
  engine.write(pack.id(), state);
  ASSERT_TRUE(state.contains("R_7 Opacity Float"));
  Z3DRegionAnnotationFilter* filter = nullptr;
  for (const auto& view : engine.objViews()) {
    if (auto* regions = dynamic_cast<Z3DRegionAnnotationView*>(view.get())) {
      filter = regions->idToFilter().at(pack.id()).get();
    }
  }
  ASSERT_NE(filter, nullptr);
  state["Bound Box StringIntOption"] = "No Bound Box";
  for (const double opacity : {0.5, 0.0, 1.0}) {
    SCOPED_TRACE(opacity);
    state["R_7 Opacity Float"] = opacity;
    engine.read(pack.id(), state);
    const auto path = directory.filePath(QStringLiteral("region.png"));
    ASSERT_TRUE(engine.takeFixedSizeScreenShot(path, 320, 240));
    const QImage image(path);
    ASSERT_EQ(image.size(), QSize(320, 240));
    EXPECT_NEAR(image.pixelColor(160, 120).alpha(), 255. * (1. - std::pow(1. - opacity, 4)), 2.);
    EXPECT_EQ(image.pixelColor(10, 10).alpha(), 0);
    EXPECT_EQ(filter->hasOpaque(MonoEye), opacity == 1.);
    EXPECT_EQ(filter->hasTransparent(MonoEye), opacity > 0. && opacity < 1.);
  }
  state["Bound Box StringIntOption"] = "Bound Box";
  engine.read(pack.id(), state);
  filter->setVisible(false);
  EXPECT_FALSE(filter->isReady(MonoEye));
}

TEST(Z3DGeometryTest, OpenGLRegionMeshUsesParentPass)
{
  if (qEnvironmentVariable("ATLAS_ENABLE_OPENGL_SMOKE_TEST") != QStringLiteral("1")) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_OPENGL_SMOKE_TEST=1 for the OpenGL region mesh smoke";
  }
  runRegionMeshPassSmoke(RenderBackend::OpenGL);
}

TEST(Z3DGeometryTest, VulkanRegionMeshUsesParentPass)
{
  if (!vulkanSmokeEnabled()) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_VULKAN_SMOKE_TEST=1 for the Vulkan region mesh smoke";
  }
  runRegionMeshPassSmoke(RenderBackend::Vulkan);
}

TEST(Z3DGeometryTest, VulkanRegionSelectionClearsEmptyPickingLayers)
{
  if (!vulkanSmokeEnabled()) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_VULKAN_SMOKE_TEST=1 for the region picking smoke";
  }
  auto app = makeSmokeTestApplicationIfNeeded(RenderBackend::Vulkan);
  absl::FlagSaver flags;
  absl::SetFlag(&FLAGS_atlas_default_render_backend, RenderBackend::Vulkan);
  QTemporaryDir directory;
  ASSERT_TRUE(directory.isValid());
  ZDoc doc;
  const auto id = addRegionMeshForTest(doc).id();
  Z3DRenderingEngine engine(doc);
  engine.init();
  setOrthographicTestView(engine, -134.f);
  engine.globalParas().transparencyMethod.select(QStringLiteral("Dual Depth Peeling"));
  auto& picking = engine.globalParas().pickingManager;
  const auto path = directory.filePath(QStringLiteral("region.png"));

  // The annotation emits no geometry picks. Its transform handle is the
  // only pickable object, composited over an empty geometry layer.
  doc.setObjSelected(id, true);
  ASSERT_TRUE(engine.takeFixedSizeScreenShot(path, 320, 240));
  ASSERT_TRUE(picking.hasVulkanTarget());
  EXPECT_NE(picking.objectAtWidgetPos({160, 120}), nullptr);
  EXPECT_LT(picking.depthAtWidgetPos({160, 120}), 1.f);
  EXPECT_EQ(picking.objectAtWidgetPos({10, 10}), nullptr);

  // Without handles, the empty geometry pass writes the target directly.
  doc.setObjSelected(id, false);
  ASSERT_TRUE(engine.takeFixedSizeScreenShot(path, 320, 240));
  EXPECT_EQ(picking.objectAtWidgetPos({160, 120}), nullptr);
  EXPECT_EQ(picking.depthAtWidgetPos({160, 120}), 1.f);
}

TEST(Z3DGeometryTest, OpenGLMeshForwardsTextureCoordinates)
{
  if (qEnvironmentVariable("ATLAS_ENABLE_OPENGL_SMOKE_TEST") != QStringLiteral("1")) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_OPENGL_SMOKE_TEST=1 for the textured mesh smoke";
  }
  auto app = makeSmokeTestApplicationIfNeeded(RenderBackend::OpenGL);
  absl::FlagSaver flags;
  absl::SetFlag(&FLAGS_atlas_default_render_backend, RenderBackend::OpenGL);
  ZDoc doc;
  Z3DRenderingEngine engine(doc);
  engine.init();
  auto& renderer = engine.compositor().rendererBase();
  const glm::uvec2 size(64, 64);
  Z3DCamera camera(RenderBackend::OpenGL);
  camera.setProjectionType(Z3DCamera::ProjectionType::Orthographic);
  camera.setFrustum(glm::radians(90.f), 1.f, 1.f, 3.f);
  renderer.viewState() = Z3DRendererBase::buildViewStateFromCamera(camera);
  renderer.frameState().updateViewportData(size);
  Z3DRenderTarget target(GLint(GL_RGBA8), GLint(GL_DEPTH_COMPONENT24), size);
  ZMesh plane;
  plane.setVertices(std::vector<glm::vec3>{
    {-1, -1, -2},
    {1,  -1, -2},
    {1,  1,  -2},
    {-1, 1,  -2}
  });
  plane.setIndices({0, 1, 2, 0, 2, 3});
  plane.generateNormals();
  plane.setTextureCoordinates(std::vector<float>{0, 1, 1, 0});
  plane.setTextureCoordinates(std::vector<glm::vec2>{
    {0, 0.75f},
    {1, 0.75f},
    {1, 0.75f},
    {0, 0.75f}
  });
  plane.setTextureCoordinates(std::vector<glm::vec3>{
    {0, 0.75f, 0.75f},
    {1, 0.75f, 0.75f},
    {1, 0.75f, 0.75f},
    {0, 0.75f, 0.75f}
  });
  std::vector<ZMesh*> meshes{&plane};
  // Only the last texel is green. Missing any axis reads red on the right.
  const auto check = [&](MeshColorSource source, glm::uvec3 extent) {
    SCOPED_TRACE(extent.x * extent.y * extent.z);
    std::vector<glm::u8vec4> data(extent.x * extent.y * extent.z, glm::u8vec4(255, 0, 0, 255));
    data.back() = {0, 255, 0, 255};
    Z3DTexture
      texture(GLint(GL_RGBA8), extent, GL_RGBA, GL_UNSIGNED_BYTE, data.data(), GLint(GL_NEAREST), GLint(GL_NEAREST));
    Z3DMeshRenderer mesh(renderer);
    mesh.setData(&meshes);
    mesh.setColorSource(source);
    mesh.setTexture(&texture);
    mesh.setNeedLighting(false);
    target.bind();
    // A depth-only first draw can link without any active texture inputs.
    // The next draw must still have the complete mesh vertex layout.
    renderer.setShaderHookType(Z3DRendererBase::ShaderHookType::DualDepthPeelingInit);
    target.clear();
    renderer.render(MonoEye, mesh);
    renderer.setShaderHookType(Z3DRendererBase::ShaderHookType::Normal);
    target.clear();
    renderer.render(MonoEye, mesh);
    target.release();
    const auto left = target.floatColorAtPos({20, 32});
    const auto right = target.floatColorAtPos({44, 32});
    EXPECT_GT(left.r, left.g + 0.5f);
    EXPECT_GT(right.g, right.r + 0.5f);
  };
  check(MeshColorSource::Mesh1DTexture, {2, 1, 1});
  check(MeshColorSource::Mesh2DTexture, {2, 2, 1});
  check(MeshColorSource::Mesh3DTexture, {2, 2, 2});
}

TEST(Z3DGeometryTest, VulkanForwardedGeometrySurvivesRendererAddressReuse)
{
  if (!vulkanSmokeEnabled()) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_VULKAN_SMOKE_TEST=1 for the Vulkan mesh smoke";
  }
  auto app = makeSmokeTestApplicationIfNeeded();
  absl::FlagSaver flags;
  absl::SetFlag(&FLAGS_atlas_default_render_backend, RenderBackend::Vulkan);
  ASSERT_TRUE(setCommandLineOption("atlas_vk_frames_in_flight", "2"));
  ZDoc doc;
  Z3DRenderingEngine engine(doc);
  engine.init();
  auto& renderer = engine.compositor().rendererBase();
  auto* backend = dynamic_cast<Z3DRendererVulkanBackend*>(renderer.backend());
  ASSERT_NE(backend, nullptr);
  Z3DRenderGlobalState::instance().beginNewRenderFrameToken(/*collectPerf=*/false);
  const glm::uvec2 size(64, 64);
  Z3DCamera camera(RenderBackend::Vulkan);
  camera.setProjectionType(Z3DCamera::ProjectionType::Orthographic);
  camera.setFrustum(glm::radians(90.f), 1.f, 1.f, 3.f);
  renderer.viewState() = Z3DRendererBase::buildViewStateFromCamera(camera);
  renderer.frameState().updateViewportData(size);
  Z3DRendererBase source(renderer.parameterState(),
                         renderer.frameState(),
                         renderer.viewState(),
                         renderer.sceneState(),
                         renderer.scratchPool(),
                         RenderBackend::Vulkan);
  // Only observers receive a notice, and one consumer draining its queue
  // must not clear a second consumer's copy.
  auto& device = backend->device();
  auto* origin = dynamic_cast<Z3DRendererVulkanBackend*>(source.backend());
  ASSERT_NE(origin, nullptr);
  device.observeStream(*origin, 1);
  device.observeStream(*backend, 1);
  device.observeStream(*origin, 2);
  origin->requestEvictStream(1);
  origin->requestEvictStream(2);
  origin->requestEvictStream(3);
  EXPECT_EQ(device.takeStreamEvictions(*origin), (std::unordered_set<uint64_t>{1, 2}));
  EXPECT_EQ(device.takeStreamEvictions(*backend), (std::unordered_set<uint64_t>{1}));
  origin->requestEvictStream(1);
  EXPECT_TRUE(device.takeStreamEvictions(*backend).empty());

  auto target = renderer.scratchPool().acquireTempRenderTarget2D(size,
                                                                 ScratchFormat::RGBA8,
                                                                 ScratchFormat::Depth32F,
                                                                 RenderBackend::Vulkan);
  ZVulkanLinearScript script(renderer, *backend, "forwarded_geometry");
  std::unordered_map<void*, size_t> uniformBytes;
  const auto check = [&](auto& primitive, float x) {
    for (int pass = 0; pass < 2; ++pass) {
      SCOPED_TRACE(x);
      SCOPED_TRACE(pass);
      {
        auto group = script.scopedSubmissionGroup();
        script.raster("mesh", {}, [&] {
          renderer.setActiveSurfaceWithLoadStore(target, LoadOp::Clear, StoreOp::Store, LoadOp::Clear, StoreOp::Store);
          source.renderVulkan(MonoEye, primitive);
          for (auto& batch : source.cpuState().batches) {
            renderer.appendBatch(std::move(batch));
          }
          source.resetCPUState();
        });
        script.commands("check_uniform_reuse", {}, [&](Z3DRendererVulkanBackend& active) {
          active.requireCompletionSafePointWaitForActiveSubmission();
          const auto bytes = active.activePersistentUniformHighWatermark();
          EXPECT_GT(bytes, 0u);
          // The initial mesh needs one transform and three materials. All
          // subsequent meshes and lines must fit in those same slices.
          const auto baseline = uniformBytes.try_emplace(active.activeFrameKey(), bytes).first;
          EXPECT_EQ(bytes, baseline->second);
        });
      }
      ASSERT_FALSE(backend->hasInFlightFrames());
      QImage image(size.x, size.y, QImage::Format_RGBA8888);
      target.colorAttachment(0)->downloadData(image.bits(), image.sizeInBytes());
      EXPECT_EQ(image.pixelColor(16, 32).alpha(), x < 0 ? 255 : 0);
      EXPECT_EQ(image.pixelColor(48, 32).alpha(), x < 0 ? 0 : 255);
    }
  };

  // A filter owns the primitive, but the compositor consumes and caches its
  // batches. Reconstruct each renderer in place with different geometry.
  std::optional<Z3DMeshRenderer> mesh;
  std::optional<Z3DLineRenderer> line;
  for (float x : {-0.5f, 0.5f, -0.5f, 0.5f}) {
    ZMesh triangle;
    triangle.setVertices(std::vector<glm::vec3>{
      {x - 0.3f, -0.5f, -2.f},
      {x + 0.3f, -0.5f, -2.f},
      {x,        0.5f,  -2.f}
    });
    triangle.setIndices({0, 1, 2});
    triangle.generateNormals();
    std::vector<ZMesh*> meshes(3, &triangle);
    std::vector<glm::vec4> colors(meshes.size(), glm::vec4(1.f));
    {
      SCOPED_TRACE("mesh");
      mesh.emplace(source).setData(&meshes);
      mesh->setDataColors(&colors);
      mesh->setColorSource(MeshColorSource::CustomColor);
      check(*mesh, x);
      {
        // Leave exactly one new vertex segment free under a strict cap.
        // Heap usage outside the cap must not displace this idle mesh.
        absl::FlagSaver budgetFlags;
        constexpr uint64_t segment = 32u * 1024 * 1024;
        auto& residency = device.residencyManager();
        ASSERT_TRUE(setCommandLineOption("atlas_vk_residency_budget_bytes", std::to_string(8 * segment)));
        const auto used = residency.allocationPressureFor(0).usageBytes;
        ASSERT_TRUE(setCommandLineOption("atlas_vk_residency_budget_bytes", std::to_string(used + segment)));
        ASSERT_FALSE(residency.allocationPressureFor(segment).needsReclaim());
        auto vertices = backend->allocateStaticVB(segment);
        ASSERT_TRUE(vertices);
        EXPECT_EQ(residency.allocationPressureFor(0).usageBytes, used + segment);
        backend->releaseStaticSlice(vertices);
      }
      // Force an idle static-cache eviction with the renderer still alive.
      // Both slots must rebuild without consuming another uniform pair.
      using Manager = ZVulkanResidencyManager;
      const auto reclaimed = device.residencyManager().reclaimMemory({
        .requestClass = Manager::ResourceClass::StaticGeometry,
        .force = true,
        .reason = "uniform_reuse_test",
        .scope = Manager::ReclaimScope::RequestedClassOnly,
      });
      EXPECT_GT(reclaimed.resourcesReleased, 0u);
      check(*mesh, x);
      mesh.reset();
    }

    SCOPED_TRACE("line");
    line.emplace(source).setData(std::vector<glm::vec3>{
      {x, -0.5f, -2.f},
      {x, 0.5f,  -2.f}
    });
    line->setLineWidth(std::vector<float>{4.f});
    check(*line, x);
    line.reset();
  }
  EXPECT_EQ(uniformBytes.size(), 2u);
}

TEST(Z3DGeometryTest, VulkanTiledMeshSwitchesClippingAndReusesUploads)
{
  if (!vulkanSmokeEnabled()) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_VULKAN_SMOKE_TEST=1 for the Vulkan mesh smoke";
  }
  auto app = makeSmokeTestApplicationIfNeeded();
  absl::FlagSaver flags;
  absl::SetFlag(&FLAGS_atlas_default_render_backend, RenderBackend::Vulkan);
  ZDoc doc;
  Z3DRenderingEngine engine(doc);
  engine.init();
  auto& renderer = engine.compositor().rendererBase();
  auto* backend = dynamic_cast<Z3DRendererVulkanBackend*>(renderer.backend());
  ASSERT_NE(backend, nullptr);
  Z3DRenderGlobalState::instance().beginNewRenderFrameToken(/*collectPerf=*/false);
  const glm::uvec2 size(64, 64);
  Z3DCamera camera(RenderBackend::Vulkan);
  camera.setProjectionType(Z3DCamera::ProjectionType::Orthographic);
  const Z3DTileDescriptor tile({128, 64}, {32, 0}, size, 0u);
  camera.setFrustum(glm::radians(90.f), 2.f, 1.f, 3.f);
  camera.setTileFrustum(tile.normalizedLeft(), tile.normalizedRight(), tile.normalizedBottom(), tile.normalizedTop());
  renderer.viewState() = Z3DRendererBase::buildViewStateFromCamera(camera, tile);
  renderer.setCurrentRenderPassIsProgressive(false);
  renderer.frameState().updateViewportData(size);
  auto target = renderer.scratchPool().acquireTempRenderTarget2D(size,
                                                                 ScratchFormat::RGBA8,
                                                                 ScratchFormat::Depth32F,
                                                                 RenderBackend::Vulkan);
  ZMesh mesh;
  mesh.setVertices(std::vector<glm::vec3>{
    {-0.9f, -0.8f, -2.f},
    {0.9f,  -0.8f, -2.f},
    {0.f,   0.8f,  -2.f}
  });
  mesh.setIndices({0, 1, 2});
  mesh.generateNormals();
  std::vector<ZMesh*> meshes{&mesh};
  std::vector<glm::mat4> transforms{glm::mat4(1.f)};
  std::vector<glm::mat3> normals{glm::mat3(1.f)};
  Z3DMeshRenderer primitive(renderer);
  primitive.setData(&meshes);
  primitive.setPerMeshPosTransforms(&transforms, &normals);
  ZVulkanLinearScript script(renderer, *backend, "mesh_clip_switch");
  size_t staged = 0;
  bool deviceLocalUpload = false;
  const auto check = [&](uint32_t count, bool enabled, bool left, bool right, size_t priorMeshBytes = 0) {
    SCOPED_TRACE(count);
    SCOPED_TRACE(enabled);
    {
      auto group = script.scopedSubmissionGroup();
      if (priorMeshBytes > 0) {
        script.commandsInSubmission("prior_uploads", {}, [&](Z3DRendererVulkanBackend& active) {
          active.addMeshBytesStaged(priorMeshBytes);
        });
      }
      script.raster("mesh", {}, [&] {
        renderer.setActiveSurfaceWithLoadStore(target, LoadOp::Clear, StoreOp::Store, LoadOp::Clear, StoreOp::Store);
        renderer.renderVulkan(MonoEye, primitive);
        ASSERT_EQ(renderer.cpuState().batches.size(), 1u);
        auto& planes = renderer.cpuState().batches.front().clipPlanes;
        planes.enabled = enabled;
        planes.planeCount = count;
        planes.planes.fill(glm::vec4(0.f, 0.f, 0.f, 1.f));
        if (count != 0) {
          planes.planes[count - 1] = glm::vec4(count == 1 ? 1.f : -1.f, 0.f, 0.f, 0.f);
        }
      });
      script.commands("check_upload", {}, [&](Z3DRendererVulkanBackend& active) {
        active.requireCompletionSafePointWaitForActiveSubmission();
        const auto probe = active.suballocateUpload(4);
        ASSERT_GE(active.meshBytesStagedThisFrame(), priorMeshBytes);
        const auto meshBytes = active.meshBytesStagedThisFrame() - priorMeshBytes;
        staged += meshBytes;
        deviceLocalUpload = active.uploadPageUseForRange(probe).deviceLocal;
        if (!renderer.currentRenderPassIsProgressive() && deviceLocalUpload) {
          EXPECT_EQ(meshBytes, 0u);
        }
      });
    }
    QImage image(size.x, size.y, QImage::Format_RGBA8888);
    target.colorAttachment(0)->downloadData(image.bits(), image.sizeInBytes());
    EXPECT_EQ(image.pixelColor(24, 32).alpha(), left ? 255 : 0);
    EXPECT_EQ(image.pixelColor(40, 32).alpha(), right ? 255 : 0);
  };
  check(0, true, true, true);
  check(1, true, false, true);
  // The final plane is beyond the hardware clip-distance limit.
  check(kRenderBatchMaxClipPlanes, true, true, false);
  check(kRenderBatchMaxClipPlanes, false, true, true);
  check(0, true, true, true);

  // Keep the vertex and index counts but replace the triangle. A page hit
  // cannot substitute old geometry, even at the very same offsets.
  mesh.setVertices(std::vector<glm::vec3>{
    {-0.8f, -0.8f, -2.f},
    {0.f,   -0.8f, -2.f},
    {-0.4f, 0.8f,  -2.f}
  });
  primitive.setData(&meshes);
  primitive.setPerMeshPosTransforms(&transforms, &normals);
  check(0, true, true, false);
  using Manager = ZVulkanResidencyManager;
  const auto reclaimed = backend->device().residencyManager().reclaimMemory({
    .requestClass = Manager::ResourceClass::TransientUploadPage,
    .force = true,
    .reason = "mesh_upload_test",
    .scope = Manager::ReclaimScope::RequestedClassOnly,
  });
  EXPECT_GT(reclaimed.resourcesReleased, 0u);
  check(0, true, true, false);

  // Simulate earlier meshes exhausting the interactive copy budget without
  // allocating their buffers. With automatic residency, a resized host-only
  // LOD must still finish on the first tile. Strict budgets defer the copy.
  constexpr size_t priorUploads = size_t{512} * 1024 * 1024;
  mesh.setVertices(std::vector<glm::vec3>{
    {0.1f, -0.8f, -2.f},
    {0.8f, -0.8f, -2.f},
    {0.8f, 0.8f,  -2.f},
    {0.1f, 0.8f,  -2.f}
  });
  mesh.setIndices({0, 1, 2, 0, 2, 3});
  mesh.generateNormals();
  primitive.setData(&meshes);
  primitive.setPerMeshPosTransforms(&transforms, &normals);
  const auto beforeResize = staged;
  check(0, true, false, true, priorUploads);
  if (backend->device().residencyManager().strictBudgetActive()) {
    EXPECT_EQ(staged, beforeResize);
    check(0, true, false, true);
  }
  if (!deviceLocalUpload) {
    EXPECT_GT(staged, beforeResize);
  }
  const auto afterResize = staged;
  check(0, true, false, true);
  EXPECT_EQ(staged, afterResize);

  // Progressive regions still promote stable geometry on all devices.
  renderer.setCurrentRenderPassIsProgressive(true);
  check(0, true, false, true);
  check(0, true, false, true);
  EXPECT_GT(staged, 0u);
}

TEST(Z3DGeometryTest, WideLineColorUpdatesPreserveSegmentEndpoints)
{
  if (!vulkanSmokeEnabled()) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_VULKAN_SMOKE_TEST=1 for the wide line smoke";
  }
  auto app = makeSmokeTestApplicationIfNeeded(RenderBackend::Vulkan);
  absl::FlagSaver flags;
  absl::SetFlag(&FLAGS_atlas_default_render_backend, RenderBackend::Vulkan);
  ZDoc doc;
  Z3DRenderingEngine engine(doc);
  engine.init();
  const std::vector<glm::vec3> points{
    {1, 2, 3},
    {4, 5, 6},
    {7, 8, 9}
  };
  const std::vector<glm::vec4> colors{
    {1, 0, 0, 1},
    {0, 1, 0, 1},
    {0, 0, 1, 1}
  };
  for (bool strip : {false, true}) {
    SCOPED_TRACE(strip);
    Z3DLineRenderer lines(engine.compositor().rendererBase());
    lines.setLineStrip(strip);
    lines.setDataColors(colors);
    lines.setData(points);
    std::vector<LineWideVertex> vertices;
    std::vector<uint32_t> indices;
    const size_t count = strip ? 2 : 1;
    for (bool recolor : {false, true}) {
      if (recolor) {
        lines.setDataColors(std::vector<glm::vec4>{colors[2], colors[1], colors[0]});
        lines.setDataPickingColors(colors);
        lines.clearPickingColors();
      }
      lines.buildWideLineGeometry(vertices, indices);
      ASSERT_EQ(vertices.size(), 4 * count);
      ASSERT_EQ(indices.size(), 6 * count);
      constexpr std::array<float, 4> cornerFlags{0.f, 32.f, 2.f, 34.f};
      constexpr std::array<uint32_t, 6> quadIndices{0, 1, 2, 2, 1, 3};
      for (size_t i = 0; i < indices.size(); ++i) {
        EXPECT_EQ(indices[i], 4 * (i / 6) + quadIndices[i % 6]);
      }
      for (size_t i = 0; i < vertices.size(); ++i) {
        EXPECT_EQ(vertices[i].flags, cornerFlags[i % 4]);
        const size_t start = i / 4;
        EXPECT_EQ(vertices[i].p0, points[start]);
        EXPECT_EQ(vertices[i].p1, points[start + 1]);
        EXPECT_EQ(vertices[i].c0, colors[recolor ? 2 - start : start]);
        EXPECT_EQ(vertices[i].c1, colors[recolor ? 1 - start : start + 1]);
      }
    }
  }
}

void runSegmentedWideLinesSmoke(RenderBackend backend)
{
  auto app = makeSmokeTestApplicationIfNeeded(backend);
  absl::FlagSaver flags;
  absl::SetFlag(&FLAGS_atlas_default_render_backend, backend);
  ASSERT_TRUE(setCommandLineOption("atlas_line_preferred_segment_budget_per_segment", "2"));
  ZDoc doc;
  Z3DRenderingEngine engine(doc);
  engine.init();
  auto& renderer = engine.compositor().rendererBase();
  ASSERT_EQ(renderer.activeBackend(), backend);
  const glm::uvec2 size(128, 128);
  Z3DCamera camera(backend);
  camera.setProjectionType(Z3DCamera::ProjectionType::Orthographic);
  camera.setFrustum(glm::radians(90.f), 1.f, 1.f, 3.f);
  renderer.viewState() = Z3DRendererBase::buildViewStateFromCamera(camera);
  renderer.frameState().updateViewportData(size);
  auto target =
    renderer.scratchPool().acquireTempRenderTarget2D(size, ScratchFormat::RGBA8, ScratchFormat::Depth32F, backend);
  QImage image(size.x, size.y, QImage::Format_RGBA8888);
  const std::array<glm::vec4, 3> rgb{
    {{1, 0, 0, 1}, {0, 1, 0, 1}, {0, 0, 1, 1}}
  };
  for (bool strip : {false, true}) {
    SCOPED_TRACE(strip);
    // The third segment starts a new draw at x=80, reusing the strip's previous endpoint.
    std::vector<glm::vec3> points;
    std::vector<glm::vec4> colors, picks;
    for (int i = 0; i < (strip ? 4 : 6); ++i) {
      const int endpoint = strip ? i : (i + 1) / 2;
      points.emplace_back(-0.75f + 0.5f * endpoint, 0.f, -2.f);
      colors.push_back(rgb[endpoint % 3]);
      picks.push_back(rgb[(endpoint + 1) % 3]);
    }
    Z3DLineRenderer lines(renderer);
    lines.setLineStrip(strip);
    lines.setLineWidth(6.f);
    lines.setData(points);
    lines.setDataColors(colors);
    lines.setDataPickingColors(picks);
    const auto draw = [&](bool picking) {
      SCOPED_TRACE(picking);
      Z3DRenderGlobalState::instance().beginNewRenderFrameToken(/*collectPerf=*/false);
      if (backend == RenderBackend::Vulkan) {
        auto* vk = dynamic_cast<Z3DRendererVulkanBackend*>(renderer.backend());
        ASSERT_NE(vk, nullptr);
        ZVulkanLinearScript script(renderer, *vk, "segmented_wide_lines_test");
        {
          auto group = script.scopedSubmissionGroup();
          script.raster("wide_lines", {}, [&] {
            renderer.setActiveSurfaceWithLoadStore(target,
                                                   LoadOp::Clear,
                                                   StoreOp::Store,
                                                   LoadOp::Clear,
                                                   StoreOp::Store);
            if (picking) {
              renderer.renderPickingVulkan(MonoEye, lines);
            } else {
              renderer.renderVulkan(MonoEye, lines);
            }
          });
        }
        script.flushAndWaitForCompletion("wide_lines_readback");
        target.colorAttachment(0)->downloadData(image.bits(), image.sizeInBytes());
      } else {
        auto& gl = target.glRenderTarget();
        gl.bind();
        gl.clear();
        if (picking) {
          renderer.renderPicking(MonoEye, lines);
        } else {
          renderer.render(MonoEye, lines);
        }
        gl.release();
        gl.colorTexture()->downloadTextureToBuffer(GL_RGBA, GL_UNSIGNED_BYTE, image.bits());
      }
    };
    for (bool picking : {true, false, true, false}) {
      SCOPED_TRACE(picking);
      ASSERT_NO_FATAL_FAILURE(draw(picking));
      for (int i = 0; i < 3; ++i) {
        SCOPED_TRACE(i);
        for (int offset : {8, 24}) {
          SCOPED_TRACE(offset);
          const auto pixel = image.pixel(16 + 32 * i + offset, 64);
          const std::array<int, 3> channels{qRed(pixel), qGreen(pixel), qBlue(pixel)};
          EXPECT_EQ(qAlpha(pixel), 255);
          EXPECT_EQ(channels[(i + 2) % 3], 0);
          if (picking) {
            // Both halves of a segment use its first endpoint's picking ID.
            EXPECT_EQ(channels[i], 0);
            EXPECT_EQ(channels[(i + 1) % 3], 255);
          } else {
            const int first = channels[i];
            const int second = channels[(i + 1) % 3];
            EXPECT_GT(std::min(first, second), 0);
            EXPECT_GT(offset == 8 ? first : second, offset == 8 ? second : first);
          }
        }
      }
    }

    // Truncating endpoints also truncates their colors. Restoring the original
    // count before drawing must not revive the last segment's cached colors.
    lines.setData(std::span<const glm::vec3>(points).first(2));
    lines.setData(points);
    for (bool picking : {false, true}) {
      SCOPED_TRACE(picking);
      ASSERT_NO_FATAL_FAILURE(draw(picking));
      const auto pixel = image.pixel(96, 64);
      EXPECT_EQ(qRed(pixel), 0);
      EXPECT_EQ(qGreen(pixel), 0);
      EXPECT_EQ(qBlue(pixel), 0);
      if (!picking) {
        EXPECT_EQ(qAlpha(pixel), 255);
      }
    }
  }
}

TEST(Z3DGeometryTest, VulkanSegmentedWideLinesAndPicking)
{
  if (!vulkanSmokeEnabled()) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_VULKAN_SMOKE_TEST=1 for the wide-line smoke";
  }
  runSegmentedWideLinesSmoke(RenderBackend::Vulkan);
}

TEST(Z3DGeometryTest, OpenGLSegmentedWideLinesAndPicking)
{
  if (qEnvironmentVariable("ATLAS_ENABLE_OPENGL_SMOKE_TEST") != QStringLiteral("1")) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_OPENGL_SMOKE_TEST=1 for the wide-line smoke";
  }
  runSegmentedWideLinesSmoke(RenderBackend::OpenGL);
}

TEST(Z3DGeometryTest, VulkanWideLinesDrawEachSegmentAtItsOwnWidth)
{
  if (!vulkanSmokeEnabled()) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_VULKAN_SMOKE_TEST=1 for the Vulkan wide-line smoke";
  }
  auto app = makeSmokeTestApplicationIfNeeded();
  absl::FlagSaver flags;
  absl::SetFlag(&FLAGS_atlas_default_render_backend, RenderBackend::Vulkan);
  ZDoc doc;
  Z3DRenderingEngine engine(doc);
  engine.init();
  auto& renderer = engine.compositor().rendererBase();
  auto* backend = dynamic_cast<Z3DRendererVulkanBackend*>(renderer.backend());
  ASSERT_NE(backend, nullptr);
  Z3DRenderGlobalState::instance().beginNewRenderFrameToken(/*collectPerf=*/false);

  // Project three vertical segments in one indexed batch to columns 32, 64 and 96.
  const glm::uvec2 size(128, 128);
  Z3DCamera camera(RenderBackend::Vulkan);
  camera.setProjectionType(Z3DCamera::ProjectionType::Orthographic);
  camera.setFrustum(glm::radians(90.f), 1.f, 1.f, 3.f);
  renderer.viewState() = Z3DRendererBase::buildViewStateFromCamera(camera);
  renderer.frameState().updateViewportData(size);
  Z3DLineRenderer lines(renderer);
  lines.setData(std::vector<glm::vec3>{
    {-0.5f, -0.5f, -2.f},
    {-0.5f, 0.5f,  -2.f},
    {0.f,   -0.5f, -2.f},
    {0.f,   0.5f,  -2.f},
    {0.5f,  -0.5f, -2.f},
    {0.5f,  0.5f,  -2.f}
  });
  lines.setLineWidth(std::vector<float>{4.f, 12.f, 20.f});
  auto target = renderer.scratchPool().acquireTempRenderTarget2D(size,
                                                                 ScratchFormat::RGBA8,
                                                                 ScratchFormat::Depth32F,
                                                                 RenderBackend::Vulkan);
  ZVulkanLinearScript script(renderer, *backend, "wide_lines_test");
  {
    auto group = script.scopedSubmissionGroup();
    script.raster("wide_lines", {}, [&] {
      renderer.setActiveSurfaceWithLoadStore(target, LoadOp::Clear, StoreOp::Store, LoadOp::Clear, StoreOp::Store);
      renderer.renderVulkan(MonoEye, lines);
    });
  }
  script.flushAndWaitForCompletion("wide_lines_readback");

  QImage image(size.x, size.y, QImage::Format_RGBA8888);
  target.colorAttachment(0)->downloadData(image.bits(), image.sizeInBytes());
  for (int i = 0; i < 3; ++i) {
    SCOPED_TRACE(i);
    const int x = 32 * (i + 1);
    EXPECT_EQ(image.pixelColor(x, 64).alpha(), 255);
    EXPECT_EQ(image.pixelColor(x + 4, 64).alpha(), i >= 1 ? 255 : 0);
    EXPECT_EQ(image.pixelColor(x + 8, 64).alpha(), i >= 2 ? 255 : 0);
  }
}

TEST(Z3DGeometryTest, VulkanPeelingPreservesFinishedRegions)
{
  if (!vulkanSmokeEnabled()) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_VULKAN_SMOKE_TEST=1 for the Vulkan peeling smoke";
  }
  auto app = makeSmokeTestApplicationIfNeeded(RenderBackend::Vulkan);
  absl::FlagSaver flags;
  absl::SetFlag(&FLAGS_atlas_default_render_backend, RenderBackend::Vulkan);
  QTemporaryDir directory;
  ASSERT_TRUE(directory.isValid());

  // After four peels red is finished, magenta has one depth left and blue
  // still has two pairs. Both corners must contribute to the new bounds.
  std::vector<glm::vec3> vertices;
  std::vector<glm::vec4> colors;
  std::vector<uint32_t> indices;
  auto stack = [&](float x, float y, float radius, int layers, glm::vec4 color) {
    for (int layer = 0; layer < layers; ++layer) {
      const float z = 7.f * (layer + 1);
      const auto i = static_cast<uint32_t>(vertices.size());
      vertices.insert(vertices.end(),
                      {
                        {x - radius, y - radius, z},
                        {x - radius, y + radius, z},
                        {x + radius, y + radius, z},
                        {x + radius, y - radius, z}
      });
      colors.insert(colors.end(), 4, color);
      indices.insert(indices.end(), {i, i + 1, i + 2, i, i + 2, i + 3});
    }
  };
  stack(24.f, 24.f, 17.f, 8, {1.f, 0.f, 0.f, 1.f});
  stack(64.f, 48.f, 8.f, 4, {0.f, 1.f, 0.f, 1.f});
  stack(120.f, 7.f, 10.f, 9, {1.f, 0.f, 1.f, 1.f});
  stack(120.f, 89.f, 10.f, 12, {0.f, 0.f, 1.f, 1.f});
  ZMesh mesh;
  mesh.setVertices(vertices);
  mesh.setColors(colors);
  mesh.setIndices(indices);
  mesh.generateNormals();
  ZDoc doc;
  const auto id = doc.meshDoc().addMeshFromExternalSource(mesh, QStringLiteral("stacks"), {}, json::object{});
  Z3DRenderingEngine engine(doc);
  engine.init();
  engine.read(json::object{
    {"Compositor", json::object{{"Show Axis Bool", false}, {"Show Background Bool", false}}}
  });
  constexpr double opacity = 0.2;
  json::object state;
  engine.write(id, state);
  state["Color Mode StringIntOption"] = "Mesh Color";
  state["Bound Box StringIntOption"] = "No Bound Box";
  state["Opacity Float"] = opacity;
  engine.read(id, state);
  setOrthographicTestView(engine, -134.f);
  engine.setOutputSize({321, 241});
  engine.globalParas().setDevicePixelRatio(1.f);
  engine.globalParas().fogMode.select(QStringLiteral("None"));
  engine.globalParas().transparencyMethod.select(QStringLiteral("Dual Depth Peeling"));

  // The unchunked reference draws every pass directly over the full frame.
  // Peel five must add the next blue pair without losing the completed red
  // stack. Peel six finishes blue and peel seven must preserve its result.
  const bool allowIndirect = absl::GetFlag(FLAGS_atlas_vk_ddp_indirect_count);
  const auto path = directory.filePath(QStringLiteral("stacks.png"));
  const auto alpha = [](int count) {
    return 255. * (1. - std::pow(1. - opacity, count));
  };
  for (int peels : {5, 6, 7}) {
    SCOPED_TRACE(peels);
    absl::SetFlag(&FLAGS_atlas_ddp_max_passes, peels + 1);
    QImage reference;
    for (int chunk : {0, 1, 2, 3, 4}) {
      SCOPED_TRACE(chunk);
      absl::SetFlag(&FLAGS_atlas_vk_ddp_cpu_chunk_passes, chunk);
      absl::SetFlag(&FLAGS_atlas_vk_ddp_indirect_count, chunk != 0 && allowIndirect);
      engine.compositor().invalidateResult();
      ASSERT_TRUE(engine.takeFixedSizeScreenShot(path, 321, 241));
      const QImage image(path);
      ASSERT_EQ(image.size(), QSize(321, 241));
      if (chunk == 0) {
        reference = image;
        EXPECT_NEAR(image.pixelColor(61, 61).alpha(), alpha(8), 2.);
        EXPECT_NEAR(image.pixelColor(160, 120).alpha(), alpha(4), 2.);
        EXPECT_NEAR(image.pixelColor(315, 10).alpha(), alpha(9), 2.);
        EXPECT_NEAR(image.pixelColor(315, 230).alpha(), alpha(std::min(2 * peels, 12)), 2.);
      } else {
        EXPECT_EQ(image, reference);
      }
    }
  }
}

void runSquaredExponentialFogSmoke(RenderBackend backend)
{
  auto ownedApplication = makeSmokeTestApplicationIfNeeded(backend);
  absl::FlagSaver flagSaver;
  absl::SetFlag(&FLAGS_atlas_default_render_backend, backend);
  QTemporaryDir directory;
  ASSERT_TRUE(directory.isValid());
  ZDoc doc;
  ZMesh plane;
  plane.setVertices(std::vector<glm::vec3>{
    {0,   48, 48},
    {128, 48, 48},
    {128, 96, 48},
    {0,   96, 48}
  });
  plane.setIndices({2, 1, 0, 3, 2, 0});
  plane.generateNormals();
  const size_t id = doc.meshDoc().addMeshFromExternalSource(plane, QStringLiteral("plane"), {}, json::object{});
  ASSERT_NE(id, 0u);
  Z3DRenderingEngine engine(doc);
  engine.init();
  auto& parameters = engine.globalParas();
  ASSERT_EQ(static_cast<RenderBackend>(parameters.renderBackend.associatedData()), backend);
  json::object state;
  engine.write(id, state);
  state["Color Mode StringIntOption"] = "Single Color";
  state["Mesh Color Vec4"] = json::array{1., 0., 0., 1.};
  state["Bound Box StringIntOption"] = "No Bound Box";
  engine.read(id, state);
  setOrthographicTestView(engine, -134.f);
  parameters.transparencyMethod.select(QStringLiteral("Weighted Average"));
  parameters.fogMode.select(QStringLiteral("None"));
  parameters.fogTopColor.set({0.f, 0.f, 1.f});
  parameters.fogBottomColor.set({0.f, 1.f, 0.f});
  constexpr float density = 0.006f;
  parameters.fogDensity.set(density);
  if (backend == RenderBackend::Vulkan) {
    // Glow draws the plane in the overlay. With no bounding box, the first
    // weighted-average pass has no draws and must leave an empty scene for glow.
    engine.read(json::object{
      {"Compositor", json::object{{"Show Axis Bool", false}, {"Show Background Bool", false}}}
    });
    state["Glow Bool"] = true;
    state["Glow Blur Radius Int"] = 10;
    engine.read(id, state);
    const QString glowPath = directory.filePath(QStringLiteral("glow.png"));
    ASSERT_TRUE(engine.takeFixedSizeScreenShot(glowPath, 320, 240));
    const QImage glow(glowPath);
    ASSERT_EQ(glow.size(), QSize(320, 240));
    // The plane starts at y=120. Only the halo reaches just above its edge.
    EXPECT_GT(glow.pixelColor(200, 117).alpha(), 0);
    EXPECT_EQ(glow.pixelColor(200, 90).alpha(), 0);
    // The plane extends past the bottom of the image. The glow blur must
    // see that geometry in the tile guard, including across an inner seam.
    ASSERT_TRUE(engine.takeFixedSizeScreenShot(glowPath, 320, 240, Z3DScreenShotType::MonoView, 100, 16));
    const QImage tiledGlow(glowPath);
    ASSERT_EQ(tiledGlow.size(), glow.size());
    for (int x : {99, 100, 199, 200}) {
      EXPECT_NEAR(tiledGlow.pixelColor(x, 239).alpha(), glow.pixelColor(x, 239).alpha(), 1);
      EXPECT_NEAR(tiledGlow.pixelColor(x, 117).alpha(), glow.pixelColor(x, 117).alpha(), 1);
    }
    state["Glow Bool"] = false;
    engine.read(id, state);
  }
  const QString output = directory.filePath(QStringLiteral("plane.png"));
  ASSERT_TRUE(engine.takeFixedSizeScreenShot(output, 320, 240));
  const QImage clear(output);
  ASSERT_EQ(clear.size(), QSize(320, 240));
  parameters.fogMode.select(QStringLiteral("Squared Exponential"));
  ASSERT_TRUE(engine.takeFixedSizeScreenShot(output, 320, 240));
  const QImage fogged(output);
  ASSERT_EQ(fogged.size(), clear.size());

  // The plane is 182 units from the eye. Use the measured lit color so
  // the assertion isolates fog attenuation and the vertical color gradient.
  const float opticalDepth = density * (48.f + 134.f);
  const float transmission = std::exp(-opticalDepth * opticalDepth);
  for (int y : {150, 205}) {
    SCOPED_TRACE(y);
    const auto before = clear.pixelColor(200, y);
    ASSERT_GT(before.red(), before.green() + 40);
    const auto after = fogged.pixelColor(200, y);
    const float bottom = (y + 0.5f) / clear.height();
    const float fog = 255.f * (1.f - transmission);
    EXPECT_NEAR(after.red(), before.red() * transmission, 3);
    EXPECT_NEAR(after.green(), before.green() * transmission + fog * bottom, 3);
    EXPECT_NEAR(after.blue(), before.blue() * transmission + fog * (1.f - bottom), 3);
  }
  ASSERT_TRUE(engine.takeFixedSizeScreenShot(output, 320, 240, Z3DScreenShotType::MonoView, 100, 16));
  const QImage tiled(output);
  ASSERT_EQ(tiled.size(), fogged.size());
  for (int y : {150, 199, 200, 205, 221}) {
    const auto actual = tiled.pixelColor(200, y);
    const auto expected = fogged.pixelColor(200, y);
    EXPECT_NEAR(actual.green(), expected.green(), 1) << y;
    EXPECT_NEAR(actual.blue(), expected.blue(), 1) << y;
  }
  // On this flat plane the gradient must also survive a deferred SSAA resolve.
  parameters.geometriesAAMode.select(QStringLiteral("2x2"));
  for (int tile : {320, 100}) {
    ASSERT_TRUE(engine.takeFixedSizeScreenShot(output, 320, 240, Z3DScreenShotType::MonoView, tile, 16));
    const QImage supersampled(output);
    ASSERT_EQ(supersampled.size(), fogged.size());
    for (int y : {150, 199, 200, 205, 221}) {
      const auto actual = supersampled.pixelColor(200, y);
      const auto expected = fogged.pixelColor(200, y);
      EXPECT_NEAR(actual.green(), expected.green(), 1) << y;
      EXPECT_NEAR(actual.blue(), expected.blue(), 1) << y;
    }
  }
}

TEST(Z3DImageDepthTest, OpenGLSquaredExponentialFogGradient)
{
  if (qEnvironmentVariable("ATLAS_ENABLE_OPENGL_SMOKE_TEST") != QStringLiteral("1")) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_OPENGL_SMOKE_TEST=1 to run the fog smoke";
  }
  runSquaredExponentialFogSmoke(RenderBackend::OpenGL);
}

TEST(ZVulkanImageDepthTest, SquaredExponentialFogGradient)
{
  if (!vulkanSmokeEnabled()) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_VULKAN_SMOKE_TEST=1 to run the fog smoke";
  }
  runSquaredExponentialFogSmoke(RenderBackend::Vulkan);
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
    for (const auto& mode : {QStringLiteral("Weighted Average"),
                             QStringLiteral("Weighted Blended"),
                             QStringLiteral("Per-Pixel Fragment List (PPLL Exact)")}) {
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

void runSwcOverMipSmoke(RenderBackend backend)
{
  auto app = makeSmokeTestApplicationIfNeeded(backend);
  absl::FlagSaver flags;
  absl::SetFlag(&FLAGS_atlas_default_render_backend, backend);
  QTemporaryDir directory;
  ASSERT_TRUE(directory.isValid());
  const auto source = directory.filePath(QStringLiteral("slab.tif"));
  ZImg volume(ZImgInfo(128, 96, 96));
  volume.fill(0);
  std::fill_n(volume.data<uint8_t>(0, 0, 46), 128 * 96 * 5, 180);
  volume.save(source, FileFormat::Tiff);
  ZDoc doc;
  QString error;
  const auto imageId = doc.imgDoc().loadFile(source, error);
  ASSERT_NE(imageId, 0u) << error.toStdString();
  doc.imgDoc().setImgChannelColor(imageId, 0, col4(255, 255, 255));

  // Looking along +Z, the left node precedes the MIP and the right one is behind it.
  const std::array nodes{glm::vec3(30.f, 48.f, 20.f), glm::vec3(98.f, 48.f, 76.f)};
  std::array<size_t, 2> ids{};
  for (size_t i = 0; i < nodes.size(); ++i) {
    ZSwc swc;
    swc.appendRoot(SwcNode(1, 3, nodes[i].x, nodes[i].y, nodes[i].z, 9., -1));
    ids[i] = doc.swcDoc().addSwcFromMemory(std::move(swc), QStringLiteral("node%1.swc").arg(i));
  }
  Z3DRenderingEngine engine(doc);
  engine.init();
  engine.setOutputSize(glm::uvec2(320, 240));
  engine.globalParas().geometriesAAMode.select(QStringLiteral("None"));
  engine.globalParas().transparencyMethod.select(backend == RenderBackend::Vulkan
                                                   ? QStringLiteral("Per-Pixel Fragment List (PPLL Exact)")
                                                   : QStringLiteral("Dual Depth Peeling"));
  json::object state;
  engine.write(imageId, state);
  state["Compositing StringIntOption"] = "MIP Opaque";
  state["Channel 1 Display Range DoubleSpan"] = json::array{0.0, 255.0};
  state["Bound Box StringIntOption"] = "No Bound Box";
  engine.read(imageId, state);
  for (size_t i = 0; i < ids.size(); ++i) {
    state.clear();
    engine.write(ids[i], state);
    state["Rendering Mode StringIntOption"] = "Normal";
    state["Bound Box StringIntOption"] = "No Bound Box";
    state["Color Mode StringIntOption"] = "Single Color";
    state["Color Vec4"] = i == 0 ? json::array{1., 0., 0., 1.} : json::array{0., 1., 0., 1.};
    engine.read(ids[i], state);
  }
  engine.camera().setCamera({64.f, 48.f, -160.f}, {64.f, 48.f, 48.f}, {0.f, -1.f, 0.f});
  const auto output = directory.filePath(QStringLiteral("composite.png"));
  for (bool onTop : {false, true}) {
    SCOPED_TRACE(onTop);
    state["Stay On Top Bool"] = onTop;
    engine.read(ids[1], state);
    for (int tile : {320, 100}) {
      SCOPED_TRACE(tile);
      ASSERT_TRUE(engine.takeFixedSizeScreenShot(output, 320, 240, Z3DScreenShotType::MonoView, tile, 4));
      const QImage image(output);
      ASSERT_EQ(image.size(), QSize(320, 240));
      const auto colorAt = [&](const glm::vec3& node) {
        const auto p = engine.camera().get().worldToScreen(node, {0, 0, 320, 240});
        return image.pixelColor(static_cast<int>(p.x), 239 - static_cast<int>(p.y));
      };
      const auto front = colorAt(nodes[0]);
      const auto rear = colorAt(nodes[1]);
      EXPECT_GT(front.red(), front.green() + 40);
      if (onTop) {
        EXPECT_GT(rear.green(), rear.red() + 40);
      } else {
        EXPECT_NEAR(rear.red(), 180, 2);
        EXPECT_NEAR(rear.green(), 180, 2);
      }
    }
  }
}

TEST(Z3DGeometryTest, OpenGLSwcOverMipRespectsStayOnTop)
{
  if (qEnvironmentVariable("ATLAS_ENABLE_OPENGL_SMOKE_TEST") != QStringLiteral("1")) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_OPENGL_SMOKE_TEST=1 to run the SWC overlay smoke";
  }
  runSwcOverMipSmoke(RenderBackend::OpenGL);
}

TEST(Z3DGeometryTest, VulkanSwcOverMipRespectsStayOnTop)
{
  if (!vulkanSmokeEnabled()) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_VULKAN_SMOKE_TEST=1 to run the SWC overlay smoke";
  }
  runSwcOverMipSmoke(RenderBackend::Vulkan);
}

void checkSwcColorDuringPagedRefinement(RenderBackend backend)
{
  auto app = makeSmokeTestApplicationIfNeeded(backend);
  absl::FlagSaver flags;
  absl::SetFlag(&FLAGS_atlas_default_render_backend, backend);
  ASSERT_TRUE(setCommandLineOption("atlas_vk_residency_budget_bytes", "0"));
  ASSERT_TRUE(setCommandLineOption("atlas_image_block_size", "64"));
  ASSERT_TRUE(setCommandLineOption("atlas_3d_preview_max_dimension", "512"));
  QTemporaryDir directory;
  ASSERT_TRUE(directory.isValid());
  const auto path = directory.filePath(QStringLiteral("stripes.nim"));
  // Force paging with a long, thin volume. The preview averages the fine stripes.
  ZImg volume(ZImgInfo(2049, 16, 16));
  volume.fill(32);
  for (size_t y = 0; y < volume.height(); ++y) {
    auto* row = volume.data<uint8_t>(0, y, 8);
    for (size_t x = 0; x < volume.width(); x += 2) {
      row[x] = 240;
    }
  }
  volume.save(path, FileFormat::HDF5Img);

  QImage reference;
  for (bool edit : {false, true}) {
    SCOPED_TRACE(edit);
    ZDoc doc;
    QString error;
    const auto imageId = doc.imgDoc().loadFile(path, error);
    ASSERT_NE(imageId, 0u) << error.toStdString();
    doc.imgDoc().setImgChannelColor(imageId, 0, col4(0, 255, 0));
    ZSwc swc;
    swc.appendRoot(SwcNode(1, 3, 30., 8., -5., 2., -1));
    const auto swcId = doc.swcDoc().addSwcFromMemory(std::move(swc), QStringLiteral("foreground.swc"));
    Z3DRenderingEngine engine(doc);
    engine.init();
    ASSERT_EQ(static_cast<RenderBackend>(engine.globalParas().renderBackend.associatedData()), backend);
    engine.compositor().setReadbackCompletionPolicy(ReadbackCompletionPolicy::WaitForCompletion);
    engine.setOutputSize(glm::uvec2(64u));
    engine.globalParas().geometriesAAMode.select(QStringLiteral("None"));
    engine.globalParas().transparencyMethod.select(backend == RenderBackend::Vulkan
                                                     ? QStringLiteral("Per-Pixel Fragment List (PPLL Exact)")
                                                     : QStringLiteral("Dual Depth Peeling"));
    json::object state;
    engine.write(imageId, state);
    state["Full Resolution Rendering Bool"] = true;
    state["Compositing StringIntOption"] = "Maximum Intensity Projection";
    state["Channel 1 Display Range DoubleSpan"] = json::array{0., 255.};
    state["Bound Box StringIntOption"] = "No Bound Box";
    engine.read(imageId, state);
    state.clear();
    engine.write(swcId, state);
    state["Rendering Mode StringIntOption"] = "Normal";
    state["Bound Box StringIntOption"] = "No Bound Box";
    state["Color Mode StringIntOption"] = "Single Color";
    const json::array blue{0., 0., 1., 1.};
    state["Color Vec4"] = edit ? json::array{1., 0., 0., 1.} : blue;
    engine.read(swcId, state);
    // Complete the initial view before testing reuse at a new camera pose.
    engine.camera().setCamera({90.f, 8.f, -72.f}, {90.f, 8.f, 8.f}, {0.f, -1.f, 0.f});
    engine.camera().setFrustum(glm::radians(10.f), 1.f, 1.f, 1000.f);

    QSignalSpy errors(&engine, &Z3DRenderingEngine::renderingError);
    engine.render();
    ASSERT_TRUE(errors.isEmpty());
    engine.camera().setCamera({30.f, 8.f, -72.f}, {30.f, 8.f, 8.f}, {0.f, -1.f, 0.f});
    QSignalSpy progress(&engine, &Z3DRenderingEngine::progressChanged);
    engine.renderFast();
    ASSERT_FALSE(progress.isEmpty());
    ASSERT_LT(progress.last().at(0).toInt(), 100);
    QImage preview, finalFrame;
    ASSERT_NO_FATAL_FAILURE(copyReadyFrame(engine, backend, preview));
    // Outside the foreground node, cleared opaque depth must let the green volume through.
    EXPECT_GT(qGreen(preview.pixel(8, 32)), qRed(preview.pixel(8, 32)));
    if (edit) {
      ASSERT_GT(qRed(preview.pixel(32, 32)), qBlue(preview.pixel(32, 32)));
      // Reading the whole view would also invalidate the transform.
      const auto parameters = engine.parametersOfViewSetting(swcId);
      const auto color = std::ranges::find(parameters, QStringLiteral("Color Vec4"), &ZParameter::jsonKey);
      ASSERT_NE(color, parameters.end());
      state["Color Vec4"] = blue;
      (*color)->read(state);
    }
    progress.clear();
    engine.render();
    ASSERT_TRUE(errors.isEmpty());
    ASSERT_GE(progress.size(), 2);
    ASSERT_EQ(progress.at(progress.size() - 2).at(0).toInt(), 100);
    ASSERT_NO_FATAL_FAILURE(copyReadyFrame(engine, backend, finalFrame));
    EXPECT_GT(qBlue(finalFrame.pixel(32, 32)), qRed(finalFrame.pixel(32, 32)));
    EXPECT_GT(qGreen(finalFrame.pixel(8, 32)), qRed(finalFrame.pixel(8, 32)));
    if (edit) {
      EXPECT_EQ(finalFrame, reference);
    } else {
      // Require genuine refinement outside the foreground node.
      EXPECT_NE(finalFrame.copy(0, 0, 16, 64), preview.copy(0, 0, 16, 64));
      reference = finalFrame;
    }
  }
}

TEST(Z3DGeometryTest, OpenGLSwcColorDuringPagedRefinement)
{
  if (qEnvironmentVariable("ATLAS_ENABLE_OPENGL_SMOKE_TEST") != QStringLiteral("1")) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_OPENGL_SMOKE_TEST=1 to test SWC edits during refinement";
  }
  checkSwcColorDuringPagedRefinement(RenderBackend::OpenGL);
}

TEST(Z3DGeometryTest, VulkanSwcColorDuringPagedRefinement)
{
  if (!vulkanSmokeEnabled()) {
    GTEST_SKIP() << "Set ATLAS_ENABLE_VULKAN_SMOKE_TEST=1 to test SWC edits during refinement";
  }
  checkSwcColorDuringPagedRefinement(RenderBackend::Vulkan);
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

  // Each stereo tile must wait for both eye publications, including when
  // the two readbacks retire in separate polls.
  auto captureStereo = [&](const QString& name) {
    const QString path = outputDirectory.filePath(name);
    EXPECT_TRUE(canonical->takeFixedSizeScreenShot(path,
                                                   kReferenceWidth,
                                                   kReferenceHeight,
                                                   Z3DScreenShotType::FullSideBySideStereoView,
                                                   kTileExtent,
                                                   kGuardPixels));
    return QImage(path);
  };
  QImage stereoReference;
  if (execution == WorkerExecution::SameAdapterBatch) {
    stereoReference = captureStereo(QStringLiteral("canonical_stereo.png"));
    ASSERT_EQ(stereoReference.size(), QSize(2 * kReferenceWidth, kReferenceHeight));
    ASSERT_NE(stereoReference.copy(0, 0, kReferenceWidth, kReferenceHeight),
              stereoReference.copy(kReferenceWidth, 0, kReferenceWidth, kReferenceHeight));
  }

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
    EXPECT_EQ(captureStereo(QStringLiteral("worker_stereo.png")), stereoReference);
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
