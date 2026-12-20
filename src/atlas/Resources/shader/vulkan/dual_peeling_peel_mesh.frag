#version 450
#extension GL_GOOGLE_include_directive : require

#define ATLAS_CLIP_DISTANCE_EXTRA_USE_DISCARD 0
#include "include/mesh_func.glslinc"
#include "include/dual_peeling_peel.glslinc"

void main()
{
  if (atlas_should_reject_extra_clip_planes()) {
    FragData0.xy = vec2(-1.0);
    FragData1 = vec4(0.0);
    FragData2 = vec4(0.0);
    return;
  }
  vec4 color; float fragDepth;
  fragment_func(color, fragDepth);

  atlasPeelFragment(color, fragDepth, mbpc.ddpDepthBlender, mbpc.ddpFrontBlender);
}
