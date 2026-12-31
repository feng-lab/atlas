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

#include "paged_image_sample.glslinc"

uniform float sampling_rate;
#ifdef ISO
uniform float iso_value;
#endif
#ifdef LOCAL_MIP
uniform float local_MIP_threshold;
#endif
uniform float ze_to_zw_a;
uniform float ze_to_zw_b;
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
uniform sampler2D last_color;

uniform sampler3D volume;
uniform sampler1D transfer_function;

layout(location = 0) out vec4 FragData0;
layout(location = 1) out vec4 FragData1;

#include "volume_dvr.glslinc"

vec4 compositeISO(in vec4 curResult, in vec4 color, in float currentRayLength, inout float rayDepth, in float isoValue)
{
  vec4 result = curResult;
  float epsilon = 0.02;
  if (color.a >= isoValue-epsilon && color.a <= isoValue+epsilon) {
    result = color;
    result.a = 1.0;
    rayDepth = currentRayLength;
  }
  return result;
}

vec4 compositeXRay(in vec4 curResult, in vec4 color, in float currentRayLength, inout float rayDepth)
{
  if (rayDepth < 0.0)
    rayDepth = currentRayLength;
  return curResult + color;
}

#ifdef SCREEN_SPACE_AUDIT_OUTPUT
float desiredVoxelSizeAtCurrentRayLength(in float zeFront, in float zeBack, in float currentRayLength)
{
  return atlasPixelFootprint(mix(zeFront, zeBack, currentRayLength), ze_to_screen_pixel_voxel_size);
}

void markAuditContribution(in float selectedVoxelSize,
                           in float desiredVoxelSize,
                           inout float contributingSampleCount,
                           inout float insufficientSampleCount,
                           inout float level0SampleCount,
                           inout float level0LimitedSampleCount,
                           in int selectedLevel)
{
  contributingSampleCount += 1.0;
  if (selectedLevel == 0) {
    level0SampleCount += 1.0;
  }
  if (selectedVoxelSize > desiredVoxelSize) {
    insufficientSampleCount += 1.0;
    if (selectedLevel == 0) {
      level0LimitedSampleCount += 1.0;
    }
  }
}
#endif

#ifdef MIP
void sampleVolume(in vec3 startRayPosition, in vec3 exitRayPosition, in float stepSize,
                  in float selectedVoxelSize, in float zeFront, in float zeBack,
                  inout float contributingSampleCount, inout float insufficientSampleCount,
                  inout float level0SampleCount, inout float level0LimitedSampleCount,
                  inout float currentRayLength, inout bool finished, inout float ch1V, inout float rayDepth)
#else
void sampleVolume(in vec3 startRayPosition, in vec3 exitRayPosition, in float stepSize,
                  in float selectedVoxelSize, in float zeFront, in float zeBack,
                  inout float contributingSampleCount, inout float insufficientSampleCount,
                  inout float level0SampleCount, inout float level0LimitedSampleCount,
                  inout float currentRayLength, inout bool finished, inout vec4 result, inout float rayDepth)
