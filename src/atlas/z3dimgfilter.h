#pragma once

#include "z3dboundedfilter.h"
#include "znumericparameter.h"
#include "zoptionparameter.h"
#include "z3dimg.h"
#include "z3dtransferfunction.h"
#include "zwidgetsgroup.h"
#include "z3dimgraycasterrenderer.h"
#include "z3dimgslicerenderer.h"
#include "zeventlistenerparameter.h"
#include "z3dtexturecopyrenderer.h"
#include "zimgpack.h"
#include "z3dscratchresourcepool.h"

#include <QMetaObject>
#include <QPointer>
#include <array>
#include <optional>
#include <string>
#include <vector>

class QPushButton;

namespace nim {

class ZImg;
struct Z3DTraceView;

class Z3DImgFilter : public Z3DBoundedFilter
{
  Q_OBJECT

  friend class Z3DCompositor;

public:
  explicit Z3DImgFilter(Z3DGlobalParameters& globalParas, QObject* parent = nullptr);
  ~Z3DImgFilter() override;

  void setImgObjId(size_t id)
  {
    m_imgObjId = id;
  }

  void setSeedTraceUiState(bool enabled, bool inProgress, std::optional<size_t> sourceImgObjId)
  {
    m_seedTraceToolEnabled = enabled;
    m_seedTraceInProgress = inProgress;
    m_seedTraceSourceImgObjId = sourceImgObjId;
    m_seedTraceSourceChannel = 0;
  }

  void setSeedTraceUiState(bool enabled, bool inProgress, std::optional<size_t> sourceImgObjId, size_t sourceChannel)
  {
    m_seedTraceToolEnabled = enabled;
    m_seedTraceInProgress = inProgress;
    m_seedTraceSourceImgObjId = sourceImgObjId;
    m_seedTraceSourceChannel = sourceChannel;
  }

  void setData(const ZImgPack& imgPack);

  [[nodiscard]] virtual bool isStayOnTop() const
  {
    return m_stayOnTop.get();
  }

  virtual void setStayOnTop(bool s)
  {
    m_stayOnTop.set(s);
  }

  std::shared_ptr<ZWidgetsGroup> widgetsGroup();

  [[nodiscard]] bool isReady(Z3DEye eye) const override;

  [[nodiscard]] bool hasOpaque(Z3DEye eye) const override;

  void renderOpaque(Z3DEye eye) override;

  [[nodiscard]] bool hasTransparent(Z3DEye eye) const override;

  void renderTransparent(Z3DEye eye) override;

  // Sample the most recent Vulkan volume depth using top-left attachment
  // coordinates. An empty result means no rendered Vulkan depth is available.
  [[nodiscard]] std::optional<float> vulkanTransparentDepthAt(glm::uvec2 topLeftAttachmentPixel) const;

  // Render-thread snapshot for source sampling through a fixed-size mono output.
  [[nodiscard]] bool traceView(glm::uvec2 size, size_t channel, Z3DTraceView& view) const;

  // get salient 3d position hit by 2d point
  // check success before using the returned value
  // if first hit 3d position is in volume, success will be true,
  // otherwise don't use the returned value
  glm::vec3 get3DPosition(int x, int y, int width, int height, bool& success);

  void setProgressiveRenderingMode(bool v) override;

  // Benchmark-only export: save the scalar MIP field before transfer-function mapping.
  [[nodiscard]] bool saveRawMIPImage(const QString& path, std::string& error);
  [[nodiscard]] bool screenSpaceSufficiencyAudit(ScreenSpaceSufficiencyAudit& audit, std::string& error);

  void enterSubregionView(float x, float y, float z);

  void exitSubregionView();

  void invalidate(State inv) override;

Q_SIGNALS:
  void showImgContextMenu(QPoint globalPos, float x, float y, float z, bool enter, bool exit);
  void showSeedTraceContextMenu(QPoint globalPos, size_t imgObjId, size_t sc, float x, float y, float z);
  void pointInVolumeLeftClicked(QPoint globalPos,
                                size_t imgObjId,
                                size_t sc,
                                float x,
                                float y,
                                float z,
                                Qt::KeyboardModifiers modifiers);
  void deferredRenderingWarning(const QString& warning) const;

protected:
  void cancelMouseGesture() noexcept override;

  void switchRendererBackend(RenderBackend backend) override;

  void updateSize(const glm::uvec2& targetSize) override;

  void changeCoordTransform();

