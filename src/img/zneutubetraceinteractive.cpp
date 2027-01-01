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
#include <limits>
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

// In the seed-relative frame, work around an integer voxel near the seed.
// Translate only the integer lookup indices. Adding the origin to the sample
// before extracting the interpolation phase makes the optimizer crop-dependent.
template<typename Source>
class SeedSignal final : public ZVoxelVolume
{
public:
  SeedSignal(const Source& source, double scale, const std::array<double, 3>& origin, SeedTraceFrame frame)
    : m_source(source)
    , m_scale(scale)
    , m_origin(origin)
    , m_frame(frame)
  {}

  bool isEmpty() const override
  {
    return m_source.isEmpty();
  }
  size_t width() const override
  {
    return static_cast<size_t>((m_source.width() - 1) / m_scale) + 1;
  }
  size_t height() const override
  {
    return static_cast<size_t>((m_source.height() - 1) / m_scale) + 1;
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
    if (m_frame == SeedTraceFrame::Image) {
      return pointSampleLegacyLike(m_source, x * m_scale, y * m_scale, z);
    }
    return sample(x * m_scale, y * m_scale, z, true);
  }

  double valueAsDouble(int x, int y, int z) const override
  {
    return sample(x * m_scale, y * m_scale, z, false);
  }

  void setTraceBounds(TraceWorkspace& tw) const
  {
    tw.seedRelative = m_frame == SeedTraceFrame::SeedRelative;
    tw.traceRange = {-m_origin[0] / m_scale,
                     -m_origin[1] / m_scale,
                     -m_origin[2],
                     (m_source.width() - 1 - m_origin[0]) / m_scale,
                     (m_source.height() - 1 - m_origin[1]) / m_scale,
                     m_source.depth() - 1 - m_origin[2]};
    tw.dyvar[0] /= m_scale;
  }

private:
  double sample(double x, double y, double z, bool interior) const
  {
    auto inside = [&](double d, double anchor, size_t n) {
      return interior ? d > -anchor && d < n - 1 - anchor : d >= -anchor && d <= n - 1 - anchor;
    };
    if (!inside(x, m_origin[0], m_source.width()) || !inside(y, m_origin[1], m_source.height()) ||
        !inside(z, m_origin[2], m_source.depth())) {
      return interior ? std::numeric_limits<double>::quiet_NaN() : 0.;
    }
    const double x0 = std::floor(x), y0 = std::floor(y), z0 = std::floor(z);
    const double fx = x - x0, fy = y - y0, fz = z - z0;
    const int i = static_cast<int>(x0 + m_origin[0]), j = static_cast<int>(y0 + m_origin[1]),
              k = static_cast<int>(z0 + m_origin[2]);
    // Interpolation by differences preserves a constant voxel field exactly.
    auto interpolate = [&](auto voxel) {
      auto row = [&](int b, int c) {
        return std::lerp(voxel(i, b, c), voxel(i + (fx > 0.), b, c), fx);
      };
      auto plane = [&](int c) {
        return std::lerp(row(j, c), row(j + (fy > 0.), c), fy);
      };
      return std::lerp(plane(k), plane(k + (fz > 0.)), fz);
    };
    if constexpr (std::is_same_v<Source, ZImg>) {
      return imgTypeDispatcher(m_source.info(), [&]<typename T>() {
        const auto* data = m_source.template timeData<T>(0);
        return interpolate([&](int a, int b, int c) -> double {
          return data[(c * m_source.height() + b) * m_source.width() + a];
        });
      });
    } else {
      return interpolate([&](int a, int b, int c) {
        return m_source.valueAsDouble(a, b, c);
      });
    }
  }

  const Source& m_source;
  double m_scale;
  std::array<double, 3> m_origin;
  SeedTraceFrame m_frame;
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
[[nodiscard]] SeedTraceResult traceInSeedFrame(const Source& signal,
                                               std::array<double, 3> position,
                                               const TraceConfig& cfg,
                                               double zToXYRatio,
                                               const folly::CancellationToken& token,
                                               SeedTraceMode mode,
                                               std::optional<double> seedRadius,
                                               double scale,
                                               SeedTraceFrame frame)
{
  CHECK(isValidSeedFitScale(scale));
  if (signal.isEmpty()) {
    return {};
  }

  if (mode != SeedTraceMode::FitOnly) {
    LOG(INFO) << fmt::format("Seed trace (new SWC): seed=({:.3f}, {:.3f}, {:.3f})",
                             position[0],
                             position[1],
                             position[2]);
  }

  if (scale == 1. && frame == SeedTraceFrame::Image) {
    return traceSeedNewSwcFromSignalViewLegacyLike(signal, position, cfg, zToXYRatio, token, mode, seedRadius);
  }

  std::array<double, 3> origin{};
  if (frame == SeedTraceFrame::SeedRelative) {
    // Subtract the integer anchor before scaling, including on the Z axis.
    for (size_t i = 0; i < 3; ++i) {
      origin[i] = std::floor(position[i]);
      position[i] -= origin[i];
    }
  }
  position[0] /= scale;
  position[1] /= scale;
  if (seedRadius) {
    *seedRadius /= scale;
  }
  // Scaling both XY and the Z/XY ratio scales the entire isotropic trace
  // space uniformly. Directions and image-plane indices in Z are unchanged.
  const SeedSignal view(signal, scale, origin, frame);
  auto result =
    traceSeedNewSwcFromSignalViewLegacyLike(view, position, cfg, zToXYRatio / scale, token, mode, seedRadius);
  if (result.diagnostics) {
    auto& center = result.diagnostics->center;
    center[0] = center[0] * scale + origin[0];
    center[1] = center[1] * scale + origin[1];
    center[2] += origin[2];
    result.diagnostics->radius *= scale;
  }
  if (result.swc) {
    for (auto& node : *result.swc) {
      node.x = node.x * scale + origin[0];
      node.y = node.y * scale + origin[1];
      node.z += origin[2];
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
                                          double fitScale,
                                          SeedTraceFrame frame)
{
  const ZImg signalView = traceSignalViewLegacyLike(signal, c, t);
  return traceInSeedFrame(signalView, position, cfg, zToXYRatio, cancellationToken, mode, seedRadius, fitScale, frame);
}

SeedTraceResult traceSeedNewSwcLegacyLike(const ZVoxelVolume& signal,
                                          const std::array<double, 3>& position,
                                          const TraceConfig& cfg,
                                          double zToXYRatio,
                                          folly::CancellationToken cancellationToken,
                                          SeedTraceMode mode,
                                          std::optional<double> seedRadius,
                                          double fitScale,
                                          SeedTraceFrame frame)
{
  return traceInSeedFrame(signal, position, cfg, zToXYRatio, cancellationToken, mode, seedRadius, fitScale, frame);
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
