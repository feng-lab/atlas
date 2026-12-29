#include "z3dlinerenderer.h"

#include "z3dgl.h"
#include "z3dgpuinfo.h"
#include "z3dshaderprogram.h"
#include "z3dtexture.h"
#include "zlog.h"

#include "zcommandlineflags.h"

#include <algorithm>
#include <limits>
#include <utility>

ABSL_FLAG(uint64_t,
          atlas_line_preferred_segment_budget_per_segment,
          1000000,
          "Preferred number of logical line segments per draw, subject to backend buffer limits.");

namespace nim {

namespace {

size_t lineSegmentCount(size_t vertices, bool strip)
{
  return strip && vertices > 0 ? vertices - 1 : vertices / 2;
}

// Wide lines use a quad per segment. Its four vertices share the same
// endpoints. Picking only uses the first endpoint's color.
template<class T>
void splitLineAttribute(const std::vector<T>& source,
                        size_t segments,
                        bool strip,
                        std::vector<T>& first,
                        std::vector<T>* second = nullptr)
{
  CHECK_LE(segments, lineSegmentCount(source.size(), strip));
  first.resize(segments);
  if (second) {
    second->resize(first.size());
  }
  for (size_t i = 0; i < segments; ++i) {
    const size_t src = strip ? i : 2 * i;
    first[i] = source[src];
    if (second) {
      (*second)[i] = source[src + 1];
    }
  }
}

} // namespace

Z3DLineRenderer::Z3DLineRenderer(Z3DRendererBase& rendererBase)
  : Z3DPrimitiveRenderer(rendererBase)
  , m_segmentBudget(std::max<uint64_t>(1, absl::GetFlag(FLAGS_atlas_line_preferred_segment_budget_per_segment)))
{
  updateLineWidth();
#if !defined(ATLAS_USE_CORE_PROFILE) && defined(ATLAS_SUPPORT_FIXED_PIPELINE)
  setUseDisplayList(true);
#endif
  createResources(m_rendererBase.activeBackend());
}

void Z3DLineRenderer::createResources(RenderBackend backend)
{
  if (backend != RenderBackend::OpenGL) {
    return;
  }
  m_lineShaderGrp = std::make_unique<Z3DShaderGroup>(m_rendererBase);
  m_smoothLineShaderGrp = std::make_unique<Z3DShaderGroup>(m_rendererBase);
  m_smoothLineShaderGrp1 = std::make_unique<Z3DShaderGroup>(m_rendererBase);

  QStringList allshaders;
  allshaders << "line.vert"
             << "line_func.frag";
  QStringList normalShaders;
  normalShaders << "line.vert"
                << "line.frag";
  m_lineShaderGrp->init(allshaders, m_rendererBase.generateHeader() + generateHeader(), "", normalShaders);

  if (m_useGeomLineShader) {
    allshaders.clear();
    allshaders << "wideline.vert"
               << "wideline.geom"
               << "wideline_func.frag";
    m_smoothLineShaderGrp->init(allshaders,
                               m_rendererBase.generateHeader() + generateHeader(),
                               m_rendererBase.generateGeomHeader() + generateHeader());
  } else {
    allshaders.clear();
    allshaders << "wideline1.vert"
               << "wideline_func1.frag";
    m_smoothLineShaderGrp1->init(allshaders, m_rendererBase.generateHeader() + generateHeader());
  }

  m_VAO = std::make_unique<Z3DVertexArrayObject>(1);
  m_pickingVAO = std::make_unique<Z3DVertexArrayObject>(1);
  m_VBOs = std::make_unique<Z3DVertexBufferObject>(2);
  m_pickingVBOs = std::make_unique<Z3DVertexBufferObject>(2);
  m_instances.clear();

  m_dataChanged = true;
  m_pickingDataChanged = true;
}

void Z3DLineRenderer::destroyResources()
{
  m_lineShaderGrp.reset();
  m_smoothLineShaderGrp.reset();
  m_smoothLineShaderGrp1.reset();
  m_VAO.reset();
  m_pickingVAO.reset();
  m_VBOs.reset();
  m_pickingVBOs.reset();
  m_instances.clear();
}

void Z3DLineRenderer::setUseSmoothLine(bool enabled)
{
  if (m_useSmoothLine == enabled) {
    return;
  }
  m_useSmoothLine = enabled;
  refreshSmoothLinePayloads();
  m_dataChanged = true;
  m_pickingDataChanged = true;
}

void Z3DLineRenderer::setData(std::span<const glm::vec3> lines)
{
  std::vector<glm::vec3> copy(lines.begin(), lines.end());
  setData(std::move(copy));
}

void Z3DLineRenderer::setData(std::vector<glm::vec3> lines)
{
  m_linePositions = std::move(lines);

  // Removing endpoints truncates their colors and picking IDs. A later edit
  // can restore the old vertex count before Vulkan sees the smaller stream.
  const auto oldColors = m_lineColors.size();
  const auto oldPicking = m_linePickingColors.size();
  ensureLineColorStorage();
  syncPickingColorCount();
  if (oldColors != m_lineColors.size()) {
    ++m_colorsGen;
    ++m_smoothC0Gen;
    ++m_smoothC1Gen;
  }
  if (oldPicking != m_linePickingColors.size()) {
    ++m_pickingColorsGen;
    ++m_smoothPickGen;
  }
  refreshSmoothLinePayloads();

#if !defined(ATLAS_USE_CORE_PROFILE) && defined(ATLAS_SUPPORT_FIXED_PIPELINE)
  invalidateOpenglRenderer();
  invalidateOpenglPickingRenderer();
#endif
  m_dataChanged = true;
  m_pickingDataChanged = true;
  m_positionsGen++;
  m_smoothGen++;
  m_indicesGen++;
  m_smoothP0Gen++;
  m_smoothP1Gen++;
}

void Z3DLineRenderer::setDataColors(std::span<const glm::vec4> lineColorsInput)
{
  std::vector<glm::vec4> copy(lineColorsInput.begin(), lineColorsInput.end());
  setDataColors(std::move(copy));
}

void Z3DLineRenderer::setDataColors(std::vector<glm::vec4> lineColorsInput)
{
  if (m_useTextureColor) {
    m_useTextureColor = false;
    compile();
  }

  m_lineColors = std::move(lineColorsInput);
  m_hasExplicitColors = !m_lineColors.empty();

  ensureLineColorStorage();
  const size_t segments = m_hasExplicitColors ? m_smoothLineP0s.size() : 0;
  splitLineAttribute(m_lineColors, segments, m_isLineStrip, m_smoothLineP0Colors, &m_smoothLineP1Colors);

#if !defined(ATLAS_USE_CORE_PROFILE) && defined(ATLAS_SUPPORT_FIXED_PIPELINE)
  invalidateOpenglRenderer();
#endif
  m_dataChanged = true;
  // Bump for Vulkan caches
  m_smoothGen++;
  m_instances.invalidateAppearance(false);
  m_colorsGen++;
  m_smoothC0Gen++;
  m_smoothC1Gen++;
}

void Z3DLineRenderer::setTexture(Z3DTexture* tex)
{
  if (m_useSmoothLine) {
    if (!m_useTextureColor) {
      m_useTextureColor = true;
      compile();
      m_dataChanged = true;
    }
    m_texture = tex;
    CHECK(m_texture->textureTarget() == GL_TEXTURE_1D);
  }
}

void Z3DLineRenderer::setDataPickingColors(std::span<const glm::vec4> linePickingColorsInput)
{
  std::vector<glm::vec4> copy(linePickingColorsInput.begin(), linePickingColorsInput.end());
  setDataPickingColors(std::move(copy));
}

void Z3DLineRenderer::setDataPickingColors(std::vector<glm::vec4> linePickingColorsInput)
{
  m_linePickingColors = std::move(linePickingColorsInput);
  syncPickingColorCount();
  const size_t segments = m_linePickingColors.empty() ? 0 : m_smoothLineP0s.size();
  splitLineAttribute(m_linePickingColors, segments, m_isLineStrip, m_smoothLinePickingColors);

#if !defined(ATLAS_USE_CORE_PROFILE) && defined(ATLAS_SUPPORT_FIXED_PIPELINE)
  invalidateOpenglPickingRenderer();
#endif
  m_pickingDataChanged = true;
  // Bump for Vulkan caches
  m_smoothGen++;
  m_instances.invalidateAppearance(true);
  m_pickingColorsGen++;
  m_smoothPickGen++;
}

void Z3DLineRenderer::clearPickingColors()
{
  setDataPickingColors(std::vector<glm::vec4>{});
}

void Z3DLineRenderer::setRoundCap(bool v)
{
  m_roundCap = v;
  if (m_roundCap) {
    m_screenAligned = false;
  }
  compile();
}

void Z3DLineRenderer::setScreenAlign(bool v)
{
  m_screenAligned = v;
  if (m_screenAligned) {
    m_roundCap = false;
  }
  compile();
}

void Z3DLineRenderer::compile()
{
  if (m_rendererBase.activeBackend() != RenderBackend::OpenGL) {
    return;
  }
  m_instances.invalidateAppearance(false);
  m_instances.invalidateAppearance(true);
  DCHECK(m_lineShaderGrp != nullptr);
  m_lineShaderGrp->setHeader(m_rendererBase.generateHeader() + generateHeader());
  if (m_useGeomLineShader) {
    DCHECK(m_smoothLineShaderGrp != nullptr);
    m_smoothLineShaderGrp->setHeader(m_rendererBase.generateHeader() + generateHeader(),
                                     m_rendererBase.generateGeomHeader() + generateHeader());
  } else {
    DCHECK(m_smoothLineShaderGrp1 != nullptr);
    m_smoothLineShaderGrp1->setHeader(m_rendererBase.generateHeader() + generateHeader());
  }
}

std::string Z3DLineRenderer::generateHeader()
{
  std::string header;
  if (m_useTextureColor) {
    header += "#define USE_1DTEXTURE\n";
  }
  if (m_screenAligned) {
    header += "#define LINE_SCREEN_ALIGNED\n";
  }
  if (m_roundCap) {
    header += "#define ROUND_CAP\n";
  }

  // line_func.frag / wideline_func*.frag always output fragDepth = gl_FragCoord.z.
  // Avoid redundant gl_FragDepth writes so the driver can keep early depth/stencil optimizations.
  header += "#define ATLAS_DISABLE_FRAG_DEPTH_WRITE\n";
  return header;
}

float Z3DLineRenderer::lineWidth() const
{
  if (m_followSizeScale) {
    if (m_useSmoothLine) {
      return std::max(1.f, m_lineWidth * m_rendererBase.parameterState().sizeScale);
    } else {
      return std::min(Z3DGpuInfo::instance().maxAliasedLineWidth(),
                      std::max(m_rendererBase.parameterState().sizeScale * m_lineWidth, Z3DGpuInfo::instance().minAliasedLineWidth()));
    }
  } else {
    if (m_useSmoothLine) {
      return m_lineWidth;
    } else {
      return std::min(Z3DGpuInfo::instance().maxAliasedLineWidth(),
                      std::max(m_lineWidth, Z3DGpuInfo::instance().minAliasedLineWidth()));
    }
  }
}

void Z3DLineRenderer::ensureLineColorStorage()
{
  if (m_linePositions.empty()) {
    // Geometry has not been provided yet; keep explicit colors intact until we know the vertex count.
    return;
  }

  if (m_hasExplicitColors) {
    if (m_lineColors.size() > m_linePositions.size()) {
      m_lineColors.resize(m_linePositions.size());
    } else if (m_lineColors.size() < m_linePositions.size()) {
      m_lineColors.resize(m_linePositions.size(), glm::vec4(0.f, 0.f, 0.f, 1.f));
    }
  } else if (m_lineColors.size() != m_linePositions.size()) {
    m_lineColors.assign(m_linePositions.size(), glm::vec4(0.f, 0.f, 0.f, 1.f));
  }
}

void Z3DLineRenderer::syncPickingColorCount()
{
  if (m_linePickingColors.empty()) {
    return;
  }

  if (m_linePositions.empty()) {
    // Delay adjustment until geometry is available so we preserve explicit picking colors.
    return;
  }

  if (m_linePickingColors.size() > m_linePositions.size()) {
    m_linePickingColors.resize(m_linePositions.size());
  } else if (m_linePickingColors.size() < m_linePositions.size()) {
    m_linePickingColors.resize(m_linePositions.size(), glm::vec4(0.f));
  }
}

void Z3DLineRenderer::refreshSmoothLinePayloads()
{
  if (m_useGeomLineShader) {
    return;
  }

  const size_t segments = m_useSmoothLine ? lineSegmentCount(m_linePositions.size(), m_isLineStrip) : 0;
  splitLineAttribute(m_linePositions, segments, m_isLineStrip, m_smoothLineP0s, &m_smoothLineP1s);
  splitLineAttribute(m_lineColors,
                     m_hasExplicitColors ? segments : 0,
                     m_isLineStrip,
                     m_smoothLineP0Colors,
                     &m_smoothLineP1Colors);
  splitLineAttribute(m_linePickingColors,
                     m_linePickingColors.empty() ? 0 : segments,
                     m_isLineStrip,
                     m_smoothLinePickingColors);

  m_instances.invalidateGeometry();
}

std::vector<glm::vec4>& Z3DLineRenderer::lineColors()
{
  ensureLineColorStorage();
  return m_lineColors;
}

void Z3DLineRenderer::buildWideLineGeometry(std::vector<LineWideVertex>& outVertices,
                                            std::vector<uint32_t>& outIndices) const
{
  outVertices.clear();
  outIndices.clear();

  if (!m_useSmoothLine) {
    return;
  }

  // Only callers requesting an explicit triangle list need expanded vertices.
  const size_t count = m_smoothLineP0s.size();
  CHECK_LE(count, std::numeric_limits<uint32_t>::max() / kInstanceQuadCorners.size());
  outVertices.reserve(count * kInstanceQuadCorners.size());
  outIndices.reserve(count * kInstanceQuadIndices.size());
  for (size_t i = 0; i < count; ++i) {
    const auto first = static_cast<uint32_t>(outVertices.size());
    const auto c0 = m_smoothLineP0Colors.empty() ? glm::vec4(0.f, 0.f, 0.f, 1.f) : m_smoothLineP0Colors[i];
    const auto c1 = m_smoothLineP1Colors.empty() ? c0 : m_smoothLineP1Colors[i];
    for (float corner : kInstanceQuadCorners) {
      outVertices.push_back({m_smoothLineP0s[i], m_smoothLineP1s[i], c0, c1, corner});
    }
    for (uint32_t index : kInstanceQuadIndices) {
      outIndices.push_back(first + index);
    }
  }
}

LinePayload Z3DLineRenderer::buildLinePayload(bool picking,
                                              size_t segmentStart,
                                              size_t segmentCount,
                                              uint32_t streamSegmentOrdinal) const
{
  LinePayload payload;
  payload.streamKey = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(this));
  payload.streamSegmentOrdinal = streamSegmentOrdinal;
  if (m_useSmoothLine) {
    payload.smoothP0Positions = subspanOrEmpty(m_smoothLineP0s, segmentStart, segmentCount);
    payload.smoothP1Positions = subspanOrEmpty(m_smoothLineP1s, segmentStart, segmentCount);
    if (!m_smoothLineP0Colors.empty()) {
      payload.smoothP0Colors = subspanOrEmpty(m_smoothLineP0Colors, segmentStart, segmentCount);
      payload.smoothP1Colors = subspanOrEmpty(m_smoothLineP1Colors, segmentStart, segmentCount);
    }
    if (!m_smoothLinePickingColors.empty()) {
      payload.smoothPickingColors = subspanOrEmpty(m_smoothLinePickingColors, segmentStart, segmentCount);
    }
    payload.smoothFlags = kInstanceQuadCorners;
    payload.smoothIndices = kInstanceQuadIndices;
  } else {
    const size_t first = m_isLineStrip ? segmentStart : 2 * segmentStart;
    const size_t count = m_isLineStrip ? segmentCount + 1 : 2 * segmentCount;
    payload.positions = subspanOrEmpty(m_linePositions, first, count);
    payload.colors = subspanOrEmpty(m_lineColors, first, count);
    if (!m_linePickingColors.empty()) {
      payload.pickingColors = subspanOrEmpty(m_linePickingColors, first, count);
    }
  }
  // Apply an incomplete width array consistently regardless of batch boundaries.
  if (m_lineWidthArray.size() >= lineSegmentCount(m_linePositions.size(), m_isLineStrip)) {
    payload.perSegmentWidths = subspanOrEmpty(m_lineWidthArray, segmentStart, segmentCount);
  }
  payload.params = m_rendererBase.parameterState();
  payload.paramsCaptured = true;
  payload.useSmoothLine = m_useSmoothLine;
  payload.useTextureColor = m_useTextureColor;
  payload.screenAligned = m_screenAligned;
  payload.roundCap = m_roundCap;
  payload.isLineStrip = m_isLineStrip;
  payload.followSupersampling = m_followSupersampling;
  payload.srcLineWidth = m_srcLineWidth;
  payload.resolvedLineWidth = m_lineWidth;
  payload.pickingPass = picking;
  // GL parity: carry follow flags so Vulkan respects per-renderer toggles
  payload.followCoordTransform = m_followCoordTransform;
  payload.followSizeScale = m_followSizeScale;
  payload.followOpacity = m_followOpacity;

