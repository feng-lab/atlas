#version 450
#extension GL_GOOGLE_include_directive : require
#include "volume_projection.glslinc"

// Each color target holds four consecutive brick IDs. Keep the fragment
// interface and the traversal limit in sync with the leased target count.
#ifndef ATLAS_BLOCK_ID_ATTACHMENTS
#define ATLAS_BLOCK_ID_ATTACHMENTS 8
#endif
#if ATLAS_BLOCK_ID_ATTACHMENTS < 1 || ATLAS_BLOCK_ID_ATTACHMENTS > 8
#error Invalid block ID attachment count
#endif
const int IDS_PER_RAY = 4 * ATLAS_BLOCK_ID_ATTACHMENTS;

layout(location = 0) out uvec4 FragData0;
#if ATLAS_BLOCK_ID_ATTACHMENTS > 1
layout(location = 1) out uvec4 FragData1;
#endif
#if ATLAS_BLOCK_ID_ATTACHMENTS > 2
layout(location = 2) out uvec4 FragData2;
#endif
#if ATLAS_BLOCK_ID_ATTACHMENTS > 3
layout(location = 3) out uvec4 FragData3;
#endif
#if ATLAS_BLOCK_ID_ATTACHMENTS > 4
layout(location = 4) out uvec4 FragData4;
#endif
#if ATLAS_BLOCK_ID_ATTACHMENTS > 5
layout(location = 5) out uvec4 FragData5;
#endif
#if ATLAS_BLOCK_ID_ATTACHMENTS > 6
layout(location = 6) out uvec4 FragData6;
#endif
#if ATLAS_BLOCK_ID_ATTACHMENTS > 7
layout(location = 7) out uvec4 FragData7;
#endif

#include "include/raycaster_common.glslinc"
// Match GL shader constants
const uint UINTMAX = 0xFFFFFFFFu;

// Set to 1 to dump diagnostic values instead of block IDs.
// Writes debug floats (bit-cast to uint) into attachments and returns.
#ifndef BLOCKID_DEBUG_ZE_DUMP
#define BLOCKID_DEBUG_ZE_DUMP 0
#endif

