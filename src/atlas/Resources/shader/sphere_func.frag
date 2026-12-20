#include "geometry_ray.glslinc"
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
flat in vec4 color;
flat in vec3 sphere_center;
flat in float radius2;
#if defined(HAS_CLIP_PLANE) && EXTRA_CLIP_PLANE_COUNT > 0
in float atlas_extra_clip_distance[EXTRA_CLIP_PLANE_COUNT];
#endif
#ifdef DYNAMIC_MATERIAL_PROPERTY
flat in float va_material_shininess;
flat in vec4 va_material_specular;
#endif
#else
varying vec4 color;
varying vec3 sphere_center;
varying float radius2;
#ifdef DYNAMIC_MATERIAL_PROPERTY
varying float va_material_shininess;
varying vec4 va_material_specular;
#endif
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
  vec3 rayOrigin = atlasGeometryRay(gl_FragCoord.xy, geometry_pixels, geometry_projection,
                                    ortho, sphere_center.z, rayDirection);

  vec3 sphereVector = sphere_center - rayOrigin;
  float b = dot(sphereVector, rayDirection);

  float position = b * b + radius2 - dot(sphereVector, sphereVector);
#ifdef ANTI_ALIASING
  float delta = fwidth(position);
  float edgeAlpha = smoothstep(0.0, delta, position);
#endif
  if (position < 0.0)
    discard;

  float dist = b - sqrt(position);
  vec3 ipoint = dist * rayDirection + rayOrigin;
  vec2 clipZW = ipoint.z * projection_matrix[2].zw + projection_matrix[3].zw;

  float depth = 0.5 + 0.5 * clipZW.x / clipZW.y;

  if (depth <= 0.0)
    discard;

  if (depth >= 1.0)
    discard;

  fragDepth = depth;

  vec3 normalDirection = normalize(ipoint - sphere_center);

#ifdef DYNAMIC_MATERIAL_PROPERTY
  fragColor = apply_lighting_and_fog(scene_ambient, va_material_shininess, material_ambient, va_material_specular,
#ifdef ANTI_ALIASING
                                     normalDirection, ipoint, color, alpha * edgeAlpha);
#else
                                     normalDirection, ipoint, color, alpha);
#endif
#else
  fragColor = apply_lighting_and_fog(scene_ambient, material_shininess, material_ambient, material_specular,
#ifdef ANTI_ALIASING
                                     normalDirection, ipoint, color, alpha * edgeAlpha);
#else
                                     normalDirection, ipoint, color, alpha);
#endif
#endif

}
