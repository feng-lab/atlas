#include "volume_projection.glslinc"
#ifdef ATLAS_ANALYTIC_RAY_SETUP
#include "analytic_ray_segment.glslinc"
#endif

uniform usampler3D page_directory;
uniform uvec3 page_directory_bases[LEVEL_COUNT];
uniform usampler3D page_table_cache;
uniform uvec3 page_table_block_size;
uniform uvec3 image_dimensions[LEVEL_COUNT];
uniform float voxel_world_sizes[LEVEL_COUNT];
uniform uvec3 image_block_size;
uniform uvec3 pos_to_block_ids[LEVEL_COUNT];

// uniform vec2 screen_dim_RCP;
uniform float sampling_rate;
uniform float ze_to_screen_pixel_voxel_size;

#ifdef ATLAS_SAMPLE_LOD_TRANSITIONS
#include "paged_lod_transition.glslinc"
#else
const float atlasNextLevelT = 2.0;
#endif
#include "paged_ray_traversal.glslinc"

#ifndef ATLAS_ANALYTIC_RAY_SETUP
uniform sampler2DArray ray_entry_exit_tex_coord;
#endif

uniform bool first_round;
uniform sampler2D last_ray_depth;

layout(location = 0) out uvec4 FragData0;
layout(location = 1) out uvec4 FragData1;
layout(location = 2) out uvec4 FragData2;
layout(location = 3) out uvec4 FragData3;
layout(location = 4) out uvec4 FragData4;
layout(location = 5) out uvec4 FragData5;
layout(location = 6) out uvec4 FragData6;
layout(location = 7) out uvec4 FragData7;

#define UNMAPPED 0U
#define EMPTY 40000U
#define UINTMAX 4294967295U