void main()
{
  // Parity with GL: initialize currentRayLength from last ray depth and discard if already complete
  float currentRayLength =
    texelFetch(atlas_bindlessSampler2DNearest(rp.last_ray_depth_tex), ivec2(gl_FragCoord.xy), 0).x;
  if (currentRayLength >= 1.0) { discard; }

  vec4 entryTexCoordAndZ;
  vec4 exitTexCoordAndZ;
  if (!atlasFetchRaySegment(entryTexCoordAndZ, exitTexCoordAndZ, rp.ray_entry_exit_tex_coord)) {
    discard;
  }
  vec3 startRayPosition = entryTexCoordAndZ.xyz;
  vec3 exitRayPosition  = exitTexCoordAndZ.xyz;

  float zeFront = entryTexCoordAndZ.w;
  float zeBack  = exitTexCoordAndZ.w;
  int curLevel = 0;
  vec2 pixelFootprint = atlasRayFootprint(zeFront, zeBack, pg.ze_to_screen_pixel_voxel_size);
  float nextLevelT = atlasLevelCrossing(curLevel, pixelFootprint);

#if BLOCKID_DEBUG_ZE_DUMP
  uint missBlockIDs[IDS_PER_RAY];
  for (int i = 0; i < IDS_PER_RAY; ++i) missBlockIDs[i] = 0u;
  missBlockIDs[0] = floatBitsToUint(pg.ze_to_screen_pixel_voxel_size);
  missBlockIDs[1] = floatBitsToUint(zeFront);
#if ATLAS_BLOCK_ID_ATTACHMENTS > 1
  missBlockIDs[4] = floatBitsToUint(pg.levels[min(3, LEVEL_COUNT - 1)].voxel_world_size_pad.x);
  missBlockIDs[5] = floatBitsToUint(pg.levels[min(4, LEVEL_COUNT - 1)].voxel_world_size_pad.x);
#endif
#else
  vec3 rayVector = exitRayPosition - startRayPosition;
  vec3 numVoxels = abs(rayVector * pg.levels[curLevel].image_dimensions.xyz);
  float stepSize = 1.0 / (rp.sampling_rate * max(max(numVoxels.x, numVoxels.y), numVoxels.z));

  uint missBlockIDs[IDS_PER_RAY];
  int missBlockIDsIndex = 0;
  for (int i = 0; i < IDS_PER_RAY; ++i) missBlockIDs[i] = 0u;

  uvec3 pageDirAddress = uvec3(0xFFFFFFFFu);
  uvec4 pageDirEntry   = uvec4(0xFFFFFFFFu);

  // currentRayLength initialized from last_ray_depth_tex above
  bool finished = false;
  for (int loop0=0; !finished && loop0<255; ++loop0) {
    for (int loop1=0; !finished && loop1<255; ++loop1) {
      float desiredVoxelSize = atlasPixelFootprint(mix(zeFront, zeBack, currentRayLength), pg.ze_to_screen_pixel_voxel_size);
      while (curLevel + 1 < LEVEL_COUNT &&
             (SAMPLE_LOD_TRANSITIONS ? currentRayLength >= nextLevelT
                                     : pg.levels[curLevel+1].voxel_world_size_pad.x <= desiredVoxelSize)) {
        ++curLevel;
        nextLevelT = atlasLevelCrossing(curLevel, pixelFootprint);
        numVoxels = abs(rayVector * pg.levels[curLevel].image_dimensions.xyz);
        stepSize = 1.0 / (rp.sampling_rate * max(max(numVoxels.x, numVoxels.y), numVoxels.z));
      }
      if (curLevel + 1 == LEVEL_COUNT) {
        missBlockIDs[missBlockIDsIndex++] = UINTMAX;
        finished = true;
        break;
      }

      vec3 samplePos = mix(startRayPosition, exitRayPosition, currentRayLength);
      uvec3 voxelCoord = clamp(uvec3(samplePos * pg.levels[curLevel].image_dimensions.xyz), uvec3(0u), pg.levels[curLevel].image_dimensions.xyz - 1u);
      uvec3 pageTableCoord = voxelCoord / pg.image_block_size.xyz;
      uvec3 curPageDirAddress = pg.levels[curLevel].page_directory_base.xyz + pageTableCoord / pg.page_table_block_size.xyz;
      if (curPageDirAddress != pageDirAddress) {
        pageDirAddress = curPageDirAddress;
        pageDirEntry =
          texelFetch(atlas_bindlessUSampler3DNearest(rp.page_directory), ivec3(pageDirAddress), 0);
      }
      uint pagingFlag = pageDirEntry.w;
      if (pagingFlag != 0u && pagingFlag != 40000u) {
        uvec4 pageTableEntry =
          texelFetch(atlas_bindlessUSampler3DNearest(rp.page_table_cache),
                     ivec3(pageDirEntry.xyz + (pageTableCoord % pg.page_table_block_size.xyz)),
                     0);
        if (pageTableEntry.w != 40000u) {
          // record block id
          if (missBlockIDsIndex < IDS_PER_RAY) {
            uint blockID = pg.levels[curLevel].pos_to_block_ids.x + pageTableCoord.x
                         + pg.levels[curLevel].pos_to_block_ids.y * pageTableCoord.y
                         + pg.levels[curLevel].pos_to_block_ids.z * pageTableCoord.z;
            missBlockIDs[missBlockIDsIndex++] = blockID;
            if (missBlockIDsIndex == IDS_PER_RAY) { finished = true; }
          }
        }
        // advance to next block
        do {
          currentRayLength += stepSize;
          if (SAMPLE_LOD_TRANSITIONS && currentRayLength >= nextLevelT) {
            break;
          }
          samplePos = mix(startRayPosition, exitRayPosition, currentRayLength);
          voxelCoord = clamp(uvec3(samplePos * pg.levels[curLevel].image_dimensions.xyz), uvec3(0u), pg.levels[curLevel].image_dimensions.xyz - 1u);
        } while (voxelCoord / pg.image_block_size.xyz == pageTableCoord && currentRayLength <= 1.0);
      } else if (pagingFlag == 0u) {
        // unmapped page directory: record block id
        if (missBlockIDsIndex < IDS_PER_RAY) {
          uint blockID = pg.levels[curLevel].pos_to_block_ids.x + pageTableCoord.x
                       + pg.levels[curLevel].pos_to_block_ids.y * pageTableCoord.y
                       + pg.levels[curLevel].pos_to_block_ids.z * pageTableCoord.z;
          missBlockIDs[missBlockIDsIndex++] = blockID;
          if (missBlockIDsIndex == IDS_PER_RAY) { finished = true; }
        }
        // advance to next block
        do {
          currentRayLength += stepSize;
          if (SAMPLE_LOD_TRANSITIONS && currentRayLength >= nextLevelT) {
            break;
          }
          samplePos = mix(startRayPosition, exitRayPosition, currentRayLength);
          voxelCoord = clamp(uvec3(samplePos * pg.levels[curLevel].image_dimensions.xyz), uvec3(0u), pg.levels[curLevel].image_dimensions.xyz - 1u);
        } while (voxelCoord / pg.image_block_size.xyz == pageTableCoord && currentRayLength <= 1.0);
      } else { // EMPTY page directory
        do {
          currentRayLength += stepSize;
          if (SAMPLE_LOD_TRANSITIONS && currentRayLength >= nextLevelT) {
            break;
          }
          samplePos = mix(startRayPosition, exitRayPosition, currentRayLength);
          voxelCoord = clamp(uvec3(samplePos * pg.levels[curLevel].image_dimensions.xyz), uvec3(0u), pg.levels[curLevel].image_dimensions.xyz - 1u);
        } while (pg.levels[curLevel].page_directory_base.xyz + (voxelCoord / pg.image_block_size.xyz) / pg.page_table_block_size.xyz == pageDirAddress && currentRayLength <= 1.0);
      }
      // Match GL: terminate when the ray marches past 1.0
      finished = finished || (currentRayLength > 1.0);
    }
  }

#endif

  FragData0 = uvec4(missBlockIDs[0], missBlockIDs[1], missBlockIDs[2], missBlockIDs[3]);
#if ATLAS_BLOCK_ID_ATTACHMENTS > 1
  FragData1 = uvec4(missBlockIDs[4], missBlockIDs[5], missBlockIDs[6], missBlockIDs[7]);
#endif
#if ATLAS_BLOCK_ID_ATTACHMENTS > 2
  FragData2 = uvec4(missBlockIDs[8], missBlockIDs[9], missBlockIDs[10], missBlockIDs[11]);
#endif
#if ATLAS_BLOCK_ID_ATTACHMENTS > 3
  FragData3 = uvec4(missBlockIDs[12], missBlockIDs[13], missBlockIDs[14], missBlockIDs[15]);
#endif
#if ATLAS_BLOCK_ID_ATTACHMENTS > 4
  FragData4 = uvec4(missBlockIDs[16], missBlockIDs[17], missBlockIDs[18], missBlockIDs[19]);
#endif
#if ATLAS_BLOCK_ID_ATTACHMENTS > 5
  FragData5 = uvec4(missBlockIDs[20], missBlockIDs[21], missBlockIDs[22], missBlockIDs[23]);
#endif
#if ATLAS_BLOCK_ID_ATTACHMENTS > 6
  FragData6 = uvec4(missBlockIDs[24], missBlockIDs[25], missBlockIDs[26], missBlockIDs[27]);
#endif
#if ATLAS_BLOCK_ID_ATTACHMENTS > 7
  FragData7 = uvec4(missBlockIDs[28], missBlockIDs[29], missBlockIDs[30], missBlockIDs[31]);
#endif
}
