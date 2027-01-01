#include "zneutubetraceinteractive.h"

#include "zneutube3dgeom.h"
#include "zneutubeimgsampling.h"
#include "zneutubelocalneuroseg.h"
#include "zneutubelocsegchain.h"
#include "zneutubelocsegchaincircle.h"
#include "zneutubelocsegchaintrace.h"
#include "zneutubestackfitoptions.h"
#include "zneutubetraceconnect.h"
#include "zneutubetraceworkspace.h"
#include "zneutubetraceswclabelstack.h"
#include "zneutubetracezscale.h"

#include "zsparsevoxelmask.h"
#include "zswcgeometrymaskvolume.h"
#include "zswcspatialindex.h"

#include "zcancellation.h"
#include "zlog.h"
#include "zswcops.h"

#include "zcommandlineflags.h"

#include <array>
#include <cmath>
#include <type_traits>
#include <utility>
#include <vector>

ABSL_FLAG(bool,
          atlas_trace_use_swc_geometry_mask,
          true,
          "Use a continuous-geometry SWC spatial index for host-SWC mask queries when available. "
          "Disable to force legacy voxel-mask semantics (useful for parity tests).");

namespace nim {

namespace {

constexpr double TzPiOver4LegacyLike = 0.78539816339744830961566084582;

template<typename TSignal>
[[nodiscard]] SeedTraceDiagnostics
measureSeedFit(const LocalNeuroseg& seed, const TSignal& signal, double zToXYRatio, const TraceWorkspace& tw)
{
  // The optimizer returns a dot product. Score its final geometry once, without changing the fit workspace.
  StackFitScore fit;
  fit.n = 4;
  fit.options = {static_cast<int>(StackFitOption::Corrcoef),
                 static_cast<int>(StackFitOption::MeanSignal),
                 static_cast<int>(StackFitOption::OuterSignal),
                 static_cast<int>(StackFitOption::ValidSignalRatio)};
  (void)localNeurosegScorePLegacyLike(seed, signal, zToXYRatio, &fit);

  auto center = localNeurosegCenterLegacyLike(seed);
  center[2] /= zToXYRatio;
  std::array<double, 3> axis{0.0, 0.0, 1.0};
  rotateXZLegacyLike(axis, seed.seg.theta, seed.seg.psi, /*inverse*/ 0);
  return {.center = center,
          .axis = axis,
          .radius = neurosegRxLegacyLike(seed.seg, NeuroposReferenceLegacyLike::Center),
          .correlation = fit.scores[0],
          .innerSignal = fit.scores[1],
          .outerSignal = fit.scores[2],
          .validFraction = fit.scores[3],
          .backwardStatus = tw.traceStatus[0],
          .forwardStatus = tw.traceStatus[1]};
}

// Map the model's continuous sample positions directly into the source. Interpolating
// eight already scaled voxel values would instead fit an aliased, coarser image.
template<typename Source>
class ScaledSeedSignal final : public ZVoxelVolume
{
public:
  ScaledSeedSignal(const Source& source, double scale)
    : m_source(source)
    , m_scale(scale)
  {}

  bool isEmpty() const override
  {
    return m_source.isEmpty();
  }
  size_t width() const override
  {
    return static_cast<size_t>(lastX()) + 1;
  }
  size_t height() const override
  {
    return static_cast<size_t>(lastY()) + 1;
  }
  size_t depth() const override
  {
    return m_source.depth();
  }
  double voxelSizeX() const override
  {
    return m_source.voxelSizeX() * m_scale;
  }
  double voxelSizeY() const override
  {
    return m_source.voxelSizeY() * m_scale;
  }
  double voxelSizeZ() const override
  {
    return m_source.voxelSizeZ();
  }
  ZVoxelValueType valueType() const override
  {
    return ZVoxelValueType::Float64;
  }

  double sampleInterior(double x, double y, double z) const override
  {
    return pointSampleLegacyLike(m_source, x * m_scale, y * m_scale, z);
  }

