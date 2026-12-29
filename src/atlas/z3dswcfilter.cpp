#include "z3dswcfilter.h"

#include "zrandom.h"
#include "zlog.h"

#include <QMetaObject>
#include <utility>

namespace nim {

Z3DSwcFilter::Z3DSwcFilter(Z3DGlobalParameters& globalParas, QObject* parent, size_t objectId)
  : Z3DGeometryFilter(globalParas, parent)
  , m_lineRenderer(m_rendererBase)
  , m_coneRenderer(m_rendererBase)
  , m_sphereRenderer(m_rendererBase)
  , m_renderingPrimitive("Rendering Mode")
  , m_selectSwcEvent("Select Swc", false)
  , m_deleteSelectedNodesEvent("Delete Selected Swc Nodes", true)
  , m_contextMenuEvent("Context Menu", false)
  , m_dataIsInvalid(false)
  , m_interactionMode(InteractionMode::Select)
  , m_objectId(objectId)
{
  // Invalidate before the view's boundBoxChanged handler queries the new transform.
  connect(this, &Z3DSwcFilter::boundBoxChanged, this, [this]() {
    m_clippingView.reset();
  });

  // rendering primitive
  m_renderingPrimitive.addOptions("Normal", "Line", "Sphere", "Cylinder");
  m_renderingPrimitive.select("Normal");
  connect(&m_renderingPrimitive, &ZStringIntOptionParameter::valueChanged, this, [this]() {
    cancelMouseGesture();
    m_dataIsInvalid = true;
    updateBoundBox();
  });
  addParameter(m_renderingPrimitive);
  connect(&m_boundBoxMode, &ZParameter::valueChanged, this, &Z3DSwcFilter::boundBoxChanged);

  connect(&m_swcColorParameters.colorMode,
          &ZStringIntOptionParameter::valueChanged,
          this,
          &Z3DSwcFilter::markColorDirty);
  addParameter(m_swcColorParameters.colorMode);

  connect(&m_swcColorParameters.swcTreeColor, &ZVec4Parameter::valueChanged, this, &Z3DSwcFilter::markColorDirty);
  addParameter(m_swcColorParameters.swcTreeColor);

  for (const auto& color : m_swcColorParameters.colorsForDifferentType) {
    connect(color.get(), &ZVec4Parameter::valueChanged, this, &Z3DSwcFilter::markColorDirty);
    addParameter(*color);
  }

  for (const auto& color : m_swcColorParameters.colorsForDifferentTopology) {
    connect(color.get(), &ZVec4Parameter::valueChanged, this, &Z3DSwcFilter::markColorDirty);
    addParameter(*color);
  }

  for (const auto& color : m_swcColorParameters.colorsForSubclassType) {
    connect(color.get(), &ZVec4Parameter::valueChanged, this, &Z3DSwcFilter::markColorDirty);
    addParameter(*color);
  }

  addParameter(m_swcColorParameters.colorMapBranchType);
  connect(&m_swcColorParameters.colorMapBranchType,
          &ZColorMapParameter::valueChanged,
          this,
          &Z3DSwcFilter::markColorDirty);

  m_selectSwcEvent.listenTo("select swc", Qt::LeftButton, Qt::NoModifier, QEvent::MouseButtonPress);
  m_selectSwcEvent.listenTo("select swc", Qt::LeftButton, Qt::NoModifier, QEvent::MouseButtonRelease);
  m_selectSwcEvent.listenTo("select swc", Qt::LeftButton, Qt::NoModifier, QEvent::MouseButtonDblClick);
  m_selectSwcEvent.listenTo("select swc", Qt::LeftButton, Qt::ControlModifier, QEvent::MouseButtonDblClick);
  /*
  m_selectSwcEvent.listenTo("select swc", Qt::RightButton,
                             Qt::NoModifier, QEvent::MouseButtonPress);
  m_selectSwcEvent.listenTo("select swc", Qt::RightButton, Qt::NoModifier,
                             QEvent::MouseButtonRelease);
                             */
  m_selectSwcEvent.listenTo("extend select swc", Qt::LeftButton, Qt::ShiftModifier, QEvent::MouseButtonPress);
  m_selectSwcEvent.listenTo("extend select swc", Qt::LeftButton, Qt::ShiftModifier, QEvent::MouseButtonRelease);

  m_selectSwcEvent.listenTo("append select swc", Qt::LeftButton, Qt::ControlModifier, QEvent::MouseButtonPress);
  m_selectSwcEvent.listenTo("append select swc", Qt::LeftButton, Qt::ControlModifier, QEvent::MouseButtonRelease);

  /*
  m_selectSwcEvent.listenTo("append select swc", Qt::RightButton,
                             Qt::ControlModifier, QEvent::MouseButtonPress);
  m_selectSwcEvent.listenTo("append select swc", Qt::RightButton,
                             Qt::ControlModifier, QEvent::MouseButtonRelease);
*/
  connect(&m_selectSwcEvent, &ZEventListenerParameter::mouseEventTriggered, this, &Z3DSwcFilter::selectSwc);
  addEventListener(m_selectSwcEvent);

  m_deleteSelectedNodesEvent.listenTo("delete", Qt::Key_Delete, Qt::NoModifier, QEvent::KeyPress);
  m_deleteSelectedNodesEvent.listenTo("backspace", Qt::Key_Backspace, Qt::NoModifier, QEvent::KeyPress);
  connect(&m_deleteSelectedNodesEvent,
          &ZEventListenerParameter::keyEventTriggered,
          this,
          &Z3DSwcFilter::deleteSelectedNodes);
  addEventListener(m_deleteSelectedNodesEvent);

  m_contextMenuEvent.listenToContextMenuEvent();
  connect(&m_contextMenuEvent,
          &ZEventListenerParameter::contextMenuEventTriggered,
          this,
          &Z3DSwcFilter::contextMenuEvent);
  addEventListener(m_contextMenuEvent);

  m_sphereRenderer.setUseDynamicMaterial(true);
}

Z3DSwcFilter::~Z3DSwcFilter()
{
  deregisterPickingObjects();
}

double Z3DSwcFilter::process(Z3DEye)
{
  syncRendererState();

  if (m_dataIsInvalid) {
    prepareData();
  } else if (m_colorDirty) {
    // Coalesce potentially many parameter changes (especially during animation
    // timeline application) into a single color rebuild on-demand.
    prepareColor();
    m_colorDirty = false;
  }
  return 1.;
}

void Z3DSwcFilter::markColorDirty()
{
  m_colorDirty = true;
}

bool Z3DSwcFilter::usesCones() const
{
  return m_renderingPrimitive.isSelected("Normal") || m_renderingPrimitive.isSelected("Cylinder");
}

bool Z3DSwcFilter::usesSpheres() const
{
  return m_renderingPrimitive.isSelected("Normal") || isNodeRendering();
}

void Z3DSwcFilter::registerPickingObjects()
{
  CHECK(m_swcPack != nullptr);
  const auto& nodes = m_swcPack->decomposedNodes();
  const auto edgeCount = m_swcPack->decompsedNodePairs().size();
  if (m_swcPickingTokens.empty()) {
    m_pickingRevision = m_swcPack->nodeRevision();
    m_swcPickingTokens.push_back(pickingManager().registerObject(m_swcPack, m_objectId));
  }
  const auto treeColor = glm::vec4(m_swcPickingTokens.front()) / 255.f;
  if (usesCones()) {
    std::vector<glm::vec4> colors(edgeCount, treeColor);
    m_coneRenderer.setDataPickingColors(&colors);
  } else {
    m_lineRenderer.setDataPickingColors(std::vector<glm::vec4>(2 * edgeCount, treeColor));
  }

  // Only Sphere mode exposes individual nodes. Normal mode uses the tree
  // identity for every sphere, including roots without an incident edge.
  if (usesSpheres()) {
    std::vector<glm::vec4> colors;
    if (isNodeRendering()) {
      // Tokens refer to the current decomposition. A display mode switch
      // changes which colors we draw, but keeps those identities valid.
      if (m_swcPickingTokens.size() == 1) {
        m_swcPickingTokens.reserve(nodes.size() + 1);
        for (const auto& node : nodes) {
          m_swcPickingTokens.push_back(pickingManager().registerObject(&node, m_objectId));
        }
      }
      CHECK_EQ(m_swcPickingTokens.size(), nodes.size() + 1);
      colors.reserve(nodes.size());
      for (size_t i = 1; i < m_swcPickingTokens.size(); ++i) {
        colors.emplace_back(glm::vec4(m_swcPickingTokens[i]) / 255.f);
      }
    } else {
      colors.assign(nodes.size(), treeColor);
    }
    m_sphereRenderer.setDataPickingColors(&colors);
  }
  m_pickingObjectsRegistered = true;
}

void Z3DSwcFilter::deregisterPickingObjects()
{
  for (const glm::col4& token : m_swcPickingTokens) {
    pickingManager().deregisterObject(token);
  }
  m_swcPickingTokens.clear();
  m_pickingObjectsRegistered = false;
}

bool Z3DSwcFilter::isCurrentPickingObject(const void* object) const noexcept
{
  if (object == nullptr || m_swcPack == nullptr) {
    return false;
  }
  return object == m_swcPack || m_swcPack->allNodesSet().contains(static_cast<const ZSwc::SwcTreeNode*>(object));
}

void Z3DSwcFilter::setData(ZSwcPack& swcPack)
{
  m_swcPack = &swcPack;
  m_swcColorParameters.setData(m_swcPack);
  updateData();
  initializeRotationCenterIfDefault();

  connect(m_swcPack, &ZSwcPack::selectionChanged, this, &Z3DSwcFilter::invalidateResult);
  connect(m_swcPack, &ZSwcPack::selectionChanged, this, [this]() {
    const bool selected = !m_swcPack->selectedNodes().empty();
    if (m_hasNodeSelection != selected) {
      m_hasNodeSelection = selected;
      Q_EMIT boundBoxChanged();
    }
  });
  connect(m_swcPack, &ZSwcPack::swcChanged, this, &Z3DSwcFilter::updateData);
  connect(m_swcPack, &ZSwcPack::lockedStateChanged, this, &Z3DSwcFilter::invalidateResult);
}

bool Z3DSwcFilter::isReady(Z3DEye eye) const
{
  return Z3DGeometryFilter::isReady(eye) && m_visible.get() && m_swcPack;
}

std::shared_ptr<ZWidgetsGroup> Z3DSwcFilter::widgetsGroup()
{
  if (!m_widgetsGroup) {
    m_widgetsGroup = std::make_shared<ZWidgetsGroup>("Swc", 1);
    m_widgetsGroup->addChild(m_visible, 1);
    m_widgetsGroup->addChild(m_stayOnTop, 1);
    m_widgetsGroup->addChild(m_renderingPrimitive, 1);
    m_widgetsGroup->addChild(m_swcColorParameters.colorMode, 1);
    m_widgetsGroup->addChild(m_swcColorParameters.swcTreeColor, 1);

    for (const auto& color : m_swcColorParameters.colorsForDifferentType) {
      m_widgetsGroup->addChild(*color, 1);
    }
    for (const auto& color : m_swcColorParameters.colorsForSubclassType) {
      m_widgetsGroup->addChild(*color, 1);
    }
    for (const auto& color : m_swcColorParameters.colorsForDifferentTopology) {
      m_widgetsGroup->addChild(*color, 1);
    }
    m_widgetsGroup->addChild(m_swcColorParameters.colorMapBranchType, 1);

    auto& rendererParas = m_rendererParameters;
    m_widgetsGroup->addChild(rendererParas.coordTransform, 5);
    m_widgetsGroup->addChild(rendererParas.sizeScale, 2);
    m_widgetsGroup->addChild(rendererParas.opacity, 3);
    m_widgetsGroup->addChild(rendererParas.materialAmbient, 7);
    m_widgetsGroup->addChild(rendererParas.materialSpecular, 7);
    m_widgetsGroup->addChild(rendererParas.materialShininess, 7);
    m_widgetsGroup->addChild(m_xCut, 5);
    m_widgetsGroup->addChild(m_yCut, 5);
    m_widgetsGroup->addChild(m_zCut, 5);
    m_widgetsGroup->addChild(m_boundBoxMode, 5);
    m_widgetsGroup->addChild(m_boundBoxLineWidth, 5);
    m_widgetsGroup->addChild(m_boundBoxLineColor, 5);
    m_widgetsGroup->addChild(m_selectionLineWidth, 7);
    m_widgetsGroup->addChild(m_selectionLineColor, 7);
    m_widgetsGroup->addChild(m_manipulatorSize, 7);
    m_widgetsGroup->setBasicAdvancedCutoff(5);
  }
  return m_widgetsGroup;
}

void Z3DSwcFilter::renderOpaque(Z3DEye eye)
{
  renderGeometry(eye);
}

void Z3DSwcFilter::renderTransparent(Z3DEye eye)
{
  renderGeometry(eye);
}

void Z3DSwcFilter::renderGeometry(Z3DEye eye)
{
  // Cull only the draw. Layer routing, camera clipping and picking stay independent of the tile.
  if (outsideTile(eye)) {
    return;
  }
  if (m_renderingPrimitive.isSelected("Normal")) {
    if (m_rendererBase.activeBackend() == RenderBackend::Vulkan) {
      m_rendererBase.renderVulkan(eye, m_sphereRenderer, m_coneRenderer);
    } else {
      m_rendererBase.render(eye, m_sphereRenderer, m_coneRenderer);
    }
  } else if (m_renderingPrimitive.isSelected("Cylinder")) {
    if (m_rendererBase.activeBackend() == RenderBackend::Vulkan) {
      m_rendererBase.renderVulkan(eye, m_coneRenderer);
    } else {
      m_rendererBase.render(eye, m_coneRenderer);
    }
  } else if (m_renderingPrimitive.isSelected("Line")) {
    if (m_rendererBase.activeBackend() == RenderBackend::Vulkan) {
      m_rendererBase.renderVulkan(eye, m_lineRenderer);
    } else {
      m_rendererBase.render(eye, m_lineRenderer);
    }
  } else /* (m_renderingPrimitive.get() == "Sphere") */ {
    if (m_rendererBase.activeBackend() == RenderBackend::Vulkan) {
      m_rendererBase.renderVulkan(eye, m_lineRenderer, m_sphereRenderer);
    } else {
      m_rendererBase.render(eye, m_lineRenderer, m_sphereRenderer);
    }
  }
  renderBoundBox(eye);
  renderEditingSelectionBox(eye);
}

void Z3DSwcFilter::renderPicking(Z3DEye eye)
{
  if (!m_pickingObjectsRegistered) {
    registerPickingObjects();
  }

  if (m_renderingPrimitive.isSelected("Normal")) {
    if (m_rendererBase.activeBackend() == RenderBackend::Vulkan) {
      m_rendererBase.renderPickingVulkan(eye, m_coneRenderer, m_sphereRenderer);
    } else {
      m_rendererBase.renderPicking(eye, m_coneRenderer, m_sphereRenderer);
    }
  } else if (m_renderingPrimitive.isSelected("Cylinder")) {
    if (m_rendererBase.activeBackend() == RenderBackend::Vulkan) {
      m_rendererBase.renderPickingVulkan(eye, m_coneRenderer);
    } else {
      m_rendererBase.renderPicking(eye, m_coneRenderer);
    }
  } else if (m_renderingPrimitive.isSelected("Line")) {
    if (m_rendererBase.activeBackend() == RenderBackend::Vulkan) {
      m_rendererBase.renderPickingVulkan(eye, m_lineRenderer);
    } else {
      m_rendererBase.renderPicking(eye, m_lineRenderer);
    }
  } else /* (m_renderingPrimitive.get() == "Sphere") */ {
    if (m_rendererBase.activeBackend() == RenderBackend::Vulkan) {
      m_rendererBase.renderPickingVulkan(eye, m_lineRenderer, m_sphereRenderer);
    } else {
      m_rendererBase.renderPicking(eye, m_lineRenderer, m_sphereRenderer);
    }
  }
}

void Z3DSwcFilter::addSelectionBox(const std::pair<ZSwc::ConstSwcTreeNode, ZSwc::ConstSwcTreeNode>& nodePair,
                                   std::vector<glm::vec3>& lines)
{
  const ZSwc::ConstSwcTreeNode& n1 = nodePair.first;
  const ZSwc::ConstSwcTreeNode& n2 = nodePair.second;
  //  glm::vec3 bPos(n1->node.x * getCoordTransform().x,
  //                 n1->node.y * getCoordTransform().y,
  //                 n1->node.z * getCoordTransform().z);
  //  glm::vec3 tPos(n2->node.x * getCoordTransform().x,
  //                 n2->node.y * getCoordTransform().y,
  //                 n2->node.z * getCoordTransform().z);
  glm::vec3 bPos = glm::applyMatrix(coordTransform(), glm::vec3(n1->x, n1->y, n1->z));
  glm::vec3 tPos = glm::applyMatrix(coordTransform(), glm::vec3(n2->x, n2->y, n2->z));
  float bRadius = std::max(.5, n1->radius) * m_rendererParameters.sizeScale.get();
  float tRadius = std::max(.5, n2->radius) * m_rendererParameters.sizeScale.get();
  glm::vec3 axis = tPos - bPos;
  if (glm::length(axis) < std::numeric_limits<float>::epsilon() * 1e2) {
    LOG(WARNING) << "node and parent node too close";
    return;
  }
  // vector perpendicular to axis
  glm::vec3 v1, v2;
  glm::getOrthogonalVectors(axis, v1, v2);

  glm::vec3 p1 = bPos - bRadius * v1 - v2 * bRadius;
  glm::vec3 p2 = bPos - v1 * bRadius + v2 * bRadius;
  glm::vec3 p3 = bPos + v1 * bRadius + v2 * bRadius;
  glm::vec3 p4 = bPos + v1 * bRadius - v2 * bRadius;
  glm::vec3 p5 = tPos - v1 * tRadius - v2 * tRadius;
  glm::vec3 p6 = tPos - v1 * tRadius + v2 * tRadius;
  glm::vec3 p7 = tPos + v1 * tRadius + v2 * tRadius;
  glm::vec3 p8 = tPos + v1 * tRadius - v2 * tRadius;

  lines.push_back(p1);
  lines.push_back(p2);
  lines.push_back(p2);
  lines.push_back(p3);
  lines.push_back(p3);
  lines.push_back(p4);
  lines.push_back(p4);
  lines.push_back(p1);

  lines.push_back(p5);
  lines.push_back(p6);
  lines.push_back(p6);
  lines.push_back(p7);
  lines.push_back(p7);
  lines.push_back(p8);
  lines.push_back(p8);
  lines.push_back(p5);

  lines.push_back(p1);
  lines.push_back(p5);
  lines.push_back(p2);
  lines.push_back(p6);
  lines.push_back(p3);
  lines.push_back(p7);
  lines.push_back(p4);
  lines.push_back(p8);
}

void Z3DSwcFilter::addSelectionBox(const ZSwc::ConstSwcTreeNode& tn, std::vector<glm::vec3>& lines)
{
  float radius = std::max(.5, tn->radius) * m_rendererParameters.sizeScale.get();
  glm::vec3 cent = glm::applyMatrix(coordTransform(), glm::vec3(tn->x, tn->y, tn->z));
  float xmin = cent.x - radius;
  float xmax = cent.x + radius;
  float ymin = cent.y - radius;
  float ymax = cent.y + radius;
  float zmin = cent.z - radius;
  float zmax = cent.z + radius;
  lines.emplace_back(xmin, ymin, zmin);
  lines.emplace_back(xmin, ymin, zmax);
  lines.emplace_back(xmin, ymax, zmin);
  lines.emplace_back(xmin, ymax, zmax);

  lines.emplace_back(xmax, ymin, zmin);
  lines.emplace_back(xmax, ymin, zmax);
  lines.emplace_back(xmax, ymax, zmin);
  lines.emplace_back(xmax, ymax, zmax);

  lines.emplace_back(xmin, ymin, zmin);
  lines.emplace_back(xmax, ymin, zmin);
  lines.emplace_back(xmin, ymax, zmin);
  lines.emplace_back(xmax, ymax, zmin);

  lines.emplace_back(xmin, ymin, zmax);
  lines.emplace_back(xmax, ymin, zmax);
  lines.emplace_back(xmin, ymax, zmax);
  lines.emplace_back(xmax, ymax, zmax);

  lines.emplace_back(xmin, ymin, zmin);
  lines.emplace_back(xmin, ymax, zmin);
  lines.emplace_back(xmax, ymin, zmin);
  lines.emplace_back(xmax, ymax, zmin);

  lines.emplace_back(xmin, ymin, zmax);
  lines.emplace_back(xmin, ymax, zmax);
  lines.emplace_back(xmax, ymin, zmax);
  lines.emplace_back(xmax, ymax, zmax);
}

namespace {

// This is a search granularity, never a limit on how many primitives can be visited.
constexpr size_t kClippingGroupSize = 256;

// Sphere centers and segment endpoints use the object's affine transform. Radii
// are world-space distances scaled independently, including on reflected axes.
ZBBox<glm::dvec3> worldBound(const glm::mat4& transform, float scale, const ZBBox<glm::vec4>& local)
{
  return Z3DPerspectiveBounds::transformedBound(transform,
                                                {glm::dvec3(local.minCorner), glm::dvec3(local.maxCorner)},
                                                double(scale * local.maxCorner.w));
}

} // namespace

bool Z3DSwcFilter::supportsTightClipping() const
{
  // Selection boxes, handles and screen-space lines can extend beyond the solids.
  return m_renderingPrimitive.isSelected("Normal") && m_boundBoxMode.isSelected("No Bound Box") && !m_hasNodeSelection;
}

void Z3DSwcFilter::prepareClippingGroups()
{
  prepareGeometry();
  if (m_clippingGroups.empty()) {
    m_clippingBounds.reset();
    // A forest may have isolated roots. Cover the node and segment arrays independently.
    for (size_t start = 0; start < m_pointAndRadius.size(); start += kClippingGroupSize) {
      auto& group = m_clippingGroups.emplace_back();
      const size_t end = std::min(start + kClippingGroupSize, m_pointAndRadius.size());
      for (size_t i = start; i < end; ++i) {
        group.expand(m_pointAndRadius[i]);
        if (i < m_baseAndBaseRadius.size()) {
          const auto& base = m_baseAndBaseRadius[i];
          const auto& axis = m_axisAndTopRadius[i];
          group.expand(base);
          group.expand(glm::vec4(base.xyz() + axis.xyz(), axis.w));
        }
      }
      m_clippingBounds.expand(group);
    }
  }
}

bool Z3DSwcFilter::outsideTile(Z3DEye eye)
{
  const auto& view = m_rendererBase.viewState();
  const auto& camera = view.eyes[eye];
  if (!view.tile || !camera.isPerspective || isSelected() || !supportsTightClipping()) {
    return false;
  }

  // Mixed scenes and export workers can bypass the camera's depth query.
  // The union encloses the endpoint balls and therefore each connecting cone.
  prepareClippingGroups();
  if (m_clippingBounds.empty()) {
    return false;
  }
  const auto world = worldBound(coordTransform(), sizeScale(), m_clippingBounds);
  const auto eyeBox = Z3DPerspectiveBounds::transformedBound(camera.viewMatrix, world);
  return Z3DPerspectiveBounds::outsideTile(eyeBox, *view.tile, camera.geometryProjection, view.nearClip);
}

std::span<const double> Z3DSwcFilter::clippingGroupDepths(const Z3DPerspectiveBounds& view)
{
  // Loading and applying transforms updates objects one at a time. Reuse the
  // bounds of untouched trees, including any groups already refined at this pose.
  if (m_clippingView == view) {
    return m_groupDepths;
  }

  prepareClippingGroups();
  m_groupDepths.clear();
  m_groupDepths.reserve(m_clippingGroups.size());
  const auto transform = coordTransform();
  const float scale = sizeScale();
  for (const auto& local : m_clippingGroups) {
    m_groupDepths.push_back(view.nearestDepth(worldBound(transform, scale, local)));
  }
  m_clippingView = view;
  return m_groupDepths;
}

double Z3DSwcFilter::refineClippingGroup(size_t group)
{
  CHECK(m_clippingView.has_value());
  CHECK_LT(group, m_groupDepths.size());
  const auto& view = *m_clippingView;
  const auto transform = coordTransform();
  const float scale = sizeScale();
  const auto sphereBound = [&](const glm::vec4& sphere) {
    return worldBound(transform, scale, ZBBox<glm::vec4>(sphere));
  };
  const size_t start = group * kClippingGroupSize;
  const size_t end = std::min(start + kClippingGroupSize, m_pointAndRadius.size());
  double nearest = std::numeric_limits<double>::infinity();
  for (size_t i = start; i < end; ++i) {
    nearest = std::min(nearest, view.nearestDepth(sphereBound(m_pointAndRadius[i])));
    if (i < m_baseAndBaseRadius.size()) {
      // The cone lies inside the convex hull of its endpoint spheres. A segment
      // can cross the view even when both endpoints are outside it.
      const auto& base = m_baseAndBaseRadius[i];
      const auto& axis = m_axisAndTopRadius[i];
      auto box = sphereBound(base);
      box.expand(sphereBound(glm::vec4(base.xyz() + axis.xyz(), axis.w)));
      nearest = std::min(nearest, view.nearestDepth(box));
    }
  }
  m_groupDepths[group] = nearest;
  return nearest;
}

void Z3DSwcFilter::prepareGeometry()
{
  if (!m_geometryDirty) {
    return;
  }
  // Clipping can run before the first render. Share CPU geometry without touching
  // the renderers or picking registrations until process() runs.
  m_axisAndTopRadius.clear();
  m_baseAndBaseRadius.clear();
  m_pointAndRadius.clear();
  m_baseAndBaseRadius.reserve(m_swcPack->decompsedNodePairs().size());
  m_axisAndTopRadius.reserve(m_swcPack->decompsedNodePairs().size());
  m_pointAndRadius.reserve(m_swcPack->decomposedNodes().size());

  for (const auto& [n1, n2] : m_swcPack->decompsedNodePairs()) {
    glm::vec4 baseAndbRadius, axisAndtRadius;
    // make sure base has smaller radius.
    if (n1->radius <= n2->radius) {
      baseAndbRadius = glm::vec4(n1->x, n1->y, n1->z, std::max(.5, n1->radius));
      axisAndtRadius = glm::vec4(n2->x - n1->x, n2->y - n1->y, n2->z - n1->z, std::max(.5, n2->radius));
    } else {
      baseAndbRadius = glm::vec4(n2->x, n2->y, n2->z, std::max(.5, n2->radius));
      axisAndtRadius = glm::vec4(n1->x - n2->x, n1->y - n2->y, n1->z - n2->z, std::max(.5, n1->radius));
    }
    m_baseAndBaseRadius.push_back(baseAndbRadius);
    m_axisAndTopRadius.push_back(axisAndtRadius);
  }
  for (auto& tn : m_swcPack->decomposedNodes()) {
    m_pointAndRadius.emplace_back(tn->x, tn->y, tn->z, std::max(.5, tn->radius));
  }

  m_geometryDirty = false;
}

void Z3DSwcFilter::prepareData()
{
  m_pickingObjectsRegistered = false;
  prepareGeometry();
  const bool cones = usesCones();
  if (cones && !m_prepared.cones) {
    m_coneRenderer.setData(&m_baseAndBaseRadius, &m_axisAndTopRadius);
    m_prepared.cones = true;
  } else if (!cones && !m_prepared.lines) {
    std::vector<glm::vec3> lines;
    lines.reserve(2 * m_baseAndBaseRadius.size());
    for (size_t i = 0; i < m_baseAndBaseRadius.size(); ++i) {
      const auto base = m_baseAndBaseRadius[i].xyz();
      lines.push_back(base);
      lines.push_back(base + m_axisAndTopRadius[i].xyz());
    }
    m_lineRenderer.setData(std::move(lines));
    m_prepared.lines = true;
  }
  if (usesSpheres() && !m_prepared.spheres) {
    m_sphereRenderer.setData(&m_pointAndRadius);
    m_prepared.spheres = true;
  }
  prepareColor();
  m_colorDirty = false;
  m_dataIsInvalid = false;
}

void Z3DSwcFilter::updateData()
{
  cancelMouseGesture();
  deregisterPickingObjects();
  m_prepared = {};

  m_hasNodeSelection = !m_swcPack->selectedNodes().empty();
  m_geometryDirty = true;
  m_clippingGroups.clear();
  m_dataIsInvalid = true;
  m_colorDirty = true;
  invalidateResult();

  updateBoundBox();
}

void Z3DSwcFilter::updateNotTransformedBoundBoxImpl()
{
  m_notTransformedBoundBox.reset();
  m_maxNodeRadius = 0.;
  const double scale = m_renderingPrimitive.isSelected("Line") ? 1. : sizeScale();
  for (auto tn = m_swcPack->swc().begin(); tn != m_swcPack->swc().end(); ++tn) {
    const glm::dvec3 center(tn->x, tn->y, tn->z);
    const double radius = std::max(.5, tn->radius) * scale;
    m_notTransformedBoundBox.expand(center - radius);
    m_notTransformedBoundBox.expand(center + radius);
    m_maxNodeRadius = std::max(m_maxNodeRadius, radius);
  }
}

ZBBox<glm::dvec3> Z3DSwcFilter::perspectiveClippingBounds() const
{
  // The transformed local box already includes r times the absolute row sum on
  // each world axis. The shader transforms centers but keeps radii in world units.
  // Restore any missing extent without changing object-space cuts or framing.
  const auto m = coordTransform();
  const auto extent = glm::abs(glm::dvec3(m[0])) + glm::abs(glm::dvec3(m[1])) + glm::abs(glm::dvec3(m[2]));
  const auto padding = m_maxNodeRadius * glm::max(1. - extent, glm::dvec3(0.));
  const auto& box = axisAlignedBoundBox();
  return {box.minCorner - padding, box.maxCorner + padding};
}

void Z3DSwcFilter::addSelectionLines()
{
  for (auto& nodePair : m_swcPack->decompsedNodePairs()) {
    addSelectionBox(nodePair, m_selectionLines);
  }
  for (auto& tn : m_swcPack->decomposedNodes()) {
    if (ZSwc::isRoot(tn) && ZSwc::isLeaf(tn)) {
      addSelectionBox(tn, m_selectionLines);
    }
  }
}

void Z3DSwcFilter::addEditingSelectionLines()
{
  if (m_swcPack->isLocked()) {
    return;
  }
  ZBBox<glm::dvec3> boundBox;
  for (const auto& tn : m_swcPack->selectedNodes()) {
    addSelectionBox(tn, m_editingSelectionLines);
  }
}

void Z3DSwcFilter::prepareColor()
{
  const auto& edges = m_swcPack->decompsedNodePairs();
  const bool cones = usesCones();
  const bool single = m_swcColorParameters.colorMode.isSelected("Single Color");
  const auto color = m_swcColorParameters.swcTreeColor.get();

  // Cones use separate endpoint streams. Lines interleave the same endpoints.
  std::vector<glm::vec4> base, top;
  if (single) {
    base.assign(cones ? edges.size() : 2 * edges.size(), color);
  } else {
    base.reserve(cones ? edges.size() : 2 * edges.size());
    if (cones) {
      top.reserve(edges.size());
    }
    auto& second = cones ? top : base;
    for (const auto& [n1, n2] : edges) {
      auto firstColor = m_swcColorParameters.colorOfNode(n1);
      auto secondColor = m_swcColorParameters.colorOfNode(n2);
      if (n1->radius > n2->radius) {
        std::swap(firstColor, secondColor);
      }
      base.push_back(firstColor);
      second.push_back(secondColor);
    }
  }
  if (!cones) {
    m_lineRenderer.setDataColors(std::move(base));
  } else if (single) {
    m_coneRenderer.setDataColors(&base);
  } else {
    m_coneRenderer.setDataColors(&base, &top);
  }

  if (usesSpheres()) {
    const auto& nodes = m_swcPack->decomposedNodes();
    std::vector<glm::vec4> colors;
    if (single) {
      colors.assign(nodes.size(), color);
    } else {
      colors.reserve(nodes.size());
      for (const auto& node : nodes) {
        colors.push_back(m_swcColorParameters.colorOfNode(node));
      }
    }
    m_sphereRenderer.setDataColors(&colors);
  }
}

void Z3DSwcFilter::selectSwc(QMouseEvent* e, int w, int h)
{
  e->ignore();
  if (e->type() == QEvent::MouseButtonDblClick) {
    if (!m_swcPack) {
      return;
    }
    const Z3DPickingManager::PickingObject pickingObject =
      pickingManager().pickingObjectAtWidgetPos(glm::ivec2(e->position().x(), e->position().y()));
    if (pickingObject.object != nullptr && pickingObject.objectId != m_objectId) {
      return;
    }
    const void* const obj = pickingObject.object;
    bool appending = (e->modifiers() == Qt::ControlModifier);
    if (!obj && !appending && m_isSelected) {
      Q_EMIT objDeselected();
      return;
    }
    bool hit = obj == m_swcPack;
    if (isNodeRendering()) {
      hit = m_swcPack->allNodesSet().contains(static_cast<const ZSwc::SwcTreeNode*>(obj));
    }
    if (hit) {
      Q_EMIT objSelected(appending);
      e->accept();
    }
    return;
  }

  // Mouse button pressend
  // can not accept the event in button press, because we don't know if it is a selection or interaction
  if (e->type() == QEvent::MouseButtonPress) {
    m_mousePressStart.reset();
    m_pressedNodeIndex.reset();
    if (!m_swcPack || m_swcPack->isLocked() || m_pickingRevision != m_swcPack->nodeRevision()) {
      return;
    }
    const Z3DPickingManager::PickingObject pickingObject =
      pickingManager().pickingObjectAtWidgetPos(glm::ivec2(e->position().x(), e->position().y()));
    if (pickingObject.object != nullptr && pickingObject.objectId != m_objectId) {
      return;
    }
    m_mousePressStart = glm::ivec2(e->position().x(), e->position().y());
    const void* const obj = pickingObject.object;
    if (!obj) {
      return;
    }

    const auto* node = static_cast<const ZSwc::SwcTreeNode*>(obj);
    if (m_swcPack->allNodesSet().contains(node)) {
      m_pressedNodeIndex = static_cast<size_t>(node - m_swcPack->decomposedNodes().data());
    }
    return;
  }

  if (e->type() == QEvent::MouseButtonRelease) {
    if (!m_mousePressStart.has_value()) {
      return;
    }
    const glm::ivec2 pressStart = *m_mousePressStart;
    m_mousePressStart.reset();
    const auto pressedNodeIndex = std::exchange(m_pressedNodeIndex, std::nullopt);
    if (!m_swcPack || m_swcPack->isLocked() || m_pickingRevision != m_swcPack->nodeRevision()) {
      return;
    }
    if (std::abs(e->position().x() - pressStart.x) < 2 && std::abs(pressStart.y - e->position().y()) < 2) {
      if (m_interactionMode == InteractionMode::ConnectSwcNode && pressedNodeIndex) {
        Q_EMIT request3dSwcConnectToTarget({m_swcPack, m_objectId, m_pickingRevision, *pressedNodeIndex});
        e->accept();
      } else if ((m_interactionMode == InteractionMode::AddSwcNode ||
                  m_interactionMode == InteractionMode::PlainExtendSwcNode) &&
                 isNodeRendering() && !pressedNodeIndex) {
        const glm::ivec2 widgetPos(static_cast<int>(e->position().x()), static_cast<int>(e->position().y()));

        const ZSwc::SwcTreeNode* anchorNodePtr = nullptr;
        if (m_interactionMode == InteractionMode::AddSwcNode) {
          // Find the nearest SWC node in screen space to define a depth on the click ray.
          const std::vector<Z3DPickingManager::PickingObject> objsNear =
            pickingManager().sortPickingObjectsByDistanceToPos(widgetPos, 100);
          for (const Z3DPickingManager::PickingObject& pickingObject : objsNear) {
            if (pickingObject.objectId != m_objectId) {
              continue;
            }
            const auto* nodePtr = static_cast<const ZSwc::SwcTreeNode*>(pickingObject.object);
            if (m_swcPack->allNodesSet().contains(nodePtr)) {
              anchorNodePtr = nodePtr;
              break;
            }
          }

          if (anchorNodePtr == nullptr) {
            const std::vector<Z3DPickingManager::PickingObject> objsAll =
              pickingManager().sortPickingObjectsByDistanceToPos(widgetPos, -1);
            for (const Z3DPickingManager::PickingObject& pickingObject : objsAll) {
              if (pickingObject.objectId != m_objectId) {
                continue;
              }
              const auto* nodePtr = static_cast<const ZSwc::SwcTreeNode*>(pickingObject.object);
              if (m_swcPack->allNodesSet().contains(nodePtr)) {
                anchorNodePtr = nodePtr;
                break;
              }
            }
          }
        } else {
          // Plain extend uses the single selected node as the anchor.
          if (m_swcPack->selectedNodes().size() == 1) {
            const ZSwc::SwcTreeNode selected = *m_swcPack->selectedNodes().begin();
            for (const auto* nodePtr : m_swcPack->allNodesSet()) {
              if (*nodePtr == selected) {
                anchorNodePtr = nodePtr;
                break;
              }
            }
          }
        }

        if (anchorNodePtr != nullptr) {
          glm::dvec3 v1;
          glm::dvec3 v2;
          rayUnderScreenPoint(v1, v2, widgetPos.x, widgetPos.y, w, h);

          const glm::dvec3 nodeLocal((*anchorNodePtr)->x, (*anchorNodePtr)->y, (*anchorNodePtr)->z);
          const glm::dmat4 xform = glm::dmat4(coordTransform());
          const glm::dvec3 nodeWorld = glm::dvec3(xform * glm::dvec4(nodeLocal, 1.0));
          const glm::dvec3 projWorld = projectPointOnRay(nodeWorld, v1, v2);
          const glm::dvec3 projLocal = glm::dvec3(glm::inverse(xform) * glm::dvec4(projWorld, 1.0));
          const double r = (*anchorNodePtr)->radius;
          const auto index = static_cast<size_t>(anchorNodePtr - m_swcPack->decomposedNodes().data());
          const Z3DSwcNodePick anchor{m_swcPack, m_objectId, m_pickingRevision, index};

          if (m_interactionMode == InteractionMode::AddSwcNode) {
            Q_EMIT request3dSwcAddNeuronNode(anchor, projLocal.x, projLocal.y, projLocal.z, r);
          } else {
            Q_EMIT request3dSwcPlainExtend(anchor, projLocal.x, projLocal.y, projLocal.z, r);
          }
          e->accept();
        }
      } else {
        selectPickedNode(pressedNodeIndex, e->modifiers());
        if (pressedNodeIndex) {
          e->accept();
        }
      }
    }
  }
}

void Z3DSwcFilter::cancelMouseGesture() noexcept
{
  Z3DBoundedFilter::cancelMouseGesture();
  m_mousePressStart.reset();
  m_pressedNodeIndex.reset();
}

void Z3DSwcFilter::contextMenuEvent(QContextMenuEvent* e, int, int)
{
  if (!m_swcPack || m_swcPack->isLocked() || m_pickingRevision != m_swcPack->nodeRevision() || !isVisible()) {
    return;
  }

  const Z3DPickingManager::PickingObject pickingObject =
    pickingManager().pickingObjectAtWidgetPos(glm::ivec2(e->x(), e->y()));
  if (pickingObject.object != nullptr && pickingObject.objectId != m_objectId) {
    return;
  }
  const void* const obj = pickingObject.object;
  if (!obj) {
    return;
  }

  const auto* nodePtr = static_cast<const ZSwc::SwcTreeNode*>(obj);
  if (!m_swcPack->allNodesSet().contains(nodePtr)) {
    return;
  }

  const auto index = static_cast<size_t>(nodePtr - m_swcPack->decomposedNodes().data());
  Q_EMIT showSwcNodeContextMenu(e->globalPos(), {m_swcPack, m_objectId, m_pickingRevision, index});
  e->accept();
}

glm::dvec3 Z3DSwcFilter::projectPointOnRay(const glm::dvec3& pt, const glm::dvec3& v1, const glm::dvec3& v2)
{
  return v1 + glm::dot(pt - v1, v2 - v1) * (v2 - v1);
}

void Z3DSwcFilter::selectPickedNode(std::optional<size_t> index, Qt::KeyboardModifiers modifiers)
{
  // The document may rebuild its node array between picking and delivery. Drop
  // obsolete clicks, including empty ones, instead of changing a newer selection.
  QMetaObject::invokeMethod(m_swcPack, [pack = m_swcPack, revision = m_pickingRevision, index, modifiers]() {
    if (pack->isLocked() || revision != pack->nodeRevision()) {
      return;
    }
    const auto* node = index ? &pack->decomposedNodes().at(*index) : nullptr;
    pack->onTreeNodeSelected(node, modifiers == Qt::ControlModifier, modifiers == Qt::ShiftModifier);
  });
}

void Z3DSwcFilter::deleteSelectedNodes()
{
  // Preserve the order of clicks and edits on the thread owning the undo stack.
  QMetaObject::invokeMethod(m_swcPack, [pack = m_swcPack, revision = m_pickingRevision]() {
    if (!pack->isLocked() && revision == pack->nodeRevision()) {
      pack->deleteSelectedNodes();
    }
  });
}

} // namespace nim
