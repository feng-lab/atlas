#pragma once

#include "zglmutils.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <type_traits>
#include <vector>

namespace nim {

class Z3DImg;

inline constexpr size_t kVulkanAnalyticRaySetupMaxClipPlanes = 6;

// Vulkan clip planes are used to implement the same local/global XYZ cut
// features as the OpenGL backend. Local cuts (object-space AABB) and global
// cuts (world-space AABB) are both applied, so the combined region can require
// up to 12 planes (6 local + 6 global).
//
// Device limits are validated at Vulkan device creation time; see ZVulkanContext.
inline constexpr size_t kVulkanMaxClipPlanes = 12;
// We only export up to this many planes via gl_ClipDistance (fixed-function
// early clipping). Any remaining planes are applied via fragment discard using
// interpolated distances.
inline constexpr size_t kVulkanMaxClipDistances = 8;
static_assert(kVulkanMaxClipDistances <= kVulkanMaxClipPlanes);
inline constexpr size_t kVulkanMaxExtraClipPlanes = kVulkanMaxClipPlanes - kVulkanMaxClipDistances;

// Shared std140 UBO layouts mirrored by Vulkan mesh/line pipelines. Keep the
// packing rules identical to the GLSL includes under Resources/shader/vulkan.
struct alignas(16) LightingUBOStd140
{
  struct alignas(16) LightSource
  {
    glm::vec4 position{0.0f};
    glm::vec4 ambient{0.0f};
    glm::vec4 diffuse{0.0f};
    glm::vec4 specular{0.0f};
    glm::vec3 attenuation{1.0f, 0.0f, 0.0f};
    float _pad0 = 0.0f;
    float spotCutoff = 180.0f;
    float spotExponent = 1.0f;
    glm::vec2 _pad1{0.0f};
    glm::vec3 spotDirection{0.0f, 0.0f, -1.0f};
    float _pad2 = 0.0f;
  };

  alignas(4) int lighting_enabled = 0;
  alignas(4) int numLights = 0;
  alignas(8) glm::vec2 _padHeader{0.0f};
  // Global ambient term for the scene
  alignas(16) glm::vec4 scene_ambient{0.0f};
  alignas(16) glm::vec3 fog_color_top{0.0f};
  alignas(4) float fog_end = 0.0f;
  alignas(16) glm::vec3 fog_color_bottom{0.0f};
  alignas(4) float fog_scale = 0.0f;
  alignas(4) float fog_density_log2e = 0.0f;
  alignas(4) float fog_density_density_log2e = 0.0f;
  alignas(8) glm::vec2 screen_dim_RCP{0.0f};
  alignas(4) float weighted_blended_depth_scale = 1.0f;
  alignas(4) float _pad2 = 0.0f;
  alignas(4) float ze_to_zw_a = 0.0f;
  alignas(4) float ze_to_zw_b = 0.0f;
  alignas(8) glm::vec2 _pad3{0.0f};
  std::array<LightSource, 5> lights{};
};

static_assert(alignof(LightingUBOStd140) == 16, "Lighting UBO must be 16-byte aligned (std140)");
// lighting.glslinc packs the two fog scalars into the same eight bytes.
// The total block size alone cannot detect misplaced depth coefficients.
static_assert(offsetof(LightingUBOStd140, fog_density_log2e) == 64);
static_assert(offsetof(LightingUBOStd140, fog_density_density_log2e) == 68);
static_assert(offsetof(LightingUBOStd140, screen_dim_RCP) == 72);
static_assert(offsetof(LightingUBOStd140, weighted_blended_depth_scale) == 80);
static_assert(offsetof(LightingUBOStd140, ze_to_zw_a) == 88);
static_assert(offsetof(LightingUBOStd140, ze_to_zw_b) == 92);
static_assert(offsetof(LightingUBOStd140, lights) == 112);
static_assert(alignof(LightingUBOStd140::LightSource) == 16,
              "Lighting light source must be 16-byte aligned (std140 element stride)");

// Per-frame transform UBO (std140). This carries only the state that is expected
// to vary when the camera moves (view/projection matrices, ortho flag, etc).
//
// Keep this file in lock-step with:
//   - Resources/shader/vulkan/include/matrices_material.glslinc
struct FrameTransformsUBOStd140
{
  glm::mat4 projection_view_matrix{1.0f};
  glm::mat4 view_matrix{1.0f};
  glm::mat4 projection_matrix{1.0f};
  glm::mat4 inverse_projection_matrix{1.0f};
  // parameters.y = ortho flag (0 perspective, 1 ortho)
  glm::vec4 parameters{0.0f, 0.0f, 0.0f, 0.0f};
  glm::vec4 geometry_projection{};
  glm::mat4 full_projection_view_matrix{1.f};
  glm::vec4 mesh_clip_crop{0.f, 0.f, 1.f, 1.f};
};

// Per-object transform UBO (std140). This carries state that is expected to
// remain stable during camera-only motion (model transform, local/global clip
// planes, etc).
//
// Keep this file in lock-step with:
//   - Resources/shader/vulkan/include/matrices_material.glslinc
struct ObjectTransformsUBOStd140
{
  glm::mat4 pos_transform{1.0f};
  // Model-space normal matrix (inverse-transpose of the model matrix's upper 3x3).
  // View-space normal transform is applied in the shader using the frame view matrix.
  std::array<glm::vec4, 3> pos_transform_normal_matrix{glm::vec4(1.0f, 0.0f, 0.0f, 0.0f),
                                                       glm::vec4(0.0f, 1.0f, 0.0f, 0.0f),
                                                       glm::vec4(0.0f, 0.0f, 1.0f, 0.0f)};
  // parameters.x = sizeScale (global)
  glm::vec4 parameters{1.0f, 0.0f, 0.0f, 0.0f};
  // x = enabled (0/1), y = planeCount. Grouped quads use z = final instance, w = active quads in it.
  glm::ivec4 clip_params{0, 0, 0, 0};
  std::array<glm::vec4, kVulkanMaxClipPlanes> clip_planes{};
  glm::vec4 geometry_pixels{};
};

struct MaterialUBOStd140
{
  glm::vec4 material_ambient{1.0f};
  glm::vec4 material_specular{0.0f};
  float material_shininess = 32.0f;
  float alpha = 1.0f;
  int use_custom_color = 0;
  float _pad0 = 0.0f;
  glm::vec4 custom_color{1.0f};
};

// PageData in raycaster_common.glslinc and the paged slice shaders. Both
// the header and each specialization-dependent level occupy four vec4 slots.
struct ImgPageDataUBOStd140
{
  struct alignas(16) Header
  {
    glm::uvec4 page_table_block_size{0u};
    glm::uvec4 image_block_size{0u};
    glm::vec4 image_address_to_normalized_texture_coord{0.f}; // xyz inverse cache extents, w phase steps
    float ze_to_screen_pixel_voxel_size = 0.f;
    std::array<float, 3> _pad{};
  };