#endif
{
  for (int loop0=0; !finished && loop0<255; loop0++) {
    for (int loop1=0; !finished && loop1<255; loop1++) {
      vec3 samplePos = mix(startRayPosition, exitRayPosition, currentRayLength);

      float voxel = texture(volume, samplePos).r;

#ifdef MIP
#ifdef LOCAL_MIP
      if (voxel <= ch1V && ch1V >= local_MIP_threshold) {
        finished = true;
      } else if (voxel > ch1V) {
#ifdef SCREEN_SPACE_AUDIT_OUTPUT
        markAuditContribution(selectedVoxelSize,
                              desiredVoxelSizeAtCurrentRayLength(zeFront, zeBack, currentRayLength),
                              contributingSampleCount,
                              insufficientSampleCount,
                              level0SampleCount,
                              level0LimitedSampleCount,
                              /*selectedLevel=*/LEVEL_COUNT - 1);
#endif
        ch1V = voxel;
        rayDepth = currentRayLength;
      }
#else
      if (voxel > ch1V) {
#ifdef SCREEN_SPACE_AUDIT_OUTPUT
        markAuditContribution(selectedVoxelSize,
                              desiredVoxelSizeAtCurrentRayLength(zeFront, zeBack, currentRayLength),
                              contributingSampleCount,
                              insufficientSampleCount,
                              level0SampleCount,
                              level0LimitedSampleCount,
                              /*selectedLevel=*/LEVEL_COUNT - 1);
#endif
        ch1V = voxel;
        rayDepth = currentRayLength;
      }
      finished = ch1V >= 1.0;
#endif
#else
      vec4 color = texture(transfer_function, voxel);

      if (color.a > 0.0) {
        color.a = atlasRaySampleOpacity(color.a, sampling_rate);
        result = COMPOSITING(result, color, currentRayLength, rayDepth);
        if (result.a >= 1.0) {
          result.a = 1.0;
          finished = true;
        }
      }
#ifdef SCREEN_SPACE_AUDIT_OUTPUT
      if (atlasAuditContribution(color, result)) {
        markAuditContribution(selectedVoxelSize,
                              desiredVoxelSizeAtCurrentRayLength(zeFront, zeBack, currentRayLength),
                              contributingSampleCount,
                              insufficientSampleCount,
                              level0SampleCount,
                              level0LimitedSampleCount,
                              /*selectedLevel=*/LEVEL_COUNT - 1);
      }
#endif
#endif // MIP

      currentRayLength = atlasNextRaySample(currentRayLength, stepSize);
      finished = finished || (currentRayLength > 1.0);
    }
  }
}

#define EMPTY 40000U

#ifdef MIP
bool sampleBlock(in uvec4 pageTableEntry, in int curLevel, in uvec3 pageTableCoord,
                 in vec3 voxelPosition, in uvec3 voxelCoord,
                 in vec3 startRayPosition, in vec3 exitRayPosition, in float stepSize,
                 in float zeFront, in float zeBack,
                 inout float contributingSampleCount, inout float insufficientSampleCount,
                 inout float level0SampleCount, inout float level0LimitedSampleCount,
                 inout float currentRayLength, inout bool finished, inout float ch1V, inout float rayDepth)
#else
bool sampleBlock(in uvec4 pageTableEntry, in int curLevel, in uvec3 pageTableCoord,
                 in vec3 voxelPosition, in uvec3 voxelCoord,
                 in vec3 startRayPosition, in vec3 exitRayPosition, in float stepSize,
                 in float zeFront, in float zeBack,
                 inout float contributingSampleCount, inout float insufficientSampleCount,
                 inout float level0SampleCount, inout float level0LimitedSampleCount,
                 inout float currentRayLength, inout bool finished, inout vec4 result, inout float rayDepth)
