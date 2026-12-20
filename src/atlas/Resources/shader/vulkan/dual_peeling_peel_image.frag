#version 450
#extension GL_GOOGLE_include_directive : require

#define ATLAS_PPLL 1
#include "include/copyimage_func.glslinc"
#include "include/dual_peeling_peel.glslinc"

void main()
{
  // Avoid discard in OIT shaders that use SSBO atomics. Emit no-op outputs for
  // transparent/empty fragments so MAX blending preserves existing values.
  vec4 color;
  float fragDepth;
  if (!fragment_func(color, fragDepth)) {
    FragData0.xy = vec2(-1.0);
    FragData1 = vec4(0.0);
    FragData2 = vec4(0.0);
    return;
  }
  gl_FragDepth = fragDepth;

  atlasPeelFragment(color, fragDepth, copy_pc.ddpDepthBlender, copy_pc.ddpFrontBlender);
}
