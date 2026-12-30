#include "z3dconerenderer.h"

#include "z3dgl.h"
#include "z3dgpuinfo.h"
#include "z3dshaderprogram.h"

#include "zcommandlineflags.h"
#include "zvulkanquadgroup.h"

#include <algorithm>
#include <array>
#include <limits>
#include <span>
#include <utility>

ABSL_FLAG(uint64_t,
          atlas_cone_preferred_instance_budget_per_segment,
          1000000,
          "Preferred cone instance budget for one renderer-owned segment. This is the normal packing target; "
          "backends still enforce maxMonolithicGeometryStreamBytes as a hard safety guard.");

namespace nim {

namespace {

// The cone shaders decode one nibble per corner coordinate. Both proxies
// retain their original winding and triangle order for each instance.
constexpr std::array<float, 4> kQuadCorners{0, 1 << 4, 1, (1 << 4) | 1};
constexpr std::array<float, 8> kBoxCorners{0x000, 0x100, 0x110, 0x010, 0x001, 0x101, 0x111, 0x011};
constexpr std::array<uint32_t, 36> kBoxIndices{0, 2, 1, 2, 0, 3, 1, 6, 5, 6, 1, 2, 0, 1, 5, 5, 4, 0,
                                               0, 7, 3, 7, 0, 4, 3, 6, 2, 6, 3, 7, 4, 5, 6, 6, 7, 4};

struct ConeProxy
{
  std::span<const float> corners;
  std::span<const uint32_t> indices;
};

constexpr ConeProxy coneProxy(bool quad)
{
  return quad ? ConeProxy{kQuadCorners, kInstanceQuadIndices} : ConeProxy{kBoxCorners, kBoxIndices};
}

size_t preferredConeBatchSize()
{
  return std::max<uint64_t>(1, absl::GetFlag(FLAGS_atlas_cone_preferred_instance_budget_per_segment));
}

} // namespace

Z3DConeRenderer::Z3DConeRenderer(Z3DRendererBase& rendererBase, FogPolicy fog)
  : Z3DPrimitiveRenderer(rendererBase)
  , m_fogPolicy(fog)
  , m_instanceBudget(preferredConeBatchSize())
{
#if !defined(ATLAS_USE_CORE_PROFILE) && defined(ATLAS_SUPPORT_FIXED_PIPELINE)
  setUseDisplayList(true);
#endif
  createResources(m_rendererBase.activeBackend());
}

void Z3DConeRenderer::setData(std::vector<glm::vec4>* baseAndBaseRadius, std::vector<glm::vec4>* axisAndTopRadius)
{
  CHECK(baseAndBaseRadius);
  CHECK(axisAndTopRadius);
  CHECK_EQ(baseAndBaseRadius->size(), axisAndTopRadius->size());
  m_baseAndBaseRadius = *baseAndBaseRadius;
  m_axisAndTopRadius = *axisAndTopRadius;
#if !defined(ATLAS_USE_CORE_PROFILE) && defined(ATLAS_SUPPORT_FIXED_PIPELINE)
  invalidateOpenglRenderer();
  invalidateOpenglPickingRenderer();
#endif
  m_instances.invalidateGeometry();
  m_baseGen++;
  m_axisGen++;
}

void Z3DConeRenderer::setDataColor(const glm::vec4& color)
{
  m_constantColor = color;
  m_coneBaseColors.clear();
  m_coneTopColors.clear();
  m_sameColorForBaseAndTop = true;
  colorsChanged();
}

void Z3DConeRenderer::setDataColors(std::vector<glm::vec4>* coneColors)
{
  CHECK(coneColors);
  m_constantColor.reset();
  m_coneBaseColors = *coneColors;
  m_coneTopColors.clear();
  m_sameColorForBaseAndTop = true;
  colorsChanged();
}

void Z3DConeRenderer::setDataColors(std::vector<glm::vec4>* coneBaseColors, std::vector<glm::vec4>* coneTopColors)
{
  CHECK(coneBaseColors);
  CHECK(coneTopColors);
  CHECK_EQ(coneBaseColors->size(), coneTopColors->size());
  m_constantColor.reset();
  m_coneBaseColors = *coneBaseColors;
  m_coneTopColors = *coneTopColors;
  m_sameColorForBaseAndTop = false;
  colorsChanged();
}

void Z3DConeRenderer::colorsChanged()
{
#if !defined(ATLAS_USE_CORE_PROFILE) && defined(ATLAS_SUPPORT_FIXED_PIPELINE)
  invalidateOpenglRenderer();
#endif
  m_instances.invalidateAppearance(false);
  m_baseColorGen++;
  m_topColorGen++;
}

void Z3DConeRenderer::setDataPickingColor(const glm::vec4& color)
{
  m_constantPickingColor = color;
  m_conePickingColors.clear();
  pickingColorsChanged();
}

void Z3DConeRenderer::setDataPickingColors(std::vector<glm::vec4>* conePickingColors)
{
  m_constantPickingColor.reset();
  if (conePickingColors) {
    m_conePickingColors = *conePickingColors;
  } else {
    m_conePickingColors.clear();
  }
  pickingColorsChanged();
}

void Z3DConeRenderer::pickingColorsChanged()
{
#if !defined(ATLAS_USE_CORE_PROFILE) && defined(ATLAS_SUPPORT_FIXED_PIPELINE)
  invalidateOpenglPickingRenderer();
#endif
  m_instances.invalidateAppearance(true);
  m_pickingColorsGen++;
}

void Z3DConeRenderer::compile()
{
  if (m_rendererBase.activeBackend() != RenderBackend::OpenGL) {
    return;
  }
  DCHECK(m_coneShaderGrp != nullptr);
  m_coneShaderGrp->setHeader(m_rendererBase.generateHeader() + generateHeader());
}

std::string Z3DConeRenderer::generateHeader()
{
  const char* define = "FLAT_CAPS";
  switch (m_coneCapStyle) {
    case ConeCapStyle::FlatCaps:
      define = "FLAT_CAPS";
      break;
    case ConeCapStyle::NoCaps:
      define = "NO_CAPS";
      break;
    case ConeCapStyle::RoundCaps:
      define = "ROUND_CAPS";
      break;
    case ConeCapStyle::RoundBaseFlatTop:
      define = "ROUND_BASE_CAP_FLAT_TOP_CAP";
      break;
    case ConeCapStyle::FlatBaseRoundTop:
      define = "FLAT_BASE_CAP_ROUND_TOP_CAP";
      break;
  }

  auto header = fmt::format("#define {}\n", define);
  if (m_fogPolicy == FogPolicy::Disabled) {
    header += "#undef USE_LINEAR_FOG\n#undef USE_EXPONENTIAL_FOG\n#undef USE_SQUARED_EXPONENTIAL_FOG\n";
  }
  return header;
}

#if !defined(ATLAS_USE_CORE_PROFILE) && defined(ATLAS_SUPPORT_FIXED_PIPELINE)
void Z3DConeRenderer::renderUsingOpengl()
{
  if (m_baseAndBaseRadius.empty()) {
    return;
  }
  appendDefaultColors();

  GLUquadricObj* quadric = gluNewQuadric();
  for (size_t i = 0; i < m_baseAndBaseRadius.size(); ++i) {
    const auto& color = m_constantColor ? *m_constantColor : m_coneBaseColors[i];
    glColor4fv(glm::value_ptr(glm::vec4(color.rgb(), color.a * opacity())));
    glm::vec3 bottomPos = m_baseAndBaseRadius[i].xyz();
    glm::vec3 topPos = m_axisAndTopRadius[i].xyz();
    topPos += bottomPos;
    // bottomPos *= getCoordTransform();
    bottomPos = glm::applyMatrix(coordTransform(), bottomPos);
    // topPos *= getCoordTransform();
    topPos = glm::applyMatrix(coordTransform(), topPos);

    glMatrixMode(GL_MODELVIEW);
    glPushMatrix();
    glm::vec3 C = topPos - bottomPos;
    float height = glm::length(C);
    glm::vec3 A, B;
    C = glm::normalize(C);
    glm::getOrthogonalVectors(C, A, B);
    glm::mat4 m(glm::vec4(A, 0.f), glm::vec4(B, 0.f), glm::vec4(C, 0.f), glm::vec4(bottomPos, 1.f));
    glMultMatrixf(&m[0][0]);

    gluCylinder(quadric,
                sizeScale() * m_baseAndBaseRadius[i].w,
                sizeScale() * m_axisAndTopRadius[i].w,
                height,
                m_cylinderSubdivisionAroundZ,
                m_cylinderSubdivisionAlongZ);

    if (m_coneCapStyle == ConeCapStyle::RoundCaps || m_coneCapStyle == ConeCapStyle::RoundBaseFlatTop) {
      gluSphere(quadric,
                sizeScale() * m_baseAndBaseRadius[i].w,
                m_cylinderSubdivisionAroundZ,
                m_cylinderSubdivisionAroundZ);
    } else if (m_coneCapStyle == ConeCapStyle::FlatCaps || m_coneCapStyle == ConeCapStyle::FlatBaseRoundTop) {
      gluQuadricOrientation(quadric, GLU_INSIDE);
      gluDisk(quadric, 0.0, sizeScale() * m_baseAndBaseRadius[i].w, m_cylinderSubdivisionAroundZ, 1);
      gluQuadricOrientation(quadric, GLU_OUTSIDE);
    }

    if (m_coneCapStyle == ConeCapStyle::RoundCaps || m_coneCapStyle == ConeCapStyle::FlatBaseRoundTop) {
      glTranslatef(0, 0, height);
      if (!m_sameColorForBaseAndTop) {
        glColor4fv(glm::value_ptr(glm::vec4(m_coneTopColors[i].rgb(), m_coneTopColors[i].a * opacity())));
      }
      gluSphere(quadric,
                sizeScale() * m_axisAndTopRadius[i].w,
                m_cylinderSubdivisionAroundZ,
                m_cylinderSubdivisionAroundZ);
    } else if (m_coneCapStyle == ConeCapStyle::FlatCaps || m_coneCapStyle == ConeCapStyle::RoundBaseFlatTop) {
      glTranslatef(0, 0, height);
      gluDisk(quadric, 0.0, sizeScale() * m_axisAndTopRadius[i].w, m_cylinderSubdivisionAroundZ, 1);
    }

    glMatrixMode(GL_MODELVIEW);
    glPopMatrix();
  }
  gluDeleteQuadric(quadric);
}

void Z3DConeRenderer::renderPickingUsingOpengl()
{
  if (m_baseAndBaseRadius.empty()) {
    return;
  }
  if (!m_constantPickingColor && m_conePickingColors.size() != m_baseAndBaseRadius.size()) {
    return;
  }

  GLUquadricObj* quadric = gluNewQuadric();
  for (size_t i = 0; i < m_baseAndBaseRadius.size(); ++i) {
    glColor4fv(glm::value_ptr(m_constantPickingColor ? *m_constantPickingColor : m_conePickingColors[i]));
    glm::vec3 bottomPos = m_baseAndBaseRadius[i].xyz();
    glm::vec3 topPos = m_axisAndTopRadius[i].xyz();
    topPos += bottomPos;
    // bottomPos *= getCoordTransform();
    bottomPos = glm::applyMatrix(coordTransform(), bottomPos);
    // topPos *= getCoordTransform();
    topPos = glm::applyMatrix(coordTransform(), topPos);

    glMatrixMode(GL_MODELVIEW);
    glPushMatrix();
    glm::vec3 C = topPos - bottomPos;
    float height = glm::length(C);
    glm::vec3 A, B;
    C = glm::normalize(C);
    glm::getOrthogonalVectors(C, A, B);
    glm::mat4 m(glm::vec4(A, 0.f), glm::vec4(B, 0.f), glm::vec4(C, 0.f), glm::vec4(bottomPos, 1.f));
    glMultMatrixf(&m[0][0]);

    gluCylinder(quadric,
                sizeScale() * m_baseAndBaseRadius[i].w,
                sizeScale() * m_axisAndTopRadius[i].w,
                height,
                m_cylinderSubdivisionAroundZ,
                m_cylinderSubdivisionAlongZ);

    if (m_coneCapStyle == ConeCapStyle::RoundCaps || m_coneCapStyle == ConeCapStyle::RoundBaseFlatTop) {
      gluSphere(quadric, sizeScale() * m_baseAndBaseRadius[i].w, 12, 12);
    } else if (m_coneCapStyle == ConeCapStyle::FlatCaps || m_coneCapStyle == ConeCapStyle::FlatBaseRoundTop) {
      gluQuadricOrientation(quadric, GLU_INSIDE);
      gluDisk(quadric, 0.0, sizeScale() * m_baseAndBaseRadius[i].w, 12, 1);
      gluQuadricOrientation(quadric, GLU_OUTSIDE);
    }

    if (m_coneCapStyle == ConeCapStyle::RoundCaps || m_coneCapStyle == ConeCapStyle::FlatBaseRoundTop) {
      glTranslatef(0, 0, height);
      gluSphere(quadric, sizeScale() * m_axisAndTopRadius[i].w, 12, 12);
    } else if (m_coneCapStyle == ConeCapStyle::FlatCaps || m_coneCapStyle == ConeCapStyle::RoundBaseFlatTop) {
      glTranslatef(0, 0, height);
      gluDisk(quadric, 0.0, sizeScale() * m_axisAndTopRadius[i].w, 12, 1);
    }

    glMatrixMode(GL_MODELVIEW);
    glPopMatrix();
  }
  gluDeleteQuadric(quadric);
}
#endif

void Z3DConeRenderer::render(Z3DEye eye)
{
  drawCones(eye, false);
}

void Z3DConeRenderer::renderPicking(Z3DEye eye)
{
  drawCones(eye, true);
}

void Z3DConeRenderer::drawCones(Z3DEye eye, bool picking)
{
  if (m_baseAndBaseRadius.empty() ||
      (picking && !m_constantPickingColor && m_conePickingColors.size() != m_baseAndBaseRadius.size())) {
    return;
  }
  if (!picking) {
    appendDefaultColors();
  }

  m_coneShaderGrp->bind();
  auto& shader = m_coneShaderGrp->get();
  m_rendererBase.setGlobalShaderParameters(shader, eye);
  if (m_useConeShader2) {
    m_rendererBase.setGeometryRayParameters(shader, eye);
  }
  if (picking) {
    setPickingShaderParameters(shader);
  } else {
    setShaderParameters(shader);
  }

  const auto& constant = picking ? m_constantPickingColor : m_constantColor;
  const auto& colors = picking ? m_conePickingColors : m_coneBaseColors;
  using Attribute = Z3DInstancedArrays::Attribute;
  if (constant) {
    glVertexAttrib4fv(3, glm::value_ptr(*constant));
    glVertexAttrib4fv(4, glm::value_ptr(*constant));
  }
  const bool separateTop = !picking && !m_sameColorForBaseAndTop;
  const auto proxy = coneProxy(m_useConeShader2);
  // Match the fixed input locations in both cone vertex shaders.
  m_instances.draw(picking,
                   m_baseAndBaseRadius.size(),
                   m_instanceBudget,
                   2,
                   proxy.corners,
                   proxy.indices,
                   {
                     {0, m_baseAndBaseRadius},
                     {1, m_axisAndTopRadius }
  },
                   {constant ? Attribute(3) : Attribute(3, colors),
                    constant ? Attribute(4) : Attribute(4, separateTop ? m_coneTopColors : colors)});
  m_coneShaderGrp->release();
}

void Z3DConeRenderer::appendDefaultColors()
{
  if (!m_constantColor && m_coneBaseColors.size() < m_baseAndBaseRadius.size()) {
    m_coneBaseColors.resize(m_baseAndBaseRadius.size(), glm::vec4(0.f, 0.f, 0.f, 1.f));
  }
  if (!m_sameColorForBaseAndTop && m_coneTopColors.size() < m_baseAndBaseRadius.size()) {
    m_coneTopColors.resize(m_baseAndBaseRadius.size(), glm::vec4(0.f, 0.f, 0.f, 1.f));
  }
}

void Z3DConeRenderer::enqueueRenderBatches(Z3DEye eye, RenderBackend backend, bool picking)
{
  if (backend != RenderBackend::Vulkan) {
    return;
  }

  if (m_baseAndBaseRadius.empty()) {
    return;
  }

  if (picking && !m_constantPickingColor && m_conePickingColors.size() < m_baseAndBaseRadius.size()) {
    return;
  }

  appendDefaultColors();
  const auto* renderBackend = m_rendererBase.backend();
  CHECK(renderBackend != nullptr) << "Cone segmentation requires an active backend";
  const size_t maxStreamBytes = renderBackend->maxMonolithicGeometryStreamBytes();
  const bool constant = (picking ? m_constantPickingColor : m_constantColor).has_value();
  size_t capacity = maxStreamBytes / sizeof(glm::vec4);
  if (m_useConeShader2) {
    capacity = vulkan::quadSegmentCapacity(maxStreamBytes, constant);
  } else {
    CHECK_GE(maxStreamBytes, sizeof(kBoxIndices));
    if (constant) {
      CHECK_GE(capacity, kBoxCorners.size());
    }
  }
  const size_t budget =
    std::min({m_instanceBudget, capacity, static_cast<size_t>(std::numeric_limits<uint32_t>::max())});
  CHECK_GT(budget, 0u);
  uint32_t ordinal = 0;
  for (size_t start = 0; start < m_baseAndBaseRadius.size();) {
    const size_t count = std::min(budget, m_baseAndBaseRadius.size() - start);
    m_rendererBase.appendBatch(buildRenderBatch(eye, picking, start, count, ordinal++));
    start += count;
  }
}

ConePayload
Z3DConeRenderer::buildConePayload(size_t instanceStart, size_t instanceCount, uint32_t streamSegmentOrdinal) const
{
  ConePayload payload;
  payload.streamKey = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(this));
  payload.streamSegmentOrdinal = streamSegmentOrdinal;
  payload.baseAndRadius = subspanOrEmpty(m_baseAndBaseRadius, instanceStart, instanceCount);
  payload.axisAndTopRadius = subspanOrEmpty(m_axisAndTopRadius, instanceStart, instanceCount);
  if (m_coneBaseColors.size() >= instanceStart + instanceCount) {
    payload.baseColors = subspanOrEmpty(m_coneBaseColors, instanceStart, instanceCount);
  }
  if (m_coneTopColors.size() >= instanceStart + instanceCount) {
    payload.topColors = subspanOrEmpty(m_coneTopColors, instanceStart, instanceCount);
  }
  if (m_conePickingColors.size() >= instanceStart + instanceCount) {
    payload.pickingColors = subspanOrEmpty(m_conePickingColors, instanceStart, instanceCount);
  }
  payload.indices =
    m_useConeShader2 ? std::span<const uint32_t>(vulkan::kQuadGroupIndices) : std::span<const uint32_t>(kBoxIndices);

