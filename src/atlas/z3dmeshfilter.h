#pragma once

#include "z3dgeometryfilter.h"
#include "zoptionparameter.h"
#include "zwidgetsgroup.h"
#include "znumericparameter.h"
#include "z3dmeshrenderer.h"
#include "zeventlistenerparameter.h"
#include "zneuroglancerexternalsource.h"
#include "zneuroglancerprecomputedmesh.h"
#include "zjson.h"
#include "zfolly.h"

#include <QObject>
#include <QPoint>
#include <QTimer>
#include <cstddef>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace nim {

struct RegionNode;
class Z3DPerspectiveBounds;

class Z3DMeshFilter : public Z3DGeometryFilter
{
  Q_OBJECT

public:
  explicit Z3DMeshFilter(Z3DGlobalParameters& globalParas,
                         const RegionNode* regionNode = nullptr,
                         QObject* parent = nullptr,
                         size_t objectId = 0u);
  ~Z3DMeshFilter() override;

  void setMeshColor(const glm::vec4& col)
  {
    m_singleColorForAllMesh.set(col);
  }

  [[nodiscard]] glm::vec4 meshColor() const
  {
    return m_singleColorForAllMesh.get();
  }

  [[nodiscard]] QString regionName() const;

  [[nodiscard]] bool isFixed() const
  {
    return m_meshList[0]->numVertices() == 96957;
  }

  void setGlow(bool v)
  {
    m_glow.set(v);
  }

  double process(Z3DEye eye) override;
  void setProgressiveRenderingMode(bool v) override;

  void setData(std::vector<ZMesh*>* meshList);
  [[nodiscard]] double limitNearDepth(const Z3DPerspectiveBounds& view, double nearest);
  void setExternalSourceJson(json::value sourceJson);
  void setExternalSourceState(json::value sourceJson, std::shared_ptr<const ZNeuroglancerRemoteContext> remoteContext);
  void setViewport(glm::uvec2 viewport) override;
  void setViewport(glm::uvec4 viewport) override;
  [[nodiscard]] bool hasRuntimeMeshSource() const
  {
    return m_runtimeNgSourceKey.has_value();
  }

  [[nodiscard]] bool resolveExportMeshLodBounds(folly::CancellationToken cancellationToken);
  static void beginExportMeshLod(std::span<Z3DMeshFilter* const> meshes,
                                 const glm::uvec2& fullViewport,
                                 bool stereo,
                                 folly::CancellationToken cancellationToken);
  void endExportMeshLod();

  void setSelectedMeshes(std::set<ZMesh*>* list)
  {
    m_selectedMeshes = list;
  }

  [[nodiscard]] bool isValid(Z3DEye eye) const override;
  [[nodiscard]] bool isReady(Z3DEye eye) const override;

  // This identity is stable for the lifetime of the filter. Regional picking
  // resolves a worker hit to the corresponding canonical filter before using
  // the token, so engine-local mesh addresses never cross engine boundaries.
  [[nodiscard]] const void* regionalPickingToken() const noexcept
  {
    return this;
  }

  // Document-owned meshes are shared by the canonical and worker engines.
  // Runtime Neuroglancer meshes are filter-local and must use the regional
  // token instead of crossing an engine boundary by address.
  [[nodiscard]] bool isDocumentPickingObject(/*nullable*/ const void* object) const noexcept;
  [[nodiscard]] bool isCurrentPickingObject(/*nullable*/ const void* object) const noexcept;

  std::shared_ptr<ZWidgetsGroup> widgetsGroup();

  std::shared_ptr<ZWidgetsGroup> widgetsGroupForAnnotationFilter();

  [[nodiscard]] bool hasOpaque(Z3DEye eye) const override
  {
    return Z3DGeometryFilter::hasOpaque(eye) && !m_glow.get() && hasDrawableGeometry();
  }

  void renderOpaque(Z3DEye eye) override;

  [[nodiscard]] bool hasTransparent(Z3DEye eye) const override
  {
    return (Z3DGeometryFilter::hasTransparent(eye) || m_glow.get()) && hasDrawableGeometry();
  }

  void renderTransparent(Z3DEye eye) override;

  void switchRendererBackend(RenderBackend backend) override;

Q_SIGNALS:
  void meshSelected(ZMesh*, bool append);

protected:
  void cancelMouseGesture() noexcept override;

  void prepareColor();

  void adjustWidgets();

  void updateWireframeMode();
  void updateWireframeColor();

  void selectMesh(QMouseEvent* e, int w, int h);

  void onApplyTransform();

  void renderPicking(Z3DEye eye) override;

  [[nodiscard]] bool supportsGeometryReuse() const override
  {
    return !hasRuntimeMeshSource() && !m_runtimeNgExportActive;
  }

  void updateSize(const glm::uvec2& targetSize) override;

  void prepareData();

  void registerPickingObjects() override;

  void deregisterPickingObjects() override;

