#include "zseedtrace.h"

#include "z3drenderingengine.h"
#include "zbackgroundtaskmanager.h"
#include "zcancellation.h"
#include "zdoc.h"
#include "zfolly.h"
#include "zimg.h"
#include "zimgdoc.h"
#include "zimgpack.h"
#include "zimgpackvoxelvolume.h"
#include "zswcdoc.h"
#include "zswcpack.h"
#include "zswcresampler.h"
#include "ztracesettings.h"
#include "zsysteminfo.h"
#include <QDir>
#include "zneutubetraceconfig.h"
#include "zneutubetraceinteractive.h"
#include "zneutubetracezscale.h"

#include <QApplication>
#include <QMessageBox>
#include <QMetaObject>
#include <QPointer>

#include <cmath>

#include <folly/CancellationToken.h>
#include <folly/coro/Invoke.h>

namespace nim {

namespace {

struct SeededTraceAsyncResult
{
  QString error;
  bool cancelled = false;
  std::shared_ptr<ZSwc> swc;
  size_t newNodes = 0;
};

[[nodiscard]] std::optional<ZSwc::SwcTreeNode> findSelectedBranchRoot(ZSwc& swc)
{
  std::optional<ZSwc::SwcTreeNode> rootOpt;
  for (auto it = swc.begin(); it != swc.end(); ++it) {
    if (!it->selected) {
      continue;
    }

    const auto parent = ZSwc::parent(it);
    if (!ZSwc::isNull(parent) && parent->selected) {
      continue;
    }

    if (rootOpt.has_value()) {
      LOG(WARNING) << "Seed trace: multiple selected branch roots found; skipping resample.";
      return std::nullopt;
    }
    rootOpt = it;
  }

  return rootOpt;
}

[[nodiscard]] bool resampleSelectedBranchInPlace(ZSwc& swc, size_t* outNewNodes)
{
  CHECK(outNewNodes != nullptr);
  *outNewNodes = 0;

  std::optional<ZSwc::SwcTreeNode> branchRootOpt = findSelectedBranchRoot(swc);
  if (!branchRootOpt.has_value()) {
    return false;
  }

  ZSwc::SwcTreeNode branchRoot = *branchRootOpt;
  const ZSwc::SwcTreeNode attachParent = ZSwc::parent(branchRoot);

  std::vector<SwcNode> chainNodes;
  chainNodes.reserve(128);

  ZSwc::SwcTreeNode cur = branchRoot;
  while (!ZSwc::isNull(cur) && cur->selected) {
    if (ZSwc::isBranchNode(cur)) {
      LOG(WARNING) << "Seed trace: selected branch contains a branch-point; skipping resample.";
      return false;
    }

    chainNodes.push_back(*cur);

    const auto child = ZSwc::firstChild(cur);
    if (ZSwc::isNull(child) || !child->selected) {
      break;
    }
    cur = child;
  }

  if (chainNodes.size() <= 1) {
    return false;
  }

  ZSwc branch;
  ZSwc::SwcTreeNode branchIt = branch.appendRoot(chainNodes.front());
  branchIt->selected = true;
  for (size_t i = 1; i < chainNodes.size(); ++i) {
    branchIt = branch.appendChild(branchIt, chainNodes[i]);
    branchIt->selected = true;
  }

  ZNeutubeSwcResampler resampler;
  resampler.optimalDownsample(branch);
  if (branch.size() <= 1) {
    return false;
  }

  std::vector<SwcNode> resampledNodes;
  resampledNodes.reserve(branch.size());
  for (auto it = branch.begin(); it != branch.end(); ++it) {
    if (ZSwc::isBranchNode(it)) {
      LOG(WARNING) << "Seed trace: resampler produced a branch-point unexpectedly; skipping resample.";
      return false;
    }
    resampledNodes.push_back(*it);
  }

  swc.eraseSubtree(branchRoot);

  ZSwc::SwcTreeNode inserted = swc.end();
  for (size_t i = 0; i < resampledNodes.size(); ++i) {
    SwcNode node = resampledNodes[i];
    node.selected = true;
    if (i == 0) {
      inserted = ZSwc::isNull(attachParent) ? swc.appendRoot(node) : swc.appendChild(attachParent, node);
    } else {
      inserted = swc.appendChild(inserted, node);
    }
  }

  *outNewNodes = resampledNodes.size();
  return true;
}

TraceConfig
resolveTraceConfig(const QString& traceConfigPath, bool haveAlgoConfig, const ZTraceSettings::AlgoConfig& algoCfg)
{
  TraceConfig cfg;
  if (!traceConfigPath.isEmpty() && !loadTraceConfigLegacyLike(traceConfigPath, cfg)) {
    cfg = TraceConfig{};
  }
  if (haveAlgoConfig) {
    cfg.minAutoScore = algoCfg.minAutoScore;
    cfg.minManualScore = algoCfg.minManualScore;
    cfg.minSeedScore = algoCfg.minSeedScore;
    cfg.min2dScore = algoCfg.min2dScore;
    cfg.refit = algoCfg.refit;
    cfg.spTest = algoCfg.spTest;
    cfg.crossoverTest = algoCfg.crossoverTest;
    cfg.tuneEnd = algoCfg.tuneEnd;
    cfg.edgePath = algoCfg.edgePath;
    cfg.enhanceMask = algoCfg.enhanceMask;
    cfg.seedMethod = algoCfg.seedMethod;
    cfg.recover = algoCfg.recover;
    cfg.chainScreenCount = algoCfg.chainScreenCount;
    cfg.maxEucDist = algoCfg.maxEucDist;
  }

  return cfg;
}

void resampleSeedTrace(SeedTraceResult& trace, bool attaching)
{
  CHECK(trace.swc);
  if (attaching) {
    size_t count = 0;
    if (resampleSelectedBranchInPlace(*trace.swc, &count)) {
      trace.newNodes = count;
    }
  } else {
    ZNeutubeSwcResampler resampler;
    resampler.optimalDownsample(*trace.swc);
    trace.newNodes = trace.swc->size();
  }
}

[[nodiscard]] SeededTraceAsyncResult runSeedTraceLegacyLike(const ZTraceSignal& signal,
                                                            const std::array<double, 3>& seed,
                                                            const QString& traceConfigPath,
                                                            bool haveAlgoConfig,
                                                            const ZTraceSettings::AlgoConfig& algoCfg,
                                                            double zToXYRatio,
                                                            const std::optional<ZSwc>& host,
                                                            folly::CancellationToken cancellationToken)
{
  SeededTraceAsyncResult res;
  try {
    maybeCancel(cancellationToken);
    const auto cfg = resolveTraceConfig(traceConfigPath, haveAlgoConfig, algoCfg);
    auto result = traceInteractiveSeed(signal, host ? &*host : nullptr, seed, cfg, zToXYRatio, cancellationToken);
    res.swc = std::move(result.trace.swc);
    res.newNodes = result.trace.newNodes;
  }
  catch (const ZCancellationException&) {
    res.cancelled = true;
  }
  catch (const std::exception& e) {
    res.error = QString("Trace failed: %1").arg(e.what());
  }

  return res;
}

} // namespace

TraceConfig interactiveTraceConfig(const ZTraceSettings& settings)
{
  const auto path = QDir(ZSystemInfo::jsonDirPath()).absoluteFilePath(QStringLiteral("trace_config.json"));
  return resolveTraceConfig(path, settings.algoConfigInitialized(), settings.algoConfig());
}

double interactiveTraceZToXYRatio(const ZTraceSettings& settings, size_t imageId, size_t channel, const ZImgInfo& info)
{
  return settings.zToXYRatioOverrideForSelection(imageId, channel)
    .value_or(preferredZToXYRatioFromImgInfoLegacyLike(info));
}

InteractiveSeedResult traceInteractiveSeed(const ZTraceSignal& signal,
                                           const ZSwc* /*nullable*/ host,
                                           const std::array<double, 3>& seed,
                                           const TraceConfig& config,
                                           double zToXYRatio,
                                           const folly::CancellationToken& token,
                                           const SeedTraceOptions& options)
{
  CHECK(std::isfinite(zToXYRatio) && zToXYRatio > 0.);
  maybeCancel(token);
  const auto run = [&](const auto& source, auto... channelTime) {
    if (host) {
      CHECK(options.fitScale == 1. && options.frame == SeedTraceFrame::Image);
      return traceSeedIntoHostSwcLegacyLike(source,
                                            *host,
                                            seed,
                                            config,
                                            zToXYRatio,
                                            channelTime...,
                                            token,
                                            options.mode,
                                            options.radius);
    }
    return traceSeedNewSwcLegacyLike(source,
                                     seed,
                                     config,
                                     zToXYRatio,
                                     channelTime...,
                                     token,
                                     options.mode,
                                     options.radius,
                                     options.fitScale,
                                     options.frame);
  };
  InteractiveSeedResult result;
  auto& trace = result.trace;
  trace = signal.tiled ? run(*signal.tiled) : run(*signal.dense, 0u, 0u);
  if (trace.swc && trace.newNodes) {
    // The native connector may remove overlapping nodes during attachment.
    const size_t original = host ? host->size() : 0;
    CHECK_GE(trace.swc->size(), original);
    result.nativeNodes = trace.swc->size() - original;
    if (!options.denseOutput) {
      resampleSeedTrace(trace, host != nullptr);
    }
  }
  return result;
}

// The native connector may reverse or trim a chain. Read its final parent
// after these changes. Ignoring the selected additions preserves the host's
// traversal order, even for unsaved trees with repeated SWC node IDs.
TraceBranch seedTraceBranch(ZSwc& result, bool attaching)
{
  TraceBranch proposal;
  ZSwc::SwcTreeNode parent, previous;
  for (auto it = result.begin(); it != result.end(); ++it) {
    if (attaching && !it->selected) {
      continue;
    }
    if (proposal.chain.empty()) {
      parent = ZSwc::parent(it);
    } else {
      CHECK(ZSwc::parent(it) == previous);
    }
    proposal.chain.push_back(*it);
    previous = it;
  }
  if (!proposal.chain.empty() && !ZSwc::isNull(parent)) {
    CHECK(attaching);
    size_t index = 0;
    for (auto it = result.begin(); it != parent; ++it) {
      CHECK(it != result.end());
      if (!it->selected) {
        ++index;
      }
    }
    proposal.anchor = index;
  }
  return proposal;
}

void TraceBranch::appendTo(ZSwc& swc, ZSwc::SwcTreeNode parent, bool select) const
{
  CHECK(!chain.empty());
  for (const auto& node : chain) {
    parent = parent == swc.end() ? swc.appendRoot(node) : swc.appendChild(parent, node);
    parent->selected = select;
  }
}

void initializeTracedSwcView(Z3DRenderingEngine& engine, size_t imageId, size_t treeId, const QString& swcTypeName)
{
  QMetaObject::invokeMethod(
    &engine,
    [&engine, imageId, treeId, swcTypeName] {
      json::object image;
      engine.write(imageId, image);
      const char* key = "Coord Transform 3DTransform";
      if (const auto* transform = image.if_contains(key)) {
        json::object tree;
        tree["ViewObjType"] = json::value_from(swcTypeName);
        tree["ViewVersion"] = 1.0;
        tree[key] = *transform;
        tree["Rendering Mode StringIntOption"] = "Sphere";
        engine.applyView3DForId(treeId, std::move(tree));
      }
    },
    Qt::QueuedConnection);
}

bool SeedTraceTarget::writableIn(ZSwcDoc& doc) const
{
  return pack && doc.hasObjWithID(id) && &doc.swcPack(id) == pack.data() && !pack->isLocked();
}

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
                               std::function<void(size_t newSwcId)> onNewSwcCreated)
{
  CHECK(imgPack);

  ZTraceSettings& traceSettings = doc.traceSettings();
  if (traceSettings.traceInProgress()) {
    QMessageBox::information(QApplication::activeWindow(),
                             QApplication::applicationName(),
                             QStringLiteral("A trace is already running. Please wait for it to finish."));
    return;
  }
  if (target && !target->writableIn(doc.swcDoc())) {
    QMessageBox::information(QApplication::activeWindow(),
                             QApplication::applicationName(),
                             QStringLiteral("The selected SWC is locked or no longer available."));
    return;
  }

  const bool haveAlgoConfig = traceSettings.algoConfigInitialized();
  const ZTraceSettings::AlgoConfig algoCfg = traceSettings.algoConfig();

  const ZImgInfo info = imgPack->imgInfo();
  if (!doc.imgDoc().hasObjWithID(sourceImgObjId) || doc.imgDoc().imgPackShared(sourceImgObjId) != imgPack ||
      sc >= info.numChannels || t >= info.numTimes || (!imgPack->isDiskCached() && imgPack->img().isEmpty())) {
    QMessageBox::information(QApplication::activeWindow(),
                             QApplication::applicationName(),
                             QStringLiteral("The selected image, channel or time is no longer available."));
    return;
  }
  // Snapshot the tree and its revision together at activation, before any UI callbacks.
  const auto revision = target ? target->pack->nodeRevision() : 0;
  auto host = target ? std::optional(target->pack->swc()) : std::nullopt;
  ZTraceSignal signal(imgPack, sc, t);
  const double zToXYRatio = interactiveTraceZToXYRatio(traceSettings, sourceImgObjId, sc, info);
  const QString channelLabel =
    (sc < info.channelNames.size()) ? info.displayChannelName(sc) : QStringLiteral("Ch%1").arg(sc + 1);
  const QString timeLabel = QStringLiteral("T%1").arg(t + 1);

  const QString swcTargetLabel = target ? doc.objNameWithModifiedMarkerAndID(target->id) : QStringLiteral("new SWC");

  const QString seedLabel = QStringLiteral("(%1, %2, %3)")
                              .arg(QString::number(seed[0], 'f', 1))
                              .arg(QString::number(seed[1], 'f', 1))
                              .arg(QString::number(seed[2], 'f', 1));

  ZBackgroundTaskManager& tm = doc.backgroundTaskManager();
  auto cancellationSource = std::make_shared<folly::CancellationSource>();
  const folly::CancellationToken cancellationToken = cancellationSource->getToken();
  ZBackgroundTaskManager::TaskOptions taskOptions;
  taskOptions.useFakeProgress = true;
  taskOptions.cancelCallback = [cancellationSource]() {
    cancellationSource->requestCancellation();
  };

  const QString taskTitle = QStringLiteral("Seed Trace: %1, %2, %3, seed=%4 -> %5")
                              .arg(doc.objNameWithModifiedMarkerAndID(sourceImgObjId))
                              .arg(channelLabel)
                              .arg(timeLabel)
                              .arg(seedLabel)
                              .arg(swcTargetLabel);

  traceSettings.setTraceInProgress(true);
  auto* task = tm.createTask(taskTitle, std::move(taskOptions));
  tm.startTask(task, QStringLiteral("running"));
  doc.showBackgroundTasksPanel();

  QPointer<ZDoc> docPtr(&doc);
  QPointer<ZBackgroundTask> taskPtr(task);

  tm.spawnDetachedTask(
    getAtlasBackgroundExecutor(),
    folly::coro::co_invoke([docPtr,
                            taskPtr,
                            signal = std::move(signal),
                            actionName,
                            sourceImgObjId,
                            sc,
                            seed,
                            traceConfigPath,
                            haveAlgoConfig,
                            algoCfg,
                            zToXYRatio,
                            host = std::move(host),
                            promoteNewSwcToExistingTarget,
                            target,
                            revision,
                            onNewSwcCreated = std::move(onNewSwcCreated),
                            cancellationToken]() mutable -> folly::coro::Task<void> {
      const SeededTraceAsyncResult res = runSeedTraceLegacyLike(signal,
                                                                seed,
                                                                traceConfigPath,
                                                                haveAlgoConfig,
                                                                algoCfg,
                                                                zToXYRatio,
                                                                host,
                                                                cancellationToken);

      if (docPtr == nullptr) {
        co_return;
      }

      QMetaObject::invokeMethod(
        docPtr,
        [docPtr,
         taskPtr,
         actionName,
         sourceImgObjId,
         sc,
         promoteNewSwcToExistingTarget,
         target,
         revision,
         source = std::weak_ptr(signal.read),
         res,
         onNewSwcCreated = std::move(onNewSwcCreated)]() mutable {
          if (docPtr == nullptr) {
            return;
          }

          ZDoc& doc = *docPtr;
          ZTraceSettings& traceSettings = doc.traceSettings();
          traceSettings.setTraceInProgress(false);

          if (taskPtr == nullptr) {
            return;
          }

          ZBackgroundTaskManager& tm = doc.backgroundTaskManager();

          if (res.cancelled || taskPtr->cancelRequested()) {
            tm.cancelTask(taskPtr, QStringLiteral("cancelled"));
            return;
          }

          if (!res.error.isEmpty()) {
            tm.failTask(taskPtr, res.error);
            QMessageBox::information(QApplication::activeWindow(), QApplication::applicationName(), res.error);
            return;
          }

          if (!doc.imgDoc().hasObjWithID(sourceImgObjId) ||
              doc.imgDoc().imgPack(sourceImgObjId).acquireVoxelRead() != source.lock()) {
            tm.cancelTask(taskPtr, QStringLiteral("source image changed"));
            return;
          }
          if (!res.swc) {
            tm.succeedTask(taskPtr, QStringLiteral("no trace result"));
            QMessageBox::information(QApplication::activeWindow(),
                                     QApplication::applicationName(),
                                     QStringLiteral("No trace result was produced."));
            return;
          }

          if (target) {
            if (!target->writableIn(doc.swcDoc()) || target->pack->nodeRevision() != revision) {
              tm.cancelTask(taskPtr, QStringLiteral("target SWC changed or is no longer editable"));
              return;
            }
            if (res.newNodes == 0) {
              tm.succeedTask(taskPtr, QStringLiteral("no branch traced"));
              QMessageBox::information(QApplication::activeWindow(),
                                       QApplication::applicationName(),
                                       QStringLiteral("No branch was traced at this seed location."));
              return;
            }
            target->pack->replaceSwcWithUndo(actionName, std::move(*res.swc));
            tm.succeedTask(taskPtr, QStringLiteral("updated SWC #%1").arg(target->id));
            return;
          }

          if (res.newNodes == 0) {
            tm.succeedTask(taskPtr, QStringLiteral("no branch traced"));
            QMessageBox::information(QApplication::activeWindow(),
                                     QApplication::applicationName(),
                                     QStringLiteral("No branch was traced at this seed location."));
            return;
          }

          ZSwcDoc& swcDoc = doc.swcDoc();
          const size_t newSwcId = swcDoc.addUnsavedTrace(std::move(*res.swc));
          if (newSwcId == 0) {
            tm.failTask(taskPtr, QStringLiteral("Failed to create new SWC."));
            return;
          }

          // neuTube UX parity: newly traced SWCs should not start with every node selected.
          swcDoc.swcPack(newSwcId).setSelectedNodes({});

          tm.succeedTask(taskPtr, QStringLiteral("created SWC #%1").arg(newSwcId));

          if (onNewSwcCreated) {
            try {
              onNewSwcCreated(newSwcId);
            }
            catch (const std::exception& e) {
              LOG(WARNING) << "Seed trace: onNewSwcCreated() threw: " << e.what();
            }
          }

          if (promoteNewSwcToExistingTarget) {
            traceSettings.promoteNewSwcTargetToExistingIfStillNew(sourceImgObjId, sc, newSwcId);
          }
        },
        Qt::QueuedConnection);

      co_return;
    }),
    "Seed Trace");
}

} // namespace nim
