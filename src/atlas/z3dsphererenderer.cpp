#include "z3dsphererenderer.h"

#include "z3dgl.h"
#include "z3dgpuinfo.h"
#include "z3dshaderprogram.h"

#include "zcommandlineflags.h"

#include <limits>
#include <utility>

ABSL_FLAG(uint64_t,
          atlas_sphere_preferred_instance_budget_per_segment,
          1000000,
          "Preferred sphere instance budget for one renderer-owned segment. This is the normal packing target; "
          "backends still enforce maxMonolithicGeometryStreamBytes as a hard safety guard.");

namespace nim {

namespace {

const glm::vec4 kDefaultSphereMaterial{1.f, 1.f, 1.f, 10.f};

size_t preferredSphereBatchSize()
{
  return std::max<uint64_t>(1, absl::GetFlag(FLAGS_atlas_sphere_preferred_instance_budget_per_segment));
}

} // namespace

Z3DSphereRenderer::Z3DSphereRenderer(Z3DRendererBase& rendererBase)
  : Z3DPrimitiveRenderer(rendererBase)
  , m_instanceBudget(preferredSphereBatchSize())
{
#if !defined(ATLAS_USE_CORE_PROFILE) && defined(ATLAS_SUPPORT_FIXED_PIPELINE)
  setUseDisplayList(true);
#endif
  createResources(m_rendererBase.activeBackend());
}

void Z3DSphereRenderer::setData(std::vector<glm::vec4>* pointAndRadiusInput,
                                std::vector<glm::vec4>* specularAndShininessInput)
{
  CHECK(pointAndRadiusInput);
  m_pointAndRadius = *pointAndRadiusInput;
  m_specularAndShininess.clear();
  if (specularAndShininessInput) {
    m_specularAndShininess = *specularAndShininessInput;
  }
#if !defined(ATLAS_USE_CORE_PROFILE) && defined(ATLAS_SUPPORT_FIXED_PIPELINE)
  invalidateOpenglRenderer();
  invalidateOpenglPickingRenderer();
#endif
  m_instances.invalidateGeometry();
  m_centersGen++;
  m_specularGen++;
}

void Z3DSphereRenderer::setDataColor(const glm::vec4& color)
{
  m_constantColor = color;
  m_pointColors.clear();
  colorsChanged();
}

void Z3DSphereRenderer::setDataColors(std::vector<glm::vec4>* pointColorsInput)
{
  CHECK(pointColorsInput);
  m_constantColor.reset();
  m_pointColors = *pointColorsInput;
  colorsChanged();
}

void Z3DSphereRenderer::colorsChanged()
{
#if !defined(ATLAS_USE_CORE_PROFILE) && defined(ATLAS_SUPPORT_FIXED_PIPELINE)
  invalidateOpenglRenderer();
#endif
  m_instances.invalidateAppearance(false);
  m_colorsGen++;
}

void Z3DSphereRenderer::setDataPickingColor(const glm::vec4& color)
{
  m_constantPickingColor = color;
  m_pointPickingColors.clear();
  pickingColorsChanged();
}

void Z3DSphereRenderer::setDataPickingColors(std::vector<glm::vec4>* pointPickingColorsInput)
{
  m_constantPickingColor.reset();
  if (pointPickingColorsInput) {
    m_pointPickingColors = *pointPickingColorsInput;
  } else {
    m_pointPickingColors.clear();
  }
  pickingColorsChanged();
}

void Z3DSphereRenderer::pickingColorsChanged()
{
#if !defined(ATLAS_USE_CORE_PROFILE) && defined(ATLAS_SUPPORT_FIXED_PIPELINE)
  invalidateOpenglPickingRenderer();
#endif
  m_instances.invalidateAppearance(true);
  m_pickingColorsGen++;
}

void Z3DSphereRenderer::compile()
{
  if (m_rendererBase.activeBackend() != RenderBackend::OpenGL) {
    return;
  }
  DCHECK(m_sphereShaderGrp != nullptr);
  m_instances.invalidateGeometry();
  m_sphereShaderGrp->setHeader(m_rendererBase.generateHeader() + generateHeader());
}

std::string Z3DSphereRenderer::generateHeader()
{
  if (!m_useDynamicMaterial) {
    return {};
  }
  return "#define DYNAMIC_MATERIAL_PROPERTY\n";
}

#if !defined(ATLAS_USE_CORE_PROFILE) && defined(ATLAS_SUPPORT_FIXED_PIPELINE)
void Z3DSphereRenderer::renderUsingOpengl()
{
  if (m_pointAndRadius.empty()) {
    return;
  }
  appendDefaultColors();

  GLUquadricObj* quadric = gluNewQuadric();
  for (size_t i = 0; i < m_pointAndRadius.size(); ++i) {
    glMatrixMode(GL_MODELVIEW);
    glPushMatrix();
    glm::vec3 loc = glm::applyMatrix(coordTransform(), m_pointAndRadius[i].xyz());
    glTranslatef(loc.x, loc.y, loc.z);
    float diameter = m_pointAndRadius[i].w * sizeScale() * 2;
    glScalef(diameter, diameter, diameter);
    if (m_useDynamicMaterial) {
      const auto& material = m_specularAndShininess.empty() ? kDefaultSphereMaterial : m_specularAndShininess[i];
      glMaterialf(GL_FRONT_AND_BACK, GL_SHININESS, material.w);
      glMaterialfv(GL_FRONT_AND_BACK, GL_SPECULAR, glm::value_ptr(glm::vec4(material.xyz(), 1.f)));
    }
    const auto& color = m_constantColor ? *m_constantColor : m_pointColors[i];
    glColor4fv(glm::value_ptr(glm::vec4(color.rgb(), color.a * opacity())));
    gluSphere(quadric, .5, m_sphereSlicesStacks, m_sphereSlicesStacks);
    glMatrixMode(GL_MODELVIEW);
    glPopMatrix();
  }
  gluDeleteQuadric(quadric);
}

void Z3DSphereRenderer::renderPickingUsingOpengl()
{
  if (m_pointAndRadius.empty()) {
    return;
  }
  if (!m_constantPickingColor && m_pointPickingColors.size() != m_pointAndRadius.size()) {
    return;
  }
  GLUquadricObj* quadric = gluNewQuadric();
  for (size_t i = 0; i < m_pointAndRadius.size(); ++i) {
    glMatrixMode(GL_MODELVIEW);
    glPushMatrix();
    glm::vec3 loc = glm::applyMatrix(coordTransform(), m_pointAndRadius[i].xyz());
    glTranslatef(loc.x, loc.y, loc.z);
    float radius = m_pointAndRadius[i].w * sizeScale();
    glScalef(radius, radius, radius);
    glColor4fv(glm::value_ptr(m_constantPickingColor ? *m_constantPickingColor : m_pointPickingColors[i]));
    gluSphere(quadric, 1., 12, 12 /*m_sphereSlicesStacks.get(), m_sphereSlicesStacks.get()*/);
    glMatrixMode(GL_MODELVIEW);
    glPopMatrix();
  }
  gluDeleteQuadric(quadric);
}
#endif

void Z3DSphereRenderer::render(Z3DEye eye)
{
  drawSpheres(eye, false);
}

void Z3DSphereRenderer::renderPicking(Z3DEye eye)
{
  drawSpheres(eye, true);
}

void Z3DSphereRenderer::drawSpheres(Z3DEye eye, bool picking)
{
  if (m_pointAndRadius.empty() ||
      (picking && !m_constantPickingColor && m_pointPickingColors.size() != m_pointAndRadius.size())) {
    return;
  }
  if (!picking) {
    appendDefaultColors();
  }

  m_sphereShaderGrp->bind();
  auto& shader = m_sphereShaderGrp->get();
  m_rendererBase.setGlobalShaderParameters(shader, eye);
  m_rendererBase.setGeometryRayParameters(shader, eye);
  if (picking) {
    setPickingShaderParameters(shader);
  } else {
    setShaderParameters(shader);
  }

  const auto& constant = picking ? m_constantPickingColor : m_constantColor;
  const auto& colors = picking ? m_pointPickingColors : m_pointColors;
  if (constant) {
    glVertexAttrib4fv(1, glm::value_ptr(*constant));
  }
  const bool material = !picking && m_useDynamicMaterial && !m_specularAndShininess.empty();
  if (!picking && m_useDynamicMaterial && m_specularAndShininess.empty()) {
    // Disabled arrays read the current attribute. Set it on every draw since it belongs to the context.
    glVertexAttrib4fv(3, glm::value_ptr(kDefaultSphereMaterial));
  }
  using Attribute = Z3DInstancedArrays::Attribute;
  m_instances.draw(
    picking,
    m_pointAndRadius.size(),
    m_instanceBudget,
    2,
    kInstanceQuadCorners,
    kInstanceQuadIndices,
    {
      {0, m_pointAndRadius}
  },
    {constant ? Attribute(1) : Attribute(1, colors), material ? Attribute(3, m_specularAndShininess) : Attribute(3)});
  m_sphereShaderGrp->release();
}

SpherePayload
Z3DSphereRenderer::buildSpherePayload(size_t instanceStart, size_t instanceCount, uint32_t streamSegmentOrdinal) const
{
  SpherePayload payload;
  payload.streamKey = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(this));
  payload.streamSegmentOrdinal = streamSegmentOrdinal;
  payload.pointsAndRadius = subspanOrEmpty(m_pointAndRadius, instanceStart, instanceCount);
  if (m_pointColors.size() >= instanceStart + instanceCount) {
    payload.colors = subspanOrEmpty(m_pointColors, instanceStart, instanceCount);
  }
  if (m_pointPickingColors.size() >= instanceStart + instanceCount) {
    payload.pickingColors = subspanOrEmpty(m_pointPickingColors, instanceStart, instanceCount);
  }
  if (m_specularAndShininess.size() >= instanceStart + instanceCount) {
    payload.specularAndShininess = subspanOrEmpty(m_specularAndShininess, instanceStart, instanceCount);
  }
  payload.flags = kInstanceQuadCorners;
  payload.indices = kInstanceQuadIndices;
  payload.useDynamicMaterial = m_useDynamicMaterial && !m_specularAndShininess.empty();
  payload.wantsLighting = needLighting();
  payload.params = m_rendererBase.parameterState();
  if (m_useDynamicMaterial && m_specularAndShininess.empty()) {
    // SWCs use the same material on every sphere, independent of the connector material.
    payload.params.materialSpecular = glm::vec4(kDefaultSphereMaterial.xyz(), 1.f);
    payload.params.materialShininess = kDefaultSphereMaterial.w;
  }
  payload.paramsCaptured = true;
  // Per-stream generation counters
  payload.centersGen = m_centersGen;
  payload.colorsGen = m_colorsGen;
  payload.pickingColorsGen = m_pickingColorsGen;
  payload.specularGen = m_specularGen;
  return payload;
}