  switch (m_coneCapStyle) {
    case ConeCapStyle::FlatCaps:
      payload.capStyle = ConePayload::CapStyle::FlatCaps;
      break;
    case ConeCapStyle::NoCaps:
      payload.capStyle = ConePayload::CapStyle::NoCaps;
      break;
    case ConeCapStyle::RoundCaps:
      payload.capStyle = ConePayload::CapStyle::RoundCaps;
      break;
    case ConeCapStyle::RoundBaseFlatTop:
      payload.capStyle = ConePayload::CapStyle::RoundBaseFlatTop;
      break;
    case ConeCapStyle::FlatBaseRoundTop:
      payload.capStyle = ConePayload::CapStyle::FlatBaseRoundTop;
      break;
  }

  payload.subdivisionAround = m_cylinderSubdivisionAroundZ;
  payload.subdivisionAlong = m_cylinderSubdivisionAlongZ;
  payload.sameColorForBaseAndTop = m_sameColorForBaseAndTop;
  payload.useConeShader2 = m_useConeShader2;
  // Per-stream generation counters
  payload.baseGen = m_baseGen;
  payload.axisGen = m_axisGen;
  payload.baseColorGen = m_baseColorGen;
  payload.topColorGen = m_topColorGen;
  payload.pickingColorsGen = m_pickingColorsGen;
  payload.params = m_rendererBase.parameterState();
  payload.paramsCaptured = true;
  payload.wantsLighting = needLighting();
  payload.useSceneFog = m_fogPolicy == FogPolicy::Scene;
  return payload;
}

