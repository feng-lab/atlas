// note: this shader requires that base radius is smaller than top radius

#if GLSL_VERSION >= 130
in vec4 attr_origin;    // base location + base radius
in vec4 attr_axis;      // axis (= top - base) + top radius
in float attr_flags;
in vec4 attr_color;
in vec4 attr_color2;
#else
attribute vec4 attr_origin;    // base location + base radius
attribute vec4 attr_axis;      // axis (= top - base) + top radius
attribute float attr_flags;
attribute vec4 attr_color;
attribute vec4 attr_color2;
#endif

uniform float size_scale = 1.0;
uniform mat4 pos_transform = mat4(1.0);
uniform mat4 view_matrix;
#include "geometry_ray.glslinc"
uniform vec4 geometry_pixels;
uniform vec4 geometry_projection;
uniform float ortho;
uniform mat4 projection_matrix;
uniform mat3 normal_matrix;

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
flat out vec3 axis;
flat out vec3 base;
flat out vec3 top;
flat out vec3 U;
flat out vec3 V;
flat out vec3 cone_shape;
#define bradius cone_shape.x
#define tradius cone_shape.y
#define height cone_shape.z
flat out vec4 color1;
flat out vec4 color2;
#else
varying vec3 axis;
varying vec3 base;
varying vec3 top;
varying vec3 U;
varying vec3 V;
varying vec3 cone_shape;
#define bradius cone_shape.x
#define tradius cone_shape.y
#define height cone_shape.z
varying vec4 color1;
varying vec4 color2;
#endif

void main(void)
{
  bradius = size_scale * attr_origin.w;
  tradius = size_scale * attr_axis.w;

  color1 = attr_color;
  color2 = attr_color2;

  vec2 flags = mod(floor(vec2(attr_flags/16.0, attr_flags)), 16.0);

  vec3 scaledOrigin = (pos_transform * vec4(attr_origin.xyz, 1.0)).xyz;
  vec3 scaledTop = (pos_transform * vec4(attr_origin.xyz + attr_axis.xyz, 1.0)).xyz;
  vec3 scaledAxis = scaledTop - scaledOrigin;

  height = length(scaledAxis);

  vec3 h = normalize(scaledAxis);

  axis = normalize(normal_matrix * h);

  // u, v, h is local system of coordinates
  vec3 u = cross(h, vec3(1.0, 0.0, 0.0));
  if (dot(u,u) < 0.001)
    u = cross(h, vec3(0.0, 1.0, 0.0));
  u = normalize(u);
  vec3 v = normalize(cross(u, h));

  // transform to modelview coordinates
  U = normalize(normal_matrix * u);
  V = normalize(normal_matrix * v);

  base = (view_matrix * vec4(scaledOrigin, 1.0)).xyz;
  top = (view_matrix * vec4(scaledOrigin + scaledAxis, 1.0)).xyz;
  gl_Position = atlasGeometryCorner(base, bradius, top, tradius, 2.0 * flags - 1.0,
                                    ortho, geometry_pixels, geometry_projection, projection_matrix);
#if defined(HAS_CLIP_PLANE)
#if GLSL_VERSION >= 130
  vec4 clipVertex = vec4(scaledOrigin + scaledAxis * .5, 1.0);
#if CLIP_DISTANCE_COUNT > 0
  for (int i=0; i<CLIP_DISTANCE_COUNT; ++i)
    gl_ClipDistance[i] = dot(clip_planes[i], clipVertex);
#endif
#if EXTRA_CLIP_PLANE_COUNT > 0
  for (int i=0; i<EXTRA_CLIP_PLANE_COUNT; ++i)
    atlas_extra_clip_distance[i] = dot(clip_planes[CLIP_DISTANCE_COUNT + i], clipVertex);
#endif
#else
  gl_ClipVertex = vec4(scaledOrigin + scaledAxis * 0.5, 1.0);
#endif   // version 130 or up
#endif  // has clipplane
}
