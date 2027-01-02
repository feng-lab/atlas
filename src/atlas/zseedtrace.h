#pragma once

#include "zneutubetraceinteractive.h"

#include <array>
#include <cstddef>
#include <functional>
#include <memory>
#include <optional>
#include <QPointer>
#include <vector>

class QString;

namespace nim {

class ZDoc;
class ZImgPack;
class ZSwcPack;
class ZSwcDoc;
class Z3DRenderingEngine;
class ZTraceSettings;
struct ZTraceSignal;

[[nodiscard]] TraceConfig interactiveTraceConfig(const ZTraceSettings& settings);
[[nodiscard]] double
interactiveTraceZToXYRatio(const ZTraceSettings& settings, size_t imageId, size_t channel, const ZImgInfo& info);

struct SeedTraceOptions
{
  SeedTraceMode mode = SeedTraceMode::Trace;
  std::optional<double> radius;
  double fitScale = 1.;
  SeedTraceFrame frame = SeedTraceFrame::Image;
  bool denseOutput = false;
};

struct InteractiveSeedResult
{
  SeedTraceResult trace;
  size_t nativeNodes = 0; // After attachment, before optional resampling.
};

[[nodiscard]] InteractiveSeedResult traceInteractiveSeed(const ZTraceSignal& signal,
                                                         const ZSwc* /*nullable*/ host,
                                                         const std::array<double, 3>& seed,
                                                         const TraceConfig& config,
                                                         double zToXYRatio,
                                                         const folly::CancellationToken& token,
                                                         const SeedTraceOptions& options = {});

// A proposal keeps just the branch added to the host, in final parent order.
struct TraceBranch
{
  std::optional<size_t> anchor;
  std::vector<SwcNode> chain;

  void appendTo(ZSwc& swc, ZSwc::SwcTreeNode parent, bool select) const;
};

[[nodiscard]] TraceBranch seedTraceBranch(ZSwc& result, bool attaching);

void initializeTracedSwcView(Z3DRenderingEngine& engine, size_t imageId, size_t treeId, const QString& swcTypeName);

// A context menu holds the identity of the chosen view, never a copy of its geometry.
struct SeedTraceTarget
{
  size_t id;
  QPointer<ZSwcPack> pack;
  [[nodiscard]] bool writableIn(ZSwcDoc& doc) const;
};

void startSeedTraceInteractive(ZDoc& doc,
                               const QString& actionName,
                               size_t sourceImgObjId,
                               const std::shared_ptr<ZImgPack>& imgPack,
                               size_t sc,
                               size_t t,
                               std::array<double, 3> seed,
                               const QString& traceConfigPath,
                               std::optional<SeedTraceTarget> target,
                               bool promoteNewSwcToExistingTarget,
                               std::function<void(size_t newSwcId)> onNewSwcCreated = {});

} // namespace nim
