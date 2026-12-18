#version 450
#extension GL_GOOGLE_include_directive : require
#include "include/bindless.glslinc"

layout(std430, set = 1, binding = 0) readonly buffer Positions { vec4 records[]; };
layout(push_constant) uniform Probe {
  vec4 scale;
  uint cacheIndex;
  uint width;
  uint count;
} probe;
layout(location = 0) out vec2 samples;

// Mirror the two fields the production helper reads from PageData.
struct Page {
  vec4 image_address_to_normalized_texture_coord;
  uvec4 image_block_size;
};
Page pg;
#include "include/paged_image_sample.glslinc"

void main()
{
  uint i = uint(gl_FragCoord.y) * probe.width + uint(gl_FragCoord.x);
  // A discard can demote to a helper invocation that still reads the SSBO.
  // Return before indexing it in the padding at the end of the final row.
  if (i >= probe.count) {
    samples = vec2(-1.0);
    return;
  }
  vec4 a = records[2u * i];
  uvec3 slot = uvec3(records[2u * i + 1u].xyz);
  uvec3 voxel = min(uvec3(a.xyz), uvec3(a.w));
  pg.image_address_to_normalized_texture_coord = probe.scale;
  pg.image_block_size = uvec4(uint(a.w) + 1u);
  samples = vec2(atlasSamplePagedVoxel(probe.cacheIndex, uvec3(0u), voxel, voxel, a.xyz),
                 atlasSamplePagedVoxel(probe.cacheIndex, slot, voxel, voxel, a.xyz));
}
