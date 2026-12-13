#version 450
#extension GL_GOOGLE_include_directive : require

#include "include/bindless.glslinc"

layout(push_constant) uniform WBlendedFinalPC {
  uint accum_tex;
  uint transmittance_tex;
} wpc;

#include "include/wblended_weight.glslinc"

layout(location = 0) out vec4 FragData0;

const float kAlphaEpsilon = 1e-6;

void main()
{
  ivec2 p = ivec2(gl_FragCoord.xy);
  vec4 sumColor = texelFetch(atlas_bindlessSampler2DNearest(wpc.accum_tex), p, 0);
  float transmittance = texelFetch(atlas_bindlessSampler2DNearest(wpc.transmittance_tex), p, 0).r;

  float resolvedAlpha = clamp(1.0 - transmittance, 0.0, 1.0);
  if (resolvedAlpha <= kAlphaEpsilon) {
    discard;
  }

  float denom = clamp(sumColor.a, 1e-4, 5e4);
  vec3 resolvedColor = sumColor.rgb / denom * resolvedAlpha;
  FragData0 = vec4(resolvedColor, resolvedAlpha);
  gl_FragDepth = weightedBlendedDepth(sumColor.a / resolvedAlpha);
}
