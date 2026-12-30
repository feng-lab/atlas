#include "zvulkanbindings.h"
#include "zvulkanppllstorage.h"
#include "zvulkanpushconstants.h"
#include "zvulkanuniforms.h"

#include <gtest/gtest.h>

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QTemporaryDir>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

namespace nim {
namespace {

// Use the real upload types. A declaration with the right sizeof and alignof
// can still have the wrong interior offsets, as happened with the fog scalars.
struct Field
{
  const char* name;
  const char* type;
  size_t offset;
  size_t bytes;
  size_t matrixStride = 0;
  size_t arrayStride = 0;
  size_t count = 0;
};

template<class T>
constexpr const char* shaderType()
{
  if constexpr (std::is_same_v<T, float>) {
    return "float";
  } else if constexpr (std::is_same_v<T, int32_t>) {
    return "int";
  } else if constexpr (std::is_same_v<T, uint32_t>) {
    return "uint";
  } else if constexpr (std::is_same_v<T, glm::vec2>) {
    return "vec2";
  } else if constexpr (std::is_same_v<T, glm::vec3>) {
    return "vec3";
  } else if constexpr (std::is_same_v<T, glm::vec4>) {
    return "vec4";
  } else if constexpr (std::is_same_v<T, glm::ivec4>) {
    return "ivec4";
  } else if constexpr (std::is_same_v<T, glm::uvec4>) {
    return "uvec4";
  } else if constexpr (std::is_same_v<T, glm::mat4>) {
    return "mat4";
  } else if constexpr (std::is_same_v<T, LightingUBOStd140::LightSource>) {
    return "LightSource";
  } else {
    static_assert(sizeof(T) == 0, "Missing shader interface type");
  }
}

// GLM vectors and matrices are tuple-like too. Only std::array represents
// a GLSL array in the upload structures.
template<class T>
constexpr bool isArray = false;
template<class T, size_t N>
constexpr bool isArray<std::array<T, N>> = true;

template<class T>
constexpr Field field(const char* name, size_t offset)
{
  if constexpr (isArray<T>) {
    using Element = typename T::value_type;
    return {name, shaderType<Element>(), offset, sizeof(T), 0, sizeof(Element), std::tuple_size_v<T>};
  } else {
    return {name, shaderType<T>(), offset, sizeof(T), std::is_same_v<T, glm::mat4> ? sizeof(glm::vec4) : 0};
  }
}

struct Block
{
  size_t bytes;
  std::vector<Field> fields;
  int set = -1;
  int binding = -1;
};

// Explicit aliases cover different C++ and GLSL spellings. In particular,
// matching fields by name also detects two same-typed members trading places.
#define ALIAS(member, glsl) field<decltype(Host::member)>(#glsl, offsetof(Host, member))
#define FIELD(member) ALIAS(member, member)

Block uniformBlock(std::string_view block, std::string_view file)
{
  if (block == "LightingUBO") {
    using Host = LightingUBOStd140;
    return {
      .bytes = sizeof(Host),
      .fields = {FIELD(lighting_enabled),
                 FIELD(numLights),
                 ALIAS(_padHeader, _pad0),
                 FIELD(scene_ambient),
                 FIELD(fog_color_top),
                 FIELD(fog_end),
                 FIELD(fog_color_bottom),
                 FIELD(fog_scale),
                 FIELD(fog_density_log2e),
                 FIELD(fog_density_density_log2e),
                 FIELD(screen_dim_RCP),
                 FIELD(weighted_blended_depth_scale),
                 ALIAS(_pad2, _pad1),
                 FIELD(ze_to_zw_a),
                 FIELD(ze_to_zw_b),
                 ALIAS(_pad3, _pad2),
                 FIELD(lights)},
      .set = 1,
      .binding = 0
    };
  }
  if (block == "LightSource") {
    using Host = LightingUBOStd140::LightSource;
    return {
      .bytes = sizeof(Host),
      .fields = {FIELD(position),
                 FIELD(ambient),
                 FIELD(diffuse),
                 FIELD(specular),
                 FIELD(attenuation),
                 ALIAS(_pad0, _padL0),
                 FIELD(spotCutoff),
                 FIELD(spotExponent),
                 ALIAS(_pad1, _padL1),
                 FIELD(spotDirection),
                 ALIAS(_pad2, _padL2)}
    };
  }
  if (block == "FrameTransforms") {
    using Host = FrameTransformsUBOStd140;
    return {
      .bytes = sizeof(Host),
      .fields = {FIELD(projection_view_matrix),
                 FIELD(view_matrix),
                 FIELD(projection_matrix),
                 FIELD(inverse_projection_matrix),
                 FIELD(parameters),
                 FIELD(geometry_projection),
                 FIELD(full_projection_view_matrix),
                 FIELD(mesh_clip_crop)},
      .set = 2,
      .binding = 0
    };
  }
  if (block == "ObjectTransforms") {
    using Host = ObjectTransformsUBOStd140;
    // The mat3 is stored as three padded columns on the host.
    using Columns = decltype(Host::pos_transform_normal_matrix);
    static_assert(std::is_same_v<Columns, std::array<glm::vec4, 3>>);
    return {
      .bytes = sizeof(Host),
      .fields = {FIELD(pos_transform),
                 {"pos_transform_normal_matrix",
                  "mat3",
                  offsetof(Host, pos_transform_normal_matrix),
                  sizeof(Columns),
                  sizeof(Columns::value_type)},
                 FIELD(parameters),
                 FIELD(clip_params),
                 FIELD(clip_planes),
                 FIELD(geometry_pixels)},
      .set = 2,
      .binding = 1
    };
  }
  if (block == "MaterialUBO") {
    using Host = MaterialUBOStd140;
    return {
      .bytes = sizeof(Host),
      .fields = {FIELD(material_ambient),
                 FIELD(material_specular),
                 FIELD(material_shininess),
                 FIELD(alpha),
                 FIELD(use_custom_color),
                 FIELD(_pad0),
                 FIELD(custom_color)},
      .set = 2,
      .binding = 2
    };
  }
  if (block == "RaySetup") {
    using Host = ImgRaySetupUBOStd140;
    return {
      .bytes = sizeof(Host),
      .fields = {FIELD(pixel_to_near),
                 FIELD(pixel_to_far),
                 FIELD(box_min_tex),
                 FIELD(box_max_tex),
                 FIELD(pixel_scale_offset),
                 FIELD(clip_params),
                 FIELD(clip_planes)},
      .set = 1,
      .binding = 0
    };
  }
  if (block == "PageData") {
    using Pages = ImgPageDataUBOStd140;
    using Host = Pages::Header;
    // SPIRV-Cross reports block_size at the default LEVEL_COUNT of one.
    return {
      .bytes = Pages::byteSize(1),
      .fields = {FIELD(page_table_block_size),
                 FIELD(image_block_size),
                 FIELD(image_address_to_normalized_texture_coord),
                 FIELD(ze_to_screen_pixel_voxel_size),
                 {"levels", "PageLevelData", sizeof(Host), sizeof(Pages::Level), 0, sizeof(Pages::Level), 1}},
      .set = 2,
      .binding = 2
    };
  }
  if (block == "PageLevelData") {
    using Host = ImgPageDataUBOStd140::Level;
    return {
      .bytes = sizeof(Host),
      .fields = {FIELD(page_directory_base),
                 FIELD(image_dimensions),
                 FIELD(pos_to_block_ids),
                 FIELD(voxel_world_size_pad)}
    };
  }
  const bool colormap = file.find("_with_colormap") != std::string_view::npos;
  if (block == "SlicePagedBindlessUBO") {
    if (colormap) {
      using Host = SlicePagedBindlessUBOStd140;
      return {
        .bytes = sizeof(Host),
        .fields = {FIELD(page_directory),
                   FIELD(page_table_cache),
                   FIELD(image_cache),
                   FIELD(volume),
                   FIELD(colormap),
                   FIELD(_pad0),
                   FIELD(_pad1),
                   FIELD(_pad2)},
        .set = 1,
        .binding = 0
      };
    }
    using Host = RaycasterPagedSliceBindlessUBOStd140;
    return {
      .bytes = sizeof(Host),
      .fields = {FIELD(page_directory),
                 FIELD(page_table_cache),
                 FIELD(image_cache),
                 FIELD(volume),
                 FIELD(transfer_function),
                 FIELD(_pad0),
                 FIELD(_pad1),
                 FIELD(_pad2)},
      .set = 1,
      .binding = 0
    };
  }
  if (block == "Image2DSingleBindlessUBO" || block == "SliceSingleBindlessUBO") {
    // The shared 32-byte descriptor has a 16-byte shader-visible prefix.
    if (colormap) {
      using Host = SliceSingleChannelBindlessUBOStd140;
      return {
        .bytes = offsetof(Host, _pad2),
        .fields = {FIELD(volume_1), FIELD(colormap_1), FIELD(_pad0), FIELD(_pad1)},
        .set = 1,
        .binding = 0
      };
    }
    using Host = RaycasterSingleChannelBindlessUBOStd140;
    return {
      .bytes = offsetof(Host, _pad2),
      .fields = {FIELD(volume_1), FIELD(transfer_function_1), FIELD(_pad0), FIELD(_pad1)},
      .set = 1,
      .binding = 0
    };
  }
  throw std::runtime_error("Unregistered uniform block " + std::string(block));
}

Block pushBlock(std::string_view block, std::string_view file)
{
  if (block == "BackgroundPC") {
    using Host = BackgroundPushConstants;
    return {
      .bytes = sizeof(Host),
      .fields = {FIELD(color1), FIELD(color2), FIELD(gradientPixels)}
    };
  }
  if (block == "BlurPC") {
    using Host = BlurPushConstants;
    return {
      .bytes = sizeof(Host),
      .fields = {ALIAS(screenDimRcp, screen_dim_RCP),
                 ALIAS(blurRadius, blur_radius),
                 ALIAS(blurScale, blur_scale),
                 ALIAS(blurStrength, blur_strength),
                 ALIAS(colorTexture, color_texture),
                 ALIAS(depthTexture, depth_texture)}
    };
  }
  if (block == "GlowPC") {
    using Host = GlowPushConstants;
    return {
      .bytes = sizeof(Host),
      .fields = {ALIAS(screenDimRcp, screen_dim_RCP),
                 ALIAS(colorTexture, color_texture),
                 ALIAS(depthTexture, depth_texture),
                 ALIAS(glowmapColorTexture, glowmap_color_texture),
                 ALIAS(glowmapDepthTexture, glowmap_depth_texture)}
    };
  }
  if (block == "CompositorPC") {
    using Host = TextureBlendPushConstants;
    return {
      .bytes = sizeof(Host),
      .fields = {ALIAS(screenDimRcp, screen_dim_RCP),
                 ALIAS(colorTexture0, color_texture_0),
                 ALIAS(depthTexture0, depth_texture_0),
                 ALIAS(colorTexture1, color_texture_1),
                 ALIAS(depthTexture1, depth_texture_1),
                 ALIAS(sourceUvBounds0, source_uv_bounds_0),
                 ALIAS(sourceUvBounds1, source_uv_bounds_1)}
    };
  }
  if (block == "CopyImagePC" || block == "CopyImageColorPC") {
    using Host = CopyImagePushConstants;
    if (block == "CopyImageColorPC") {
      return {.bytes = offsetof(Host, depthTex), .fields = {ALIAS(colorTex, color_tex)}};
    }
    return {
      .bytes = sizeof(Host),
      .fields = {ALIAS(colorTex, color_tex),
                 ALIAS(depthTex, depth_tex),
                 FIELD(ddpDepthBlender),
                 FIELD(ddpFrontBlender),
                 ALIAS(sourceUvBounds, source_uv_bounds)}
    };
  }
  if (block == "CopyRaycasterPC" || block == "Image2DArrayCompositorPC") {
    using Host = ImageCopyPushConstants;
    return {
      .bytes = sizeof(Host),
      .fields = {FIELD(color_texture), FIELD(depth_texture)}
    };
  }
  if (block == "DDPBlendPC" || block == "DDPCarryPC" || block == "DDPFinalPC") {
    using Host = DualPeelPushConstants;
    if (block == "DDPBlendPC") {
      return {
        .bytes = sizeof(Host),
        .fields = {ALIAS(tex0, temp_tex), ALIAS(tex1, interval_tex), ALIAS(tex2, check_bounds)}
      };
    }
    if (block == "DDPCarryPC") {
      return {
        .bytes = offsetof(Host, tex2),
        .fields = {ALIAS(tex0, depth_blender_prev_tex), ALIAS(tex1, front_blender_prev_tex)}
      };
    }
    return {
      .bytes = sizeof(Host),
      .fields = {ALIAS(tex0, depth_tex), ALIAS(tex1, front_blender_tex), ALIAS(tex2, back_blender_tex)}
    };
  }
  if (block == "DDPPeelPC") {
    using Host = DDPPeelPushConstants;
    return {
      .bytes = sizeof(Host),
      .fields = {FIELD(ddpDepthBlender), FIELD(ddpFrontBlender)}
    };
  }
  if (block == "MeshBindlessPC") {
    using Host = MeshBindlessPushConstants;
    return {
      .bytes = sizeof(Host),
      .fields = {FIELD(tex1D), FIELD(tex2D), FIELD(tex3D), FIELD(ddpDepthBlender), FIELD(ddpFrontBlender)}
    };
  }
  if (block == "WideLinePC") {
    using Host = WideLinePushConstants;
    return {
      .bytes = offsetof(Host, _pad),
      .fields = {FIELD(viewport_matrix),
                 FIELD(viewport_matrix_inverse),
                 FIELD(line_width),
                 FIELD(size_scale),
                 FIELD(line_texture),
                 FIELD(ddpDepthBlender),
                 FIELD(ddpFrontBlender)}
    };
  }
  if (block == "PPLLResolvePC") {
    using Host = PPLLResolvePushConstants;
    return {.bytes = sizeof(Host), .fields = {ALIAS(opaqueDepthTexture, opaque_depth_texture)}};
  }
  if (block == "WAvgFinalPC") {
    using Host = WAvgFinalPushConstants;
    return {
      .bytes = sizeof(Host),
      .fields = {ALIAS(accumTex, accum_tex), ALIAS(momentsTex, moments_tex)}
    };
  }
  if (block == "WBlendedFinalPC") {
    using Host = WBlendedFinalPushConstants;
    return {
      .bytes = sizeof(Host),
      .fields = {ALIAS(accumTex, accum_tex), ALIAS(transmittanceTex, transmittance_tex)}
    };
  }
  if (block == "Transform2D") {
    using Host = Image2DPushConstants;
    return {.bytes = sizeof(Host), .fields = {ALIAS(projectionView, projection_view_matrix)}};
  }
  if (block == "EntryXf") {
    using Host = ImageTransformPushConstants;
    return {
      .bytes = sizeof(Host),
      .fields = {ALIAS(projectionView, projection_view_matrix), ALIAS(view, view_matrix)}
    };
  }
  if (block == "SliceTransform") {
    using Host = SliceColorPushConstant;
    return {
      .bytes = sizeof(Host),
      .fields = {FIELD(projectionView), FIELD(viewZ), FIELD(pixelScaleOffset), FIELD(depthPlane)}
    };
  }
  if (block == "DiscoveryParams") {
    using Host = BlockIdDiscoveryPushConstants;
    return {
      .bytes = sizeof(Host),
      .fields = {FIELD(sampling_rate),
                 FIELD(width),
                 FIELD(height),
                 FIELD(max_block_id),
                 FIELD(ids_per_ray),
                 FIELD(first_round)}
    };
  }
  if (block == "RayParams") {
    if (file == "volume_raycaster_single_channel.frag") {
      using Host = RaycasterFastVolumePushConstants;
      return {
        .bytes = sizeof(Host),
        .fields = {FIELD(sampling_rate),
                   FIELD(iso_value),
                   FIELD(local_MIP_threshold),
                   FIELD(ze_to_zw_a),
                   FIELD(ze_to_zw_b),
                   FIELD(ray_entry_exit_tex_coord),
                   FIELD(volume_1),
                   FIELD(first_visible),
                   FIELD(transfer_functions)}
      };
    }
    using Host = RaycasterProgressivePushConstants;
    return {
      .bytes = sizeof(Host),
      .fields = {FIELD(sampling_rate),
                 FIELD(iso_value),
                 FIELD(local_MIP_threshold),
                 FIELD(ze_to_zw_a),
                 FIELD(ze_to_zw_b),
                 FIELD(page_directory),
                 FIELD(page_table_cache),
                 FIELD(image_cache),
                 FIELD(volume),
                 FIELD(transfer_function),
                 FIELD(ray_entry_exit_tex_coord),
                 FIELD(last_ray_depth_tex),
                 FIELD(last_color_tex),
                 FIELD(final_round),
                 FIELD(first_round)}
    };
  }
  if (block == "Probe") {
    if (file == "paged_probe.comp") {
      return {.bytes = sizeof(glm::vec4), .fields = {field<glm::vec4>("scale", 0)}};
    }
    using Host = PagedProbeFragmentPushConstants;
    return {
      .bytes = sizeof(Host),
      .fields = {FIELD(scale), FIELD(cacheIndex), FIELD(width), FIELD(count)}
    };
  }
  if (block == "Push" && file == "depth_ramp.frag") {
    return {.bytes = sizeof(float), .fields = {field<float>("invHeight", 0)}};
  }
  if (block == "PushConstants") {
    if (file == "ppll_scan_local.comp") {
      using Host = PPLLScanPushConstants;
      return {.bytes = sizeof(Host), .fields = {FIELD(baseBlock)}};
    }
    if (file == "almag.vert" || file == "almag.frag") {
      using Host = FontPushConstants;
      return {
        .bytes = sizeof(Host),
        .fields = {ALIAS(projectionView, projection_view_matrix),
                   FIELD(alpha),
                   ALIAS(softedgeScale, softedge_scale),
                   FIELD(_pad0),
                   ALIAS(outlineColor, outline_color),
                   ALIAS(shadowColor, shadow_color),
                   ALIAS(atlasTexture, atlas_texture),
                   FIELD(_pad1),
                   FIELD(_pad2),
                   FIELD(_pad3)}
      };
    }
    if (file == "block_id_compact_append_gpu_unique_emit.comp") {
      using Host = BlockIdEmitPushConstants;
      return {
        .bytes = sizeof(Host),
        .fields = {ALIAS(wordCount, word_count),
                   ALIAS(maxBlockId, max_block_id),
                   ALIAS(outputWord, id_output_word),
                   ALIAS(capacity, id_capacity)}
      };
    }
    if (file.starts_with("block_id_compact_")) {
      using Host = BlockIdCompactionPushConstants;
      if (file == "block_id_compact_storage_append_parallel_flush.comp") {
        return {
          .bytes = kStorageAppendPushSize,
          .fields =
            {FIELD(width), FIELD(height), FIELD(stride), ALIAS(payloadLimit, capacity), ALIAS(attachment, att)}
        };
      }
      const bool sampled = file == "block_id_compact_append_parallel_flush.comp";
      return {
        .bytes = sizeof(Host),
        .fields = {FIELD(width),
                   FIELD(height),
                   FIELD(stride),
                   sampled ? ALIAS(payloadLimit, capacity) : ALIAS(payloadLimit, word_count),
                   ALIAS(attachment, att),
                   sampled ? ALIAS(imageOrMaxId, block_id_image) : ALIAS(imageOrMaxId, max_block_id)}
      };
    }
  }
  throw std::runtime_error("Unregistered push-constant block " + std::string(block));
}

Block ppllParamsBlock()
{
  using Host = PPLLParamsStd430;
  return {
    .bytes = sizeof(Host),
    .fields = {FIELD(viewport),
               FIELD(pixelCount),
               FIELD(blockCount),
               FIELD(storePass),
               FIELD(fragmentCapacity),
               {"blockPrefixes", "uint", sizeof(Host), 0, 0, sizeof(uint32_t), 0}}
  };
}

#undef FIELD
#undef ALIAS

QByteArray runTool(const QString& tool, const QStringList& args)
{
  QProcess process;
  process.start(tool, args);
  if (!process.waitForFinished(-1) || process.exitStatus() != QProcess::NormalExit || process.exitCode() != 0) {
    const QString error = tool + " " + args.join(' ') + "\n" + process.errorString() + "\n" +
                          process.readAllStandardError() + process.readAllStandardOutput();
    throw std::runtime_error(error.toStdString());
  }
  return process.readAllStandardOutput();
}

QJsonObject reflect(const QString& path)
{
  const auto data = runTool(ATLAS_SPIRV_CROSS, {path, "--reflect"});
  QJsonParseError error;
  const auto doc = QJsonDocument::fromJson(data, &error);
  if (!doc.isObject() || doc["entryPoints"].toArray().isEmpty()) {
    throw std::runtime_error("Missing SPIR-V reflection data for " + path.toStdString() + " " +
                             error.errorString().toStdString());
  }
  return doc.object();
}

void checkArray(const QJsonObject& module, const QJsonObject& member, const Field& host)
{
  const auto dimensions = member["array"].toArray();
  const auto literal = member["array_size_is_literal"].toArray();
  EXPECT_EQ(member["array_stride"].toInt(), host.arrayStride);
  // Runtime arrays have a stride but contribute zero elements to the fixed header.
  ASSERT_EQ(dimensions.size(), host.arrayStride ? 1 : 0);
  ASSERT_EQ(literal.size(), dimensions.size());
  if (!host.arrayStride) {
    return;
  }
  if (std::string_view(host.type) != "PageLevelData") {
    EXPECT_TRUE(literal[0].toBool());
    EXPECT_EQ(dimensions[0].toInt(-1), host.count);
    return;
  }
  // A non-literal array dimension is a module-local SPIR-V ID, not a count.
  ASSERT_FALSE(literal[0].toBool(true));
  for (const QJsonValue spec : module["specialization_constants"].toArray()) {
    if (spec["variable_id"] == dimensions[0]) {
      EXPECT_EQ(spec["id"].toInt(-1), 70);
      EXPECT_EQ(spec["type"].toString().toStdString(), "int");
      EXPECT_EQ(spec["default_value"].toInt(), host.count);
      return;
    }
  }
  FAIL() << "PageData.levels must be sized by LEVEL_COUNT";
}

void checkMembers(const QJsonObject& module, const QJsonObject& type, const Block& host, bool named)
{
  const auto members = type["members"].toArray();
  ASSERT_EQ(members.size(), host.fields.size());
  for (qsizetype i = 0; i < members.size(); ++i) {
    const auto& field = host.fields[i];
    SCOPED_TRACE(field.name);
    const auto member = members.at(i).toObject();
    if (named) {
      EXPECT_EQ(member["name"].toString().toStdString(), field.name);
    }
    EXPECT_EQ(member["offset"].toInt(-1), field.offset);
    EXPECT_EQ(member["matrix_stride"].toInt(), field.matrixStride);
    EXPECT_FALSE(member["row_major"].toBool());
    checkArray(module, member, field);
    const auto id = member["type"].toString();
    const auto nested = module["types"][id].toObject();
    if (nested.isEmpty()) {
      EXPECT_EQ(id.toStdString(), field.type);
    } else {
      if (named) {
        EXPECT_EQ(nested["name"].toString().toStdString(), field.type);
      }
      const auto element = uniformBlock(field.type, {});
      EXPECT_EQ(field.arrayStride, element.bytes);
      checkMembers(module, nested, element, named);
    }
  }
  // SPIRV-Cross exposes no block_size for push constants. Check the end
  // of the last visible member against the bytes sent by the host.
  ASSERT_FALSE(host.fields.empty());
  const auto& last = host.fields.back();
  EXPECT_EQ(members.last()["offset"].toInt() + last.bytes, host.bytes);
}

void checkModule(const QJsonObject& named, const QJsonObject& release, std::string_view file)
{
  if (file.starts_with("ppll_")) {
    const auto params = ppllParamsBlock();
    for (const auto* module : {&named, &release}) {
      if (file == "ppll_scan_local.comp") {
        const auto entry = (*module)["entryPoints"].toArray().first().toObject();
        const auto size = entry["workgroup_size"].toArray();
        ASSERT_EQ(size.size(), 3);
        EXPECT_EQ(size[0].toInteger(-1), ZVulkanPPLLStorage::kBlockSize);
        EXPECT_EQ(size[1].toInt(-1), 1);
        EXPECT_EQ(size[2].toInt(-1), 1);
        EXPECT_EQ(entry["workgroup_size_is_spec_constant_id"].toArray(), (QJsonArray{false, false, false}));
      }
      const auto buffers = (*module)["ssbos"].toArray();
      const auto found = std::find_if(buffers.begin(), buffers.end(), [](const QJsonValue& entry) {
        return entry["binding"].toInteger(-1) == vkbind::kBindingOITParams;
      });
      ASSERT_NE(found, buffers.end());
      const QJsonValue buffer = *found;
      EXPECT_EQ(buffer["set"].toInteger(-1), file.ends_with(".comp") ? 1 : vkbind::kSetOIT);
      EXPECT_EQ(buffer["block_size"].toInteger(-1), params.bytes);
      checkMembers(*module, (*module)["types"][buffer["type"].toString()].toObject(), params, module == &named);
    }
  }
  for (const auto& kind : {QStringLiteral("ubos"), QStringLiteral("push_constants")}) {
    const bool push = kind == QStringLiteral("push_constants");
    const auto debugBlocks = named[kind].toArray();
    const auto blocks = release[kind].toArray();
    ASSERT_EQ(debugBlocks.size(), blocks.size());
    if (!push && file.starts_with("wblended_")) {
      // Both compilers could drop the same resource. Weighted blending
      // depends on lighting data even when shading is disabled.
      EXPECT_TRUE(std::any_of(debugBlocks.begin(),
                              debugBlocks.end(),
                              [&](const QJsonValue& entry) {
                                return named["types"][entry["type"].toString()]["name"].toString() ==
                                       QStringLiteral("LightingUBO");
                              }))
        << "Weighted blending requires LightingUBO";
    }
    for (const QJsonValue entry : debugBlocks) {
      const auto type = named["types"][entry["type"].toString()].toObject();
      const auto name = type["name"].toString().toStdString();
      SCOPED_TRACE(name);
      const auto host = push ? pushBlock(name, file) : uniformBlock(name, file);
      if (!push) {
        ASSERT_GE(host.set, 0);
        EXPECT_EQ(entry["set"].toInt(-1), host.set);
        EXPECT_EQ(entry["binding"].toInt(-1), host.binding);
        EXPECT_EQ(entry["block_size"].toInt(), host.bytes);
      }
      checkMembers(named, type, host, true);
      const auto found = std::find_if(blocks.begin(), blocks.end(), [&](const QJsonValue& candidate) {
        return push || (candidate["set"].toInt(-1) == host.set && candidate["binding"].toInt(-1) == host.binding);
      });
      ASSERT_NE(found, blocks.end()) << "Block absent from optimized SPIR-V";
      const QJsonValue optimized = *found;
      if (!push) {
        EXPECT_EQ(optimized["block_size"].toInt(), host.bytes);
      }
      SCOPED_TRACE("Optimized SPIR-V");
      checkMembers(release, release["types"][optimized["type"].toString()].toObject(), host, false);
    }
  }
}

TEST(ZVulkanShaderLayoutTest, CompiledUniformsAndPushConstantsMatchHost)
{
  const QString root = QStringLiteral(ATLAS_VULKAN_SHADER_DIR);
  QFile manifest(QStringLiteral(ATLAS_SHADER_MANIFEST));
  ASSERT_TRUE(manifest.open(QIODevice::ReadOnly | QIODevice::Text));
  const auto shaders = QString::fromUtf8(manifest.readAll()).split('\n', Qt::SkipEmptyParts);
  ASSERT_FALSE(shaders.empty());
  const auto unclippedShaders = QStringLiteral(ATLAS_UNCLIPPED_SHADERS).split(',');
  for (const auto& shader : unclippedShaders) {
    ASSERT_TRUE(shaders.contains(shader)) << shader.toStdString();
  }
  QTemporaryDir temporary;
  ASSERT_TRUE(temporary.isValid());
  const auto debugFile = temporary.filePath(QStringLiteral("named.spv"));
  qsizetype uniformCount = 0;
  qsizetype pushCount = 0;
  for (const auto& shader : shaders) {
    SCOPED_TRACE(shader.toStdString());
    // Release optimization strips names. Keep -O in the test compilation
    // so both modules expose the same statically used resources.
    const QString source = root + "/" + shader;
    const auto release = reflect(root + "/spv/" + shader + ".spv");
    runTool(ATLAS_GLSLC, {"-O", "-g", "--target-env=vulkan1.3", "-I", root + "/..", "-o", debugFile, source});
    const auto named = reflect(debugFile);
    checkModule(named, release, shader.toStdString());
    if (unclippedShaders.contains(shader)) {
      const auto unclipped = reflect(root + "/spv/unclipped_" + shader + ".spv");
      checkModule(named, unclipped, shader.toStdString());
      // Removing cuts must also remove their interpolated stage interface.
      const auto varyings = shader.endsWith(".vert") ? "outputs" : "inputs";
      const auto hasClipDistances = [varyings](const QJsonObject& module) {
        const auto variables = module[varyings].toArray();
        return std::any_of(variables.begin(), variables.end(), [](const QJsonValue& variable) {
          return variable["location"].toInt(-1) == 9;
        });
      };
      EXPECT_TRUE(hasClipDistances(release));
      EXPECT_FALSE(hasClipDistances(unclipped));
    }
    if (shader == "image3d_raycaster.frag" || shader == "image3d_raycaster_blockID.frag") {
      checkModule(named, reflect(root + "/spv/guarded_" + shader + ".spv"), shader.toStdString());
    }
    if (shader.startsWith("block_id_compact_") && shader != "block_id_compact_append_gpu_unique_emit.comp") {
      const auto scalar = reflect(root + "/spv/r32_" + shader + ".spv");
      checkModule(named, scalar, shader.toStdString());
      const auto checkInput = [&](const QJsonObject& module, const char* format) {
        if (shader == "block_id_compact_append_parallel_flush.comp") {
          const auto sampled = module["separate_images"].toArray();
          ASSERT_EQ(sampled.size(), 1);
          EXPECT_EQ(sampled.first()["type"].toString().toStdString(), "utexture2D");
          EXPECT_EQ(sampled.first()["set"].toInt(-1), vkbind::kSetBindlessSampledImages);
          EXPECT_EQ(sampled.first()["binding"].toInt(-1), vkbind::kBindingBindlessUTexture2D);
        } else {
          const auto images = module["images"].toArray();
          ASSERT_EQ(images.size(), 1);
          EXPECT_EQ(images.first()["type"].toString().toStdString(), "uimage2D");
          EXPECT_EQ(images.first()["format"].toString().toStdString(), format);
          EXPECT_EQ(images.first()["set"].toInt(-1), 1);
          EXPECT_EQ(images.first()["binding"].toInt(-1), 1);
        }
      };
      checkInput(release, "rgba32ui");
      checkInput(scalar, "r32ui");
    }
    uniformCount += release["ubos"].toArray().size();
    pushCount += release["push_constants"].toArray().size();
  }
  EXPECT_GT(uniformCount, 0);
  EXPECT_GT(pushCount, 0);
  RecordProperty("shader_modules", shaders.size());
  RecordProperty("uniform_blocks", uniformCount);
  RecordProperty("push_constant_blocks", pushCount);
}

TEST(ZVulkanShaderLayoutTest, PPLLFragmentStrideMatchesAllocation)
{
  const QString root = QStringLiteral(ATLAS_VULKAN_SHADER_DIR);
  for (const auto* shader :
       {"ppll_store_mesh.frag", "ppll_cone_2.frag", "ppll_resolve.frag", "ppll_resolve_push.frag"}) {
    SCOPED_TRACE(shader);
    const auto module = reflect(root + "/spv/" + shader + ".spv");
    const auto buffers = module["ssbos"].toArray();
    // Both stages need immutable offsets and the actual write counts.
    EXPECT_EQ(buffers.size(), 4);
    for (const auto binding : {vkbind::kBindingOITPPLLCounts, vkbind::kBindingOITPPLLOffsets}) {
      EXPECT_TRUE(std::any_of(buffers.begin(), buffers.end(), [binding](const QJsonValue& entry) {
        return entry["set"].toInteger(-1) == vkbind::kSetOIT && entry["binding"].toInteger(-1) == binding;
      }));
    }
    const auto found = std::find_if(buffers.begin(), buffers.end(), [](const QJsonValue& entry) {
      return entry["set"].toInteger(-1) == vkbind::kSetOIT &&
             entry["binding"].toInteger(-1) == vkbind::kBindingOITPPLLFragments;
    });
    ASSERT_NE(found, buffers.end()) << "Missing PPLL fragment storage";
    const QJsonValue buffer = *found;
    const auto members = module["types"][buffer["type"].toString()]["members"].toArray();
    ASSERT_EQ(members.size(), 1);
    EXPECT_EQ(members.first()["offset"].toInt(-1), 0);
    EXPECT_EQ(members.first()["array_stride"].toInt(), ZVulkanPPLLStorage::kFragmentStride);
  }
}

TEST(ZVulkanShaderLayoutTest, BlockIdOutputsMatchAttachmentCount)
{
  const QString root = QStringLiteral(ATLAS_VULKAN_SHADER_DIR);
  const auto slice = reflect(root + "/spv/image3d_slice_with_transfun_blockID.frag.spv");
  const auto sliceOutputs = slice["outputs"].toArray();
  ASSERT_EQ(sliceOutputs.size(), 1);
  EXPECT_EQ(sliceOutputs.first()["location"].toInt(-1), 0);
  EXPECT_EQ(sliceOutputs.first()["type"].toString().toStdString(), "uint");
  EXPECT_TRUE(sliceOutputs.first()["array"].toArray().isEmpty());

  const QString source = QStringLiteral("image3d_raycaster_blockID.frag");
  QTemporaryDir temporary;
  ASSERT_TRUE(temporary.isValid());
  const auto debugFile = temporary.filePath(QStringLiteral("named.spv"));
  for (int count = 1; count <= 8; ++count) {
    SCOPED_TRACE(count);
    const auto module = count == 8 ? source : QStringLiteral("image3d_raycaster_blockID_%1.frag").arg(count);
    const auto release = reflect(root + "/spv/" + module + ".spv");
    const auto guarded = reflect(root + "/spv/guarded_" + module + ".spv");
    for (const auto& compiled : {release, guarded}) {
      const auto outputs = compiled["outputs"].toArray();
      ASSERT_EQ(outputs.size(), count);
      std::vector<int> locations;
      for (const QJsonValue output : outputs) {
        EXPECT_EQ(output["type"].toString().toStdString(), "uvec4");
        EXPECT_TRUE(output["array"].toArray().isEmpty());
        locations.push_back(output["location"].toInt(-1));
      }
      std::ranges::sort(locations);
      for (int index = 0; index < count; ++index) {
        EXPECT_EQ(locations[index], index);
      }
    }

    // The source manifest covers the default eight-output module. Verify
    // the same upload layouts for every additional compiled variant.
    if (count < 8) {
      runTool(ATLAS_GLSLC,
              {"-O",
               "-g",
               "--target-env=vulkan1.3",
               QStringLiteral("-DATLAS_BLOCK_ID_ATTACHMENTS=%1").arg(count),
               "-I",
               root + "/..",
               "-o",
               debugFile,
               root + "/" + source});
      const auto named = reflect(debugFile);
      checkModule(named, release, source.toStdString());
      checkModule(named, guarded, source.toStdString());
    }
  }
}

} // namespace
} // namespace nim
