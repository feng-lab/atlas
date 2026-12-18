#version 450
#extension GL_GOOGLE_include_directive : require
#include "slice_depth.glslinc"

layout(set = 0, binding = 0) uniform sampler3D volume_1;
layout(set = 0, binding = 1) uniform sampler2D colormap_1;

layout(location = 0) in vec4 texCoordAndEyeZ;
layout(location = 0) out vec4 FragData0;

void main()
{
  vec4 c = texture(colormap_1, vec2(texture(volume_1, texCoordAndEyeZ.xyz).r, 0.5));
  c.rgb *= c.a;
  FragData0 = c;
  // With implicit writes, the next pass can sample zero depth on Intel UHD 630 via MoltenVK.
  gl_FragDepth = atlasSliceDepth();
}
