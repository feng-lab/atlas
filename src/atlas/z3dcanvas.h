#pragma once

#include "z3dswcnodepick.h"
#include "zglmutils.h"
#include <QGraphicsView>
#include <QGraphicsScene>
#include <QGraphicsPixmapItem>
#include <QInputEvent>
#include <QShortcut>
#include <QSize>
#include <QPoint>
#include <QPointer>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

#ifdef ATLAS_USE_OPENGLWIDGET
class QOpenGLContext;
#endif

namespace nim {

class Z3DRenderingEngine;
class Z3DTileDescriptor;
class ZDoc;
class ZSwcTypeDialog;

#ifdef ATLAS_USE_OPENGLWIDGET
class ZOpenGLWidget;
class Z3DScene;
#endif

class Z3DCanvas : public QGraphicsView
{
  Q_OBJECT

public:
  Z3DCanvas(const QString& title,
            int width,
            int height,
            QWidget* parent = nullptr,
            Qt::WindowFlags f = Qt::WindowFlags());

#ifdef ATLAS_USE_OPENGLWIDGET
  ~Z3DCanvas() override;

  QOpenGLContext* context() const;

  // Set the opengl context of this canvas as the current one.
  void getGLFocus();
#endif

  void setRenderingEngine(/*nullable*/ Z3DRenderingEngine* engine);
  void setRenderingEngine(Z3DRenderingEngine* engine,
                          const QSize& initializedLogicalSize,
                          qreal initializedDevicePixelRatio);

  void setDoc(ZDoc* doc)
  {
    m_doc = doc;
  }

  void showSeedTraceContextMenu(QPoint globalPos, size_t imgObjId, size_t sc, float x, float y, float z);

  void pointInVolumeLeftClicked(QPoint globalPos,
                                size_t imgObjId,
                                size_t sc,
                                float x,
                                float y,
                                float z,
                                Qt::KeyboardModifiers modifiers);

  void showSwcNodeContextMenu(QPoint globalPos, Z3DSwcNodePick pick);

  void request3dSwcAddNeuronNode(Z3DSwcNodePick anchor, double x, double y, double z, double r);
  void request3dSwcPlainExtend(Z3DSwcNodePick anchor, double x, double y, double z, double r);
  void request3dSwcConnectToTarget(Z3DSwcNodePick target);

  void on3dObjectsMoved(double x, double y, double z);

  void toggleFullScreen();

  void sceneParaUpdated();

  void renderingFinished();

  void setRegionalPresentationEnabled(bool enabled);
  // UI-thread entry for an attached participant notification. No pixel
  // ownership crosses from the rendering engine.
  void presentRegionalRendering(Z3DRenderingEngine* sourceEngine, size_t regionIndex, const Z3DTileDescriptor& region);

  [[nodiscard]] glm::uvec2 physicalSize() const;

  glm::uvec2 logicalSize()
  {
    return glm::uvec2(width(), height());
  }

Q_SIGNALS:
  void canvasSizeChanged(size_t physicalWidth,
                         size_t physicalHeight,
                         size_t logicalWidth,
                         size_t logicalHeight,
                         qreal devicePixelRatio);

#if defined(ATLAS_USE_OPENGLWIDGET)
  void openGLContextInitialized();
#endif

  void rotateX();

  void rotateY();

  void rotateZ();

  void rotateXM();

  void rotateYM();

  void rotateZM();

protected:
  bool event(QEvent* e) override;

  void contextMenuEvent(QContextMenuEvent* e) override;

  //  void enterEvent(QEnterEvent* e) override;
  //
  //  void leaveEvent(QEvent* e) override;

  void mousePressEvent(QMouseEvent* e) override;

  void mouseReleaseEvent(QMouseEvent* e) override;

  void mouseMoveEvent(QMouseEvent* e) override;

  void mouseDoubleClickEvent(QMouseEvent* e) override;

  void wheelEvent(QWheelEvent* e) override;

  void timerEvent(QTimerEvent* e) override;

  void keyPressEvent(QKeyEvent* e) override;

  void keyReleaseEvent(QKeyEvent* e) override;

  void resizeEvent(QResizeEvent* e) override;

  void dragEnterEvent(QDragEnterEvent* e) override;

  void dropEvent(QDropEvent* e) override;

  //  void setCursor(const QCursor& c)
  //  { viewport()->setCursor(c); }

private:
  void publishCanvasGeometry(const QSize& logicalSize);

  void ensure3dSwcNodeActions();
  void clearActive3dSwcPick();

  [[nodiscard]] bool isEditableSwc(const Z3DSwcNodePick& pick) const;
  [[nodiscard]] bool isSelectedSwcAnchor(const Z3DSwcNodePick& pick) const;

  void update3dSwcNodeActionEnabledState();

  void toggle3dSwcExtendMode(bool on);
  void start3dSwcConnectToMode();
  void end3dSwcConnectToMode();
  void toggle3dSwcMoveSelectedMode(bool on);
  void locate3dSwcNodesIn2D();
  void change3dSwcNodeType();
  void toggle3dAddNeuronNodeMode(bool on);

private:
  bool m_fullscreen = false;

#ifdef ATLAS_USE_OPENGLWIDGET
  ZOpenGLWidget* m_glWidget = nullptr;
  std::unique_ptr<Z3DScene> m_3dScene;
#else
  std::unique_ptr<QGraphicsScene> m_scene;
  QGraphicsPixmapItem* m_pixmapItem = nullptr;
  std::vector<QGraphicsPixmapItem*> m_regionPixmapItems;
  bool m_regionalPresentationEnabled = false;
#endif

  QShortcut* m_rotateXShortCut = nullptr;
  QShortcut* m_rotateYShortCut = nullptr;
  QShortcut* m_rotateZShortCut = nullptr;
  QShortcut* m_rotateXMShortCut = nullptr;
  QShortcut* m_rotateYMShortCut = nullptr;
  QShortcut* m_rotateZMShortCut = nullptr;

  ZDoc* m_doc = nullptr;
  QPointer<Z3DRenderingEngine> m_engine;

  // 3D SWC-node context menu (UI thread ownership).
  Z3DSwcNodePick m_active3dSwcPick{};
  QMetaObject::Connection m_active3dSwcRemovalConnection;
  QMetaObject::Connection m_active3dSwcLockConnection;

  QAction* m_toggle3dExtendAction = nullptr;
  QAction* m_connectTo3dSwcNodeAction = nullptr;
  QAction* m_toggle3dMoveSelectedAction = nullptr;
  QAction* m_locate3dNodesIn2DAction = nullptr;
  QAction* m_change3dSwcNodeTypeAction = nullptr;
  QAction* m_toggle3dAddNeuronNodeAction = nullptr;

  bool m_connectTo3dSwcModeActive = false;

  // For 3D move-selected: cache inverse linear transform (rotation * scale) so we can
  // convert world-space deltas from the interaction handler into SWC-local deltas.
  std::optional<glm::dmat3> m_active3dSwcLinearInv;
};

} // namespace nim
