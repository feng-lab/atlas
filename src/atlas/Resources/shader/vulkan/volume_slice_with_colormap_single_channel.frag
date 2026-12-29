#version 450
#extension GL_GOOGLE_include_directive : require
#include "slice_depth.glslinc"

#include "include/bindless.glslinc"

layout(std140, set = 1, binding = 0) uniform SliceSingleBindlessUBO {
  uint volume_1;
  uint colormap_1;
  uint _pad0;
  uint _pad1;
} sbubo;

layout(constant_id = 83) const uint VOLUME_COMPONENT = 0u;

layout(location = 0) in vec4 texCoordAndEyeZ;
layout(location = 0) out vec4 FragData0;

void main()
{
  vec4 c = texture(atlas_bindlessSampler2DLinear(sbubo.colormap_1),
                   vec2(texture(atlas_bindlessSampler3DLinearBorderZero(sbubo.volume_1), texCoordAndEyeZ.xyz)[VOLUME_COMPONENT], 0.5));
  c.rgb *= c.a;
  FragData0 = c;
  // With implicit writes, the next pass can sample zero depth on Intel UHD 630 via MoltenVK.
  gl_FragDepth = atlasSliceDepth();
}
