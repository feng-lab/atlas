#version 450
#extension GL_GOOGLE_include_directive : require
#include "volume_projection.glslinc"

#include "include/bindless.glslinc"

#define ATLAS_ANALYTIC_MAX_CLIP_PLANES 6

// Ray modes: 0=DVR, 1=MIP, 2=ISO, 3=XRAY
layout(constant_id = 80) const int RAY_MODE = 0;
layout(constant_id = 81) const bool LOCAL_MIP = false;
layout(constant_id = 83) const int VOLUME_CHANNELS = 1;
layout(constant_id = 84) const uint VOLUME_COMPONENT = 0u;
layout(constant_id = 51) const bool RESULT_OPAQUE = false;

// Push constants for ray params
layout(push_constant) uniform RayParams {
  float sampling_rate;
  float iso_value;
  float local_MIP_threshold;
  float ze_to_zw_a;
  float ze_to_zw_b;

  uint ray_entry_exit_tex_coord;
  uint volume_1;
  uint first_visible;
  uvec4 transfer_functions;
} rp;

#include "include/analytic_ray_setup.glslinc"

layout(location = 0) out vec4 FragData0;

#include "volume_dvr.glslinc"
#include "include/packed_volume.glslinc"

vec4 compositeISO(vec4 curResult, vec4 color, float currentRayLength, inout float rayDepth)
{
  vec4 result = curResult;
  float epsilon = 0.02;
  if (color.a >= rp.iso_value - epsilon && color.a <= rp.iso_value + epsilon) {
    result = color;
    result.a = 1.0;
    rayDepth = currentRayLength;
  }
  return result;
}

vec4 compositeXRay(vec4 curResult, vec4 color, float currentRayLength, inout float rayDepth)
{
  if (rayDepth < 0.0) rayDepth = currentRayLength;
  return curResult + color;
}

float sampleDVRVoxel(vec3 startPos, vec3 exitPos, float t)
{
  vec3 samplePos = mix(startPos, exitPos, t);
  return textureLod(atlas_bindlessSampler3DLinearBorderZero(rp.volume_1), samplePos, 0.0)[VOLUME_COMPONENT];
}

void main()
{
  vec4 entryTexCoordAndZ;
  vec4 exitTexCoordAndZ;
  if (!atlasFetchRaySegment(entryTexCoordAndZ, exitTexCoordAndZ, gl_FragCoord.xy)) {
    discard;
  }
  vec3 startRayPosition = entryTexCoordAndZ.xyz;
  vec3 exitRayPosition  = exitTexCoordAndZ.xyz;

  vec4 result = vec4(0.0);
  float ch1V = 0.0;

  vec3 numVoxels =
    abs((exitRayPosition - startRayPosition) *
        vec3(textureSize(atlas_bindlessSampler3DLinearBorderZero(rp.volume_1), 0)));
  float numVoxel = max(max(numVoxels.x, numVoxels.y), numVoxels.z);
  float stepSize = 1.0 / (rp.sampling_rate * numVoxel);

  if (VOLUME_CHANNELS > 1) {
    tracePackedVolume(entryTexCoordAndZ, exitTexCoordAndZ, stepSize);
    return;
  }

  float currentRayLength = 0.0;
  float rayDepth = -1.0;
  bool finished = false;
  float pendingVoxel = 0.0;
  vec4 zeroColor = vec4(0.0);
  if (RAY_MODE == 0) {
    // Zero can be visible. Reuse its transfer color, but composite every sample.
    zeroColor = channelColor(rp.transfer_functions.x, 0.0);
    pendingVoxel = sampleDVRVoxel(startRayPosition, exitRayPosition, currentRayLength);
  }
  for (int loop0=0; !finished && loop0<255; ++loop0) {
    for (int loop1=0; !finished && loop1<255; ++loop1) {
      float nextT = currentRayLength + stepSize;
      float voxel;
      if (RAY_MODE == 0) {
        // Overlap the next volume fetch with this sample's transfer lookup.
        // Keep the current position for first-hit depth, even across loop boundaries.
        voxel = pendingVoxel;
        if (nextT <= 1.0) {
          pendingVoxel = sampleDVRVoxel(startRayPosition, exitRayPosition, nextT);
        }
      } else {
        vec3 samplePos = mix(startRayPosition, exitRayPosition, currentRayLength);
        voxel = texture(atlas_bindlessSampler3DLinearBorderZero(rp.volume_1), samplePos)[VOLUME_COMPONENT];
      }

      if (RAY_MODE == 1) { // MIP
        if (LOCAL_MIP) {
          if (voxel <= ch1V && ch1V >= rp.local_MIP_threshold) { finished = true; }
          else if (voxel > ch1V) { ch1V = voxel; rayDepth = currentRayLength; }
        } else {
          if (voxel > ch1V) { ch1V = voxel; rayDepth = currentRayLength; }
          finished = ch1V >= 1.0;
        }
      } else {
        vec4 color = RAY_MODE == 0 && voxel == 0.0 ? zeroColor : channelColor(rp.transfer_functions.x, voxel);
        if (color.a > 0.0) {
          color.a = atlasRaySampleOpacity(color.a, rp.sampling_rate);
          if (RAY_MODE == 2) result = compositeISO(result, color, currentRayLength, rayDepth);
          else if (RAY_MODE == 3) result = compositeXRay(result, color, currentRayLength, rayDepth);
          else result = compositeDVR(result, color, currentRayLength, rayDepth);
          if (result.a >= 1.0) { result.a = 1.0; finished = true; }
        }
      }

      currentRayLength = nextT;
      finished = finished || (currentRayLength > 1.0);
    }
  }

  if (RAY_MODE == 1) result = texture(atlas_bindlessSampler2DLinear(rp.transfer_functions.x), vec2(ch1V, 0.5));
  if (RESULT_OPAQUE) result.a = 1.0;

  // Depth
  if (rayDepth >= 0.0) {
    float zeFront = entryTexCoordAndZ.w;
    float zeBack  = exitTexCoordAndZ.w;
    gl_FragDepth = atlasVolumeDepth(mix(zeFront, zeBack, rayDepth), rp.ze_to_zw_a, rp.ze_to_zw_b);
  } else {
    // No-hit silhouette (RESULT_OPAQUE): use exit depth so it occludes objects behind the
    // volume but does not hide geometry inside the volume footprint.
    gl_FragDepth = RESULT_OPAQUE ? (atlasVolumeDepth(exitTexCoordAndZ.w, rp.ze_to_zw_a, rp.ze_to_zw_b)) : 1.0;
  }

  result.rgb *= result.a;
  FragData0 = result;
}