RenderBatch Z3DConeRenderer::buildRenderBatch(Z3DEye eye,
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
  auto payload = buildConePayload(instanceStart, instanceCount, streamSegmentOrdinal);
  batch.draw.vertexCount = m_useConeShader2 ? vulkan::kQuadGroupVertices : kBoxCorners.size();
  batch.draw.instanceCount =
    m_useConeShader2 ? vulkan::quadGroupCount(instanceCount) : static_cast<uint32_t>(instanceCount);
  batch.draw.indexCount = static_cast<uint32_t>(payload.indices.size());
  payload.pickingPass = picking;
  payload.constantColor = picking ? m_constantPickingColor : m_constantColor;
  // GL parity: carry follow flags so Vulkan respects per-renderer toggles
  payload.followCoordTransform = m_followCoordTransform;
  payload.followSizeScale = m_followSizeScale;
  payload.followOpacity = m_followOpacity;
  batch.geometry = std::move(payload);
  return batch;
}

void Z3DConeRenderer::createResources(RenderBackend backend)
{
  if (backend != RenderBackend::OpenGL) {
    return;
  }
  m_coneShaderGrp = std::make_unique<Z3DShaderGroup>(m_rendererBase);
  QStringList allshaders;
  if (m_useConeShader2) {
    allshaders << "cone_2.vert"
               << "cone_func_2.frag"
               << "lighting2.frag";
  } else {
    allshaders << "cone.vert"
               << "cone_func.frag"
               << "lighting2.frag";
  }
  m_coneShaderGrp->init(allshaders, m_rendererBase.generateHeader() + generateHeader());

  m_instances.clear();
}