  // Per-stream generation counters
  payload.positionsGen = m_positionsGen;
  payload.smoothGen = m_smoothGen;
  payload.indicesGen = m_indicesGen;
  payload.colorsGen = m_colorsGen;
  payload.pickingColorsGen = m_pickingColorsGen;
  payload.smoothP0PositionsGen = m_smoothP0Gen;
  payload.smoothP1PositionsGen = m_smoothP1Gen;
  payload.smoothP0ColorsGen = m_smoothC0Gen;
  payload.smoothP1ColorsGen = m_smoothC1Gen;
  payload.smoothPickingColorsGen = m_smoothPickGen;

  return payload;
}

RenderBatch Z3DLineRenderer::buildRenderBatch(Z3DEye eye,
                                              bool picking,
                                              size_t segmentStart,
                                              size_t segmentCount,
                                              uint32_t streamSegmentOrdinal) const
{
  RenderBatch batch;

  batch.eye = eye;

  auto payload = buildLinePayload(picking, segmentStart, segmentCount, streamSegmentOrdinal);
  if (m_useSmoothLine) {
    batch.draw.topology = PrimitiveTopology::TriangleList;
    batch.draw.vertexCount = kInstanceQuadCorners.size();
    batch.draw.indexCount = kInstanceQuadIndices.size();
    batch.draw.instanceCount = static_cast<uint32_t>(segmentCount);
  } else {
    batch.draw.topology = m_isLineStrip ? PrimitiveTopology::LineStrip : PrimitiveTopology::LineList;
    batch.draw.vertexCount = static_cast<uint32_t>(payload.positions.size());
  }
  batch.geometry = std::move(payload);

  return batch;
}

