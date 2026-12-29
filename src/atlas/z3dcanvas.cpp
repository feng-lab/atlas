#include "z3dcanvas.h"
#include "zcommandlineflags.h"

#include "zdoc.h"
#include "zimgdoc.h"
#include "zlog.h"
#include "z3drenderingengine.h"
#include "z3dtiledescriptor.h"
#include "zneuroglancerprecomputed.h"
#include "zseedtrace.h"
#include "zswcdoc.h"
#include "zswcpack.h"
#include "zswctypedialog.h"
#include "zsysteminfo.h"
#include "ztracesettings.h"
#include "z3dmainwindow.h"
#include "zmainwindow.h"
#include "zview.h"
#include "zgraphicsview.h"
#include "z3dswcview.h"
#include "z3dswcfilter.h"
#include "z3dinteractionhandler.h"
#if defined(ATLAS_USE_OPENGLWIDGET)
#include "z3dscene.h"
#include "z3dopenglwidget.h"
#endif
#include <QCoreApplication>
#include <QAction>
#include <QDir>
#include <QImage>
#include <QMenu>
#include <QPainter>
#include <QPointer>
#include <QSignalBlocker>
#include <QThread>
#include <algorithm>
#include <cmath>
#include <limits>

ABSL_DECLARE_FLAG(bool, atlas_vk_copy_yflip_in_shader);