void Z3DConeRenderer::destroyResources()
{
  m_coneShaderGrp.reset();
  m_instances.clear();
}

void Z3DConeRenderer::setConeCapStyle(ConeCapStyle style)
{
  if (m_coneCapStyle == style) {
    return;
  }
  m_coneCapStyle = style;
#if !defined(ATLAS_USE_CORE_PROFILE) && defined(ATLAS_SUPPORT_FIXED_PIPELINE)
  invalidateOpenglRenderer();
  invalidateOpenglPickingRenderer();
#endif
  compile();
}

void Z3DConeRenderer::setCylinderSubdivisionAroundZ(int subdivisions)
{
  int clamped = std::max(1, subdivisions);
  if (m_cylinderSubdivisionAroundZ == clamped) {
    return;
  }
  m_cylinderSubdivisionAroundZ = clamped;
#if !defined(ATLAS_USE_CORE_PROFILE) && defined(ATLAS_SUPPORT_FIXED_PIPELINE)
  invalidateOpenglRenderer();
#endif
}

void Z3DConeRenderer::setCylinderSubdivisionAlongZ(int subdivisions)
{
  int clamped = std::max(1, subdivisions);
  if (m_cylinderSubdivisionAlongZ == clamped) {
    return;
  }
  m_cylinderSubdivisionAlongZ = clamped;
#if !defined(ATLAS_USE_CORE_PROFILE) && defined(ATLAS_SUPPORT_FIXED_PIPELINE)
  invalidateOpenglRenderer();
#endif
}

} // namespace nim
