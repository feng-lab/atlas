#include "geometry_ray.glslinc"
#include "cone_hit.glslinc"

#if defined(NO_CAPS)
const int CAPS_MODE = 0;
#elif defined(FLAT_CAPS)
const int CAPS_MODE = 1;
#elif defined(ROUND_CAPS)
const int CAPS_MODE = 2;
#elif defined(FLAT_BASE_CAP_ROUND_TOP_CAP)
const int CAPS_MODE = 3;
#else
const int CAPS_MODE = 4;
#endif

uniform vec4 geometry_pixels;
uniform vec4 geometry_projection;
uniform float ortho;

uniform vec4 scene_ambient;
uniform vec4 material_ambient;
uniform vec4 material_specular;
uniform float material_shininess;
uniform float alpha;
uniform mat4 projection_matrix;

#if GLSL_VERSION >= 130
flat in vec3 axis;
flat in vec3 base;
flat in vec3 top;
flat in vec3 U;
flat in vec3 V;
flat in vec3 cone_shape;
flat in vec4 color1;
flat in vec4 color2;
#if defined(HAS_CLIP_PLANE) && EXTRA_CLIP_PLANE_COUNT > 0
in float atlas_extra_clip_distance[EXTRA_CLIP_PLANE_COUNT];
#endif
#else
varying vec3 axis;
varying vec3 base;
varying vec3 top;
varying vec3 U;
varying vec3 V;
varying vec3 cone_shape;
varying vec4 color1;
varying vec4 color2;
#endif

vec4 apply_lighting_and_fog(const in vec4 sceneAmbient,
                            const in float materialShininess, const in vec4 materialAmbient, const in vec4 materialSpecular,
                            const in vec3 normalDirection, const in vec3 position, const in vec4 color, const in float alpha);

void fragment_func(out vec4 fragColor, out float fragDepth)
{
#if defined(HAS_CLIP_PLANE) && GLSL_VERSION >= 130 && EXTRA_CLIP_PLANE_COUNT > 0
  if (clip_planes_enabled) {
    for (int i = 0; i < EXTRA_CLIP_PLANE_COUNT; ++i) {
      if (atlas_extra_clip_distance[i] < 0.0)
        discard;
    }
  }
#endif
  vec3 rayDirection;
  vec3 point = atlasGeometryRay(gl_FragCoord.xy, geometry_pixels, geometry_projection,
                                ortho, 0.5 * (base.z + top.z), rayDirection);
  vec4 color;
  vec3 ipoint, normalDirection;
  float edgeAlpha;
  if (!atlasConeHit(point, rayDirection, base, top, mat3(U, V, axis), cone_shape, color1, color2,
                    CAPS_MODE, ipoint, normalDirection, color, edgeAlpha))
    discard;

  vec2 clipZW = ipoint.z * projection_matrix[2].zw + projection_matrix[3].zw;
  float depth = 0.5 + 0.5 * clipZW.x / clipZW.y;
  if (!(depth > 0.0 && depth < 1.0))
    discard;

  fragDepth = depth;
  fragColor = apply_lighting_and_fog(scene_ambient, material_shininess, material_ambient, material_specular,
                                     normalDirection, ipoint, color, alpha * edgeAlpha);
}
