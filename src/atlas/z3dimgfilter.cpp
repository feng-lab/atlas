#include "z3dimgfilter.h"
#include "z3dtraceview.h"
#include "zcommandlineflags.h"

#include "z3dgpuinfo.h"
#include "zbenchtimer.h"
#include "zeventlistenerparameter.h"
#include "zlog.h"
#include "z3drendertarget.h"
#include "z3drenderglobalstate.h"
#include "z3dexportcapacityerror.h"
#include "zmesh.h"
#include "zcancellation.h"
#include "zneuroglancerprecomputed.h"
#include "z3drenderervulkanbackend.h"
#include "zvulkandevice.h"
#include "zvulkanlinearscript.h"
#include "zvulkanresidencymanager.h"
#include "zvulkantexture.h"
#include "zexception.h"
#include <folly/ScopeGuard.h>
#include <glm/ext/matrix_projection.hpp>
#include <QMenu>
#include <QPushButton>
#include <algorithm>
#include <cmath>
#include <limits>
#include <memory>
#include <optional>
#include <utility>

ABSL_DECLARE_FLAG(bool, atlas_enable_benchmark_raw_mip_export);
ABSL_DECLARE_FLAG(bool, atlas_enable_benchmark_screen_space_sufficiency_audit);
ABSL_DECLARE_FLAG(bool, atlas_volume_rendering_analytic_ray_setup);

ABSL_DECLARE_FLAG(uint64_t, atlas_vk_residency_budget_bytes);

