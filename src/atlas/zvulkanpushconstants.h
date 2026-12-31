#pragma once

#include "zglmutils.h"

#include <cstddef>
#include <cstdint>

namespace nim {

// Host layouts for the push-constant blocks in Resources/shader/vulkan.
struct BackgroundPushConstants
{
  glm::vec4 color1{1.0f};
  glm::vec4 color2{0.0f};
  glm::vec4 gradientPixels{0.f};
};

// Matches layout(push_constant) in Resources/shader/vulkan/almag.vert/frag
struct FontPushConstants
{
  glm::mat4 projectionView{1.0f};
  float alpha = 1.0f;
  float softedgeScale = 80.0f;
  glm::vec2 _pad0{0.0f};
  glm::vec4 outlineColor{1.0f};
  glm::vec4 shadowColor{0.0f, 0.0f, 0.0f, 1.0f};
  uint32_t atlasTexture = 0;
  uint32_t _pad1 = 0;
  uint32_t _pad2 = 0;
  uint32_t _pad3 = 0;
};

// Shared DDPPeelPC for cones, ellipsoids, lines and spheres.
struct DDPPeelPushConstants
{
  uint32_t ddpDepthBlender = 0;
  uint32_t ddpFrontBlender = 0;
};

// Matches layout(push_constant) WideLinePC in Resources/shader/vulkan/include/wideline_common.glslinc.
struct WideLinePushConstants
{
  glm::mat4 viewport_matrix{1.0f};
  glm::mat4 viewport_matrix_inverse{1.0f};
  float line_width = 1.0f;
  float size_scale = 1.0f;
  uint32_t line_texture = 0;
  uint32_t ddpDepthBlender = 0;
  uint32_t ddpFrontBlender = 0;
  uint32_t _pad = 0;
};

// Matches layout(push_constant) MeshBindlessPC in Resources/shader/vulkan/include/mesh_func.glslinc.
struct MeshBindlessPushConstants
{
  uint32_t tex1D = 0;
  uint32_t tex2D = 0;
  uint32_t tex3D = 0;
  uint32_t ddpDepthBlender = 0;
  uint32_t ddpFrontBlender = 0;
};

struct TextureBlendPushConstants
{
  glm::vec2 screenDimRcp{1.0f};
  uint32_t colorTexture0 = 0;
  uint32_t depthTexture0 = 0;
  uint32_t colorTexture1 = 0;
  uint32_t depthTexture1 = 0;
  alignas(16) glm::vec4 sourceUvBounds0;
  glm::vec4 sourceUvBounds1;
};

// CopyImagePC in copyimage_func.glslinc. The color-only variant reads just colorTex.
struct CopyImagePushConstants
{
  uint32_t colorTex = 0;
  uint32_t depthTex = 0;
  // Opaque depth for single-layer resolve or the depth interval for peeling.
  uint32_t depthBoundsTex = 0;
  uint32_t ddpFrontBlender = 0;
  glm::vec4 sourceUvBounds;
};

// Matches push-constant blocks in dual_peeling_{carry,blend,final}.frag.
// Each stage consumes a prefix of this struct.
struct DualPeelPushConstants
{
  uint32_t tex0 = 0;
  uint32_t tex1 = 0;
  uint32_t tex2 = 0;
};

struct BlurPushConstants
{
  glm::vec2 screenDimRcp{1.0f};
  int blurRadius = 0;
  float blurScale = 1.0f;
  float blurStrength = 0.5f;
  uint32_t colorTexture = 0;
  uint32_t depthTexture = 0;
};

struct GlowPushConstants
{
  glm::vec2 screenDimRcp{1.0f};
  uint32_t colorTexture = 0;
  uint32_t depthTexture = 0;
  uint32_t glowmapColorTexture = 0;
  uint32_t glowmapDepthTexture = 0;
};

struct PPLLScanPushConstants
{
  uint32_t baseBlock = 0u;
};

static_assert(sizeof(PPLLScanPushConstants) == sizeof(uint32_t));

// Used only by the bindless resolve variant in ppll_resolve.frag.
struct PPLLResolvePushConstants
{
  uint32_t opaqueDepthTexture = 0;
};

// Matches layout(push_constant) WAvgFinalPC in Resources/shader/vulkan/wavg_final.frag.
struct WAvgFinalPushConstants
{
  uint32_t accumTex = 0;
  uint32_t momentsTex = 0;
};

// Matches layout(push_constant) WBlendedFinalPC in Resources/shader/vulkan/wblended_final.frag.
struct WBlendedFinalPushConstants
{
  uint32_t accumTex = 0;
  uint32_t transmittanceTex = 0;
};

// Fragment stage of the standalone paged sampling probe.
struct PagedProbeFragmentPushConstants
{
  glm::vec4 scale;
  uint32_t cacheIndex;
  uint32_t width;
  uint32_t count;
};

struct RaycasterFastVolumePushConstants
{
  float sampling_rate = 1.0f;
  float iso_value = 0.5f;
  float local_MIP_threshold = 0.8f;
  float ze_to_zw_a = 0.0f;
  float ze_to_zw_b = 0.0f;
  uint32_t ray_entry_exit_tex_coord = 0u;
  uint32_t volume_1 = 0u;
  uint32_t first_visible = 0u;
  glm::uvec4 transfer_functions{0u};
};

static_assert(sizeof(RaycasterFastVolumePushConstants) == 48u);

struct BlockIdDiscoveryPushConstants
{
  float sampling_rate;
  uint32_t width;
  uint32_t height;
  uint32_t max_block_id;
  uint32_t ids_per_ray;
  uint32_t first_round;
};
static_assert(sizeof(BlockIdDiscoveryPushConstants) == 24u);

struct RaycasterProgressivePushConstants
{
  float sampling_rate = 1.0f;
  float iso_value = 0.5f;
  float local_MIP_threshold = 0.8f;
  float ze_to_zw_a = 0.0f;
  float ze_to_zw_b = 0.0f;