namespace nim {

namespace {

#if !defined(ATLAS_USE_OPENGLWIDGET)
constexpr qreal kRegionalPixmapZValue = 1.0;

// The source is borrowed until targetSwitchMutex is released. Keep only Qt-owned
// pixels on the canvas, including when the renderer recycles a mapped Vulkan slot.
[[nodiscard]] QImage copyCanvasFrame(QGraphicsPixmapItem& item, const Z3DLocalColorBuffer& buffer, size_t guard)
{
  constexpr size_t kBytesPerPixel = 4u;
  CHECK_GT(buffer.width, 2u * guard);
  CHECK_GT(buffer.height, 2u * guard);
  CHECK_LE(buffer.width, static_cast<size_t>(std::numeric_limits<int>::max()) / kBytesPerPixel);
  CHECK_LE(buffer.height, static_cast<size_t>(std::numeric_limits<int>::max()));
  const bool mapped = buffer.external != nullptr;
  const size_t rowBytes = buffer.width * kBytesPerPixel;
  const size_t stride = mapped && buffer.externalStride ? buffer.externalStride : rowBytes;
  CHECK_GE(stride, rowBytes);
  CHECK_LE(stride, static_cast<size_t>(std::numeric_limits<int>::max()));
  if (!mapped) {
    CHECK_GE(buffer.data.size(), rowBytes * buffer.height);
  }
  const uint8_t* const pixels = mapped ? buffer.external : buffer.data.data();
  const QImage source(pixels + guard * stride + guard * kBytesPerPixel,
                      static_cast<int>(buffer.width - 2u * guard),
                      static_cast<int>(buffer.height - 2u * guard),
                      static_cast<int>(stride),
                      mapped ? QImage::Format_RGBA8888_Premultiplied : QImage::Format_ARGB32_Premultiplied);
  CHECK(!source.isNull());

  // Release the item's reference within this UI event. A retained snapshot
  // must keep its original pixels, so reuse only a unique, same-size image.
  QImage frame = item.pixmap().toImage();
  item.setPixmap({});
  if (frame.size() != source.size() || !frame.isDetached() ||
      (frame.format() != QImage::Format_ARGB32_Premultiplied && frame.format() != QImage::Format_RGB32)) {
    if (!mapped) {
      // OpenGL already uses the display format. Allocate while flipping, but
      // detach because a one-row flip can still share the renderer's storage.
      QImage flipped = source.flipped(Qt::Vertical);
      flipped.detach();
      return flipped;
    }
    frame = QImage(source.size(), QImage::Format_ARGB32_Premultiplied);
    CHECK(!frame.isNull());
  } else {
    // Qt can promote an opaque frame to RGB32. The next frame may have alpha.
    CHECK(frame.reinterpretAsFormat(QImage::Format_ARGB32_Premultiplied));
    frame.setDevicePixelRatio(1.0);
  }

  // Overwrite even fully transparent pixels. Work in physical pixels and
  // combine any vertical flip with the copy into the display format.
  {
    QPainter painter(&frame);
    CHECK(painter.isActive());
    painter.setCompositionMode(QPainter::CompositionMode_Source);
    if (!mapped || !absl::GetFlag(FLAGS_atlas_vk_copy_yflip_in_shader)) {
      painter.translate(0, source.height());
      painter.scale(1, -1);
    }
    painter.drawImage(0, 0, source);
  }
  return frame;
}
#endif

[[nodiscard]] glm::uvec2 physicalCanvasSize(const QSize& logicalSize, qreal devicePixelRatio)
{
  // QSize rounds like Qt's backing store, including half-pixel extents.
  const QSize pixels = logicalSize * devicePixelRatio;
  return glm::uvec2(pixels.width(), pixels.height());
}

[[nodiscard]] std::optional<glm::dmat3> tryExtractCoordLinearInvFromView3DJson(const json::object& view3dJson)
{
  const std::string coordKey = "Coord Transform 3DTransform";
  const auto it = view3dJson.find(coordKey);
  if (it == view3dJson.end() || !it->value().is_object()) {
    return {};
  }

  const json::object& transformObj = it->value().as_object();

  glm::dvec3 scale(1.0, 1.0, 1.0);
  if (const auto sIt = transformObj.find("Scale Vec3"); sIt != transformObj.end()) {
    scale = json::value_to<glm::dvec3>(sIt->value());
  }

  // Stored as axis-angle: (angle_degrees, axis_x, axis_y, axis_z)
  glm::dvec4 rot(0.0, 0.0, 1.0, 0.0);
  if (const auto rIt = transformObj.find("Rotation Vec4"); rIt != transformObj.end()) {
    rot = json::value_to<glm::dvec4>(rIt->value());
  }

  glm::dvec3 axis(rot.y, rot.z, rot.w);
  const double angleDeg = rot.x;
  glm::dmat3 rotMat(1.0);
  if (angleDeg != 0.0) {
    const double axisLen = glm::length(axis);
    if (axisLen > 0.0) {
      rotMat = glm::mat3_cast(glm::angleAxis(glm::radians(angleDeg), axis / axisLen));
    }
  }

  glm::dmat3 scaleMat(1.0);
  scaleMat[0][0] = scale.x;
  scaleMat[1][1] = scale.y;
  scaleMat[2][2] = scale.z;

  const glm::dmat3 linear = rotMat * scaleMat;
  return glm::inverse(linear);
}

[[nodiscard]] Z3DSwcFilter* findSwcFilterForObjId(Z3DRenderingEngine& engine, size_t swcObjId)
{
  for (const auto& viewPtr : engine.objViews()) {
    auto* swcView = dynamic_cast<Z3DSwcView*>(viewPtr.get());
    if (!swcView) {
      continue;
    }

    auto& idToFilter = swcView->idToFilter();
    auto it = idToFilter.find(swcObjId);
    if (it == idToFilter.end()) {
      continue;
    }
    return it->second.get();
  }
  return nullptr;
}

void setSwcFilterInteractionMode(Z3DRenderingEngine& engine, size_t swcObjId, Z3DSwcFilter::InteractionMode mode)
{
  Z3DSwcFilter* filter = findSwcFilterForObjId(engine, swcObjId);
  if (!filter) {
    return;
  }
  filter->setInteractionMode(mode);
}

} // namespace

Z3DCanvas::Z3DCanvas(const QString& title, int width, int height, QWidget* parent, Qt::WindowFlags f)
  : QGraphicsView(parent)
{
  setAlignment(Qt::AlignLeft | Qt::AlignTop);
  resize(width, height);

#if defined(ATLAS_USE_OPENGLWIDGET)
  m_glWidget = new ZOpenGLWidget(this, f);
  m_3dScene = std::make_unique<Z3DScene>(width, height, m_glWidget->format().stereo(), *this);
  setViewport(m_glWidget);
  setScene(m_3dScene.get());
#else
  Q_UNUSED(f)
  m_scene = std::make_unique<QGraphicsScene>(0, 0, width, height);
  m_pixmapItem = new QGraphicsPixmapItem();
  m_scene->addItem(m_pixmapItem);
  setScene(m_scene.get());
#endif

  setViewportUpdateMode(FullViewportUpdate);

  setWindowTitle(title);
  setRenderHints(QPainter::Antialiasing | QPainter::TextAntialiasing | QPainter::SmoothPixmapTransform);
  setOptimizationFlags(QGraphicsView::DontSavePainterState | QGraphicsView::DontAdjustForAntialiasing);

  setAcceptDrops(true);
  setFocusPolicy(Qt::StrongFocus);

#if !defined(__APPLE__) && !defined(_WIN32)
  setStyleSheet("border-style: none;");
#endif

  m_rotateXShortCut = new QShortcut(QKeySequence(Qt::ALT | Qt::Key_X), this);
  connect(m_rotateXShortCut, &QShortcut::activated, this, &Z3DCanvas::rotateX);
  m_rotateYShortCut = new QShortcut(QKeySequence(Qt::ALT | Qt::Key_Y), this);
  connect(m_rotateYShortCut, &QShortcut::activated, this, &Z3DCanvas::rotateY);
  m_rotateZShortCut = new QShortcut(QKeySequence(Qt::ALT | Qt::Key_Z), this);
  connect(m_rotateZShortCut, &QShortcut::activated, this, &Z3DCanvas::rotateZ);
  m_rotateXMShortCut = new QShortcut(QKeySequence(QKeyCombination(Qt::ALT | Qt::SHIFT, Qt::Key_X)), this);
  connect(m_rotateXMShortCut, &QShortcut::activated, this, &Z3DCanvas::rotateXM);
  m_rotateYMShortCut = new QShortcut(QKeySequence(QKeyCombination(Qt::ALT | Qt::SHIFT, Qt::Key_Y)), this);
  connect(m_rotateYMShortCut, &QShortcut::activated, this, &Z3DCanvas::rotateYM);
  m_rotateZMShortCut = new QShortcut(QKeySequence(QKeyCombination(Qt::ALT | Qt::SHIFT, Qt::Key_Z)), this);
  connect(m_rotateZMShortCut, &QShortcut::activated, this, &Z3DCanvas::rotateZM);

#if defined(ATLAS_USE_OPENGLWIDGET)
  connect(m_glWidget, &ZOpenGLWidget::openGLContextInitialized, this, &Z3DCanvas::openGLContextInitialized);
  connect(m_glWidget, &ZOpenGLWidget::openGLContextInitialized, m_3dScene.get(), &Z3DScene::initPainter);
#endif
}

#ifdef ATLAS_USE_OPENGLWIDGET
Z3DCanvas::~Z3DCanvas()
{
  VLOG(1) << "in canvas destructor";
  getGLFocus();
}

QOpenGLContext* Z3DCanvas::context() const
{
  return m_glWidget->context();
}

void Z3DCanvas::getGLFocus()
{
  m_glWidget->makeCurrent();
}
#endif

void Z3DCanvas::setRenderingEngine(/*nullable*/ Z3DRenderingEngine* engine)
{
  CHECK(QThread::currentThread() == thread());
  m_engine = engine;
#if defined(ATLAS_USE_OPENGLWIDGET)
  m_3dScene->setRenderingEngine(engine);
#endif
  sceneParaUpdated();
}

void Z3DCanvas::setRenderingEngine(Z3DRenderingEngine* engine,
                                   const QSize& initializedLogicalSize,
                                   qreal initializedDevicePixelRatio)
{
  CHECK(engine);
  CHECK_GT(initializedLogicalSize.width(), 0);
  CHECK_GT(initializedLogicalSize.height(), 0);
  CHECK(std::isfinite(initializedDevicePixelRatio));
  CHECK_GE(initializedDevicePixelRatio, 1.0);
  setRenderingEngine(engine);

  // Republish only when the canvas changed while the engine was initializing.
  if (size() != initializedLogicalSize || devicePixelRatio() != initializedDevicePixelRatio) {
    publishCanvasGeometry(size());
  }
}

void Z3DCanvas::toggleFullScreen()
{
  if (m_fullscreen) {
    m_fullscreen = false;
    showNormal();
  } else {
    showFullScreen();
    m_fullscreen = !m_fullscreen;
  }
}

void Z3DCanvas::sceneParaUpdated()
{
  VLOG(1) << "sceneParaUpdated";
  if (m_engine) {
    QCoreApplication::postEvent(m_engine, new QEvent(QEvent::UpdateRequest), Qt::LowEventPriority);
  }
}

void Z3DCanvas::renderingFinished()
{
#if !defined(ATLAS_USE_OPENGLWIDGET)
  if (m_regionalPresentationEnabled) {
    return;
  }
#endif

  // Engine may have been detached/destroyed while a queued signal is in flight
  if (m_engine && m_engine->hasNewRenderingFlag()) {
    VLOG(1) << "update";

#if defined(ATLAS_USE_OPENGLWIDGET)
    m_glWidget->update();
#else
    QImage frame;
    {
      const std::scoped_lock lock(m_engine->targetSwitchMutex());
      // An export tile can replace the ready buffer while this notification is queued.
      if (!m_engine->hasNewRenderingFlag()) {
        return;
      }
      const auto* const buffer = m_engine->monoReadyLocalBuffer();
      CHECK(buffer != nullptr);
      m_engine->clearNewRenderingFlag();
      // Stereo can finish before a mono frame is available for the pixmap canvas.
      if (buffer->width == 0u || buffer->height == 0u) {
        return;
      }
      frame = copyCanvasFrame(*m_pixmapItem, *buffer, 0u);
      VLOG(1) << buffer << " " << buffer->width << " " << buffer->height;
    }
    auto pixmap = QPixmap::fromImage(std::move(frame));
    CHECK(!pixmap.isNull());
    pixmap.setDevicePixelRatio(devicePixelRatio());
    m_pixmapItem->setPixmap(pixmap);
#endif
  }
}

void Z3DCanvas::setRegionalPresentationEnabled(bool enabled)
{
#if defined(ATLAS_USE_OPENGLWIDGET)
  CHECK(!enabled) << "Regional Vulkan presentation requires the pixmap canvas";
#else
  CHECK(QThread::currentThread() == thread());
  m_regionalPresentationEnabled = enabled;
  if (enabled) {
    return;
  }
  for (QGraphicsPixmapItem* const item : m_regionPixmapItems) {
    CHECK(item != nullptr);
    item->setVisible(false);
    item->setPixmap({});
  }
#endif
}

void Z3DCanvas::presentRegionalRendering(Z3DRenderingEngine* sourceEngine,
                                         size_t regionIndex,
                                         const Z3DTileDescriptor& region)
{
  CHECK(sourceEngine != nullptr);
  CHECK(QThread::currentThread() == thread());

#if defined(ATLAS_USE_OPENGLWIDGET)
  Q_UNUSED(region)
  Q_UNUSED(regionIndex)
  CHECK(false) << "Regional Vulkan presentation requires the pixmap canvas";
#else
  if (!m_regionalPresentationEnabled) {
    return;
  }

  const glm::uvec2 origin = region.topLeftAssemblyOrigin();
  CHECK_LE(origin.x, static_cast<uint32_t>(std::numeric_limits<int>::max()));
  CHECK_LE(origin.y, static_cast<uint32_t>(std::numeric_limits<int>::max()));
  const QPoint physicalOrigin(static_cast<int>(origin.x), static_cast<int>(origin.y));
  const uint32_t guardPixels = region.guardPixels();

  CHECK_LT(regionIndex, m_regionPixmapItems.max_size());
  while (m_regionPixmapItems.size() <= regionIndex) {
    auto* item = new QGraphicsPixmapItem();
    item->setZValue(kRegionalPixmapZValue);
    m_scene->addItem(item);
    m_regionPixmapItems.push_back(item);
  }

  QGraphicsPixmapItem* const item = m_regionPixmapItems[regionIndex];
  CHECK(item != nullptr);
  QImage frame;
  {
    const std::scoped_lock lock(sourceEngine->targetSwitchMutex());
    const Z3DLocalColorBuffer* const buffer = sourceEngine->monoReadyLocalBuffer();
    CHECK(buffer != nullptr);
    CHECK(buffer->external != nullptr) << "Regional Vulkan presentation requires a mapped color buffer";
    frame = copyCanvasFrame(*item, *buffer, guardPixels);
  }

  auto pixmap = QPixmap::fromImage(std::move(frame));
  CHECK(!pixmap.isNull());
  const qreal dpr = devicePixelRatio();
  CHECK(std::isfinite(dpr));
  CHECK_GE(dpr, 1.0);
  pixmap.setDevicePixelRatio(dpr);
  item->setPixmap(std::move(pixmap));
  item->setPos(physicalOrigin.x() / dpr, physicalOrigin.y() / dpr);
  item->setVisible(true);
#endif
}

void Z3DCanvas::contextMenuEvent(QContextMenuEvent* e)
{
  // neuTube parity: in interactive connect-to mode, right click exits the mode (and does not show menus).
  if (m_connectTo3dSwcModeActive) {
    end3dSwcConnectToMode();
    e->accept();
    return;
  }

  if (m_engine) {
    m_engine->cancelActiveRender();
    QCoreApplication::postEvent(m_engine, e->clone());
  }
}

void Z3DCanvas::showSeedTraceContextMenu(QPoint globalPos, size_t imgObjId, size_t sc, float x, float y, float z)
{
  if (m_doc == nullptr) {
    return;
  }

  const ZTraceSettings& settings = m_doc->traceSettings();
  if (!settings.traceToolEnabled()) {
    return;
  }

  if (settings.traceInProgress()) {
    return;
  }

  // neuTube parity: do not show the trace menu while SWC node edit modes are active.
  if ((m_toggle3dAddNeuronNodeAction && m_toggle3dAddNeuronNodeAction->isChecked()) ||
      (m_toggle3dMoveSelectedAction && m_toggle3dMoveSelectedAction->isChecked()) ||
      (m_toggle3dExtendAction && m_toggle3dExtendAction->isChecked()) || m_connectTo3dSwcModeActive) {
    return;
  }

  const std::optional<size_t> storedImgId = settings.sourceImageId();
  if (!storedImgId.has_value() || *storedImgId != imgObjId) {
    return;
  }

  ZImgDoc& imgDoc = m_doc->imgDoc();
  if (!imgDoc.hasObjWithID(imgObjId)) {
    return;
  }

  std::shared_ptr<ZImgPack> imgPack = imgDoc.imgPackShared(imgObjId);
  if (!imgPack) {
    return;
  }

  // Skip segmentation datasets (not traceable).
  if (imgPack->isNeuroglancerPrecomputed()) {
    const std::shared_ptr<ZNeuroglancerPrecomputedVolume> vol = imgPack->neuroglancerVolumeShared();
    if (vol && vol->isSegmentation()) {
      return;
    }
  }

  const ZImgInfo info = imgPack->imgInfo();
  if (settings.sourceChannel() != sc) {
    return;
  }
  if (sc >= info.numChannels) {
    return;
  }

  std::optional<std::pair<size_t, ZSwc>> hostSwcOpt;
  QString actionName = QStringLiteral("Trace");

  if (settings.swcTargetMode() == ZTraceSettings::SwcTargetMode::ExistingSwc) {
    const std::optional<size_t> storedSwcId = settings.targetSwcId();
    if (!storedSwcId.has_value()) {
      return;
    }

    ZSwcDoc& swcDoc = m_doc->swcDoc();
    if (!swcDoc.hasObjWithID(*storedSwcId)) {
      return;
    }

    hostSwcOpt = std::make_optional<std::pair<size_t, ZSwc>>(*storedSwcId, swcDoc.swcPack(*storedSwcId).swc());
    actionName = QStringLiteral("Trace (attach)");
  }

  if (settings.swcTargetMode() != ZTraceSettings::SwcTargetMode::NewSwc && !hostSwcOpt.has_value()) {
    return;
  }

  const bool promoteNewSwcToExistingTarget = (settings.swcTargetMode() == ZTraceSettings::SwcTargetMode::NewSwc);
  const std::array<double, 3> seed = {static_cast<double>(x), static_cast<double>(y), static_cast<double>(z)};
  const QString traceCfgPath = QDir(ZSystemInfo::jsonDirPath()).absoluteFilePath("trace_config.json");

  QMenu traceMenu(this);
  QAction* traceAct = traceMenu.addAction(QStringLiteral("Trace"));
  connect(traceAct,
          &QAction::triggered,
          this,
          [docPtr = m_doc,
           actionName,
           imgObjId,
           imgPack,
           sc,
           seed,
           traceCfgPath,
           promoteNewSwcToExistingTarget,
           hostSwcOpt = std::move(hostSwcOpt),
           enginePtr = QPointer<Z3DRenderingEngine>(m_engine),
           swcDocTypeName = (m_doc != nullptr) ? m_doc->swcDoc().typeName() : QString()]() mutable {
            if (docPtr == nullptr) {
              return;
            }
            std::function<void(size_t)> onNewSwcCreated = [enginePtr, imgObjId, swcDocTypeName](size_t newSwcId) {
              if (!enginePtr) {
                return;
              }

              QMetaObject::invokeMethod(
                enginePtr,
                [enginePtr, imgObjId, newSwcId, swcDocTypeName]() {
                  if (!enginePtr) {
                    return;
                  }

                  json::object srcViewJson;
                  enginePtr->write(imgObjId, srcViewJson);
                  const std::string coordKey = "Coord Transform 3DTransform";
                  const auto it = srcViewJson.find(coordKey);
                  if (it == srcViewJson.end()) {
                    return;
                  }

                  json::object dstViewJson;
                  dstViewJson["ViewObjType"] = json::value_from(swcDocTypeName);
                  dstViewJson["ViewVersion"] = 1.0;
                  dstViewJson[coordKey] = it->value();
                  dstViewJson["Rendering Mode StringIntOption"] = "Sphere";
                  enginePtr->applyView3DForId(newSwcId, dstViewJson);
                },
                Qt::QueuedConnection);
            };
            startSeedTraceInteractive(*docPtr,
                                      actionName,
                                      imgObjId,
                                      imgPack,
                                      sc,
                                      /*t=*/0,
                                      seed,
                                      traceCfgPath,
                                      std::move(hostSwcOpt),
                                      promoteNewSwcToExistingTarget,
                                      std::move(onNewSwcCreated));
          });
  traceMenu.exec(globalPos);
}

void Z3DCanvas::ensure3dSwcNodeActions()
{
  if (m_toggle3dExtendAction != nullptr) {
    return;
  }

  m_toggle3dExtendAction = new QAction(tr("Extend"), this);
  m_toggle3dExtendAction->setCheckable(true);
  m_toggle3dExtendAction->setShortcut(Qt::Key_Space);
  connect(m_toggle3dExtendAction, &QAction::toggled, this, &Z3DCanvas::toggle3dSwcExtendMode);

  m_connectTo3dSwcNodeAction = new QAction(tr("Connect to"), this);
  m_connectTo3dSwcNodeAction->setShortcut(Qt::Key_C);
  connect(m_connectTo3dSwcNodeAction, &QAction::triggered, this, &Z3DCanvas::start3dSwcConnectToMode);

  m_toggle3dMoveSelectedAction = new QAction(tr("Move Selected (Shift+Mouse)"), this);
  m_toggle3dMoveSelectedAction->setCheckable(true);
  m_toggle3dMoveSelectedAction->setShortcut(Qt::Key_V);
  connect(m_toggle3dMoveSelectedAction, &QAction::toggled, this, &Z3DCanvas::toggle3dSwcMoveSelectedMode);

  m_locate3dNodesIn2DAction = new QAction(tr("Locate node(s) in 2D"), this);
  connect(m_locate3dNodesIn2DAction, &QAction::triggered, this, &Z3DCanvas::locate3dSwcNodesIn2D);

  m_change3dSwcNodeTypeAction = new QAction(tr("Change type"), this);
  connect(m_change3dSwcNodeTypeAction, &QAction::triggered, this, &Z3DCanvas::change3dSwcNodeType);

  m_toggle3dAddNeuronNodeAction = new QAction(tr("Add neuron node"), this);
  m_toggle3dAddNeuronNodeAction->setCheckable(true);
  connect(m_toggle3dAddNeuronNodeAction, &QAction::toggled, this, &Z3DCanvas::toggle3dAddNeuronNodeMode);
}

void Z3DCanvas::clearActive3dSwcPick()
{
  disconnect(m_active3dSwcRemovalConnection);
  disconnect(m_active3dSwcLockConnection);

  // The toggle handlers need the old view ID to restore its filter and release Shift-drag.
  m_toggle3dAddNeuronNodeAction->setChecked(false);
  m_toggle3dExtendAction->setChecked(false);
  m_toggle3dMoveSelectedAction->setChecked(false);
  if (m_connectTo3dSwcModeActive) {
    end3dSwcConnectToMode();
  }
  m_active3dSwcPick = {};
  update3dSwcNodeActionEnabledState();
}

bool Z3DCanvas::isEditableSwc(const Z3DSwcNodePick& pick) const
{
  // The pack can outlive a removed alias, and a document reload can reuse its ID.
  return m_doc && pick.pack && !pick.pack->isLocked() && m_doc->swcDoc().hasObjWithID(pick.objectId) &&
         &m_doc->swcDoc().swcPack(pick.objectId) == pick.pack;
}

bool Z3DCanvas::isSelectedSwcAnchor(const Z3DSwcNodePick& pick) const
{
  // Selection can change without rebuilding the tree.
  return isEditableSwc(pick) && pick.pack->nodeRevision() == pick.revision && pick.pack->selectedNodes().size() == 1 &&
         pick.pack->selectedNodes().contains(pick.pack->decomposedNodes().at(pick.nodeIndex));
}

void Z3DCanvas::update3dSwcNodeActionEnabledState()
{
  const bool havePack = (m_active3dSwcPick.pack != nullptr);
  const bool haveSelection = havePack && !m_active3dSwcPick.pack->selectedNodes().empty();
  const bool haveSingleNode = havePack && (m_active3dSwcPick.pack->selectedNodes().size() == 1);

  if (m_toggle3dExtendAction) {
    m_toggle3dExtendAction->setEnabled(haveSingleNode);
  }
  if (m_connectTo3dSwcNodeAction) {
    m_connectTo3dSwcNodeAction->setEnabled(haveSingleNode);
  }
  if (m_toggle3dMoveSelectedAction) {
    m_toggle3dMoveSelectedAction->setEnabled(haveSelection);
  }
  if (m_locate3dNodesIn2DAction) {
    m_locate3dNodesIn2DAction->setEnabled(haveSelection);
  }
  if (m_change3dSwcNodeTypeAction) {
    m_change3dSwcNodeTypeAction->setEnabled(haveSelection);
  }
  if (m_toggle3dAddNeuronNodeAction) {
    m_toggle3dAddNeuronNodeAction->setEnabled(havePack);
  }
}

void Z3DCanvas::toggle3dSwcExtendMode(bool)
{
  if (m_active3dSwcPick.pack == nullptr) {
    if (m_toggle3dExtendAction) {
      const QSignalBlocker blocker(*m_toggle3dExtendAction);
      m_toggle3dExtendAction->setChecked(false);
    }
    return;
  }

  const bool on = m_toggle3dExtendAction && m_toggle3dExtendAction->isChecked();
  if (on && m_toggle3dAddNeuronNodeAction && m_toggle3dAddNeuronNodeAction->isChecked()) {
    const QSignalBlocker blocker(*m_toggle3dAddNeuronNodeAction);
    m_toggle3dAddNeuronNodeAction->setChecked(false);
  }

  if (m_engine == nullptr) {
    return;
  }

  const ZTraceSettings& settings = m_doc->traceSettings();
  const std::optional<size_t> imgIdOpt = settings.sourceImageId();
  const bool haveStackData = imgIdOpt.has_value() && m_doc->imgDoc().hasObjWithID(*imgIdOpt);

  const Z3DSwcFilter::InteractionMode mode = on ? (haveStackData ? Z3DSwcFilter::InteractionMode::SmartExtendSwcNode
                                                                 : Z3DSwcFilter::InteractionMode::PlainExtendSwcNode)
                                                : Z3DSwcFilter::InteractionMode::Select;

  const size_t swcObjId = m_active3dSwcPick.objectId;
  m_engine->cancelActiveRender();
  QMetaObject::invokeMethod(
    m_engine,
    [enginePtr = QPointer<Z3DRenderingEngine>(m_engine), swcObjId, mode]() {
      if (!enginePtr) {
        return;
      }
      setSwcFilterInteractionMode(*enginePtr, swcObjId, mode);
    },
    Qt::QueuedConnection);
}

void Z3DCanvas::start3dSwcConnectToMode()
{
  if (!m_engine || !isSelectedSwcAnchor(m_active3dSwcPick)) {
    return;
  }

  m_connectTo3dSwcModeActive = true;
  const size_t swcObjId = m_active3dSwcPick.objectId;
  m_engine->cancelActiveRender();
  QMetaObject::invokeMethod(
    m_engine,
    [enginePtr = QPointer<Z3DRenderingEngine>(m_engine), swcObjId]() {
      if (!enginePtr) {
        return;
      }
      setSwcFilterInteractionMode(*enginePtr, swcObjId, Z3DSwcFilter::InteractionMode::ConnectSwcNode);
    },
    Qt::QueuedConnection);
}

void Z3DCanvas::end3dSwcConnectToMode()
{
  m_connectTo3dSwcModeActive = false;
  if (m_engine) {
    m_engine->cancelActiveRender();
    QMetaObject::invokeMethod(
      m_engine,
      [engine = m_engine, objectId = m_active3dSwcPick.objectId] {
        setSwcFilterInteractionMode(*engine, objectId, Z3DSwcFilter::InteractionMode::Select);
      },
      Qt::QueuedConnection);
  }
}

void Z3DCanvas::toggle3dSwcMoveSelectedMode(bool)
{
  const bool on = m_toggle3dMoveSelectedAction && m_toggle3dMoveSelectedAction->isChecked();

  m_active3dSwcLinearInv.reset();
  if (m_engine == nullptr) {
    return;
  }

  m_engine->cancelActiveRender();
  if (on && m_active3dSwcPick.pack != nullptr) {
    json::object viewJson;
    const size_t swcObjId = m_active3dSwcPick.objectId;

    QMetaObject::invokeMethod(
      m_engine,
      [&viewJson, enginePtr = QPointer<Z3DRenderingEngine>(m_engine), swcObjId]() {
        if (!enginePtr) {
          return;
        }
        enginePtr->write(swcObjId, viewJson);
      },
      Qt::BlockingQueuedConnection);

    m_active3dSwcLinearInv = tryExtractCoordLinearInvFromView3DJson(viewJson);
  }

  QMetaObject::invokeMethod(
    m_engine,
    [enginePtr = QPointer<Z3DRenderingEngine>(m_engine), on]() {
      if (!enginePtr) {
        return;
      }
      enginePtr->globalParas().interactionHandler.setMoveObjects(on);
    },
    Qt::QueuedConnection);
}

void Z3DCanvas::locate3dSwcNodesIn2D()
{
  if (m_active3dSwcPick.pack == nullptr) {
    return;
  }
  if (m_active3dSwcPick.pack->isLocked()) {
    return;
  }
  if (m_active3dSwcPick.pack->selectedNodes().empty()) {
    return;
  }

  double minX = std::numeric_limits<double>::infinity();
  double minY = std::numeric_limits<double>::infinity();
  double minZ = std::numeric_limits<double>::infinity();
  double maxX = -std::numeric_limits<double>::infinity();
  double maxY = -std::numeric_limits<double>::infinity();
  double maxZ = -std::numeric_limits<double>::infinity();

  for (const auto& n : m_active3dSwcPick.pack->selectedNodes()) {
    minX = std::min(minX, n->x);
    minY = std::min(minY, n->y);
    minZ = std::min(minZ, n->z);
    maxX = std::max(maxX, n->x);
    maxY = std::max(maxY, n->y);
    maxZ = std::max(maxZ, n->z);
  }

  const double cx = (minX + maxX) * 0.5;
  const double cy = (minY + maxY) * 0.5;
  const double cz = (minZ + maxZ) * 0.5;

  double width = std::max(maxX - minX, maxY - minY);
  width = width + 1.0;
  const double kMinWidth = 800.0;
  if (width < kMinWidth) {
    width = kMinWidth;
  }

  auto* win3d = qobject_cast<Z3DMainWindow*>(window());
  if (win3d == nullptr) {
    return;
  }

  ZMainWindow& win2d = win3d->window2d();
  win2d.raise();
  win2d.activateWindow();

  ZView* view = win2d.view();
  if (view == nullptr) {
    return;
  }

  view->slicePara().set(static_cast<int>(std::llround(cz)));
  view->graphicsView().fitRect(QRectF(cx - width * 0.5, cy - width * 0.5, width, width));
}

void Z3DCanvas::change3dSwcNodeType()
{
  const auto pick = m_active3dSwcPick;
  const auto pack = pick.pack;
  if (!isEditableSwc(pick) || pack->selectedNodes().empty()) {
    return;
  }

  ZSwcTypeDialog dlg(ZSwcTypeDialog::SelectionMode::SwcNode, this);
  connect(pack, &ZSwcPack::selectionChanged, &dlg, &QDialog::reject);
  connect(pack, &ZSwcPack::swcChanged, &dlg, &QDialog::reject);
  if (dlg.exec() != QDialog::Accepted || !isEditableSwc(pick) || pack->nodeRevision() != pick.revision) {
    return;
  }

  // Apply semantics match neuTube `Z3DWindow::changeSelectedSwcNodeType()`:
  // - Individual: selected nodes
  // - Downstream: subtree of each selected node
  // - Connection: upstream until common ancestor across the selection
  // - Longest leaf: path from the first selected node to its furthest leaf (geodesic)
  const int newType = dlg.type();

  // A tree copy preserves traversal order and selection flags, including when
  // several unsaved nodes have ID zero. Keep the original LongestLeaf anchor.
  ZSwc newSwc = pack->swc();
  std::vector<ZSwc::SwcTreeNode> selected;
  selected.reserve(pack->selectedNodes().size());
  auto source = pack->swc().begin();
  for (auto it = newSwc.begin(); it != newSwc.end(); ++it, ++source) {
    if (it->selected) {
      selected.push_back(it);
      if (source == *pack->selectedNodes().begin()) {
        std::swap(selected.front(), selected.back());
      }
    }
  }
  CHECK_EQ(selected.size(), pack->selectedNodes().size());

  bool anyChange = false;
  const auto setTypeIfDiff = [&](const ZSwc::SwcTreeNode& n) {
    if (ZSwc::isNull(n)) {
      return;
    }
    if (n->type != newType) {
      n->type = newType;
      anyChange = true;
    }
  };

  switch (dlg.pickingMode()) {
    case ZSwcTypeDialog::PickingMode::Individual: {
      for (const auto& node : selected) {
        setTypeIfDiff(node);
      }
      break;
    }
    case ZSwcTypeDialog::PickingMode::Downstream: {
      for (const auto& root : selected) {
        for (auto it = newSwc.begin(root); it != newSwc.end(root); ++it) {
          setTypeIfDiff(it);
        }
      }
      break;
    }
    case ZSwcTypeDialog::PickingMode::Connection: {
      auto ancestor = selected.front();
      for (size_t i = 1; i < selected.size(); ++i) {
        ancestor = newSwc.lowestCommonAncestor(ancestor, selected[i]);
        if (ZSwc::isNull(ancestor)) {
          return; // The selected nodes belong to different trees.
        }
      }

      for (const auto& node : selected) {
        for (auto up = newSwc.beginAncestor(node); up != newSwc.endAncestor(node); ++up) {
          setTypeIfDiff(up);
          if (up == ancestor) {
            break;
          }
        }
      }
      break;
    }
    case ZSwcTypeDialog::PickingMode::LongestLeaf: {
      const auto start = selected.front();

      // Find furthest downstream node by geodesic distance.
      double bestDist = -1.0;
      ZSwc::SwcTreeNode bestNode;
      for (auto it = newSwc.begin(start); it != newSwc.end(start); ++it) {
        double dist = 0.0;
        auto cur = it;
        while (!ZSwc::isNull(cur) && cur != start) {
          const auto par = ZSwc::parent(cur);
          if (ZSwc::isNull(par)) {
            break;
          }
          dist += glm::length(glm::dvec3(cur->x - par->x, cur->y - par->y, cur->z - par->z));
          cur = par;
        }
        if (dist > bestDist) {
          bestDist = dist;
          bestNode = it;
        }
      }

      if (!ZSwc::isNull(bestNode)) {
        // Mark the path start -> bestNode.
        auto cur = bestNode;
        while (!ZSwc::isNull(cur)) {
          setTypeIfDiff(cur);
          if (cur == start) {
            break;
          }
          cur = ZSwc::parent(cur);
        }
      }
      break;
    }
    default:
      break;
  }

  if (!anyChange) {
    return;
  }

  pack->replaceSwcWithUndo(QStringLiteral("Change SWC Node Type"), std::move(newSwc));
}

void Z3DCanvas::toggle3dAddNeuronNodeMode(bool)
{
  if (m_active3dSwcPick.pack == nullptr) {
    if (m_toggle3dAddNeuronNodeAction) {
      const QSignalBlocker blocker(*m_toggle3dAddNeuronNodeAction);
      m_toggle3dAddNeuronNodeAction->setChecked(false);
    }
    return;
  }

  const bool on = m_toggle3dAddNeuronNodeAction && m_toggle3dAddNeuronNodeAction->isChecked();
  if (on && m_toggle3dExtendAction && m_toggle3dExtendAction->isChecked()) {
    const QSignalBlocker blocker(*m_toggle3dExtendAction);
    m_toggle3dExtendAction->setChecked(false);
  }

  if (m_engine == nullptr) {
    return;
  }
  const size_t swcObjId = m_active3dSwcPick.objectId;
  const Z3DSwcFilter::InteractionMode mode =
    on ? Z3DSwcFilter::InteractionMode::AddSwcNode : Z3DSwcFilter::InteractionMode::Select;

  m_engine->cancelActiveRender();
  QMetaObject::invokeMethod(
    m_engine,
    [enginePtr = QPointer<Z3DRenderingEngine>(m_engine), swcObjId, mode]() {
      if (!enginePtr) {
        return;
      }
      setSwcFilterInteractionMode(*enginePtr, swcObjId, mode);
    },
    Qt::QueuedConnection);
}

namespace {

void appendClonedMenuActions3dSwcDocParity(QMenu& dst, const QMenu& src)
{
  for (QAction* action : src.actions()) {
    if (action == nullptr) {
      continue;
    }
    if (action->isSeparator()) {
      dst.addSeparator();
      continue;
    }

    if (const QMenu* sub = action->menu()) {
      const QString title =
        (sub->title() == QStringLiteral("Interpolate")) ? QStringLiteral("Intepolate") : sub->title();
      auto* newSub = dst.addMenu(title);
      appendClonedMenuActions3dSwcDocParity(*newSub, *sub);
      continue;
    }

    dst.addAction(action);
  }
}

} // namespace

void Z3DCanvas::showSwcNodeContextMenu(QPoint globalPos, Z3DSwcNodePick pick)
{
  if (!isEditableSwc(pick) || pick.revision != pick.pack->nodeRevision() || m_connectTo3dSwcModeActive) {
    return;
  }

  ensure3dSwcNodeActions();
  auto* swcPack = pick.pack.data();
  // Editing modes outlive the popup. Removal is per view, locking applies to the shared tree.
  if (m_active3dSwcPick.pack != pick.pack || m_active3dSwcPick.objectId != pick.objectId) {
    clearActive3dSwcPick();
    m_active3dSwcRemovalConnection =
      connect(&m_doc->swcDoc(), &ZSwcDoc::objAboutToBeRemoved, this, [this](size_t removed) {
        if (removed == m_active3dSwcPick.objectId) {
          clearActive3dSwcPick();
        }
      });
    m_active3dSwcLockConnection =
      connect(swcPack, &ZSwcPack::lockedStateChanged, this, &Z3DCanvas::clearActive3dSwcPick);
  }
  m_active3dSwcPick = pick;

  // Keep the existing multi-selection if this node is already part of it.
  const auto clicked = swcPack->decomposedNodes().at(pick.nodeIndex);
  if (!swcPack->selectedNodes().contains(clicked)) {
    swcPack->setSelectedNodes({clicked});
  }

  update3dSwcNodeActionEnabledState();

  auto* menu = new QMenu(this);
  menu->setAttribute(Qt::WA_DeleteOnClose);

  // Actions are shared with the document and operate on its live selection.
  connect(swcPack, &ZSwcPack::swcChanged, menu, &QMenu::close);
  connect(swcPack, &ZSwcPack::selectionChanged, menu, &QMenu::close);
  connect(swcPack, &ZSwcPack::lockedStateChanged, menu, &QMenu::close);
  connect(&m_doc->swcDoc(), &ZSwcDoc::objAboutToBeRemoved, menu, [menu, id = pick.objectId](size_t removed) {
    if (removed == id) {
      menu->close();
    }
  });

  menu->addAction(m_toggle3dExtendAction);
  menu->addAction(m_connectTo3dSwcNodeAction);
  menu->addAction(m_toggle3dMoveSelectedAction);

  appendClonedMenuActions3dSwcDocParity(*menu, swcPack->contextMenu());

  menu->addSeparator();
  menu->addAction(m_locate3dNodesIn2DAction);
  menu->addAction(m_change3dSwcNodeTypeAction);
  menu->addAction(m_toggle3dAddNeuronNodeAction);

  menu->popup(globalPos);
}

void Z3DCanvas::request3dSwcAddNeuronNode(Z3DSwcNodePick anchor, double x, double y, double z, double r)
{
  if (isEditableSwc(anchor) && anchor.revision == anchor.pack->nodeRevision()) {
    anchor.pack->addIsolatedNodeLegacyLike(glm::dvec3(x, y, z), r);
  }
}

void Z3DCanvas::request3dSwcPlainExtend(Z3DSwcNodePick anchor, double x, double y, double z, double r)
{
  if (isSelectedSwcAnchor(anchor)) {
    anchor.pack->extendSelectedNodePlain(glm::dvec3(x, y, z), r);
  }
}

void Z3DCanvas::request3dSwcConnectToTarget(Z3DSwcNodePick target)
{
  const auto anchor = m_active3dSwcPick;
  if (!m_connectTo3dSwcModeActive || target.objectId != anchor.objectId || target.pack != anchor.pack) {
    return;
  }

  end3dSwcConnectToMode();
  if (target.revision == anchor.revision && isSelectedSwcAnchor(anchor)) {
    (void)anchor.pack->connectSelectedNodeToLegacyLike(anchor.pack->decomposedNodes().at(target.nodeIndex));
  }
}

void Z3DCanvas::on3dObjectsMoved(double x, double y, double z)
{
  if (!m_toggle3dMoveSelectedAction || !m_toggle3dMoveSelectedAction->isChecked()) {
    return;
  }
  if (!isEditableSwc(m_active3dSwcPick)) {
    return;
  }
  if (m_active3dSwcPick.pack->selectedNodes().empty()) {
    return;
  }

  glm::dvec3 delta(x, y, z);
  if (m_active3dSwcLinearInv.has_value()) {
    delta = (*m_active3dSwcLinearInv) * delta;
  }
  m_active3dSwcPick.pack->translateSelectedNodesLegacyLike(delta.x, delta.y, delta.z);
}

void Z3DCanvas::pointInVolumeLeftClicked(QPoint,
                                         size_t imgObjId,
                                         size_t sc,
                                         float x,
                                         float y,
                                         float z,
                                         Qt::KeyboardModifiers modifiers)
{
  if (!m_toggle3dExtendAction || !m_toggle3dExtendAction->isChecked()) {
    return;
  }
  if (m_doc == nullptr) {
    return;
  }

  const ZTraceSettings& settings = m_doc->traceSettings();
  const std::optional<size_t> srcImgId = settings.sourceImageId();
  if (!srcImgId.has_value() || *srcImgId != imgObjId) {
    return;
  }
  if (settings.sourceChannel() != sc) {
    return;
  }

  // Extend only the active tree, and only if it owns the sole selected node.
  // Multiple views of that tree share a single selection.
  if (!isEditableSwc(m_active3dSwcPick)) {
    return;
  }
  auto* pack = m_active3dSwcPick.pack.data();
  if (pack->selectedNodes().size() != 1) {
    return;
  }
  for (const size_t swcId : m_doc->swcDoc().objs()) {
    const auto& other = m_doc->swcDoc().swcPack(swcId);
    if (&other != pack && !other.selectedNodes().empty()) {
      return;
    }
  }
  const auto parentNode = *pack->selectedNodes().begin();
  CHECK(!ZSwc::isNull(parentNode));

  const glm::dvec3 center(static_cast<double>(x), static_cast<double>(y), static_cast<double>(z));
  const double radius = parentNode->radius;

  if (modifiers == Qt::ControlModifier) {
    pack->extendSelectedNodePlain(center, radius);
  } else {
    pack->extendSelectedNodeSmartLegacyLike(center, radius, /*t=*/0);
  }
}

// void Z3DCanvas::enterEvent(QEnterEvent* e)
//{
//   if (m_engine) {
//     QCoreApplication::postEvent(m_engine, e->clone());
//   }
// }
//
// void Z3DCanvas::leaveEvent(QEvent* e)
//{
//   if (m_engine) {
//     QCoreApplication::postEvent(m_engine, e->clone());
//   }
// }

bool Z3DCanvas::event(QEvent* e)
{
  CHECK(e);
#if !defined(ATLAS_USE_OPENGLWIDGET)
  if (m_regionalPresentationEnabled && m_engine &&
      (e->type() == QEvent::FocusOut || e->type() == QEvent::WindowDeactivate || e->type() == QEvent::UngrabMouse)) {
    QCoreApplication::postEvent(m_engine, new QEvent(e->type()));
  }
#endif
  const bool handled = QGraphicsView::event(e);
  if (e->type() == QEvent::DevicePixelRatioChange) {
    publishCanvasGeometry(size());
  }
  return handled;
}

void Z3DCanvas::mousePressEvent(QMouseEvent* e)
{
  if (m_engine) {
    QCoreApplication::postEvent(m_engine, e->clone());
  }
}

void Z3DCanvas::mouseReleaseEvent(QMouseEvent* e)
{
  if (m_engine) {
    m_engine->cancelSupersededCanvasPreview();
    QCoreApplication::postEvent(m_engine, e->clone());
  }
}

void Z3DCanvas::mouseMoveEvent(QMouseEvent* e)
{
  // VLOG(1) << "mousemoveevent";
  if (m_engine) {
    m_engine->cancelForCanvasMotion();
    QCoreApplication::postEvent(m_engine, e->clone());
  }
}

void Z3DCanvas::mouseDoubleClickEvent(QMouseEvent* e)
{
  if (m_engine) {
    m_engine->cancelActiveRender();
    QCoreApplication::postEvent(m_engine, e->clone());
  }
}

void Z3DCanvas::wheelEvent(QWheelEvent* e)
{
  // VLOG(1) << "wheelevent";
  if (m_engine && e->angleDelta().y() != 0) {
    m_engine->cancelForCanvasMotion();
    QCoreApplication::postEvent(m_engine, e->clone());
  }
}

void Z3DCanvas::keyPressEvent(QKeyEvent* e)
{
  QGraphicsView::keyPressEvent(e);
  if (m_engine) {
    if (Z3DTrackballInteractionHandler::isTrackballNavigationKeyPress(*e)) {
      m_engine->cancelForCanvasMotion();
    }
    QCoreApplication::postEvent(m_engine, e->clone());
  }
}

void Z3DCanvas::keyReleaseEvent(QKeyEvent* e)
{
  if (m_engine) {
    QCoreApplication::postEvent(m_engine, e->clone());
  }
}

void Z3DCanvas::resizeEvent(QResizeEvent* event)
{
  QGraphicsView::resizeEvent(event);
#if defined(ATLAS_USE_OPENGLWIDGET)
  if (m_3dScene) {
    m_3dScene->setSceneRect(QRect(QPoint(0, 0), event->size()));
  }
#else
  CHECK(m_scene);
  m_scene->setSceneRect(QRect(QPoint(0, 0), event->size()));
#endif

  publishCanvasGeometry(event->size());
}

glm::uvec2 Z3DCanvas::physicalSize() const
{
  return physicalCanvasSize(size(), devicePixelRatio());
}

void Z3DCanvas::publishCanvasGeometry(const QSize& logicalSize)
{
  CHECK_GT(logicalSize.width(), 0);
  CHECK_GT(logicalSize.height(), 0);
  if (m_engine) {
    m_engine->cancelForCanvasMotion();
  }
  const qreal dpr = devicePixelRatio();
  CHECK(std::isfinite(dpr));
  CHECK_GE(dpr, 1.0);
  const auto pixels = physicalCanvasSize(logicalSize, dpr);
  Q_EMIT canvasSizeChanged(pixels.x,
                           pixels.y,
                           static_cast<size_t>(logicalSize.width()),
                           static_cast<size_t>(logicalSize.height()),
                           dpr);
}

void Z3DCanvas::dragEnterEvent(QDragEnterEvent* event)
{
  event->ignore();
}

void Z3DCanvas::dropEvent(QDropEvent* event)
{
  event->ignore();
}

void Z3DCanvas::timerEvent(QTimerEvent* e)
{
  //  if (m_engine) {
  //    QCoreApplication::postEvent(m_engine, e->clone());
  //  }
  QGraphicsView::timerEvent(e);
}

} // namespace nim