#endif
{
  float selectedVoxelSize = voxel_world_sizes[curLevel];
  // The outer loop already selected this brick. Reuse its origin for bounds and addressing.
  uvec3 blockOrigin = pageTableCoord * image_block_size;

  for (int sampleIndex = 0; sampleIndex < atlasSamplesPerBlockPass; ++sampleIndex) {
    uvec3 localVoxel = voxelCoord - blockOrigin;
    if (finished || currentRayLength > 1.0 ||
        atlasOutsideBlock(voxelCoord, blockOrigin, localVoxel, image_block_size)) {
      break;
    }
    // Include visible zeros in the same per-sample audit as mapped voxels.
    float voxel = pageTableEntry.w == EMPTY ? 0.0 :
      atlasSamplePagedVoxel(pageTableEntry.xyz, voxelCoord, localVoxel, voxelPosition);

#ifdef MIP
#ifdef LOCAL_MIP
    if (voxel <= ch1V && ch1V >= local_MIP_threshold) {
      finished = true;
    } else if (voxel > ch1V) {
#ifdef SCREEN_SPACE_AUDIT_OUTPUT
      markAuditContribution(selectedVoxelSize,
                            desiredVoxelSizeAtCurrentRayLength(zeFront, zeBack, currentRayLength),
                            contributingSampleCount,
                            insufficientSampleCount,
                            level0SampleCount,
                            level0LimitedSampleCount,
                            curLevel);
#endif
      ch1V = voxel;
      rayDepth = currentRayLength;
    }
#else
    if (voxel > ch1V) {
#ifdef SCREEN_SPACE_AUDIT_OUTPUT
      markAuditContribution(selectedVoxelSize,
                            desiredVoxelSizeAtCurrentRayLength(zeFront, zeBack, currentRayLength),
                            contributingSampleCount,
                            insufficientSampleCount,
                            level0SampleCount,
                            level0LimitedSampleCount,
                            curLevel);
#endif
      ch1V = voxel;
      rayDepth = currentRayLength;
    }
    finished = ch1V >= 1.;
#endif
#else
    vec4 color = texture(transfer_function, voxel);

    if (color.a > 0.0) {
      color.a = atlasRaySampleOpacity(color.a, sampling_rate);
      result = COMPOSITING(result, color, currentRayLength, rayDepth);
      if (result.a >= 1.0) {
        result.a = 1.0;
        finished = true;
      }
    }
#ifdef SCREEN_SPACE_AUDIT_OUTPUT
    if (atlasAuditContribution(color, result)) {
      markAuditContribution(selectedVoxelSize,
                            desiredVoxelSizeAtCurrentRayLength(zeFront, zeBack, currentRayLength),
                            contributingSampleCount,
                            insufficientSampleCount,
                            level0SampleCount,
                            level0LimitedSampleCount,
                            curLevel);
    }
#endif
#endif // MIP
    currentRayLength = atlasNextRaySample(currentRayLength, stepSize);
#ifdef ATLAS_SAMPLE_LOD_TRANSITIONS
    if (currentRayLength >= atlasNextLevelT) {
      break;
    }
#endif

    voxelPosition = atlasResidentVoxelPosition(
      startRayPosition, exitRayPosition, currentRayLength, image_dimensions[curLevel]);
    voxelCoord = min(uvec3(voxelPosition), image_dimensions[curLevel] - 1u);
  }
  return currentRayLength < atlasNextLevelT &&
         !atlasOutsideBlock(voxelCoord, blockOrigin, voxelCoord - blockOrigin, image_block_size);
}

#define UNMAPPED 0U
#define UINTMAX 4294967295U

