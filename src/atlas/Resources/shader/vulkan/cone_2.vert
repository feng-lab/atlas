#version 450
#extension GL_GOOGLE_include_directive : require

// Attributes
layout(location = 0) in mat4 attr_origin; // base.xyz, base radius
layout(location = 4) in mat4 attr_axis;   // axis.xyz, top radius
layout(location = 8) in mat4 attr_color1;
layout(location = 12) in mat4 attr_color2;

// Varyings (match cone_func.glslinc expectations)
layout(location = 0) flat out vec4 v_color1;
layout(location = 1) flat out vec4 v_color2;
layout(location = 3) flat out vec3 v_axis;
layout(location = 4) flat out vec3 v_base;
layout(location = 5) flat out vec3 v_top;
layout(location = 6) flat out vec3 v_U;
layout(location = 7) flat out vec3 v_V;
layout(location = 8) flat out vec3 v_shape; // bradius, tradius, height

#include "include/matrices_material.glslinc"
#include "include/quad_clip.glslinc"
#include "geometry_ray.glslinc"


void main()
{
  int lane = gl_VertexIndex / 4;
  if (atlasQuadPadding(lane)) {
    gl_Position = vec4(0.0, 0.0, 2.0, 1.0);
    return;
  }

  // Match GL path: radii scale with global size scale
  vec4 origin = atlasQuadRecord(attr_origin, lane);
  vec4 axis = atlasQuadRecord(attr_axis, lane);
  float bradius = origin.w * xo.parameters.x;
  float tradius = axis.w   * xo.parameters.x;

  v_color1 = atlasQuadRecord(attr_color1, lane);
  v_color2 = atlasQuadRecord(attr_color2, lane);

  // Transform endpoints into object space scaled by coord transform
  vec3 scaledOrigin = (xo.pos_transform * vec4(origin.xyz, 1.0)).xyz;
  vec3 scaledTopPos = (xo.pos_transform * vec4(origin.xyz + axis.xyz, 1.0)).xyz;
  vec3 scaledAxis   = scaledTopPos - scaledOrigin;
  if (atlasQuadOutsideCuts(vec4(scaledOrigin + scaledAxis * 0.5, 1.0))) {
    gl_Position = vec4(0.0, 0.0, 2.0, 1.0);
    return;
  }

  float height = length(scaledAxis);

  // Local frame (u, v, h)
  vec3 h = normalize(scaledAxis);
  mat3 view_normal_matrix = compute_view_normal_matrix();
  v_axis = normalize(view_normal_matrix * h);

  vec3 u = cross(h, vec3(1.0, 0.0, 0.0));
  if (dot(u, u) < 0.001) u = cross(h, vec3(0.0, 1.0, 0.0));
  u = normalize(u);
  vec3 v = normalize(cross(u, h));

  v_U = normalize(view_normal_matrix * u);
  v_V = normalize(view_normal_matrix * v);

  // Base/top in eye space
  v_base = (xf.view_matrix * vec4(scaledOrigin, 1.0)).xyz;
  v_top  = (xf.view_matrix * vec4(scaledOrigin + scaledAxis, 1.0)).xyz;

  v_shape = vec3(bradius, tradius, height);
  gl_Position = atlasGeometryCorner(v_base, bradius, v_top, tradius, atlasQuadCorner(),
                                    xf.parameters.y, xo.geometry_pixels, xf.geometry_projection, xf.projection_matrix);
}
