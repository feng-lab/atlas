#include "z3dregionannotationfilter.h"

#include "zregionannotationviewsettingtreeview.h"
#include "zlog.h"
#include "zmesh.h"
#include <QPushButton>
#include <algorithm>
#include <folly/ScopeGuard.h>
#include <utility>

namespace nim {

Z3DRegionAnnotationFilter::Z3DRegionAnnotationFilter(Z3DGlobalParameters& globalParas, QObject* parent)
  : Z3DGeometryFilter(globalParas, parent)
{
  // addParameter(m_visible);

  connect(&m_visible, &ZBoolParameter::boolChanged, this, &Z3DRegionAnnotationFilter::visibleChanged);

  m_numParas = m_parameters.size();
}

double Z3DRegionAnnotationFilter::process(Z3DEye eye)
{
  syncRendererState();

  for (const auto& idFilter : m_idToMeshFilters) {
    idFilter.second->process(eye);
  }
  return 1.;
}

void Z3DRegionAnnotationFilter::setData(ZRegionAnnotationPack& rap)
{
  m_regionAnnotationPack = &rap;
  allMeshChanged();
  connect(&m_regionAnnotationPack->regionAnnotation(),
          &ZRegionAnnotation::allMeshChanged,
          this,
          &Z3DRegionAnnotationFilter::allMeshChanged);
}

bool Z3DRegionAnnotationFilter::isReady(Z3DEye eye) const
{
  return Z3DGeometryFilter::isReady(eye) && isVisible() && m_regionAnnotationPack;
}

std::shared_ptr<ZWidgetsGroup> Z3DRegionAnnotationFilter::widgetsGroup()
{
  if (!m_widgetsGroup) {
    m_widgetsGroup = std::make_shared<ZWidgetsGroup>("RegionAnnotation", 1);
    m_widgetsGroup->addChild(m_visible, 1);
    m_widgetsGroup->addChild(m_stayOnTop, 1);

    m_widgetsGroup->addChild(m_rendererParameters.coordTransform, 2);
    m_widgetsGroup->addChild(m_boundBoxMode, 5);
    m_widgetsGroup->addChild(m_boundBoxLineWidth, 5);
    m_widgetsGroup->addChild(m_boundBoxLineColor, 5);
    m_widgetsGroup->addChild(m_selectionLineWidth, 7);
    m_widgetsGroup->addChild(m_selectionLineColor, 7);
    m_widgetsGroup->addChild(m_manipulatorSize, 7);

    auto pb = new QPushButton("Show All Regions");
    connect(pb, &QPushButton::clicked, this, &Z3DRegionAnnotationFilter::showAllRegions);
    m_widgetsGroup->addChild(*pb, 8);

    pb = new QPushButton("Hide All Regions");
    connect(pb, &QPushButton::clicked, this, &Z3DRegionAnnotationFilter::hideAllRegions);
    m_widgetsGroup->addChild(*pb, 8);

    m_viewSettingTreeModel =
      std::make_unique<ZRegionAnnotationViewSettingTreeModel>(m_regionAnnotationPack->regionAnnotation(),
                                                              m_idToMeshFilters,
                                                              this);
    m_viewSettingTreeWidget = new ZRegionAnnotationViewSettingTreeView(*m_viewSettingTreeModel,
                                                                       m_regionAnnotationPack->regionAnnotation(),
                                                                       m_idToMeshFilters);
    m_widgetsGroup->addChild(*m_viewSettingTreeWidget, 9);
  }
  return m_widgetsGroup;
}

namespace {
// The compositor checks opacity for top-level filters. Nested meshes need
// the same check so invisible surfaces cannot consume depth peels.
bool drawsRegion(const Z3DMeshFilter& mesh, Z3DEye eye, bool transparent)
{
  return mesh.opacity() > 0.f && mesh.isReady(eye) && (transparent ? mesh.hasTransparent(eye) : mesh.hasOpaque(eye));
}
} // namespace

bool Z3DRegionAnnotationFilter::hasOpaque(Z3DEye eye) const
{
  return (Z3DGeometryFilter::hasOpaque(eye) && !m_boundBoxMode.isSelected("No Bound Box") &&
          !notTransformedBoundBox().empty()) ||
         std::ranges::any_of(m_idToMeshFilters, [eye](const auto& entry) {
           return drawsRegion(*entry.second, eye, /*transparent=*/false);
         });
}

bool Z3DRegionAnnotationFilter::hasTransparent(Z3DEye eye) const
{
  return (Z3DGeometryFilter::hasTransparent(eye) && !m_boundBoxMode.isSelected("No Bound Box") &&
          !notTransformedBoundBox().empty()) ||
         std::ranges::any_of(m_idToMeshFilters, [eye](const auto& entry) {
           return drawsRegion(*entry.second, eye, /*transparent=*/true);
         });
}

void Z3DRegionAnnotationFilter::renderOpaque(Z3DEye eye)
{
  renderRegions(eye, /*transparent=*/false);
  if (Z3DGeometryFilter::hasOpaque(eye)) {
    renderBoundBox(eye);
  }
}

void Z3DRegionAnnotationFilter::renderTransparent(Z3DEye eye)
{
  renderRegions(eye, /*transparent=*/true);
  if (Z3DGeometryFilter::hasTransparent(eye)) {
    renderBoundBox(eye);
  }
}

void Z3DRegionAnnotationFilter::renderRegions(Z3DEye eye, bool transparent)
{
  const bool vulkan = m_rendererBase.activeBackend() == RenderBackend::Vulkan;
  for (const auto& [id, mesh] : m_idToMeshFilters) {
    if (!drawsRegion(*mesh, eye, transparent)) {
      continue;
    }

    // Only the annotation filter participates in the compositor pass. Each
    // mesh keeps its own material and clip planes but draws into that pass.
    auto& child = mesh->rendererBase();
    CHECK(child.activeBackend() == m_rendererBase.activeBackend());
    const auto previousHook = child.shaderHookType();
    const auto previousPara = child.shaderHookPara();
    const auto previousSurface = child.frameState().activeSurface;
    auto restore = folly::makeGuard([&]() {
      child.setShaderHookType(previousHook);
      child.shaderHookPara() = previousPara;
      if (vulkan) {
        child.resetCPUState();
        child.setActiveSurfaceWithLoadStore(previousSurface, Z3DRendererBase::Preserve);
      }
    });

    child.setShaderHookType(m_rendererBase.shaderHookType());
    child.shaderHookPara() = m_rendererBase.shaderHookPara();
    if (vulkan) {
      CHECK(child.cpuState().batches.empty());
      child.setActiveSurfaceWithLoadStore(m_rendererBase.frameState().activeSurface, Z3DRendererBase::Preserve);
    }
    if (transparent) {
      mesh->renderTransparent(eye);
    } else {
      mesh->renderOpaque(eye);
    }
    if (vulkan) {
      for (auto& batch : child.cpuState().batches) {
        m_rendererBase.appendBatch(std::move(batch));
      }
    }
  }
}

void Z3DRegionAnnotationFilter::setViewport(glm::uvec2 viewport)
{
  Z3DGeometryFilter::setViewport(viewport);
  for (const auto& idFilter : m_idToMeshFilters) {
    idFilter.second->setViewport(viewport);
  }
}

void Z3DRegionAnnotationFilter::setViewport(glm::uvec4 viewport)
{
  Z3DGeometryFilter::setViewport(viewport);
  for (const auto& idFilter : m_idToMeshFilters) {
    idFilter.second->setViewport(viewport);
  }
}

void Z3DRegionAnnotationFilter::switchRendererBackend(RenderBackend backend)
{
  Z3DGeometryFilter::switchRendererBackend(backend);
  for (const auto& [id, mesh] : m_idToMeshFilters) {
    mesh->switchRendererBackend(backend);
  }
}

void Z3DRegionAnnotationFilter::visibleChanged(bool v)
{
  for (const auto& idFilter : m_idToMeshFilters) {
    idFilter.second->setVisible(v);
  }
}

void Z3DRegionAnnotationFilter::allMeshChanged()
{
  if (m_widgetsGroup) {
    if (m_viewSettingTreeWidget) {
      m_widgetsGroup->removeChild(*m_viewSettingTreeWidget);
      m_viewSettingTreeWidget->setParent(nullptr);
      m_viewSettingTreeWidget = nullptr;
      m_viewSettingTreeModel.reset();
    }
  }

  while (m_numParas < m_parameters.size()) {
    removeParameter(*m_parameters[m_numParas]);
  }
  m_idToMeshFilters.clear();
  m_idToRegionNames.clear();
  m_nameToID.clear();

  for (const auto& node : m_regionAnnotationPack->regionAnnotation().annotationTree()) {
    auto id = node.id;
    auto flt = new Z3DMeshFilter(m_globalParameters, &node);
    if (node.mesh) {
      std::vector<ZMesh*> meshList;
      meshList.push_back(node.mesh.get());
      flt->setData(&meshList);
    }
    flt->setVisible(m_visible.get());
    flt->setMeshColor(glm::vec4(node.red / 255.f, node.green / 255.f, node.blue / 255.f, 1.f));
    flt->setOpacity(0.5);
    m_idToRegionNames[id] = QString("%1_%2").arg(node.abbreviation).arg(node.id);
    m_nameToID[m_idToRegionNames[id]] = id;
    std::vector<ZParameter*> paras = flt->parameters();
    for (auto& para : paras) {
      if (para->name().contains("Coord Transform")) {
        connect(&m_rendererParameters.coordTransform,
                &Z3DTransformParameter::valueChanged,
                para,
                &ZParameter::updateFromSender);
      } else if (para->name() == "Visible" || para->name() == "Mesh Color" || para->name().contains("Wireframe") ||
                 para->name() == "Opacity" || para->name().contains("Material") || para->name() == "X Cut" ||
                 para->name() == "Y Cut" || para->name() == "Z Cut" || para->name() == "Bound Box") {
        para->setName(QString("%1 %2").arg(m_idToRegionNames[id]).arg(para->name()));
        addParameter(*para);
      }
    }
    m_idToMeshFilters[id] = std::unique_ptr<Z3DMeshFilter>(flt);
  }

  m_dataIsInvalid = true;
  invalidateResult();

  updateBoundBox();
  initializeRotationCenterIfDefault();

  if (m_widgetsGroup) {
    m_viewSettingTreeModel =
      std::make_unique<ZRegionAnnotationViewSettingTreeModel>(m_regionAnnotationPack->regionAnnotation(),
                                                              m_idToMeshFilters,
                                                              this);
    m_viewSettingTreeWidget = new ZRegionAnnotationViewSettingTreeView(*m_viewSettingTreeModel,
                                                                       m_regionAnnotationPack->regionAnnotation(),
                                                                       m_idToMeshFilters);
    m_widgetsGroup->addChild(*m_viewSettingTreeWidget, 9);

    m_widgetsGroup->emitWidgetsGroupChangedSignal();
  }
}

void Z3DRegionAnnotationFilter::renderPicking(Z3DEye) {}

void Z3DRegionAnnotationFilter::registerPickingObjects() {}

void Z3DRegionAnnotationFilter::deregisterPickingObjects() {}

void Z3DRegionAnnotationFilter::updateNotTransformedBoundBoxImpl()
{
  m_notTransformedBoundBox.setMinCorner(glm::dvec3(m_regionAnnotationPack->boundBox().minCorner));
  m_notTransformedBoundBox.setMaxCorner(glm::dvec3(m_regionAnnotationPack->boundBox().maxCorner));
}

void Z3DRegionAnnotationFilter::showAllRegions()
{
  if (!isVisible()) {
    return;
  }
  for (auto& [id, flt] : m_idToMeshFilters) {
    flt->setVisible(true);
  }
}

void Z3DRegionAnnotationFilter::hideAllRegions()
{
  for (auto& [id, flt] : m_idToMeshFilters) {
    flt->setVisible(false);
  }
}

} // namespace nim
