#pragma once

#include "z3dswcnodepick.h"
#include "z3dglobalparameters.h"
#include "z3dcontext.h"
#include "z3drenderedtile.h"
#include "z3drenderglobalstate.h"
#include "z3dtiledescriptor.h"
#include "zviewsettinginterface.h"
#include "zvulkandevicesupport.h"
#include "zbbox.h"
#include "zbenchtimer.h"
#include <folly/CancellationToken.h>
#include <QDir>
#include <QObject>
#include <QEvent>
#include <QPoint>
#include <QPointer>
#include <boost/unordered/unordered_flat_set.hpp>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

class QOffscreenSurface;
class QTimer;
class QString;

namespace nim {

enum class ReadbackCompletionPolicy : uint8_t;

class Z3DFilter;
class Z3DGpuInfo;
class Z3DBoundedFilter;
class Z3DImgFilter;
class Z3DMeshFilter;
class Z3DCanvas;

class ZDoc;
struct ZSceneView3D;

class Z3DObjView;

class Z3DCompositor;

class Z3DCanvasEventListener;

class ZAnimation;

class Z3DScratchResourcePool;
class ZVulkanContext;
class ZVulkanDevice;
class ZQtExecutor;
struct ScreenSpaceSufficiencyAudit;

class Z3DRenderingEngine
  : public QObject
  , public ZViewSettingInterface
{
  Q_OBJECT

public:
  explicit Z3DRenderingEngine(ZDoc& doc, QObject* parent = nullptr);

  // Return the exact compatible adapters visible to the canonical Vulkan
  // context. Worker engines re-enumerate and verify both index and UUID.
  [[nodiscard]] std::vector<ZVulkanDeviceSupport::DeviceSelection> compatibleVulkanTileWorkerSelections() const;

  // Return the exact adapter used by this initialized Vulkan engine.
  [[nodiscard]] ZVulkanDeviceSupport::DeviceSelection activeVulkanDeviceSelection() const;

  // Install the device set used by fixed-region interaction and tiled
  // fixed-size capture. An active set cannot be replaced.
  // The canonical engine participates when its adapter is present in the set.
  void configureVulkanTileWorkers(std::span<const ZVulkanDeviceSupport::DeviceSelection> selections);

  // Resolve preference-sorted device indices at the user-input boundary and
  // install the exact compatible device set. Empty input leaves an
  // unconfigured engine on the direct path.
  [[nodiscard]] bool configureVulkanTileWorkersFromPreferenceIndices(std::span<const std::string> indices,
                                                                     QString& error);

  ~Z3DRenderingEngine() override;

  [[nodiscard]] const ZDoc& doc() const;

  [[nodiscard]] bool permitsDocumentMutationFrom3DView() const noexcept;

  void checkCanonicalDocumentMutation() const;

  std::shared_ptr<ZWidgetsGroup> viewSettingWidgetsGroupOf(size_t id) override;

  Z3DCameraParameter& camera()
  {
    return m_globalParas->camera;
  }

  [[nodiscard]] const Z3DCameraParameter& camera() const
  {
    return m_globalParas->camera;
  }

  Z3DCompositor& compositor()
  {
    return *m_compositor;
  }

  Z3DGlobalParameters& globalParas()
  {
    return *m_globalParas;
  }

  QWidget* globalParasWidget();

  QWidget* backgroundWidget();

  QWidget* axisWidget();

  void updateBoundBox();

  void read(size_t id, const json::object& json);

  void write(size_t id, json::object& json) const;

  void read(const json::object& json);

  void write(json::object& json) const;

  // Returns false on rendering or save failure and on cancellation, even if a previous file exists.
  bool takeFixedSizeScreenShot(const QString& filename,
                               int width,
                               int height,
                               Z3DScreenShotType sst = Z3DScreenShotType::MonoView,
                               int tileSize = 0,
                               int tileBorder = 0);

  void takeScreenShot(const QString& filename, Z3DScreenShotType sst);

  // Benchmark-only helper: export the scalar MIP field before transfer-function mapping
  // for a rendered image object.
  [[nodiscard]] bool saveRawMIPImageForObject(size_t id, const QString& path, std::string& error);
  [[nodiscard]] bool
  screenSpaceSufficiencyAuditForObject(size_t id, ScreenSpaceSufficiencyAudit& audit, std::string& error);

  // Apply a complete set of animation tracks synchronously on the engine thread.
  void applyAnimationFrame(const std::function<void()>& applyTracks);

  void export3DAnimation(const ZAnimation* animation,
                         const QString& fn,
                         int framePerSecond,
                         int startFrame,
                         int endFrame,
                         std::optional<glm::ivec2> customSize,
                         bool overwriteFileIfExist = true,
                         Z3DScreenShotType sst = Z3DScreenShotType::MonoView,
                         const QString* imageOuputFolder = nullptr,
                         bool skipVideoCompression = false,
                         int tileSize = 0,
                         int tileBorder = 0);

  const std::vector<std::unique_ptr<Z3DObjView>>& objViews() const
  {
    return m_3dObjViews;
  }

  [[nodiscard]] ZBBox<glm::dvec3> boundBoxOfObjs(const std::vector<size_t>& ids) const;

  [[nodiscard]] ZBBox<glm::dvec3> boundBoxOfObjsAfterClipping(const std::vector<size_t>& ids) const;

  void cameraFocusesOn(double x, double y, double z, double radius = 64)
  {
    m_globalParas->cameraFocusesOn(x, y, z, radius);
  }

  void cameraFocusesOn(const ZBBox<glm::dvec3>& bound, double minRadius = 64)
  {
    m_globalParas->cameraFocusesOn(bound, minRadius);
  }

  void cameraPointsTo(double x, double y, double z)
  {
    m_globalParas->cameraPointsTo(x, y, z);
  }

  void cameraPointsTo(const ZBBox<glm::dvec3>& bound)
  {
    m_globalParas->cameraPointsTo(bound);
  }

  void flipView(); // Look from the oppsite side

  void setXZView();

  void setYZView();

  // Exports with backend-specific worker assignments or reports cannot switch APIs.
  enum class BackendFallback
  {
    Allow,
    Forbid
  };
  void init(BackendFallback fallback = BackendFallback::Allow);

  void initAndAttachToCanvas(Z3DCanvas* canvas,
                             size_t physicalWidth,
                             size_t physicalHeight,
                             size_t logicalWidth,
                             size_t logicalHeight,
                             qreal devicePixelRatio);

  void detachCanvas();

  // Seed-trace UI state is owned by ZDoc/Trace Settings on the UI thread. The
  // rendering engine keeps a small snapshot so Z3DImgFilter can decide whether
  // to emit trace-menu requests without reading UI-thread state directly.
  void setSeedTraceUiState(bool enabled, bool inProgress, std::optional<size_t> sourceImgObjId);
  void setSeedTraceUiState(bool enabled, bool inProgress, std::optional<size_t> sourceImgObjId, size_t sourceChannel);

  [[nodiscard]] bool seedTraceToolEnabled() const
  {
    return m_seedTraceToolEnabled;
  }

  [[nodiscard]] bool seedTraceInProgress() const
  {
    return m_seedTraceInProgress;
  }

  [[nodiscard]] std::optional<size_t> seedTraceSourceImgObjId() const
  {
    return m_seedTraceSourceImgObjId;
  }

  [[nodiscard]] size_t seedTraceSourceChannel() const
  {
    return m_seedTraceSourceChannel;
  }

  glm::uvec2 outputSize() const;

  void setOutputSize(const glm::uvec2& size);

  void zoomIn();

  void zoomOut();

  void resetCamera(); // set up camera based on visible objects in scene, original position

  void addEventListenerToBack(Z3DCanvasEventListener& e)
  {
    m_listeners.push_back(&e);
  }

  void addEventListenerToFront(Z3DCanvasEventListener& e)
  {
    m_listeners.insert(m_listeners.begin(), &e);
  }

  void removeEventListener(Z3DCanvasEventListener& e)
  {
    std::erase(m_listeners, &e);
  }

  void clearEventListeners()
  {
    m_listeners.clear();
  }

  void renderFast(bool stereo = false);

  void render(bool stereo = false);

  [[nodiscard]] Z3DLocalColorBuffer* monoReadyLocalBuffer() const;

  [[nodiscard]] Z3DLocalColorBuffer* leftReadyLocalBuffer() const;

  [[nodiscard]] Z3DLocalColorBuffer* rightReadyLocalBuffer() const;

  std::mutex& targetSwitchMutex()
  {
    return m_globalParas->targetSwitchMutex;
  }

  [[nodiscard]] bool hasNewRenderingFlag() const
  {
    return m_globalParas->hasNewRendering.load();
  }

  void clearNewRenderingFlag()
  {
    m_globalParas->hasNewRendering = false;
  }

  // Debug helpers to directly save compositor outputs (bypass local buffer)
  void saveCurrentFrameColor(const QString& filename, Z3DEye eye = MonoEye);
  void saveCurrentFrameDepth(const QString& filename, Z3DEye eye = MonoEye);

  void cancelActiveRender();
  void cancelCapture();
  void cancelLongRendering();
  void cancelForCanvasMotion();
  void cancelSupersededCanvasPreview();

  // Teardown helper: drain Vulkan frame-executor fences and execute any
  // fence-gated completion callbacks. This is intended to be invoked on the
  // rendering thread prior to shutting it down (e.g., when closing a 3D window),
  // so coroutines that await fence completion can finish deterministically.
  void drainVulkanFrameExecutorForTeardown();

  void reportRenderingError(const QString& error) const
  {
    Q_EMIT renderingError(error);
  }

  void reportRenderingError(const std::string& error) const
  {
    Q_EMIT renderingError(QString::fromStdString(error));
  }

  void reportRenderingError(const char* error) const
  {
    Q_EMIT renderingError(QString(error));
  }

  void reportCancelError() const
  {
    Q_EMIT renderingError("cancelled");
  }

  // Render-thread executor: a folly::Executor that schedules work onto the
  // engine thread via QMetaObject::invokeMethod. Intended for Vulkan/GL
  // continuations that must run on the rendering thread.
  [[nodiscard]] ZQtExecutor& renderThreadExecutor();
  [[nodiscard]] const ZQtExecutor& renderThreadExecutor() const;

  // Rebuild the filter pipeline used for rendering based on the current
  // object views and compositor connections.
  void updatePipeline();

  // Scene apply helpers (run on engine thread)
  [[nodiscard]] bool applyScene3D(std::vector<ZSceneView3D> views);

  void applyView3DForId(size_t id, json::object json);

  // Return parameter list for a view-setting group without exposing the group itself
  std::vector<ZParameter*> parametersOfViewSetting(size_t id);

Q_SIGNALS:
  void objViewReady(size_t id);

  void sceneParaUpdated();

  void renderingFinished();

  void renderingError(const QString& error) const;

  // Interactive degradation is nonfatal. Capture failures use renderingError.
  void renderingWarning(const QString& warning) const;

  void progressChanged(int v);

  void videoEncoderFinished();

  void initialized();

  void canvasInitializationFailed(const QString& error);

  void backendChanged();

  // Emitted when a view setting widgets group changes (any id)
  void viewSettingWidgetsGroupChanged(size_t id);

  // Emitted on the UI thread to show the seed-trace context menu for 3D tracing.
  void showSeedTraceContextMenu(QPoint globalPos, size_t imgObjId, size_t sc, float x, float y, float z);

  // Emitted on the UI thread when a background click resolves to a 3D voxel position in the source image.
  // This mirrors neuTube's `pointInVolumeLeftClicked` hook and is used to drive 3D SWC edit modes.
  void pointInVolumeLeftClicked(QPoint globalPos,
                                size_t imgObjId,
                                size_t sc,
                                float x,
                                float y,
                                float z,
                                Qt::KeyboardModifiers modifiers);

  // The UI thread validates each queued SWC pick before applying an edit.
  void showSwcNodeContextMenu(QPoint globalPos, Z3DSwcNodePick pick);

  void request3dSwcAddNeuronNode(Z3DSwcNodePick anchor, double x, double y, double z, double r);
  void request3dSwcPlainExtend(Z3DSwcNodePick anchor, double x, double y, double z, double r);
  void request3dSwcConnectToTarget(Z3DSwcNodePick target);

protected:
  bool event(QEvent* e) override;

  void getGLFocus();

private:
  class ZVulkanTileWorkerPool;

  enum class Role : uint8_t
  {
    Canonical,
    VulkanTileWorker
  };

  Z3DRenderingEngine(ZDoc& doc,
                     Role role,
                     std::optional<ZVulkanDeviceSupport::DeviceSelection> exactVulkanSelection,
                     QObject* parent);

  void resetCameraCenter();

  void onCanvasMotion();
  void resumeCanvasRefinement();

  void resetCameraClippingRange(); // Reset the camera clipping range to include this entire bounding box

  //  bool takeFixedSizeSeriesScreenShot(const QDir& dir,
  //                                     const QString& namePrefix,
  //                                     const glm::vec3& axis,
  //                                     bool clockWise,
  //                                     int numFrame,
  //                                     int width,
  //                                     int height,
  //                                     Z3DScreenShotType sst);
  //
  //  bool takeSeriesScreenShot(const QDir& dir,
  //                            const QString& namePrefix,
  //                            const glm::vec3& axis,
  //                            bool clockWise,
  //                            int numFrame,
  //                            Z3DScreenShotType sst);

  ZImg localColorBufferToRGBAImg(const Z3DLocalColorBuffer& buffer);

  void onCanvasResized(size_t physicalWidth,
                       size_t physicalHeight,
                       size_t logicalWidth,
                       size_t logicalHeight,
                       qreal devicePixelRatio);

  std::unique_ptr<Z3DContext> createGLContext(Z3DGpuInfo& gpuInfo);
  void recoverFromVulkanInitializationFailure(const QString& error);

  void rotateX();

  void rotateY();

  void rotateZ();

  void rotateXM();

  void rotateYM();

  void rotateZM();

  bool takeFixedSizeScreenShotImpl(const QString& filename,
                                   int width,
                                   int height,
                                   Z3DScreenShotType sst,
                                   int tileSize,
                                   int tileBorder);

  // private version will throw exception on error
  void takeFixedSizeScreenShotWithoutResetCanvasSizePrivate(const QString& filename,
                                                            int width,
                                                            int height,
                                                            Z3DScreenShotType sst,
                                                            bool allowVulkanWorkerPool,
                                                            bool reportProgress = false,
                                                            folly::CancellationToken cancellationToken = {},
                                                            int tileSize = 0,
                                                            int tileBorder = 0,
                                                            const std::function<void(ZImg)>& saveDirectFrame = {},
                                                            const std::function<void(double)>& tileProgress = {});

  void takeFixedSizeScreenShotWithoutResetCanvasSizeByTilePrivate(const QString& filename,
                                                                  const QString& rightFilename,
                                                                  Z3DScreenShotType sst,
                                                                  const Z3DTileDescriptor& tile,
                                                                  folly::CancellationToken cancellationToken = {});

  [[nodiscard]] Z3DRenderedTile
  renderDirectExportTile(const Z3DTileDescriptor& tile, bool stereo, const folly::CancellationToken& cancellationToken);

  // private version will throw exception on error
  [[nodiscard]] ZImg renderScreenShot(Z3DScreenShotType sst,
                                      bool reportProgress,
                                      folly::CancellationToken cancellationToken,
                                      uint32_t retryBorder);

  void restoreOutputSizeAfterCapture(glm::uvec2 size) noexcept;

  void configureCanvasVulkanTileWorkersFromFlags();
  void updateVulkanInteractivePresentation();
  void handleVulkanTileWorkerNeedsRender();
  [[nodiscard]] bool shouldUseVulkanTileWorkersForInteractiveRendering(bool stereo) const;
  void renderVulkanInteractiveFrame(bool finishProgressiveRendering);
  void prepareForCapture(Z3DScreenShotType type);
  void prepareCanonicalEngineForNonRegionalRendering();
  void restoreDirectRenderingConfiguration();
  void releaseVulkanTileWorkerPool();
  void releaseVulkanTileWorkerPoolAfterFailure(const char* operation) noexcept;

  void handleRenderBackendChanged();
  void applyBackendSwitch();
  void pollVulkanCompletionsOnce();
  void maybeStartVulkanCompletionPolling();
  void stopVulkanCompletionPolling();
  [[nodiscard]] bool shouldDeferVulkanNetworkProcessing() const;
  void deferRenderUntilVulkanIdle(QEvent::Type deferredType);
  void maybeKickDeferredRenderAfterVulkanPoll();

  struct FrameProcessResult
  {
    double progress = 0.0;
    uint64_t renderFrameToken = 0u;
  };

  // Execute one pass over the current filter pipeline, polling
  // cancellationToken between filters. Ordinary callers consume progress;
  // asynchronous tile submission also retains the immutable frame identity.
  double processFrame(bool stereo, bool progressiveRendering, folly::CancellationToken cancellationToken = {});
  [[nodiscard]] FrameProcessResult
  processFrameWithIdentity(bool stereo, bool progressiveRendering, folly::CancellationToken cancellationToken = {});

  // Update sizes for all filters in the pipeline, walking from sinks back
  // towards sources, using the engine's output size as the global target.
  void setRenderSize(const glm::uvec2& attachment, const glm::uvec2& fullExtent);
  void updateAllFilterSizes();
  [[nodiscard]] double adjustPerspectiveClippingBounds(ZBBox<glm::dvec3>& bounds) const;

  std::vector<Z3DMeshFilter*> resolveMeshBoundsForExport(folly::CancellationToken cancellationToken);

  void prepareMeshFiltersForExport(const glm::uvec2& exportSize,
                                   bool stereo,
                                   folly::CancellationToken cancellationToken = {});
  void finishMeshFiltersForExport();

  struct PendingVulkanTile;
  struct VulkanTileRenderState;
  struct VulkanRegionalPickingHit
  {
    enum class Kind : uint8_t
    {
      None,
      SharedObject,
      EngineLocalMesh,
      TransformHandle
    };

    Kind kind = Kind::None;
    size_t objectId = 0u;
    const void* sharedObject = nullptr;
    uint8_t transformHandleIndex = 0u;
  };

  struct VulkanRegionalPickingDistance
  {
    VulkanRegionalPickingHit hit;
    uint64_t squaredPhysicalPixelDistance = 0u;
  };
  [[nodiscard]] std::shared_ptr<const VulkanTileRenderState> publishVulkanTileRenderState() const;
  [[nodiscard]] std::vector<Z3DObjView*> validateVulkanObjectStateTopology(const VulkanTileRenderState& state,
                                                                           const char* topologyChangedMessage) const;
  void applyVulkanTileRenderState(const VulkanTileRenderState& state);
  [[nodiscard]] Z3DFilter& filterForVulkanObject(size_t objectId) const;
  [[nodiscard]] VulkanRegionalPickingHit classifyVulkanRegionalPickingObject(size_t objectId, const void* object) const;
  [[nodiscard]] Z3DPickingManager::PickingObject
  resolveVulkanRegionalPickingHit(const VulkanRegionalPickingHit& hit) const;
  [[nodiscard]] VulkanRegionalPickingHit queryVulkanRegionalPickingObject(glm::uvec2 attachmentPixel) const;
  [[nodiscard]] GLfloat queryVulkanRegionalPickingDepth(glm::uvec2 attachmentPixel) const;
  [[nodiscard]] std::vector<VulkanRegionalPickingDistance>
  queryVulkanRegionalPickingObjectsByDistance(glm::i64vec2 attachmentReferencePixel,
                                              glm::uvec4 attachmentSearchRect) const;
  [[nodiscard]] std::optional<GLfloat> queryVulkanRegionalImageDepth(size_t imageObjectId,
                                                                     glm::uvec2 attachmentPixel) const;
  void cancelVulkanInteractiveMouseGestures() noexcept;
  void checkVulkanTileWorkerExecutionContext() const;
  void beginVulkanTileExport(glm::uvec2 fullOutputExtent, bool stereo, folly::CancellationToken cancellationToken = {});
  void endVulkanTileExport();
  void abandonVulkanTileExportAfterFailure();
  void prepareVulkanInteractiveRegion(const Z3DTileDescriptor& region);
  [[nodiscard]] FrameProcessResult submitVulkanInteractiveRegion(const Z3DTileDescriptor& region,
                                                                 folly::CancellationToken cancellationToken = {});
  void collectVulkanInteractiveRegion(uint64_t renderFrameToken);
  void abandonPendingVulkanInteractiveRegionAfterFailure();
  [[nodiscard]] uint64_t submitVulkanTile(const Z3DTileDescriptor& tile,
                                          bool renderStereoPair = false,
                                          folly::CancellationToken cancellationToken = {});
  void waitForVulkanTile(uint64_t renderFrameToken);
  [[nodiscard]] Z3DRenderedTile collectVulkanTile(uint64_t renderFrameToken);
  [[nodiscard]] bool pendingVulkanTilePublished() const;
  void setRenderingRegion(std::optional<Z3DTileDescriptor> tile = std::nullopt);
  void clearVulkanTileRegion();

private:
  const Role m_role;
  const std::optional<ZVulkanDeviceSupport::DeviceSelection> m_exactVulkanSelection;

  // Track widget groups we've already connected to avoid duplicate connects. Must outlive compositor.
  std::unordered_set<const ZWidgetsGroup*> m_observedWGs;

  // Set true during destruction to ignore late events and postings
  std::atomic_bool m_shuttingDown = false;

  // gl surface/context
  std::unique_ptr<QOffscreenSurface> m_offscreenSurface;
  std::unique_ptr<Z3DContext> m_context;

  // Vulkan context/device owned at engine level (mirrors GL ownership)
  std::unique_ptr<ZVulkanContext> m_vkContext;
  std::unique_ptr<ZVulkanDevice> m_vkDevice;
  std::unique_ptr<PendingVulkanTile> m_pendingVulkanTile;
  std::optional<Z3DTileDescriptor> m_vulkanInteractiveRegion;
  std::optional<glm::uvec2> m_vulkanTileExportExtent;
  std::optional<ReadbackCompletionPolicy> m_vulkanTilePreviousReadbackCompletionPolicy;
  std::unique_ptr<ZQtExecutor> m_ownedRenderThreadExecutor;
  QTimer* m_vkCompletionPollTimer = nullptr;
  bool m_initialized = false;
  ZDoc& m_doc;

  QPointer<Z3DCanvas> m_canvas;
  const bool m_smoothNavigation;
  // Direct canvas only. The render thread owns refinement scheduling.
  QTimer* m_motionTimer = nullptr;
  bool m_refinementPending = false;

  // The UI can interrupt a render before the engine consumes the next input.
  std::mutex m_previewMutex;
  std::weak_ptr<folly::CancellationSource> m_motionPreview;
  std::chrono::steady_clock::time_point m_previewDeadline{};
  bool m_previewCancellationScheduled = false;
  glm::uvec2 m_canvasOutputSize{0u, 0u};
  glm::uvec2 m_canvasLogicalSize{0u, 0u};
  qreal m_canvasDevicePixelRatio = 1.0;
  bool m_seedTraceToolEnabled = false;
  bool m_seedTraceInProgress = false;
  std::optional<size_t> m_seedTraceSourceImgObjId;
  size_t m_seedTraceSourceChannel = 0;
  // The per-engine scratch pool owns GPU resources and therefore outlives the
  // global parameters and every filter/backend that borrows it.
  std::unique_ptr<Z3DScratchResourcePool> m_scratchPool;
  std::unique_ptr<Z3DGlobalParameters> m_globalParas;
  std::unique_ptr<Z3DCompositor> m_compositor;
  std::vector<std::unique_ptr<Z3DObjView>> m_3dObjViews;
  // Linearized filter execution order: all object filters, then compositor.
  std::vector<Z3DFilter*> m_pipeline;
  std::vector<Z3DMeshFilter*> m_exportPreparedMeshFilters;

  // Global render target size for the 3D pipeline (canvas/screenshot size).
  glm::uvec2 m_outputSize{32u, 32u};

  struct FilterWrapper
  {
    virtual ~FilterWrapper() = default;
    virtual void beforeFilterProcess(const Z3DFilter*) {}
    virtual void afterFilterProcess(const Z3DFilter*) {}
    virtual void beforeNetworkProcess() {}
    virtual void afterNetworkProcess() {}
  };

  struct CheckOpenGLStateFilterWrapper : FilterWrapper
  {
    void afterFilterProcess(const Z3DFilter* p) override;
    void beforeNetworkProcess() override;

  private:
    void checkState(const Z3DFilter* p);
    static void warn(const Z3DFilter* p, const char* message);
  };

  struct ProfileFilterWrapper : FilterWrapper
  {
    ZBenchTimer m_benchTimer{"Network"};

    void afterFilterProcess(const Z3DFilter* p) override;
    void beforeNetworkProcess() override;
    void afterNetworkProcess() override;
  };

  std::vector<std::unique_ptr<FilterWrapper>> m_filterWrappers;

  ZBBox<glm::dvec3> m_boundBox;
  size_t m_numObjsBefore;

  std::vector<Z3DCanvasEventListener*> m_listeners;

  boost::unordered_flat_set<QEvent::Type> m_eventTypes;

  enum class ClippingUpdate
  {
    Immediate,
    Deferred,
    Pending,
    Resetting
  };
  ClippingUpdate m_clippingUpdate = ClippingUpdate::Immediate;

  double m_progress = 0;
  // Queued retries and refinement must use the latest interactive view mode.
  bool m_interactiveStereo = false;
  bool m_vulkanInteractivePresentationActive = false;
  QMetaObject::Connection m_vulkanInteractiveInvalidationConnection;

  // Backend switch deferred
  bool m_backendSwitchScheduled = false;

  // When Vulkan readback is non-blocking, we may finish CPU submission while
  // the GPU is still processing the previous frame. Coalesce additional render
  // requests by deferring the expensive network processing until the Vulkan
  // frame executor has capacity (inFlightCount < maxFramesInFlight), then post
  // a single event to re-run rendering.
  std::optional<QEvent::Type> m_vkDeferredRenderEventType;

  bool tryApplyView3DForId(size_t id, json::object& settings);

  // Pending per-object View3D json waiting for objViewReady
  std::unordered_map<size_t, json::object> m_pendingObjViewJson;

  // Non-null only for an explicitly configured Vulkan worker participant set.
  // Declared last so worker lanes are released before the engine's render
  // resources during normal member destruction.
  std::unique_ptr<ZVulkanTileWorkerPool> m_vulkanTileWorkerPool;

  // (m_observedWGs and m_shuttingDown declared above to ensure lifetime beyond compositor)
};

} // namespace nim
