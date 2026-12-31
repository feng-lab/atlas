#version 450
#extension GL_GOOGLE_include_directive : require
#include "volume_projection.glslinc"

layout(location = 0) out vec4 FragData0;
layout(location = 1) out vec4 FragData1;

#include "include/raycaster_common.glslinc"

// Whether to force opaque output (MIP opaque/local MIP opaque parity)
layout(constant_id = 51) const bool RESULT_OPAQUE = false;

// Empty pages contain zeros. Only skip them when a zero cannot affect the ray.
bool sampleEmptyBlock(uvec3 coord, uvec3 blockSize, uvec3 dimensions,
                      vec3 startRayPosition, vec3 exitRayPosition, float stepSize, float nextLevelT,
                      inout float t, inout bool finished, inout vec4 result, inout float rayDepth, float peak)
{
  if (RAY_MODE == 1 && LOCAL_MIP && peak >= rp.local_MIP_threshold) {
    finished = true;
    return false;
  }
  if (RAY_MODE != 1 && textureLod(atlas_bindlessSampler2DLinear(rp.transfer_function), vec2(0.0, 0.5), 0.0).a > 0.0) {
    AtlasBlockBounds bounds = atlasBlockBounds(coord, blockSize, dimensions, nextLevelT);
    for (int i = 0; i < atlasSamplesPerBlockPass; ++i) {
      compositeSample(0.0, t, result, rayDepth, finished);
      t = atlasNextRaySample(t, stepSize);
      if (finished || !atlasSampleInBlock(bounds, dimensions, startRayPosition, exitRayPosition, t)) {
        return false;
      }
    }
    return true;
  }
  t = atlasAdvancePastBlock(coord, blockSize, dimensions, startRayPosition, exitRayPosition, stepSize, nextLevelT, t);
  return false;
}