  ZBBox<glm::dvec3> meshBound(ZMesh* p);

  // void updateAxisAlignedBoundBoxImpl() override;
  void updateNotTransformedBoundBoxImpl() override;

  void expandCutRange() override;

  void updateMeshVisibleState();

private:
  [[nodiscard]] bool hasDrawableGeometry() const;
  [[nodiscard]] bool supportsTightClipping() const;
  [[nodiscard]] bool outsideViewport(Z3DEye eye) const;
  void renderGeometry(Z3DEye eye);

  [[nodiscard]] bool isObjectLevelPickingObject(/*nullable*/ const void* object) const noexcept;
  [[nodiscard]] ZMesh* resolveExactMeshPickingObject(/*nullable*/ const void* object) const noexcept;

  enum class RuntimeNeuroglancerRequestFrontierMode
  {
    None,
    BaseWarmup,
    ViewDriven
  };

  void resetRuntimeNeuroglancerLodState();

  void applyRuntimeNeuroglancerVoxelAspectScale(const ZNeuroglancerMeshExternalSourceKey& key);

  void markRuntimeNeuroglancerLodDirty();

  void onRuntimeNeuroglancerCameraChanged();

  void onRuntimeNeuroglancerIdleTimeout();

  void startRuntimeNeuroglancerOpen();

  void clearRuntimeNeuroglancerRequestFrontier();

  void setRuntimeNeuroglancerRequestFrontier(RuntimeNeuroglancerRequestFrontierMode mode, std::vector<uint32_t> rows);

  [[nodiscard]] size_t cancelRuntimeNeuroglancerInFlightRows(const std::unordered_set<uint32_t>* rowsToKeep = nullptr);

  void updateRuntimeNeuroglancerRefinementState();

  [[nodiscard]] size_t requestRuntimeNeuroglancerRows(const std::vector<uint32_t>& rows);

  [[nodiscard]] size_t pumpRuntimeNeuroglancerRequests();

  void spawnRuntimeNeuroglancerTask(folly::coro::Task<void> task, std::string_view debugLabel);

  folly::coro::Task<void>
  runRuntimeNeuroglancerOpenTask(uint64_t epoch,
                                 ZNeuroglancerMeshExternalSourceKey key,
                                 std::shared_ptr<const ZNeuroglancerRemoteContext> remoteContext,
                                 folly::CancellationToken cancellationToken);

  folly::coro::Task<void>
  runRuntimeNeuroglancerRowLoadTask(uint64_t epoch,
                                    std::shared_ptr<const ZNeuroglancerPrecomputedMeshSource> source,
                                    uint64_t segmentId,
                                    uint32_t row,
                                    ZNeuroglancerPrecomputedMeshSource::ChunkVertexSpace vertexSpace,
                                    uint64_t encodedBytes,
                                    folly::CancellationToken cancellationToken);

  void applyRuntimeNeuroglancerOpenResult(
    uint64_t epoch,
    QString error,
    std::shared_ptr<const ZNeuroglancerPrecomputedMeshSource> source,
    std::shared_ptr<const ZNeuroglancerPrecomputedMeshSource::MultiLodManifest> manifest,
    std::vector<uint32_t> baseRows);

  void applyRuntimeNeuroglancerChunkLoadResult(
    uint64_t epoch,
    uint32_t row,
    uint64_t encodedBytes,
    bool cancelled,
    QString error,
    std::shared_ptr<const ZNeuroglancerPrecomputedMeshSource::MultiLodChunkMesh> chunk);

  [[nodiscard]] std::vector<ZNeuroglancerPrecomputedMeshSource::MultiLodDesiredChunk>
  desiredRuntimeNeuroglancerChunks(const glm::uvec2& viewport, bool stereo, float detailCutoff) const;

  [[nodiscard]] std::vector<ZNeuroglancerPrecomputedMeshSource::MultiLodDesiredChunk>
  selectExportMeshLod(const glm::uvec2& fullViewport, bool stereo);

  void freezeExportMeshLod(std::span<const ZNeuroglancerPrecomputedMeshSource::MultiLodDesiredChunk> desiredRows,
                           bool wantGpuTransform);

  void applyRuntimeNeuroglancerSelection(bool stereo);

  void logRuntimeNeuroglancerRefinementStarted(size_t remainingDesiredRows);

  void logRuntimeNeuroglancerRefinementFinished(const char* reason);

  [[nodiscard]] bool hasRuntimeNeuroglancerLod() const;

  [[nodiscard]] bool isSameRuntimeNeuroglancerSource(const ZNeuroglancerMeshExternalSourceKey& key) const;

  // get visible data from m_origMeshList put into m_meshList
  void getVisibleData();

private:
  Z3DMeshRenderer m_triangleListRenderer;
  ZStringIntOptionParameter m_wireframeMode;
  ZVec4Parameter m_wireframeColor;