#if !defined(ATLAS_USE_CORE_PROFILE) && defined(ATLAS_SUPPORT_FIXED_PIPELINE)
void Z3DLineRenderer::renderUsingOpengl()
{
  if (m_linePositions.empty()) {
    return;
  }

  auto& colors = lineColors();

  if (!colors.empty() && colors[0].a != opacity()) {
    for (auto& color : colors) {
      color.a = opacity();
    }
  }

  glLineWidth(lineWidth());
  glPointSize(lineWidth());

  glMatrixMode(GL_MODELVIEW);
  glPushMatrix();
  // glScalef(getCoordTransform().x, getCoordTransform().y, getCoordTransform().z);
  glMultMatrixf(&coordTransform()[0][0]); // not sure, todo check

  GLuint bufObjects[2];
  glGenBuffers(2, bufObjects);

  glEnableClientState(GL_VERTEX_ARRAY);
  glBindBuffer(GL_ARRAY_BUFFER, bufObjects[0]);
  glBufferData(GL_ARRAY_BUFFER, m_linePositions.size() * 3 * sizeof(GLfloat), m_linePositions.data(), GL_STATIC_DRAW);
  glVertexPointer(3, GL_FLOAT, 0, 0);

  glEnableClientState(GL_COLOR_ARRAY);
  glBindBuffer(GL_ARRAY_BUFFER, bufObjects[1]);
  glBufferData(GL_ARRAY_BUFFER, colors.size() * 4 * sizeof(GLfloat), colors.data(), GL_STATIC_DRAW);
  glColorPointer(4, GL_FLOAT, 0, 0);

  glDrawArrays(GL_LINES, 0, static_cast<GLsizei>(m_linePositions.size()));
  glDrawArrays(GL_POINTS, 0, static_cast<GLsizei>(m_linePositions.size()));

  glBindBuffer(GL_ARRAY_BUFFER, 0);
  glDeleteBuffers(2, bufObjects);
  glDisableClientState(GL_VERTEX_ARRAY);
  glDisableClientState(GL_COLOR_ARRAY);

  glMatrixMode(GL_MODELVIEW);
  glPopMatrix();

  glLineWidth(1.0);
  glPointSize(1.0);
}

