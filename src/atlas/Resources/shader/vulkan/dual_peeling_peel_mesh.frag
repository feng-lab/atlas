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
  // Only the two interval endpoints contribute color. Every fragment still
  // participates in depth peeling and carries the accumulated front.
  vec2 interval = atlasPeelInterval(mbpc.ddpDepthBlender);
  float depth = gl_FragCoord.z;
  vec4 color = atlasMeshColor(depth == -interval.x || depth == interval.y);
  atlasPeelFragment(color, depth, interval, mbpc.ddpFrontBlender);
}
