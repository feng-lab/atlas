#include "z3draysetup.h"

#include "z3dcamera.h"
#include "z3dtiledescriptor.h"
#include "z3dvolumeprojection.h"
#include "zmesh.h"

#include <cmath>

namespace nim {

namespace {
Z3DCamera fullFrameView(const Z3DCamera& camera,
                        glm::uvec2 targetSize,
                        const Z3DTileDescriptor& tile,
                        glm::vec4& pixelScaleOffset,
                        glm::vec2& nearPixelSize)
{
  CHECK_GT(targetSize.x, 0u);
  CHECK_GT(targetSize.y, 0u);
  auto fullCamera = camera;
  fullCamera.setTileFrustum();
  const glm::vec2 fullSize(tile.fullOutputExtent());
  const auto scale = glm::vec2(tile.attachmentExtent()) / glm::vec2(targetSize);
  const auto offset = glm::vec2(tile.validOutputOrigin()) - glm::vec2(tile.validAttachmentOrigin());
  pixelScaleOffset = glm::vec4(scale, offset);
  nearPixelSize = fullCamera.frustumNearPlaneSize() / fullSize * scale;

  return fullCamera;
}
} // namespace

void Z3DSliceProjection::setView(const Z3DCamera& camera,
                                 Z3DEye eye,
                                 glm::uvec2 targetSize,
                                 const Z3DTileDescriptor& tile)
{
  const auto fullCamera = fullFrameView(camera, targetSize, tile, pixelScaleOffset, nearPixelSize);
  // Map clip coordinates into full-frame window coordinates before dividing by W.
  const auto halfSize = glm::dvec2(tile.fullOutputExtent()) * 0.5;
  glm::dmat4 viewport(1.);
  viewport[0][0] = viewport[3][0] = halfSize.x;
  viewport[1][1] = viewport[3][1] = halfSize.y;
  // Use the raycaster's window depth on both APIs. Converting a rounded
  // OpenGL clip depth to [0, 1] here can move a coplanar sample by one ULP.
  glm::dmat4 projection(fullCamera.projectionMatrix(eye));
  const bool perspective = fullCamera.isPerspectiveProjection();
  const auto [a, b] = volumeDepthCoefficients(fullCamera.nearDist(), fullCamera.farDist(), perspective);
  projection[2][2] = perspective ? -b : a;
  projection[3][2] = perspective ? -a : b;
  const auto worldToWindow = viewport * projection * glm::dmat4(fullCamera.viewMatrix(eye));
  m_worldPlaneToWindow = glm::transpose(glm::inverse(worldToWindow));
}

glm::vec4 Z3DSliceProjection::depthPlane(const ZMesh& slice) const
{
  // VTK can retain unused cube vertices when it extracts an oblique slice.
  // Only the indexed triangles describe the plane. Use the largest one to
  // avoid thin or degenerate triangles near the clipped edges.
  glm::dvec3 origin(0.);
  glm::dvec3 normal(0.);
  const auto& vertices = slice.vertices();
  for (size_t i = 0; i < slice.numTriangles(); ++i) {
    const auto ids = slice.triangleIndices(i);
    const glm::dvec3 a(vertices[ids.x]);
    const auto candidate = glm::cross(glm::dvec3(vertices[ids.y]) - a, glm::dvec3(vertices[ids.z]) - a);
    if (glm::dot(candidate, candidate) > glm::dot(normal, normal)) {
      normal = candidate;
      origin = a;
    }
  }
  const auto plane = m_worldPlaneToWindow * glm::dvec4(normal, -glm::dot(normal, origin));
  // Edge-on or degenerate polygons have no single-valued depth. Keep raster depth.
  if (plane.z == 0.) {
    return glm::vec4(0.f);
  }
  const glm::vec3 terms(-glm::dvec3(plane.x, plane.y, plane.w) / plane.z);
  return std::isfinite(terms.x) && std::isfinite(terms.y) && std::isfinite(terms.z) ? glm::vec4(terms, 1.f)
                                                                                    : glm::vec4(0.f);
}

void Z3DAnalyticRaySetup::setView(const Z3DCamera& camera,
                                  Z3DEye eye,
                                  const glm::mat4& worldToTex,
                                  glm::uvec2 targetSize,
                                  const Z3DTileDescriptor& tile)
{
  const auto fullCamera = fullFrameView(camera, targetSize, tile, pixelScaleOffset, nearPixelSize);
  const glm::vec2 fullSize(tile.fullOutputExtent());

  // Solve the frustum projection at known eye depths. Unprojecting each
  // fragment in float loses precision when the far-plane w is tiny.
  // Both perspective and orthographic projections have diagonal XY scales.
  const glm::dmat4 projection(fullCamera.projectionMatrix(eye));
  const auto eyeToTex = glm::dmat4(worldToTex) * glm::dmat4(fullCamera.inverseViewMatrix(eye));
  const auto plane = [&](double z) {
    const auto clipOrigin = projection * glm::dvec4(0., 0., z, 1.);
    glm::dmat4 pixelToEye(0.);
    pixelToEye[3] = glm::dvec4(0., 0., z, 1.);
    for (int axis = 0; axis < 2; ++axis) {
      const auto scaleToEye = 1. / projection[axis][axis];
      pixelToEye[axis][axis] = 2. * clipOrigin.w / fullSize[axis] * scaleToEye;
      pixelToEye[3][axis] = (-clipOrigin.w - clipOrigin[axis]) * scaleToEye;
    }
    glm::mat4 result(eyeToTex * pixelToEye);
    result[3].w = static_cast<float>(z);
    return result;
  };
  pixelToNear = plane(-fullCamera.nearDist());
  pixelToFar = plane(-fullCamera.farDist());
}

} // namespace nim
