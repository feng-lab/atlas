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
uniform bool final_round;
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

#ifndef MIP
void compositeSample(float voxel, float t, inout vec4 result, inout float rayDepth, inout bool finished)
{
  vec4 color = textureLod(transfer_function, voxel, 0.0);
  if (color.a > 0.0) {
    color.a = atlasRaySampleOpacity(color.a, sampling_rate);
    result = COMPOSITING(result, color, t, rayDepth);
    if (result.a >= 1.0) {
      result.a = 1.0;
      finished = true;
    }
  }
}
#endif

#ifdef MIP
void sampleVolume(in vec3 startRayPosition, in vec3 exitRayPosition, in float stepSize,
  inout float currentRayLength, inout bool finished, inout float ch1V, inout float rayDepth)
#else
void sampleVolume(in vec3 startRayPosition, in vec3 exitRayPosition, in float stepSize,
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
        ch1V = voxel;
        rayDepth = currentRayLength;
      }
#else
      if (voxel > ch1V) {
        ch1V = voxel;
        rayDepth = currentRayLength;
      }
      finished = ch1V >= 1.0;
#endif
#else
      compositeSample(voxel, currentRayLength, result, rayDepth, finished);
#endif // MIP

      currentRayLength = atlasNextRaySample(currentRayLength, stepSize);
      finished = finished || (currentRayLength > 1.0);
    }
  }
}

#ifdef MIP
bool sampleBlock(in uvec4 pageTableEntry, in int curLevel, in uvec3 pageTableCoord,
  in vec3 samplePos, in uvec3 voxelCoord,
  in vec3 startRayPosition, in vec3 exitRayPosition, in float stepSize,
  inout float currentRayLength, inout bool finished, inout float ch1V, inout float rayDepth)
#else
bool sampleBlock(in uvec4 pageTableEntry, in int curLevel, in uvec3 pageTableCoord,
  in vec3 samplePos, in uvec3 voxelCoord,
  in vec3 startRayPosition, in vec3 exitRayPosition, in float stepSize,
  inout float currentRayLength, inout bool finished, inout vec4 result, inout float rayDepth)
#endif
{
  // The outer loop already selected this brick. Reuse its origin for bounds and addressing.
  uvec3 blockOrigin = pageTableCoord * image_block_size;

#if defined(DVR) && defined(ATLAS_PAGED_HARDWARE)
  float pendingT = -1.0;
  float pendingVoxel = 0.0;
#endif
  for (int sampleIndex = 0; sampleIndex < atlasSamplesPerBlockPass; ++sampleIndex) {
    uvec3 localVoxel = voxelCoord - blockOrigin;
    if (finished || currentRayLength > 1.0 ||
        atlasOutsideBlock(voxelCoord, blockOrigin, localVoxel, image_block_size)) {
      break;
    }
    float voxel = atlasSamplePagedVoxel(pageTableEntry.xyz, voxelCoord, localVoxel,
                                        samplePos * image_dimensions[curLevel]);

#ifdef MIP
#ifdef LOCAL_MIP
    if (voxel <= ch1V && ch1V >= local_MIP_threshold) {
      finished = true;
    } else if (voxel > ch1V) {
      ch1V = voxel;
      rayDepth = currentRayLength;
    }
#else
    if (voxel > ch1V) {
      ch1V = voxel;
      rayDepth = currentRayLength;
    }
    finished = ch1V >= 1.;
#endif
#elif defined(DVR) && defined(ATLAS_PAGED_HARDWARE)
    // Overlap this voxel fetch with the previous sample's transfer lookup.
    // Keep each voxel's original ray position for first-hit depth.
    if (sampleIndex > 0) {
      compositeSample(pendingVoxel, pendingT, result, rayDepth, finished);
    }
    pendingVoxel = voxel;
    pendingT = currentRayLength;
#else
    compositeSample(voxel, currentRayLength, result, rayDepth, finished);
#endif // MIP
    currentRayLength = atlasNextRaySample(currentRayLength, stepSize);
#ifdef ATLAS_SAMPLE_LOD_TRANSITIONS
    if (currentRayLength >= atlasNextLevelT) {
      break;
    }
#endif

    samplePos = mix(startRayPosition, exitRayPosition, currentRayLength);
    voxelCoord = clamp(uvec3(samplePos * image_dimensions[curLevel]), uvec3(0, 0, 0), image_dimensions[curLevel] - 1u);
  }

#if defined(DVR) && defined(ATLAS_PAGED_HARDWARE)
  // Flush before any brick, level or pass boundary, unless the ray saturated.
  if (!finished && pendingT >= 0.0) {
    compositeSample(pendingVoxel, pendingT, result, rayDepth, finished);
  }
#endif
  return currentRayLength < atlasNextLevelT &&
         !atlasOutsideBlock(voxelCoord, blockOrigin, voxelCoord - blockOrigin, image_block_size);
}

#define UNMAPPED 0U
#define EMPTY 40000U
#define UINTMAX 4294967295U

#ifdef MIP
// Keep the exact peak across paging rounds so equal samples retain the first
// depth. GLSL 3.30 needs explicit byte conversion for the RGBA16 accumulator.
vec4 encodeMipPeak(float peak)
{
  uvec4 bytes = (uvec4(floatBitsToUint(peak)) >> uvec4(0, 8, 16, 24)) & 255u;
  return vec4(bytes) / 255.0;
}

