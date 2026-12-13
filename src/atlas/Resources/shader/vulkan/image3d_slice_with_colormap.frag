#version 450
#extension GL_GOOGLE_include_directive : require

#include "include/bindless.glslinc"

// Number of paging levels (specialization constant)
layout(constant_id = 70) const int LEVEL_COUNT = 1;

// Bindless texture indices. Keep these in a UBO instead of push constants so
// we don't overlap the vertex shader's 2xmat4 push-constant range (Vulkan
// requires overlapping ranges to share identical stage flags/values).
layout(std140, set = 1, binding = 0) uniform SlicePagedBindlessUBO {
  uint page_directory;
  uint page_table_cache;
  uint image_cache;
  uint volume;
  uint colormap;
  uint _pad0;
  uint _pad1;
  uint _pad2;
} sbubo;

// Paging/geometry parameters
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
layout(location = 1) in vec4 eyeCoord;

layout(location = 0) out vec4 FragData0;

const uint UNMAPPED = 0u;
const uint EMPTY    = 40000u;

float sliceIntensity(int level)
{
  if (level + 1 < LEVEL_COUNT) {
    vec3 position = texCoord0 * pg.levels[level].image_dimensions.xyz;
    uvec3 voxelCoord = clamp(uvec3(position), uvec3(0u), pg.levels[level].image_dimensions.xyz - 1u);
    uvec3 pageTableCoord = voxelCoord / pg.image_block_size.xyz;
    uvec4 page = texelFetch(atlas_bindlessUSampler3DNearest(sbubo.page_directory),
                            ivec3(pg.levels[level].page_directory_base.xyz + pageTableCoord / pg.page_table_block_size.xyz),
                            0);
    if (page.w != UNMAPPED && page.w != EMPTY) {
      page = texelFetch(atlas_bindlessUSampler3DNearest(sbubo.page_table_cache),
                        ivec3(page.xyz + (pageTableCoord % pg.page_table_block_size.xyz)),
                        0);
    }
    if (page.w == EMPTY) {
      return 0.0;
    }
    if (page.w != UNMAPPED) {
      vec3 fraction = position - vec3(voxelCoord);
      vec3 address = page.xyz + (voxelCoord % pg.image_block_size.xyz) + fraction + 2.0;
      return texture(atlas_bindlessSampler3DLinearBorderZero(sbubo.image_cache),
                     address * pg.image_address_to_normalized_texture_coord.xyz).r;
    }
  }

  // The resident preview covers the coarsest level and unavailable pages.
  return texture(atlas_bindlessSampler3DLinearBorderZero(sbubo.volume), texCoord0).r;
}

void main()
{
  float desiredVoxelSize = eyeCoord.z * pg.ze_to_screen_pixel_voxel_size;
  int curLevel = 0;
  while (curLevel + 1 < LEVEL_COUNT && pg.levels[curLevel + 1].voxel_world_size_pad.x <= desiredVoxelSize) {
    ++curLevel;
  }

  vec4 color = texture(atlas_bindlessSampler2DLinear(sbubo.colormap), vec2(sliceIntensity(curLevel), 0.5));
  color.rgb *= color.a;
  FragData0 = color;
  // With implicit writes, the next pass can sample zero depth on Intel UHD 630 via MoltenVK.
  gl_FragDepth = gl_FragCoord.z;
}