  void adjustWidget();

  void fullResolutionRenderingToggled();

  void leftMouseButtonPressed(QMouseEvent* e, int w, int h);

  void contextMenuEvent(QContextMenuEvent* e, int w, int h);

  //  void invalidateFRVolumeZSlice();
  //  void invalidateFRVolumeYSlice();
  //  void invalidateFRVolumeXSlice();
  //  void invalidateFRVolumeZSlice2();
  //  void invalidateFRVolumeYSlice2();
  //  void invalidateFRVolumeXSlice2();

  void setClipPlanes() override {}

  //  void enterFastMode();
  //
  //  void exitFastMode();

  double process(Z3DEye eye) override;

  [[nodiscard]] bool hasSlices() const;

  double renderSlices(Z3DEye eye);

  [[nodiscard]] bool hasImage() const;

  double renderImage(Z3DEye eye);

  [[nodiscard]] bool onlyBoundBox() const;

  void renderOnlyBoundBox(Z3DEye eye);

  void updateNotTransformedBoundBoxImpl() override;

  void expandCutRange() override {}

private:
  // void invalidateAllFRVolumeSlices();
  void updateBlockIDTarget();

  // Prepare per-eye inputs for the image renderers (raycaster/slice).
  // These helpers encapsulate the shared GL/Vulkan setup logic so the Vulkan
  // path can express work via ZVulkanLinearScript while keeping geometry
  // generation in one place.
  [[nodiscard]] bool hasVolumeInterval() const;
  [[nodiscard]] std::pair<glm::vec3, glm::vec3> volumeCutBounds() const;
  [[nodiscard]] Z3DAnalyticRaySetup
  volumeRaySetup(const Z3DCamera& camera, Z3DEye eye, glm::uvec2 outputSize, const Z3DTileDescriptor& tile) const;
  void prepareRaycasterInputs(Z3DEye eye, const glm::uvec2& outputSize);
  void prepareSliceInputs(Z3DEye eye, const glm::uvec2& outputSize);

  void volumeChanged();
  void emitPendingPagingWarning() const;

  void channelRangeChanged();

  void updateRaycasterCompositingMode();
  void updateRaycasterSamplingRate();
  void updateRaycasterIsoValue();
  void updateRaycasterLocalMIPThreshold();
  void applyEmVisualizationPreset();
  void onVisibilityChanged(bool visible);
  [[nodiscard]] Z3DRenderTarget& transparentTarget(Z3DEye eye);
  [[nodiscard]] const Z3DScratchResourcePool::RenderTargetLease& transparentLease(Z3DEye eye) const
  {
    return m_transparentTargets[eye];
  }

  [[nodiscard]] const Z3DScratchResourcePool::RenderTargetLease& opaqueLease(Z3DEye eye) const
  {
    return m_opaqueTargets[eye];
  }
  [[nodiscard]] Z3DRenderTarget& opaqueTarget(Z3DEye eye);
  [[nodiscard]] Z3DRenderTarget& ensureRenderTarget(Z3DScratchResourcePool::RenderTargetLease& lease);
  void releaseAllRenderTargets();
  void markTargetsInvalid();

  [[nodiscard]] bool depthPickAtScreenPoint(int x,
                                            int y,
                                            int width,
                                            int height,
                                            glm::ivec2& outPos2D,
                                            int& outTargetWidth,
                                            int& outTargetHeight,
                                            float& outDepth) const;
  [[nodiscard]] bool unprojectDepthToImageCoordRounded(const glm::ivec2& pos2D,
                                                       double depth,
                                                       int targetWidth,
                                                       int targetHeight,
                                                       glm::vec3& outCoord);

  // check success before using the returned value
  // if first hit 3d position is in volume, success will be true,
  // otherwise don't use the returned value
  glm::vec3 getFirstHit3DPosition(int x, int y, int width, int height, bool& success);

  // use first channel intensity
  glm::vec3 getMaxInten3DPositionUnderScreenPoint(int x, int y, int width, int height, bool& success);

  // get 3D position from 2D screen position
  glm::vec3 get3DPosition(glm::ivec2 pos2D, int width, int height, Z3DRenderTarget& target);

  // get 3D position from 2D screen position and depth
  glm::vec3 get3DPosition(glm::ivec2 pos2D, double depth, int width, int height);

 private:
  Z3DImgRaycasterRenderer m_imgRaycasterRenderer;
  Z3DImgSliceRenderer m_imgSliceRenderer;
  Z3DTextureCopyRenderer m_textureCopyRenderer;

