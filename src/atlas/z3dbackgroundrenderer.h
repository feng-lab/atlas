#pragma once

#include "z3dprimitiverenderer.h"
#include "z3drendercommands.h"
#include <memory>
#include <string>

namespace nim {

class Z3DBackgroundRenderer : public Z3DPrimitiveRenderer
{
public:
  explicit Z3DBackgroundRenderer(Z3DRendererBase& rendererBase);

  void setMode(BackgroundMode mode);

  void setFirstColor(const glm::vec4& color)
  {
    m_firstColorValue = color;
  }

  void setSecondColor(const glm::vec4& color)
  {
    m_secondColorValue = color;
  }

  void setGradientOrientation(BackgroundGradientOrientation orientation);

  void compile() override;

  [[nodiscard]] std::string generateHeader();

#if !defined(ATLAS_USE_CORE_PROFILE) && defined(ATLAS_SUPPORT_FIXED_PIPELINE)
  void renderUsingOpengl() override;
  void renderPickingUsingOpengl() override;
#endif

  void render(Z3DEye eye) override;

  void renderPicking(Z3DEye) override;

  [[nodiscard]] BackgroundPayload buildBackgroundPayload() const;
  [[nodiscard]] RenderBatch buildRenderBatch(Z3DEye eye) const;

  void enqueueRenderBatches(Z3DEye eye, RenderBackend backend, bool picking) override;

protected:
  void createResources(RenderBackend backend) override;

  void destroyResources() override;

  std::unique_ptr<Z3DShaderGroup> m_backgroundShaderGrp;

  [[nodiscard]] glm::vec4 gradientPixels() const;

  BackgroundMode m_modeValue = BackgroundMode::Gradient;
  BackgroundGradientOrientation m_orientationValue = BackgroundGradientOrientation::BottomToTop;
  glm::vec4 m_firstColorValue{1.f, 1.f, 1.f, 1.f};
  glm::vec4 m_secondColorValue{0.2f, 0.2f, 0.2f, 1.f};

  std::unique_ptr<Z3DVertexArrayObject> m_VAO;
  std::unique_ptr<Z3DVertexBufferObject> m_VBO;
};

} // namespace nim