namespace nim {

// const size_t Z3DImgFilter::m_maxNumOfFullResolutionVolumeSlice = 6;

namespace {

// Keep the DoubleSpan scene and animation type. Other spans (such as cuts)
// can legitimately collapse to a single plane, but intensity scaling cannot.
class ChannelDisplayRange final : public ZDoubleSpanParameter
{
public:
  using ZDoubleSpanParameter::ZDoubleSpanParameter;

protected:
  void makeValid(glm::dvec2& value) const override
  {
    ZDoubleSpanParameter::makeValid(value);
    if (!(value.x < value.y)) {
      LOG(WARNING) << "Ignoring empty display range for " << name().toStdString();
      value = get();
    }
  }
};

Z3DPagingCacheBudget pagingCacheBudget(Z3DRendererBase& renderer)
{
  // The canonical GPU controls image fit and preview resolution. Each worker owns its cache allocations.
  const uint64_t memoryMiB = Z3DGpuInfo::instance().gpuMemoryCapacityMB();
  if (renderer.activeBackend() == RenderBackend::Vulkan) {
    const auto& device = renderer.scratchPool().ensureVulkanDevice();
    const auto& broker = device.residencyManager();
    const uint64_t budget = broker.effectiveBrokerBudgetBytes();
    // A strict reserve can consume the entire budget. Use the lowest tier until an allocation is requested.
    const bool exhausted = budget == 0 && broker.strictBudgetActive();
    return Z3DPagingCacheBudget::fromDevice(exhausted ? 0 : memoryMiB, budget, device.maxMemoryAllocationSize());
  }

  // Preserve the shared explicit cache tier override for OpenGL.
  const uint64_t cap = absl::GetFlag(FLAGS_atlas_vk_residency_budget_bytes);
  return Z3DPagingCacheBudget::fromDevice(memoryMiB, cap, std::numeric_limits<uint64_t>::max());
}

constexpr double kPresetDomainMin = 0.0;
constexpr double kPresetDomainMax = 1.0;
constexpr uint32_t kSliceColormapLutWidth = 256u;
constexpr double kEmPresetOpaqueThreshold = 4.5 / 255.0;

[[nodiscard]] double emPresetOpaqueThreshold(uint32_t lutWidth)
{
  (void)lutWidth;
  return kEmPresetOpaqueThreshold;
}

[[nodiscard]] glm::col4 emPresetOpaqueColor(const col4& channelColor)
{
  return glm::col4(channelColor.r, channelColor.g, channelColor.b, 255);
}

[[nodiscard]] std::vector<ZColorMapKey> emPresetKeys(uint32_t lutWidth, const glm::col4& channelColor)
{
  const double threshold = emPresetOpaqueThreshold(lutWidth);
  const glm::col4 transparentBlack(0, 0, 0, 0);
  const glm::col4 opaqueBlack(0, 0, 0, 255);
  return {ZColorMapKey(kPresetDomainMin, transparentBlack),
          ZColorMapKey(threshold, transparentBlack, opaqueBlack),
          ZColorMapKey(kPresetDomainMax, glm::col4(channelColor.r, channelColor.g, channelColor.b, 255))};
}

[[nodiscard]] bool hasCollapsedAxis(const glm::vec3& scale, bool is2D = false)
{
  // An animated mirror can pass through zero. Every nonzero scale, including a negative one, is valid.
  return scale.x == 0.f || scale.y == 0.f || (!is2D && scale.z == 0.f);
}

[[nodiscard]] glm::mat4 localToTexMatrix(const glm::vec3& coordLuf, const glm::vec3& coordRdb)
{
  const glm::vec3 extent = coordRdb - coordLuf;
  CHECK(std::abs(extent.x) > 1e-6f && std::abs(extent.y) > 1e-6f && std::abs(extent.z) > 1e-6f)
    << "Invalid image physical extent for analytic ray setup: (" << extent.x << ", " << extent.y << ", " << extent.z
    << ")";
  const glm::vec3 invExtent = 1.0f / extent;

  glm::mat4 transform(1.0f);
  transform[0][0] = invExtent.x;
  transform[1][1] = invExtent.y;
  transform[2][2] = invExtent.z;
  transform[3] = glm::vec4(-coordLuf * invExtent, 1.0f);
  return transform;
}

} // namespace

Z3DImgFilter::Z3DImgFilter(Z3DGlobalParameters& globalParas, QObject* parent)
  : Z3DBoundedFilter(globalParas, parent)
  , m_imgRaycasterRenderer(m_rendererBase)
  , m_imgSliceRenderer(m_rendererBase)
  , m_textureCopyRenderer(m_rendererBase)
  , m_stayOnTop("Stay On Top", false)
  , m_fullResolutionRendering("Full Resolution Rendering", false)
  , m_highPrecisionPagedInterpolation("High-precision paged interpolation", false)
  , m_raycasterCompositingMode("Compositing")
  , m_raycasterSamplingRate("Sampling Rate", 2.f, 0.01f, 20.f)
  , m_raycasterIsoValue("ISO Value", 0.5f, 0.0f, 1.0f)
  , m_raycasterLocalMIPThreshold("Local MIP Threshold", 0.8f, 0.01f, 1.f)
  , m_numParas(0)
  //, m_interactionDownsample("Interaction Downsample", 1, 1, 16)
  //, m_smoothInteraction("Smooth Interaction", true)
  //, m_FRVolumeSlices(m_maxNumOfFullResolutionVolumeSlice)
  //, m_FRVolumeSlicesValidState(m_maxNumOfFullResolutionVolumeSlice, false)
  //, m_useFRVolumeSlice("Use Full Resolution Volume Slice", true)
  , m_showXSlice("Show X Slice", false)
  , m_xSlicePosition("X Slice Position", 0, 0, 1)
  , m_showYSlice("Show Y Slice", false)
  , m_ySlicePosition("Y Slice Position", 0, 0, 1)
  , m_showZSlice("Show Z Slice", false)
  , m_zSlicePosition("Z Slice Position", 0, 0, 1)
  , m_showObliqueSlice("Show Oblique Slice", false)
  , m_obliqueSliceNormal("Oblique Slice Normal", glm::vec3(1, 1, 0), glm::vec3(-1, -1, -1), glm::vec3(1, 1, 1))
  , m_obliqueSliceDistanceToOrigin("Oblique Slice Distance to Origin", 0, 0, 0)
  , m_showObliqueSlice2("Show Oblique Slice 2", false)
  , m_obliqueSlice2Normal("Oblique Slice 2 Normal", glm::vec3(1, 1, 0), glm::vec3(-1, -1, -1), glm::vec3(1, 1, 1))
  , m_obliqueSlice2DistanceToOrigin("Oblique Slice 2 Distance to Origin", 0, 0, 0)
  , m_showXSlice2("Show X Slice 2", false)
  , m_xSlice2Position("X Slice 2 Position", 0, 0, 1)
  , m_showYSlice2("Show Y Slice 2", false)
  , m_ySlice2Position("Y Slice 2 Position", 0, 0, 1)
  , m_showZSlice2("Show Z Slice 2", false)
  , m_zSlice2Position("Z Slice 2 Position", 0, 0, 1)
  , m_leftMouseButtonPressEvent("Left Mouse Button Pressed", false)
  , m_contextMenuEvent("Context Menu", false)
{
  m_baseBoundBoxRenderer.setFollowSupersampling(false);
  m_textureCopyRenderer.setDiscardTransparent(true);

  updateRaycasterSamplingRate();
  updateRaycasterIsoValue();
  updateRaycasterLocalMIPThreshold();

  connect(&m_raycasterSamplingRate, &ZFloatParameter::valueChanged, this, &Z3DImgFilter::updateRaycasterSamplingRate);
  connect(&m_raycasterIsoValue, &ZFloatParameter::valueChanged, this, &Z3DImgFilter::updateRaycasterIsoValue);
  connect(&m_raycasterLocalMIPThreshold,
          &ZFloatParameter::valueChanged,
          this,
          &Z3DImgFilter::updateRaycasterLocalMIPThreshold);

  m_raycasterCompositingMode.clearOptions();
  m_raycasterCompositingMode.addOptionsWithData(
    std::make_pair(QStringLiteral("Direct Volume Rendering"),
                   static_cast<int>(ImgCompositingMode::DirectVolumeRendering)),
    std::make_pair(QStringLiteral("Maximum Intensity Projection"),
                   static_cast<int>(ImgCompositingMode::MaximumIntensityProjection)),
    std::make_pair(QStringLiteral("MIP Opaque"), static_cast<int>(ImgCompositingMode::MIPOpaque)),
    std::make_pair(QStringLiteral("Local MIP"), static_cast<int>(ImgCompositingMode::LocalMIP)),
    std::make_pair(QStringLiteral("Local MIP Opaque"), static_cast<int>(ImgCompositingMode::LocalMIPOpaque)),
    std::make_pair(QStringLiteral("ISO Surface"), static_cast<int>(ImgCompositingMode::IsoSurface)),
    std::make_pair(QStringLiteral("X Ray"), static_cast<int>(ImgCompositingMode::XRay)));
  m_raycasterCompositingMode.select(QStringLiteral("MIP Opaque"));
  m_raycasterCompositingMode.setDescription(
    QStringLiteral("Volume compositing mode. ISO Surface uses 'ISO Value'; MIP/Local MIP emphasize bright voxels;"
                   " Direct Volume Rendering integrates color/opacity; X-Ray is a fast approximant."));

  updateRaycasterCompositingMode();
  connect(&m_raycasterCompositingMode,
          &ZStringIntOptionParameter::valueChanged,
          this,
          &Z3DImgFilter::updateRaycasterCompositingMode);

  addParameter(m_stayOnTop);
  m_stayOnTop.setDescription(QStringLiteral("Render this volume layer on top of other geometry."));
  addParameter(m_fullResolutionRendering);
  m_fullResolutionRendering.setDescription(
    QStringLiteral("Render at full resolution instead of adaptive downsampling (higher quality, slower)."));
  m_highPrecisionPagedInterpolation.setDescription(
    QStringLiteral("Interpolate eight neighboring voxels explicitly. This improves selection between nearly equal "
                   "peaks at different depths and can slow rendering."));
  // Update the shared image before addParameter invalidates progressive ray and slice results for every eye.
  connect(&m_highPrecisionPagedInterpolation, &ZBoolParameter::valueChanged, this, [this]() {
    // The filter can hold settings before an image is loaded. setData also applies the current choice.
    if (m_3dImg) {
      m_3dImg->setHighPrecisionPagedInterpolation(m_highPrecisionPagedInterpolation.get());
    }
  });
  addParameter(m_highPrecisionPagedInterpolation);
  connect(this, &Z3DBoundedFilter::rendererCoordTransformChanged, this, &Z3DImgFilter::changeCoordTransform);
  //  connect(&m_globalParameters.interactionHandler,
  //          &Z3DTrackballInteractionHandler::enterInteractionMode,
  //          this,
  //          &Z3DImgFilter::enterFastMode);
  //  connect(&m_globalParameters.interactionHandler,
  //          &Z3DTrackballInteractionHandler::exitInteractionMode,
  //          this,
  //          &Z3DImgFilter::exitFastMode);

  // addParameter(m_interactionDownsample);
  // addParameter(m_smoothInteraction);

  // renderer-owned targets will be sized on demand

  // layer, block-id, and progressive render targets are now owned by renderers

  markTargetsInvalid();
  connect(&m_visible, &ZBoolParameter::boolChanged, this, &Z3DImgFilter::onVisibilityChanged);

  m_obliqueSliceNormal.setNameForEachValue({"x", "y", "z"});
  m_obliqueSlice2Normal.setNameForEachValue({"x", "y", "z"});

  // addParameter(m_useFRVolumeSlice);
  addParameter(m_showXSlice);
  m_showXSlice.setDescription(QStringLiteral("Toggle orthogonal X slice visibility."));
  addParameter(m_xSlicePosition);
  m_xSlicePosition.setDescription(QStringLiteral("Normalized X slice position (0..1)."));
  addParameter(m_showYSlice);
  m_showYSlice.setDescription(QStringLiteral("Toggle orthogonal Y slice visibility."));
  addParameter(m_ySlicePosition);
  m_ySlicePosition.setDescription(QStringLiteral("Normalized Y slice position (0..1)."));
  addParameter(m_showZSlice);
  m_showZSlice.setDescription(QStringLiteral("Toggle orthogonal Z slice visibility."));
  addParameter(m_zSlicePosition);
  m_zSlicePosition.setDescription(QStringLiteral("Normalized Z slice position (0..1)."));
  addParameter(m_showObliqueSlice);
  m_showObliqueSlice.setDescription(QStringLiteral("Toggle an arbitrary oblique slice plane."));
  addParameter(m_obliqueSliceNormal);
  m_obliqueSliceNormal.setDescription(QStringLiteral("Oblique slice plane normal (unit vector)."));
  addParameter(m_obliqueSliceDistanceToOrigin);
  m_obliqueSliceDistanceToOrigin.setDescription(QStringLiteral("Signed distance from origin for oblique slice plane."));
  addParameter(m_showObliqueSlice2);
  m_showObliqueSlice2.setDescription(QStringLiteral("Toggle a second oblique slice plane."));
  addParameter(m_obliqueSlice2Normal);
  m_obliqueSlice2Normal.setDescription(QStringLiteral("Second oblique slice plane normal (unit vector)."));
  addParameter(m_obliqueSlice2DistanceToOrigin);
  m_obliqueSlice2DistanceToOrigin.setDescription(
    QStringLiteral("Signed distance from origin for second oblique slice plane."));
  addParameter(m_showXSlice2);
  m_showXSlice2.setDescription(QStringLiteral("Toggle second X slice visibility."));
  addParameter(m_xSlice2Position);
  m_xSlice2Position.setDescription(QStringLiteral("Normalized second X slice position (0..1)."));
  addParameter(m_showYSlice2);
  m_showYSlice2.setDescription(QStringLiteral("Toggle second Y slice visibility."));
  addParameter(m_ySlice2Position);
  m_ySlice2Position.setDescription(QStringLiteral("Normalized second Y slice position (0..1)."));
  addParameter(m_showZSlice2);
  m_showZSlice2.setDescription(QStringLiteral("Toggle second Z slice visibility."));
  addParameter(m_zSlice2Position);
  m_zSlice2Position.setDescription(QStringLiteral("Normalized second Z slice position (0..1)."));

  connect(&m_showXSlice, &ZBoolParameter::valueChanged, this, &Z3DImgFilter::adjustWidget);
  connect(&m_showYSlice, &ZBoolParameter::valueChanged, this, &Z3DImgFilter::adjustWidget);
  connect(&m_showZSlice, &ZBoolParameter::valueChanged, this, &Z3DImgFilter::adjustWidget);
  connect(&m_showObliqueSlice, &ZBoolParameter::valueChanged, this, &Z3DImgFilter::adjustWidget);
  connect(&m_showObliqueSlice2, &ZBoolParameter::valueChanged, this, &Z3DImgFilter::adjustWidget);
  connect(&m_showXSlice2, &ZBoolParameter::valueChanged, this, &Z3DImgFilter::adjustWidget);
  connect(&m_showYSlice2, &ZBoolParameter::valueChanged, this, &Z3DImgFilter::adjustWidget);
  connect(&m_showZSlice2, &ZBoolParameter::valueChanged, this, &Z3DImgFilter::adjustWidget);

  // connect(&m_xSlicePosition, &ZIntParameter::valueChanged, this, &Z3DImgFilter::invalidateFRVolumeXSlice);
  // connect(&m_ySlicePosition, &ZIntParameter::valueChanged, this, &Z3DImgFilter::invalidateFRVolumeYSlice);
  // connect(&m_zSlicePosition, &ZIntParameter::valueChanged, this, &Z3DImgFilter::invalidateFRVolumeZSlice);
  // connect(&m_xSlice2Position, &ZIntParameter::valueChanged, this, &Z3DImgFilter::invalidateFRVolumeXSlice2);
  // connect(&m_ySlice2Position, &ZIntParameter::valueChanged, this, &Z3DImgFilter::invalidateFRVolumeXSlice2);
  // connect(&m_zSlice2Position, &ZIntParameter::valueChanged, this, &Z3DImgFilter::invalidateFRVolumeXSlice2);

  m_leftMouseButtonPressEvent.listenTo("trace", Qt::LeftButton, Qt::NoModifier, QEvent::MouseButtonPress);
  m_leftMouseButtonPressEvent.listenTo("trace", Qt::LeftButton, Qt::NoModifier, QEvent::MouseButtonRelease);
  connect(&m_leftMouseButtonPressEvent,
          &ZEventListenerParameter::mouseEventTriggered,
          this,
          &Z3DImgFilter::leftMouseButtonPressed);
  addEventListener(m_leftMouseButtonPressEvent);

  m_contextMenuEvent.listenToContextMenuEvent();
  connect(&m_contextMenuEvent,
          &ZEventListenerParameter::contextMenuEventTriggered,
          this,
          &Z3DImgFilter::contextMenuEvent);
  addEventListener(m_contextMenuEvent);

  m_boundBoxLineWidth.set(1);
  m_boundBoxMode.select("Bound Box");

  addParameter(m_raycasterCompositingMode);
  addParameter(m_raycasterIsoValue);
  addParameter(m_raycasterLocalMIPThreshold);
  addParameter(m_raycasterSamplingRate);
  m_raycasterSamplingRate.setDescription(
    QStringLiteral("Higher values sample the volume more densely and can make rendering slower."));

  fullResolutionRenderingToggled();
  connect(&m_fullResolutionRendering,
          &ZBoolParameter::valueChanged,
          this,
          &Z3DImgFilter::fullResolutionRenderingToggled);

  adjustWidget();

  m_numParas = m_parameters.size();

  for (auto* para : m_globalParameters.parameters()) {
    connect(para, &ZParameter::valueChanged, this, &Z3DBoundedFilter::invalidateResult);
  }
}

Z3DImgFilter::~Z3DImgFilter()
{
  // Z3DImg owns Vulkan paging caches (managed textures) via destruction callbacks.
  // Those caches are pinned per submission by the Vulkan backend; ensure all in-flight
  // work and post-fence unpin callbacks have drained before m_3dImg is destroyed.
  m_rendererBase.flushVulkanWorkForTeardown("Z3DImgFilter::~Z3DImgFilter");
}

void Z3DImgFilter::switchRendererBackend(RenderBackend backend)
{
  Z3DBoundedFilter::switchRendererBackend(backend);
  if (m_3dImg) {
    m_3dImg->switchRendererBackend(m_rendererBase.activeBackend(), pagingCacheBudget(m_rendererBase));
  }
}

void Z3DImgFilter::setData(const ZImgPack& imgPack)
{
  cancelMouseGesture();

  if (m_widgetsGroup) {
    for (const auto& para : m_channelVisibleParas) {
      m_widgetsGroup->removeChild(*para);
    }
    for (const auto& para : m_doubleChannelRangeParas) {
      m_widgetsGroup->removeChild(*para);
    }
    for (const auto& para : m_transferFuncParas) {
      m_widgetsGroup->removeChild(*para);
    }
    for (const auto& cm : m_sliceColormaps) {
      m_widgetsGroup->removeChild(*cm);
    }
  }
  while (m_numParas < m_parameters.size()) {
    removeParameter(*m_parameters[m_numParas]);
  }

  // Header generation can run before a replacement is attached. A 2D
  // replacement has no slice attachment at all.
  const auto detachImage = [this]() {
    // The source pack can outlive this attachment and still serve other views.
    for (auto& connection : m_imgPackConnections) {
      QObject::disconnect(connection);
      connection = {};
    }
    m_imgRaycasterRenderer.detachImage();
    m_imgSliceRenderer.detachImage();
    m_3dImg.reset();
    m_imgPackOverride.reset();
    m_channelVisibleParas.clear();
    m_transferFuncParas.clear();
    m_sliceColormaps.clear();
    m_doubleChannelRangeParas.clear();
  };
  try {
    // Z3DImg holds a reference to the provided ZImgPack, so any adapter pack
    // must live as long as m_3dImg.
    // For Vulkan, ensure any in-flight submissions have released their residency pins
    // before destroying the previous Z3DImg (owner-release triggers residency cleanup).
    m_rendererBase.flushVulkanWorkForTeardown("Z3DImgFilter::setData");
    detachImage();
    const ZImgPack* packFor3D = &imgPack;
    if (imgPack.isNeuroglancerPrecomputed()) {
      auto vol = imgPack.neuroglancerVolumeShared();
      if (vol->isSegmentation()) {
        m_imgPackOverride = imgPack.makeNeuroglancerSegmentationRgbFor3D();
        CHECK(m_imgPackOverride);
        packFor3D = m_imgPackOverride.get();
        LOG(INFO) << "Neuroglancer segmentation: using RGB adapter pack for 3D visualization.";
      }
    }

    // For datasets that provide physical voxel spacing, initialize the coordinate transform
    // scale from voxel-size *ratios* (unitless). This improves both visual aspect and paging
    // LOD behavior for anisotropic volumes (e.g. Z resolution coarser than XY).
    //
    // Only apply this auto-scale when the user has not customized the scale (or the current
    // scale is the one we previously auto-applied).
    const glm::vec3 currentScale = m_rendererParameters.coordTransform.scale();
    const bool isDefaultScale = glm::all(glm::epsilonEqual(currentScale, glm::vec3(1.f), 1e-6f));
    const bool isPreviousAutoScale =
      m_hasAutoVoxelAspectScale && glm::all(glm::epsilonEqual(currentScale, m_autoVoxelAspectScale, 1e-6f));
    if (isDefaultScale || isPreviousAutoScale) {
      const ZImgInfo& info = packFor3D->imgInfo();
      if (info.voxelSizeUnit != VoxelSizeUnit::none && std::isfinite(info.voxelSizeX) &&
          std::isfinite(info.voxelSizeY) && std::isfinite(info.voxelSizeZ) && info.voxelSizeX > 0.0 &&
          info.voxelSizeY > 0.0 && info.voxelSizeZ > 0.0) {
        const double xy = std::max(info.voxelSizeX, info.voxelSizeY);
        const double zOverXY = info.voxelSizeZ / xy;
        if (std::isfinite(zOverXY) && zOverXY > 0.0) {
          const glm::vec3 suggestedScale(1.f, 1.f, static_cast<float>(zOverXY));
          m_hasAutoVoxelAspectScale = true;
          m_autoVoxelAspectScale = suggestedScale;
          m_rendererParameters.coordTransform.setScale(suggestedScale);
          LOG(INFO) << fmt::format("3D: using voxel-size aspect ratio for coordTransform scale: "
                                   "voxelSize=({:.6g},{:.6g},{:.6g}) -> scale=(1,1,{:.6g})",
                                   info.voxelSizeX,
                                   info.voxelSizeY,
                                   info.voxelSizeZ,
                                   zOverXY);
        }
      }
    }

    glm::dvec2 limits(packFor3D->rangeMin(), packFor3D->rangeMax());
    if (!std::isfinite(limits.x) || !std::isfinite(limits.y) || limits.x > limits.y) {
      throw ZException("The image has invalid intensity bounds.");
    }
    // A constant floating-point image has only one measured value. Keep
    // the normalized interval available and include the measured value.
    if (limits.x == limits.y) {
      limits = {std::min(0., limits.x), std::max(1., limits.y)};
    }
    glm::dvec2 initialRange = limits;
    if (packFor3D->imgInfo().isType<uint8_t>()) {
      initialRange = {0., 255.};
    } else {
      if (packFor3D->hasMinMax() && packFor3D->maxIntensity() > packFor3D->minIntensity()) {
        initialRange = {packFor3D->minIntensity(), packFor3D->maxIntensity()};
      }
      initialRange.x += (initialRange.y - initialRange.x) * 0.02;
      if (!(initialRange.x < initialRange.y)) {
        throw ZException("The image intensity range cannot be represented.");
      }
    }
    const std::vector<glm::dvec2> drs(packFor3D->imgInfo().numChannels, initialRange);

    // Paging needs nonzero spacing even when attaching an image mid-animation. Initialize the hidden
    // image with unit spacing until changeCoordTransform() supplies its first non-collapsed scale.
    const auto scale = m_rendererParameters.coordTransform.scale();
    m_3dImg = std::make_unique<Z3DImg>(*packFor3D,
                                       hasCollapsedAxis(scale) ? glm::vec3(1.f) : scale,
                                       drs,
                                       pagingCacheBudget(m_rendererBase));
    m_3dImg->setHighPrecisionPagedInterpolation(m_highPrecisionPagedInterpolation.get());
    updateBlockIDTarget();

    // Layer target channel depth managed inside renderers now
    m_fullResolutionRendering.set(!m_3dImg->isVolumeDownsampled());
    m_fullResolutionRendering.setEnabled(m_3dImg->isVolumeDownsampled());
    m_highPrecisionPagedInterpolation.setVisible(m_3dImg->isVolumeDownsampled() && m_3dImg->is3DData());
    // m_smoothInteraction.setVisible(m_3dImg->isVolumeDownsampled());

    for (size_t c = 0; c < m_3dImg->numChannels(); ++c) {
      m_sliceColormaps.emplace_back(
        std::make_unique<ZColorMapParameter>(QString("Slice Channel %1 Colormap").arg(c + 1)));
      m_sliceColormaps[c]->get().reset(
        0.0,
        1.0,
        QColor(0, 0, 0),
        QColor(m_3dImg->channelColor(c).r, m_3dImg->channelColor(c).g, m_3dImg->channelColor(c).b));
      m_doubleChannelRangeParas.emplace_back(
        std::make_unique<ChannelDisplayRange>(QString("Channel %1 Display Range").arg(c + 1),
                                              drs[c],
                                              limits.x,
                                              limits.y));
      m_doubleChannelRangeParas.back()->setStyle("SPINBOX");
      if (packFor3D->imgInfo().voxelFormat != VoxelFormat::Float) {
        m_doubleChannelRangeParas.back()->setDecimal(0);
        m_doubleChannelRangeParas.back()->setSingleStep(1);
      }
      connect(m_doubleChannelRangeParas[c].get(),
              &ZDoubleSpanParameter::valueChanged,
              this,
              &Z3DImgFilter::channelRangeChanged);
    }
    channelRangeChanged();

    bool is2DImage = m_3dImg->is2DData();
    glm::uvec3 volDim = m_3dImg->dimensions();
    m_xCut.setRange(0, volDim.x);
    m_xCut.set(m_xCut.range());
    m_yCut.setRange(0, volDim.y);
    m_yCut.set(m_yCut.range());
    m_zCut.setRange(0, volDim.z);
    m_zCut.set(m_zCut.range());

    m_obliqueSliceDistanceToOrigin.setRange(-glm::length(glm::vec3(volDim.x, volDim.y, volDim.z)),
                                            glm::length(glm::vec3(volDim.x, volDim.y, volDim.z)));
    m_obliqueSlice2DistanceToOrigin.setRange(-glm::length(glm::vec3(volDim.x, volDim.y, volDim.z)),
                                             glm::length(glm::vec3(volDim.x, volDim.y, volDim.z)));

    m_rendererParameters.coordTransform.setRotationCenter(glm::vec3(volDim.x, volDim.y, volDim.z) / 2.f);

    m_zSlicePosition.setRange(0, volDim.z - 1);
    m_ySlicePosition.setRange(0, volDim.y - 1);
    m_xSlicePosition.setRange(0, volDim.x - 1);
    m_zSlice2Position.setRange(0, volDim.z - 1);
    m_ySlice2Position.setRange(0, volDim.y - 1);
    m_xSlice2Position.setRange(0, volDim.x - 1);
    // invalidateAllFRVolumeSlices();
    // m_useFRVolumeSlice.set(!is2DImage);
    // m_useFRVolumeSlice.setVisible(!is2DImage);
    m_showXSlice.set(false);
    m_showYSlice.set(false);
    m_showZSlice.set(false);
    m_showObliqueSlice.set(false);
    m_showObliqueSlice2.set(false);
    m_showXSlice2.set(false);
    m_showYSlice2.set(false);
    m_showZSlice2.set(false);
    m_showXSlice.setVisible(!is2DImage);
    m_showYSlice.setVisible(!is2DImage);
    m_showZSlice.setVisible(!is2DImage);
    m_showObliqueSlice.setVisible(!is2DImage);
    m_showObliqueSlice2.setVisible(!is2DImage);
    m_showXSlice2.setVisible(!is2DImage);
    m_showYSlice2.setVisible(!is2DImage);
    m_showZSlice2.setVisible(!is2DImage);

    m_imgRaycasterRenderer.setData(*m_3dImg);

    std::vector<bool> channelVisibilities;
    channelVisibilities.reserve(m_3dImg->numChannels());
    std::vector<Z3DTransferFunction*> transferFunctions;
    transferFunctions.reserve(m_3dImg->numChannels());

    for (size_t c = 0; c < m_3dImg->numChannels(); ++c) {
      auto visiblePara = std::make_unique<ZBoolParameter>(QString("Show Channel %1").arg(c + 1), true);
      channelVisibilities.push_back(visiblePara->get());
      connect(visiblePara.get(), &ZBoolParameter::boolChanged, this, [this, c](bool value) {
        m_imgRaycasterRenderer.setChannelVisibility(c, value);
        invalidateResult();
      });
      m_channelVisibleParas.emplace_back(std::move(visiblePara));

      auto transferPara = std::make_unique<Z3DTransferFunctionParameter>(QString("Transfer Function %1").arg(c + 1));
      transferPara->setMinMaxIntensity(m_3dImg->displayRange(c).x, m_3dImg->displayRange(c).y);
      transferFunctions.push_back(&transferPara->get());

      auto& transferFunction = transferPara->get();
      transferFunction.reset(0.0,
                             1.0,
                             glm::vec4(0.f),
                             glm::vec4(m_3dImg->channelColor(c).r / 255.,
                                       m_3dImg->channelColor(c).g / 255.,
                                       m_3dImg->channelColor(c).b / 255.,
                                       1.f));
      transferFunction.captureDefaultFromCurrent();
      if (false) {
        transferFunction.addKey(ZColorMapKey(0.001, glm::vec4(0.01f, 0.01f, 0.01f, 0.0f)));
        transferFunction.addKey(ZColorMapKey(0.01, glm::vec4(0.01f, 0.01f, 0.01f, 1.0f)));
      }

      m_transferFuncParas.emplace_back(std::move(transferPara));
    }

    m_imgRaycasterRenderer.setChannelVisibilities(channelVisibilities);
    m_imgRaycasterRenderer.setTransferFunctions(transferFunctions);

    if (!is2DImage) {
      m_imgSliceRenderer.setData(*m_3dImg, m_sliceColormaps);
    }

    updateBoundBox();
  }
  catch (const ZException& e) {
    detachImage();
    LOG(ERROR) << e.what();
    Q_EMIT renderingError(QString("import 3d img error: %1").arg(e.what()));
  }
  catch (const std::exception& e) {
    detachImage();
    LOG(ERROR) << e.what();
    Q_EMIT renderingError(QString("import 3d img error: %1").arg(e.what()));
  }

  // Publish controls only after both renderers have accepted the image.
  // A failed attachment cannot service channel visibility changes.
  if (m_3dImg) {
    for (const auto& para : m_channelVisibleParas) {
      addParameter(*para);
    }
    for (const auto& para : m_doubleChannelRangeParas) {
      addParameter(*para);
    }
    for (const auto& para : m_transferFuncParas) {
      addParameter(*para);
    }
    for (const auto& cm : m_sliceColormaps) {
      addParameter(*cm);
    }

    if (m_widgetsGroup) {
      for (const auto& para : m_channelVisibleParas) {
        m_widgetsGroup->addChild(*para, 2);
      }
      for (const auto& para : m_doubleChannelRangeParas) {
        m_widgetsGroup->addChild(*para, 3);
      }
      for (const auto& para : m_transferFuncParas) {
        m_widgetsGroup->addChild(*para, 3);
      }
      for (const auto& cm : m_sliceColormaps) {
        m_widgetsGroup->addChild(*cm, 11);
      }
      m_widgetsGroup->emitWidgetsGroupChangedSignal();
    }

    m_imgPackConnections = {connect(this, &Z3DImgFilter::showImgContextMenu, &imgPack, &ZImgPack::show3DImgContextMenu),
                            connect(&imgPack, &ZImgPack::enterSubregionView, this, &Z3DImgFilter::enterSubregionView),
                            connect(&imgPack, &ZImgPack::exitSubregionView, this, &Z3DImgFilter::exitSubregionView)};
    for (const auto& connection : m_imgPackConnections) {
      CHECK(connection);
    }
  } else if (m_widgetsGroup) {
    m_widgetsGroup->emitWidgetsGroupChangedSignal();
  }

#ifdef NO // ATLAS_DEBUG_VERSION
  // Reset cached global cuts since our bounds may have changed with new data
  m_cachedGlobalCutsInitialized = false;
  debugSetInvalidateReason("setData");
#endif
  invalidateResult();
}

std::shared_ptr<ZWidgetsGroup> Z3DImgFilter::widgetsGroup()
{
  if (!m_widgetsGroup) {
    m_widgetsGroup = std::make_shared<ZWidgetsGroup>("Img", 1);
    m_applyEmPresetButton = new QPushButton(QStringLiteral("Apply EM Preset"));
    m_applyEmPresetButton->setToolTip(
      QStringLiteral("Rewrite the current transfer functions and slice colormaps for EM-style grayscale rendering, "
                     "and switch the volume renderer to Direct Volume Rendering: "
                     "intensity 0 becomes transparent and non-zero values become opaque."));
    connect(m_applyEmPresetButton, &QPushButton::clicked, this, &Z3DImgFilter::applyEmVisualizationPreset);

    m_widgetsGroup->addChild(m_visible, 1);
    m_widgetsGroup->addChild(m_stayOnTop, 1);
    m_widgetsGroup->addChild(m_fullResolutionRendering, 1);
    m_widgetsGroup->addChild(m_highPrecisionPagedInterpolation, 1);
    // m_widgetsGroup->addChild(m_smoothInteraction, 1);

    for (const auto& para : m_channelVisibleParas) {
      m_widgetsGroup->addChild(*para, 2);
    }
    m_widgetsGroup->addChild(*m_applyEmPresetButton, 3);
    for (const auto& para : m_doubleChannelRangeParas) {
      m_widgetsGroup->addChild(*para, 3);
    }
    for (const auto& para : m_transferFuncParas) {
      m_widgetsGroup->addChild(*para, 3);
    }
    m_widgetsGroup->addChild(m_raycasterCompositingMode, 4);
    m_widgetsGroup->addChild(m_raycasterIsoValue, 4);
    m_widgetsGroup->addChild(m_raycasterLocalMIPThreshold, 4);
    m_widgetsGroup->addChild(m_raycasterSamplingRate, 15);

    m_widgetsGroup->addChild(m_xCut, 12);
    m_widgetsGroup->addChild(m_yCut, 12);
    m_widgetsGroup->addChild(m_zCut, 12);
    m_widgetsGroup->addChild(m_boundBoxMode, 13);
    m_widgetsGroup->addChild(m_boundBoxLineWidth, 13);
    m_widgetsGroup->addChild(m_boundBoxLineColor, 13);
    m_widgetsGroup->addChild(m_selectionLineWidth, 17);
    m_widgetsGroup->addChild(m_selectionLineColor, 17);
    m_widgetsGroup->addChild(m_manipulatorSize, 17);
    // m_widgetsGroup->addChild(m_interactionDownsample, 19);
    m_widgetsGroup->addChild(m_rendererParameters.coordTransform, 1);

    const std::vector<ZParameter*>& paras = parameters();
    for (auto para : paras) {
      if (para->name().contains("Slice") && !para->name().endsWith("2") && !para->name().endsWith("2 Position") &&
          !para->name().endsWith("2 Normal") && !para->name().endsWith("2 Distance to Origin")) {
        m_widgetsGroup->addChild(*para, 11);
      } else if (para->name().contains("Slice")) {
        m_widgetsGroup->addChild(*para, 19);
      }
    }
    m_widgetsGroup->setBasicAdvancedCutoff(14);
  }
  return m_widgetsGroup;
}

void Z3DImgFilter::applyEmVisualizationPreset()
{
  if (!m_3dImg) {
    return;
  }

  CHECK_EQ(m_transferFuncParas.size(), m_3dImg->numChannels())
    << "EM preset: transfer-function count does not match image channel count";
  CHECK_EQ(m_sliceColormaps.size(), m_3dImg->numChannels())
    << "EM preset: slice-colormap count does not match image channel count";

  for (size_t c = 0; c < m_3dImg->numChannels(); ++c) {
    const glm::col4 channelColor = emPresetOpaqueColor(m_3dImg->channelColor(c));
    m_transferFuncParas[c]->get().setKeys(emPresetKeys(m_transferFuncParas[c]->get().dimensions().x, channelColor));
    m_sliceColormaps[c]->get().setKeys(emPresetKeys(kSliceColormapLutWidth, channelColor));
  }

  m_raycasterCompositingMode.select(QStringLiteral("Direct Volume Rendering"));
}

bool Z3DImgFilter::isReady(Z3DEye eye) const
{
  return Z3DBoundedFilter::isReady(eye) && m_visible.get() && m_3dImg &&
         !hasCollapsedAxis(m_rendererParameters.coordTransform.scale(), m_3dImg->is2DData());
}

void Z3DImgFilter::emitPendingPagingWarning() const
{
  if (!m_3dImg) {
    return;
  }

  // Never retry a failed read as a smaller region, even if another channel
  // also exceeded the cache capacity during this pass.
  const auto capacityWarning = m_3dImg->takePendingSliceCapacityWarning();
  if (auto warning = m_3dImg->takePendingPagingWarning()) {
    if (!m_progressiveRendering) {
      throw ZException(*warning);
    }
    Q_EMIT deferredRenderingWarning(QString::fromStdString(*warning));
  }
  if (capacityWarning) {
    if (!m_progressiveRendering) {
      throw Z3DExportCapacityError(*capacityWarning);
    }
    LOG(WARNING) << *capacityWarning << " Using preview samples for unmapped blocks.";
  }
}

bool Z3DImgFilter::hasOpaque(Z3DEye eye) const
{
  return hasSlices() && m_opaqueValid[eye];
}

void Z3DImgFilter::renderOpaque(Z3DEye eye)
{
  if (!m_opaqueValid[eye]) {
    return;
  }

  if (m_rendererBase.activeBackend() == RenderBackend::Vulkan) {
    const auto& lease = m_opaqueTargets[eye];
    if (!lease || !lease.hasVulkanImage()) {
      return;
    }
    AttachmentHandle colorHandle;
    colorHandle.backend = RenderBackend::Vulkan;
    colorHandle.index = 0;
    colorHandle.id = reinterpret_cast<uint64_t>(lease.colorAttachment(0));

    AttachmentHandle depthHandle;
    depthHandle.backend = RenderBackend::Vulkan;
    depthHandle.index = 0;
    depthHandle.id = reinterpret_cast<uint64_t>(lease.depthAttachmentTexture());

    m_textureCopyRenderer.setSourceAttachments(colorHandle, depthHandle);
    m_rendererBase.renderVulkan(eye, m_textureCopyRenderer);
    return;
  }

  const auto& target = opaqueTarget(eye);
  m_textureCopyRenderer.setColorTexture(target.attachment(GL_COLOR_ATTACHMENT0));
  m_textureCopyRenderer.setDepthTexture(target.attachment(GL_DEPTH_ATTACHMENT));
  m_rendererBase.render(eye, m_textureCopyRenderer);
}

bool Z3DImgFilter::hasTransparent(Z3DEye eye) const
{
  return m_transparentValid[eye];
}

void Z3DImgFilter::renderTransparent(Z3DEye eye)
{
  if (!m_transparentValid[eye]) {
    return;
  }

  if (m_rendererBase.activeBackend() == RenderBackend::Vulkan) {
    const auto& lease = m_transparentTargets[eye];
    if (!lease || !lease.hasVulkanImage()) {
      return;
    }
    AttachmentHandle colorHandle;
    colorHandle.backend = RenderBackend::Vulkan;
    colorHandle.index = 0;
    colorHandle.id = reinterpret_cast<uint64_t>(lease.colorAttachment(0));

    AttachmentHandle depthHandle;
    depthHandle.backend = RenderBackend::Vulkan;
    depthHandle.index = 0;
    depthHandle.id = reinterpret_cast<uint64_t>(lease.depthAttachmentTexture());

    m_textureCopyRenderer.setSourceAttachments(colorHandle, depthHandle);
    m_rendererBase.renderVulkan(eye, m_textureCopyRenderer);
    return;
  }

  const auto& target = transparentTarget(eye);
  m_textureCopyRenderer.setColorTexture(target.attachment(GL_COLOR_ATTACHMENT0));
  m_textureCopyRenderer.setDepthTexture(target.attachment(GL_DEPTH_ATTACHMENT));
  m_rendererBase.render(eye, m_textureCopyRenderer);
}

glm::vec3 Z3DImgFilter::get3DPosition(int x, int y, int width, int height, bool& success)
{
  const auto mode = static_cast<ImgCompositingMode>(m_raycasterCompositingMode.associatedData());

  if (mode == ImgCompositingMode::DirectVolumeRendering) {
    return getMaxInten3DPositionUnderScreenPoint(x, y, width, height, success);
  } else {
    return getFirstHit3DPosition(x, y, width, height, success);
  }
}

void Z3DImgFilter::setProgressiveRenderingMode(bool v)
{
  if (m_progressiveRendering && !v && m_3dImg &&
      ((m_3dImg->isVolumeDownsampled() && m_fullResolutionRendering.get()) || m_3dImg->previewWarning())) {
    // An interactive frame can intentionally retain a preview. Revalidate it
    // for capture, without canceling the capture that requested the change.
    Z3DBoundedFilter::invalidate(State::AllResultInvalid);
    markTargetsInvalid();
    m_resetProgressPending = true;
  }
  m_progressiveRendering = v;
  m_rendererBase.setCurrentRenderPassIsProgressive(v);
}

void Z3DImgFilter::enterSubregionView(float x, float y, float z)
{
  glm::vec3 pos3D(x, y, z);
  VLOG(1) << "open subregion at image coord " << pos3D;
  auto minCoord = pos3D - 64.f;
  auto maxCoord = pos3D + 64.f;
  m_xCut.set(glm::vec2(minCoord.x, maxCoord.x));
  m_yCut.set(glm::vec2(minCoord.y, maxCoord.y));
  m_zCut.set(glm::vec2(minCoord.z, maxCoord.z));
  m_globalParameters.cameraFocusesOn(axisAlignedBoundBoxAfterClipping());
  m_fullResolutionRendering.set(true);
}

void Z3DImgFilter::exitSubregionView()
{
  m_fullResolutionRendering.set(false);
  m_xCut.set(m_xCut.range());
  m_yCut.set(m_yCut.range());
  m_zCut.set(m_zCut.range());
  m_globalParameters.cameraFocusesOn(axisAlignedBoundBox());
}

void Z3DImgFilter::updateRaycasterSamplingRate()
{
  m_imgRaycasterRenderer.setSamplingRate(m_raycasterSamplingRate.get());
}

void Z3DImgFilter::updateRaycasterIsoValue()
{
  m_imgRaycasterRenderer.setIsoValue(m_raycasterIsoValue.get());
}

void Z3DImgFilter::updateRaycasterLocalMIPThreshold()
{
  m_imgRaycasterRenderer.setLocalMIPThreshold(m_raycasterLocalMIPThreshold.get());
}

void Z3DImgFilter::onVisibilityChanged(bool visible)
{
  if (visible) {
    return;
  }

  m_imgRaycasterRenderer.releaseScratchResources();
  for (Z3DEye eye : {MonoEye, LeftEye, RightEye}) {
    m_imgSliceRenderer.resetProgress(eye);
  }
  releaseAllRenderTargets();
}

void Z3DImgFilter::updateRaycasterCompositingMode()
{
  const auto mode = static_cast<ImgCompositingMode>(m_raycasterCompositingMode.associatedData());
  m_imgRaycasterRenderer.setCompositingMode(mode);

  const bool showIso = mode == ImgCompositingMode::IsoSurface;
  const bool showLocal = mode == ImgCompositingMode::LocalMIP || mode == ImgCompositingMode::LocalMIPOpaque;
  m_raycasterIsoValue.setVisible(showIso);
  m_raycasterLocalMIPThreshold.setVisible(showLocal);

  updateRaycasterIsoValue();
  updateRaycasterLocalMIPThreshold();
}

void Z3DImgFilter::invalidate(State inv)
{
  // Check for global cut churn that doesn't affect this image and skip invalidation if so.
#if 0 // ATLAS_DEBUG_VERSION
  QString reason = debugTakeInvalidateReason();
  if (!reason.isEmpty()) {
    if (reason.startsWith("global ")) {
      bool isCut =
        reason.contains("Global X Cut") || reason.contains("Global Y Cut") || reason.contains("Global Z Cut");
      if (isCut) {
        const auto& worldAABB = axisAlignedBoundBox();
        if (!worldAABB.empty()) {
          auto gx = m_globalParameters.globalXCut.get();
          auto gy = m_globalParameters.globalYCut.get();
          auto gz = m_globalParameters.globalZCut.get();
          glm::vec2 effX{std::clamp(gx[0], float(worldAABB.minCorner.x), float(worldAABB.maxCorner.x)),
                         std::clamp(gx[1], float(worldAABB.minCorner.x), float(worldAABB.maxCorner.x))};
          glm::vec2 effY{std::clamp(gy[0], float(worldAABB.minCorner.y), float(worldAABB.maxCorner.y)),
                         std::clamp(gy[1], float(worldAABB.minCorner.y), float(worldAABB.maxCorner.y))};
          glm::vec2 effZ{std::clamp(gz[0], float(worldAABB.minCorner.z), float(worldAABB.maxCorner.z)),
                         std::clamp(gz[1], float(worldAABB.minCorner.z), float(worldAABB.maxCorner.z))};
          if (effX.x > effX.y) {
            std::swap(effX.x, effX.y);
          }
          if (effY.x > effY.y) {
            std::swap(effY.x, effY.y);
          }
          if (effZ.x > effZ.y) {
            std::swap(effZ.x, effZ.y);
          }
          auto diffGt = [](const glm::vec2& a, const glm::vec2& b, float eps) {
            return std::abs(a.x - b.x) > eps || std::abs(a.y - b.y) > eps;
          };
          constexpr float eps = 1e-4f;
          bool changed = !m_cachedGlobalCutsInitialized || diffGt(effX, m_cachedEffXCut, eps) ||
                         diffGt(effY, m_cachedEffYCut, eps) || diffGt(effZ, m_cachedEffZCut, eps);
          if (!changed) {
            VLOG(1) << "skip invalidate: global cut changed but no effect on image AABB";
            return;
          }
          m_cachedGlobalCutsInitialized = true;
          m_cachedEffXCut = effX;
          m_cachedEffYCut = effY;
          m_cachedEffZCut = effZ;
        }
      }
    }
  }
#endif

  Z3DBoundedFilter::invalidate(inv);
  markTargetsInvalid();
  // If rendering is in progress, request cancellation; renderers will
  // catch cancellation and perform a safe reset of progressive state.
#if 0 // ATLAS_DEBUG_VERSION
  auto invStr = flagsToString(inv);
  auto stateStr = flagsToString(m_state);
  auto reason2 = reason;
  if (!reason2.isEmpty()) {
    VLOG(1) << "image filter invalidate: " << reason2 << ", inv=" << invStr << ", state=" << stateStr;
  } else {
    VLOG(1) << "image filter invalidate, inv=" << invStr << ", state=" << stateStr;
  }
#endif

  if (Z3DRenderGlobalState::instance().hasCancellationSource()) {
    Z3DRenderGlobalState::instance().requestCancellation();
#ifdef ATLAS_DEBUG_VERSION
    VLOG(1) << "requested cancellation on invalidate";
#endif
  }
  // Mark for safe reset at the beginning of next process
  m_resetProgressPending = true;
}

void Z3DImgFilter::updateSize(const glm::uvec2& targetSize)
{
  Z3DBoundedFilter::updateSize(targetSize);
  updateBlockIDTarget();

  if (targetSize.x == 0 || targetSize.y == 0) {
    return;
  }

  if (m_outputSize != targetSize) {
    m_outputSize = targetSize;
    m_resetProgressPending = true;
    releaseAllRenderTargets();
    setViewport(m_outputSize);
  }
}

void Z3DImgFilter::changeCoordTransform()
{
  VLOG(1) << "image coord changed";
  if (m_3dImg) {
    const auto scale = m_rendererParameters.coordTransform.scale();
    if (hasCollapsedAxis(scale)) {
      // Keep the last usable paging hierarchy, but never composite or pick its previous frame.
      markTargetsInvalid();
    } else {
      // Without physical spacing this can change the paging depth. Each GL
      // renderer checks LEVEL_COUNT before discovery with its context current.
      m_3dImg->setScale(scale);
    }
  }

#ifdef ATLAS_DEBUG_VERSION
  // World AABB changed; invalidate cached effective cuts
  m_cachedGlobalCutsInitialized = false;
#endif
}

void Z3DImgFilter::adjustWidget()
{
  m_zSlicePosition.setVisible(m_showZSlice.get());
  m_ySlicePosition.setVisible(m_showYSlice.get());
  m_xSlicePosition.setVisible(m_showXSlice.get());
  m_zSlice2Position.setVisible(m_showZSlice2.get());
  m_ySlice2Position.setVisible(m_showYSlice2.get());
  m_xSlice2Position.setVisible(m_showXSlice2.get());
  m_obliqueSliceNormal.setVisible(m_showObliqueSlice.get());
  m_obliqueSliceDistanceToOrigin.setVisible(m_showObliqueSlice.get());
  m_obliqueSlice2Normal.setVisible(m_showObliqueSlice2.get());
  m_obliqueSlice2DistanceToOrigin.setVisible(m_showObliqueSlice2.get());
}

void Z3DImgFilter::fullResolutionRenderingToggled()
{
  m_imgRaycasterRenderer.setFastRendering(!m_fullResolutionRendering.get());
  m_imgSliceRenderer.setFastRendering(!m_fullResolutionRendering.get());
  m_highPrecisionPagedInterpolation.setEnabled(m_fullResolutionRendering.get());
  // m_smoothInteraction.setVisible(m_3dImg && m_3dImg->isVolumeDownsampled() && m_fullResolutionRendering.get());
}

void Z3DImgFilter::leftMouseButtonPressed(QMouseEvent* e, int w, int h)
{
  CHECK(e);
  if (e->type() == QEvent::MouseButtonPress) {
    if (!isVisible() || !m_3dImg || m_imgObjId == 0) {
      return;
    }
    m_mousePressStart = glm::ivec2(static_cast<int>(e->position().x()), static_cast<int>(e->position().y()));
    return;
  }

  if (e->type() != QEvent::MouseButtonRelease) {
    return;
  }

  if (!m_mousePressStart.has_value()) {
    return;
  }
  const glm::ivec2 pressStart = *m_mousePressStart;
  m_mousePressStart.reset();

  if (!isVisible() || !m_3dImg || m_imgObjId == 0) {
    return;
  }

  const int dx = std::abs(static_cast<int>(e->position().x()) - pressStart.x);
  const int dy = std::abs(static_cast<int>(e->position().y()) - pressStart.y);
  if (dx >= 2 || dy >= 2) {
    return;
  }

  // neuTube parity hook: expose the clicked 3D voxel (first-hit depth) to the UI thread.
  //
  // This is used by 3D SWC edit modes (Extend/Add-node/Connect-to) to match neuTube's
  // `Z3DVolumeFilter::pointInVolumeLeftClicked(...)` → `Z3DWindow::pointInVolumeLeftClicked(...)`
  // behavior. We intentionally do not gate this on the Trace tool toggle so SWC editing works
  // even when tracing is off.
  if (m_seedTraceSourceImgObjId.has_value() && *m_seedTraceSourceImgObjId == m_imgObjId) {
    if (m_seedTraceSourceChannel < m_channelVisibleParas.size()) {
      const auto& channelVisiblePara = m_channelVisibleParas[m_seedTraceSourceChannel];
      if (channelVisiblePara && channelVisiblePara->get()) {
        const QPoint widgetPosition = e->position().toPoint();
        const glm::ivec2 widgetPos(widgetPosition.x(), widgetPosition.y());
        const void* hitObj = m_globalParameters.pickingManager.objectAtWidgetPos(widgetPos);
        if (hitObj == nullptr) {
          const float coordinateScale = m_globalParameters.devicePixelRatio.get();
          bool success = false;
          const glm::vec3 pos3D = getFirstHit3DPosition(static_cast<int>(e->position().x() * coordinateScale),
                                                        static_cast<int>(e->position().y() * coordinateScale),
                                                        static_cast<int>(static_cast<float>(w) * coordinateScale),
                                                        static_cast<int>(static_cast<float>(h) * coordinateScale),
                                                        success);
          if (success) {
            Q_EMIT pointInVolumeLeftClicked(e->globalPosition().toPoint(),
                                            m_imgObjId,
                                            m_seedTraceSourceChannel,
                                            pos3D.x,
                                            pos3D.y,
                                            pos3D.z,
                                            e->modifiers());
          }
        }
      }
    }
  }

  if (!m_seedTraceToolEnabled || m_seedTraceInProgress) {
    return;
  }

  if (!m_seedTraceSourceImgObjId.has_value() || *m_seedTraceSourceImgObjId != m_imgObjId) {
    return;
  }

  if (m_seedTraceSourceChannel >= m_channelVisibleParas.size()) {
    return;
  }
  const auto& channelVisiblePara = m_channelVisibleParas[m_seedTraceSourceChannel];
  if (!channelVisiblePara || !channelVisiblePara->get()) {
    return;
  }

  const QPoint widgetPosition = e->position().toPoint();
  const glm::ivec2 widgetPos(widgetPosition.x(), widgetPosition.y());
  const void* hitObj = m_globalParameters.pickingManager.objectAtWidgetPos(widgetPos);
  if (hitObj != nullptr) {
    return;
  }

  const float coordinateScale = m_globalParameters.devicePixelRatio.get();
  bool success = false;
  const glm::vec3 pos3D =
    getMaxInten3DPositionUnderScreenPoint(static_cast<int>(e->position().x() * coordinateScale),
                                          static_cast<int>(e->position().y() * coordinateScale),
                                          static_cast<int>(static_cast<float>(w) * coordinateScale),
                                          static_cast<int>(static_cast<float>(h) * coordinateScale),
                                          success);
  if (!success) {
    return;
  }

  e->accept();
  Q_EMIT showSeedTraceContextMenu(e->globalPosition().toPoint(),
                                  m_imgObjId,
                                  m_seedTraceSourceChannel,
                                  pos3D.x,
                                  pos3D.y,
                                  pos3D.z);
}

void Z3DImgFilter::cancelMouseGesture() noexcept
{
  Z3DBoundedFilter::cancelMouseGesture();
  m_mousePressStart.reset();
}

void Z3DImgFilter::contextMenuEvent(QContextMenuEvent* event, int w, int h)
{
  if (isVisible() && isSelected() && m_3dImg) {
    bool success = false;
    const float coordinateScale = m_globalParameters.devicePixelRatio.get();
    auto pos3D = get3DPosition(event->x() * coordinateScale,
                               event->y() * coordinateScale,
                               w * coordinateScale,
                               h * coordinateScale,
                               success);

    bool enter = success;
    bool exit = m_xCut.get() != m_xCut.range() || m_yCut.get() != m_yCut.range() || m_zCut.get() != m_zCut.range();
    if (!enter && !exit) {
      return;
    }

    Q_EMIT showImgContextMenu(event->globalPos(), pos3D.x, pos3D.y, pos3D.z, enter, exit);
  }
}

// void Z3DImgFilter::invalidateFRVolumeZSlice()
//{
//   m_FRVolumeSlicesValidState[0] = false;
// }

// void Z3DImgFilter::invalidateFRVolumeYSlice()
//{
//   m_FRVolumeSlicesValidState[1] = false;
// }

// void Z3DImgFilter::invalidateFRVolumeXSlice()
//{
//   m_FRVolumeSlicesValidState[2] = false;
// }

// void Z3DImgFilter::invalidateFRVolumeZSlice2()
//{
//   m_FRVolumeSlicesValidState[3] = false;
// }

// void Z3DImgFilter::invalidateFRVolumeYSlice2()
//{
//   m_FRVolumeSlicesValidState[4] = false;
// }

// void Z3DImgFilter::invalidateFRVolumeXSlice2()
//{
//   m_FRVolumeSlicesValidState[5] = false;
// }

// void Z3DImgFilter::enterFastMode()
//{
//   if (m_smoothInteraction.get() && m_3dImg && m_3dImg->isVolumeDownsampled() && m_fullResolutionRendering.get()) {
//     m_imgRaycasterRenderer.setFastRendering(true);
//     m_imgSliceRenderer.setFastRendering(true);
//   }
// }
//
// void Z3DImgFilter::exitFastMode()
//{
//   if (m_smoothInteraction.get() && m_3dImg && m_3dImg->isVolumeDownsampled() && m_fullResolutionRendering.get()) {
//     m_imgRaycasterRenderer.setFastRendering(false);
//     m_imgSliceRenderer.setFastRendering(false);
//     // upstream will invalidate the network, but in case there are no upstream
//     // do one more invalidation
//     if (m_imgRaycasterRenderer.lastRenderingIsFastRendering() || m_imgSliceRenderer.lastRenderingIsFastRendering()) {
//       invalidateResult();
//     }
//   }
// }

double Z3DImgFilter::process(Z3DEye eye)
{
  syncRendererState();
  // A canceled submission or failed capture invalidates the whole eye.
  // A retry must seed fresh layers even if an earlier pass succeeded.
  SCOPE_FAIL
  {
    m_transparentValid[eye] = false;
    m_opaqueValid[eye] = false;
    m_imgRaycasterRenderer.resetProgress(eye);
    m_imgSliceRenderer.resetProgress(eye);
  };

  if (m_3dImg) {
    m_3dImg->clearPendingPagingWarnings();
  }

  // Apply any deferred progressive reset at a safe point
  if (m_resetProgressPending) {
    m_imgRaycasterRenderer.resetProgress(MonoEye);
    m_imgRaycasterRenderer.resetProgress(LeftEye);
    m_imgRaycasterRenderer.resetProgress(RightEye);
    m_imgSliceRenderer.resetProgress(MonoEye);
    m_imgSliceRenderer.resetProgress(LeftEye);
    m_imgSliceRenderer.resetProgress(RightEye);
    m_resetProgressPending = false;
  }

  // Retry an incomplete preview for a new capture. Interactive redraws reuse
  // the available data so a persistent outage cannot drive a redraw loop.
  const bool captureImage = !m_progressiveRendering && m_3dImg && (hasImage() || hasSlices());
  if (m_channelRangeChanged || (captureImage && m_3dImg->previewWarning())) {
    if (m_3dImg) {
      std::vector<glm::dvec2> channelDisplayRanges;
      for (const auto& para : m_doubleChannelRangeParas) {
        channelDisplayRanges.push_back(para->get());
      }
      m_3dImg->setChannelDisplayRanges(channelDisplayRanges);
      if (m_progressiveRendering && m_3dImg->previewWarning()) {
        Q_EMIT deferredRenderingWarning(tr("Some preview data could not be read. See the log for details."));
      }
      for (size_t i = 0; i < m_transferFuncParas.size() && i < m_3dImg->numChannels(); ++i) {
        m_transferFuncParas[i]->setMinMaxIntensity(m_3dImg->displayRange(i).x, m_3dImg->displayRange(i).y);
        m_transferFuncParas[i]->setImage(m_3dImg->channelImageShared(i));
      }
    }

    m_channelRangeChanged = false;
  }
  if (captureImage && m_3dImg->previewWarning()) {
    throw ZException(*m_3dImg->previewWarning());
  }

  const bool isVulkan = (m_rendererBase.activeBackend() == RenderBackend::Vulkan);

  // ---------------------------------------------------------------------------
  // Vulkan: express raycaster + slice pipelines via linear script (GL-like order,
  // explicit segments, backend-owned submission boundaries).
  // ---------------------------------------------------------------------------
  if (isVulkan) {
    auto* vulkanBackend = dynamic_cast<Z3DRendererVulkanBackend*>(m_rendererBase.backend());
    CHECK(vulkanBackend != nullptr) << "ImgFilter Vulkan path requires a Vulkan backend";
    CHECK(!m_rendererBase.isVulkanFrameActive())
      << "ImgFilter Vulkan process must not run inside an active Vulkan frame (script owns submission boundaries)";

    const bool doImage = hasImage();
    const bool doBBoxOnly = (!doImage && onlyBoundBox());
    const bool doSlices = hasSlices();

    // Nothing to render: keep validity flags untouched and report done.
    if (!doImage && !doBBoxOnly && !doSlices) {
      return 1.0;
    }

    const bool blockImageCaptureToCompletion = doImage && !m_progressiveRendering && m_3dImg &&
                                               m_3dImg->isVolumeDownsampled() &&
                                               !m_imgRaycasterRenderer.isFastRendering();
    const bool blockSliceCaptureToCompletion = doSlices && !m_progressiveRendering && m_3dImg &&
                                               m_3dImg->isVolumeDownsampled() && !m_imgSliceRenderer.isFastRendering();
    const bool blockCaptureToCompletion = blockImageCaptureToCompletion || blockSliceCaptureToCompletion;
    const bool useProgressiveImage = m_progressiveRendering || blockImageCaptureToCompletion;
    const bool useProgressiveSlices = m_progressiveRendering || blockSliceCaptureToCompletion;

    const char* eyeTag = (eye == MonoEye) ? "mono" : (eye == LeftEye) ? "left" : "right";
    const std::string frameLabel = std::string("img_filter_") + eyeTag;

    // On an interactive continuation, keep the output of a finished sibling.
    // Starting it over would repeatedly replace the final draw with a preview.
    const bool continuing = m_progressiveRendering &&
                            (m_imgRaycasterRenderer.renderingStarted(eye) || m_imgSliceRenderer.renderingStarted(eye));
    bool imagePassComplete = !doImage || (continuing && !m_imgRaycasterRenderer.renderingStarted(eye));
    bool slicePassComplete = !doSlices || (continuing && !m_imgSliceRenderer.renderingStarted(eye));
    bool transparentPassComplete = !doBBoxOnly && imagePassComplete;

    const auto runOneVulkanPass = [&](bool runTransparentPass, bool runSlicePass) {
      // Prepare persistent per-eye output leases once; the script nodes will
      // record into these surfaces.
      Z3DScratchResourcePool::RenderTargetLease* transparentLease = nullptr;
      Z3DScratchResourcePool::RenderTargetLease* opaqueLease = nullptr;

      if (runTransparentPass) {
        auto& lease = m_transparentTargets[eye];
        if (!lease || lease.descriptor.size != m_outputSize || !lease.hasVulkanImage()) {
          lease.release();
          m_rendererBase.acquirePersistentTempRenderTarget2D(lease,
                                                             m_outputSize,
                                                             ScratchFormat::RGBA16,
                                                             ScratchFormat::Depth32F);
        }
        transparentLease = &lease;
      }
      if (runSlicePass) {
        auto& lease = m_opaqueTargets[eye];
        if (!lease || lease.descriptor.size != m_outputSize || !lease.hasVulkanImage()) {
          lease.release();
          m_rendererBase.acquirePersistentTempRenderTarget2D(lease,
                                                             m_outputSize,
                                                             ScratchFormat::RGBA16,
                                                             ScratchFormat::Depth32F);
        }
        opaqueLease = &lease;
      }

      {
        ZVulkanLinearScript script(m_rendererBase, *vulkanBackend, frameLabel);

        ZVulkanLinearScript::SegmentHandle segRaycaster{};

        if (runTransparentPass && doImage) {
          // Geometry/state prep only on the first step of a progressive cycle.
          // For blocking capture/export, reuse the same progressive machinery
          // so Vulkan reaches the same full-resolution state as OpenGL before
          // returning to the caller.
          const bool progressiveStep = (useProgressiveImage && m_imgRaycasterRenderer.renderingStarted(eye));
          if (!progressiveStep) {
            prepareRaycasterInputs(eye, m_outputSize);
          }

          CHECK(transparentLease != nullptr) << "ImgFilter Vulkan image path missing transparent lease";

          const bool drawingPages = m_imgRaycasterRenderer.vulkanDrawPending(eye);
          segRaycaster =
            m_imgRaycasterRenderer.recordVulkanStagesToScript(script,
                                                              eye,
                                                              *transparentLease,
                                                              {},
                                                              /*interactiveProgressivePaging=*/m_progressiveRendering);

          auto recordBBox = [&]() {
            const auto prevViewport = m_rendererBase.frameState().viewport;
            const auto prevSurface = m_rendererBase.frameState().activeSurface;
            auto guard = folly::makeGuard([&]() {
              m_rendererBase.frameState().updateViewportData(prevViewport);
              m_rendererBase.setActiveSurfaceWithLoadStore(prevSurface, Z3DRendererBase::Preserve);
            });

            m_rendererBase.setActiveSurfaceWithLoadStore(*transparentLease, Z3DRendererBase::Preserve);
            for (auto& att : m_rendererBase.frameState().activeSurface.colorAttachments) {
              att.finalUse = AttachmentFinalUse::Sampled;
            }
            if (m_rendererBase.frameState().activeSurface.depthAttachment) {
              m_rendererBase.frameState().activeSurface.depthAttachment->finalUse = AttachmentFinalUse::Sampled;
            }
            renderBoundBox(eye, Z3DBoundedFilter::BoundBoxRenderStyle::OverlayAlphaDepth);
          };
          // Discovery leaves the previous output intact. With a strict budget,
          // another raster pass here could reclaim the pages before protection.
          const bool discoveryOnly = !drawingPages && m_imgRaycasterRenderer.vulkanDrawPending(eye);
          if (!discoveryOnly) {
            if (segRaycaster) {
              script.raster("bbox_overlay", {segRaycaster}, recordBBox);
            } else {
              script.raster("bbox_overlay", {}, recordBBox);
            }
          }
        } else if (runTransparentPass && doBBoxOnly) {
          CHECK(transparentLease != nullptr) << "ImgFilter Vulkan bbox-only path missing transparent lease";
          script.raster("bbox_overlay", {}, [&]() {
            const auto prevViewport = m_rendererBase.frameState().viewport;
            const auto prevSurface = m_rendererBase.frameState().activeSurface;
            auto guard = folly::makeGuard([&]() {
              m_rendererBase.frameState().updateViewportData(prevViewport);
              m_rendererBase.setActiveSurfaceWithLoadStore(prevSurface, Z3DRendererBase::Preserve);
            });

            m_rendererBase.setActiveSurfaceWithLoadStore(*transparentLease,
                                                         LoadOp::Clear,
                                                         StoreOp::Store,
                                                         LoadOp::Clear,
                                                         StoreOp::Store);
            for (auto& att : m_rendererBase.frameState().activeSurface.colorAttachments) {
              att.finalUse = AttachmentFinalUse::Sampled;
            }
            if (m_rendererBase.frameState().activeSurface.depthAttachment) {
              m_rendererBase.frameState().activeSurface.depthAttachment->finalUse = AttachmentFinalUse::Sampled;
            }

            renderBoundBox(eye, Z3DBoundedFilter::BoundBoxRenderStyle::OverlayAlphaDepth);
          });
        }

        if (runSlicePass && (runTransparentPass && (doImage || doBBoxOnly))) {
          // Raycaster/overlay and slice rendering target independent outputs.
          // Keep the safe point only when the pending raycaster scratch set
          // already needs residency relief. On normal devices this preserves a
          // combined submission and avoids redundant pre-record budget scans.
          if (script.shouldFlushForResidencyBeforeIndependentWork("imgfilter_image_done")) {
            script.flush("imgfilter_image_done");
          }
        }

        if (runSlicePass) {
          const bool progressiveStep = (useProgressiveSlices && m_imgSliceRenderer.renderingStarted(eye));
          if (!progressiveStep) {
            prepareSliceInputs(eye, m_outputSize);
          }

          CHECK(opaqueLease != nullptr) << "ImgFilter Vulkan slice path missing opaque lease";
          [[maybe_unused]] const auto segSlices =
            m_imgSliceRenderer.recordVulkanStagesToScript(script, eye, *opaqueLease);
        }

        script.flush("imgfilter_done");
      }
      maybeCancel(Z3DRenderGlobalState::instance().currentCancellationToken());
      emitPendingPagingWarning();
      if (runTransparentPass) {
        imagePassComplete = !doImage || !useProgressiveImage || !m_imgRaycasterRenderer.renderingStarted(eye);
        if (doImage && imagePassComplete) {
          m_imgRaycasterRenderer.releaseProgressiveTargets(eye, /*keepPreviewLayers=*/m_progressiveRendering);
        }
        transparentPassComplete = imagePassComplete;
        m_transparentValid[eye] = true;
      }
      if (runSlicePass) {
        slicePassComplete = !useProgressiveSlices || !m_imgSliceRenderer.renderingStarted(eye);
        // An oblique plane outside the volume produces no draw or clear.
        // Its persistent target still contains pixels from the previous view.
        m_opaqueValid[eye] = !m_imgSliceRenderer.slices().empty();
      }
    };

    do {
      // Both consumers share the page cache. Seed both previews together, then
      // finish the volume before letting slice discovery replace its pages.
      const bool runSlicePass = !slicePassComplete && (imagePassComplete || !m_imgSliceRenderer.renderingStarted(eye));
      runOneVulkanPass(!transparentPassComplete, runSlicePass);

      // Discovery fills the cache but produces no new pixels. Publishing the
      // previous preview here lets compositor scratch reclaim those pages
      // before their draw. Keep the fence and cancellation boundary, then
      // consume this round under protection before yielding to the compositor.
      const bool drawImage = !imagePassComplete && m_imgRaycasterRenderer.vulkanDrawPending(eye);
      const bool drawSlice = !slicePassComplete && m_imgSliceRenderer.vulkanDrawPending(eye);
      if (drawImage || drawSlice) {
        CHECK_NE(drawImage, drawSlice) << "Only one consumer may discover pages at a time";
        CHECK(m_3dImg);
        const size_t channel = drawImage ? m_imgRaycasterRenderer.pendingVulkanDrawChannel(eye)
                                         : m_imgSliceRenderer.pendingVulkanDrawChannel(eye);
        auto protection = vulkanBackend->device().residencyManager().protectResidentPagedImageCache(*m_3dImg, channel);
        runOneVulkanPass(drawImage, drawSlice);
      }
    } while (blockCaptureToCompletion && (!imagePassComplete || !slicePassComplete));

    if (imagePassComplete && slicePassComplete) {
      return 1.0;
    }
    CHECK(m_progressiveRendering);
    const double imageProgress = doImage ? m_imgRaycasterRenderer.progressiveProgress(eye) : 0.0;
    const double sliceProgress = doSlices ? m_imgSliceRenderer.progressiveProgress(eye) : 0.0;
    return (imageProgress + sliceProgress) / (int(doImage) + int(doSlices));
  }

  // ---------------------------------------------------------------------------
  // OpenGL discovers pages and draws in a single pass.
  // ---------------------------------------------------------------------------
  double currentProgress = 0.0;
  double totalProgress = 0.0;

  const bool continuing = m_progressiveRendering &&
                          (m_imgRaycasterRenderer.renderingStarted(eye) || m_imgSliceRenderer.renderingStarted(eye));
  if (hasImage()) {
    currentProgress += continuing && !m_imgRaycasterRenderer.renderingStarted(eye) ? 1.0 : renderImage(eye);
    totalProgress += 1.0;
  } else if (onlyBoundBox()) {
    renderOnlyBoundBox(eye);
  }

  if (hasSlices()) {
    currentProgress += continuing && !m_imgSliceRenderer.renderingStarted(eye) ? 1.0 : renderSlices(eye);
    totalProgress += 1.0;
  }

  maybeCancel(Z3DRenderGlobalState::instance().currentCancellationToken());
  emitPendingPagingWarning();

  CHECK_GL_ERROR

  if (!m_progressiveRendering) {
    CHECK(currentProgress == totalProgress) << currentProgress << " " << totalProgress;
  }
  return totalProgress > 0 ? currentProgress / totalProgress : 1.0;
}

bool Z3DImgFilter::hasSlices() const
{
  return m_showZSlice.get() || m_showXSlice.get() || m_showYSlice.get() || m_showXSlice2.get() || m_showYSlice2.get() ||
         m_showZSlice2.get() || m_showObliqueSlice.get() || m_showObliqueSlice2.get();
}

void Z3DImgFilter::prepareSliceInputs(Z3DEye eye, const glm::uvec2& outputSize)
{
  CHECK(m_3dImg) << "prepareSliceInputs requires a valid image";
  m_imgSliceRenderer.setOutputSize(outputSize);

  glm::uvec3 volDim = glm::max(glm::uvec3(2, 2, 2), m_3dImg->dimensions());
  glm::vec3 coordLuf = m_3dImg->physicalLUF();
  glm::vec3 coordRdb = m_3dImg->physicalRDB();

  m_imgSliceRenderer.clearSlices();

  ZMesh cube = ZMesh::createCube(coordLuf, coordRdb, glm::vec3(0, 0, 0), glm::vec3(1, 1, 1));
  if (m_showObliqueSlice.get()) {
    glm::vec3 normal = m_obliqueSliceNormal.get();
    if (glm::length(normal) == 0) {
      normal = glm::vec3(1, 1, 0);
    } else {
      normal = glm::normalize(normal);
    }
    ZMesh slice = ZMesh::planeClosedSurfaceIntersection(cube, normal, m_obliqueSliceDistanceToOrigin.get() * normal);
    if (!slice.empty()) {
      slice.transformVerticesByMatrix(m_rendererParameters.coordTransform.get());
      m_imgSliceRenderer.addSlice(slice);
    }
  }
  if (m_showZSlice.get()) {
    float zTexCoord = (m_zSlicePosition.get() + .5f) / volDim.z;
    float zCoord = glm::mix(coordLuf.z, coordRdb.z, zTexCoord);
    ZMesh slice = ZMesh::createCubeSlice(zCoord, zTexCoord, 2, coordLuf.xy(), coordRdb.xy());
    slice.transformVerticesByMatrix(m_rendererParameters.coordTransform.get());
    m_imgSliceRenderer.addSlice(slice);
  }
  if (m_showYSlice.get()) {
    float yTexCoord = (m_ySlicePosition.get() + .5f) / volDim.y;
    float yCoord = glm::mix(coordLuf.y, coordRdb.y, yTexCoord);
    ZMesh slice = ZMesh::createCubeSlice(yCoord, yTexCoord, 1, coordLuf.xz(), coordRdb.xz());
    slice.transformVerticesByMatrix(m_rendererParameters.coordTransform.get());
    m_imgSliceRenderer.addSlice(slice);
  }
  if (m_showXSlice.get()) {
    float xTexCoord = (m_xSlicePosition.get() + .5f) / volDim.x;
    float xCoord = glm::mix(coordLuf.x, coordRdb.x, xTexCoord);
    ZMesh slice = ZMesh::createCubeSlice(xCoord, xTexCoord, 0, coordLuf.yz(), coordRdb.yz());
    slice.transformVerticesByMatrix(m_rendererParameters.coordTransform.get());
    m_imgSliceRenderer.addSlice(slice);
  }
  if (m_showObliqueSlice2.get()) {
    glm::vec3 normal = m_obliqueSlice2Normal.get();
    if (glm::length(normal) == 0) {
      normal = glm::vec3(1, 1, 0);
    } else {
      normal = glm::normalize(normal);
    }
    ZMesh slice = ZMesh::planeClosedSurfaceIntersection(cube, normal, m_obliqueSlice2DistanceToOrigin.get() * normal);
    if (!slice.empty()) {
      slice.transformVerticesByMatrix(m_rendererParameters.coordTransform.get());
      m_imgSliceRenderer.addSlice(slice);
    }
  }
  if (m_showZSlice2.get()) {
    float zTexCoord = (m_zSlice2Position.get() + .5f) / volDim.z;
    float zCoord = glm::mix(coordLuf.z, coordRdb.z, zTexCoord);
    ZMesh slice = ZMesh::createCubeSlice(zCoord, zTexCoord, 2, coordLuf.xy(), coordRdb.xy());
    slice.transformVerticesByMatrix(m_rendererParameters.coordTransform.get());
    m_imgSliceRenderer.addSlice(slice);
  }
  if (m_showYSlice2.get()) {
    float yTexCoord = (m_ySlice2Position.get() + .5f) / volDim.y;
    float yCoord = glm::mix(coordLuf.y, coordRdb.y, yTexCoord);
    ZMesh slice = ZMesh::createCubeSlice(yCoord, yTexCoord, 1, coordLuf.xz(), coordRdb.xz());
    slice.transformVerticesByMatrix(m_rendererParameters.coordTransform.get());
    m_imgSliceRenderer.addSlice(slice);
  }
  if (m_showXSlice2.get()) {
    float xTexCoord = (m_xSlice2Position.get() + .5f) / volDim.x;
    float xCoord = glm::mix(coordLuf.x, coordRdb.x, xTexCoord);
    ZMesh slice = ZMesh::createCubeSlice(xCoord, xTexCoord, 0, coordLuf.yz(), coordRdb.yz());
    slice.transformVerticesByMatrix(m_rendererParameters.coordTransform.get());
    m_imgSliceRenderer.addSlice(slice);
  }
  const auto tile =
    m_globalParameters.renderingTile.value_or(Z3DTileDescriptor(outputSize, glm::uvec2(0u), outputSize, 0u));
  m_imgSliceRenderer.setSliceProjection(eye, m_globalParameters.camera.get(), tile);
}

double Z3DImgFilter::renderSlices(Z3DEye eye)
{
  CHECK(m_rendererBase.activeBackend() != RenderBackend::Vulkan)
    << "Z3DImgFilter::renderSlices is OpenGL-only; Vulkan uses ZVulkanLinearScript in process().";

  Z3DRenderTarget& currentTarget = opaqueTarget(eye);

  const bool progressiveStep = m_progressiveRendering && m_imgSliceRenderer.renderingStarted(eye);
  if (!progressiveStep) {
    prepareSliceInputs(eye, currentTarget.size());
  }

  currentTarget.bind();
  currentTarget.clear();
  setViewport(currentTarget.size());

  m_opaqueValid[eye] = false;

  auto targetGuard = folly::makeGuard([&currentTarget, this, eye]() {
    currentTarget.release();
    m_opaqueValid[eye] = true;
  });

  double progress = 1.0;
  if (!m_progressiveRendering) {
    m_rendererBase.render(eye, m_imgSliceRenderer);
  } else {
    progress = m_imgSliceRenderer.renderProgressively(eye);
  }

  return progress;
}

bool Z3DImgFilter::hasImage() const
{
  // Raw MIP export and the screen-space audit call this without passing through isReady().
  return m_3dImg && !hasCollapsedAxis(m_rendererParameters.coordTransform.scale(), m_3dImg->is2DData()) &&
         m_imgRaycasterRenderer.hasVisibleRendering() && m_xCut.upperValue() > m_xCut.minimum() &&
         m_yCut.upperValue() > m_yCut.minimum() && m_zCut.upperValue() > m_zCut.minimum() &&
         m_xCut.lowerValue() < m_xCut.maximum() && m_yCut.lowerValue() < m_yCut.maximum() &&
         m_zCut.lowerValue() < m_zCut.maximum();
}

bool Z3DImgFilter::saveRawMIPImage(const QString& path, std::string& error)
{
  if (!absl::GetFlag(FLAGS_atlas_enable_benchmark_raw_mip_export)) {
    error = "raw MIP export is disabled; relaunch Atlas with --atlas_enable_benchmark_raw_mip_export";
    return false;
  }
  if (m_rendererBase.activeBackend() != RenderBackend::OpenGL) {
    error = "raw MIP export is currently only supported for the OpenGL backend";
    return false;
  }
  if (!m_3dImg) {
    error = "raw MIP export requires an active image";
    return false;
  }
  if (!hasImage()) {
    error = "raw MIP export requires a visible volume render";
    return false;
  }
  if (const auto& warning = m_3dImg->previewWarning()) {
    error = *warning;
    return false;
  }

  // This RPC bypasses process(). Return read errors to the caller before leaving the render thread.
  try {
    Z3DRenderTarget& currentTarget = transparentTarget(MonoEye);
    m_imgRaycasterRenderer.resetProgress(MonoEye);
    SCOPE_EXIT
    {
      m_imgRaycasterRenderer.resetProgress(MonoEye);
    };
    prepareRaycasterInputs(MonoEye, currentTarget.size());
    return m_imgRaycasterRenderer.saveRawMIPImage(MonoEye, path, error);
  }
  catch (const std::exception& e) {
    error = e.what();
    return false;
  }
}

bool Z3DImgFilter::screenSpaceSufficiencyAudit(ScreenSpaceSufficiencyAudit& audit, std::string& error)
{
  if (!absl::GetFlag(FLAGS_atlas_enable_benchmark_screen_space_sufficiency_audit)) {
    error = "screen-space audit is disabled; relaunch Atlas with "
            "--atlas_enable_benchmark_screen_space_sufficiency_audit";
    return false;
  }
  if (m_rendererBase.activeBackend() != RenderBackend::OpenGL) {
    error = "screen-space audit is currently only supported for the OpenGL backend";
    return false;
  }
  if (!m_3dImg) {
    error = "screen-space audit requires an active image";
    return false;
  }
  if (!hasImage()) {
    error = "screen-space audit requires a visible volume render";
    return false;
  }
  if (const auto& warning = m_3dImg->previewWarning()) {
    error = *warning;
    return false;
  }

  // This RPC bypasses process(). Return read errors to the caller before leaving the render thread.
  try {
    Z3DRenderTarget& currentTarget = transparentTarget(MonoEye);
    m_imgRaycasterRenderer.resetProgress(MonoEye);
    SCOPE_EXIT
    {
      m_imgRaycasterRenderer.resetProgress(MonoEye);
    };
    prepareRaycasterInputs(MonoEye, currentTarget.size());
    const glm::vec3 scale = glm::abs(m_rendererParameters.coordTransform.scale());
    const float selectedVoxelWorldSize = std::min(std::min(scale.x, scale.y), scale.z);
    CHECK(std::isfinite(selectedVoxelWorldSize) && selectedVoxelWorldSize > 0.0f) << selectedVoxelWorldSize;
    m_imgRaycasterRenderer.setBenchmarkSelectedVoxelWorldSizeHint(selectedVoxelWorldSize);
    return m_imgRaycasterRenderer.screenSpaceSufficiencyAudit(MonoEye, audit, error);
  }
  catch (const std::exception& e) {
    error = e.what();
    return false;
  }
}

bool Z3DImgFilter::hasVolumeInterval() const
{
  return m_3dImg->is3DData() && m_xCut.lowerValue() != m_xCut.upperValue() &&
         m_yCut.lowerValue() != m_yCut.upperValue() && m_zCut.lowerValue() != m_zCut.upperValue();
}

std::pair<glm::vec3, glm::vec3> Z3DImgFilter::volumeCutBounds() const
{
  const glm::vec3 start(m_xCut.lowerValue(), m_yCut.lowerValue(), m_zCut.lowerValue());
  const glm::vec3 end(m_xCut.upperValue(), m_yCut.upperValue(), m_zCut.upperValue());
  return {glm::min(start, end), glm::max(start, end)};
}

bool Z3DImgFilter::traceView(glm::uvec2 size, size_t channel, Z3DTraceView& view) const
{
  if (!isReady(MonoEye) || !hasVolumeInterval() || channel >= m_channelVisibleParas.size() ||
      !m_channelVisibleParas[channel]->get()) {
    return false;
  }
  auto camera = m_globalParameters.camera.get();
  camera.setWindowAspectRatio(static_cast<float>(size.x) / size.y);
  const Z3DTileDescriptor tile(size, glm::uvec2(0u), size, 0u);
  const auto [lower, upper] = volumeCutBounds();
  view = {volumeRaySetup(camera, MonoEye, size, tile), size, m_3dImg->dimensions(), lower, upper};
  return true;
}

Z3DAnalyticRaySetup Z3DImgFilter::volumeRaySetup(const Z3DCamera& camera,
                                                 Z3DEye eye,
                                                 glm::uvec2 outputSize,
                                                 const Z3DTileDescriptor& tile) const
{
  const auto coordTransform = m_rendererParameters.coordTransform.get();
  const auto coordLuf = m_3dImg->physicalLUF();
  const auto coordRdb = m_3dImg->physicalRDB();
  const glm::vec3 dims(glm::max(glm::uvec3(2), m_3dImg->dimensions()));
  const auto [lower, upper] = volumeCutBounds();
  Z3DAnalyticRaySetup setup;
  setup.enabled = true;
  setup.boxMinTex = lower / dims;
  setup.boxMaxTex = upper / dims;
  // Invert in double precision. The determinant of a valid transform can be
  // tiny when all three axes are expressed in small world units.
  const auto worldToLocal = glm::inverse(glm::dmat4(coordTransform));
  const auto worldToTex = localToTexMatrix(coordLuf, coordRdb) * glm::mat4(worldToLocal);
  setup.setView(camera, eye, worldToTex, outputSize, tile);
  std::array<glm::vec4, kZ3DAnalyticRaySetupMaxClipPlanes> worldPlanes{};
  uint32_t worldPlaneCount = 0u;
  auto appendWorldPlane = [&](const glm::vec4& plane) {
    CHECK_LT(worldPlaneCount, static_cast<uint32_t>(worldPlanes.size()))
      << "Analytic ray setup exceeded the supported global cut plane budget";
    worldPlanes[worldPlaneCount++] = plane;
  };

  if (m_globalParameters.globalXCut.lowerValue() != m_globalParameters.globalXCut.minimum()) {
    appendWorldPlane(glm::vec4(1.0f, 0.0f, 0.0f, -m_globalParameters.globalXCut.lowerValue()));
  }
  if (m_globalParameters.globalXCut.upperValue() != m_globalParameters.globalXCut.maximum()) {
    appendWorldPlane(glm::vec4(-1.0f, 0.0f, 0.0f, m_globalParameters.globalXCut.upperValue()));
  }
  if (m_globalParameters.globalYCut.lowerValue() != m_globalParameters.globalYCut.minimum()) {
    appendWorldPlane(glm::vec4(0.0f, 1.0f, 0.0f, -m_globalParameters.globalYCut.lowerValue()));
  }
  if (m_globalParameters.globalYCut.upperValue() != m_globalParameters.globalYCut.maximum()) {
    appendWorldPlane(glm::vec4(0.0f, -1.0f, 0.0f, m_globalParameters.globalYCut.upperValue()));
  }
  if (m_globalParameters.globalZCut.lowerValue() != m_globalParameters.globalZCut.minimum()) {
    appendWorldPlane(glm::vec4(0.0f, 0.0f, 1.0f, -m_globalParameters.globalZCut.lowerValue()));
  }
  if (m_globalParameters.globalZCut.upperValue() != m_globalParameters.globalZCut.maximum()) {
    appendWorldPlane(glm::vec4(0.0f, 0.0f, -1.0f, m_globalParameters.globalZCut.upperValue()));
  }

  // Map the plane directly with the forward transform and normalize before narrowing to float.
  const auto texToWorld = glm::scale(glm::translate(glm::dmat4(coordTransform), glm::dvec3(coordLuf)),
                                     glm::dvec3(coordRdb) - glm::dvec3(coordLuf));
  const auto planeTransform = glm::transpose(texToWorld);
  for (uint32_t i = 0; i < worldPlaneCount; ++i) {
    const auto texPlane = planeTransform * glm::dvec4(worldPlanes[i]);
    const double normalLength = glm::length(glm::dvec3(texPlane));
    CHECK_GT(normalLength, 0.) << "Analytic ray setup produced a degenerate texture-space clip plane";
    setup.clipPlanes[setup.clipPlaneCount++] = glm::vec4(texPlane / normalLength);
  }

  return setup;
}

void Z3DImgFilter::prepareRaycasterInputs(Z3DEye eye, const glm::uvec2& outputSize)
{
  CHECK(m_3dImg) << "prepareRaycasterInputs requires a valid image";

  m_imgRaycasterRenderer.setOutputSize(outputSize);

  if (hasVolumeInterval()) {
    // Keep viewport state consistent for subsequent batch capture.
    setViewport(outputSize);
    if (m_rendererBase.activeBackend() != RenderBackend::Vulkan) {
      CHECK_GL_ERROR
    }
    m_imgRaycasterRenderer.clearQuads();
    if (absl::GetFlag(FLAGS_atlas_volume_rendering_analytic_ray_setup)) {
      const auto tile =
        m_globalParameters.renderingTile.value_or(Z3DTileDescriptor(outputSize, glm::uvec2(0u), outputSize, 0u));
      const auto setup = volumeRaySetup(m_globalParameters.camera.get(), eye, outputSize, tile);
      m_imgRaycasterRenderer.releaseEntryExit(eye);
      m_imgRaycasterRenderer.setAnalyticRaySetup(eye, setup);
      return;
    }
  }

  glm::uvec3 volDim = glm::max(glm::uvec3(2, 2, 2), m_3dImg->dimensions());
  glm::vec3 coordLuf = m_3dImg->physicalLUF();
  glm::vec3 coordRdb = m_3dImg->physicalRDB();

  float xTexCoordStart = m_xCut.lowerValue() / volDim.x;
  float xTexCoordEnd = m_xCut.upperValue() / volDim.x;
  float xCoordStart = glm::mix(coordLuf.x, coordRdb.x, xTexCoordStart);
  float xCoordEnd = glm::mix(coordLuf.x, coordRdb.x, xTexCoordEnd);
  float yTexCoordStart = m_yCut.lowerValue() / volDim.y;
  float yTexCoordEnd = m_yCut.upperValue() / volDim.y;
  float yCoordStart = glm::mix(coordLuf.y, coordRdb.y, yTexCoordStart);
  float yCoordEnd = glm::mix(coordLuf.y, coordRdb.y, yTexCoordEnd);
  float zTexCoordStart = m_zCut.lowerValue() / volDim.z;
  float zTexCoordEnd = m_zCut.upperValue() / volDim.z;
  float zCoordStart = glm::mix(coordLuf.z, coordRdb.z, zTexCoordStart);
  float zCoordEnd = glm::mix(coordLuf.z, coordRdb.z, zTexCoordEnd);

  if (m_3dImg->is2DData()) { // for 2d image
    m_imgRaycasterRenderer.clearAnalyticRaySetup(eye);
    m_imgRaycasterRenderer.releaseEntryExit(eye);
    ZMesh quad = ZMesh::createImageSlice(0,
                                         glm::vec2(xCoordStart, yCoordStart),
                                         glm::vec2(xCoordEnd, yCoordEnd),
                                         glm::vec2(xTexCoordStart, yTexCoordStart),
                                         glm::vec2(xTexCoordEnd, yTexCoordEnd));
    quad.transformVerticesByMatrix(m_rendererParameters.coordTransform.get());
    m_imgRaycasterRenderer.clearQuads();
    m_imgRaycasterRenderer.addQuad(quad);
    return;
  }

  if (m_zCut.lowerValue() == m_zCut.upperValue()) { // slice of 3d image
    m_imgRaycasterRenderer.clearAnalyticRaySetup(eye);
    m_imgRaycasterRenderer.releaseEntryExit(eye);
    ZMesh quad = ZMesh::createCubeSlice(zCoordStart,
                                        zTexCoordStart,
                                        2,
                                        glm::vec2(xCoordStart, yCoordStart),
                                        glm::vec2(xCoordEnd, yCoordEnd),
                                        glm::vec2(xTexCoordStart, yTexCoordStart),
                                        glm::vec2(xTexCoordEnd, yTexCoordEnd));
    quad.transformVerticesByMatrix(m_rendererParameters.coordTransform.get());
    m_imgRaycasterRenderer.clearQuads();
    m_imgRaycasterRenderer.addQuad(quad);
    return;
  }

  if (m_yCut.lowerValue() == m_yCut.upperValue()) { // slice of 3d image
    m_imgRaycasterRenderer.clearAnalyticRaySetup(eye);
    m_imgRaycasterRenderer.releaseEntryExit(eye);
    ZMesh quad = ZMesh::createCubeSlice(yCoordStart,
                                        yTexCoordStart,
                                        1,
                                        glm::vec2(xCoordStart, zCoordStart),
                                        glm::vec2(xCoordEnd, zCoordEnd),
                                        glm::vec2(xTexCoordStart, zTexCoordStart),
                                        glm::vec2(xTexCoordEnd, zTexCoordEnd));
    quad.transformVerticesByMatrix(m_rendererParameters.coordTransform.get());
    m_imgRaycasterRenderer.clearQuads();
    m_imgRaycasterRenderer.addQuad(quad);
    return;
  }

  if (m_xCut.lowerValue() == m_xCut.upperValue()) { // slice of 3d image
    m_imgRaycasterRenderer.clearAnalyticRaySetup(eye);
    m_imgRaycasterRenderer.releaseEntryExit(eye);
    ZMesh quad = ZMesh::createCubeSlice(xCoordStart,
                                        xTexCoordStart,
                                        0,
                                        glm::vec2(yCoordStart, zCoordStart),
                                        glm::vec2(yCoordEnd, zCoordEnd),
                                        glm::vec2(yTexCoordStart, zTexCoordStart),
                                        glm::vec2(yTexCoordEnd, zTexCoordEnd));
    quad.transformVerticesByMatrix(m_rendererParameters.coordTransform.get());
    m_imgRaycasterRenderer.clearQuads();
    m_imgRaycasterRenderer.addQuad(quad);
    return;
  }

  const glm::mat4 coordTransform = m_rendererParameters.coordTransform.get();
  m_imgRaycasterRenderer.clearAnalyticRaySetup(eye);

  // 3d volume raycasting: prepare clipped cube entry geometry (Vulkan uses
  // it directly; GL path also renders entry/exit textures inside prepareEntryExit()).
  // vtkClipClosedSurface needs outward faces before it constructs the caps.
  // Cancel a reflection while keeping each corner paired with its texture coordinates.
  if (glm::determinant(glm::dmat4(coordTransform)) < 0.) {
    std::swap(xCoordStart, xCoordEnd);
    std::swap(xTexCoordStart, xTexCoordEnd);
  }
  ZMesh cube = ZMesh::createCube(glm::vec3(xCoordStart, yCoordStart, zCoordStart),
                                 glm::vec3(xCoordEnd, yCoordEnd, zCoordEnd),
                                 glm::vec3(xTexCoordStart, yTexCoordStart, zTexCoordStart),
                                 glm::vec3(xTexCoordEnd, yTexCoordEnd, zTexCoordEnd));
  cube.transformVerticesByMatrix(coordTransform);

  std::vector<glm::vec3> planeNormals;
  std::vector<glm::vec3> planeOrigins;
  planeNormals.push_back(m_globalParameters.camera.get().viewVector());
  planeOrigins.push_back(m_globalParameters.camera.get().eye() +
                         m_globalParameters.camera.get().viewVector() *
                           (m_globalParameters.camera.get().nearDist() + 0.01f));
  if (m_globalParameters.globalXCut.lowerValue() != m_globalParameters.globalXCut.minimum()) {
    planeNormals.emplace_back(1., 0., 0.);
    planeOrigins.emplace_back(m_globalParameters.globalXCut.lowerValue(), 0, 0);
  }
  if (m_globalParameters.globalXCut.upperValue() != m_globalParameters.globalXCut.maximum()) {
    planeNormals.emplace_back(-1., 0., 0.);
    planeOrigins.emplace_back(m_globalParameters.globalXCut.upperValue(), 0, 0);
  }
  if (m_globalParameters.globalYCut.lowerValue() != m_globalParameters.globalYCut.minimum()) {
    planeNormals.emplace_back(0., 1., 0.);
    planeOrigins.emplace_back(0, m_globalParameters.globalYCut.lowerValue(), 0);
  }
  if (m_globalParameters.globalYCut.upperValue() != m_globalParameters.globalYCut.maximum()) {
    planeNormals.emplace_back(0., -1., 0.);
    planeOrigins.emplace_back(0, m_globalParameters.globalYCut.upperValue(), 0);
  }
  if (m_globalParameters.globalZCut.lowerValue() != m_globalParameters.globalZCut.minimum()) {
    planeNormals.emplace_back(0., 0., 1.);
    planeOrigins.emplace_back(0, 0, m_globalParameters.globalZCut.lowerValue());
  }
  if (m_globalParameters.globalZCut.upperValue() != m_globalParameters.globalZCut.maximum()) {
    planeNormals.emplace_back(0., 0., -1.);
    planeOrigins.emplace_back(0, 0, m_globalParameters.globalZCut.upperValue());
  }

  ZMesh clipped = ZMesh::clipClosedSurface(cube, planeNormals, planeOrigins);
  m_imgRaycasterRenderer.prepareEntryExit(clipped, /*flipped=*/false, eye, outputSize);
}

double Z3DImgFilter::renderImage(Z3DEye eye)
{
  CHECK(m_rendererBase.activeBackend() != RenderBackend::Vulkan)
    << "Z3DImgFilter::renderImage is OpenGL-only; Vulkan uses ZVulkanLinearScript in process().";

  Z3DRenderTarget& currentTarget = transparentTarget(eye);

  // VLOG(1) << m_progressiveRendering << " " << m_imgRaycasterRenderer.renderingStarted(eye);
  if (!(m_progressiveRendering && m_imgRaycasterRenderer.renderingStarted(eye))) {
    prepareRaycasterInputs(eye, currentTarget.size());
  }

  currentTarget.bind();
  currentTarget.clear();
  setViewport(currentTarget.size());

  m_transparentValid[eye] = false;
  auto targetGuard = folly::makeGuard([&currentTarget, this, eye]() {
    currentTarget.release();
    m_transparentValid[eye] = true;
  });

  double progress = 1.0;
  if (!m_progressiveRendering) {
    m_rendererBase.render(eye, m_imgRaycasterRenderer);
  } else {
    progress = m_imgRaycasterRenderer.renderProgressively(eye);
  }

  // Draw bound box with local overlay state
  renderBoundBox(eye, Z3DBoundedFilter::BoundBoxRenderStyle::OverlayAlphaDepth);
  CHECK_GL_ERROR

  // Entry/exit is only needed within a single frame for GL rendering when not
  // progressively accumulating. When progressive, keep it until completion.
  if (!m_progressiveRendering || !m_imgRaycasterRenderer.renderingStarted(eye)) {
    m_imgRaycasterRenderer.releaseEntryExit(eye);
  }

  return progress;
}

bool Z3DImgFilter::onlyBoundBox() const
{
  return !hasImage() && !m_boundBoxMode.isSelected("No Bound Box");
}

void Z3DImgFilter::renderOnlyBoundBox(Z3DEye eye)
{
  CHECK(m_rendererBase.activeBackend() != RenderBackend::Vulkan)
    << "Z3DImgFilter::renderOnlyBoundBox is OpenGL-only; Vulkan uses ZVulkanLinearScript in process().";

  Z3DRenderTarget& currentTarget = transparentTarget(eye);

  currentTarget.bind();
  currentTarget.clear();
  setViewport(currentTarget.size());

  m_transparentValid[eye] = false;
  auto targetGuard = folly::makeGuard([&currentTarget, this, eye]() {
    currentTarget.release();
    m_transparentValid[eye] = true;
  });

  // Draw bound box with local overlay state
  renderBoundBox(eye, Z3DBoundedFilter::BoundBoxRenderStyle::OverlayAlphaDepth);
  CHECK_GL_ERROR
}

void Z3DImgFilter::updateNotTransformedBoundBoxImpl()
{
  m_notTransformedBoundBox.setMinCorner(glm::dvec3(0.0));
  m_notTransformedBoundBox.setMaxCorner(glm::dvec3(m_3dImg->dimensions()));
}

void Z3DImgFilter::updateBlockIDTarget()
{
  //  if (m_3dImg && m_3dImg->isVolumeDownsampled()) {
  //    glm::uvec2 size = m_layerTarget.size();
  ////    uint32_t sizeScale =
  ////      std::min(std::min(Z3DImg::imageBlockSize().x, Z3DImg::imageBlockSize().y), Z3DImg::imageBlockSize().z) / 10;
  //    uint32_t sizeScale = 1;
  //    size.x = (size.x + sizeScale - 1) / sizeScale;
  //    size.y = (size.y + sizeScale - 1) / sizeScale;
  //    m_blockIDsRenderTarget.resize(size);
  //  }
}

// void Z3DImgFilter::invalidateAllFRVolumeSlices()
//{
//   m_FRVolumeSlicesValidState.clear();
//   m_FRVolumeSlicesValidState.resize(m_maxNumOfFullResolutionVolumeSlice, false);
// }

void Z3DImgFilter::volumeChanged() {}

void Z3DImgFilter::channelRangeChanged()
{
  m_channelRangeChanged = true;
}

bool Z3DImgFilter::depthPickAtScreenPoint(int x,
                                          int y,
                                          int width,
                                          int height,
                                          glm::ivec2& outPos2D,
                                          int& outTargetWidth,
                                          int& outTargetHeight,
                                          float& outDepth) const
{
  if (!m_imgRaycasterRenderer.hasVisibleRendering() || !m_3dImg ||
      hasCollapsedAxis(m_rendererParameters.coordTransform.scale(), m_3dImg->is2DData())) {
    return false;
  }

  CHECK_GT(width, 0);
  CHECK_GT(height, 0);
  if (m_globalParameters.pickingManager.hasQueryOverride()) {
    CHECK_NE(m_imgObjId, 0u);
    const std::optional<Z3DPickingManager::ImageDepthSample> sample =
      m_globalParameters.pickingManager.imageDepthAtPhysicalInput(m_imgObjId, glm::ivec2(x, y));
    if (!sample.has_value()) {
      return false;
    }

    outPos2D = sample->bottomLeftUnprojectionPixel();
    outTargetWidth = static_cast<int>(sample->fullPhysicalExtent.x);
    outTargetHeight = static_cast<int>(sample->fullPhysicalExtent.y);
    outDepth = sample->depth;
    return true;
  }

  const bool monoValid = m_transparentValid[MonoEye] && static_cast<bool>(m_transparentTargets[MonoEye]);
  const bool rightValid = m_transparentValid[RightEye] && static_cast<bool>(m_transparentTargets[RightEye]);
  if (!monoValid && !rightValid) {
    return false;
  }

  const Z3DScratchResourcePool::RenderTargetLease& lease =
    monoValid ? m_transparentTargets[MonoEye] : m_transparentTargets[RightEye];
  const glm::uvec2 targetSize =
    (lease.descriptor.size.x > 0u && lease.descriptor.size.y > 0u)
      ? lease.descriptor.size
      : glm::uvec2(static_cast<uint32_t>(std::max(1, width)), static_cast<uint32_t>(std::max(1, height)));
  outTargetWidth = static_cast<int>(targetSize.x);
  outTargetHeight = static_cast<int>(targetSize.y);

  outPos2D = glm::ivec2(x, outTargetHeight - y);
  outPos2D.x = std::clamp(outPos2D.x, 0, outTargetWidth - 1);
  outPos2D.y = std::clamp(outPos2D.y, 0, outTargetHeight - 1);

  if (lease.hasGLRenderTarget()) {
    outDepth = lease.glRenderTarget().depthAtPos(outPos2D);
    return true;
  }

  if (!lease.hasVulkanImage()) {
    return false;
  }

  ZVulkanTexture* depthTex = lease.depthAttachmentTexture();
  if (depthTex == nullptr) {
    return false;
  }

  float depth = 1.0f;
  try {
    depthTex->downloadSubImage(&depth,
                               sizeof(depth),
                               vk::Offset3D{outPos2D.x, outPos2D.y, 0},
                               vk::Extent3D{1u, 1u, 1u},
                               vk::ImageAspectFlagBits::eDepth);
  }
  catch (const std::exception& e) {
    LOG(ERROR) << "Vulkan depth download failed: " << e.what();
    return false;
  }

  outDepth = depth;
  return true;
}

std::optional<float> Z3DImgFilter::vulkanTransparentDepthAt(glm::uvec2 topLeftAttachmentPixel) const
{
  if (!m_imgRaycasterRenderer.hasVisibleRendering() || !m_3dImg) {
    return std::nullopt;
  }

  const bool monoValid = m_transparentValid[MonoEye] && static_cast<bool>(m_transparentTargets[MonoEye]);
  const bool rightValid = m_transparentValid[RightEye] && static_cast<bool>(m_transparentTargets[RightEye]);
  if (!monoValid && !rightValid) {
    return std::nullopt;
  }

  const Z3DScratchResourcePool::RenderTargetLease& lease =
    monoValid ? m_transparentTargets[MonoEye] : m_transparentTargets[RightEye];
  if (!lease.hasVulkanImage()) {
    return std::nullopt;
  }

  ZVulkanTexture* const depthTexture = lease.depthAttachmentTexture();
  if (depthTexture == nullptr) {
    return std::nullopt;
  }

  CHECK_GT(lease.descriptor.size.x, 0u);
  CHECK_GT(lease.descriptor.size.y, 0u);
  CHECK_LT(topLeftAttachmentPixel.x, lease.descriptor.size.x);
  CHECK_LT(topLeftAttachmentPixel.y, lease.descriptor.size.y);

  float depth = 1.0f;
  const uint32_t attachmentY = lease.descriptor.size.y - 1u - topLeftAttachmentPixel.y;
  depthTexture->downloadSubImage(
    &depth,
    sizeof(depth),
    vk::Offset3D{static_cast<int32_t>(topLeftAttachmentPixel.x), static_cast<int32_t>(attachmentY), 0},
    vk::Extent3D{1u, 1u, 1u},
    vk::ImageAspectFlagBits::eDepth);
  return depth;
}

bool Z3DImgFilter::unprojectDepthToImageCoordRounded(const glm::ivec2& pos2D,
                                                     double depth,
                                                     int targetWidth,
                                                     int targetHeight,
                                                     glm::vec3& outCoord)
{
  CHECK(m_3dImg);
  const glm::vec3 fpos3D = get3DPosition(pos2D, depth, targetWidth, targetHeight);
  outCoord = glm::round(glm::applyMatrix(inverseCoordTransform(), fpos3D));
  return glm::all(glm::greaterThanEqual(outCoord, glm::vec3(0.f))) &&
         glm::all(glm::lessThan(outCoord, glm::vec3(m_3dImg->dimensions())));
}

glm::vec3 Z3DImgFilter::getFirstHit3DPosition(int x, int y, int width, int height, bool& success)
{
  glm::vec3 res(-1);
  success = false;

  glm::ivec2 pos2D(0, 0);
  int targetWidth = 0;
  int targetHeight = 0;
  float depth = 1.0f;
  if (!depthPickAtScreenPoint(x, y, width, height, pos2D, targetWidth, targetHeight, depth)) {
    return res;
  }

  success = unprojectDepthToImageCoordRounded(pos2D, static_cast<double>(depth), targetWidth, targetHeight, res);
  return res;
}

glm::vec3 Z3DImgFilter::getMaxInten3DPositionUnderScreenPoint(int x, int y, int width, int height, bool& success)
{
  glm::vec3 res(-1);
  glm::vec3 des(-1);
  success = false;

  if (!m_3dImg) {
    return res;
  }

  const ZImgInfo info = m_3dImg->imgPack().imgInfo();
  if (m_seedTraceSourceChannel >= info.numChannels) {
    return glm::vec3(-1);
  }

  glm::ivec2 pos2D(0, 0);
  int targetWidth = 0;
  int targetHeight = 0;
  float depth = 1.0f;
  if (!depthPickAtScreenPoint(x, y, width, height, pos2D, targetWidth, targetHeight, depth)) {
    return res;
  }

  success = unprojectDepthToImageCoordRounded(pos2D, static_cast<double>(depth), targetWidth, targetHeight, res);

  if (success) {
    (void)unprojectDepthToImageCoordRounded(pos2D, 1.0, targetWidth, targetHeight, des);
    if (glm::length(des - res) <= 1.f) { // res is last pixel along current ray direction
      return res;
    }
  }

  // Find maximum intensity voxel start from res along des direction.
  if (success) {
    double maxInten = m_3dImg->imgPack().value(res.x, res.y, res.z, m_seedTraceSourceChannel, 0);
    glm::vec3 p = res;
    glm::vec3 d = des - res;
    float N = std::max(std::max(std::abs(d.x), std::abs(d.y)), std::abs(d.z));
    glm::vec3 stepSize = d / N;
    while (true) {
      p = p + stepSize;
      glm::vec3 roundP = glm::round(p);
      if (roundP.x < 0 || roundP.x >= m_3dImg->imgPack().imgInfo().width || roundP.y < 0 ||
          roundP.y >= m_3dImg->imgPack().imgInfo().height || roundP.z < 0 ||
          roundP.z >= m_3dImg->imgPack().imgInfo().depth) {
        break;
      }
      double inten = m_3dImg->imgPack().value(roundP.x, roundP.y, roundP.z, m_seedTraceSourceChannel, 0);
      if (inten > maxInten) {
        maxInten = inten;
        res = roundP;
      }
    }
  }
  return res;
}

glm::vec3 Z3DImgFilter::get3DPosition(glm::ivec2 pos2D, int width, int height, Z3DRenderTarget& target)
{
  glm::mat4 projection = m_globalParameters.camera.get().projectionMatrix(MonoEye);
  glm::mat4 modelview = m_globalParameters.camera.get().viewMatrix(MonoEye);

  glm::ivec4 viewport;
  viewport[0] = 0;
  viewport[1] = 0;
  viewport[2] = width;
  viewport[3] = height;

  GLfloat WindowPosZ = target.depthAtPos(pos2D);
  const glm::vec3 win(pos2D.x, pos2D.y, WindowPosZ);
  glm::vec3 pos;
  if (m_rendererBase.activeBackend() == RenderBackend::Vulkan) {
    pos = glm::unProjectZO(win, modelview, projection, viewport);
  } else {
    pos = glm::unProjectNO(win, modelview, projection, viewport);
  }

  return pos;
}

glm::vec3 Z3DImgFilter::get3DPosition(glm::ivec2 pos2D, double depth, int width, int height)
{
  glm::mat4 projection = m_globalParameters.camera.get().projectionMatrix(MonoEye);
  glm::mat4 modelview = m_globalParameters.camera.get().viewMatrix(MonoEye);

  glm::ivec4 viewport;
  viewport[0] = 0;
  viewport[1] = 0;
  viewport[2] = width;
  viewport[3] = height;

  const glm::vec3 win(pos2D.x, pos2D.y, depth);
  glm::vec3 pos;
  if (m_rendererBase.activeBackend() == RenderBackend::Vulkan) {
    pos = glm::unProjectZO(win, modelview, projection, viewport);
  } else {
    pos = glm::unProjectNO(win, modelview, projection, viewport);
  }

  return pos;
}

Z3DRenderTarget& Z3DImgFilter::transparentTarget(Z3DEye eye)
{
  return ensureRenderTarget(m_transparentTargets[eye]);
}

Z3DRenderTarget& Z3DImgFilter::opaqueTarget(Z3DEye eye)
{
  return ensureRenderTarget(m_opaqueTargets[eye]);
}

Z3DRenderTarget& Z3DImgFilter::ensureRenderTarget(Z3DScratchResourcePool::RenderTargetLease& lease)
{
  if (!lease.renderTarget || lease.renderTarget->size() != m_outputSize) {
    lease.release();
    CHECK_GT(m_outputSize.x, 0u);
    CHECK_GT(m_outputSize.y, 0u);
    m_rendererBase.acquirePersistentTempRenderTarget2D(lease, m_outputSize);
  }
  return *lease.renderTarget;
}

void Z3DImgFilter::releaseAllRenderTargets()
{
  for (auto& lease : m_transparentTargets) {
    lease.release();
  }
  for (auto& lease : m_opaqueTargets) {
    lease.release();
  }
}

void Z3DImgFilter::markTargetsInvalid()
{
  m_transparentValid.fill(false);
  m_opaqueValid.fill(false);
}

} // namespace nim
