#pragma once

#include "z3dinstancedarrays.h"
#include "z3dprimitiverenderer.h"
#include "z3drendercommands.h"
#include <algorithm>
#include <memory>
#include <string>

namespace nim {

class Z3DEllipsoidRenderer : public Z3DPrimitiveRenderer
{
public:
  // default use display list and lighting for opengl mode
  explicit Z3DEllipsoidRenderer(Z3DRendererBase& rendererBase);

  void setData(std::vector<glm::vec3>* centers,
               std::vector<glm::vec3>* axis1,
               std::vector<glm::vec3>* axis2,
               std::vector<glm::vec3>* axis3,
               std::vector<glm::vec4>* specularAndShininessInput = nullptr);

  void setDataColors(std::vector<glm::vec4>* ellipsoidColorsInput);

  void setDataPickingColors(std::vector<glm::vec4>* ellipsoidPickingColorsInput = nullptr);

  void setUseDynamicMaterial(bool enabled);

#if !defined(ATLAS_USE_CORE_PROFILE) && defined(ATLAS_SUPPORT_FIXED_PIPELINE)
  void setSphereSlicesStacks(int value)
  {
    int clamped = std::max(value, 3);
    if (m_sphereSlicesStacks == clamped) {
      return;
    }
    m_sphereSlicesStacks = clamped;
    invalidateOpenglRenderer();
  }
#endif

protected:
  void compile() override;

  [[nodiscard]] std::string generateHeader();

#if !defined(ATLAS_USE_CORE_PROFILE) && defined(ATLAS_SUPPORT_FIXED_PIPELINE)
  void renderUsingOpengl() override;
  void renderPickingUsingOpengl() override;
#endif

  void render(Z3DEye eye) override;

  void renderPicking(Z3DEye eye) override;

  void enqueueRenderBatches(Z3DEye eye, RenderBackend backend, bool picking) override;

  void appendDefaultColors();

  [[nodiscard]] EllipsoidPayload
  buildEllipsoidPayload(size_t instanceStart, size_t instanceCount, uint32_t streamSegmentOrdinal) const;
  [[nodiscard]] RenderBatch buildRenderBatch(Z3DEye eye,
                                             bool picking,
                                             size_t instanceStart,
                                             size_t instanceCount,
                                             uint32_t streamSegmentOrdinal) const;

protected:
  void createResources(RenderBackend backend) override;

  void destroyResources() override;

  std::unique_ptr<Z3DShaderGroup> m_ellipsoidShaderGrp;

#if !defined(ATLAS_USE_CORE_PROFILE) && defined(ATLAS_SUPPORT_FIXED_PIPELINE)
  int m_sphereSlicesStacks = 36;
#endif

  bool m_useDynamicMaterial = true;

private:
  void drawEllipsoids(Z3DEye eye, bool picking);

  const size_t m_instanceBudget;
  Z3DInstancedArrays m_instances;
  std::vector<glm::vec4> m_axis1;
  std::vector<glm::vec4> m_axis2;
  std::vector<glm::vec4> m_axis3;
  std::vector<glm::vec4> m_centers;

  std::vector<glm::vec4> m_specularAndShininess;
  std::vector<glm::vec4> m_ellipsoidColors;
  std::vector<glm::vec4> m_ellipsoidPickingColors;

  // Generation counters for Vulkan selective restaging
  uint32_t m_transformGen = 0;
  uint32_t m_colorsGen = 0;
  uint32_t m_pickingColorsGen = 0;
  uint32_t m_specularGen = 0;
};

} // namespace nim
