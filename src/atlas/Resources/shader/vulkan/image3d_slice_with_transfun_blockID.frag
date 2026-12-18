#version 450
#extension GL_GOOGLE_include_directive : require
#include "volume_projection.glslinc"

// Outputs a block ID for the sampled slice position, based on paging.

layout(location = 0) out uvec4 FragData0;

// Number of paging levels (specialization constant)
layout(constant_id = 70) const int LEVEL_COUNT = 1;

// Paging/geometry parameters (set 2)
struct PageLevelData {
  uvec4 page_directory_base;
  uvec4 image_dimensions;
  uvec4 pos_to_block_ids;
  vec4  voxel_world_size_pad; // .x used
};

layout(std140, set = 2, binding = 2) uniform PageData {
  uvec4 page_table_block_size;
  uvec4 image_block_size;
  vec4  image_address_to_normalized_texture_coord;
  float ze_to_screen_pixel_voxel_size;

  PageLevelData levels[LEVEL_COUNT];
} pg;

layout(location = 0) in vec3 texCoord0;
layout(location = 1) in vec4 eyeCoord; // only .z used

void main()
{
  float desiredVoxelSize = atlasPixelFootprint(eyeCoord.z, pg.ze_to_screen_pixel_voxel_size);
  int curLevel = 0;
  while (curLevel + 1 < LEVEL_COUNT && pg.levels[curLevel + 1].voxel_world_size_pad.x <= desiredVoxelSize) {
    ++curLevel;
  }

  if (curLevel + 1 == LEVEL_COUNT) {
    FragData0 = uvec4(0xFFFFFFFFu, 0u, 0u, 0u);
    return;
  }

  uvec3 voxelCoord = clamp(uvec3(texCoord0 * pg.levels[curLevel].image_dimensions.xyz), uvec3(0u), pg.levels[curLevel].image_dimensions.xyz - 1u);
  uvec3 pageTableCoord = voxelCoord / pg.image_block_size.xyz;
  uint blockID = pg.levels[curLevel].pos_to_block_ids.x + pageTableCoord.x
               + pg.levels[curLevel].pos_to_block_ids.y * pageTableCoord.y
               + pg.levels[curLevel].pos_to_block_ids.z * pageTableCoord.z;
  if (curLevel + 1 < LEVEL_COUNT) {
    uint nextBase = pg.levels[curLevel + 1].pos_to_block_ids.x;
    if (blockID >= nextBase) { blockID = 0xFFFFFFFFu; }
  }

  // A slice samples the whole working set in one draw. Keep known-empty
  // entries mapped too, since unmapped texels have different semantics.
  FragData0 = uvec4(blockID, 0u, 0u, 0u);
}