void main()
{
  float currentRayLength = first_round ? 0.0 : texelFetch(last_ray_depth, ivec2(gl_FragCoord.xy), 0).x;
  if (currentRayLength > 1.0) {
    discard;
  }

  vec4 entryTexCoordAndZ;
  vec4 exitTexCoordAndZ;
#ifdef ATLAS_ANALYTIC_RAY_SETUP
  bool hasRaySegment = atlasComputeAnalyticRaySegment(gl_FragCoord.xy, entryTexCoordAndZ, exitTexCoordAndZ);
#else
  entryTexCoordAndZ = texelFetch(ray_entry_exit_tex_coord, ivec3(gl_FragCoord.xy, 0), 0);
  exitTexCoordAndZ = texelFetch(ray_entry_exit_tex_coord, ivec3(gl_FragCoord.xy, 1), 0);
  bool hasRaySegment = !all(equal(entryTexCoordAndZ.xyz, exitTexCoordAndZ.xyz));
#endif
  vec3 startRayPosition = entryTexCoordAndZ.xyz;
  vec3 exitRayPosition = exitTexCoordAndZ.xyz;

  if (!hasRaySegment) {
    discard;   // background
  } else {
    float zeFront = entryTexCoordAndZ.w;
    float zeBack = exitTexCoordAndZ.w;
    int curLevel = 0;
#ifdef ATLAS_SAMPLE_LOD_TRANSITIONS
    vec2 pixelFootprint = atlasRayFootprint(zeFront, zeBack, ze_to_screen_pixel_voxel_size);
    atlasNextLevelT = atlasLevelCrossing(curLevel, pixelFootprint);
#endif

    uint missBlockIDs[32] = uint[32](0u,0u,0u,0u, 0u,0u,0u,0u, 0u,0u,0u,0u, 0u,0u,0u,0u,
                                     0u,0u,0u,0u, 0u,0u,0u,0u, 0u,0u,0u,0u, 0u,0u,0u,0u);
    int missBlockIDsIndex = 0;

    vec3 rayVector = exitRayPosition - startRayPosition;
    vec3 numVoxels = abs(rayVector * image_dimensions[curLevel]);
    float stepSize = 1.0 / (sampling_rate * max(max(numVoxels.x, numVoxels.y), numVoxels.z));

    uvec3 pageDirAddress = uvec3(UINTMAX,UINTMAX,UINTMAX);
    uvec4 pageDirEntry = uvec4(UINTMAX,UINTMAX,UINTMAX,UINTMAX);

    bool finished = false;
    for (int loop0=0; !finished && loop0<255; loop0++) {
      for (int loop1=0; !finished && loop1<255; loop1++) {
#ifdef ATLAS_SAMPLE_LOD_TRANSITIONS
        while (curLevel + 1 < LEVEL_COUNT && currentRayLength >= atlasNextLevelT) {
#else
        float desiredVoxelSize = atlasPixelFootprint(mix(zeFront, zeBack, currentRayLength), ze_to_screen_pixel_voxel_size);
        while (curLevel+1 < LEVEL_COUNT && voxel_world_sizes[curLevel+1] <= desiredVoxelSize) {
#endif
          ++curLevel;
#ifdef ATLAS_SAMPLE_LOD_TRANSITIONS
          atlasNextLevelT = atlasLevelCrossing(curLevel, pixelFootprint);
#endif
          numVoxels = abs(rayVector * image_dimensions[curLevel]);
          stepSize = 1.0 / (sampling_rate * max(max(numVoxels.x, numVoxels.y), numVoxels.z));
        }
        if (curLevel + 1 == LEVEL_COUNT) {
          missBlockIDs[missBlockIDsIndex++] = UINTMAX;
          finished = true;
          break;
        }
        vec3 samplePos = mix(startRayPosition, exitRayPosition, currentRayLength);
        uvec3 voxelCoord = clamp(uvec3(samplePos * image_dimensions[curLevel]), uvec3(0, 0, 0), image_dimensions[curLevel] - 1u);

        uvec3 pageTableCoord = voxelCoord / image_block_size;
        uvec3 directoryCoord = pageTableCoord / page_table_block_size;
        uvec3 curPageDirAddress = page_directory_bases[curLevel] + directoryCoord;
        if (curPageDirAddress != pageDirAddress) {
          pageDirAddress = curPageDirAddress;
          pageDirEntry = texelFetch(page_directory, ivec3(pageDirAddress), 0);
        }
        // Mapped bricks still participate in working-set selection. Only
        // confirmed empty entries can be omitted from the request list.
        bool emptyDirectory = pageDirEntry.w == EMPTY;
        bool requestBlock = pageDirEntry.w == UNMAPPED;
        if (!emptyDirectory && !requestBlock) {
          uvec3 address = pageDirEntry.xyz + pageTableCoord % page_table_block_size;
          requestBlock = texelFetch(page_table_cache, ivec3(address), 0).w != EMPTY;
        }
        if (requestBlock) {
          uvec3 ids = pos_to_block_ids[curLevel].xyz;
          uint blockID = ids.x + pageTableCoord.x + ids.y * pageTableCoord.y + ids.z * pageTableCoord.z;
          missBlockIDs[missBlockIDsIndex++] = blockID;
          if (missBlockIDsIndex == 32) {
            finished = true;
            break;
          }
        }

        currentRayLength = atlasAdvancePastBlock(
          emptyDirectory ? directoryCoord : pageTableCoord,
          emptyDirectory ? page_table_block_size * image_block_size : image_block_size,
          image_dimensions[curLevel], startRayPosition, exitRayPosition,
          stepSize, atlasNextLevelT, currentRayLength);
        finished = currentRayLength > 1.0;
      }
    }

    FragData0 = uvec4(missBlockIDs[0], missBlockIDs[1], missBlockIDs[2], missBlockIDs[3]);
    FragData1 = uvec4(missBlockIDs[4], missBlockIDs[5], missBlockIDs[6], missBlockIDs[7]);
    FragData2 = uvec4(missBlockIDs[8], missBlockIDs[9], missBlockIDs[10], missBlockIDs[11]);
    FragData3 = uvec4(missBlockIDs[12], missBlockIDs[13], missBlockIDs[14], missBlockIDs[15]);
    FragData4 = uvec4(missBlockIDs[16], missBlockIDs[17], missBlockIDs[18], missBlockIDs[19]);
    FragData5 = uvec4(missBlockIDs[20], missBlockIDs[21], missBlockIDs[22], missBlockIDs[23]);
    FragData6 = uvec4(missBlockIDs[24], missBlockIDs[25], missBlockIDs[26], missBlockIDs[27]);
    FragData7 = uvec4(missBlockIDs[28], missBlockIDs[29], missBlockIDs[30], missBlockIDs[31]);
  }
}
