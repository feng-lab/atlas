#pragma once

#include "zswc.h"

namespace nim {

// Port of neuTube `ZSwcResampler` used by skeletonize (`optimalDownsample`).
class ZNeutubeSwcResampler
{
public:
  ZNeutubeSwcResampler();

  void ignoreInterRedundant(bool on)
  {
    m_ignoringInterRedundant = on;
  }

  // Preserve the terminal XYZ when downsampling an isolated extension chain.
  void preserveLeafPositions(bool on)
  {
    m_preserveLeafPositions = on;
  }

  int optimalDownsample(ZSwc& tree) const;

private:
  int suboptimalDownsample(ZSwc& tree) const;

  [[nodiscard]] bool isInterRedundant(const ZSwc::SwcTreeNode& tn, const ZSwc::SwcTreeNode& master) const;

private:
  double m_radiusScale = 1.2;
  double m_distanceScale = 2.0;
  bool m_ignoringInterRedundant = false;
  bool m_preserveLeafPositions = false;
};

} // namespace nim