void Z3DLineRenderer::renderPickingUsingOpengl()
{
  if (m_linePositions.empty()) {
    return;
  }

  if (m_linePickingColors.empty() || m_linePickingColors.size() != m_linePositions.size()) {
    return;
  }

  glLineWidth(lineWidth());
  glPointSize(lineWidth());

  glMatrixMode(GL_MODELVIEW);
  glPushMatrix();
  // glScalef(getCoordTransform().x, getCoordTransform().y, getCoordTransform().z);
  glMultMatrixf(&coordTransform()[0][0]); // not sure, todo check

  GLuint bufObjects[2];
  glGenBuffers(2, bufObjects);

  glEnableClientState(GL_VERTEX_ARRAY);
  glBindBuffer(GL_ARRAY_BUFFER, bufObjects[0]);
  glBufferData(GL_ARRAY_BUFFER, m_linePositions.size() * 3 * sizeof(GLfloat), m_linePositions.data(), GL_STATIC_DRAW);
  glVertexPointer(3, GL_FLOAT, 0, 0);

  glEnableClientState(GL_COLOR_ARRAY);
  glBindBuffer(GL_ARRAY_BUFFER, bufObjects[1]);
  glBufferData(GL_ARRAY_BUFFER,
               m_linePickingColors.size() * 4 * sizeof(GLfloat),
               m_linePickingColors.data(),
               GL_STATIC_DRAW);
  glColorPointer(4, GL_FLOAT, 0, 0);

  glDrawArrays(GL_LINES, 0, static_cast<GLsizei>(m_linePositions.size()));
  glDrawArrays(GL_POINTS, 0, static_cast<GLsizei>(m_linePositions.size()));

  glBindBuffer(GL_ARRAY_BUFFER, 0);
  glDeleteBuffers(2, bufObjects);
  glDisableClientState(GL_VERTEX_ARRAY);
  glDisableClientState(GL_COLOR_ARRAY);

  glMatrixMode(GL_MODELVIEW);
  glPopMatrix();

  glLineWidth(1.0);
  glPointSize(1.0);
}
#endif