  ZStringIntOptionParameter m_colorMode;
  ZVec4Parameter m_singleColorForAllMesh;
  ZBoolParameter m_glow;
  // Glow parameters now live on the filter for compositor to read
  ZStringIntOptionParameter m_glowMode;
  ZIntParameter m_glowBlurRadius;
  ZFloatParameter m_glowBlurScale;
  ZFloatParameter m_glowBlurStrength;

  // std::map<QString, size_t> m_sourceColorMapper;   // should use unordered_map
  //  mesh list used for rendering, it is a subset of m_origMeshList. Some mesh are
  //  hidden because they are unchecked from the object model. This allows us to control
  //  the visibility of each single punctum.
  std::vector<ZMesh*> m_meshList;

  std::vector<glm::vec4> m_meshColors;
  std::vector<glm::vec4> m_meshPickingColors;
  std::vector<glm::col4> m_meshPickingTokens;
  // Optional per-mesh transforms for the active m_meshList. When populated,
  // these are applied before the renderer's global coordTransform.
  std::vector<glm::mat4> m_meshPosTransforms;
  std::vector<glm::mat3> m_meshPosTransformNormalMatrices;

  ZEventListenerParameter m_selectMeshEvent;
  std::optional<glm::ivec2> m_mousePressStart;
  ZMesh* m_pressedMesh;
  std::set<ZMesh*>* m_selectedMeshes = nullptr; // point to all selected meshes, managed by other class

  // generate and save to speed up bound box rendering for big mesh
  std::map<ZMesh*, ZBBox<glm::dvec3>> m_meshBoundboxMapper;

  std::shared_ptr<ZWidgetsGroup> m_widgetsGroup;
  bool m_dataIsInvalid;

  std::vector<ZMesh*> m_origMeshList;
  struct ClippingGroup
  {
    ZBBox<glm::vec3> bounds;
    std::vector<ZBBox<glm::vec3>> cells;
  };
  [[nodiscard]] bool prepareClippingGroups();
  std::vector<ClippingGroup> m_clippingGroups;

  json::value m_externalSourceJson;
  std::shared_ptr<const ZNeuroglancerRemoteContext> m_runtimeNgRemoteContext;
  std::optional<ZNeuroglancerMeshExternalSourceKey> m_runtimeNgSourceKey;
  bool m_hasRuntimeNgAutoVoxelAspectScale = false;
  glm::vec3 m_runtimeNgAutoVoxelAspectScale{1.f, 1.f, 1.f};
  std::shared_ptr<const ZNeuroglancerPrecomputedMeshSource> m_runtimeNgSource;
  std::shared_ptr<const ZNeuroglancerPrecomputedMeshSource::MultiLodManifest> m_runtimeNgManifest;
  std::vector<uint32_t> m_runtimeNgBaseRows;
  RuntimeNeuroglancerRequestFrontierMode m_runtimeNgRequestFrontierMode = RuntimeNeuroglancerRequestFrontierMode::None;
  std::vector<uint32_t> m_runtimeNgRequestFrontierRows;
  std::unordered_set<uint32_t> m_runtimeNgRequestFrontierRowSet;
  std::unordered_map<uint32_t, std::shared_ptr<const ZNeuroglancerPrecomputedMeshSource::MultiLodChunkMesh>>
    m_runtimeNgLoadedRows;
  std::set<uint32_t> m_runtimeNgRowsInFlight;
  std::unordered_map<uint32_t, uint64_t> m_runtimeNgRowBytesInFlight;
  uint64_t m_runtimeNgBytesInFlight = 0;
  std::shared_ptr<folly::CancellationSource> m_runtimeNgCancellationSource;
  std::unordered_map<uint32_t, std::shared_ptr<folly::CancellationSource>> m_runtimeNgRowCancellationSources;
  std::set<uint32_t> m_runtimeNgFailedRows;
  std::vector<ZMesh*> m_runtimeNgVisibleMeshes;
  std::vector<glm::mat4> m_runtimeNgVisiblePosTransforms;
  std::vector<glm::mat3> m_runtimeNgVisiblePosTransformNormalMatrices;
  // Ordered immutable submeshes last submitted to the renderer. Owned by m_runtimeNgLoadedRows.
  std::vector<ZMesh*> m_runtimeNgPreparedMeshes;
  QTimer m_runtimeNgIdleTimer;
  uint64_t m_runtimeNgEpoch = 0;
  bool m_runtimeNgBaseReady = false;
  bool m_waitingForCutBounds = false;
  bool m_runtimeNgInteractionActive = false;
  bool m_runtimeNgSelectionDirty = false;
  bool m_runtimeNgStereo = false;
  bool m_runtimeNgRefinementActive = false;
  bool m_runtimeNgProgressiveRendering = true;
  bool m_runtimeNgExportActive = false;
  folly::coro::AsyncScope m_runtimeNgTaskScope;

  const RegionNode* m_regionNode = nullptr;
  const size_t m_objectId;
};

} // namespace nim
