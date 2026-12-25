#version 450
#extension GL_GOOGLE_include_directive : require

#define ATLAS_PPLL 1
#include "include/matrices_material.glslinc"
#include "include/cone_func_2.glslinc"
#include "include/ppll_common.glslinc"

void main()
{
  // Keep the analytic hit in one compiled path. Only store needs lighting.
  vec4 baseColor;
  vec3 ipoint;
  vec3 normalDirection;
  float fragDepth;
  float alphaScale;
  if (!cone2_fragment_hit(baseColor, ipoint, normalDirection, fragDepth, alphaScale)) {
    return;
  }
  gl_FragDepth = fragDepth;
  if (ppll_params.storePass == 0u) {
    ppllCountFragment();
    return;
  }
  ppllStoreFragment(cone2_shade(baseColor, ipoint, normalDirection, alphaScale), fragDepth);
}