void Z3DLineRenderer::render(Z3DEye eye)
{
  if (m_linePositions.empty()) {
    return;
  }

  updateLineWidth();

  if (!m_useGeomLineShader && m_useSmoothLine) {
    renderSmooth(eye, false);
    return;
  }

  auto& colors = lineColors();

  if (!m_useSmoothLine) {
    glLineWidth(lineWidth());
    glPointSize(lineWidth());
  }

  currentShaderGrp().bind();
  Z3DShaderProgram& shader = currentShaderGrp().get();
  m_rendererBase.setGlobalShaderParameters(shader, eye);
  setShaderParameters(shader);
  shader.setLineWidthUniform(m_lineWidth);
  if (m_useTextureColor) {
    shader.bindTexture("texture", m_texture);
  }

  if (m_useVAO) {
    if (m_dataChanged) {
      m_VAO->bind();
      auto attr_vertex = shader.vertexAttributeLocation();

      glEnableVertexAttribArray(attr_vertex);
      m_VBOs->bind(GL_ARRAY_BUFFER, 0);
      glBufferData(GL_ARRAY_BUFFER, m_linePositions.size() * 3 * sizeof(GLfloat), m_linePositions.data(), GL_STATIC_DRAW);
      glVertexAttribPointer(attr_vertex, 3, GL_FLOAT, GL_FALSE, 0, nullptr);

      if (!m_useTextureColor) {
        auto attr_color = shader.colorAttributeLocation();
        glEnableVertexAttribArray(attr_color);
        m_VBOs->bind(GL_ARRAY_BUFFER, 1);
        glBufferData(GL_ARRAY_BUFFER, colors.size() * 4 * sizeof(GLfloat), colors.data(), GL_STATIC_DRAW);
        glVertexAttribPointer(attr_color, 4, GL_FLOAT, GL_FALSE, 0, nullptr);
      }

      glBindBuffer(GL_ARRAY_BUFFER, 0);
      m_VAO->release();

      m_dataChanged = false;
    }

    m_VAO->bind();
    if (!m_lineWidthArray.empty()) {
      for (size_t i = 0; i < m_lineWidthArray.size(); ++i) {
        if (!m_useSmoothLine) {
          glLineWidth(m_lineWidthArray[i]);
        }
        if (m_isLineStrip) {
          glDrawArrays(GL_LINE_STRIP, i * 2, 2);
        } else {
          glDrawArrays(GL_LINES, i * 2, 2);
        }
      }
    } else {
      if (m_isLineStrip) {
        glDrawArrays(GL_LINE_STRIP, 0, static_cast<GLsizei>(m_linePositions.size()));
      } else {
        glDrawArrays(GL_LINES, 0, static_cast<GLsizei>(m_linePositions.size()));
      }
    }

#ifndef _FLYEM_
    if (!m_useSmoothLine) {
      glDrawArrays(GL_POINTS, 0, static_cast<GLsizei>(m_linePositions.size()));
    }
#endif
    m_VAO->release();

  } else {
    auto attr_vertex = shader.vertexAttributeLocation();
    glEnableVertexAttribArray(attr_vertex);
    m_VBOs->bind(GL_ARRAY_BUFFER, 0);
    if (m_dataChanged) {
      glBufferData(GL_ARRAY_BUFFER, m_linePositions.size() * 3 * sizeof(GLfloat), m_linePositions.data(), GL_STATIC_DRAW);
    }
    glVertexAttribPointer(attr_vertex, 3, GL_FLOAT, GL_FALSE, 0, nullptr);

    GLint attr_color = -1;
    if (!m_useTextureColor) {
      attr_color = shader.colorAttributeLocation();
      glEnableVertexAttribArray(attr_color);
      m_VBOs->bind(GL_ARRAY_BUFFER, 1);
      if (m_dataChanged) {
        glBufferData(GL_ARRAY_BUFFER, colors.size() * 4 * sizeof(GLfloat), colors.data(), GL_STATIC_DRAW);
      }
      glVertexAttribPointer(attr_color, 4, GL_FLOAT, GL_FALSE, 0, nullptr);
    }

    if (!m_lineWidthArray.empty()) {
      for (size_t i = 0; i < m_lineWidthArray.size(); ++i) {
        if (!m_useSmoothLine) {
          glLineWidth(m_lineWidthArray[i]);
        }
        if (m_isLineStrip) {
          glDrawArrays(GL_LINE_STRIP, i * 2, 2);
        } else {
          glDrawArrays(GL_LINES, i * 2, 2);
        }
      }
    } else {
      if (m_isLineStrip) {
        glDrawArrays(GL_LINE_STRIP, 0, static_cast<GLsizei>(m_linePositions.size()));
      } else {
        glDrawArrays(GL_LINES, 0, static_cast<GLsizei>(m_linePositions.size()));
      }
    }

#ifndef _FLYEM_
    if (!m_useSmoothLine) {
      glDrawArrays(GL_POINTS, 0, static_cast<GLsizei>(m_linePositions.size()));
    }
#endif

    glBindBuffer(GL_ARRAY_BUFFER, 0);
    if (!m_useTextureColor) {
      glDisableVertexAttribArray(attr_color);
    }
    glDisableVertexAttribArray(attr_vertex);

    m_dataChanged = false;
  }

  glLineWidth(1.0);
  glPointSize(1.0);

  currentShaderGrp().release();
}

