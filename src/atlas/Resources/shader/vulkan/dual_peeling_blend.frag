#version 450
#extension GL_GOOGLE_include_directive : require

#include "include/bindless.glslinc"

layout(push_constant) uniform DDPBlendPC {
  uint temp_tex;
  uint interval_tex;
  uint check_bounds;
} ddppc;

layout(set = 3, binding = 1) buffer DDPFlag { uint changed; } ddp_flag;
layout(location = 0) out vec4 FragData0;

void main()
{
  ivec2 p = ivec2(gl_FragCoord.xy);
  // MAX blending has already reduced all surviving depths to one interval
  // per pixel. Empty intervals clear to (-1, -1). A single depth still
  // needs another peel, even behind a fully transparent back layer.
  if (ddppc.check_bounds != 0u && texelFetch(atlas_bindlessSampler2DNearest(ddppc.interval_tex), p, 0).y >= 0.0) {
    const int bins = 16; // ddpActiveBounds decodes the row and column masks.
    ivec2 extent = textureSize(atlas_bindlessSampler2DNearest(ddppc.interval_tex), 0);
    ivec2 cell = p / ((extent + bins - 1) / bins);
    atomicOr(ddp_flag.changed, (1u << cell.x) | (1u << (bins + cell.y)));
  }

  // A zero premultiplied source preserves the destination. Avoid mixing
  // discard and storage-buffer atomics on MoltenVK.
  FragData0 = texelFetch(atlas_bindlessSampler2DNearest(ddppc.temp_tex), p, 0);
  if (FragData0.a == 0.0) FragData0 = vec4(0.0);
}
