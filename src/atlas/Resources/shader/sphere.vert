#if GLSL_VERSION >= 130
in vec4 attr_vertex;
#ifdef DYNAMIC_MATERIAL_PROPERTY
in vec4 attr_specular_shininess;
#endif
in vec4 attr_color;
in float attr_flags;
#else
attribute vec4 attr_vertex;
#ifdef DYNAMIC_MATERIAL_PROPERTY
attribute vec4 attr_specular_shininess;
#endif
attribute vec4 attr_color;
attribute float attr_flags;
#endif

uniform mat4 pos_transform = mat4(1.0);
uniform float size_scale = 1.0;
uniform mat4 view_matrix;
#include "geometry_ray.glslinc"
uniform vec4 geometry_pixels;
uniform vec4 geometry_projection;
uniform float ortho;
uniform mat4 projection_matrix;
#if GLSL_VERSION >= 130 && defined(HAS_CLIP_PLANE)
uniform vec4 clip_planes[CLIP_PLANE_COUNT];
#if CLIP_DISTANCE_COUNT > 0
out float gl_ClipDistance[CLIP_DISTANCE_COUNT];
#endif
#if EXTRA_CLIP_PLANE_COUNT > 0
out float atlas_extra_clip_distance[EXTRA_CLIP_PLANE_COUNT];
#endif
#endif

#if GLSL_VERSION >= 130
flat out vec4 color;
flat out vec3 sphere_center;
flat out float radius2;
#ifdef DYNAMIC_MATERIAL_PROPERTY
flat out float va_material_shininess;
flat out vec4 va_material_specular;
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

void main(void)
{
  float radius = attr_vertex.w * size_scale;

  vec2 flags = mod(floor(vec2(attr_flags/16.0, attr_flags)), 16.0);

  vec4 centerVertex = pos_transform * vec4(attr_vertex.xyz, 1.0);

  color = attr_color;

#ifdef DYNAMIC_MATERIAL_PROPERTY
  va_material_specular = vec4(attr_specular_shininess.xyz, 1.);
  va_material_shininess = attr_specular_shininess.w;
#endif
  radius2 = radius * radius;

  sphere_center = (view_matrix * centerVertex).xyz;
  gl_Position = atlasGeometryCorner(sphere_center, radius, sphere_center, radius, flags - 1.0,
                                    ortho, geometry_pixels, geometry_projection, projection_matrix);
#if defined(HAS_CLIP_PLANE)
#if GLSL_VERSION >= 130
#if CLIP_DISTANCE_COUNT > 0
  for (int i=0; i<CLIP_DISTANCE_COUNT; ++i)
    gl_ClipDistance[i] = dot(clip_planes[i], centerVertex);
#endif
#if EXTRA_CLIP_PLANE_COUNT > 0
  for (int i=0; i<EXTRA_CLIP_PLANE_COUNT; ++i)
    atlas_extra_clip_distance[i] = dot(clip_planes[CLIP_DISTANCE_COUNT + i], centerVertex);
#endif
#else
  gl_ClipVertex = centerVertex;
#endif   // version 130 or up
#endif  // has clipplane
}