void main()
{
  if (pg.image_block_size.x == 0 || pg.image_block_size.y == 0 || pg.image_block_size.z == 0) {
    discard;
  }

  vec2 last = vec2(0.0);
  vec4 result = vec4(0.0);
  if (rp.first_round == 0u) {
    last = texelFetch(atlas_bindlessSampler2DNearest(rp.last_ray_depth_tex), ivec2(gl_FragCoord.xy), 0).xy;
    result = texelFetch(atlas_bindlessSampler2DNearest(rp.last_color_tex), ivec2(gl_FragCoord.xy), 0);
  }
  float currentRayLength = last.x;
  float rayDepth = last.y;
  if (currentRayLength > 1.0) { FragData0 = result; FragData1.xy = last; return; }
  if (currentRayLength == 0.0) { rayDepth = -1.0; }

  vec4 entryTexCoordAndZ;
  vec4 exitTexCoordAndZ;
  if (!atlasFetchRaySegment(entryTexCoordAndZ, exitTexCoordAndZ, gl_FragCoord.xy)) {
    discard;
  }
  vec3 startRayPosition = entryTexCoordAndZ.xyz;
  vec3 exitRayPosition  = exitTexCoordAndZ.xyz;

  float zeFront = entryTexCoordAndZ.w;
  float zeBack  = exitTexCoordAndZ.w;
  int curLevel = 0;
  vec2 pixelFootprint = atlasRayFootprint(zeFront, zeBack, pg.ze_to_screen_pixel_voxel_size);
  float nextLevelT = atlasLevelCrossing(curLevel, pixelFootprint);

  vec3 rayVector = exitRayPosition - startRayPosition;
  vec3 numVoxels = abs(rayVector * pg.levels[curLevel].image_dimensions.xyz);
  float stepSize = 1.0 / (rp.sampling_rate * max(max(numVoxels.x, numVoxels.y), numVoxels.z));

  uvec3 pageDirAddress = uvec3(0xFFFFFFFFu);
  uvec4 pageDirEntry   = uvec4(0xFFFFFFFFu);

  bool finished = false;
  bool hitMissedBlock = false;
  // With brick-entry LOD, an inner loop boundary inside a brick must
  // not select a page that discovery never requested.
  bool continueBrick = false;
  // A paused ray stores the four bytes of its peak in RGBA16. Rounding to
  // one channel could let a later equal sample replace the frontmost peak.
  float mipValue = 0.0;
  if (RAY_MODE == 1 && currentRayLength > 0.0) {
    mipValue = uintBitsToFloat(packUnorm4x8(result));
  }

  for (int loop0=0; !finished && loop0<255; ++loop0) {
    for (int loop1=0; !finished && loop1<255; ++loop1) {
      float desiredVoxelSize = atlasPixelFootprint(mix(zeFront, zeBack, currentRayLength), pg.ze_to_screen_pixel_voxel_size);
      while (curLevel + 1 < LEVEL_COUNT &&
             (SAMPLE_LOD_TRANSITIONS ? currentRayLength >= nextLevelT
                                     : !continueBrick && pg.levels[curLevel+1].voxel_world_size_pad.x <= desiredVoxelSize)) {
        ++curLevel;
        nextLevelT = atlasLevelCrossing(curLevel, pixelFootprint);
        if (pg.levels[curLevel].image_dimensions.x == 0 || pg.levels[curLevel].image_dimensions.y == 0 || pg.levels[curLevel].image_dimensions.z == 0) {
          discard;
        }
        numVoxels = abs(rayVector * pg.levels[curLevel].image_dimensions.xyz);
        stepSize = 1.0 / (rp.sampling_rate * max(max(numVoxels.x, numVoxels.y), numVoxels.z));
      }

      if (curLevel + 1 == LEVEL_COUNT) {
        sampleVolumeNoPaging(startRayPosition, exitRayPosition, stepSize,
                             currentRayLength, finished, result, rayDepth, mipValue);
        break;
      }

      vec3 voxelPosition = atlasResidentVoxelPosition(
        startRayPosition, exitRayPosition, currentRayLength, pg.levels[curLevel].image_dimensions.xyz);
      uvec3 voxelCoord = min(uvec3(voxelPosition), pg.levels[curLevel].image_dimensions.xyz - 1u);

      uvec3 pageTableCoord = voxelCoord / pg.image_block_size.xyz;
      uvec3 directoryCoord = pageTableCoord / pg.page_table_block_size.xyz;
      uvec3 curPageDirAddress = pg.levels[curLevel].page_directory_base.xyz + directoryCoord;
      if (curPageDirAddress != pageDirAddress) {
        pageDirAddress = curPageDirAddress;
        pageDirEntry = texelFetch(atlas_bindlessUSampler3DNearest(rp.page_directory), ivec3(pageDirAddress), 0);
      }
      uint pagingFlag = pageDirEntry.w;
      if (pagingFlag != 0u && pagingFlag != 40000u) {
        uvec4 pageTableEntry =
          texelFetch(atlas_bindlessUSampler3DNearest(rp.page_table_cache),
                     ivec3(pageDirEntry.xyz + (pageTableCoord % pg.page_table_block_size.xyz)),
                     0);
        pagingFlag = pageTableEntry.w;
        if (pagingFlag != 0u && pagingFlag != 40000u) {
          continueBrick = sampleBlock(pageTableEntry, curLevel, pageTableCoord, voxelPosition, voxelCoord,
                                      startRayPosition, exitRayPosition, stepSize, nextLevelT,
                                      currentRayLength, finished, result, rayDepth, mipValue);
        } else if (pagingFlag == 0u) {
          hitMissedBlock = true;
        } else { // EMPTY block
          continueBrick = sampleEmptyBlock(
            pageTableCoord, pg.image_block_size.xyz,
            pg.levels[curLevel].image_dimensions.xyz, startRayPosition, exitRayPosition,
            stepSize, nextLevelT, currentRayLength, finished, result, rayDepth, mipValue);
        }
      } else if (pagingFlag == 0u) {
        hitMissedBlock = true;
      } else { // EMPTY page directory
        continueBrick = sampleEmptyBlock(
          directoryCoord, pg.page_table_block_size.xyz * pg.image_block_size.xyz,
          pg.levels[curLevel].image_dimensions.xyz, startRayPosition, exitRayPosition,
          stepSize, nextLevelT, currentRayLength, finished, result, rayDepth, mipValue);
      }
      finished = finished || hitMissedBlock || (currentRayLength > 1.0);
    }
  }

  // On the last allowed round, a missing page ends the ray with the samples collected so far.
  if (hitMissedBlock && rp.final_round == 0u) {
    if (RAY_MODE == 1) FragData0 = unpackUnorm4x8(floatBitsToUint(mipValue));
    else FragData0 = result;
    // Write full vec4 to mirror GL and avoid undefined components
    FragData1 = vec4(currentRayLength, rayDepth, 0.0, 1.0);
    return;
  }

  if (RAY_MODE == 1) result = texture(atlas_bindlessSampler2DLinear(rp.transfer_function), vec2(mipValue, 0.5));
  // Force opaque alpha when requested
  if (RESULT_OPAQUE) {
    result.a = 1.0;
  }
  // Pre-multiplied alpha for blending path
  result.rgb *= result.a;

  float fragDepth;
  if (rayDepth >= 0.0) fragDepth = atlasVolumeDepth(mix(zeFront, zeBack, rayDepth), rp.ze_to_zw_a, rp.ze_to_zw_b);
  // No-hit silhouette (RESULT_OPAQUE): use exit depth so it occludes objects behind the
  // volume but does not hide geometry inside the volume footprint.
  else fragDepth = RESULT_OPAQUE ? (atlasVolumeDepth(zeBack, rp.ze_to_zw_a, rp.ze_to_zw_b)) : 1.0;

  FragData0 = result;
  FragData1 = vec4(atlasCompletedRay, fragDepth, 0.0, 1.0);
}
