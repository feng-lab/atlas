#include "z3dshadergroup.h"
#include "z3dvolumeprojection.h"

#include "zlog.h"

namespace nim {

Z3DShaderGroup::Z3DShaderGroup(Z3DRendererBase& rendererBase)
  : m_base(rendererBase)
{}

void Z3DShaderGroup::init(const QStringList& shaderFiles,
                          const std::string& header,
                          const std::string& geomHeader,
                          const QStringList& normalShaderFiles)
{
  m_shaderFiles = shaderFiles;
  m_header = header;
  m_geomHeader = geomHeader;
  m_normalShaderFiles = normalShaderFiles;
  m_shaders.clear();
}

void Z3DShaderGroup::setHeader(const std::string& header, const std::string& geomHeader)
{
  if (m_header == header && m_geomHeader == geomHeader) {
    return;
  }
  m_header = header;
  m_geomHeader = geomHeader;
  m_shaders.clear();
}

void Z3DShaderGroup::bind()
{
  auto& shader = get();
  shader.bind();
  if (m_base.shaderHookType() == ShaderHookType::DualDepthPeelingPeel) {
    shader.bindTexture("DepthBlenderTex", m_base.shaderHookPara().dualDepthPeelingDepthBlenderTexture);
    shader.bindTexture("FrontBlenderTex", m_base.shaderHookPara().dualDepthPeelingFrontBlenderTexture);
  } else if (m_base.shaderHookType() == ShaderHookType::WeightedBlendedInit) {
    const auto& view = m_base.viewState();
    const auto [a, b] = volumeDepthCoefficients(view.nearClip, view.farClip, view.eyes[MonoEye].isPerspective);
    shader.setUniform("ze_to_zw_b", b);
    shader.setUniform("ze_to_zw_a", a);
    shader.setUniform("weighted_blended_depth_scale", m_base.sceneState().weightedBlendedDepthScale);
  }
}

void Z3DShaderGroup::release()
{
  get().release();
}

Z3DShaderProgram& Z3DShaderGroup::get()
{
  // VAO setup can query attribute locations before the first bind.
  const auto hook = m_base.shaderHookType();
  auto& program = m_shaders[hook];
  if (!program) {
    auto variant = std::make_unique<Z3DShaderProgram>();
    variant->loadFromSourceFile(shaderFiles(hook), m_header, m_geomHeader);
    program = std::move(variant);
  }
  return *program;
}

QStringList Z3DShaderGroup::shaderFiles(ShaderHookType hook) const
{
  CHECK(!m_shaderFiles.empty());
  QStringList files(m_shaderFiles);
  switch (hook) {
    case ShaderHookType::Normal:
      if (!m_normalShaderFiles.empty()) {
        return m_normalShaderFiles;
      }
      files << "common.frag";
      break;
    case ShaderHookType::DualDepthPeelingInit:
      files << "dual_peeling_init.frag";
      break;
    case ShaderHookType::DualDepthPeelingPeel:
      files << "dual_peeling_peel.frag";
      break;
    case ShaderHookType::WeightedAverageInit:
      files << "wavg_init.frag";
      break;
    case ShaderHookType::WeightedBlendedInit:
      files << "wblended_init.frag";
      break;
    default:
      LOG(FATAL) << "Unsupported OpenGL shader hook";
  }
  return files;
}

} // namespace nim
