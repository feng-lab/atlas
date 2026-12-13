in vec3 texCoord0;
in vec4 eyeCoord;

uniform usampler3D page_directory;
uniform uvec3 page_directory_bases[LEVEL_COUNT];
uniform usampler3D page_table_cache;
uniform uvec3 page_table_block_size;
uniform sampler3D image_cache;
uniform uvec3 image_dimensions[LEVEL_COUNT];
uniform float voxel_world_sizes[LEVEL_COUNT];
uniform uvec3 image_block_size;
uniform vec3 image_address_to_normalized_texture_coord;

uniform float ze_to_screen_pixel_voxel_size;

uniform sampler3D volume;
uniform sampler1D transfer_function;

layout(location = 0) out vec4 FragData0;

#define UNMAPPED 0U
#define EMPTY 40000U

#if NUM_VOLUMES > 0
float sliceIntensity(int level)
{
  if (level + 1 < LEVEL_COUNT) {
    vec3 position = texCoord0 * image_dimensions[level];
    uvec3 voxelCoord = clamp(uvec3(position), uvec3(0), image_dimensions[level] - 1);
    uvec3 pageTableCoord = voxelCoord / image_block_size;
    uvec4 page = texelFetch(page_directory, ivec3(page_directory_bases[level] + pageTableCoord / page_table_block_size), 0);
    if (page.w != UNMAPPED && page.w != EMPTY) {
      page = texelFetch(page_table_cache, ivec3(page.xyz + pageTableCoord % page_table_block_size), 0);
    }
    if (page.w == EMPTY) {
      return 0.0;
    }
    if (page.w != UNMAPPED) {
      vec3 fraction = position - vec3(voxelCoord);
      vec3 address = page.xyz + voxelCoord % image_block_size + fraction + 2.0;
      return texture(image_cache, address * image_address_to_normalized_texture_coord).r;
    }
  }

  // The resident preview covers the coarsest level and unavailable pages.
  return texture(volume, texCoord0).r;
}
#endif

void main()
{
#if NUM_VOLUMES > 0
  float desiredVoxelSize = eyeCoord.z * ze_to_screen_pixel_voxel_size;
  int curLevel = 0;
  while (curLevel+1 < LEVEL_COUNT && voxel_world_sizes[curLevel+1] <= desiredVoxelSize) {
    ++curLevel;
  }

  vec4 color = texture(transfer_function, sliceIntensity(curLevel));
#ifdef RESULT_OPAQUE
  if (color.a == 0.0) {
    color = vec4(0.0);
  }
  color.a = 1.0;
#else
  color.rgb *= color.a;
#endif
  FragData0 = color;
#else
  discard;
#endif
}