void Z3DLineRenderer::renderPicking(Z3DEye eye)
{
  if (m_linePositions.empty()) {
    return;
  }

  if (m_linePickingColors.empty() || m_linePickingColors.size() != m_linePositions.size()) {
    return;
  }

  if (!m_useGeomLineShader && m_useSmoothLine) {
    renderSmooth(eye, true);
    return;
  }

  if (!m_useSmoothLine) {
    glLineWidth(lineWidth());
    glPointSize(lineWidth());
  }

  currentShaderGrp().bind();
  Z3DShaderProgram& shader = currentShaderGrp().get();
  m_rendererBase.setGlobalShaderParameters(shader, eye);
  setPickingShaderParameters(shader);
  shader.setLineWidthUniform(m_lineWidth);

  if (m_useVAO) {
    if (m_pickingDataChanged) {
      m_pickingVAO->bind();
      auto attr_vertex = shader.vertexAttributeLocation();
      auto attr_color = shader.colorAttributeLocation();

      glEnableVertexAttribArray(attr_vertex);
      if (m_dataChanged) {
        m_pickingVBOs->bind(GL_ARRAY_BUFFER, 0);
        glBufferData(GL_ARRAY_BUFFER, m_linePositions.size() * 3 * sizeof(GLfloat), m_linePositions.data(), GL_STATIC_DRAW);
      } else {
        m_VBOs->bind(GL_ARRAY_BUFFER, 0);
      }
      glVertexAttribPointer(attr_vertex, 3, GL_FLOAT, GL_FALSE, 0, nullptr);

      glEnableVertexAttribArray(attr_color);
      m_pickingVBOs->bind(GL_ARRAY_BUFFER, 1);
      glBufferData(GL_ARRAY_BUFFER,
                   m_linePickingColors.size() * 4 * sizeof(GLfloat),
                   m_linePickingColors.data(),
                   GL_STATIC_DRAW);
      glVertexAttribPointer(attr_color, 4, GL_FLOAT, GL_FALSE, 0, nullptr);

      glBindBuffer(GL_ARRAY_BUFFER, 0);
      m_pickingVAO->release();

      m_pickingDataChanged = false;
    }

    m_pickingVAO->bind();
    if (m_isLineStrip) {
      glDrawArrays(GL_LINE_STRIP, 0, static_cast<GLsizei>(m_linePositions.size()));
    } else {
      glDrawArrays(GL_LINES, 0, static_cast<GLsizei>(m_linePositions.size()));
    }
    m_pickingVAO->release();

  } else {
    auto attr_vertex = shader.vertexAttributeLocation();
    auto attr_color = shader.colorAttributeLocation();

    glEnableVertexAttribArray(attr_vertex);
    if (m_dataChanged) {
      m_pickingVBOs->bind(GL_ARRAY_BUFFER, 0);
      if (m_pickingDataChanged) {
        glBufferData(GL_ARRAY_BUFFER, m_linePositions.size() * 3 * sizeof(GLfloat), m_linePositions.data(), GL_STATIC_DRAW);
      }
    } else {
      m_VBOs->bind(GL_ARRAY_BUFFER, 0);
    }
    glVertexAttribPointer(attr_vertex, 3, GL_FLOAT, GL_FALSE, 0, nullptr);

    glEnableVertexAttribArray(attr_color);
    m_pickingVBOs->bind(GL_ARRAY_BUFFER, 1);
    if (m_pickingDataChanged) {
      glBufferData(GL_ARRAY_BUFFER,
                   m_linePickingColors.size() * 4 * sizeof(GLfloat),
                   m_linePickingColors.data(),
                   GL_STATIC_DRAW);
    }
    glVertexAttribPointer(attr_color, 4, GL_FLOAT, GL_FALSE, 0, nullptr);

    if (m_isLineStrip) {
      glDrawArrays(GL_LINE_STRIP, 0, static_cast<GLsizei>(m_linePositions.size()));
    } else {
      glDrawArrays(GL_LINES, 0, static_cast<GLsizei>(m_linePositions.size()));
    }

    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glDisableVertexAttribArray(attr_color);
    glDisableVertexAttribArray(attr_vertex);

    m_pickingDataChanged = false;
  }

  glLineWidth(1.0);
  glPointSize(1.0);

  currentShaderGrp().release();
}