void main()
{
  vec2 lastRayDepth = vec2(0.0);
  vec4 result = vec4(0.0);
  if (!first_round) {
    lastRayDepth = texelFetch(last_ray_depth, ivec2(gl_FragCoord.xy), 0).xy;
    result = texelFetch(last_color, ivec2(gl_FragCoord.xy), 0);
  }
  float currentRayLength = lastRayDepth.x;
  float rayDepth = lastRayDepth.y;
  if (currentRayLength > 1.0) {
    FragData0 = result;
    FragData1.xy = lastRayDepth;
    return;
  }
  if (currentRayLength == 0.0) {
    rayDepth = -1.0;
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
#ifdef MIP
    float ch1V = result.r;
#endif
#ifdef SCREEN_SPACE_AUDIT_OUTPUT
    float contributingSampleCount = result.r;
    float insufficientSampleCount = result.g;
    float level0SampleCount = result.b;
    float level0LimitedSampleCount = result.a;
#else
    float contributingSampleCount = 0.0;
    float insufficientSampleCount = 0.0;
    float level0SampleCount = 0.0;
    float level0LimitedSampleCount = 0.0;
#endif

    float zeFront = entryTexCoordAndZ.w;
    float zeBack = exitTexCoordAndZ.w;
    int curLevel = 0;
#ifdef ATLAS_SAMPLE_LOD_TRANSITIONS
    vec2 pixelFootprint = atlasRayFootprint(zeFront, zeBack, ze_to_screen_pixel_voxel_size);
    atlasNextLevelT = atlasLevelCrossing(curLevel, pixelFootprint);
#endif

    vec3 rayVector = exitRayPosition - startRayPosition;
    vec3 numVoxels = abs(rayVector * image_dimensions[curLevel]);
    float stepSize = 1.0 / (sampling_rate * max(max(numVoxels.x, numVoxels.y), numVoxels.z));

    uvec3 pageDirAddress = uvec3(UINTMAX,UINTMAX,UINTMAX);
    uvec4 pageDirEntry = uvec4(UINTMAX,UINTMAX,UINTMAX,UINTMAX);

    bool finished = false;
    bool hitMissedBlock = false;
    // With brick-entry LOD, an inner loop boundary inside a brick must
    // not select a page that discovery never requested.
    bool continueBrick = false;
#ifdef MIP
    const bool sampleZeros = false;
#else
    bool sampleZeros = textureLod(transfer_function, 0.0, 0.0).a > 0.0;
#endif
    for (int loop0=0; !finished && loop0<255; loop0++) {
      for (int loop1=0; !finished && loop1<255; loop1++) {
#ifdef ATLAS_SAMPLE_LOD_TRANSITIONS
        while (curLevel + 1 < LEVEL_COUNT && currentRayLength >= atlasNextLevelT) {
#else
        float desiredVoxelSize = atlasPixelFootprint(mix(zeFront, zeBack, currentRayLength), ze_to_screen_pixel_voxel_size);
        while (!continueBrick && curLevel + 1 < LEVEL_COUNT && voxel_world_sizes[curLevel + 1] <= desiredVoxelSize) {
#endif
          ++curLevel;
#ifdef ATLAS_SAMPLE_LOD_TRANSITIONS
          atlasNextLevelT = atlasLevelCrossing(curLevel, pixelFootprint);
#endif
          numVoxels = abs(rayVector * image_dimensions[curLevel]);
          stepSize = 1.0 / (sampling_rate * max(max(numVoxels.x, numVoxels.y), numVoxels.z));
        }

        if (curLevel + 1 == LEVEL_COUNT) {
#ifdef MIP
          sampleVolume(startRayPosition,
                       exitRayPosition,
                       stepSize,
                       voxel_world_sizes[curLevel],
                       zeFront,
                       zeBack,
                       contributingSampleCount,
                       insufficientSampleCount,
                       level0SampleCount,
                       level0LimitedSampleCount,
                       currentRayLength,
                       finished,
                       ch1V,
                       rayDepth);
#else
          sampleVolume(startRayPosition,
                       exitRayPosition,
                       stepSize,
                       voxel_world_sizes[curLevel],
                       zeFront,
                       zeBack,
                       contributingSampleCount,
                       insufficientSampleCount,
                       level0SampleCount,
                       level0LimitedSampleCount,
                       currentRayLength,
                       finished,
                       result,
                       rayDepth);
#endif
          break;
        }

        vec3 voxelPosition = atlasResidentVoxelPosition(
          startRayPosition, exitRayPosition, currentRayLength, image_dimensions[curLevel]);
        uvec3 voxelCoord = min(uvec3(voxelPosition), image_dimensions[curLevel] - 1u);

        uvec3 pageTableCoord = voxelCoord / image_block_size;
        uvec3 directoryCoord = pageTableCoord / page_table_block_size;
        uvec3 curPageDirAddress = page_directory_bases[curLevel] + directoryCoord;
        if (curPageDirAddress != pageDirAddress) {
          pageDirAddress = curPageDirAddress;
          pageDirEntry = texelFetch(page_directory, ivec3(pageDirAddress), 0);
        }
        continueBrick = false;
        uint pagingFlag = pageDirEntry.w;
        if (pagingFlag != UNMAPPED && (pagingFlag != EMPTY || sampleZeros)) {
          uvec4 pageTableEntry = pageDirEntry;
          if (pagingFlag != EMPTY) {
            pageTableEntry = texelFetch(page_table_cache, ivec3(pageDirEntry.xyz + pageTableCoord % page_table_block_size), 0);
          }
          pagingFlag = pageTableEntry.w;
          if (pagingFlag != UNMAPPED && (pagingFlag != EMPTY || sampleZeros)) {
#ifdef MIP
            continueBrick = sampleBlock(pageTableEntry, curLevel, pageTableCoord, voxelPosition, voxelCoord,
                                        startRayPosition, exitRayPosition, stepSize,
                                        zeFront, zeBack,
                                        contributingSampleCount, insufficientSampleCount,
                                        level0SampleCount, level0LimitedSampleCount,
                                        currentRayLength, finished, ch1V, rayDepth);
#else
            continueBrick = sampleBlock(pageTableEntry, curLevel, pageTableCoord, voxelPosition, voxelCoord,
                                        startRayPosition, exitRayPosition, stepSize,
                                        zeFront, zeBack,
                                        contributingSampleCount, insufficientSampleCount,
                                        level0SampleCount, level0LimitedSampleCount,
                                        currentRayLength, finished, result, rayDepth);
#endif
          } else if (pagingFlag == UNMAPPED) {
            hitMissedBlock = true;
          } else {
            currentRayLength = atlasAdvancePastBlock(
              pageTableCoord, image_block_size,
              image_dimensions[curLevel], startRayPosition, exitRayPosition,
              stepSize, atlasNextLevelT, currentRayLength);
          }
        } else if (pagingFlag == UNMAPPED) {
          hitMissedBlock = true;
        } else {
          currentRayLength = atlasAdvancePastBlock(
            directoryCoord, page_table_block_size * image_block_size,
            image_dimensions[curLevel], startRayPosition, exitRayPosition,
            stepSize, atlasNextLevelT, currentRayLength);
        }

#ifdef LOCAL_MIP
        // As in the production shader, a zero ends a qualifying local peak.
        finished = finished || (pagingFlag == EMPTY && ch1V >= local_MIP_threshold);
#endif
        finished = finished || hitMissedBlock || (currentRayLength > 1.0);
      }
    }

    if (hitMissedBlock) {
#ifdef SCREEN_SPACE_AUDIT_OUTPUT
      FragData0 = vec4(contributingSampleCount, insufficientSampleCount, level0SampleCount, level0LimitedSampleCount);
#else
#ifdef MIP
#ifdef RAW_MIP_OUTPUT
      FragData0 = vec4(ch1V, ch1V, ch1V, 1.0);
#else
      FragData0.x = ch1V;
#endif
#else
      FragData0 = result;
#endif
#endif
      FragData1 = vec4(currentRayLength, rayDepth, 0.0, 1.0);
      return;
    }

#ifdef MIP
#ifdef SCREEN_SPACE_AUDIT_OUTPUT
    result = vec4(contributingSampleCount, insufficientSampleCount, level0SampleCount, level0LimitedSampleCount);
#else
#ifdef RAW_MIP_OUTPUT
    result = vec4(ch1V, ch1V, ch1V, 1.0);
#else
    result = texture(transfer_function, ch1V);
#endif
#endif
#elif defined(SCREEN_SPACE_AUDIT_OUTPUT)
    result = vec4(contributingSampleCount, insufficientSampleCount, level0SampleCount, level0LimitedSampleCount);
#endif

#ifndef SCREEN_SPACE_AUDIT_OUTPUT
#ifdef RESULT_OPAQUE
    result.a = 1.0;
#endif
#endif

    float fragDepth;
    if (rayDepth >= 0.0) {
      fragDepth = atlasVolumeDepth(mix(zeFront, zeBack, rayDepth), ze_to_zw_a, ze_to_zw_b);
    } else {
#ifdef RESULT_OPAQUE
      fragDepth = atlasVolumeDepth(zeBack, ze_to_zw_a, ze_to_zw_b);
#else
      fragDepth = 1.0;
#endif
    }

#ifndef SCREEN_SPACE_AUDIT_OUTPUT
    result.rgb *= result.a;
#endif
    FragData0 = result;
    FragData1 = vec4(atlasCompletedRay, fragDepth, 0.0, 1.0);
  }
}