float decodeMipPeak(vec4 value)
{
  uvec4 bytes = uvec4(round(value * 255.0));
  return uintBitsToFloat(bytes.x | (bytes.y << 8u) | (bytes.z << 16u) | (bytes.w << 24u));
}
#endif

// Empty pages contain zeros. Only skip them when a zero cannot affect the ray.
bool sampleEmptyBlock(uvec3 coord, uvec3 blockSize, uvec3 dimensions,
                      vec3 startRayPosition, vec3 exitRayPosition, float stepSize, float nextLevelT,
                      inout float t, inout bool finished, inout vec4 result, inout float rayDepth, float peak)
{
#ifdef LOCAL_MIP
  if (peak >= local_MIP_threshold) {
    finished = true;
    return false;
  }
#endif
#ifndef MIP
  if (textureLod(transfer_function, 0.0, 0.0).a > 0.0) {
    uvec3 origin = coord * blockSize;
    uvec3 extent = min(blockSize, dimensions - origin);
    for (int i = 0; i < atlasSamplesPerBlockPass; ++i) {
      compositeSample(0.0, t, result, rayDepth, finished);
      t = atlasNextRaySample(t, stepSize);
      if (finished || !atlasSampleInBlock(origin, extent, dimensions, startRayPosition, exitRayPosition, nextLevelT, t)) {
        return false;
      }
    }
    return true;
  }
#endif
  t = atlasAdvancePastBlock(coord, blockSize, dimensions, startRayPosition, exitRayPosition, stepSize, nextLevelT, t);
  return false;
}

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
    float ch1V = currentRayLength > 0.0 ? decodeMipPeak(result) : 0.0;
#else
    const float ch1V = 0.0;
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

    // float rayDepth = -1.0;

    uvec3 pageDirAddress = uvec3(UINTMAX,UINTMAX,UINTMAX);
    uvec4 pageDirEntry = uvec4(UINTMAX,UINTMAX,UINTMAX,UINTMAX);

    bool finished = false;
    bool hitMissedBlock = false;
    // With brick-entry LOD, an inner loop boundary inside a brick must
    // not select a page that discovery never requested.
    bool continueBrick = false;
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
          sampleVolume(startRayPosition, exitRayPosition, stepSize,
                       currentRayLength, finished, ch1V, rayDepth);
#else
          sampleVolume(startRayPosition, exitRayPosition, stepSize,
                       currentRayLength, finished, result, rayDepth);
#endif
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
        uint pagingFlag = pageDirEntry.w;
        if (pagingFlag != UNMAPPED && pagingFlag != EMPTY) {
          uvec4 pageTableEntry = texelFetch(page_table_cache, ivec3(pageDirEntry.xyz + pageTableCoord % page_table_block_size), 0);
          pagingFlag = pageTableEntry.w;
          if (pagingFlag != UNMAPPED && pagingFlag != EMPTY) {
#ifdef MIP
            continueBrick = sampleBlock(pageTableEntry, curLevel, pageTableCoord, samplePos, voxelCoord,
              startRayPosition, exitRayPosition, stepSize,
              currentRayLength, finished, ch1V, rayDepth);
#else
            continueBrick = sampleBlock(pageTableEntry, curLevel, pageTableCoord, samplePos, voxelCoord,
              startRayPosition, exitRayPosition, stepSize,
              currentRayLength, finished, result, rayDepth);
#endif
          } else if (pagingFlag == UNMAPPED) { // unmapped block
            hitMissedBlock = true;
          } else { // empty block
            continueBrick = sampleEmptyBlock(
              pageTableCoord, image_block_size,
              image_dimensions[curLevel], startRayPosition, exitRayPosition,
              stepSize, atlasNextLevelT, currentRayLength, finished, result, rayDepth, ch1V);
          }
        } else if (pagingFlag == UNMAPPED) { // unmapped page directory
          hitMissedBlock = true;
        } else { // empty page directory
          continueBrick = sampleEmptyBlock(
            directoryCoord, page_table_block_size * image_block_size,
            image_dimensions[curLevel], startRayPosition, exitRayPosition,
            stepSize, atlasNextLevelT, currentRayLength, finished, result, rayDepth, ch1V);
        }

        finished = finished || hitMissedBlock || (currentRayLength > 1.0);
      }
    }

    // On the last allowed round, a missing page ends the ray with the samples collected so far.
    if (hitMissedBlock && !final_round) {
#ifdef MIP
      FragData0 = encodeMipPeak(ch1V);
#else
      FragData0 = result;
#endif
      // Write full vec4 to avoid undefined blend artifacts if state leaks
      FragData1 = vec4(currentRayLength, rayDepth, 0.0, 1.0);
      return;
    }

#ifdef MIP
    result = texture(transfer_function, ch1V);
#endif // MIP

#ifdef RESULT_OPAQUE
    result.a = 1.0;
#endif

    float fragDepth;
    if (rayDepth >= 0.0) {
      fragDepth = atlasVolumeDepth(mix(zeFront, zeBack, rayDepth), ze_to_zw_a, ze_to_zw_b);
    } else {
#ifdef RESULT_OPAQUE
      // No-hit silhouette (RESULT_OPAQUE): use exit depth so it occludes objects behind the
      // volume but does not hide geometry inside the volume footprint.
      fragDepth = atlasVolumeDepth(zeBack, ze_to_zw_a, ze_to_zw_b);
#else
      fragDepth = 1.0;
#endif
    }

    result.rgb *= result.a;
    FragData0 = result;
    FragData1 = vec4(atlasCompletedRay, fragDepth, 0.0, 1.0);
  }
}
