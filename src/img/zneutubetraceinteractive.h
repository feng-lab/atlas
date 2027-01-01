#pragma once

#include "zneutubetraceconfig.h"
#include "zneutubetracedefs.h"

#include "zimg.h"
#include "zswc.h"
#include "zfolly.h"

#include <array>
#include <cstddef>
#include <memory>
#include <optional>

namespace nim {

class ZVoxelVolume;

enum class SeedTraceFrame
{
  Image,
  SeedRelative
};

enum class SeedTraceMode
{
  Trace,
  TraceWithDiagnostics,
  FitOnly
};

struct SeedTraceDiagnostics
{
  // The optimized seed before extension or end trimming.
  std::array<double, 3> center; // Image voxel coordinates.
  std::array<double, 3> axis; // Forward unit vector in isotropized trace space.
  double radius; // Center Rx in XY voxels, as used for the SWC circles.

  // The native correlation and raw means on the nonnegative and negative parts of the seed field.
  // A mean is NaN when none of its samples are valid.
  double correlation;
  double innerSignal;
  double outerSignal;
  double validFraction; // Fraction of non-NaN samples across the entire field.

  // Only meaningful after growth.
  TraceStatus backwardStatus;
  TraceStatus forwardStatus;
};

struct SeedTraceResult
{
  // For "trace new": a newly created SWC (typically a single-root chain).
  // For "trace into host": the full host SWC after appending/connecting the new branch.
  std::unique_ptr<ZSwc> swc;

  // Number of newly created SWC nodes along the traced branch (0 when no trace result was produced).
  size_t newNodes = 0;

  // Present when requested and a seed was fit, even if no branch survives trimming.
  std::optional<SeedTraceDiagnostics> diagnostics;
};

// Initial radii use the bounds of the native seed fitter, in XY voxels.
[[nodiscard]] bool isValidSeedRadius(double radius);

// Independent seed fits can widen the model while sampling the original voxels.
[[nodiscard]] bool isValidSeedFitScale(double scale);

// In-memory seeded tracing (GUI-facing).
//
// These are ports of the legacy neuTube interactive seeded-trace behavior, but expressed purely in terms of
// Atlas-native types (`ZImg`, `ZSwc`). The caller is responsible for loading images, selecting a trace target, and
// applying results to the document model/undo stack.
//
// Inputs:
// - `signal`: image volume (may be multi-channel/time; tracing uses the selected `c`/`t`)
// - `position`: seed in image voxel coordinates (x,y,z). Fractional x/y are allowed; z is typically an integer slice.
// - `cfg`: already-resolved trace configuration (including any level overrides)
// - `zToXYRatio`: tracing anisotropy in voxel coordinates (`voxelSizeZ / voxelSizeXY`).
// - `mode`: trace normally, also measure the initial fit, or stop at that fit before growing either end.
// - `seedRadius`: optional starting radius in XY voxels. The fitter refines this radius directly, skipping
//   the coarse radius/scale grid. Omitting the hint preserves the full legacy search.
//
// - fitScale: native XY voxels per model unit. Applies only to independent traces. Input positions,
//   optional radii, diagnostics and SWC output always use the original image coordinates.
// - frame: SeedRelative computes geometry near the seed and offsets only integer source indices.
//   Image retains the existing coordinate arithmetic for direct comparison.
//
// Output:
// - `SeedTraceResult::swc` is null when no branch was produced.
// - For the host-SWC variant, `SeedTraceResult::swc` is always non-null (returns a copy of `hostSwc` when no-op).
[[nodiscard]] SeedTraceResult
traceSeedNewSwcLegacyLike(const ZImg& signal,
                          const std::array<double, 3>& position,
                          const TraceConfig& cfg,
                          double zToXYRatio,
                          size_t c = 0,
                          size_t t = 0,
                          folly::CancellationToken cancellationToken = folly::CancellationToken(),
                          SeedTraceMode mode = SeedTraceMode::Trace,
                          std::optional<double> seedRadius = std::nullopt,
                          double fitScale = 1.0,
                          SeedTraceFrame frame = SeedTraceFrame::Image);

// Overload for read-only voxel volumes (single-channel/time view).
[[nodiscard]] SeedTraceResult
traceSeedNewSwcLegacyLike(const ZVoxelVolume& signal,
                          const std::array<double, 3>& position,
                          const TraceConfig& cfg,
                          double zToXYRatio,
                          folly::CancellationToken cancellationToken = folly::CancellationToken(),
                          SeedTraceMode mode = SeedTraceMode::Trace,
                          std::optional<double> seedRadius = std::nullopt,
                          double fitScale = 1.0,
                          SeedTraceFrame frame = SeedTraceFrame::Image);

[[nodiscard]] SeedTraceResult
traceSeedIntoHostSwcLegacyLike(const ZImg& signal,
                               const ZSwc& hostSwc,
                               const std::array<double, 3>& position,
                               const TraceConfig& cfg,
                               double zToXYRatio,
                               size_t c = 0,
                               size_t t = 0,
                               folly::CancellationToken cancellationToken = folly::CancellationToken(),
                               SeedTraceMode mode = SeedTraceMode::Trace,
                               std::optional<double> seedRadius = std::nullopt);

// Overload for read-only voxel volumes (single-channel/time view).
[[nodiscard]] SeedTraceResult
traceSeedIntoHostSwcLegacyLike(const ZVoxelVolume& signal,
                               const ZSwc& hostSwc,
                               const std::array<double, 3>& position,
                               const TraceConfig& cfg,
                               double zToXYRatio,
                               folly::CancellationToken cancellationToken = folly::CancellationToken(),
                               SeedTraceMode mode = SeedTraceMode::Trace,
                               std::optional<double> seedRadius = std::nullopt);

} // namespace nim
