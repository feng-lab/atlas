#include "z3dgeometryfilter.h"

namespace nim {

Z3DGeometryFilter::Z3DGeometryFilter(Z3DGlobalParameters& globalPara, QObject* parent)
  : Z3DBoundedFilter(globalPara, parent)
  , m_stayOnTop("Stay On Top", false)
  , m_pickingObjectsRegistered(false)
{
  addParameter(m_stayOnTop);

  // The bounded filter defers rebuilding clip planes until process(). Global
  // cuts are not local filter parameters, so a cut alone must schedule it.
  for (auto* cut : {&globalPara.globalXCut, &globalPara.globalYCut, &globalPara.globalZCut}) {
    connect(cut, &ZParameter::valueChanged, this, &Z3DFilter::invalidateResult);
  }
}

} // namespace nim