  uint32_t page_directory = 0u;
  uint32_t page_table_cache = 0u;
  uint32_t image_cache = 0u;
  uint32_t volume = 0u;
  uint32_t transfer_function = 0u;
  uint32_t ray_entry_exit_tex_coord = 0u;
  uint32_t last_ray_depth_tex = 0u;
  uint32_t last_color_tex = 0u;
  uint32_t final_round = 0u;
  uint32_t first_round = 0u;
};

static_assert(sizeof(RaycasterProgressivePushConstants) == 60u,
              "Raycaster progressive push constants must match GLSL packing (5 floats + 10 uints)");

struct ImageCopyPushConstants
{
  uint32_t color_texture = 0u;
  uint32_t depth_texture = 0u;
};

static_assert(sizeof(ImageCopyPushConstants) == 8u, "Copy/merge push constants must match GLSL packing (2 uints)");

// Keep in sync with colormap_slice.vert. Block discovery uses its original two matrices.
struct SliceColorPushConstant
{
  glm::mat4 projectionView;
  glm::vec4 viewZ;
  glm::vec4 pixelScaleOffset;
  glm::vec4 depthPlane;
};
static_assert(sizeof(SliceColorPushConstant) == 112);

struct Image2DPushConstants
{
  glm::mat4 projectionView;
};

struct ImageTransformPushConstants
{
  glm::mat4 projectionView;
  glm::mat4 view;
};

// The storage append shader reads the prefix through attachment. Other
// variants use the final word as a sampled image index or maximum block ID.
struct BlockIdCompactionPushConstants
{
  uint32_t width;
  uint32_t height;
  uint32_t stride;
  uint32_t payloadLimit;
  uint32_t attachment;
  uint32_t imageOrMaxId;
};
inline constexpr uint32_t kStorageAppendPushSize = offsetof(BlockIdCompactionPushConstants, imageOrMaxId);

struct BlockIdEmitPushConstants
{
  uint32_t wordCount;
  uint32_t maxBlockId;
  uint32_t outputWord;
  uint32_t capacity;
};

} // namespace nim
