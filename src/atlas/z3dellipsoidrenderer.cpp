#include "z3dellipsoidrenderer.h"

#include "z3dgl.h"
#include "z3dshaderprogram.h"

#include "zcommandlineflags.h"

#include <limits>
#include <utility>

ABSL_FLAG(uint64_t,
          atlas_ellipsoid_preferred_instance_budget_per_segment,
          1000000,
          "Preferred ellipsoid instance budget for one renderer-owned segment. This is the normal packing target; "
          "backends still enforce maxMonolithicGeometryStreamBytes as a hard safety guard.");

namespace nim {

Z3DEllipsoidRenderer::Z3DEllipsoidRenderer(Z3DRendererBase& rendererBase)
  : Z3DPrimitiveRenderer(rendererBase)
  , m_instanceBudget(std::max<uint64_t>(1, absl::GetFlag(FLAGS_atlas_ellipsoid_preferred_instance_budget_per_segment)))
{
#if !defined(ATLAS_USE_CORE_PROFILE) && defined(ATLAS_SUPPORT_FIXED_PIPELINE)
  setUseDisplayList(true);
#endif
  createResources(m_rendererBase.activeBackend());
}

void Z3DEllipsoidRenderer::setData(std::vector<glm::vec3>* centers,
                                   std::vector<glm::vec3>* axis1,
                                   std::vector<glm::vec3>* axis2,
                                   std::vector<glm::vec3>* axis3,
                                   std::vector<glm::vec4>* specularAndShininessInput)
{
  CHECK(centers && axis1 && axis2 && axis3);
  const size_t count = centers->size();
  CHECK_EQ(axis1->size(), count);
  CHECK_EQ(axis2->size(), count);
  CHECK_EQ(axis3->size(), count);
  m_centers.resize(count);
  m_axis1.resize(count);
  m_axis2.resize(count);
  m_axis3.resize(count);
  for (size_t i = 0; i < count; ++i) {
    m_centers[i] = glm::vec4((*centers)[i], 1.f);
    m_axis1[i] = glm::vec4((*axis1)[i], 0.f);
    m_axis2[i] = glm::vec4((*axis2)[i], 0.f);
    m_axis3[i] = glm::vec4((*axis3)[i], 0.f);
  }
  m_specularAndShininess.clear();
  if (specularAndShininessInput) {
    m_specularAndShininess = *specularAndShininessInput;
  }
#if !defined(ATLAS_USE_CORE_PROFILE) && defined(ATLAS_SUPPORT_FIXED_PIPELINE)
  invalidateOpenglRenderer();
  invalidateOpenglPickingRenderer();
#endif
  m_instances.invalidateGeometry();
  m_transformGen++;
  m_specularGen++;
}

void Z3DEllipsoidRenderer::setDataColors(std::vector<glm::vec4>* ellipsoidColorsInput)
{
  CHECK(ellipsoidColorsInput);
  m_ellipsoidColors = *ellipsoidColorsInput;
#if !defined(ATLAS_USE_CORE_PROFILE) && defined(ATLAS_SUPPORT_FIXED_PIPELINE)
  invalidateOpenglRenderer();
#endif
  m_instances.invalidateAppearance(false);
  m_colorsGen++;
}

void Z3DEllipsoidRenderer::setDataPickingColors(std::vector<glm::vec4>* ellipsoidPickingColorsInput)
{
  m_ellipsoidPickingColors.clear();
  if (ellipsoidPickingColorsInput) {
    m_ellipsoidPickingColors = *ellipsoidPickingColorsInput;
  }
#if !defined(ATLAS_USE_CORE_PROFILE) && defined(ATLAS_SUPPORT_FIXED_PIPELINE)
  invalidateOpenglPickingRenderer();
#endif
  m_instances.invalidateAppearance(true);
  m_pickingColorsGen++;
}

void Z3DEllipsoidRenderer::compile()
{
  if (m_rendererBase.activeBackend() != RenderBackend::OpenGL) {
    return;
  }
  DCHECK(m_ellipsoidShaderGrp != nullptr);
  m_instances.invalidateAppearance(false);
  m_ellipsoidShaderGrp->setHeader(m_rendererBase.generateHeader() + generateHeader());
}

std::string Z3DEllipsoidRenderer::generateHeader()
{
  if (!m_useDynamicMaterial) {
    return {};
  }
  return "#define DYNAMIC_MATERIAL_PROPERTY\n";
}

#if !defined(ATLAS_USE_CORE_PROFILE) && defined(ATLAS_SUPPORT_FIXED_PIPELINE)
void Z3DEllipsoidRenderer::renderUsingOpengl()
{
  if (m_centers.empty()) {
    return;
  }
  appendDefaultColors();

  GLUquadricObj* quadric = gluNewQuadric();
  for (size_t i = 0; i < m_centers.size(); ++i) {
    glMatrixMode(GL_MODELVIEW);
    glPushMatrix();
    glm::mat4 m(m_axis1[i] * sizeScale() * 2.f,
                m_axis2[i] * sizeScale() * 2.f,
                m_axis3[i] * sizeScale() * 2.f,
                coordTransform() * m_centers[i]);
    glMultMatrixf(&m[0][0]);
    // overwrite material property setted by z3drendererbase
    if (m_useDynamicMaterial && !m_specularAndShininess.empty()) {
      glMaterialf(GL_FRONT_AND_BACK, GL_SHININESS, m_specularAndShininess[i].w);
      glMaterialfv(GL_FRONT_AND_BACK, GL_SPECULAR, glm::value_ptr(glm::vec4(m_specularAndShininess[i].xyz(), 1.f)));
    }
    glColor4fv(glm::value_ptr(glm::vec4(m_ellipsoidColors[i].rgb(), m_ellipsoidColors[i].a * opacity())));
    gluSphere(quadric, .5, m_sphereSlicesStacks, m_sphereSlicesStacks);
    glMatrixMode(GL_MODELVIEW);
    glPopMatrix();
  }
  gluDeleteQuadric(quadric);
}

void Z3DEllipsoidRenderer::renderPickingUsingOpengl()
{
  if (m_centers.empty()) {
    return;
  }
  if (m_ellipsoidPickingColors.empty() || m_centers.size() != m_ellipsoidPickingColors.size()) {
    return;
  }
  GLUquadricObj* quadric = gluNewQuadric();
  for (size_t i = 0; i < m_centers.size(); ++i) {
    glMatrixMode(GL_MODELVIEW);
    glPushMatrix();
    glm::mat4 m(m_axis1[i] * sizeScale() * 2.f,
                m_axis2[i] * sizeScale() * 2.f,
                m_axis3[i] * sizeScale() * 2.f,
                coordTransform() * m_centers[i]);
    glMultMatrixf(&m[0][0]);
    glColor4fv(glm::value_ptr(m_ellipsoidPickingColors[i]));
    gluSphere(quadric, 1., 12, 12 /*m_sphereSlicesStacks.get(), m_sphereSlicesStacks.get()*/);
    glMatrixMode(GL_MODELVIEW);
    glPopMatrix();
  }
  gluDeleteQuadric(quadric);
}
#endif

void Z3DEllipsoidRenderer::render(Z3DEye eye)
{
  drawEllipsoids(eye, false);
}

void Z3DEllipsoidRenderer::renderPicking(Z3DEye eye)
{
  drawEllipsoids(eye, true);
}

void Z3DEllipsoidRenderer::drawEllipsoids(Z3DEye eye, bool picking)
{
  if (m_centers.empty() || (picking && m_ellipsoidPickingColors.size() != m_centers.size())) {
    return;
  }
  if (!picking) {
    appendDefaultColors();
  }

  m_ellipsoidShaderGrp->bind();
  auto& shader = m_ellipsoidShaderGrp->get();
  m_rendererBase.setGlobalShaderParameters(shader, eye);
  if (picking) {
    setPickingShaderParameters(shader);
  } else {
    setShaderParameters(shader);
  }

  using Attribute = Z3DInstancedArrays::Attribute;
  const auto& colors = picking ? m_ellipsoidPickingColors : m_ellipsoidColors;
  m_instances.draw(
    picking,
    m_centers.size(),
    m_instanceBudget,
    5,
    kInstanceQuadCorners,
    kInstanceQuadIndices,
    {
      {0, m_axis1  },
      {1, m_axis2  },
      {2, m_axis3  },
      {3, m_centers}
  },
    {{4, colors}, !picking && m_useDynamicMaterial ? Attribute(6, m_specularAndShininess) : Attribute(6)});
  m_ellipsoidShaderGrp->release();
}

void Z3DEllipsoidRenderer::enqueueRenderBatches(Z3DEye eye, RenderBackend backend, bool picking)
{
  if (backend != RenderBackend::Vulkan || m_centers.empty() ||
      (picking && m_ellipsoidPickingColors.size() != m_centers.size())) {
    return;
  }
  appendDefaultColors();
  const auto* renderBackend = m_rendererBase.backend();
  CHECK(renderBackend);
  const size_t budget = std::min({m_instanceBudget,
                                  renderBackend->maxMonolithicGeometryStreamBytes() / sizeof(glm::vec4),
                                  static_cast<size_t>(std::numeric_limits<uint32_t>::max())});
  CHECK_GT(budget, 0u);
  uint32_t ordinal = 0;
  for (size_t start = 0; start < m_centers.size();) {
    const size_t count = std::min(budget, m_centers.size() - start);
    m_rendererBase.appendBatch(buildRenderBatch(eye, picking, start, count, ordinal++));
    start += count;
  }
}

void Z3DEllipsoidRenderer::appendDefaultColors()
{
  if (m_ellipsoidColors.size() < m_centers.size()) {
    m_ellipsoidColors.resize(m_centers.size(), glm::vec4(0.f, 0.f, 0.f, 1.f));
  }
  if (m_useDynamicMaterial && m_specularAndShininess.size() < m_centers.size()) {
    m_specularAndShininess.resize(m_centers.size(), glm::vec4(1.f, 1.f, 1.f, 10.f));
  }
}

EllipsoidPayload Z3DEllipsoidRenderer::buildEllipsoidPayload(size_t instanceStart,
                                                             size_t instanceCount,
                                                             uint32_t streamSegmentOrdinal) const
{
  EllipsoidPayload payload;
  payload.streamKey = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(this));
  payload.streamSegmentOrdinal = streamSegmentOrdinal;
  payload.centers = subspanOrEmpty(m_centers, instanceStart, instanceCount);
  payload.axis1 = subspanOrEmpty(m_axis1, instanceStart, instanceCount);
  payload.axis2 = subspanOrEmpty(m_axis2, instanceStart, instanceCount);
  payload.axis3 = subspanOrEmpty(m_axis3, instanceStart, instanceCount);
  if (m_specularAndShininess.size() >= instanceStart + instanceCount) {
    payload.specularAndShininess = subspanOrEmpty(m_specularAndShininess, instanceStart, instanceCount);
  }
  if (m_ellipsoidColors.size() >= instanceStart + instanceCount) {
    payload.colors = subspanOrEmpty(m_ellipsoidColors, instanceStart, instanceCount);
  }
  if (m_ellipsoidPickingColors.size() >= instanceStart + instanceCount) {
    payload.pickingColors = subspanOrEmpty(m_ellipsoidPickingColors, instanceStart, instanceCount);
  }
  payload.params = m_rendererBase.parameterState();
  payload.paramsCaptured = true;
  payload.wantsLighting = needLighting();
  // Per-stream generation counters
  payload.transformGen = m_transformGen;
  payload.colorsGen = m_colorsGen;
  payload.pickingColorsGen = m_pickingColorsGen;
  payload.specularGen = m_specularGen;
  return payload;
}