  double valueAsDouble(int x, int y, int z) const override
  {
    if (x < 0 || y < 0 || z < 0 || x > lastX() || y > lastY() || static_cast<size_t>(z) >= depth()) {
      return 0.;
    }
    // Integer voxel reads include the border, unlike interior fitting samples.
    const double px = x * m_scale;
    const double py = y * m_scale;
    const int x0 = static_cast<int>(px);
    const int y0 = static_cast<int>(py);
    auto voxel = [&](int i, int j) {
      if constexpr (std::is_same_v<Source, ZImg>) {
        return m_source.valueWithPad(i, j, z);
      } else {
        return m_source.valueAsDouble(i, j, z);
      }
    };
    auto row = [&](int j) {
      return std::lerp(voxel(x0, j), voxel(x0 + 1, j), px - x0);
    };
    return std::lerp(row(y0), row(y0 + 1), py - y0);
  }

  void setTraceBounds(TraceWorkspace& tw) const
  {
    // The last native voxel can fall between model-grid points. Preserve the
    // fractional extent and the existing maximum radius in native XY units.
    tw.traceRange[3] = lastX();
    tw.traceRange[4] = lastY();
    tw.dyvar[0] /= m_scale;
  }

private:
  double lastX() const
  {
    return static_cast<double>(m_source.width() - 1) / m_scale;
  }
  double lastY() const
  {
    return static_cast<double>(m_source.height() - 1) / m_scale;
  }

