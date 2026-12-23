#include "z3dswcview.h"

#include "z3dcanvas.h"
#include "z3dperspectivebounds.h"

#include <algorithm>

namespace nim {

Z3DSwcView::Z3DSwcView(ZSwcDoc& doc, Z3DRenderingEngine& engine)
  : Z3DFilterView<ZSwcDoc, Z3DSwcFilter>(doc, engine)
{
  docSwcsAdded(m_doc.objs());
  connect(&m_doc, &ZSwcDoc::objAdded, this, &Z3DSwcView::docSwcAdded);
}

double Z3DSwcView::nearestVisibleDepth(const Z3DCamera& camera) const
{
  const Z3DPerspectiveBounds view(camera);
  struct Candidate
  {
    double depth;
    Z3DSwcFilter* filter;
    size_t group;
  };
  std::vector<Candidate> candidates;
  for (const auto& [id, filter] : m_idToFilter) {
    if (filter->isSelected()) {
      return 0.;
    }
    if (!filter->isVisible()) {
      continue;
    }
    if (!filter->supportsTightClipping()) {
      return 0.;
    }
    const auto depths = filter->clippingGroupDepths(view);
    for (size_t i = 0; i < depths.size(); ++i) {
      if (std::isfinite(depths[i])) {
        candidates.push_back({depths[i], filter.get(), i});
      }
    }
  }

  // Refine front to back. Once the closest remaining box cannot improve the
  // bound, no other group can affect the near plane either.
  const auto farther = [](const Candidate& a, const Candidate& b) {
    return a.depth > b.depth;
  };
  std::make_heap(candidates.begin(), candidates.end(), farther);
  double nearest = std::numeric_limits<double>::infinity();
  while (!candidates.empty() && candidates.front().depth < nearest) {
    const auto& candidate = candidates.front();
    nearest = std::min(nearest, candidate.filter->refineClippingGroup(candidate.group));
    std::pop_heap(candidates.begin(), candidates.end(), farther);
    candidates.pop_back();
  }
  return nearest;
}

void Z3DSwcView::docSwcsAdded(const std::vector<size_t>& objs)
{
  try {
    for (auto id : objs) {
      auto viewControl = new Z3DSwcFilter(m_engine.globalParas(), this, id);
      viewControl->setData(m_doc.swcPack(id));
      viewControl->setSelected(m_doc.isObjSelected(id));
      expandBoundBox(viewControl->axisAlignedBoundBox());
      m_idToFilter[id].reset(viewControl);

      connect(viewControl, &Z3DFilter::invalidated, &m_engine.compositor(), &Z3DCompositor::invalidateResult);
      connect(viewControl, &Z3DSwcFilter::boundBoxChanged, this, &Z3DSwcView::updateBoundBox);
      connect(viewControl, &Z3DSwcFilter::objDeselected, this, &Z3DSwcView::onObjDeselectedFromView);
      connect(viewControl, &Z3DSwcFilter::objSelected, this, &Z3DSwcView::onObjSelectedFromView);
      connect(viewControl, &Z3DSwcFilter::objVisibleChanged, this, &Z3DSwcView::onObjVisibleChangedFromView);
      connect(viewControl, &Z3DSwcFilter::renderingError, &m_engine, &Z3DRenderingEngine::renderingError);
      connect(viewControl,
              &Z3DSwcFilter::showSwcNodeContextMenu,
              &m_engine,
              &Z3DRenderingEngine::showSwcNodeContextMenu);
      connect(viewControl,
              &Z3DSwcFilter::request3dSwcAddNeuronNode,
              &m_engine,
              &Z3DRenderingEngine::request3dSwcAddNeuronNode);
      connect(viewControl,
              &Z3DSwcFilter::request3dSwcPlainExtend,
              &m_engine,
              &Z3DRenderingEngine::request3dSwcPlainExtend);
      connect(viewControl,
              &Z3DSwcFilter::request3dSwcConnectToTarget,
              &m_engine,
              &Z3DRenderingEngine::request3dSwcConnectToTarget);
      m_engine.addEventListenerToBack(*viewControl);
    }
    if (!objs.empty()) {
      m_engine.updatePipeline();
      m_engine.updateBoundBox();

      for (auto id : objs) {
        Q_EMIT objViewReady(id);
      }
    }
  }
  catch (const ZException& e) {
    auto errorMsg = fmt::format("Failed to render swc: {}", e.what());
    LOG(ERROR) << errorMsg;
    m_engine.reportRenderingError(errorMsg);
  }
}

void Z3DSwcView::docSwcAdded(size_t id)
{
  try {
    auto viewControl = new Z3DSwcFilter(m_engine.globalParas(), this, id);
    viewControl->setData(m_doc.swcPack(id));
    viewControl->setSelected(m_doc.isObjSelected(id));
    expandBoundBox(viewControl->axisAlignedBoundBox());
    m_idToFilter[id].reset(viewControl);

    connect(viewControl, &Z3DFilter::invalidated, &m_engine.compositor(), &Z3DCompositor::invalidateResult);
    connect(viewControl, &Z3DSwcFilter::boundBoxChanged, this, &Z3DSwcView::updateBoundBox);
    connect(viewControl, &Z3DSwcFilter::objDeselected, this, &Z3DSwcView::onObjDeselectedFromView);
    connect(viewControl, &Z3DSwcFilter::objSelected, this, &Z3DSwcView::onObjSelectedFromView);
    connect(viewControl, &Z3DSwcFilter::objVisibleChanged, this, &Z3DSwcView::onObjVisibleChangedFromView);
    connect(viewControl, &Z3DSwcFilter::renderingError, &m_engine, &Z3DRenderingEngine::renderingError);
    connect(viewControl, &Z3DSwcFilter::showSwcNodeContextMenu, &m_engine, &Z3DRenderingEngine::showSwcNodeContextMenu);
    connect(viewControl,
            &Z3DSwcFilter::request3dSwcAddNeuronNode,
            &m_engine,
            &Z3DRenderingEngine::request3dSwcAddNeuronNode);
    connect(viewControl,
            &Z3DSwcFilter::request3dSwcPlainExtend,
            &m_engine,
            &Z3DRenderingEngine::request3dSwcPlainExtend);
    connect(viewControl,
            &Z3DSwcFilter::request3dSwcConnectToTarget,
            &m_engine,
            &Z3DRenderingEngine::request3dSwcConnectToTarget);
    m_engine.addEventListenerToBack(*viewControl);

    m_engine.updatePipeline();
    m_engine.updateBoundBox();

    Q_EMIT objViewReady(id);
  }
  catch (const ZException& e) {
    auto errorMsg = fmt::format("Failed to render swc: {}", e.what());
    LOG(ERROR) << errorMsg;
    m_engine.reportRenderingError(errorMsg);
  }
}

} // namespace nim
