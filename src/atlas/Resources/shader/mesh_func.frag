uniform vec4 scene_ambient;
uniform vec4 material_ambient;
uniform vec4 material_specular;
uniform float material_shininess;
uniform float alpha;
uniform vec4 custom_color;
uniform bool use_custom_color = false;

#if GLSL_VERSION >= 130
#if defined(USE_MESH_COLOR)
in vec4 color;
#elif defined(USE_MESH_1DTEXTURE)
in float texCoord0;
uniform sampler1D mesh_texture;
#elif defined(USE_MESH_2DTEXTURE)
in vec2 texCoord0;
uniform sampler2D mesh_texture;
#elif defined(USE_MESH_3DTEXTURE)
in vec3 texCoord0;
uniform sampler3D mesh_texture;
#endif

in vec3 normal;
in vec3 point;
#if defined(HAS_CLIP_PLANE) && EXTRA_CLIP_PLANE_COUNT > 0
in float atlas_extra_clip_distance[EXTRA_CLIP_PLANE_COUNT];
#endif
#else
#if defined(USE_MESH_COLOR)
varying vec4 color;
#elif defined(USE_MESH_1DTEXTURE)
varying float texCoord0;
uniform sampler1D mesh_texture;
#elif defined(USE_MESH_2DTEXTURE)
varying vec2 texCoord0;
uniform sampler2D mesh_texture;
#elif defined(USE_MESH_3DTEXTURE)
varying vec3 texCoord0;
uniform sampler3D mesh_texture;
#endif

varying vec3 normal;
varying vec3 point;
#endif

vec4 apply_lighting_and_fog(const in vec4 sceneAmbient,
                            const in float materialShininess, const in vec4 materialAmbient, const in vec4 materialSpecular,
                            const in vec3 normalDirection, const in vec3 position, const in vec4 color, const in float alpha);

void mesh_fragment(bool shade, out vec4 fragColor, out float fragDepth)
{
#if defined(HAS_CLIP_PLANE) && GLSL_VERSION >= 130 && EXTRA_CLIP_PLANE_COUNT > 0
  if (clip_planes_enabled) {
    for (int i = 0; i < EXTRA_CLIP_PLANE_COUNT; ++i) {
      if (atlas_extra_clip_distance[i] < 0.0)
        discard;
    }
  }
#endif
  // Keep implicit texture derivatives outside the per-fragment peel branch.
  vec4 baseColor = custom_color;
  if (!use_custom_color) {
#if defined(USE_MESH_COLOR)
    baseColor = color;
#elif defined(USE_MESH_2DTEXTURE)
#if GLSL_VERSION >= 130
    baseColor = texture(mesh_texture, texCoord0);
#else
    baseColor = texture2D(mesh_texture, texCoord0);
#endif
#elif defined(USE_MESH_3DTEXTURE)
#if GLSL_VERSION >= 130
    baseColor = texture(mesh_texture, texCoord0);
#else
    baseColor = texture3D(mesh_texture, texCoord0);
#endif
#elif defined(USE_MESH_1DTEXTURE)
#if GLSL_VERSION >= 130
    baseColor = texture(mesh_texture, texCoord0);
#else
    baseColor = texture1D(mesh_texture, texCoord0);
#endif
#endif
  }
  fragDepth = gl_FragCoord.z;
  fragColor = vec4(0.0);
  if (shade) {
    fragColor = apply_lighting_and_fog(scene_ambient, material_shininess, material_ambient, material_specular,
                                       normal, point, baseColor, alpha);
  }
}

void fragment_func(out vec4 fragColor, out float fragDepth)
{
  mesh_fragment(true, fragColor, fragDepth);
}