void Z3DLineRenderer::enqueueRenderBatches(Z3DEye eye, RenderBackend backend, bool picking)
{
  if (backend != RenderBackend::Vulkan) {
    return;
  }

  if (m_linePositions.empty()) {
    return;
  }

  if (picking) {
    if (m_linePickingColors.empty() || m_linePickingColors.size() != m_linePositions.size()) {
      return;
    }
  }

  updateLineWidth();
  const auto* renderBackend = m_rendererBase.backend();
  CHECK(renderBackend != nullptr) << "Line segmentation requires an active backend";
  const size_t maxStreamBytes = renderBackend->maxMonolithicGeometryStreamBytes();
  const size_t segments = lineSegmentCount(m_linePositions.size(), m_isLineStrip);
  if (!segments) {
    return;
  }
  const size_t maxElements = std::min<size_t>(maxStreamBytes / sizeof(glm::vec4), std::numeric_limits<uint32_t>::max());
  size_t budget = std::min(m_segmentBudget, maxElements);
  if (m_useSmoothLine) {
    CHECK_GE(maxStreamBytes, sizeof(kInstanceQuadCorners));
    CHECK_GE(maxStreamBytes, sizeof(kInstanceQuadIndices));
  } else {
    // Consecutive strips share the last vertex of the preceding batch.
    CHECK_GE(maxElements, 2u);
    budget = std::min(budget, m_isLineStrip ? maxElements - 1 : maxElements / 2);
  }
  CHECK_GT(budget, 0u);
  uint32_t ordinal = 0;
  for (size_t start = 0; start < segments;) {
    const size_t count = std::min(budget, segments - start);
    m_rendererBase.appendBatch(buildRenderBatch(eye, picking, start, count, ordinal++));
    start += count;
  }
}

