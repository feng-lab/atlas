#version 450
#extension GL_GOOGLE_include_directive : require

// Weighted Blended OIT init for image layers
// Outputs:
//  - FragAccum (location=0): weighted premultiplied color
//  - FragTrans (location=1): alpha in .x for transmittance accumulation

layout(location = 0) out vec4 FragAccum;
layout(location = 1) out vec4 FragTrans;

#include "include/wblended_weight.glslinc"
#include "include/copyimage_func.glslinc"

void main()
{
  vec4 c; float d;
  fragment_func(c, d);
  // Test the sampled image against opaque geometry at its own depth.
  gl_FragDepth = d;

  FragAccum = c * weightedBlendedWeight(d);
  FragTrans = vec4(c.a, 0.0, 0.0, 0.0);
}
