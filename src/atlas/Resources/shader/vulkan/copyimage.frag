#version 450
#extension GL_GOOGLE_include_directive : require

layout(location = 0) out vec4 FragData0;

#include "include/copyimage_func.glslinc"
#include "include/ppll_depth.glslinc"

void main()
{
  vec4 c; float d;
  fragment_func(c, d);
  if (copy_pc.depthBoundsTex != 0u) {
    // The image can be upsampled. Opaque depth already matches the target.
    float opaque = texelFetch(atlas_bindlessSampler2DNearest(copy_pc.depthBoundsTex), ivec2(gl_FragCoord.xy), 0).r;
    if (!ppllVisible(d, ppllOpaqueLimit(opaque))) {
      discard;
    }
  }
  FragData0 = c;
  gl_FragDepth = d;
}
