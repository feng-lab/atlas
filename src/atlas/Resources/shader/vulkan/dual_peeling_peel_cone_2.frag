#version 450
#extension GL_GOOGLE_include_directive : require

#include "include/bindless.glslinc"

layout(push_constant) uniform DDPPeelPC {
  uint ddpDepthBlender;
  uint ddpFrontBlender;
} ddppc;

#define ATLAS_CLIP_DISTANCE_EXTRA_USE_DISCARD 0
#include "include/matrices_material.glslinc"
#define ATLAS_PPLL 1
#include "include/cone_func_2.glslinc"
#include "include/dual_peeling_peel.glslinc"

void main()
{
  if (atlas_should_reject_extra_clip_planes()) {
    FragData0.xy = vec2(-1.0);
    FragData1 = vec4(0.0);
    FragData2 = vec4(0.0);
    return;
  }
  vec4 color;
  float depth;
  if (!fragment_func(color, depth)) {
    FragData0.xy = vec2(-1.0);
    FragData1 = vec4(0.0);
    FragData2 = vec4(0.0);
    return;
  }
  gl_FragDepth = depth;

  atlasPeelFragment(color, depth, ddppc.ddpDepthBlender, ddppc.ddpFrontBlender);
}
