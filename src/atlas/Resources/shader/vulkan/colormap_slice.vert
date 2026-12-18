#version 450

layout(location = 0) in vec3 attr_vertex;
layout(location = 1) in vec3 attr_3dTexCoord0;

layout(location = 0) out vec4 texCoordAndEyeZ;
layout(location = 1) flat out vec4 pixelScaleOffset;
layout(location = 2) flat out vec4 depthPlane;

layout(push_constant) uniform SliceTransform {
  mat4 projectionView;
  vec4 viewZ;
  vec4 pixelScaleOffset;
  vec4 depthPlane;
} xf;

void main()
{
  vec4 position = vec4(attr_vertex, 1.0);
  gl_Position = xf.projectionView * position;
  texCoordAndEyeZ = vec4(attr_3dTexCoord0, dot(xf.viewZ, position));
  pixelScaleOffset = xf.pixelScaleOffset;
  depthPlane = xf.depthPlane;
}
