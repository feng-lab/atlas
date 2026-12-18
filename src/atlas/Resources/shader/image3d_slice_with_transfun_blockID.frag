#include "volume_projection.glslinc"

in vec3 texCoord0;
in vec4 eyeCoord;

uniform uvec3 image_dimensions[LEVEL_COUNT];
uniform float voxel_world_sizes[LEVEL_COUNT];
uniform uvec3 image_block_size;
uniform uvec3 pos_to_block_ids[LEVEL_COUNT];

uniform float ze_to_screen_pixel_voxel_size;

layout(location = 0) out uvec4 FragData0;

#define UINTMAX 4294967295U

void main()
{
#if NUM_VOLUMES > 0
  float desiredVoxelSize = atlasPixelFootprint(eyeCoord.z, ze_to_screen_pixel_voxel_size);
  int curLevel = 0;
  while (curLevel+1 < LEVEL_COUNT && voxel_world_sizes[curLevel+1] <= desiredVoxelSize) {
    ++curLevel;
  }

  if (curLevel + 1 == LEVEL_COUNT) {
    FragData0 = uvec4(UINTMAX, 0, 0, 0);
    return;
  }

  uvec3 voxelCoord = clamp(uvec3(texCoord0 * image_dimensions[curLevel]), uvec3(0, 0, 0), image_dimensions[curLevel] - 1u);
  uvec3 pageTableCoord = voxelCoord / image_block_size;
  uint blockID = pos_to_block_ids[curLevel].x + pageTableCoord.x + pos_to_block_ids[curLevel].y * pageTableCoord.y + pos_to_block_ids[curLevel].z * pageTableCoord.z;
  // A slice samples the whole working set in one draw. Keep known-empty
  // entries mapped too, since unmapped texels have different semantics.
  FragData0 = uvec4(blockID, 0u, 0u, 0u);
#else
  discard;
#endif
}

