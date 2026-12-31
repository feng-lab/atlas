#include "volume_projection.glslinc"
#ifdef ATLAS_ANALYTIC_RAY_SETUP
#include "analytic_ray_segment.glslinc"
#endif

#if GLSL_VERSION < 130
uniform vec2 screen_dim_RCP;
#endif
uniform float sampling_rate;
#ifdef ISO
uniform float iso_value;
#endif
#ifdef LOCAL_MIP
uniform float local_MIP_threshold;
#endif
uniform float ze_to_zw_a;
uniform float ze_to_zw_b;

#ifndef ATLAS_ANALYTIC_RAY_SETUP
uniform sampler2DArray ray_entry_exit_tex_coord;
#endif

uniform sampler3D volume_1;
uniform vec3 volume_dimensions_1;
uniform sampler1D transfer_function_1;

#if GLSL_VERSION >= 330
layout(location = 0) out vec4 FragData0;
#elif GLSL_VERSION >= 130
out vec4 FragData0;  // call glBindFragDataLocation before linking
#else
#define FragData0 gl_FragData[0]
#endif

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

#ifdef DVR
float sampleDVRVoxel(vec3 startPos, vec3 exitPos, float t)
{
  vec3 samplePos = mix(startPos, exitPos, t);
#if GLSL_VERSION >= 130
  return textureLod(volume_1, samplePos, 0.0).r;
#else
  return texture3D(volume_1, samplePos).r;
#endif
}
#endif

void main()
{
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
    vec4 result = vec4(0.0);

#ifdef MIP
    float ch1V = 0.0;
#endif

    vec3 numVoxels = abs((exitRayPosition - startRayPosition) * volume_dimensions_1);
    float numVoxel = max(max(numVoxels.x, numVoxels.y), numVoxels.z);
    float stepSize = 1.0 / (sampling_rate * numVoxel);

    float currentRayLength = 0.0;
    float rayDepth = -1.0;
    bool finished = false;
#if defined(DVR) && GLSL_VERSION >= 130
    // Zero can be visible. Reuse its transfer color, but composite every sample.
    vec4 zeroColor = textureLod(transfer_function_1, 0.0, 0.0);
#endif
#ifdef DVR
    float pendingVoxel = sampleDVRVoxel(startRayPosition, exitRayPosition, currentRayLength);
#endif
    for (int loop0=0; !finished && loop0<255; loop0++) {
      for (int loop1=0; !finished && loop1<255; loop1++) {
        float nextT = currentRayLength + stepSize;
        float voxel;
#ifdef DVR
        // Overlap the next volume fetch with this sample's transfer lookup.
        // Keep the current position for first-hit depth, even across loop boundaries.
        voxel = pendingVoxel;
        if (nextT <= 1.0) {
          pendingVoxel = sampleDVRVoxel(startRayPosition, exitRayPosition, nextT);
        }
#else
        vec3 samplePos = mix(startRayPosition, exitRayPosition, currentRayLength);
#if GLSL_VERSION >= 130
        voxel = texture(volume_1, samplePos).r;
#else
        voxel = texture3D(volume_1, samplePos).r;
#endif
#endif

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
#if defined(DVR) && GLSL_VERSION >= 130
        vec4 color = voxel == 0.0 ? zeroColor : textureLod(transfer_function_1, voxel, 0.0);
#elif GLSL_VERSION >= 130
        vec4 color = texture(transfer_function_1, voxel);
#else
        vec4 color = texture1D(transfer_function_1, voxel);
#endif

        if (color.a > 0.0) {
          color.a = atlasRaySampleOpacity(color.a, sampling_rate);
          result = COMPOSITING(result, color, currentRayLength, rayDepth);
          if (result.a >= 1.0) {
            result.a = 1.0;
            finished = true;
          }
        }
#endif // MIP

        currentRayLength = nextT;
        finished = finished || (currentRayLength > 1.0);
      }
    }

#ifdef MIP
#if GLSL_VERSION >= 130
    result = texture(transfer_function_1, ch1V);
#else
    result = texture1D(transfer_function_1, ch1V);
#endif
#endif // MIP

#ifdef RESULT_OPAQUE
    result.a = 1.0;
#endif

    if (rayDepth >= 0.0) {
      float zeFront = entryTexCoordAndZ.w;
      float zeBack = exitTexCoordAndZ.w;
      gl_FragDepth = atlasVolumeDepth(mix(zeFront, zeBack, rayDepth), ze_to_zw_a, ze_to_zw_b);
    } else {
#ifdef RESULT_OPAQUE
      // No-hit silhouette (RESULT_OPAQUE): use exit depth so it occludes objects behind the
      // volume but does not hide geometry inside the volume footprint.
      gl_FragDepth = atlasVolumeDepth(exitTexCoordAndZ.w, ze_to_zw_a, ze_to_zw_b);
#else
      gl_FragDepth = 1.0;
#endif
    }

    result.rgb *= result.a;
    FragData0 = result;
  }
}
