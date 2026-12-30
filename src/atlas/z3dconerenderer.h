#pragma once

#include "z3dinstancedarrays.h"

#include "z3dprimitiverenderer.h"
#include "z3drendercommands.h"
#include <memory>
#include <string>

namespace nim {

enum class ConeCapStyle
{
  FlatCaps,
  NoCaps,
  RoundCaps,
  RoundBaseFlatTop,
  FlatBaseRoundTop
};

class Z3DConeRenderer : public Z3DPrimitiveRenderer
{
public:
  enum class FogPolicy
  {
    Scene,
    Disabled
  };
  // default use display list and lighting in opengl mode
  // Round cap style might have bug. It only works when we are dealing with cylinder with slightly different radius.
  explicit Z3DConeRenderer(Z3DRendererBase& rendererBase, FogPolicy fog = FogPolicy::Scene);

  // base radius should be smaller than top radius
  void setData(std::vector<glm::vec4>* baseAndBaseRadius, std::vector<glm::vec4>* axisAndTopRadius);

  void setDataColor(const glm::vec4& color);

  void setDataColors(std::vector<glm::vec4>* coneColors);

  void setDataColors(std::vector<glm::vec4>* coneBaseColors, std::vector<glm::vec4>* coneTopColors);

  void setDataPickingColor(const glm::vec4& color);

  void setDataPickingColors(std::vector<glm::vec4>* conePickingColors = nullptr);

  void setConeCapStyle(ConeCapStyle style);

  void setCylinderSubdivisionAroundZ(int subdivisions);

  void setCylinderSubdivisionAlongZ(int subdivisions);

protected:
  void compile() override;

  [[nodiscard]] std::string generateHeader();

#if !defined(ATLAS_USE_CORE_PROFILE) && defined(ATLAS_SUPPORT_FIXED_PIPELINE)
  void renderUsingOpengl() override;
  void renderPickingUsingOpengl() override;
#endif

  void render(Z3DEye eye) override;

  void renderPicking(Z3DEye eye) override;


  void appendDefaultColors();

  [[nodiscard]] ConePayload
  buildConePayload(size_t instanceStart, size_t instanceCount, uint32_t streamSegmentOrdinal) const;
  [[nodiscard]] RenderBatch buildRenderBatch(Z3DEye eye,
                                             bool picking,
                                             size_t instanceStart,
                                             size_t instanceCount,
                                             uint32_t streamSegmentOrdinal) const;

  void enqueueRenderBatches(Z3DEye eye, RenderBackend backend, bool picking) override;

protected:
  void createResources(RenderBackend backend) override;

  void destroyResources() override;

  std::unique_ptr<Z3DShaderGroup> m_coneShaderGrp;

  ConeCapStyle m_coneCapStyle = ConeCapStyle::FlatCaps;
  int m_cylinderSubdivisionAroundZ = 36;
  int m_cylinderSubdivisionAlongZ = 1;

private:
  void colorsChanged();
  void pickingColorsChanged();
  void drawCones(Z3DEye eye, bool picking);

  const FogPolicy m_fogPolicy;
  const size_t m_instanceBudget;
  std::vector<glm::vec4> m_baseAndBaseRadius;
  std::vector<glm::vec4> m_axisAndTopRadius;
  std::vector<glm::vec4> m_coneBaseColors;
  std::vector<glm::vec4> m_coneTopColors;
  std::vector<glm::vec4> m_conePickingColors;

  bool m_sameColorForBaseAndTop = false;

  bool m_useConeShader2 = true;

  std::optional<glm::vec4> m_constantColor;
  std::optional<glm::vec4> m_constantPickingColor;
  Z3DInstancedArrays m_instances;

  // Generation counters for Vulkan selective restaging
  uint32_t m_baseGen = 0;
  uint32_t m_axisGen = 0;
  uint32_t m_baseColorGen = 0;
  uint32_t m_topColorGen = 0;
  uint32_t m_pickingColorsGen = 0;
};

} // namespace nim