  const Source& m_source;
  double m_scale;
};

struct TraceCirclesResult
{
  std::vector<Geo3dCircle> circles;
  TraceWorkspace tw;
  std::optional<SeedTraceDiagnostics> diagnostics;
};

template<typename TSignal>
[[nodiscard]] TraceCirclesResult traceSeedToCirclesLegacyLikeImpl(const TSignal& signal,
                                                                  const std::array<double, 3>& position,
                                                                  const TraceConfig& cfg,
                                                                  double zToXYRatio,
                                                                  const folly::CancellationToken& cancellationToken,
                                                                  SeedTraceMode mode,
                                                                  std::optional<double> seedRadius,
                                                                  /*nullable*/ const ZSwc* hostSwc)
{
  TraceCirclesResult res;
  CHECK(std::isfinite(zToXYRatio));
  CHECK(zToXYRatio > 0.0);
  CHECK(!seedRadius || isValidSeedRadius(*seedRadius));

  locsegChainDefaultTraceWorkspaceLegacyLike(res.tw, signal);
  if constexpr (requires { signal.setTraceBounds(res.tw); }) {
    signal.setTraceBounds(res.tw);
  }
  res.tw.cancellationToken = cancellationToken;
  res.tw.refit = cfg.refit;
  res.tw.tuneEnd = cfg.tuneEnd;
  res.tw.resolution = traceResolutionFromZToXYRatioLegacyLike(zToXYRatio);

  if (signal.depth() == 1) {
    res.tw.minScore = cfg.min2dScore;
  } else {
    res.tw.minScore = cfg.minManualScore;
  }

  if (hostSwc) {
    // Only attachment uses a traced-region mask to stop and trim the new branch.
    if (absl::GetFlag(FLAGS_atlas_trace_use_swc_geometry_mask)) {
      auto idx = std::make_shared<ZSwcSpatialIndex>();
      idx->setZToXYRatio(zToXYRatio);
      idx->rebuild(*hostSwc);
      res.tw.traceMaskVolume =
        std::make_unique<ZSwcGeometryMaskVolume>(std::move(idx), signal.width(), signal.height(), signal.depth());
    } else {
      auto swcMask = std::make_unique<ZSparseVoxelMask>(signal.width(), signal.height(), signal.depth());
      swcMask->clearU8(0);
      labelSwcIntoMaskLegacyLike(*hostSwc, *swcMask, zToXYRatio, /*value*/ 255);
      res.tw.traceMaskVolume = std::move(swcMask);
    }
  }

  LocalNeuroseg seedLocseg;
  seedLocseg.seg.r1 = seedRadius.value_or(3.0);
  seedLocseg.seg.c = 0.0;
  seedLocseg.seg.h = 11.0;
  seedLocseg.seg.theta = TzPiOver4LegacyLike;
  seedLocseg.seg.psi = 0.0;
  seedLocseg.seg.curvature = 0.0;
  seedLocseg.seg.alpha = 0.0;
  seedLocseg.seg.scale = 1.0;
  setNeurosegPositionLegacyLike(seedLocseg,
                                {position[0], position[1], position[2] * zToXYRatio},
                                NeuroposReferenceLegacyLike::Center);

  VLOG(1) << fmt::format("Seed trace: optimize seed at ({:.3f}, {:.3f}, {:.3f})",
                         position[0],
                         position[1],
                         position[2]);

  maybeCancel(res.tw.cancellationToken);
  // As in auto tracing with a known width, option 0 preserves the supplied radius through position
  // and orientation search, then refines radius and scale continuously without the coarse 1–10 grid.
  const int fitOption = seedRadius ? 0 : 1;
  const double seedScore =
    localNeurosegOptimizeWLegacyLike(seedLocseg, signal, zToXYRatio, fitOption, res.tw.fitWorkspace);
  maybeCancel(res.tw.cancellationToken);

  VLOG(1) << fmt::format("Seed trace: seed optimize score={:.6f} (minScore={:.6f})", seedScore, res.tw.minScore);

  if (mode == SeedTraceMode::FitOnly) {
    res.diagnostics = measureSeedFit(seedLocseg, signal, zToXYRatio, res.tw);
    return res;
  }

  TraceRecord seedTr;
  traceRecordReset(seedTr);
  traceRecordSetFixPoint(seedTr, 0.0);
  traceRecordSetDirection(seedTr, TraceDirection::BothDir);

  LocsegChain chain;
  LocsegNode node;
  node.locseg = seedLocseg;
  node.tr = seedTr;
  (void)chain.addNode(std::move(node), LocsegChainEndLegacyLike::Tail);

  traceWorkspaceSetTraceStatusLegacyLike(res.tw, TraceStatus::Normal, TraceStatus::Normal);

  VLOG(1) << "Seed trace: tracing chain ...";
  traceLocsegLegacyLike(signal, zToXYRatio, chain, res.tw);
  maybeCancel(res.tw.cancellationToken);
  VLOG(1) << fmt::format("Seed trace: chain trace done (len={}, status=[{},{}])",
                         chain.length(),
                         static_cast<int>(res.tw.traceStatus[0]),
                         static_cast<int>(res.tw.traceStatus[1]));

  if (mode == SeedTraceMode::TraceWithDiagnostics) {
    // The chain owns a copy, so seedLocseg still describes the initial fit even after refitting the ends.
    res.diagnostics = measureSeedFit(seedLocseg, signal, zToXYRatio, res.tw);
  }

  (void)locsegChainRemoveOverlapEndsLegacyLike(chain);
  locsegChainRemoveTurnEndsLegacyLike(chain, 1.0);

  res.circles = locsegChainToGeo3dCircleArrayZLegacyLike(chain, zToXYRatio);
  return res;
}

[[nodiscard]] ZImg traceSignalViewLegacyLike(const ZImg& signal, size_t c, size_t t)
{
  if (signal.isEmpty()) {
    return {};
  }

  const ZImgInfo info = signal.info();
  if (c >= info.numChannels || t >= info.numTimes) {
    throw ZException(
      fmt::format("Seed trace: invalid channel/time selection (c={}, t={}) for signal <{}>.", c, t, info));
  }

  return signal.createView(static_cast<index_t>(c), static_cast<index_t>(t));
}

// Port of the start/end trimming used by the seeded-trace codepaths.
// Returns [start,end) indices into `circles`.
[[nodiscard]] std::pair<int, int> trimmedCircleIndexRangeLegacyLike(const TraceWorkspace& tw,
                                                                    const std::vector<Geo3dCircle>& circles)
{
  if (circles.empty()) {
    return {0, 0};
  }

  int start = 0;
  int end = static_cast<int>(circles.size());

  if (traceWorkspaceMaskValueLegacyLike(tw, circles.front().center) > 0) {
    for (int i = 1; i < static_cast<int>(circles.size()); ++i) {
      start = i - 1;
      if (traceWorkspaceMaskValueLegacyLike(tw, circles[static_cast<size_t>(i)].center) == 0) {
        break;
      }
    }
  }

  if (circles.size() > 1) {
    if (traceWorkspaceMaskValueLegacyLike(tw, circles.back().center) > 0) {
      for (int i = static_cast<int>(circles.size()) - 2; i >= 0; --i) {
        end = i + 2;
        if (traceWorkspaceMaskValueLegacyLike(tw, circles[static_cast<size_t>(i)].center) == 0) {
          break;
        }
      }
    }
  }

  return {start, end};
}

template<typename TSignal>
[[nodiscard]] SeedTraceResult traceSeedNewSwcFromSignalViewLegacyLike(const TSignal& signal,
                                                                      const std::array<double, 3>& position,
                                                                      const TraceConfig& cfg,
                                                                      double zToXYRatio,
                                                                      folly::CancellationToken cancellationToken,
                                                                      SeedTraceMode mode,
                                                                      std::optional<double> seedRadius)
{
  if (signal.isEmpty()) {
    return {};
  }

  if (mode != SeedTraceMode::FitOnly) {
    LOG(INFO) << fmt::format("Seed trace (new SWC): seed=({:.3f}, {:.3f}, {:.3f})",
                             position[0],
                             position[1],
                             position[2]);
  }

  const TraceCirclesResult tr =
    traceSeedToCirclesLegacyLikeImpl(signal, position, cfg, zToXYRatio, cancellationToken, mode, seedRadius, nullptr);
  SeedTraceResult res;
  res.diagnostics = tr.diagnostics;
  if (tr.circles.empty()) {
    VLOG(1) << "Seed trace: no circles produced.";
    return res;
  }

  maybeCancel(cancellationToken);
  const auto [start, end] = trimmedCircleIndexRangeLegacyLike(tr.tw, tr.circles);
  if (start >= end) {
    VLOG(1) << "Seed trace: circle range empty after trimming.";
    return res;
  }

  auto swc = std::make_unique<ZSwc>();
  ZSwc::SwcTreeNode parent = swc->end();

  for (int i = start; i < end; ++i) {
    const Geo3dCircle& circle = tr.circles[static_cast<size_t>(i)];
    SwcNode swcNode(/*id*/ 1,
                    /*type*/ 0,
                    circle.center[0],
                    circle.center[1],
                    circle.center[2],
                    circle.radius,
                    /*parentID*/ -1);
    swcNode.selected = true;

    if (i == start) {
      parent = swc->appendRoot(swcNode);
    } else {
      parent = swc->appendChild(parent, swcNode);
    }
  }

  // `ZNeuronConstructor::reconstruct` resorts IDs before returning its ZSwcTree.
  resortId(*swc);

  res.newNodes = static_cast<size_t>(end - start);
  res.swc = std::move(swc);
  LOG(INFO) << fmt::format("Seed trace (new SWC): done (newNodes={})", res.newNodes);
  return res;
}

template<typename TSignal>
[[nodiscard]] SeedTraceResult traceSeedIntoHostSwcFromSignalViewLegacyLike(const TSignal& signal,
                                                                           const ZSwc& hostSwc,
                                                                           const std::array<double, 3>& position,
                                                                           const TraceConfig& cfg,
                                                                           double zToXYRatio,
                                                                           folly::CancellationToken cancellationToken,
                                                                           SeedTraceMode mode,
                                                                           std::optional<double> seedRadius)
{
  SeedTraceResult res;
  res.swc = std::make_unique<ZSwc>(hostSwc);
  for (auto& tn : *res.swc) {
    tn.selected = false;
  }

  if (signal.isEmpty()) {
    return res;
  }

  LOG(INFO) << fmt::format("Seed trace (attach): seed=({:.3f}, {:.3f}, {:.3f})", position[0], position[1], position[2]);

  std::vector<ZSwc::SwcTreeNode> hostRoots;
  hostRoots.reserve(res.swc->numRoots());
  for (auto it = res.swc->beginRoot(); it != res.swc->endRoot(); ++it) {
    hostRoots.emplace_back(ZSwc::SwcTreeNode(it));
  }

  const TraceCirclesResult tr = traceSeedToCirclesLegacyLikeImpl(signal,
                                                                 position,
                                                                 cfg,
                                                                 zToXYRatio,
                                                                 cancellationToken,
                                                                 mode,
                                                                 seedRadius,
                                                                 res.swc.get());
  res.diagnostics = tr.diagnostics;
  if (tr.circles.empty()) {
    LOG(INFO) << "Seed trace (attach): no circles produced.";
    return res;
  }

  const auto [start, end] = trimmedCircleIndexRangeLegacyLike(tr.tw, tr.circles);
  const int trimmedCount = end - start;
  if (start >= end || trimmedCount <= 1) {
    LOG(INFO) << "Seed trace (attach): circle range empty after trimming.";
    return res;
  }

  ZSwc::SwcTreeNode parent = res.swc->end();
  ZSwc::SwcTreeNode branchRoot = res.swc->end();

  for (int i = start; i < end; ++i) {
    const Geo3dCircle& circle = tr.circles[static_cast<size_t>(i)];
    SwcNode swcNode(/*id*/ 1,
                    /*type*/ 0,
                    circle.center[0],
                    circle.center[1],
                    circle.center[2],
                    circle.radius,
                    /*parentID*/ -1);
    swcNode.selected = true;

    if (i == start) {
      parent = res.swc->appendRoot(swcNode);
      branchRoot = parent;
    } else {
      parent = res.swc->appendChild(parent, swcNode);
    }
    ++res.newNodes;
  }

  if (!ZSwc::isNull(branchRoot)) {
    connectBranchToHostLegacyLike(*res.swc, hostRoots, branchRoot, signal);
  } else {
    LOG(ERROR) << "traceSeedIntoHostSwcLegacyLike: internal error (null branch root after append).";
  }

  // `ZNeuronConstructor::reconstruct` resorts IDs before returning its ZSwcTree.
  resortId(*res.swc);

  LOG(INFO) << fmt::format("Seed trace (attach): done (newNodes={})", res.newNodes);
  return res;
}

template<typename Source>
[[nodiscard]] SeedTraceResult traceScaledSeed(const Source& signal,
                                              std::array<double, 3> position,
                                              const TraceConfig& cfg,
                                              double zToXYRatio,
                                              const folly::CancellationToken& token,
                                              SeedTraceMode mode,
                                              std::optional<double> seedRadius,
                                              double scale)
{
  CHECK(isValidSeedFitScale(scale));
  if (signal.isEmpty()) {
    return {};
  }
  position[0] /= scale;
  position[1] /= scale;
  if (seedRadius) {
    *seedRadius /= scale;
  }
  // Scaling both XY and the Z/XY ratio scales the entire isotropic trace
  // space uniformly. Directions and image-plane indices in Z are unchanged.
  const ScaledSeedSignal view(signal, scale);
  auto result =
    traceSeedNewSwcFromSignalViewLegacyLike(view, position, cfg, zToXYRatio / scale, token, mode, seedRadius);
  if (result.diagnostics) {
    result.diagnostics->center[0] *= scale;
    result.diagnostics->center[1] *= scale;
    result.diagnostics->radius *= scale;
  }
  if (result.swc) {
    for (auto& node : *result.swc) {
      node.x *= scale;
      node.y *= scale;
      node.radius *= scale;
    }
  }
  return result;
}

} // namespace

bool isValidSeedRadius(double radius)
{
  // r1 is the first variable of the fitter. Use its actual bounds to avoid silently clipping a supplied start.
  LocsegFitWorkspace fit;
  defaultLocsegFitWorkspaceLegacyLike(fit);
  return std::isfinite(radius) && radius >= fit.varMin[0] && radius <= fit.varMax[0];
}

bool isValidSeedFitScale(double scale)
{
  // The independent trial mode covers native through the tested wider models.
  return std::isfinite(scale) && scale >= 1. && scale <= 2.5;
}

SeedTraceResult traceSeedNewSwcLegacyLike(const ZImg& signal,
                                          const std::array<double, 3>& position,
                                          const TraceConfig& cfg,
                                          double zToXYRatio,
                                          size_t c,
                                          size_t t,
                                          folly::CancellationToken cancellationToken,
                                          SeedTraceMode mode,
                                          std::optional<double> seedRadius,
                                          double fitScale)
{
  if (signal.isEmpty()) {
    return {};
  }

  const ZImg signalView = traceSignalViewLegacyLike(signal, c, t);
  if (fitScale != 1.) {
    return traceScaledSeed(signalView, position, cfg, zToXYRatio, cancellationToken, mode, seedRadius, fitScale);
  }
  return traceSeedNewSwcFromSignalViewLegacyLike(signalView,
                                                 position,
                                                 cfg,
                                                 zToXYRatio,
                                                 cancellationToken,
                                                 mode,
                                                 seedRadius);
}

SeedTraceResult traceSeedNewSwcLegacyLike(const ZVoxelVolume& signal,
                                          const std::array<double, 3>& position,
                                          const TraceConfig& cfg,
                                          double zToXYRatio,
                                          folly::CancellationToken cancellationToken,
                                          SeedTraceMode mode,
                                          std::optional<double> seedRadius,
                                          double fitScale)
{
  if (fitScale != 1.) {
    return traceScaledSeed(signal, position, cfg, zToXYRatio, cancellationToken, mode, seedRadius, fitScale);
  }
  return traceSeedNewSwcFromSignalViewLegacyLike(signal,
                                                 position,
                                                 cfg,
                                                 zToXYRatio,
                                                 cancellationToken,
                                                 mode,
                                                 seedRadius);
}

SeedTraceResult traceSeedIntoHostSwcLegacyLike(const ZImg& signal,
                                               const ZSwc& hostSwc,
                                               const std::array<double, 3>& position,
                                               const TraceConfig& cfg,
                                               double zToXYRatio,
                                               size_t c,
                                               size_t t,
                                               folly::CancellationToken cancellationToken,
                                               SeedTraceMode mode,
                                               std::optional<double> seedRadius)
{
  const ZImg signalView = traceSignalViewLegacyLike(signal, c, t);
  return traceSeedIntoHostSwcFromSignalViewLegacyLike(signalView,
                                                      hostSwc,
                                                      position,
                                                      cfg,
                                                      zToXYRatio,
                                                      cancellationToken,
                                                      mode,
                                                      seedRadius);
}

SeedTraceResult traceSeedIntoHostSwcLegacyLike(const ZVoxelVolume& signal,
                                               const ZSwc& hostSwc,
                                               const std::array<double, 3>& position,
                                               const TraceConfig& cfg,
                                               double zToXYRatio,
                                               folly::CancellationToken cancellationToken,
                                               SeedTraceMode mode,
                                               std::optional<double> seedRadius)
{
  return traceSeedIntoHostSwcFromSignalViewLegacyLike(signal,
                                                      hostSwc,
                                                      position,
                                                      cfg,
                                                      zToXYRatio,
                                                      cancellationToken,
                                                      mode,
                                                      seedRadius);
}

} // namespace nim