RenderBatch Z3DSphereRenderer::buildRenderBatch(Z3DEye eye,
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

  batch.draw.topology = PrimitiveTopology::TriangleList;

  auto payload = buildSpherePayload(instanceStart, instanceCount, streamSegmentOrdinal);
  payload.pickingPass = picking;
  payload.constantColor = picking ? m_constantPickingColor : m_constantColor;
  // GL parity: carry follow flags so Vulkan respects per-renderer toggles
  payload.followCoordTransform = m_followCoordTransform;
  payload.followSizeScale = m_followSizeScale;
  payload.followOpacity = m_followOpacity;
  if (picking) {
    payload.useDynamicMaterial = false;
  }

  batch.draw.vertexCount = kInstanceQuadCorners.size();
  batch.draw.instanceCount = static_cast<uint32_t>(instanceCount);
  batch.draw.indexCount = static_cast<uint32_t>(payload.indices.size());
  batch.geometry = std::move(payload);
  return batch;
}

void Z3DSphereRenderer::enqueueRenderBatches(Z3DEye eye, RenderBackend backend, bool picking)
{
  if (backend != RenderBackend::Vulkan) {
    return;
  }

  if (m_pointAndRadius.empty()) {
    return;
  }

  if (picking && !m_constantPickingColor && m_pointPickingColors.size() != m_pointAndRadius.size()) {
    return;
  }

  appendDefaultColors();
  const auto* renderBackend = m_rendererBase.backend();
  CHECK(renderBackend != nullptr) << "Sphere segmentation requires an active backend";
  const size_t maxStreamBytes = renderBackend->maxMonolithicGeometryStreamBytes();
  CHECK_GE(maxStreamBytes, sizeof(kInstanceQuadCorners));
  CHECK_GE(maxStreamBytes, sizeof(kInstanceQuadIndices));
  if (picking ? m_constantPickingColor : m_constantColor) {
    CHECK_GE(maxStreamBytes, kInstanceQuadCorners.size() * sizeof(glm::vec4));
  }
  const size_t budget = std::min(
    {m_instanceBudget, maxStreamBytes / sizeof(glm::vec4), static_cast<size_t>(std::numeric_limits<uint32_t>::max())});
  CHECK_GT(budget, 0u);
  uint32_t ordinal = 0;
  for (size_t start = 0; start < m_pointAndRadius.size();) {
    const size_t count = std::min(budget, m_pointAndRadius.size() - start);
    m_rendererBase.appendBatch(buildRenderBatch(eye, picking, start, count, ordinal++));
    start += count;
  }
}

void Z3DSphereRenderer::appendDefaultColors()
{
  if (!m_constantColor && m_pointColors.size() < m_pointAndRadius.size()) {
    m_pointColors.resize(m_pointAndRadius.size(), glm::vec4(0.f, 0.f, 0.f, 1.f));
  }
  if (m_useDynamicMaterial && !m_specularAndShininess.empty() &&
      m_specularAndShininess.size() < m_pointAndRadius.size()) {
    m_specularAndShininess.resize(m_pointAndRadius.size(), kDefaultSphereMaterial);
  }
}

void Z3DSphereRenderer::createResources(RenderBackend backend)
{
  if (backend != RenderBackend::OpenGL) {
    return;
  }
  m_sphereShaderGrp = std::make_unique<Z3DShaderGroup>(m_rendererBase);
  QStringList allshaders;
  allshaders << "sphere.vert"
             << "sphere_func.frag"
             << "lighting2.frag";
  m_sphereShaderGrp->init(allshaders, m_rendererBase.generateHeader() + generateHeader());

  m_instances.clear();
}

void Z3DSphereRenderer::destroyResources()
{
  m_sphereShaderGrp.reset();
  m_instances.clear();
}

void Z3DSphereRenderer::setUseDynamicMaterial(bool enabled)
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
