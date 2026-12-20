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
#include "include/ellipsoid_func.glslinc"
#include "include/dual_peeling_peel.glslinc"

void main()
{
  // Avoid discard in OIT shaders that use SSBO atomics. Emit no-op outputs for
  // miss fragments so MAX blending preserves existing values.
  if (atlas_should_reject_extra_clip_planes()) {
    FragData0.xy = vec2(-1.0);
    FragData1 = vec4(0.0);
    FragData2 = vec4(0.0);
    return;
  }
  vec4 color;
  float fragDepth;
  if (!fragment_func(color, fragDepth)) {
    FragData0.xy = vec2(-1.0);
    FragData1 = vec4(0.0);
    FragData2 = vec4(0.0);
    return;
  }
  gl_FragDepth = fragDepth;

  atlasPeelFragment(color, fragDepth, ddppc.ddpDepthBlender, ddppc.ddpFrontBlender);
}
