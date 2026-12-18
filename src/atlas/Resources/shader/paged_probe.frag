#include "paged_image_sample.glslinc"

uniform sampler2D positions;
layout(location = 0) out vec2 samples;

void main()
{
  ivec2 p = ivec2(gl_FragCoord.xy);
  p.x *= 2;
  vec4 a = texelFetch(positions, p, 0);
  uvec3 slot = uvec3(texelFetch(positions, p + ivec2(1, 0), 0).xyz);
  uvec3 voxel = min(uvec3(a.xyz), uvec3(a.w));
  samples = vec2(atlasSamplePagedVoxel(uvec3(0u), voxel, voxel, a.xyz),
                 atlasSamplePagedVoxel(slot, voxel, voxel, a.xyz));
}