RenderBatch Z3DEllipsoidRenderer::buildRenderBatch(Z3DEye eye,
                                                   bool picking,
                                                   size_t instanceStart,
                                                   size_t instanceCount,
                                                   uint32_t streamSegmentOrdinal) const
{
  RenderBatch batch;

  batch.eye = eye;

  const glm::uvec4 viewport = m_rendererBase.frameState().viewport;
  batch.pass.viewport.origin = glm::vec2(static_cast<float>(viewport.x), static_cast<float>(viewport.y));
  batch.pass.viewport.extent = glm::vec2(static_cast<float>(viewport.z), static_cast<float>(viewport.w));
  batch.pass.viewport.minDepth = 0.f;
  batch.pass.viewport.maxDepth = 1.f;

  const auto& surface = m_rendererBase.frameState().activeSurface;
  batch.pass.colorAttachments = surface.colorAttachments;
  batch.pass.depthAttachment = surface.depthAttachment;

  // The strip produces the same two triangles as kInstanceQuadIndices.
  batch.draw.topology = PrimitiveTopology::TriangleStrip;
  batch.draw.vertexCount = kInstanceQuadCorners.size();
  batch.draw.instanceCount = static_cast<uint32_t>(instanceCount);
  auto payload = buildEllipsoidPayload(instanceStart, instanceCount, streamSegmentOrdinal);
  payload.pickingPass = picking;
  payload.useDynamicMaterial = m_useDynamicMaterial && !picking;
  batch.geometry = std::move(payload);
  return batch;
}

void Z3DEllipsoidRenderer::createResources(RenderBackend backend)
{
  if (backend != RenderBackend::OpenGL) {
    return;
  }
  m_ellipsoidShaderGrp = std::make_unique<Z3DShaderGroup>(m_rendererBase);
  QStringList allshaders;
  allshaders << "ellipsoid.vert"
             << "ellipsoid_func.frag"
             << "lighting2.frag";
  m_ellipsoidShaderGrp->init(allshaders, m_rendererBase.generateHeader() + generateHeader());
  CHECK_GL_ERROR

  m_instances.clear();
}

void Z3DEllipsoidRenderer::destroyResources()
{
  m_ellipsoidShaderGrp.reset();
  m_instances.clear();
}

void Z3DEllipsoidRenderer::setUseDynamicMaterial(bool enabled)
{
  if (m_useDynamicMaterial == enabled) {
    return;
  }
  m_useDynamicMaterial = enabled;
#if !defined(ATLAS_USE_CORE_PROFILE) && defined(ATLAS_SUPPORT_FIXED_PIPELINE)
  invalidateOpenglRenderer();
#endif
  compile();
}

} // namespace nim
