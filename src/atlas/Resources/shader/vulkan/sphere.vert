#version 450

// Attributes
layout(location = 0) in vec4 attr_vertex; // xyz center, w radius
layout(location = 1) in vec4 attr_color;
layout(location = 2) in float attr_flags;
layout(location = 3) in vec4 attr_specular_shininess; // xyz specular, w shininess

// Varyings
layout(location = 0) flat out vec4 v_color;
layout(location = 1) flat out vec3 v_sphere_center;
layout(location = 2) flat out float v_radius2;
layout(location = 4) flat out vec4 v_material_specular; // .w packs shininess when dynamic

#include "include/matrices_material.glslinc"
#include "include/quad_clip.glslinc"
#include "geometry_ray.glslinc"


layout(constant_id = 60) const bool USE_DYNAMIC_MATERIAL = false;

void main()
{
  float radius = attr_vertex.w * xo.parameters.x;

  vec2 flags = mod(floor(vec2(attr_flags / 16.0, attr_flags)), 16.0);

  vec4 centerVertex = xo.pos_transform * vec4(attr_vertex.xyz, 1.0);
  if (atlasQuadOutsideCuts(centerVertex)) {
    gl_Position = vec4(0.0, 0.0, 2.0, 1.0);
    return;
  }
  v_color = attr_color;
  v_radius2 = radius * radius;
  if (USE_DYNAMIC_MATERIAL) {
    // Pack shininess into the .w component to avoid an extra varying
    v_material_specular = attr_specular_shininess;
  } else {
    v_material_specular = vec4(0.0);
  }

  v_sphere_center = (xf.view_matrix * centerVertex).xyz;
  gl_Position = atlasGeometryCorner(v_sphere_center, radius, v_sphere_center, radius, flags - 1.0,
                                    xf.parameters.y, xo.geometry_pixels, xf.geometry_projection, xf.projection_matrix);
}