  // Optional adapter pack used when 3D rendering needs a different view of the source
  // (e.g. Neuroglancer uint64 segmentation shown as an RGB volume for visualization).
  // Must outlive m_3dImg since Z3DImg holds a reference to its ZImgPack.
  std::unique_ptr<ZImgPack> m_imgPackOverride;
  std::array<QMetaObject::Connection, 3> m_imgPackConnections;
  // Tracks whether we auto-initialized coordTransform.scale() from voxel-size aspect ratios.
  // If the user later changes the scale, we stop overriding it on subsequent dataset loads.
  bool m_hasAutoVoxelAspectScale = false;
  glm::vec3 m_autoVoxelAspectScale{1.f, 1.f, 1.f};
  std::unique_ptr<Z3DImg> m_3dImg;
  ZBoolParameter m_stayOnTop;
  ZBoolParameter m_fullResolutionRendering;
  ZBoolParameter m_highPrecisionPagedInterpolation;
  ZStringIntOptionParameter m_raycasterCompositingMode;
  ZFloatParameter m_raycasterSamplingRate;
  ZFloatParameter m_raycasterIsoValue;
  ZFloatParameter m_raycasterLocalMIPThreshold;

  std::shared_ptr<ZWidgetsGroup> m_widgetsGroup;
  QPointer<QPushButton> m_applyEmPresetButton;
  size_t m_numParas;

  // ZIntParameter m_interactionDownsample;      // screen space downsample during interaction
  // ZBoolParameter m_smoothInteraction;

  std::array<Z3DScratchResourcePool::RenderTargetLease, 3> m_transparentTargets;
  std::array<Z3DScratchResourcePool::RenderTargetLease, 3> m_opaqueTargets;
  std::array<bool, 3> m_transparentValid{};
  std::array<bool, 3> m_opaqueValid{};
  glm::uvec2 m_outputSize{32u, 32u};

  std::vector<std::unique_ptr<ZDoubleSpanParameter>> m_doubleChannelRangeParas;
  std::vector<std::unique_ptr<ZBoolParameter>> m_channelVisibleParas;
  std::vector<std::unique_ptr<Z3DTransferFunctionParameter>> m_transferFuncParas;

  ZBoolParameter m_showXSlice;
  ZIntParameter m_xSlicePosition;
  ZBoolParameter m_showYSlice;
  ZIntParameter m_ySlicePosition;
  ZBoolParameter m_showZSlice;
  ZIntParameter m_zSlicePosition;
  std::vector<std::unique_ptr<ZColorMapParameter>> m_sliceColormaps;

  ZBoolParameter m_showObliqueSlice;
  ZVec3Parameter m_obliqueSliceNormal;
  ZFloatParameter m_obliqueSliceDistanceToOrigin;

  ZBoolParameter m_showObliqueSlice2;
  ZVec3Parameter m_obliqueSlice2Normal;
  ZFloatParameter m_obliqueSlice2DistanceToOrigin;

  ZBoolParameter m_showXSlice2;
  ZIntParameter m_xSlice2Position;
  ZBoolParameter m_showYSlice2;
  ZIntParameter m_ySlice2Position;
  ZBoolParameter m_showZSlice2;
  ZIntParameter m_zSlice2Position;

  ZEventListenerParameter m_leftMouseButtonPressEvent;
  ZEventListenerParameter m_contextMenuEvent;
  std::optional<glm::ivec2> m_mousePressStart;

  size_t m_imgObjId = 0;
  bool m_seedTraceToolEnabled = false;
  bool m_seedTraceInProgress = false;
  std::optional<size_t> m_seedTraceSourceImgObjId;
  size_t m_seedTraceSourceChannel = 0;

  bool m_channelRangeChanged = false;

  bool m_progressiveRendering = false;

  // Defer renderer progress reset to the start of process() to avoid
  // mutating renderer state mid-pass when invalidation arrives.
  bool m_resetProgressPending = false;

  // Cache effective global cuts intersected with this filter's world AABB to avoid redundant redraws
  bool m_cachedGlobalCutsInitialized = false;
  glm::vec2 m_cachedEffXCut{}; // [low, high] after clamping to axisAlignedBoundBox()
  glm::vec2 m_cachedEffYCut{};
  glm::vec2 m_cachedEffZCut{};
};

} // namespace nim