void Z3DLineRenderer::renderSmooth(Z3DEye eye, bool picking)
{
  const size_t count = m_smoothLineP0s.size();
  if (!count) {
    return;
  }
  updateLineWidth();
  m_smoothLineShaderGrp1->bind();
  auto& shader = m_smoothLineShaderGrp1->get();
  m_rendererBase.setGlobalShaderParameters(shader, eye);
  if (picking) {
    setPickingShaderParameters(shader);
  } else {
    setShaderParameters(shader);
    if (m_useTextureColor) {
      shader.bindTexture("texture", m_texture);
    } else if (m_smoothLineP0Colors.empty()) {
      m_smoothLineP0Colors.resize(count, glm::vec4(0.f, 0.f, 0.f, 1.f));
      m_smoothLineP1Colors = m_smoothLineP0Colors;
    }
  }
  shader.setLineWidthUniform(m_lineWidth);
  const auto& c0 = picking ? m_smoothLinePickingColors : m_smoothLineP0Colors;
  const auto& c1 = picking ? m_smoothLinePickingColors : m_smoothLineP1Colors;
  using Attribute = Z3DInstancedArrays::Attribute;
  m_instances.draw(
    picking,
    count,
    m_segmentBudget,
    4,
    kInstanceQuadCorners,
    kInstanceQuadIndices,
    {
      {0, m_smoothLineP0s},
      {1, m_smoothLineP1s}
  },
    {m_useTextureColor ? Attribute(2) : Attribute(2, c0), m_useTextureColor ? Attribute(3) : Attribute(3, c1)});
  m_smoothLineShaderGrp1->release();
}

} // namespace nim