  struct alignas(16) Level
  {
    glm::uvec4 page_directory_base{0u};
    glm::uvec4 image_dimensions{0u};
    glm::uvec4 pos_to_block_ids{0u};
    glm::vec4 voxel_world_size_pad{0.f};
  };

  static constexpr size_t kHeaderBytes = sizeof(Header);
  static constexpr size_t kLevelBytes = sizeof(Level);
  static_assert(kHeaderBytes == 64u && kLevelBytes == 64u);
  static_assert(std::is_trivially_copyable_v<Header> && std::is_trivially_copyable_v<Level>);
  static_assert(offsetof(Header, ze_to_screen_pixel_voxel_size) == 48u);

  [[nodiscard]] static std::vector<uint8_t> pack(const glm::vec4& sampling,
                                                 const Z3DImg& image,
                                                 size_t channel,
                                                 float zeToScreenPixelVoxelSize,
                                                 uint32_t levelCount);

  [[nodiscard]] static constexpr size_t byteSize(size_t levels)
  {
    return kHeaderBytes + levels * kLevelBytes;
  }

  [[nodiscard]] static constexpr size_t levelCapacity(size_t bytes)
  {
    return bytes < kHeaderBytes ? 0u : (bytes - kHeaderBytes) / kLevelBytes;
  }

  [[nodiscard]] static constexpr bool fits(size_t levels, size_t offset, size_t capacity)
  {
    return levels > 0 && offset <= capacity && levels <= levelCapacity(capacity - offset);
  }
};

struct ImgRaySetupUBOStd140
{
  glm::mat4 pixel_to_near{1.0f};
  glm::mat4 pixel_to_far{1.0f};
  glm::vec4 box_min_tex{0.0f};
  glm::vec4 box_max_tex{1.0f};
  glm::vec4 pixel_scale_offset{1.0f, 1.0f, 0.0f, 0.0f};
  glm::uvec4 clip_params{0u, 0u, 0u, 0u}; // x=count, w=enabled
  std::array<glm::vec4, kVulkanAnalyticRaySetupMaxClipPlanes> clip_planes{};
};

struct RaycasterSingleChannelBindlessUBOStd140
{
  uint32_t volume_1 = 0u;
  uint32_t transfer_function_1 = 0u;
  uint32_t _pad0 = 0u;
  uint32_t _pad1 = 0u;
  uint32_t _pad2 = 0u;
  uint32_t _pad3 = 0u;
  uint32_t _pad4 = 0u;
  uint32_t _pad5 = 0u;
};

static_assert(sizeof(RaycasterSingleChannelBindlessUBOStd140) == 32u,
              "Bindless indices UBO must match backend-shared imgIndices descriptor range (8 uints / 32B)");

struct RaycasterPagedSliceBindlessUBOStd140
{
  uint32_t page_directory = 0u;
  uint32_t page_table_cache = 0u;
  uint32_t image_cache = 0u;
  uint32_t volume = 0u;
  uint32_t transfer_function = 0u;
  uint32_t _pad0 = 0u;
  uint32_t _pad1 = 0u;
  uint32_t _pad2 = 0u;
};

static_assert(sizeof(RaycasterPagedSliceBindlessUBOStd140) == 32u,
              "Paged slice bindless UBO must match GLSL std140 packing (5 uints + padding)");

struct SliceSingleChannelBindlessUBOStd140
{
  uint32_t volume_1 = 0u;
  uint32_t colormap_1 = 0u;
  uint32_t _pad0 = 0u;
  uint32_t _pad1 = 0u;
  uint32_t _pad2 = 0u;
  uint32_t _pad3 = 0u;
  uint32_t _pad4 = 0u;
  uint32_t _pad5 = 0u;
};

static_assert(sizeof(SliceSingleChannelBindlessUBOStd140) == 32u,
              "Slice bindless indices UBO must match backend-shared imgIndices descriptor range (8 uints / 32B)");

// Paged-slice bindless texture indices (matches shader std140 packing).
struct SlicePagedBindlessUBOStd140
{
  uint32_t page_directory = 0u;
  uint32_t page_table_cache = 0u;
  uint32_t image_cache = 0u;
  uint32_t volume = 0u;
  uint32_t colormap = 0u;
  uint32_t _pad0 = 0u;
  uint32_t _pad1 = 0u;
  uint32_t _pad2 = 0u;
};

static_assert(sizeof(SlicePagedBindlessUBOStd140) == 32u,
              "Slice paged bindless indices UBO must match GLSL std140 packing (5 uints + padding)");

} // namespace nim
