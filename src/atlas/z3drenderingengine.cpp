#include "z3drenderingengine.h"
#include "zscenejsonio.h"
#include "zcommandlineflags.h"

#include "z3dcanvas.h"
#include "z3dcompositor.h"
#include "z3dcameraparameter.h"
#include "zwidgetsgroup.h"
#include "zimgdoc.h"
#include "z3dimgview.h"
#include "zpunctadoc.h"
#include "z3dpunctaview.h"
#include "zswcdoc.h"
#include "z3dswcview.h"
#include "zmeshdoc.h"
#include "z3dmeshview.h"
#include "zskeletondoc.h"
#include "z3dskeletonview.h"
#include "z3danimationdoc.h"
#include "z3danimationtile.h"
#include "z3danimationview.h"
#include "z3dregionannotationview.h"
#include "zsaturateoperation.h"
#include "zvideoencoder.h"
#include "z3drenderglobalstate.h"
#include "z3dscratchresourcepool.h"
#include "zvulkancontext.h"
#include "zvulkandevice.h"
#include "zvulkanmemoryutils.h"
#include "zvulkan.h"
#include "z3dshadermanager.h"
#include "z3dgpuinfo.h"
#include "z3dgl.h"
#include "z3dboundedfilter.h"
#include "z3dfilter.h"
#include "z3dimgfilter.h"
#include "z3dmeshfilter.h"
#include "z3dperspectivebounds.h"
#include "zparameter.h"
#include "zcancellation.h"
#include "zcpuinfo.h"
#include "zexception.h"
#include "z3dperfcollector.h"
#include "z3drenderedframe.h"
#include "z3dexportcapacityerror.h"
#include "z3dtiledescriptor.h"
#include "zvulkantileworkerpool_p.h"
#include "zabslflagtypes.h"
#include "zqtexecutor.h"
#include "zrenderthreadexecutor_tls.h"
#include "zstringutils.h"
#include <folly/OperationCancelled.h>
#include <folly/executors/GlobalExecutor.h>
#include <folly/futures/Future.h>
#include <folly/coro/BlockingWait.h>
#include <folly/coro/Collect.h>
#include <folly/coro/Task.h>
#include <glbinding/glbinding.h>
#include <glbinding-aux/Meta.h>
#include <QCoreApplication>
#include <QContextMenuEvent>
#include <QOffscreenSurface>
#include <QStringList>

ABSL_DECLARE_FLAG(bool, atlas_enable_benchmark_raw_mip_export);
ABSL_DECLARE_FLAG(bool, atlas_enable_benchmark_screen_space_sufficiency_audit);
#include <QMetaObject>
#include <QMouseEvent>
#include <QScopedValueRollback>
#include <QSignalBlocker>
#include <QTemporaryDir>
#include <QTimer>
#include <QThread>
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <sstream>
#include <utility>

ABSL_FLAG(bool,
          atlas_debug_opengl,
          false,
          "Whether to check openGL error aggressively, default is false, can set to true for debugging");

ABSL_FLAG(bool,
          atlas_log_glbinding_context_switch,
          false,
          "Whether to log openGL context switch event, default is false");

namespace nim {

inline constexpr std::array<AbslEnumFlagValue<RenderBackend>, 2> kRenderBackendFlagValues{
  {
   {"opengl", RenderBackend::OpenGL},
   {"vulkan", RenderBackend::Vulkan},
   }
};

inline bool AbslParseFlag(absl::string_view text, RenderBackend* value, std::string* error)
{
  return parseAbslEnumFlag(text, value, error, "RenderBackend", kRenderBackendFlagValues);
}

inline std::string AbslUnparseFlag(RenderBackend value)
{
  return unparseAbslEnumFlag(value, kRenderBackendFlagValues);
}

} // namespace nim

ABSL_FLAG(nim::RenderBackend,
          atlas_default_render_backend,
          nim::RenderBackend::OpenGL,
          "Default 3D rendering backend at startup. Values: opengl, vulkan. "
          "This sets only the initial value of the 'Render Backend' global parameter; runtime controls such as the UI "
          "or an animation may change it later.");

ABSL_FLAG(bool,
          atlas_3d_smooth_navigation,
          true,
          "Favor smooth camera movement and resizing in single-device 3D views. Disable to start refining "
          "each preview immediately, which can show full detail sooner after movement stops.");

ABSL_FLAG(bool,
          atlas_log_benchmark_render_timings,
          false,
          "Log simple deterministic benchmark timings at fast-preview and final-render completion.");

ABSL_FLAG(
  std::vector<std::string>,
  atlas_vk_multi_device_tile_worker_indices,
  std::vector<std::string>{},
  "Preference-sorted Vulkan device indices participating in engine-owned multi-device rendering. "
  "A Vulkan 3D canvas prepends its canonical device when omitted; exact headless configuration requires at least "
  "two distinct compatible indices. Empty keeps direct rendering.");

ABSL_DECLARE_FLAG(std::string, output_image_name_prefix);
ABSL_DECLARE_FLAG(int32_t, output_image_name_field_width);
ABSL_DECLARE_FLAG(bool, animation_worker_temporary_frames);
ABSL_DECLARE_FLAG(int32_t, maximum_output_width);
ABSL_DECLARE_FLAG(int32_t, maximum_output_height);
ABSL_DECLARE_FLAG(bool, atlas_vk_copy_yflip_in_shader);

#if defined(__linux__)
ABSL_DECLARE_FLAG(bool, __use_EGL);
#endif

namespace {

// generic solution
template<class T>
int numDigits(T number)
{
  int digits = 0;
  if (number < 0) {
    digits = 1; // remove this line if '-' counts as a digit
  }
  while (number) {
    number /= 10;
    digits++;
  }
  return digits;
}

//// partial specialization optimization for 64-bit numbers
// template<>
// int numDigits(int64_t x)
//{
//   if (x == INT64_MIN) {
//     return 19 + 1;
//   }
//   if (x < 0) {
//     return numDigits(-x) + 1;
//   }
//
//   if (x >= 10000000000) {
//     if (x >= 100000000000000) {
//       if (x >= 10000000000000000) {
//         if (x >= 100000000000000000) {
//           if (x >= 1000000000000000000) {
//             return 19;
//           }
//           return 18;
//         }
//         return 17;
//       }
//       if (x >= 1000000000000000) {
//         return 16;
//       }
//       return 15;
//     }
//     if (x >= 1000000000000) {
//       if (x >= 10000000000000) {
//         return 14;
//       }
//       return 13;
//     }
//     if (x >= 100000000000) {
//       return 12;
//     }
//     return 11;
//   }
//   if (x >= 100000) {
//     if (x >= 10000000) {
//       if (x >= 100000000) {
//         if (x >= 1000000000) {
//           return 10;
//         }
//         return 9;
//       }
//       return 8;
//     }
//     if (x >= 1000000) {
//       return 7;
//     }
//     return 6;
//   }
//   if (x >= 100) {
//     if (x >= 1000) {
//       if (x >= 10000) {
//         return 5;
//       }
//       return 4;
//     }
//     return 3;
//   }
//   if (x >= 10) {
//     return 2;
//   }
//   return 1;
// }

// partial specialization optimization for 32-bit numbers
template<>
int numDigits(int32_t x)
{
  if (x == INT32_MIN) {
    return 10 + 1;
  }
  if (x < 0) {
    return numDigits(-x) + 1;
  }

  if (x >= 10000) {
    if (x >= 10000000) {
      if (x >= 100000000) {
        if (x >= 1000000000) {
          return 10;
        }
        return 9;
      }
      return 8;
    }
    if (x >= 100000) {
      if (x >= 1000000) {
        return 7;
      }
      return 6;
    }
    return 5;
  }
  if (x >= 100) {
    if (x >= 1000) {
      return 4;
    }
    return 3;
  }
  if (x >= 10) {
    return 2;
  }
  return 1;
}

} // namespace

namespace nim {

namespace {

// Resume refinement after about two missed 60 Hz input events. Independently,
// give a busy preview enough time to finish a depth-peeling pass during a drag.
// Cancelling every 32 ms can otherwise prevent any camera updates reaching Qt.
constexpr auto kMotionIdleInterval = std::chrono::milliseconds(32);
constexpr auto kMotionPreviewLimit = std::chrono::milliseconds(100);

constexpr int kDefaultTileBorder = 128;

bool shouldFlipYWhenSaving(RenderBackend backend)
{
  if (backend == RenderBackend::OpenGL) {
    return true;
  }
  if (backend == RenderBackend::Vulkan) {
    // Vulkan: UI orientation is controlled by atlas_vk_copy_yflip_in_shader.
    // When the compositor does *not* apply the flip in the final copy shader,
    // the host buffer effectively matches OpenGL's bottom-origin convention and
    // must be flipped before saving to a top-origin image file.
    return !absl::GetFlag(FLAGS_atlas_vk_copy_yflip_in_shader);
  }
  return false;
}

ZImg colorBufferToValidRGBAImg(const Z3DLocalColorBuffer& buffer,
                               const Z3DTileDescriptor& tile,
                               RenderBackend backend,
                               bool flipY)
{
  const glm::uvec2 attachmentExtent = tile.attachmentExtent();
  const glm::uvec2 validOrigin = tile.validAttachmentOrigin();
  const glm::uvec2 validExtent = tile.validOutputExtent();
  CHECK_EQ(buffer.width, attachmentExtent.x);
  CHECK_EQ(buffer.height, attachmentExtent.y);

  // OpenGL downloads BGRA into host storage. Vulkan exposes mapped RGBA.
  // Convert only the valid pixels, dropping the guard before unpremultiplying.
  constexpr size_t kColorChannelCount = 4u;
  const size_t sourceStride = static_cast<size_t>(attachmentExtent.x) * kColorChannelCount;
  const bool bgra = backend == RenderBackend::OpenGL;
  const size_t redOffset = bgra ? 2u : 0u;
  const size_t blueOffset = bgra ? 0u : 2u;
  const uint8_t* pixels = bgra ? buffer.data.data() : buffer.external;
  CHECK(pixels);
  if (bgra) {
    CHECK_GE(buffer.data.size(), sourceStride * attachmentExtent.y);
  } else {
    CHECK(buffer.externalStride == 0u || buffer.externalStride == sourceStride)
      << "Unexpected mapped Vulkan tile row stride";
  }

  ZImg result(ZImgInfo(validExtent.x, validExtent.y, 1, kColorChannelCount));
  result.infoRef().lastChannelIsAlphaChannel = true;
  auto* const red = result.channelData<uint8_t>(0u);
  auto* const green = result.channelData<uint8_t>(1u);
  auto* const blue = result.channelData<uint8_t>(2u);
  auto* const alpha = result.channelData<uint8_t>(3u);

  constexpr uint8_t kOpaqueAlpha = std::numeric_limits<uint8_t>::max();
  for (size_t outputY = 0u; outputY < validExtent.y; ++outputY) {
    const size_t validY = flipY ? validExtent.y - 1u - outputY : outputY;
    const size_t sourceY = static_cast<size_t>(validOrigin.y) + validY;
    const uint8_t* source = pixels + sourceY * sourceStride + static_cast<size_t>(validOrigin.x) * kColorChannelCount;
    const size_t destinationRowOffset = outputY * validExtent.x;
    for (size_t outputX = 0u; outputX < validExtent.x; ++outputX) {
      const size_t sourceOffset = outputX * kColorChannelCount;
      const size_t destinationOffset = destinationRowOffset + outputX;
      const uint8_t sourceAlpha = source[sourceOffset + 3u];
      alpha[destinationOffset] = sourceAlpha;

      if (sourceAlpha == 0u) {
        red[destinationOffset] = 0u;
        green[destinationOffset] = 0u;
        blue[destinationOffset] = 0u;
      } else if (sourceAlpha == kOpaqueAlpha) {
        red[destinationOffset] = source[sourceOffset + redOffset];
        green[destinationOffset] = source[sourceOffset + 1u];
        blue[destinationOffset] = source[sourceOffset + blueOffset];
      } else {
        // Match ZImg::correctPreMultipliedColor(): uint8 alpha is first
        // normalized to [0, 1], then each color channel uses saturating divide.
        const double normalizedAlpha = static_cast<double>(sourceAlpha) / static_cast<double>(kOpaqueAlpha);
        red[destinationOffset] = saturate_div(source[sourceOffset + redOffset], normalizedAlpha);
        green[destinationOffset] = saturate_div(source[sourceOffset + 1u], normalizedAlpha);
        blue[destinationOffset] = saturate_div(source[sourceOffset + blueOffset], normalizedAlpha);
      }
    }
  }

  return result;
}

glm::uvec2 saveAssemblyOrigin(const Z3DTileDescriptor& tile, bool flipYForSave)
{
  // If the complete host image will be flipped before saving, retain the
  // descriptor's bottom-left row order. Otherwise paste the top-left-oriented
  // tile directly at its explicitly converted top-left frame origin.
  return flipYForSave ? tile.validOutputOrigin() : tile.topLeftAssemblyOrigin();
}

Z3DGpuInfo::GenericCaps genericCapsFromVulkanPhysicalDevice(vk::raii::PhysicalDevice& physicalDevice)
{
  const auto props = physicalDevice.getProperties();
  const auto features = physicalDevice.getFeatures();
  const auto memoryProperties = physicalDevice.getMemoryProperties();

  Z3DGpuInfo::GenericCaps caps;
  caps.maxTextureSize = props.limits.maxImageDimension2D;
  caps.max3DTextureSize = props.limits.maxImageDimension3D;
  caps.maxArrayTextureLayers = static_cast<int>(props.limits.maxImageArrayLayers);
  caps.maxColorAttachments = static_cast<int>(props.limits.maxColorAttachments);
  caps.maxTextureAnisotropy = (features.samplerAnisotropy ? props.limits.maxSamplerAnisotropy : 1.0f);
  caps.gpuMemoryCapacityMB = vulkanDeviceLocalMemoryBytes(memoryProperties) / (1024ull * 1024ull);
  caps.gpuMemoryCapacitySource = QStringLiteral("Vulkan device-local memory heaps");
  caps.maxViewportDim =
    static_cast<int>(std::min(props.limits.maxViewportDimensions[0], props.limits.maxViewportDimensions[1]));

  // These caps are OpenGL-specific call sites that still need conservative
  // values while the renderer is running on Vulkan.
  caps.maxCombinedTextureImageUnits = 48;
  caps.maxTextureImageUnits = 16;
  caps.maxVertexTextureImageUnits = 16;
  caps.maxGeometryTextureImageUnits = 16;
  caps.maxTextureBufferSize = static_cast<int>(props.limits.maxTexelBufferElements);
  caps.maxDrawBuffer = static_cast<int>(props.limits.maxColorAttachments);

  return caps;
}

bool supportsCanonicalGpuPlanning(const Z3DGpuInfo::GenericCaps& workerCaps)
{
  const auto& canonicalCaps = Z3DGpuInfo::instance();
  const uint32_t canonicalMaxTextureSize = canonicalCaps.maxTextureSize();
  return workerCaps.maxTextureSize >= canonicalMaxTextureSize &&
         workerCaps.maxViewportDim >= static_cast<int>(canonicalMaxTextureSize) &&
         workerCaps.max3DTextureSize >= canonicalCaps.max3DTextureSize() &&
         workerCaps.maxArrayTextureLayers >= canonicalCaps.maxArrayTextureLayers() &&
         workerCaps.gpuMemoryCapacityMB >= canonicalCaps.gpuMemoryCapacityMB();
}

void updateGenericGpuInfoFromVulkanPhysicalDevice(vk::raii::PhysicalDevice& physicalDevice)
{
  Z3DGpuInfo::instance().overrideGenericCaps(genericCapsFromVulkanPhysicalDevice(physicalDevice));
  VLOG(1) << "Updated Z3DGpuInfo caps from Vulkan device";
}

bool useFrameMajorAnimationExport(std::span<Z3DFilter* const> filters)
{
  // A mesh LOD selection covers the entire frame. Image layers benefit from
  // revisiting one tile across frames. Include hidden filters since visibility
  // can change during the animation.
  bool hasMeshSource = false;
  for (const auto* filter : filters) {
    if (dynamic_cast<const Z3DImgFilter*>(filter)) {
      return false;
    }
    if (const auto* mesh = dynamic_cast<const Z3DMeshFilter*>(filter); mesh && mesh->hasRuntimeMeshSource()) {
      hasMeshSource = true;
    }
  }
  return hasMeshSource;
}

std::pair<QString, QString> animationTilePaths(const QDir& directory,
                                               int frameIndex,
                                               const Z3DTileDescriptor& tile,
                                               Z3DScreenShotType screenshotType)
{
  const auto origin = tile.validOutputOrigin();
  const auto path = directory.filePath(QString("%1_%2_%3").arg(frameIndex).arg(origin.x).arg(origin.y));
  if (screenshotType == Z3DScreenShotType::MonoView) {
    return {path + ".tile", {}};
  }
  return {path + "_left.tile", path + "_right.tile"};
}

void saveRenderedImage(const ZImg& image, const QString& filename, const ZImgWriteParameters& params = {})
{
  image.save(filename, FileFormat::Unknown, params);
  LOG(INFO) << fmt::format("Saved rendering ({}, {}) to file: {}", image.width(), image.height(), filename);
}

size_t directAnimationWindow(int width, int height, Z3DScreenShotType type, int frameCount)
{
  // Include the frame being rendered. Leave most host memory for the scene,
  // caches and capture scratch, including stereo concatenation and resizing.
  const auto& cpu = ZCpuInfo::instance();
  constexpr size_t kMaxFramesInFlight = 8;
  constexpr uint64_t kFrameMemoryDivisor = 8;
  const uint64_t bytesPerFrame = uint64_t(width) * uint64_t(height) * 4 * (type == Z3DScreenShotType::MonoView ? 1 : 2);
  const size_t memoryWindow = cpu.nPhysicalRAM / kFrameMemoryDivisor / bytesPerFrame;
  return std::min({static_cast<size_t>(frameCount), cpu.nPhysicalCores, memoryWindow, kMaxFramesInFlight});
}

folly::coro::Task<void> composeAnimationFrameAsync(QDir tileDirectory,
                                                   QDir frameDirectory,
                                                   const QString& namePrefix,
                                                   int fieldWidth,
                                                   int frameIndex,
                                                   int width,
                                                   int height,
                                                   std::shared_ptr<const std::vector<Z3DTileDescriptor>> tiles,
                                                   bool flipYForSave,
                                                   Z3DScreenShotType screenshotType,
                                                   ZImgWriteParameters frameWrite,
                                                   folly::CancellationToken cancellationToken)
{
  CHECK(tiles);
  CHECK(!tiles->empty());
  maybeCancel(cancellationToken);

  QString targetFilename = QString("%1%2.png").arg(namePrefix).arg(frameIndex, fieldWidth, 10, QChar('0'));
  const QString targetFilepath = frameDirectory.filePath(targetFilename);

  // Full stereo can paste straight into the final image. Half stereo must
  // finish each eye before filtering, including across tile boundaries.
  const bool stereo = screenshotType != Z3DScreenShotType::MonoView;
  const bool half = screenshotType == Z3DScreenShotType::HalfSideBySideStereoView;
  const auto eyeWidth = static_cast<size_t>(width);
  ZImg img(ZImgInfo(stereo && !half ? 2 * eyeWidth : eyeWidth, height, 1, 4));
  img.infoRef().lastChannelIsAlphaChannel = true;
  ZImg right;
  if (half) {
    right = ZImg(img.info());
  }

  for (const Z3DTileDescriptor& tile : *tiles) {
    maybeCancel(cancellationToken);

    const auto pasteOrigin = saveAssemblyOrigin(tile, flipYForSave);
    const auto [filepath, rightFilepath] = animationTilePaths(tileDirectory, frameIndex, tile, screenshotType);
    const auto pasteTile = [&](const QString& path, ZImg& target, size_t xOffset) {
      // A missing or unreadable tile must fail the frame before it is saved.
      const ZVoxelCoordinate pasteCoordinate(xOffset + pasteOrigin.x, pasteOrigin.y);
      target.pasteImg(Z3DAnimationTile::read(path, tile.validOutputExtent()), pasteCoordinate);
      if (!QFile::remove(path)) {
        LOG(WARNING) << "Failed to remove composed tile file: " << path;
      }
    };
    pasteTile(filepath, img, 0);
    if (stereo) {
      pasteTile(rightFilepath, half ? right : img, half ? 0 : eyeWidth);
    }
  }

  maybeCancel(cancellationToken);
  if (half) {
    img = packZ3DStereoPair(std::move(img), std::move(right), screenshotType);
  }
  if (flipYForSave) {
    img.flip(Dimension::Y);
  }
  saveRenderedImage(img, targetFilepath, frameWrite);
  co_return;
}

} // namespace

struct Z3DRenderingEngine::PendingVulkanTile
{
  PendingVulkanTile(const Z3DTileDescriptor& tileDescriptor, bool stereo)
    : tile(tileDescriptor)
    , renderStereoPair(stereo)
  {}

  Z3DTileDescriptor tile;
  bool renderStereoPair = false;
  uint64_t renderFrameToken = 0u;
};

struct Z3DRenderingEngine::VulkanTileRenderState
{
  // Adjacent objects often have the same filter layout. Reuse only the key
  // strings within one publish or apply traversal. Values always come from the
  // current object and the worker still resolves each parameter by name.
  class ParameterKeys
  {
  public:
    json::object capture(const Z3DFilter& filter)
    {
      const auto& parameters = filter.parameters();
      json::object values;
      values.reserve(parameters.size());
      for (size_t i = 0; i < parameters.size(); ++i) {
        CHECK(parameters[i]);
        const auto& parameter = *parameters[i];
        values[key(i, parameter)] = parameter.jsonValue();
      }
      return values;
    }

    void apply(Z3DFilter& filter, const json::object& values)
    {
      const auto& parameters = filter.parameters();
      for (size_t i = 0; i < parameters.size(); ++i) {
        CHECK(parameters[i]);
        auto& parameter = *parameters[i];
        const auto it = values.find(key(i, parameter));
        if (it != values.end()) {
          parameter.readValue(it->value());
        } else {
          // Keep legacy aliases and missing-key diagnostics in ZParameter.
          parameter.read(values);
        }
      }
    }

  private:
    struct Entry
    {
      const QMetaObject* type = nullptr;
      QString name;
      std::string key;
    };

    const std::string& key(size_t index, const ZParameter& parameter)
    {
      if (index == m_entries.size()) {
        m_entries.emplace_back();
      }
      auto& entry = m_entries[index];
      const auto* type = parameter.metaObject();
      const auto name = parameter.name();
      if (entry.type != type || entry.name != name) {
        // A QString can borrow storage. Keep the comparison name independent
        // of any parameter mutations triggered during application.
        entry = Entry{type, QString(name.constData(), name.size()), parameter.jsonKey().toStdString()};
      }
      return entry.key;
    }

    std::vector<Entry> m_entries;
  };

  struct ObjectState
  {
    size_t objectId;
    QString viewType;
    json::object parameters;
    bool selected;
  };

  json::object generalState;
  std::vector<ObjectState> objectStates;
  float devicePixelRatio = 1.f;
  Z3DCamera camera;
};

void Z3DRenderingEngine::CheckOpenGLStateFilterWrapper::afterFilterProcess(const Z3DFilter* p)
{
  checkState(p);
}

void Z3DRenderingEngine::CheckOpenGLStateFilterWrapper::beforeNetworkProcess()
{
  checkState(nullptr);
}

void Z3DRenderingEngine::CheckOpenGLStateFilterWrapper::checkState(const Z3DFilter* p)
{
  if (!checkGLState(GL_BLEND, false)) {
    glDisable(GL_BLEND);
    warn(p, "GL_BLEND was enabled");
  }

  if (!checkGLState(GL_BLEND_SRC, GL_ONE) || !checkGLState(GL_BLEND_DST, GL_ZERO)) {
    glBlendFunc(GL_ONE, GL_ZERO);
    warn(p, "Modified BlendFunc");
  }

  if (!checkGLState(GL_DEPTH_TEST, false)) {
    glDisable(GL_DEPTH_TEST);
    warn(p, "GL_DEPTH_TEST was enabled");
  }

  if (!checkGLState(GL_CULL_FACE, false)) {
    glDisable(GL_CULL_FACE);
    warn(p, "GL_CULL_FACE was enabled");
  }

  if (!checkGLState(GL_COLOR_CLEAR_VALUE, glm::vec4(0.f))) {
    glClearColor(0.f, 0.f, 0.f, 0.f);
    warn(p, "glClearColor() was not set to all zeroes");
  }

  if (!checkGLState(GL_DEPTH_CLEAR_VALUE, 1.f)) {
    glClearDepth(1.0);
    warn(p, "glClearDepth() was not set to 1.0");
  }

  if (!checkGLState(GL_LINE_WIDTH, 1.f)) {
    glLineWidth(1.f);
    warn(p, "glLineWidth() was not set to 1.0");
  }

  if (!checkGLState(GL_ACTIVE_TEXTURE, GL_TEXTURE0)) {
    glActiveTexture(GL_TEXTURE0);
    warn(p, "glActiveTexture was not set to GL_TEXTURE0");
  }

#if !defined(ATLAS_USE_CORE_PROFILE) && defined(ATLAS_SUPPORT_FIXED_PIPELINE)
  if (!checkGLState(GL_MATRIX_MODE, GL_MODELVIEW)) {
    glMatrixMode(GL_MODELVIEW);
    warn(p, "glMatrixMode was not set to GL_MODELVIEW");
  }

  if (!checkGLState(GL_TEXTURE_1D, false)) {
    glDisable(GL_TEXTURE_1D);
    warn(p, "GL_TEXTURE_1D was enabled");
  }

  if (!checkGLState(GL_TEXTURE_2D, false)) {
    glDisable(GL_TEXTURE_2D);
    warn(p, "GL_TEXTURE_2D was enabled");
  }

  if (!checkGLState(GL_TEXTURE_3D, false)) {
    glDisable(GL_TEXTURE_3D);
    warn(p, "GL_TEXTURE_3D was enabled");
  }
#endif

  GLint id;
  glGetIntegerv(GL_CURRENT_PROGRAM, &id);
  if (id != 0) {
    glUseProgram(0);
    warn(p, "A shader was active");
  }

  // can not check this as we are drawing to QOpenglWidget's (Qt5) fbo which is not 0
#if 0
  if (Z3DRenderTarget::currentBoundDrawFBO() != 0) {
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    warn(p, "A render target was bound (releaseTarget() missing?)");
  }
#endif

  if (!checkGLState(GL_DEPTH_FUNC, GL_LESS)) {
    glDepthFunc(GL_LESS);
    warn(p, "glDepthFunc was not set to GL_LESS");
  }

  if (!checkGLState(GL_CULL_FACE_MODE, GL_BACK)) {
    glCullFace(GL_BACK);
    warn(p, "glCullFace was not set to GL_BACK");
  }
}

void Z3DRenderingEngine::CheckOpenGLStateFilterWrapper::warn(const Z3DFilter* p, const char* message)
{
  if (p) {
    LOG(WARNING) << "Invalid OpenGL state after processing " << p->className() << " : " << message;
  } else {
    LOG(WARNING) << "Invalid OpenGL state before network processing: " << message;
  }
}

void Z3DRenderingEngine::ProfileFilterWrapper::afterFilterProcess(const Z3DFilter* p)
{
  if (!Z3DPerfCollector::enabled()) {
    return;
  }
  m_benchTimer.recordEvent(p->className().toStdString());
}

void Z3DRenderingEngine::ProfileFilterWrapper::beforeNetworkProcess()
{
  if (!Z3DPerfCollector::enabled()) {
    return;
  }
  const uint64_t token = Z3DRenderGlobalState::instance().currentRenderFrameToken();
  m_benchTimer.resetAndStart(fmt::format("Network [frame#{}]", token));
}

void Z3DRenderingEngine::ProfileFilterWrapper::afterNetworkProcess()
{
  if (!Z3DPerfCollector::enabled()) {
    return;
  }
  STOP_AND_LOG(m_benchTimer)
}

Z3DRenderingEngine::Z3DRenderingEngine(ZDoc& doc, QObject* parent)
  : Z3DRenderingEngine(doc, Role::Canonical, std::nullopt, parent)
{}

Z3DRenderingEngine::Z3DRenderingEngine(ZDoc& doc,
                                       Role role,
                                       std::optional<ZVulkanDeviceSupport::DeviceSelection> exactVulkanSelection,
                                       QObject* parent)
  : QObject(parent)
  , m_role(role)
  , m_exactVulkanSelection(std::move(exactVulkanSelection))
  , m_ownedRenderThreadExecutor(std::make_unique<ZQtExecutor>(this, "Z3DRenderingEngine"))
  , m_doc(doc)
  , m_smoothNavigation(absl::GetFlag(FLAGS_atlas_3d_smooth_navigation))
  , m_numObjsBefore(m_doc.numObjs())
{
  CHECK(m_ownedRenderThreadExecutor != nullptr);
  CHECK_EQ(m_role == Role::VulkanTileWorker, m_exactVulkanSelection.has_value());

  m_eventTypes = boost::unordered_flat_set<QEvent::Type>{QEvent::ContextMenu,
                                                         QEvent::MouseButtonPress,
                                                         QEvent::MouseButtonRelease,
                                                         QEvent::MouseMove,
                                                         QEvent::MouseButtonDblClick,
                                                         QEvent::Wheel,
                                                         QEvent::KeyPress,
                                                         QEvent::KeyRelease,
                                                         QEvent::FocusOut,
                                                         QEvent::WindowDeactivate,
                                                         QEvent::UngrabMouse,
                                                         QEvent::UpdateRequest,
                                                         QEvent::LayoutRequest};

  if (m_role == Role::VulkanTileWorker) {
    // A Vulkan-only worker never creates GL resources or a canvas surface.
    return;
  }

#if defined(__linux__)
  if (absl::GetFlag(FLAGS___use_EGL)) {
    return;
  }
#endif
  // need to be created in main gui thread
  // see https://bugreports.qt.io/browse/QTBUG-87115
  m_offscreenSurface = std::make_unique<QOffscreenSurface>();
  m_offscreenSurface->setFormat(QSurfaceFormat::defaultFormat());
  m_offscreenSurface->create();
  if (!m_offscreenSurface->isValid()) {
    LOG(ERROR) << "Can not create OpenGL Offscreen surface";
  }
}

std::vector<ZVulkanDeviceSupport::DeviceSelection> Z3DRenderingEngine::compatibleVulkanTileWorkerSelections() const
{
  CHECK(m_role == Role::Canonical) << "Only a canonical rendering engine can create tile workers";
  CHECK(m_initialized);
  CHECK(static_cast<RenderBackend>(m_globalParas->renderBackend.associatedData()) == RenderBackend::Vulkan);
  CHECK(m_compositor->rendererBase().activeBackend() == RenderBackend::Vulkan);
  CHECK(m_ownedRenderThreadExecutor->target() != nullptr);
  CHECK(QThread::currentThread() == m_ownedRenderThreadExecutor->target()->thread())
    << "Vulkan tile workers must be configured on the canonical rendering thread";
  CHECK(currentRenderThreadExecutorOrNull() == m_ownedRenderThreadExecutor.get())
    << "The canonical rendering-thread executor must be installed before worker configuration";
  CHECK(m_vkContext != nullptr);

  std::vector<ZVulkanDeviceSupport::DeviceSelection> selections;
  selections.reserve(m_vkContext->deviceCount());
  for (size_t index = 0u; index < m_vkContext->deviceCount(); ++index) {
    if (!m_vkContext->deviceSupport(index).compatible()) {
      continue;
    }
    const auto workerCaps = genericCapsFromVulkanPhysicalDevice(m_vkContext->physicalDevice(index));
    if (!supportsCanonicalGpuPlanning(workerCaps)) {
      VLOG(1) << "Excluding Vulkan tile-worker device " << index
              << " because its image-planning limits are below the canonical device";
      continue;
    }
    selections.push_back(m_vkContext->deviceSelection(index));
  }
  CHECK(!selections.empty()) << "The canonical Vulkan context has no compatible tile-worker adapter";
  return selections;
}

ZVulkanDeviceSupport::DeviceSelection Z3DRenderingEngine::activeVulkanDeviceSelection() const
{
  CHECK(QThread::currentThread() == thread());
  CHECK(m_initialized);
  CHECK(m_globalParas != nullptr);
  CHECK(static_cast<RenderBackend>(m_globalParas->renderBackend.associatedData()) == RenderBackend::Vulkan);
  CHECK(m_compositor != nullptr);
  CHECK(m_compositor->rendererBase().activeBackend() == RenderBackend::Vulkan);
  CHECK(m_vkContext != nullptr);
  return m_vkContext->selectedDeviceSelection();
}

void Z3DRenderingEngine::configureVulkanTileWorkers(std::span<const ZVulkanDeviceSupport::DeviceSelection> selections)
{
  CHECK(m_role == Role::Canonical);
  CHECK(QThread::currentThread() == thread())
    << "Vulkan tile workers must be configured on the canonical engine thread";
  CHECK(m_vulkanTileWorkerPool == nullptr) << "An active Vulkan device set cannot be replaced";
  CHECK(!m_vulkanInteractivePresentationActive);
  if (selections.empty()) {
    return;
  }

  m_vulkanTileWorkerPool = std::make_unique<ZVulkanTileWorkerPool>(*this, selections);
  if (!m_canvas) {
    return;
  }
  m_vulkanInteractiveInvalidationConnection =
    connect(m_compositor.get(), &Z3DCompositor::sceneParaUpdated, this, [this]() {
      CHECK(m_vulkanTileWorkerPool != nullptr);
      m_vulkanTileWorkerPool->invalidateInteractiveQueries();
    });
  updateVulkanInteractivePresentation();
  if (m_canvas && m_vulkanInteractivePresentationActive) {
    QCoreApplication::postEvent(this, new QEvent(QEvent::UpdateRequest), Qt::LowEventPriority);
  }
}

void Z3DRenderingEngine::releaseVulkanTileWorkerPool()
{
  CHECK(QThread::currentThread() == thread());
  if (m_vulkanTileWorkerPool == nullptr) {
    CHECK(!m_vulkanInteractivePresentationActive);
    return;
  }

  // Restoration can allocate canonical-device targets and therefore fail.
  // Always detach presentation and destroy every worker before propagating
  // that failure.
  auto releaseGuard = folly::makeGuard([this]() {
    QObject::disconnect(m_vulkanInteractiveInvalidationConnection);
    m_vulkanInteractiveInvalidationConnection = {};
    if (m_vulkanInteractivePresentationActive && m_canvas) {
      const QPointer<Z3DCanvas> canvas = m_canvas;
      const bool queued = QMetaObject::invokeMethod(
        canvas,
        [canvas]() {
          if (canvas) {
            canvas->setRegionalPresentationEnabled(false);
          }
        },
        Qt::QueuedConnection);
      CHECK(queued) << "Failed to disable regional presentation during Vulkan worker release";
    }
    m_vulkanInteractivePresentationActive = false;
    m_vulkanInteractiveRegion.reset();
    m_progress = 0.0;
    m_vulkanTileWorkerPool.reset();
  });
  restoreDirectRenderingConfiguration();
}

void Z3DRenderingEngine::releaseVulkanTileWorkerPoolAfterFailure(const char* operation) noexcept
{
  CHECK(operation != nullptr);
  try {
    releaseVulkanTileWorkerPool();
  }
  catch (const std::exception& cleanupError) {
    LOG(ERROR) << "Failed to restore canonical direct rendering after " << operation << ": " << cleanupError.what();
  }
  catch (...) {
    LOG(ERROR) << "Failed to restore canonical direct rendering after " << operation << " with an unknown exception";
  }
}

bool Z3DRenderingEngine::configureVulkanTileWorkersFromPreferenceIndices(std::span<const std::string> indices,
                                                                         QString& error)
{
  CHECK(m_role == Role::Canonical);
  CHECK(QThread::currentThread() == thread())
    << "Vulkan tile-worker device indices must be resolved on the canonical engine thread";
  CHECK(m_vulkanTileWorkerPool == nullptr) << "An active Vulkan device set cannot be replaced";
  error.clear();

  if (indices.empty()) {
    return true;
  }
  if (indices.size() < 2u) {
    error = "--atlas_vk_multi_device_tile_worker_indices requires at least two device indices";
    return false;
  }
  if (static_cast<RenderBackend>(m_globalParas->renderBackend.associatedData()) != RenderBackend::Vulkan ||
      m_compositor->rendererBase().activeBackend() != RenderBackend::Vulkan) {
    error = "--atlas_vk_multi_device_tile_worker_indices requires the active Vulkan rendering backend";
    return false;
  }

  const auto compatibleSelections = compatibleVulkanTileWorkerSelections();
  std::vector<ZVulkanDeviceSupport::DeviceSelection> resolvedSelections;
  resolvedSelections.reserve(indices.size());
  for (const std::string& indexText : indices) {
    size_t preferenceIndex = 0u;
    if (!stringToValueNoThrow(indexText, preferenceIndex)) {
      error = QString("invalid Vulkan tile-worker device index %1").arg(QString::fromStdString(indexText));
      return false;
    }

    const auto selectionIt =
      std::find_if(compatibleSelections.begin(), compatibleSelections.end(), [preferenceIndex](const auto& selection) {
        return selection.preferenceIndex == preferenceIndex;
      });
    if (selectionIt == compatibleSelections.end()) {
      error =
        QString("Vulkan device index %1 is unavailable or incompatible with Atlas tile rendering").arg(preferenceIndex);
      return false;
    }
    if (std::ranges::any_of(resolvedSelections, [&](const auto& known) {
          return known.preferenceIndex == selectionIt->preferenceIndex;
        })) {
      error = QString("Vulkan tile-worker device index %1 was specified more than once").arg(preferenceIndex);
      return false;
    }
    if (std::ranges::any_of(resolvedSelections, [&](const auto& known) {
          return known.expectedDeviceUuid == selectionIt->expectedDeviceUuid;
        })) {
      error = QString("Vulkan tile-worker device index %1 resolves to an already selected physical device")
                .arg(preferenceIndex);
      return false;
    }
    resolvedSelections.push_back(*selectionIt);
  }

  try {
    configureVulkanTileWorkers(resolvedSelections);
  }
  catch (const std::exception& e) {
    error = QString::fromStdString(fmt::format("Vulkan tile-worker configuration failed: {}", e.what()));
    return false;
  }
  return true;
}

Z3DRenderingEngine::~Z3DRenderingEngine()
{
  VLOG(1) << "in engine destructor";
  CHECK(QThread::currentThread() == this->thread()) << "Z3DRenderingEngine must be destroyed on its owning thread";
  m_shuttingDown = true;
  detachCanvas();
  VLOG(1) << "canvas detached";
  QObject::disconnect(m_vulkanInteractiveInvalidationConnection);
  m_vulkanInteractiveInvalidationConnection = {};
  m_vulkanTileWorkerPool.reset();
  stopVulkanCompletionPolling();
  drainVulkanFrameExecutorForTeardown();

  if (m_context) {
    getGLFocus();
    // Proactively release cached shaders only for an engine that actually owns
    // a live GL context. A Vulkan-only worker must not disturb another engine's
    // process-wide GL shader cache.
    Z3DShaderManager::instance().clear();
  }

  if (currentRenderThreadExecutorOrNull() == m_ownedRenderThreadExecutor.get()) {
    setCurrentRenderThreadExecutor(nullptr);
  }
}

const ZDoc& Z3DRenderingEngine::doc() const
{
  return m_doc;
}

bool Z3DRenderingEngine::permitsDocumentMutationFrom3DView() const noexcept
{
  return m_role == Role::Canonical;
}

void Z3DRenderingEngine::checkCanonicalDocumentMutation() const
{
  CHECK(permitsDocumentMutationFrom3DView()) << "Only the canonical engine may originate document mutations";
}

ZQtExecutor& Z3DRenderingEngine::renderThreadExecutor()
{
  CHECK(m_ownedRenderThreadExecutor != nullptr);
  return *m_ownedRenderThreadExecutor;
}

const ZQtExecutor& Z3DRenderingEngine::renderThreadExecutor() const
{
  CHECK(m_ownedRenderThreadExecutor != nullptr);
  return *m_ownedRenderThreadExecutor;
}

void Z3DRenderingEngine::cancelActiveRender()
{
  Z3DRenderGlobalState::instance().requestCancellation();
}

void Z3DRenderingEngine::cancelCapture()
{
  Z3DRenderGlobalState::instance().requestCaptureCancellation();
}

void Z3DRenderingEngine::cancelLongRendering()
{
  cancelActiveRender();
  if (m_globalParas) {
    m_globalParas->requestMeshLodViewCancellation();
  }
}

void Z3DRenderingEngine::cancelForCanvasMotion()
{
  if (!m_smoothNavigation) {
    cancelLongRendering();
    return;
  }

  // A slow preview can otherwise be cancelled on every move, leaving the
  // canvas frozen until release. Bound the grace period from the start of
  // the pass. Further input cannot extend it or cancel a later render.
  if (m_globalParas) {
    m_globalParas->requestMeshLodViewCancellation();
  }
  {
    const std::scoped_lock lock(m_previewMutex);
    const auto now = std::chrono::steady_clock::now();
    if (now < m_previewDeadline && !m_motionPreview.expired()) {
      if (!std::exchange(m_previewCancellationScheduled, true)) {
        const auto remaining = std::chrono::ceil<std::chrono::milliseconds>(m_previewDeadline - now);
        QTimer::singleShot(remaining, Qt::PreciseTimer, [preview = m_motionPreview]() {
          if (auto source = preview.lock()) {
            source->requestCancellation();
          }
        });
      }
      return;
    }
  }
  cancelActiveRender();
}

void Z3DRenderingEngine::cancelSupersededCanvasPreview()
{
  // Only a move during this preview could have scheduled its cancellation.
  // On release, let the final camera position through without cancelling a
  // preview that already represents it.
  std::shared_ptr<folly::CancellationSource> preview;
  {
    const std::scoped_lock lock(m_previewMutex);
    if (m_previewCancellationScheduled) {
      preview = m_motionPreview.lock();
    }
  }
  if (preview) {
    preview->requestCancellation();
  }
}

std::shared_ptr<ZWidgetsGroup> Z3DRenderingEngine::viewSettingWidgetsGroupOf(size_t id)
{
  if (id == 1) {
    return m_compositor->backgroundWidgetsGroup();
  } else if (id == 2) {
    return m_compositor->axisWidgetsGroup();
  } else if (id == 3) {
    return m_globalParas->widgetsGroup(false, *this);
  } else {
    for (auto& objView : m_3dObjViews) {
      std::shared_ptr<ZWidgetsGroup> wg = objView->viewSettingWidgetsGroupOf(id);
      if (wg) {
        return wg;
      }
    }
  }
  return {};
}

QWidget* Z3DRenderingEngine::globalParasWidget()
{
  return m_globalParas->widgetsGroup(true, *this)->createWidget(false);
}

QWidget* Z3DRenderingEngine::backgroundWidget()
{
  return m_compositor->backgroundWidgetsGroup()->createWidget(false);
}

QWidget* Z3DRenderingEngine::axisWidget()
{
  return m_compositor->axisWidgetsGroup()->createWidget(false);
}

void Z3DRenderingEngine::updateBoundBox()
{
  m_boundBox.reset();
  for (auto& objView : m_3dObjViews) {
    m_boundBox.expand(objView->boundBox());
  }
  if (m_boundBox.empty()) {
    // nothing visible
    m_boundBox.setMinCorner(glm::dvec3(0.0));
    m_boundBox.setMaxCorner(glm::dvec3(.01));
  }
  m_boundBox.setMaxCorner(glm::max(m_boundBox.maxCorner, m_boundBox.minCorner + .01));
  if (m_role == Role::Canonical) {
    if (m_numObjsBefore == 0 && m_doc.numObjs() > 0) {
      resetCamera();
    } else {
      resetCameraClippingRange();
    }
  }
  m_numObjsBefore = m_doc.numObjs();

  VLOG(2) << json::value_from(m_boundBox);
  // Update global cuts using explicit binding modes
  m_globalParas->applyBoundsForCuts(m_boundBox);
}

void Z3DRenderingEngine::read(size_t id, const json::object& json)
{
  for (auto& objView : m_3dObjViews) {
    if (objView->hasObj(id)) {
      if (asQString(json.at("ViewObjType")) == objView->doc().typeName()) {
        objView->read(id, json);
      } else {
        LOG(WARNING) << "view object type " << asQString(json.at("ViewObjType")) << " dones't match object type "
                     << objView->doc().typeName() << ". abort.";
      }
      return;
    }
  }
}

void Z3DRenderingEngine::write(size_t id, json::object& json) const
{
  for (auto& objView : m_3dObjViews) {
    if (objView->hasObj(id)) {
      json["ViewObjType"] = json::value_from(objView->doc().typeName());
      json["ViewVersion"] = 1.0;
      objView->write(id, json);
      return;
    }
  }
}

void Z3DRenderingEngine::read(const json::object& json)
{
  if (json.contains("Compositor") && json.at("Compositor").is_object()) {
    m_compositor->read(json.at("Compositor").as_object());
  }
  if (json.contains("Global") && json.at("Global").is_object()) {
    m_globalParas->read(json.at("Global").as_object());
  }
  if (m_role == Role::VulkanTileWorker) {
    CHECK(static_cast<RenderBackend>(m_globalParas->renderBackend.associatedData()) == RenderBackend::Vulkan)
      << "A Vulkan tile worker cannot consume non-Vulkan engine state";
  }
}

void Z3DRenderingEngine::write(json::object& json) const
{
  json::object compObj;
  m_compositor->write(compObj);
  json["Compositor"] = compObj;

  json::object globObj;
  m_globalParas->write(globObj);
  json["Global"] = globObj;
}

std::shared_ptr<const Z3DRenderingEngine::VulkanTileRenderState>
Z3DRenderingEngine::publishVulkanTileRenderState() const
{
  CHECK(m_role == Role::Canonical);
  CHECK(QThread::currentThread() == thread());
  CHECK(currentRenderThreadExecutorOrNull() == m_ownedRenderThreadExecutor.get());

  auto state = std::make_shared<VulkanTileRenderState>();
  write(state->generalState);
  CHECK(state->generalState.contains("Compositor"));
  CHECK(state->generalState.contains("Global"));

  VulkanTileRenderState::ParameterKeys keys;
  for (const auto& objectView : m_3dObjViews) {
    CHECK(objectView);
    for (const size_t objectId : objectView->objectIds()) {
      state->objectStates.push_back({objectId,
                                     objectView->doc().typeName(),
                                     keys.capture(objectView->filterForObject(objectId)),
                                     objectView->isObjSelected(objectId)});
    }
  }

  state->devicePixelRatio = m_globalParas->devicePixelRatio.get();
  state->camera = camera().get();
  return state;
}

std::vector<Z3DObjView*> Z3DRenderingEngine::validateVulkanObjectStateTopology(const VulkanTileRenderState& state,
                                                                               const char* topologyChangedMessage) const
{
  CHECK(topologyChangedMessage != nullptr);
  size_t localObjectCount = 0u;
  for (const auto& objectView : m_3dObjViews) {
    CHECK(objectView);
    localObjectCount += objectView->objectIds().size();
  }
  if (localObjectCount != state.objectStates.size()) {
    throw ZCancellationException(topologyChangedMessage);
  }

  std::vector<Z3DObjView*> owningViews;
  owningViews.reserve(state.objectStates.size());
  std::unordered_set<size_t> validatedObjectIds;
  for (const auto& object : state.objectStates) {
    CHECK(!object.viewType.isEmpty());
    CHECK(validatedObjectIds.insert(object.objectId).second)
      << "A Vulkan state publication contains a duplicate object ID";

    Z3DObjView* owningView = nullptr;
    for (const auto& objectView : m_3dObjViews) {
      CHECK(objectView);
      if (!objectView->hasObj(object.objectId)) {
        continue;
      }
      CHECK(owningView == nullptr) << "A Vulkan object ID belongs to more than one view";
      owningView = objectView.get();
    }
    if (owningView == nullptr) {
      throw ZCancellationException(topologyChangedMessage);
    }

    if (object.viewType != owningView->doc().typeName()) {
      throw ZCancellationException(topologyChangedMessage);
    }
    owningViews.push_back(owningView);
  }
  return owningViews;
}

void Z3DRenderingEngine::applyVulkanTileRenderState(const VulkanTileRenderState& state)
{
  checkVulkanTileWorkerExecutionContext();
  CHECK(m_role == Role::VulkanTileWorker);
  CHECK(m_pendingVulkanTile == nullptr);
  CHECK(!m_vulkanTileExportExtent.has_value());
  const QSignalBlocker workerFeedbackBlocker(this);

  CHECK(state.generalState.contains("Compositor"));
  CHECK(state.generalState.contains("Global"));
  const auto owningViews =
    validateVulkanObjectStateTopology(state,
                                      "Vulkan tile-worker object topology changed before batch state application");

  VulkanTileRenderState::ParameterKeys keys;
  for (size_t objectIndex = 0u; objectIndex < state.objectStates.size(); ++objectIndex) {
    const auto& object = state.objectStates[objectIndex];
    keys.apply(owningViews[objectIndex]->filterForObject(object.objectId), object.parameters);
    owningViews[objectIndex]->setObjSelected(object.objectId, object.selected);
  }

  globalParas().setDevicePixelRatio(state.devicePixelRatio);
  read(state.generalState);
  CHECK(static_cast<RenderBackend>(globalParas().renderBackend.associatedData()) == RenderBackend::Vulkan);
  camera().set(state.camera);
  m_vulkanInteractiveRegion.reset();
}

Z3DFilter& Z3DRenderingEngine::filterForVulkanObject(size_t objectId) const
{
  Z3DFilter* filter = nullptr;
  for (const auto& objectView : m_3dObjViews) {
    CHECK(objectView);
    if (!objectView->hasObj(objectId)) {
      continue;
    }
    CHECK(filter == nullptr) << "A Vulkan object ID belongs to more than one view";
    filter = &objectView->filterForObject(objectId);
  }
  if (filter == nullptr) {
    throw ZCancellationException("Vulkan interactive object topology changed before a picking query completed");
  }
  return *filter;
}

Z3DRenderingEngine::VulkanRegionalPickingHit
Z3DRenderingEngine::classifyVulkanRegionalPickingObject(size_t objectId, const void* object) const
{
  checkVulkanTileWorkerExecutionContext();
  if (object == nullptr) {
    return {};
  }

  if (objectId == 0u) {
    // Transform handles are registered by the engine-local bounded filter and
    // therefore cannot share a document object ID.
    std::optional<VulkanRegionalPickingHit> handle;
    for (const auto& objectView : m_3dObjViews) {
      CHECK(objectView);
      for (const size_t candidateId : objectView->objectIds()) {
        if (const auto* boundedFilter =
              dynamic_cast<const Z3DBoundedFilter*>(&objectView->filterForObject(candidateId))) {
          const int handleIndex = boundedFilter->transformHandlePickingIndex(object);
          if (handleIndex != 0) {
            CHECK(!handle.has_value()) << "A Vulkan transform handle belongs to more than one filter";
            CHECK_LE(handleIndex, static_cast<int>(std::numeric_limits<uint8_t>::max()));
            handle = VulkanRegionalPickingHit{VulkanRegionalPickingHit::Kind::TransformHandle,
                                              candidateId,
                                              nullptr,
                                              static_cast<uint8_t>(handleIndex)};
          }
        }
      }
    }
    CHECK(handle.has_value()) << "A Vulkan picking attachment returned an unclassified engine-local identity";
    return *handle;
  }

  // This pair came from this engine's picking-color registry. The object ID
  // selects one filter, so its type determines how the registered payload can
  // cross the engine boundary.
  Z3DFilter& filter = filterForVulkanObject(objectId);
  if (const auto* meshFilter = dynamic_cast<const Z3DMeshFilter*>(&filter)) {
    if (meshFilter->isDocumentPickingObject(object)) {
      return VulkanRegionalPickingHit{VulkanRegionalPickingHit::Kind::SharedObject, objectId, object};
    }
    if (!meshFilter->isCurrentPickingObject(object)) {
      throw ZCancellationException("Vulkan interactive mesh topology changed before a picking query completed");
    }
    return VulkanRegionalPickingHit{VulkanRegionalPickingHit::Kind::EngineLocalMesh, objectId};
  }
  if (dynamic_cast<const Z3DSwcFilter*>(&filter) != nullptr) {
    return VulkanRegionalPickingHit{VulkanRegionalPickingHit::Kind::SharedObject, objectId, object};
  }
  if (dynamic_cast<const Z3DPunctaFilter*>(&filter) != nullptr) {
    return VulkanRegionalPickingHit{VulkanRegionalPickingHit::Kind::SharedObject, objectId, object};
  }
  throw ZCancellationException("Vulkan interactive object topology changed before a picking query completed");
}

Z3DPickingManager::PickingObject
Z3DRenderingEngine::resolveVulkanRegionalPickingHit(const VulkanRegionalPickingHit& hit) const
{
  checkVulkanTileWorkerExecutionContext();
  switch (hit.kind) {
    case VulkanRegionalPickingHit::Kind::None:
      return {};
    case VulkanRegionalPickingHit::Kind::SharedObject: {
      CHECK(hit.sharedObject != nullptr);
      Z3DFilter& filter = filterForVulkanObject(hit.objectId);
      if (const auto* meshFilter = dynamic_cast<const Z3DMeshFilter*>(&filter)) {
        if (!meshFilter->isCurrentPickingObject(hit.sharedObject)) {
          throw ZCancellationException("Vulkan interactive mesh topology changed before a picking query completed");
        }
        return Z3DPickingManager::PickingObject{hit.objectId, hit.sharedObject};
      }
      if (const auto* swcFilter = dynamic_cast<const Z3DSwcFilter*>(&filter)) {
        if (!swcFilter->isCurrentPickingObject(hit.sharedObject)) {
          throw ZCancellationException("Vulkan interactive SWC topology changed before a picking query completed");
        }
        return Z3DPickingManager::PickingObject{hit.objectId, hit.sharedObject};
      }
      if (const auto* punctaFilter = dynamic_cast<const Z3DPunctaFilter*>(&filter)) {
        if (!punctaFilter->isCurrentPickingObject(hit.sharedObject)) {
          throw ZCancellationException("Vulkan interactive puncta topology changed before a picking query completed");
        }
        return Z3DPickingManager::PickingObject{hit.objectId, hit.sharedObject};
      }
      throw ZCancellationException("Vulkan interactive object type changed before a picking query completed");
    }
    case VulkanRegionalPickingHit::Kind::EngineLocalMesh: {
      auto* meshFilter = dynamic_cast<Z3DMeshFilter*>(&filterForVulkanObject(hit.objectId));
      if (meshFilter == nullptr) {
        throw ZCancellationException("Vulkan interactive mesh topology changed before a picking query completed");
      }
      return Z3DPickingManager::PickingObject{hit.objectId, meshFilter->regionalPickingToken()};
    }
    case VulkanRegionalPickingHit::Kind::TransformHandle: {
      auto* boundedFilter = dynamic_cast<Z3DBoundedFilter*>(&filterForVulkanObject(hit.objectId));
      if (boundedFilter == nullptr) {
        throw ZCancellationException("Vulkan interactive transform topology changed before a picking query completed");
      }
      return Z3DPickingManager::PickingObject{hit.objectId,
                                              boundedFilter->transformHandlePickingObject(hit.transformHandleIndex)};
    }
  }
  CHECK(false) << "Unknown Vulkan regional picking hit kind";
  return {};
}

Z3DRenderingEngine::VulkanRegionalPickingHit
Z3DRenderingEngine::queryVulkanRegionalPickingObject(glm::uvec2 attachmentPixel) const
{
  checkVulkanTileWorkerExecutionContext();
  const auto object = m_globalParas->pickingManager.objectAtVulkanAttachmentPixel(glm::ivec2(attachmentPixel));
  return classifyVulkanRegionalPickingObject(object.objectId, object.object);
}

GLfloat Z3DRenderingEngine::queryVulkanRegionalPickingDepth(glm::uvec2 attachmentPixel) const
{
  checkVulkanTileWorkerExecutionContext();
  return m_globalParas->pickingManager.depthAtVulkanAttachmentPixel(glm::ivec2(attachmentPixel));
}

std::vector<Z3DRenderingEngine::VulkanRegionalPickingDistance>
Z3DRenderingEngine::queryVulkanRegionalPickingObjectsByDistance(glm::i64vec2 attachmentReferencePixel,
                                                                glm::uvec4 attachmentSearchRect) const
{
  checkVulkanTileWorkerExecutionContext();
  std::vector<VulkanRegionalPickingDistance> result;
  const auto objects =
    m_globalParas->pickingManager.objectsNearVulkanAttachmentReference(attachmentReferencePixel, attachmentSearchRect);
  result.reserve(objects.size());
  for (const auto& object : objects) {
    result.push_back(VulkanRegionalPickingDistance{classifyVulkanRegionalPickingObject(object.objectId, object.object),
                                                   object.squaredPhysicalPixelDistance});
  }
  return result;
}

std::optional<GLfloat> Z3DRenderingEngine::queryVulkanRegionalImageDepth(size_t imageObjectId,
                                                                         glm::uvec2 attachmentPixel) const
{
  checkVulkanTileWorkerExecutionContext();
  auto* imageFilter = dynamic_cast<Z3DImgFilter*>(&filterForVulkanObject(imageObjectId));
  if (imageFilter == nullptr) {
    throw ZCancellationException("Vulkan interactive image topology changed before a depth query completed");
  }
  return imageFilter->vulkanTransparentDepthAt(attachmentPixel);
}

void Z3DRenderingEngine::cancelVulkanInteractiveMouseGestures() noexcept
{
  CHECK(m_role == Role::Canonical);
  CHECK(QThread::currentThread() == thread());
  for (Z3DFilter* const filter : m_pipeline) {
    CHECK(filter != nullptr);
    filter->cancelMouseGesture();
  }
}

void Z3DRenderingEngine::zoomIn()
{
  camera().dolly(1.1);
  // resetCameraClippingRange();
}

void Z3DRenderingEngine::zoomOut()
{
  camera().dolly(0.9);
  // resetCameraClippingRange();
}

void Z3DRenderingEngine::resetCamera()
{
  camera().resetCamera(m_boundBox, Z3DCamera::ResetOption::ResetAll);
}

void Z3DRenderingEngine::resetCameraCenter()
{
  camera().resetCamera(m_boundBox, Z3DCamera::ResetOption::PreserveViewVector);
}

double Z3DRenderingEngine::adjustPerspectiveClippingBounds(ZBBox<glm::dvec3>& bounds) const
{
  const Z3DSwcView* swcs = nullptr;
  const Z3DMeshView* meshes = nullptr;
  bool canTighten = true;
  for (const auto& view : m_3dObjViews) {
    if (auto* swcView = dynamic_cast<const Z3DSwcView*>(view.get())) {
      swcs = swcView;
      for (const auto& [id, filter] : swcs->idToFilter()) {
        if (filter->isVisible() || filter->isSelected()) {
          bounds.expand(filter->perspectiveClippingBounds());
        }
      }
    } else if (auto* meshView = dynamic_cast<const Z3DMeshView*>(view.get())) {
      meshes = meshView;
      // A filter can become visible before the document updates the view bounds.
      for (const auto& [id, filter] : meshes->idToFilter()) {
        if (filter->isVisible() || filter->isSelected()) {
          bounds.expand(filter->axisAlignedBoundBox());
        }
      }
    } else if (!view->boundBox().empty()) {
      canTighten = false;
    } else {
      // View-driven visibility changes can precede the queued document update.
      for (auto* filter : view->filters()) {
        const auto* bounded = dynamic_cast<const Z3DBoundedFilter*>(filter);
        if (!bounded) {
          canTighten = false;
        } else if (bounded->isVisible() || bounded->isSelected()) {
          bounds.expand(bounded->axisAlignedBoundBox());
          canTighten = false;
        }
      }
    }
  }
  if (!canTighten || !swcs) {
    return 0.;
  }
  const auto& camera = m_globalParas->camera.get();
  double nearest = swcs->nearestVisibleDepth(camera);
  if (meshes && nearest > 0. && std::isfinite(nearest)) {
    const Z3DPerspectiveBounds view(camera);
    for (const auto& [id, filter] : meshes->idToFilter()) {
      if (filter->isVisible() || filter->isSelected()) {
        nearest = filter->limitNearDepth(view, nearest);
        if (nearest == 0.) {
          break;
        }
      }
    }
  }
  return nearest;
}

void Z3DRenderingEngine::resetCameraClippingRange()
{
  // VLOG(1) << "resetCameraClippingRange";
  if (m_role == Role::VulkanTileWorker) {
    // Worker bounds can change while per-object state is synchronized. The
    // worker consumes the canonical full-frame clipping range instead of
    // deriving a different projection from its independently updated views.
    return;
  }
  if (m_clippingUpdate == ClippingUpdate::Resetting || camera().isApplyingRenderRegionFrustum()) {
    return;
  }
  if (m_clippingUpdate != ClippingUpdate::Immediate) {
    m_clippingUpdate = ClippingUpdate::Pending;
    return;
  }
  // Updating the camera parameter emits valueChanged synchronously.
  const QScopedValueRollback guard(m_clippingUpdate, ClippingUpdate::Resetting);
  auto bounds = m_boundBox;
  const double nearest = camera().get().isPerspectiveProjection() ? adjustPerspectiveClippingBounds(bounds) : 0.;
  camera().resetCameraNearFarPlane(bounds, nearest);
}

bool Z3DRenderingEngine::takeFixedSizeScreenShot(const QString& filename,
                                                 int width,
                                                 int height,
                                                 Z3DScreenShotType sst,
                                                 int tileSize,
                                                 int tileBorder)
{
  return takeFixedSizeScreenShotImpl(filename, width, height, sst, tileSize, tileBorder);
}

bool Z3DRenderingEngine::takeFixedSizeScreenShotImpl(const QString& filename,
                                                     int width,
                                                     int height,
                                                     Z3DScreenShotType sst,
                                                     int tileSize,
                                                     int tileBorder)
{
  auto progressGuard = folly::makeGuard([this]() {
    Q_EMIT progressChanged(100);
  });
  auto resetOutputSizeGuard = folly::makeGuard([this]() {
    if (m_canvas) {
      restoreOutputSizeAfterCapture(m_canvasOutputSize);
    }
  });
  auto captureCancellationSource = Z3DRenderGlobalState::instance().ensureCaptureCancellationSource();
  CHECK(captureCancellationSource);
  auto captureCancellationGuard = folly::makeGuard([]() {
    Z3DRenderGlobalState::instance().resetCaptureCancellationSource();
  });
  try {
    Q_EMIT progressChanged(5);
    prepareForCapture(sst);
    const auto token = captureCancellationSource->getToken();
    takeFixedSizeScreenShotWithoutResetCanvasSizePrivate(filename,
                                                         width,
                                                         height,
                                                         sst,
                                                         /*allowVulkanWorkerPool=*/true,
                                                         /*reportProgress=*/true,
                                                         token,
                                                         tileSize,
                                                         tileBorder);
    Q_EMIT progressChanged(98);
    return true;
  }
  catch (const ZCancellationException&) {
    LOG(INFO) << "takeFixedSizeScreenShot cancelled";
  }
  catch (const folly::OperationCancelled&) {
    LOG(INFO) << "takeFixedSizeScreenShot cancelled (folly)";
  }
  catch (const ZException& e) {
    auto errorMsg = fmt::format("takeFixedSizeScreenShot error: {}", e.what());
    LOG(ERROR) << errorMsg;
    reportRenderingError(errorMsg);
  }
  catch (const std::exception& e) {
    const auto errorMsg = fmt::format("takeFixedSizeScreenShot error: {}", e.what());
    LOG(ERROR) << errorMsg;
    reportRenderingError(errorMsg);
  }
  catch (...) {
    constexpr const char* errorMsg = "takeFixedSizeScreenShot failed with an unknown exception";
    LOG(ERROR) << errorMsg;
    reportRenderingError(errorMsg);
  }
  return false;
}

void Z3DRenderingEngine::checkVulkanTileWorkerExecutionContext() const
{
  CHECK(m_role == Role::VulkanTileWorker || (m_role == Role::Canonical && m_vulkanTileWorkerPool != nullptr))
    << "Only a configured Vulkan tile lane may execute a worker tile";
  CHECK(QThread::currentThread() == thread()) << "A Vulkan tile must execute on its engine thread";
  CHECK(currentRenderThreadExecutorOrNull() == m_ownedRenderThreadExecutor.get())
    << "A Vulkan tile requires its engine's rendering-thread executor";
  CHECK(m_initialized);
  CHECK(m_compositor != nullptr);
  CHECK(m_compositor->rendererBase().activeBackend() == RenderBackend::Vulkan);
  CHECK(m_vkDevice != nullptr);
  CHECK(m_scratchPool->vulkanDevice() == m_vkDevice.get())
    << "A Vulkan tile worker must observe failures on its own scratch-pool device";
}

void Z3DRenderingEngine::beginVulkanTileExport(glm::uvec2 fullOutputExtent,
                                               bool stereo,
                                               folly::CancellationToken cancellationToken)
{
  checkVulkanTileWorkerExecutionContext();
  CHECK(m_pendingVulkanTile == nullptr) << "A Vulkan tile export cannot begin with an outstanding tile";
  CHECK(!m_vulkanTileExportExtent.has_value()) << "A Vulkan tile export is already active";
  CHECK(!m_vulkanTilePreviousReadbackCompletionPolicy.has_value());
  CHECK_GT(fullOutputExtent.x, 0u);
  CHECK_GT(fullOutputExtent.y, 0u);
  m_vulkanInteractiveRegion.reset();
  m_globalParas->camera.viewportChanged(fullOutputExtent);
  auto preparationGuard = folly::makeGuard([this]() {
    finishMeshFiltersForExport();
  });
  prepareMeshFiltersForExport(fullOutputExtent, stereo, cancellationToken);
  m_vulkanTilePreviousReadbackCompletionPolicy = m_compositor->readbackCompletionPolicy();
  m_compositor->setReadbackCompletionPolicy(ReadbackCompletionPolicy::ReturnAfterSubmit);
  m_vulkanTileExportExtent = fullOutputExtent;
  preparationGuard.dismiss();
}

void Z3DRenderingEngine::endVulkanTileExport()
{
  checkVulkanTileWorkerExecutionContext();
  CHECK(m_vulkanTileExportExtent.has_value()) << "A Vulkan tile export is not active";
  CHECK(m_vulkanTilePreviousReadbackCompletionPolicy.has_value());
  CHECK(m_pendingVulkanTile == nullptr) << "A Vulkan tile export cannot end with an outstanding tile";
  const ReadbackCompletionPolicy previousReadbackPolicy = *m_vulkanTilePreviousReadbackCompletionPolicy;
  auto exportStateGuard = folly::makeGuard([this, previousReadbackPolicy]() {
    m_compositor->setReadbackCompletionPolicy(previousReadbackPolicy);
    m_vulkanTilePreviousReadbackCompletionPolicy.reset();
    m_vulkanTileExportExtent.reset();
  });
  clearVulkanTileRegion();
  finishMeshFiltersForExport();
}

void Z3DRenderingEngine::abandonVulkanTileExportAfterFailure()
{
  checkVulkanTileWorkerExecutionContext();
  CHECK(m_vulkanTileExportExtent.has_value()) << "A failed Vulkan tile cleanup requires an active export";
  CHECK(m_vulkanTilePreviousReadbackCompletionPolicy.has_value());
  const ReadbackCompletionPolicy previousReadbackPolicy = *m_vulkanTilePreviousReadbackCompletionPolicy;
  auto exportStateGuard = folly::makeGuard([this, previousReadbackPolicy]() {
    m_compositor->setReadbackCompletionPolicy(previousReadbackPolicy);
    m_vulkanTilePreviousReadbackCompletionPolicy.reset();
    m_vulkanTileExportExtent.reset();
  });

  // Native submission resources remain owned by the backend until its normal
  // completion/device-failure cleanup. Reject any late readback publication
  // from the abandoned attempt before releasing its engine-side batch state.
  m_compositor->invalidatePendingVulkanFinalReadbacks();
  m_pendingVulkanTile.reset();
  m_vulkanInteractiveRegion.reset();
  setRenderingRegion();
  finishMeshFiltersForExport();
}

void Z3DRenderingEngine::setRenderingRegion(std::optional<Z3DTileDescriptor> tile)
{
  m_globalParas->renderingTile = tile;
  if (tile) {
    m_globalParas->camera.setTileFrustum(tile->normalizedLeft(),
                                         tile->normalizedRight(),
                                         tile->normalizedBottom(),
                                         tile->normalizedTop());
  } else {
    m_globalParas->camera.setTileFrustum();
  }
}

void Z3DRenderingEngine::clearVulkanTileRegion()
{
  checkVulkanTileWorkerExecutionContext();
  m_vulkanInteractiveRegion.reset();
  setRenderingRegion();
}

void Z3DRenderingEngine::prepareVulkanInteractiveRegion(const Z3DTileDescriptor& region)
{
  checkVulkanTileWorkerExecutionContext();
  CHECK(m_pendingVulkanTile == nullptr);
  CHECK(!m_vulkanTileExportExtent.has_value());
  // Region geometry is engine-internal render state. Preserve the invalidation
  // it causes inside this engine without publishing a new external render
  // request for the same preparation.
  const QSignalBlocker engineFeedbackBlocker(this);

  const glm::uvec2 fullOutputExtent = region.fullOutputExtent();
  const glm::uvec2 attachmentExtent = region.attachmentExtent();
  CHECK_GT(fullOutputExtent.x, 0u);
  CHECK_GT(fullOutputExtent.y, 0u);
  CHECK_GT(attachmentExtent.x, 0u);
  CHECK_GT(attachmentExtent.y, 0u);

  setRenderSize(attachmentExtent, fullOutputExtent);
  setRenderingRegion(region);
  m_vulkanInteractiveRegion = region;
}

Z3DRenderingEngine::FrameProcessResult
Z3DRenderingEngine::submitVulkanInteractiveRegion(const Z3DTileDescriptor& region,
                                                  folly::CancellationToken cancellationToken)
{
  checkVulkanTileWorkerExecutionContext();
  CHECK(!m_vulkanTileExportExtent.has_value());
  CHECK(m_vulkanInteractiveRegion.has_value()) << "An interactive Vulkan region must be prepared before submission";
  CHECK(*m_vulkanInteractiveRegion == region)
    << "An interactive Vulkan lane may render only its persistent assigned region";
  CHECK(m_pendingVulkanTile == nullptr) << "An interactive Vulkan lane accepts one outstanding frame";

  m_vkDevice->ensureSubmissionUsable();
  maybeCancel(cancellationToken);
  FrameProcessResult result = processFrameWithIdentity(false, true, cancellationToken);
  CHECK_GT(result.renderFrameToken, 0u);

  auto pendingRegion = std::make_unique<PendingVulkanTile>(region, false);
  pendingRegion->renderFrameToken = result.renderFrameToken;
  m_pendingVulkanTile = std::move(pendingRegion);
  return result;
}

void Z3DRenderingEngine::collectVulkanInteractiveRegion(uint64_t renderFrameToken)
{
  checkVulkanTileWorkerExecutionContext();
  CHECK(!m_vulkanTileExportExtent.has_value());
  CHECK(m_pendingVulkanTile != nullptr);
  CHECK(!m_pendingVulkanTile->renderStereoPair);
  CHECK_EQ(renderFrameToken, m_pendingVulkanTile->renderFrameToken);
  CHECK(pendingVulkanTilePublished());

  auto pendingRegion = std::move(m_pendingVulkanTile);
  CHECK(pendingRegion->tile == *m_vulkanInteractiveRegion);
}

void Z3DRenderingEngine::abandonPendingVulkanInteractiveRegionAfterFailure()
{
  checkVulkanTileWorkerExecutionContext();
  CHECK(!m_vulkanTileExportExtent.has_value());
  if (m_pendingVulkanTile != nullptr) {
    m_compositor->invalidatePendingVulkanFinalReadbacks();
    m_pendingVulkanTile.reset();
  }
}

bool Z3DRenderingEngine::pendingVulkanTilePublished() const
{
  checkVulkanTileWorkerExecutionContext();
  CHECK(m_pendingVulkanTile != nullptr) << "A Vulkan tile completion check requires an outstanding tile";
  CHECK_GT(m_pendingVulkanTile->renderFrameToken, 0u);

  const uint64_t expectedToken = m_pendingVulkanTile->renderFrameToken;
  auto eyePublished = [this, expectedToken](Z3DEye eye) {
    const uint64_t publishedToken = m_compositor->lastPublishedRenderFrameToken(eye);
    CHECK_LE(publishedToken, expectedToken)
      << "A Vulkan tile worker published a newer frame while an older tile remained outstanding";
    return publishedToken == expectedToken;
  };

  if (m_pendingVulkanTile->renderStereoPair) {
    return eyePublished(LeftEye) && eyePublished(RightEye);
  }
  return eyePublished(MonoEye);
}

uint64_t Z3DRenderingEngine::submitVulkanTile(const Z3DTileDescriptor& tile,
                                              bool renderStereoPair,
                                              folly::CancellationToken cancellationToken)
{
  checkVulkanTileWorkerExecutionContext();
  CHECK(m_vulkanTileExportExtent.has_value()) << "A Vulkan tile requires an active export batch";
  CHECK(tile.fullOutputExtent() == *m_vulkanTileExportExtent)
    << "A Vulkan tile must use the full output extent prepared for its export batch";
  CHECK(m_pendingVulkanTile == nullptr) << "A Vulkan tile worker accepts only one outstanding tile";

  auto pendingTile = std::make_unique<PendingVulkanTile>(tile, renderStereoPair);
  const glm::uvec2 fullOutputExtent = tile.fullOutputExtent();
  const glm::uvec2 attachmentExtent = tile.attachmentExtent();

  // The output extent and tile projection remain immutable until final
  // readback publication. On a pre-publication failure there is no pending
  // tile to collect, so restore the full-frame projection immediately.
  auto failedTileRegionGuard = folly::makeGuard([this]() {
    clearVulkanTileRegion();
  });

  m_vkDevice->ensureSubmissionUsable();

  maybeCancel(cancellationToken);
  setRenderSize(attachmentExtent, fullOutputExtent);
  setRenderingRegion(tile);

  const FrameProcessResult frameResult = processFrameWithIdentity(renderStereoPair, false, cancellationToken);
  CHECK_GT(frameResult.renderFrameToken, 0u);
  pendingTile->renderFrameToken = frameResult.renderFrameToken;
  m_pendingVulkanTile = std::move(pendingTile);
  failedTileRegionGuard.dismiss();
  return frameResult.renderFrameToken;
}

void Z3DRenderingEngine::waitForVulkanTile(uint64_t renderFrameToken)
{
  checkVulkanTileWorkerExecutionContext();
  CHECK(m_pendingVulkanTile != nullptr) << "A Vulkan tile wait requires an outstanding tile";
  CHECK_EQ(renderFrameToken, m_pendingVulkanTile->renderFrameToken)
    << "A Vulkan tile wait used the wrong render-frame token";

  auto* backend = m_compositor->rendererBase().backend();
  CHECK(backend != nullptr) << "A Vulkan tile worker has no active renderer backend";
  // A fence can belong to an intermediate submission or just one eye.
  // Only the completion callbacks can publish the requested tile.
  constexpr auto kPollInterval = std::chrono::milliseconds(1);
  for (;;) {
    backend->pollCompletionsAndPumpSafePoints();
    if (pendingVulkanTilePublished()) {
      return;
    }
    if (!backend->hasInFlightFrames()) {
      throw ZException(
        fmt::format("Vulkan tile frame {} has no in-flight submission or published final readback", renderFrameToken));
    }
    m_vkDevice->frameExecutor().waitForAnyFenceOrTimeout(kPollInterval);
  }
}

Z3DRenderedTile Z3DRenderingEngine::collectVulkanTile(uint64_t renderFrameToken)
{
  checkVulkanTileWorkerExecutionContext();
  CHECK(m_pendingVulkanTile != nullptr) << "A Vulkan tile collection requires an outstanding tile";
  CHECK_EQ(renderFrameToken, m_pendingVulkanTile->renderFrameToken)
    << "A Vulkan tile collection used the wrong render-frame token";
  CHECK(pendingVulkanTilePublished()) << "A Vulkan tile cannot be collected before final readback publication";

  auto pendingTile = std::move(m_pendingVulkanTile);

  const glm::uvec2 attachmentExtent = pendingTile->tile.attachmentExtent();
  const glm::uvec2 validOutputExtent = pendingTile->tile.validOutputExtent();
  const bool flipY = shouldFlipYWhenSaving(RenderBackend::Vulkan);

  Z3DRenderedTile result;
  if (pendingTile->renderStereoPair) {
    const Z3DLocalColorBuffer* const leftBuffer = m_compositor->leftReadyLocalBuffer();
    const Z3DLocalColorBuffer* const rightBuffer = m_compositor->rightReadyLocalBuffer();
    CHECK(leftBuffer != nullptr);
    CHECK(rightBuffer != nullptr);
    CHECK_EQ(leftBuffer->width, attachmentExtent.x);
    CHECK_EQ(leftBuffer->height, attachmentExtent.y);
    CHECK_EQ(rightBuffer->width, attachmentExtent.x);
    CHECK_EQ(rightBuffer->height, attachmentExtent.y);
    result.primaryColor = colorBufferToValidRGBAImg(*leftBuffer, pendingTile->tile, RenderBackend::Vulkan, flipY);
    result.rightColor = colorBufferToValidRGBAImg(*rightBuffer, pendingTile->tile, RenderBackend::Vulkan, flipY);
  } else {
    const Z3DLocalColorBuffer* const monoBuffer = m_compositor->monoReadyLocalBuffer();
    CHECK(monoBuffer != nullptr);
    CHECK_EQ(monoBuffer->width, attachmentExtent.x);
    CHECK_EQ(monoBuffer->height, attachmentExtent.y);
    result.primaryColor = colorBufferToValidRGBAImg(*monoBuffer, pendingTile->tile, RenderBackend::Vulkan, flipY);
  }

  CHECK_EQ(result.primaryColor.width(), validOutputExtent.x);
  CHECK_EQ(result.primaryColor.height(), validOutputExtent.y);
  CHECK_EQ(result.rightColor.has_value(), pendingTile->renderStereoPair);
  if (result.rightColor.has_value()) {
    CHECK_EQ(result.rightColor->width(), validOutputExtent.x);
    CHECK_EQ(result.rightColor->height(), validOutputExtent.y);
  }

  return result;
}

void Z3DRenderingEngine::takeScreenShot(const QString& filename, Z3DScreenShotType sst)
{
  auto progressGuard = folly::makeGuard([this]() {
    Q_EMIT progressChanged(100);
  });
  auto captureCancellationSource = Z3DRenderGlobalState::instance().ensureCaptureCancellationSource();
  CHECK(captureCancellationSource);
  auto captureCancellationGuard = folly::makeGuard([]() {
    Z3DRenderGlobalState::instance().resetCaptureCancellationSource();
  });
  try {
    Q_EMIT progressChanged(5);
    prepareForCapture(sst);
    const auto token = captureCancellationSource->getToken();
    saveRenderedImage(renderScreenShot(sst, true, token, kDefaultTileBorder), filename);
    Q_EMIT progressChanged(95);
  }
  catch (const ZCancellationException&) {
    LOG(INFO) << "takeScreenShot cancelled";
  }
  catch (const folly::OperationCancelled&) {
    LOG(INFO) << "takeScreenShot cancelled (folly)";
  }
  catch (const ZException& e) {
    auto errorMsg = fmt::format("takeScreenShot error: {}", e.what());
    LOG(ERROR) << errorMsg;
    reportRenderingError(errorMsg);
  }
  catch (const std::exception& e) {
    const auto errorMsg = fmt::format("takeScreenShot error: {}", e.what());
    LOG(ERROR) << errorMsg;
    reportRenderingError(errorMsg);
  }
  catch (...) {
    constexpr const char* errorMsg = "takeScreenShot failed with an unknown exception";
    LOG(ERROR) << errorMsg;
    reportRenderingError(errorMsg);
  }
}

void Z3DRenderingEngine::applyAnimationFrame(const std::function<void()>& applyTracks)
{
  CHECK(QThread::currentThread() == thread());
  CHECK(m_clippingUpdate == ClippingUpdate::Immediate);
  // Keep bounds and cut planes current. Scan visible geometry only after
  // all camera, visibility and transform tracks have reached this frame.
  m_clippingUpdate = ClippingUpdate::Deferred;
  auto flush = folly::makeGuard([this]() {
    if (std::exchange(m_clippingUpdate, ClippingUpdate::Immediate) == ClippingUpdate::Pending) {
      resetCameraClippingRange();
    }
  });
  applyTracks();
}

void Z3DRenderingEngine::export3DAnimation(const ZAnimation* animation,
                                           const QString& fn,
                                           int framePerSecond,
                                           int startFrame,
                                           int endFrame,
                                           std::optional<glm::ivec2> customSize,
                                           bool overwriteFileIfExist,
                                           Z3DScreenShotType sst,
                                           const QString* imageOuputFolder,
                                           bool skipVideoCompression,
                                           int tileSize,
                                           int tileBorder)
{
  LOG(INFO) << "start exporting video";
  auto logGuard = folly::makeGuard([]() {
    LOG(INFO) << "end exporting video";
  });

  CHECK(QThread::currentThread() == thread());
  CHECK(animation);
  int totalNumFrames = std::max(1, static_cast<int>(std::ceil(animation->duration() * framePerSecond)));
  if (startFrame < 0 || startFrame >= totalNumFrames) {
    Q_EMIT renderingError(QString("Video start frame %1 is not correct").arg(startFrame));
    return;
  }
  if (endFrame >= 0 && endFrame <= startFrame) {
    Q_EMIT renderingError(QString("Video end frame %1 is not correct").arg(endFrame));
    return;
  }
  if (endFrame < 0 || endFrame > totalNumFrames) {
    endFrame = totalNumFrames;
  }
  // Resolve window size after queued resizes. The active render target can be
  // a single GPU's region, including its guard pixels.
  if (!customSize && !m_canvas) {
    reportRenderingError("Window-size animation export requires an attached 3D view");
    return;
  }
  const auto size = customSize.value_or(glm::ivec2(m_canvasOutputSize));
  int width = size.x;
  int height = size.y;
  if (width <= 0 || height <= 0) {
    reportRenderingError(fmt::format("Invalid width {} or height {}", width, height));
    return;
  }
  const int maximumOutputWidth = absl::GetFlag(FLAGS_maximum_output_width);
  const int maximumOutputHeight = absl::GetFlag(FLAGS_maximum_output_height);
  if (width > maximumOutputWidth || height > maximumOutputHeight) {
    reportRenderingError(
      fmt::format("Does not support output size larger than  {} x {}", maximumOutputWidth, maximumOutputHeight));
    return;
  }
  CHECK(tileSize >= 0 && tileBorder >= 0);
  LOG(INFO) << fmt::format(
    "fps: {} width: {} height: {} startFrame: {} endFrame: {} startTime: {} endTime: {} tileSize: {} tileBorder: {}",
    framePerSecond,
    width,
    height,
    startFrame,
    endFrame,
    static_cast<double>(startFrame) / framePerSecond,
    static_cast<double>(endFrame) / framePerSecond,
    tileSize,
    tileBorder);

  const QString videoPath = QFileInfo(fn).absoluteFilePath();
  if (!skipVideoCompression) {
    QDir dir = QFileInfo(videoPath).absoluteDir();
    if (!dir.exists()) {
      if (!dir.mkpath(".")) {
        Q_EMIT renderingError(QString("Can not create folder %1").arg(dir.path()));
        return;
      }
    }
    if (!overwriteFileIfExist && QFileInfo::exists(videoPath)) {
      Q_EMIT renderingError(QString("File %1 already exists").arg(videoPath));
      return;
    }
  }
  if (imageOuputFolder) {
    if (imageOuputFolder->trimmed().isEmpty()) {
      Q_EMIT renderingError(QString("Image output folder name %1 is empty, can not be used").arg(*imageOuputFolder));
      return;
    }
    QDir iofDir(*imageOuputFolder);
    if (!iofDir.exists()) {
      if (!iofDir.mkpath(".")) {
        Q_EMIT renderingError(QString("Can not create image output folder %1").arg(*imageOuputFolder));
        return;
      }
    }
    auto iof = QFileInfo(iofDir.absolutePath());
    if (!iof.isDir() || !iof.isWritable()) {
      Q_EMIT renderingError(QString("Image output folder %1 can not be used, not writable").arg(*imageOuputFolder));
      return;
    }
  }
  if (skipVideoCompression) {
    if (!imageOuputFolder) {
      Q_EMIT renderingError(QString("Image output folder must be specified if we are going to skip video compression"));
      return;
    }
  }

  try {
    prepareForCapture(sst);
    auto captureCancellationSource = Z3DRenderGlobalState::instance().ensureCaptureCancellationSource();
    CHECK(captureCancellationSource);
    auto captureCancellationGuard = folly::makeGuard([]() {
      Z3DRenderGlobalState::instance().resetCaptureCancellationSource();
    });
    auto resetOutputSizeGuard = folly::makeGuard([this]() {
      if (m_canvas) {
        restoreOutputSizeAfterCapture(m_canvasOutputSize);
      }
    });
    auto progressGuard = folly::makeGuard([this]() {
      Q_EMIT progressChanged(100);
    });
    const auto token = captureCancellationSource->getToken();
    maybeCancel(token);

    if (width % 2 == 1) {
      ++width;
    }
    if (height % 2 == 1) {
      ++height;
    }
    m_doc.hideAnimation3DView();
    m_doc.deselectAllObjs();

    int numFrame = endFrame - startFrame;
    int fieldWidth = std::max(absl::GetFlag(FLAGS_output_image_name_field_width), numDigits(totalNumFrames - 1));
    QString namePrefix = QString::fromStdString(absl::GetFlag(FLAGS_output_image_name_prefix));
    std::optional<QTemporaryDir> tempdir;
    if (!imageOuputFolder) {
      tempdir.emplace();
      if (!tempdir->isValid()) {
        throw ZException(fmt::format("Could not create temporary animation directory: {}", tempdir->errorString()));
      }
    }
    QDir tmpdir(imageOuputFolder ? *imageOuputFolder : tempdir->path());
    // Only PNGs owned by the encoder can trade temporary disk space for speed.
    // A rendering worker receives its supervisor's directory as an explicit path.
    ZImgWriteParameters frameWrite;
    if (tempdir || (skipVideoCompression && absl::GetFlag(FLAGS_animation_worker_temporary_frames))) {
      frameWrite.zlibCompressionLevel = 1;
    }
    const auto applyFrame = [&](int i) {
      applyAnimationFrame([&] {
        animation->setCurrentTime(static_cast<double>(i) / framePerSecond);
      });
    };
    constexpr int kAnimationMinimumTileBorder = 16;
    constexpr int kTileRenderProgressMax = 98;
    constexpr int kTileComposeProgress = 99;
    const bool tiled = tileSize > 0 && (tileSize < width || tileSize < height);
    const int resolvedTileBorder = tiled ? std::max(tileBorder, kAnimationMinimumTileBorder) : tileBorder;
    const bool frameMajor = tiled && useFrameMajorAnimationExport(m_pipeline);
    const size_t window = directAnimationWindow(width, height, sst, numFrame);
    // Mesh tiles already arrive one frame at a time. Assemble them like a still
    // when we can hold both the next frame and a frame being saved. Otherwise
    // keep the scratch path, including the tile order used for volume locality.
    if (!tiled || (frameMajor && window > 1)) {
      std::vector<folly::Future<folly::Unit>> writes(window > 1 ? window : 0);
      // On cancellation or a failed frame, join every other writer before
      // the temporary directory goes away. The normal path propagates errors.
      auto drain = folly::makeGuard([&]() {
        for (auto& write : writes) {
          if (write.valid()) {
            write.wait();
          }
        }
      });
      for (int i = startFrame; i < endFrame; ++i) {
        maybeCancel(token);
        std::function<void(double)> tileProgress;
        if (tiled) {
          tileProgress = [&, i](double fraction) {
            Q_EMIT progressChanged(static_cast<int>((i - startFrame + fraction) * kTileRenderProgressMax / numFrame));
          };
        } else {
          Q_EMIT progressChanged(std::clamp<int>(std::floor((i - startFrame) * 1. / numFrame * 100.), 0, 99));
        }

        const QString filename = QString("%1%2.png").arg(namePrefix).arg(i, fieldWidth, 10, QChar('0'));
        const QString filepath = tmpdir.filePath(filename);
        std::function<void(ZImg)> saveFrame;
        if (!writes.empty()) {
          auto& slot = writes[(i - startFrame) % writes.size()];
          if (slot.valid()) {
            std::move(slot).get();
          }
          maybeCancel(token);
          saveFrame = [&slot, filepath, token, frameWrite](ZImg image) {
            slot = folly::via(folly::getGlobalCPUExecutor(), [image = std::move(image), filepath, token, frameWrite]() {
              maybeCancel(token);
              saveRenderedImage(image, filepath, frameWrite);
            });
          };
        } else {
          saveFrame = [&](ZImg image) {
            saveRenderedImage(image, filepath, frameWrite);
          };
        }
        applyFrame(i);
        takeFixedSizeScreenShotWithoutResetCanvasSizePrivate(filepath,
                                                             width,
                                                             height,
                                                             sst,
                                                             /*allowVulkanWorkerPool=*/false,
                                                             /*reportProgress=*/false,
                                                             token,
                                                             tileSize,
                                                             resolvedTileBorder,
                                                             saveFrame,
                                                             tileProgress);
      }
      if (tiled) {
        Q_EMIT progressChanged(kTileComposeProgress);
      }
      for (auto& write : writes) {
        if (write.valid()) {
          std::move(write).get();
        }
      }
    } else {
      // Keep scratch files on the frame volume and clean them up even when a tile fails or is cancelled.
      QTemporaryDir tileScratch(tmpdir.absoluteFilePath(".atlas-tiles-XXXXXX"));
      if (!tileScratch.isValid()) {
        throw ZException(fmt::format("Could not create animation tile directory: {}", tileScratch.errorString()));
      }
      const QDir tileDirectory(tileScratch.path());
      auto tileDescriptors = std::make_shared<const std::vector<Z3DTileDescriptor>>(
        makeZ3DTileDescriptors(glm::uvec2(width, height),
                               glm::uvec2(tileSize),
                               static_cast<uint32_t>(resolvedTileBorder)));
      CHECK(!tileDescriptors->empty());
      CHECK_LE(tileDescriptors->size(),
               static_cast<size_t>(std::numeric_limits<int64_t>::max() / static_cast<int64_t>(numFrame)))
        << "Animation tile-frame count overflow";
      const int64_t totalTileFrames = static_cast<int64_t>(tileDescriptors->size()) * numFrame;
      CHECK(totalTileFrames > 0);
      int64_t completedTileFrames = 0;
      const size_t composeFrameCount = static_cast<size_t>(numFrame);
      std::vector<bool> flipYForSave(composeFrameCount);
      const auto selectFrame = [&](int i) {
        maybeCancel(token);
        applyFrame(i);
        // A backend keyframe can change readback orientation within the range.
        const auto backend = static_cast<RenderBackend>(m_globalParas->renderBackend.associatedData());
        flipYForSave[i - startFrame] = shouldFlipYWhenSaving(backend);
      };
      const auto renderTile = [&](int i, const Z3DTileDescriptor& tile) {
        const auto [filepath, rightFilepath] = animationTilePaths(tileDirectory, i, tile, sst);
        takeFixedSizeScreenShotWithoutResetCanvasSizeByTilePrivate(filepath, rightFilepath, sst, tile, token);
        ++completedTileFrames;
        Q_EMIT progressChanged(std::clamp<int>(
          std::floor(static_cast<double>(completedTileFrames) * kTileRenderProgressMax / totalTileFrames),
          0,
          kTileRenderProgressMax));
      };
      if (frameMajor) {
        for (int i = startFrame; i < endFrame; ++i) {
          selectFrame(i);
          for (const auto& tile : *tileDescriptors) {
            renderTile(i, tile);
          }
        }
      } else {
        bool forward = true;
        for (const auto& tile : *tileDescriptors) {
          for (int offset = 0; offset < numFrame; ++offset) {
            const int i = forward ? startFrame + offset : endFrame - 1 - offset;
            selectFrame(i);
            renderTile(i, tile);
          }
          forward = !forward;
        }
      }

      const QDir frameDirectory(tmpdir.absolutePath());
      auto cpuExecutor = folly::getGlobalCPUExecutor();
      const uint64_t availableMemoryBytes = std::max<uint64_t>(1, ZCpuInfo::instance().nPhysicalRAM);
      const uint64_t estimatedComposeTaskBytes =
        uint64_t(width) * uint64_t(height) * 4ull * (sst == Z3DScreenShotType::MonoView ? 2ull : 4ull);
      CHECK(estimatedComposeTaskBytes > 0);
      // Use half of the effective Atlas memory budget for post-render frame
      // stitching so rendering/export caches still have room to breathe.
      const size_t composeWindow =
        std::max<size_t>(1,
                         std::min<size_t>(composeFrameCount, (availableMemoryBytes / 2) / estimatedComposeTaskBytes));

      std::vector<folly::coro::TaskWithExecutor<void>> composeTasks;
      composeTasks.reserve(composeFrameCount);
      for (int i = startFrame; i < endFrame; ++i) {
        maybeCancel(token);
        composeTasks.push_back(folly::coro::co_withExecutor(cpuExecutor,
                                                            composeAnimationFrameAsync(tileDirectory,
                                                                                       frameDirectory,
                                                                                       namePrefix,
                                                                                       fieldWidth,
                                                                                       i,
                                                                                       width,
                                                                                       height,
                                                                                       tileDescriptors,
                                                                                       flipYForSave[i - startFrame],
                                                                                       sst,
                                                                                       frameWrite,
                                                                                       token)));
      }
      Q_EMIT progressChanged(kTileComposeProgress);
      folly::coro::blockingWait(folly::coro::collectAllWindowed(std::move(composeTasks), composeWindow));
      maybeCancel(token);
    }
    maybeCancel(token);

    ZVideoEncoder videoEncoder;
    if (skipVideoCompression) {
      maybeCancel(token);
      LOG(INFO) << "video compression skipped, you can run the following command to get video:";
      ZVideoEncoder::encodeDryRun(tmpdir,
                                  namePrefix,
                                  fieldWidth,
                                  framePerSecond,
                                  startFrame,
                                  static_cast<size_t>(numFrame),
                                  videoPath);
    } else {
      // Only replace a previous export once all new frames have rendered successfully.
      if (overwriteFileIfExist && QFileInfo::exists(videoPath) && !QFile::remove(videoPath)) {
        Q_EMIT renderingError(QString("Cannot replace existing file %1").arg(videoPath));
        return;
      }
      connect(&videoEncoder, &ZVideoEncoder::error, this, &Z3DRenderingEngine::renderingError);
      connect(&videoEncoder, &ZVideoEncoder::finished, this, &Z3DRenderingEngine::videoEncoderFinished);
      connect(&videoEncoder, &ZVideoEncoder::canceled, this, &Z3DRenderingEngine::reportCancelError);
      videoEncoder
        .encode(tmpdir, namePrefix, fieldWidth, framePerSecond, startFrame, static_cast<size_t>(numFrame), videoPath);
      while (!videoEncoder.waitForFinished(3000)) {
        if (token.isCancellationRequested()) {
          videoEncoder.cancel();
          maybeCancel(token);
        }
      }
      maybeCancel(token);
      LOG(INFO) << videoPath << " saved";
    }
  }
  catch (const ZCancellationException&) {
    reportCancelError();
  }
  catch (const folly::OperationCancelled&) {
    reportCancelError();
  }
  catch (const ZException& e) {
    LOG(ERROR) << e.what();
    reportRenderingError(e.what());
  }
  catch (const std::exception& e) {
    LOG(ERROR) << e.what();
    reportRenderingError(e.what());
  }
  catch (...) {
    constexpr const char* error = "3D animation export failed with an unknown exception";
    LOG(ERROR) << error;
    reportRenderingError(error);
  }
}

ZBBox<glm::dvec3> Z3DRenderingEngine::boundBoxOfObjs(const std::vector<size_t>& ids) const
{
  ZBBox<glm::dvec3> res;
  for (auto id : ids) {
    for (auto& objView : m_3dObjViews) {
      if (objView->hasObj(id)) {
        res.expand(objView->boundBoxOfObj(id));
      }
    }
  }
  return res;
}

ZBBox<glm::dvec3> Z3DRenderingEngine::boundBoxOfObjsAfterClipping(const std::vector<size_t>& ids) const
{
  ZBBox<glm::dvec3> res;
  for (auto id : ids) {
    for (auto& objView : m_3dObjViews) {
      if (objView->hasObj(id)) {
        res.expand(objView->boundBoxOfObjAfterClipping(id));
      }
    }
  }
  return res;
}

void Z3DRenderingEngine::flipView()
{
  camera().flipViewDirection();
}

void Z3DRenderingEngine::setXZView()
{
  resetCamera();
  camera().rotate90X();
  resetCameraClippingRange();
}

void Z3DRenderingEngine::setYZView()
{
  resetCamera();
  camera().rotate90XZ();
  resetCameraClippingRange();
}

void Z3DRenderingEngine::init()
{
  CHECK(!m_initialized) << "Z3DRenderingEngine::init may only complete once";
  // All initialization runs on the engine's owning thread. Canonical GUI
  // engines and their tile workers use the rendering thread; standalone
  // headless export may use the main thread.
  CHECK(QThread::currentThread() == this->thread()) << "Z3DRenderingEngine::init must run on engine thread";

  // Every engine owns the executor for its rendering thread. Worker lanes are
  // independent execution domains and never borrow the canonical executor.
  CHECK(currentRenderThreadExecutorOrNull() == nullptr)
    << "A rendering thread already has a different engine executor installed";
  setCurrentRenderThreadExecutor(m_ownedRenderThreadExecutor.get());

  Q_EMIT progressChanged(10);

  RenderBackend startupBackend =
    m_role == Role::VulkanTileWorker ? RenderBackend::Vulkan : absl::GetFlag(FLAGS_atlas_default_render_backend);

  // Vulkan startup must create and inject a Vulkan device before any Vulkan
  // scratch allocations (persistent output targets are acquired during
  // compositor construction).
  if (startupBackend == RenderBackend::Vulkan) {
    VLOG(1) << "Initializing Vulkan backend for startup";
    try {
      m_vkContext = m_exactVulkanSelection ? std::make_unique<ZVulkanContext>(*m_exactVulkanSelection)
                                           : std::make_unique<ZVulkanContext>();
      m_vkDevice = m_vkContext->createDevice();

      if (m_role == Role::Canonical) {
        updateGenericGpuInfoFromVulkanPhysicalDevice(m_vkContext->physicalDevice());
      } else {
        CHECK(m_vkContext->selectedDeviceSelection() == *m_exactVulkanSelection)
          << "Vulkan tile worker did not bind the exact requested adapter";
      }

      m_vkContext->logGpuInfo();
    }
    catch (const std::exception& e) {
      if (m_role == Role::VulkanTileWorker) {
        m_vkDevice.reset();
        m_vkContext.reset();
        throw;
      }
      const auto errorMsg =
        fmt::format("Failed to initialize Vulkan backend at startup: {}. Falling back to OpenGL.", e.what());
      LOG(ERROR) << errorMsg;
      if (m_canvas) {
        Q_EMIT renderingWarning(QString::fromStdString(errorMsg));
      } else {
        reportRenderingError(errorMsg);
      }

      // Reset partially-initialized Vulkan state so a later backend switch can retry cleanly.
      m_vkDevice.reset();
      m_vkContext.reset();
      startupBackend = RenderBackend::OpenGL;
    }
  }

  // Scratch pool must be configured for the selected startup backend before any
  // filters are constructed (compositor allocates persistent output targets).
  if (!m_scratchPool) {
    m_scratchPool = std::make_unique<Z3DScratchResourcePool>(startupBackend);
  } else {
    m_scratchPool->setDefaultBackend(startupBackend);
  }

  CHECK(m_scratchPool != nullptr);
  if (startupBackend == RenderBackend::Vulkan) {
    CHECK(m_vkDevice != nullptr) << "Vulkan device must be initialized before Vulkan scratch allocation";
    m_scratchPool->setVulkanDevice(m_vkDevice.get());
  } else {
    // Ensure Vulkan scratch allocations fail fast in OpenGL startup mode until a
    // Vulkan device is explicitly created (e.g., via a backend switch).
    m_scratchPool->setVulkanDevice(nullptr);
  }

  // OpenGL startup needs a valid GL context before any GL-backed resources are
  // created (RenderTargets, shader programs, etc.). Vulkan startup intentionally
  // avoids creating a GL context.
  if (startupBackend == RenderBackend::OpenGL) {
    Z3DGpuInfo gpuInfo;
    m_context = createGLContext(gpuInfo);
    Z3DGpuInfo::instance() = std::move(gpuInfo);
  }

  if (!m_vkCompletionPollTimer) {
    // Poll interval for Vulkan fence completion. This timer is only started
    // while the Vulkan frame executor has in-flight submissions, so it does
    // not run during steady-state idle.
    constexpr int kVulkanCompletionPollIntervalMs = 2;

    m_vkCompletionPollTimer = new QTimer(this);
    m_vkCompletionPollTimer->setTimerType(Qt::PreciseTimer);
    m_vkCompletionPollTimer->setInterval(kVulkanCompletionPollIntervalMs);
    connect(m_vkCompletionPollTimer, &QTimer::timeout, this, [this]() {
      if (m_shuttingDown.load(std::memory_order_relaxed)) {
        stopVulkanCompletionPolling();
        return;
      }
      if (!m_vkDevice || !m_globalParas || !m_compositor) {
        stopVulkanCompletionPolling();
        return;
      }

      const auto backend = static_cast<RenderBackend>(m_globalParas->renderBackend.associatedData());
      if (backend != RenderBackend::Vulkan) {
        stopVulkanCompletionPolling();
        return;
      }

      auto* backendImpl = m_compositor->rendererBase().backend();
      if (!backendImpl) {
        stopVulkanCompletionPolling();
        return;
      }

      try {
        backendImpl->pollCompletionsAndPumpSafePoints();
      }
      catch (const ZCancellationException&) {
        // Cancellation is expected during interactive aborts and shutdown.
        VLOG(1) << "Vulkan completion polling cancelled (ZCancellationException)";
      }
      catch (const folly::OperationCancelled&) {
        VLOG(1) << "Vulkan completion polling cancelled (folly::OperationCancelled)";
      }
      catch (const std::exception& e) {
        LOG(ERROR) << "Vulkan completion polling failed: " << e.what();
        CHECK(false) << "Vulkan completion polling failed (exception).";
      }
      catch (...) {
        LOG(ERROR) << "Vulkan completion polling failed (unknown exception)";
        CHECK(false) << "Vulkan completion polling failed (unknown exception).";
      }
      maybeKickDeferredRenderAfterVulkanPoll();
      if (!backendImpl->hasInFlightFrames()) {
        stopVulkanCompletionPolling();
      }
    });
  }

  m_globalParas = std::make_unique<Z3DGlobalParameters>(*m_scratchPool, startupBackend);

  if (m_role == Role::Canonical) {
    connect(&m_globalParas->renderBackend, &ZParameter::valueChanged, this, [this]() {
      handleRenderBackendChanged();
    });
  } else {
    connect(&m_globalParas->renderBackend, &ZParameter::valueChanged, this, [this]() {
      CHECK(static_cast<RenderBackend>(m_globalParas->renderBackend.associatedData()) == RenderBackend::Vulkan)
        << "A Vulkan tile worker has immutable Vulkan backend affinity";
    });
  }

  // filters
  m_compositor = std::make_unique<Z3DCompositor>(*m_globalParas);
  addEventListenerToBack(*m_compositor);
  connect(m_compositor.get(), &Z3DCompositor::sceneParaUpdated, this, &Z3DRenderingEngine::sceneParaUpdated);
  connect(m_compositor.get(), &Z3DCompositor::renderingFinished, this, &Z3DRenderingEngine::renderingFinished);

  // Initialize pipeline helpers (GL state checker + profiler).
  m_filterWrappers.clear();
  m_filterWrappers.emplace_back(std::make_unique<CheckOpenGLStateFilterWrapper>());
  m_filterWrappers.emplace_back(std::make_unique<ProfileFilterWrapper>());

  Q_EMIT progressChanged(20);

  // packages
  if (m_role == Role::Canonical) {
    connect(&m_doc,
            &ZDoc::requestToAdjustViewToPosition,
            this,
            qOverload<double, double, double, double>(&Z3DRenderingEngine::cameraFocusesOn));
  }
  for (auto objDoc : m_doc.objDocs()) {
    if (auto imgDoc = qobject_cast<ZImgDoc*>(objDoc)) {
      auto imgView = new Z3DImgView(*imgDoc, *this);
      connect(imgView, &Z3DImgView::objViewReady, this, &Z3DRenderingEngine::objViewReady);
      m_3dObjViews.emplace_back(imgView);
    } else if (auto punctaDoc = qobject_cast<ZPunctaDoc*>(objDoc)) {
      auto punctaView = new Z3DPunctaView(*punctaDoc, *this);
      connect(punctaView, &Z3DPunctaView::objViewReady, this, &Z3DRenderingEngine::objViewReady);
      m_3dObjViews.emplace_back(punctaView);
    } else if (auto swcDoc = qobject_cast<ZSwcDoc*>(objDoc)) {
      auto swcView = new Z3DSwcView(*swcDoc, *this);
      connect(swcView, &Z3DSwcView::objViewReady, this, &Z3DRenderingEngine::objViewReady);
      m_3dObjViews.emplace_back(swcView);
    } else if (auto meshDoc = qobject_cast<ZMeshDoc*>(objDoc)) {
      auto meshView = new Z3DMeshView(*meshDoc, *this);
      connect(meshView, &Z3DMeshView::objViewReady, this, &Z3DRenderingEngine::objViewReady);
      m_3dObjViews.emplace_back(meshView);
    } else if (auto skeletonDoc = qobject_cast<ZSkeletonDoc*>(objDoc)) {
      auto skeletonView = new Z3DSkeletonView(*skeletonDoc, *this);
      connect(skeletonView, &Z3DSkeletonView::objViewReady, this, &Z3DRenderingEngine::objViewReady);
      m_3dObjViews.emplace_back(skeletonView);
    } else if (auto aniDoc = qobject_cast<Z3DAnimationDoc*>(objDoc)) {
      auto aniView = new Z3DAnimationView(*aniDoc, *this);
      connect(aniView, &Z3DAnimationView::objViewReady, this, &Z3DRenderingEngine::objViewReady);
      m_3dObjViews.emplace_back(aniView);
    } else if (auto raDoc = qobject_cast<ZRegionAnnotationDoc*>(objDoc)) {
      auto aniView = new Z3DRegionAnnotationView(*raDoc, *this);
      connect(aniView, &Z3DRegionAnnotationView::objViewReady, this, &Z3DRenderingEngine::objViewReady);
      m_3dObjViews.emplace_back(aniView);
    }
  }

  updateBoundBox();

  // Build initial filter pipeline now that views and compositor are wired.
  updatePipeline();

  Q_EMIT progressChanged(60);

  // adjust camera
  resetCamera();

  if (m_role == Role::Canonical) {
    // A worker receives the canonical camera, including non-serialized
    // near/far distances. Re-deriving clipping from worker-local bounds would
    // change its projection and can create visible seams between tiles.
    connect(&camera(), &Z3DCameraParameter::valueChanged, this, &Z3DRenderingEngine::resetCameraClippingRange);
    resetCameraClippingRange();
  }

  LOG(INFO) << "3D Renderer Inited.";

  Q_EMIT progressChanged(100);

  m_initialized = true;

  // When object views become ready, apply any pending per-object View3D JSON
  connect(this, &Z3DRenderingEngine::objViewReady, this, [this](size_t id) {
    auto it = m_pendingObjViewJson.find(id);
    if (it != m_pendingObjViewJson.end() && tryApplyView3DForId(id, it->second)) {
      m_pendingObjViewJson.erase(it);
    }
  });
  if (!m_canvas) {
    Q_EMIT initialized();
  }
}

void Z3DRenderingEngine::initAndAttachToCanvas(Z3DCanvas* canvas,
                                               size_t physicalWidth,
                                               size_t physicalHeight,
                                               size_t logicalWidth,
                                               size_t logicalHeight,
                                               qreal devicePixelRatio)
{
  CHECK(m_role == Role::Canonical) << "A Vulkan tile worker cannot attach to a canvas";
  CHECK(canvas);
  CHECK(QThread::currentThread() == thread());
  CHECK_GT(physicalWidth, 0u);
  CHECK_GT(physicalHeight, 0u);
  CHECK_GT(logicalWidth, 0u);
  CHECK_GT(logicalHeight, 0u);
  CHECK_LE(physicalWidth, static_cast<size_t>(std::numeric_limits<int>::max()));
  CHECK_LE(physicalHeight, static_cast<size_t>(std::numeric_limits<int>::max()));
  CHECK_LE(logicalWidth, static_cast<size_t>(std::numeric_limits<int>::max()));
  CHECK_LE(logicalHeight, static_cast<size_t>(std::numeric_limits<int>::max()));
  CHECK(std::isfinite(devicePixelRatio));
  CHECK_GE(devicePixelRatio, 1.0);

  m_canvas = canvas;
  m_canvasOutputSize = glm::uvec2(physicalWidth, physicalHeight);
  m_canvasLogicalSize = glm::uvec2(logicalWidth, logicalHeight);
  m_canvasDevicePixelRatio = devicePixelRatio;
  try {
    init();
  }
  catch (const std::exception& e) {
    detachCanvas();
    Q_EMIT progressChanged(100);
    Q_EMIT canvasInitializationFailed(QString::fromUtf8(e.what()));
    return;
  }

  connect(m_canvas, &Z3DCanvas::canvasSizeChanged, this, &Z3DRenderingEngine::onCanvasResized);
  m_globalParas->setDevicePixelRatio(static_cast<float>(m_canvasDevicePixelRatio));
  setOutputSize(m_canvasOutputSize);

  connect(m_canvas, &Z3DCanvas::rotateX, this, &Z3DRenderingEngine::rotateX);
  connect(m_canvas, &Z3DCanvas::rotateY, this, &Z3DRenderingEngine::rotateY);
  connect(m_canvas, &Z3DCanvas::rotateZ, this, &Z3DRenderingEngine::rotateZ);
  connect(m_canvas, &Z3DCanvas::rotateXM, this, &Z3DRenderingEngine::rotateXM);
  connect(m_canvas, &Z3DCanvas::rotateYM, this, &Z3DRenderingEngine::rotateYM);
  connect(m_canvas, &Z3DCanvas::rotateZM, this, &Z3DRenderingEngine::rotateZM);
  connect(this, &Z3DRenderingEngine::sceneParaUpdated, m_canvas, &Z3DCanvas::sceneParaUpdated);
  connect(this, &Z3DRenderingEngine::renderingFinished, m_canvas, &Z3DCanvas::renderingFinished);
  connect(this, &Z3DRenderingEngine::showSeedTraceContextMenu, m_canvas, &Z3DCanvas::showSeedTraceContextMenu);
  connect(this, &Z3DRenderingEngine::pointInVolumeLeftClicked, m_canvas, &Z3DCanvas::pointInVolumeLeftClicked);
  connect(this, &Z3DRenderingEngine::showSwcNodeContextMenu, m_canvas, &Z3DCanvas::showSwcNodeContextMenu);
  connect(this, &Z3DRenderingEngine::request3dSwcAddNeuronNode, m_canvas, &Z3DCanvas::request3dSwcAddNeuronNode);
  connect(this, &Z3DRenderingEngine::request3dSwcPlainExtend, m_canvas, &Z3DCanvas::request3dSwcPlainExtend);
  connect(this, &Z3DRenderingEngine::request3dSwcConnectToTarget, m_canvas, &Z3DCanvas::request3dSwcConnectToTarget);
  connect(&m_globalParas->interactionHandler,
          &Z3DTrackballInteractionHandler::objectsMoved,
          m_canvas,
          &Z3DCanvas::on3dObjectsMoved);
  const QPointer<Z3DCanvas> attachedCanvas = m_canvas;
  const QPointer<Z3DRenderingEngine> attachedEngine = this;
  const QSize initializedLogicalSize(static_cast<int>(logicalWidth), static_cast<int>(logicalHeight));
  const qreal initializedDevicePixelRatio = devicePixelRatio;
  const bool queued = QMetaObject::invokeMethod(
    attachedCanvas.data(),
    [attachedCanvas, attachedEngine, initializedLogicalSize, initializedDevicePixelRatio]() {
      if (attachedCanvas && attachedEngine) {
        attachedCanvas->setRenderingEngine(attachedEngine.data(), initializedLogicalSize, initializedDevicePixelRatio);
      }
    },
    Qt::QueuedConnection);
  CHECK(queued) << "Failed to attach the rendering engine to its canvas";
  // The flag is sampled only during Vulkan canvas initialization. If this pool
  // is later released, the open canvas remains on direct rendering.
  if (static_cast<RenderBackend>(m_globalParas->renderBackend.associatedData()) == RenderBackend::Vulkan) {
    configureCanvasVulkanTileWorkersFromFlags();
  }
  if (m_smoothNavigation && !m_vulkanTileWorkerPool) {
    m_motionTimer = new QTimer(this);
    m_motionTimer->setSingleShot(true);
    m_motionTimer->setTimerType(Qt::PreciseTimer);
    m_motionTimer->setInterval(kMotionIdleInterval);
    connect(m_motionTimer, &QTimer::timeout, this, &Z3DRenderingEngine::resumeCanvasRefinement);
    connect(&m_globalParas->interactionHandler,
            &Z3DInteractionHandler::cameraMoved,
            this,
            &Z3DRenderingEngine::onCanvasMotion);
  }
  Q_EMIT initialized();
}

void Z3DRenderingEngine::onCanvasMotion()
{
  if (!m_motionTimer || m_vulkanTileWorkerPool) {
    return;
  }
  m_motionTimer->start();
  // The compositor stays invalid between preview and refinement. It won't
  // emit another sceneParaUpdated for a move during that interval.
  if (std::exchange(m_refinementPending, false)) {
    QCoreApplication::postEvent(this, new QEvent(QEvent::UpdateRequest), Qt::LowEventPriority);
  }
}

void Z3DRenderingEngine::resumeCanvasRefinement()
{
  m_motionTimer->stop();
  if (m_refinementPending) {
    QCoreApplication::postEvent(this, new QEvent(QEvent::LayoutRequest), Qt::LowEventPriority - 1);
  }
}

void Z3DRenderingEngine::drainVulkanFrameExecutorForTeardown()
{
  // Must run on the rendering thread (engine thread affinity).
  CHECK(QThread::currentThread() == this->thread()) << "drainVulkanFrameExecutorForTeardown must run on engine thread";

  // Stop polling first to avoid re-entrancy while we synchronously drain.
  stopVulkanCompletionPolling();

  if (!m_vkDevice) {
    return;
  }

  bool drainedBackend = false;
  auto drainRenderer = [&drainedBackend](Z3DRendererBase& renderer) {
    if (renderer.activeBackend() != RenderBackend::Vulkan) {
      return;
    }
    drainedBackend = true;
    try {
      renderer.flushVulkanWorkForTeardown("engine_teardown_drain");
    }
    catch (const std::exception& e) {
      LOG(ERROR) << "Vulkan backend drain failed during engine teardown: " << e.what();
    }
    catch (...) {
      LOG(ERROR) << "Vulkan backend drain failed during engine teardown with a non-standard exception";
    }
  };

  if (m_compositor) {
    drainRenderer(m_compositor->rendererBase());
  }
  // The linear pipeline is derived from view-owned filters and can be between
  // rebuilds during teardown. Walk the owners so every live filter backend
  // drains its own safe-point hooks and detached tasks.
  for (const auto& objView : m_3dObjViews) {
    if (!objView) {
      continue;
    }
    for (auto* filter : objView->filters()) {
      if (auto* bounded = dynamic_cast<Z3DBoundedFilter*>(filter)) {
        drainRenderer(bounded->rendererBase());
      }
    }
  }

  // This fallback handles a healthy device whose renderer backends were
  // unavailable during teardown. Physical-device-loss recovery is unsupported.
  if (!drainedBackend) {
    m_vkDevice->context().device().waitIdle();
  }
}

void Z3DRenderingEngine::detachCanvas()
{
  delete m_motionTimer;
  m_motionTimer = nullptr;
  m_refinementPending = false;
  // Disconnect UI first to avoid any queued signal posting back to engine/canvas during teardown
  if (m_canvas) {
    const QPointer<Z3DCanvas> detachedCanvas = m_canvas;
    m_canvas->disconnect(this);
    disconnect(m_canvas);
    const bool queued = QMetaObject::invokeMethod(
      detachedCanvas.data(),
      [detachedCanvas]() {
        if (detachedCanvas) {
          detachedCanvas->setRegionalPresentationEnabled(false);
          detachedCanvas->setRenderingEngine(nullptr);
        }
      },
      Qt::QueuedConnection);
    CHECK(queued) << "Failed to detach the rendering engine from its canvas";
    m_canvas.clear();
  }
  m_vulkanInteractivePresentationActive = false;
  m_canvasOutputSize = glm::uvec2(0u);
  m_canvasLogicalSize = glm::uvec2(0u);
  // Now safe to update DPI etc. without waking the canvas
  if (m_globalParas) {
    m_globalParas->setDevicePixelRatio(1);
  }
  m_canvasDevicePixelRatio = 1.0;
}

void Z3DRenderingEngine::configureCanvasVulkanTileWorkersFromFlags()
{
  CHECK(QThread::currentThread() == thread());
  CHECK(m_role == Role::Canonical);
  CHECK(m_canvas);
  CHECK(m_vulkanTileWorkerPool == nullptr);
  CHECK(static_cast<RenderBackend>(m_globalParas->renderBackend.associatedData()) == RenderBackend::Vulkan);
  CHECK(m_compositor->rendererBase().activeBackend() == RenderBackend::Vulkan);

  std::vector<std::string> indices = absl::GetFlag(FLAGS_atlas_vk_multi_device_tile_worker_indices);
  if (indices.empty()) {
    return;
  }

#if defined(ATLAS_USE_OPENGLWIDGET)
  reportRenderingError(
    "Interactive Vulkan fixed-region rendering requires the default pixmap canvas; ATLAS_USE_OPENGLWIDGET is enabled");
#else
  const size_t canonicalIndex = activeVulkanDeviceSelection().preferenceIndex;
  bool canonicalIncluded = false;
  for (const std::string& indexText : indices) {
    size_t preferenceIndex = 0u;
    if (stringToValueNoThrow(indexText, preferenceIndex) && preferenceIndex == canonicalIndex) {
      canonicalIncluded = true;
      break;
    }
  }
  if (!canonicalIncluded) {
    indices.insert(indices.begin(), std::to_string(canonicalIndex));
  }

  QString error;
  if (!configureVulkanTileWorkersFromPreferenceIndices(indices, error)) {
    reportRenderingError(error);
    return;
  }
  CHECK(m_vulkanTileWorkerPool != nullptr);
  CHECK(m_vulkanTileWorkerPool->canonicalParticipates())
    << "Canvas Vulkan device configuration must include the canonical engine";
#endif
}

void Z3DRenderingEngine::updateVulkanInteractivePresentation()
{
  CHECK(QThread::currentThread() == thread());
  CHECK(m_role == Role::Canonical);
  const bool active = m_canvas && m_vulkanTileWorkerPool != nullptr &&
                      m_vulkanTileWorkerPool->canonicalParticipates() &&
                      m_vulkanTileWorkerPool->participantCount() >= 2u &&
                      m_canvasOutputSize.x >= m_vulkanTileWorkerPool->participantCount();
  if (active == m_vulkanInteractivePresentationActive) {
    return;
  }

  m_vulkanInteractivePresentationActive = active;
  const QPointer<Z3DCanvas> canvas = m_canvas;
  if (!canvas) {
    CHECK(!active);
    return;
  }
  const bool queued = QMetaObject::invokeMethod(
    canvas.data(),
    [canvas, active]() {
      if (canvas) {
        canvas->setRegionalPresentationEnabled(active);
      }
    },
    Qt::QueuedConnection);
  CHECK(queued) << "Failed to update regional Vulkan presentation";
}

void Z3DRenderingEngine::handleVulkanTileWorkerNeedsRender()
{
  CHECK(QThread::currentThread() == thread());
  if (m_vulkanTileWorkerPool == nullptr || !m_vulkanInteractivePresentationActive) {
    return;
  }
  m_vulkanTileWorkerPool->invalidateInteractiveQueries();
  Q_EMIT sceneParaUpdated();
}

void Z3DRenderingEngine::setSeedTraceUiState(bool enabled, bool inProgress, std::optional<size_t> sourceImgObjId)
{
  setSeedTraceUiState(enabled, inProgress, sourceImgObjId, m_seedTraceSourceChannel);
}

void Z3DRenderingEngine::setSeedTraceUiState(bool enabled,
                                             bool inProgress,
                                             std::optional<size_t> sourceImgObjId,
                                             size_t sourceChannel)
{
  m_seedTraceToolEnabled = enabled;
  m_seedTraceInProgress = inProgress;
  m_seedTraceSourceImgObjId = sourceImgObjId;
  m_seedTraceSourceChannel = sourceChannel;

  for (auto& objView : m_3dObjViews) {
    auto* imgView = dynamic_cast<Z3DImgView*>(objView.get());
    if (imgView == nullptr) {
      continue;
    }
    for (const auto& idFilter : imgView->idToFilter()) {
      if (idFilter.second == nullptr) {
        continue;
      }
      idFilter.second->setSeedTraceUiState(m_seedTraceToolEnabled,
                                           m_seedTraceInProgress,
                                           m_seedTraceSourceImgObjId,
                                           m_seedTraceSourceChannel);
    }
  }
}

bool Z3DRenderingEngine::saveRawMIPImageForObject(size_t id, const QString& path, std::string& error)
{
  if (!absl::GetFlag(FLAGS_atlas_enable_benchmark_raw_mip_export)) {
    error = "raw MIP export is disabled; relaunch Atlas with --atlas_enable_benchmark_raw_mip_export";
    return false;
  }
  for (auto& objView : m_3dObjViews) {
    auto* imgView = dynamic_cast<Z3DImgView*>(objView.get());
    if (imgView == nullptr) {
      continue;
    }
    auto it = imgView->idToFilter().find(id);
    if (it == imgView->idToFilter().end() || it->second == nullptr) {
      continue;
    }
    return it->second->saveRawMIPImage(path, error);
  }

  error = fmt::format("raw MIP export could not find an Image filter for object {}", id);
  return false;
}

bool Z3DRenderingEngine::screenSpaceSufficiencyAuditForObject(size_t id,
                                                              ScreenSpaceSufficiencyAudit& audit,
                                                              std::string& error)
{
  if (!absl::GetFlag(FLAGS_atlas_enable_benchmark_screen_space_sufficiency_audit)) {
    error = "screen-space audit is disabled; relaunch Atlas with "
            "--atlas_enable_benchmark_screen_space_sufficiency_audit";
    return false;
  }
  for (auto& objView : m_3dObjViews) {
    auto* imgView = dynamic_cast<Z3DImgView*>(objView.get());
    if (imgView == nullptr) {
      continue;
    }
    auto it = imgView->idToFilter().find(id);
    if (it == imgView->idToFilter().end() || it->second == nullptr) {
      continue;
    }
    return it->second->screenSpaceSufficiencyAudit(audit, error);
  }

  error = fmt::format("screen-space audit could not find an Image filter for object {}", id);
  return false;
}

glm::uvec2 Z3DRenderingEngine::outputSize() const
{
  CHECK(QThread::currentThread() == thread());
  return m_outputSize;
}

void Z3DRenderingEngine::setOutputSize(const glm::uvec2& size)
{
  setRenderSize(size, size);
}

void Z3DRenderingEngine::setRenderSize(const glm::uvec2& attachment, const glm::uvec2& fullExtent)
{
  CHECK_GT(attachment.x, 0u);
  CHECK_GT(attachment.y, 0u);
  // Only the full output defines the camera. Tile edges can change attachment
  // dimensions without changing the projection, and the reverse holds on restore.
  const bool resized = m_outputSize != attachment;
  if (resized) {
    getGLFocus();
    m_outputSize = attachment;
  }
  m_globalParas->camera.viewportChanged(fullExtent);
  if (resized) {
    updateAllFilterSizes();
  }
}

void Z3DRenderingEngine::updatePipeline()
{
  m_pipeline.clear();
  std::vector<Z3DGeometryFilter*> geometryFilters;
  std::vector<Z3DImgFilter*> volumeFilters;

  // Collect filters from all object views.
  for (const auto& objView : m_3dObjViews) {
    const auto filters = objView->filters();
    for (auto* filter : filters) {
      if (!filter) {
        continue;
      }
      m_pipeline.push_back(filter);
      // View-driven changes can precede the queued document visibility update.
      if (auto* bounded = dynamic_cast<Z3DBoundedFilter*>(filter)) {
        connect(bounded,
                &Z3DBoundedFilter::objVisibleChanged,
                this,
                &Z3DRenderingEngine::resetCameraClippingRange,
                Qt::UniqueConnection);
      }
      if (auto* img = dynamic_cast<Z3DImgFilter*>(filter)) {
        volumeFilters.push_back(img);
      } else if (auto* geom = dynamic_cast<Z3DGeometryFilter*>(filter)) {
        geometryFilters.push_back(geom);
      }
    }
  }
  // Compositor must be the last filter in the pipeline.
  CHECK(m_compositor);
  m_pipeline.push_back(m_compositor.get());

  // Keep compositor geometry/volume lists in sync with the current pipeline.
  m_compositor->setGeometryFilters(geometryFilters);
  m_compositor->setVolumeFilters(volumeFilters);

  updateAllFilterSizes();
}

void Z3DRenderingEngine::updateAllFilterSizes()
{
  const glm::uvec2 targetSize = m_outputSize;
  for (auto it = m_pipeline.rbegin(); it != m_pipeline.rend(); ++it) {
    (*it)->updateSize(targetSize);
  }
}

double
Z3DRenderingEngine::processFrame(bool stereo, bool progressiveRendering, folly::CancellationToken cancellationToken)
{
  return processFrameWithIdentity(stereo, progressiveRendering, std::move(cancellationToken)).progress;
}

Z3DRenderingEngine::FrameProcessResult
Z3DRenderingEngine::processFrameWithIdentity(bool stereo,
                                             bool progressiveRendering,
                                             folly::CancellationToken cancellationToken)
{
  if (m_pipeline.empty()) {
    return FrameProcessResult{.progress = 1.0, .renderFrameToken = 0u};
  }

  const auto backend = static_cast<RenderBackend>(m_globalParas->renderBackend.associatedData());
  const bool glMode = (backend == RenderBackend::OpenGL);

  getGLFocus();

  // Render identity remains active in perf mode `off`: asynchronous readback
  // publication and PPLL resource selection both depend on it. Only Vulkan
  // light/full frames are registered with the performance collector.
  auto& renderState = Z3DRenderGlobalState::instance();
  const bool collectPerf = !glMode && Z3DPerfCollector::enabled();
  const uint64_t renderFrameToken = renderState.beginNewRenderFrameToken(collectPerf);
  const uint64_t perfFrameToken = collectPerf ? renderFrameToken : 0u;
  const auto immediateStart =
    collectPerf ? Z3DPerfCollector::instance().immediateStats() : Z3DPerfCollector::ImmediateStats{};
  auto closePerfTokenGuard = folly::makeGuard([perfFrameToken, &immediateStart]() {
    // Progressive rendering is intentionally interruptible: deep render loops
    // (raycaster paging, compaction, etc.) poll the cancellation token and can
    // throw ZCancellationException mid-frame. If we don't close the perf token
    // on exceptional exits, Z3DPerfCollector will observe an "open" token and
    // refuse to flush later ones (ordered summaries), making perf logs appear
    // to never trigger.
    if (perfFrameToken != 0u) {
      nim::Z3DPerfCollector::instance().markClosed(perfFrameToken, immediateStart);
    }
  });

  // Notify filter wrappers (now that token is available for tagging).
  for (auto& wrapper : m_filterWrappers) {
    if (!glMode && dynamic_cast<CheckOpenGLStateFilterWrapper*>(wrapper.get()) != nullptr) {
      continue;
    }
    wrapper->beforeNetworkProcess();
  }
  if (glMode) {
    CHECK_GL_ERROR
  }

  double currentProgress = 0.0;
  double totalProgress = 0.0;

  for (auto* filter : m_pipeline) {
    maybeCancel(cancellationToken);

    filter->setProgressiveRenderingMode(progressiveRendering);

    const Z3DEye primaryEye = stereo ? LeftEye : MonoEye;

    auto processEye = [&](Z3DEye eye) {
      if (filter->isValid(eye) || !filter->isReady(eye)) {
        return;
      }

      for (auto& wrapper : m_filterWrappers) {
        if (!glMode && dynamic_cast<CheckOpenGLStateFilterWrapper*>(wrapper.get()) != nullptr) {
          continue;
        }
        wrapper->beforeFilterProcess(filter);
      }
      if (glMode) {
        CHECK_GL_ERROR
      }

      double progress = filter->process(eye);
      if (progress == 1.0) {
        if (filter == m_compositor.get()) {
          if (totalProgress == currentProgress) {
            filter->setValid(eye);
          }
        } else {
          filter->setValid(eye);
        }
      }
      currentProgress += progress;
      totalProgress += 1.0;
      if (glMode) {
        CHECK_GL_ERROR
      }

      for (auto& wrapper : m_filterWrappers) {
        if (!glMode && dynamic_cast<CheckOpenGLStateFilterWrapper*>(wrapper.get()) != nullptr) {
          continue;
        }
        wrapper->afterFilterProcess(filter);
      }
      if (glMode) {
        CHECK_GL_ERROR
      }
    };

    processEye(primaryEye);
    if (stereo) {
      processEye(RightEye);
    }
  }

  for (auto& wrapper : m_filterWrappers) {
    wrapper->afterNetworkProcess();
  }
  if (glMode) {
    CHECK_GL_ERROR
  }

  if (!progressiveRendering) {
    CHECK(currentProgress == totalProgress) << currentProgress << " " << totalProgress;
  }
  return FrameProcessResult{.progress = totalProgress > 0.0 ? currentProgress / totalProgress : 1.0,
                            .renderFrameToken = renderFrameToken};
}

ZImg Z3DRenderingEngine::localColorBufferToRGBAImg(const Z3DLocalColorBuffer& buffer)
{
  if (buffer.width == 0 || buffer.height == 0) {
    return {};
  }

  const auto backend = static_cast<RenderBackend>(m_globalParas->renderBackend.associatedData());

  const glm::uvec2 extent(buffer.width, buffer.height);
  return colorBufferToValidRGBAImg(buffer, Z3DTileDescriptor(extent, {}, extent, 0u), backend, /*flipY=*/false);
}

std::vector<Z3DMeshFilter*> Z3DRenderingEngine::resolveMeshBoundsForExport(folly::CancellationToken cancellationToken)
{
  // A deferred mesh starts with empty bounds. Resolve every visible manifest
  // before any filter uses the camera clipping planes to select its LOD.
  std::vector<Z3DMeshFilter*> meshes;
  for (auto* filter : m_pipeline) {
    maybeCancel(cancellationToken);
    if (auto* mesh = dynamic_cast<Z3DMeshFilter*>(filter);
        mesh && mesh->resolveExportMeshLodBounds(cancellationToken)) {
      meshes.push_back(mesh);
    }
  }
  return meshes;
}

void Z3DRenderingEngine::prepareMeshFiltersForExport(const glm::uvec2& exportSize,
                                                     bool stereo,
                                                     folly::CancellationToken cancellationToken)
{
  finishMeshFiltersForExport();
  if (exportSize.x == 0u || exportSize.y == 0u) {
    return;
  }
  m_exportPreparedMeshFilters = resolveMeshBoundsForExport(cancellationToken);
  auto rollback = folly::makeGuard([this]() {
    finishMeshFiltersForExport();
  });
  Z3DMeshFilter::beginExportMeshLod(m_exportPreparedMeshFilters, exportSize, stereo, cancellationToken);
  rollback.dismiss();
}

void Z3DRenderingEngine::finishMeshFiltersForExport()
{
  for (auto* meshFilter : m_exportPreparedMeshFilters) {
    if (meshFilter) {
      meshFilter->endExportMeshLod();
    }
  }
  m_exportPreparedMeshFilters.clear();
}

bool Z3DRenderingEngine::applyScene3D(std::vector<ZSceneView3D> views)
{
  CHECK(QThread::currentThread() == thread());
  // Document reads commit objects before this batch. Their objAdded handlers run
  // inline for export or ahead of the queued batch on the desktop rendering thread.
  try {
    for (auto& [id, settings] : views) {
      if (!id) {
        read(settings);
      } else if (!settings.empty()) {
        // A 2D-only object has no 3D settings to restore.
        tryApplyView3DForId(*id, settings);
      }
    }
    return true;
  }
  catch (const std::exception& e) {
    reportRenderingError(e.what());
    return false;
  }
}

void Z3DRenderingEngine::applyView3DForId(size_t id, json::object settings)
{
  // Edits such as SWC creation can arrive before the new object's view.
  if (!tryApplyView3DForId(id, settings)) {
    m_pendingObjViewJson[id] = std::move(settings);
  }
}

bool Z3DRenderingEngine::tryApplyView3DForId(size_t id, json::object& settings)
{
  // write() includes the object type and version whenever a view exists.
  json::object merged;
  write(id, merged);
  if (merged.empty()) {
    return false;
  }
  for (auto& [key, value] : settings) {
    merged[key] = std::move(value);
  }
  read(id, merged);
  return true;
}

std::vector<ZParameter*> Z3DRenderingEngine::parametersOfViewSetting(size_t id)
{
  std::vector<ZParameter*> res;
  auto installWatcher = [this, id](const std::shared_ptr<ZWidgetsGroup>& wg) {
    if (!wg) {
      return;
    }
    const ZWidgetsGroup* wgPtr = wg.get();
    if (m_observedWGs.find(wgPtr) == m_observedWGs.end()) {
      m_observedWGs.insert(wgPtr);
      QObject::connect(wgPtr, &ZWidgetsGroup::widgetsGroupChanged, this, [this, id]() {
        if (!m_shuttingDown.load(std::memory_order_relaxed)) {
          Q_EMIT viewSettingWidgetsGroupChanged(id);
        }
      });
      QObject::connect(wgPtr, &QObject::destroyed, this, [this, wgPtr]() {
        if (!m_shuttingDown.load(std::memory_order_relaxed)) {
          m_observedWGs.erase(wgPtr);
        }
      });
    }
  };

  if (id == 0) {
    // Expose camera as a view-setting parameter group for id=0
    res.push_back(&m_globalParas->camera);
    return res;
  } else if (id == 1) {
    auto wg = m_compositor->backgroundWidgetsGroup();
    installWatcher(wg);
    return wg->getParameterList();
  } else if (id == 2) {
    auto wg = m_compositor->axisWidgetsGroup();
    installWatcher(wg);
    return wg->getParameterList();
  } else if (id == 3) {
    auto wg = m_globalParas->widgetsGroup(false, *this);
    installWatcher(wg);
    return wg->getParameterList();
  }
  for (auto& objView : m_3dObjViews) {
    if (objView->hasObj(id)) {
      auto wg = objView->viewSettingWidgetsGroupOf(id);
      installWatcher(wg);
      return wg ? wg->getParameterList() : res;
    }
  }
  return res;
}

void Z3DRenderingEngine::onCanvasResized(size_t physicalWidth,
                                         size_t physicalHeight,
                                         size_t logicalWidth,
                                         size_t logicalHeight,
                                         qreal devicePixelRatio)
{
  CHECK(std::isfinite(devicePixelRatio));
  CHECK_GE(devicePixelRatio, 1.0);
  CHECK_GT(physicalWidth, 0u);
  CHECK_GT(physicalHeight, 0u);
  CHECK_GT(logicalWidth, 0u);
  CHECK_GT(logicalHeight, 0u);
  CHECK_LE(physicalWidth, std::numeric_limits<uint32_t>::max());
  CHECK_LE(physicalHeight, std::numeric_limits<uint32_t>::max());
  CHECK_LE(logicalWidth, std::numeric_limits<uint32_t>::max());
  CHECK_LE(logicalHeight, std::numeric_limits<uint32_t>::max());
  CHECK_LE(physicalWidth, static_cast<size_t>(std::numeric_limits<int>::max()));
  CHECK_LE(physicalHeight, static_cast<size_t>(std::numeric_limits<int>::max()));
  CHECK_LE(logicalWidth, static_cast<size_t>(std::numeric_limits<int>::max()));
  CHECK_LE(logicalHeight, static_cast<size_t>(std::numeric_limits<int>::max()));
  const glm::uvec2 newSize(physicalWidth, physicalHeight);
  if (!m_vulkanTileWorkerPool && newSize != m_outputSize) {
    if (m_motionTimer && m_compositor->rendererBase().activeBackend() == RenderBackend::Vulkan &&
        m_vkDevice->frameExecutor().hasInFlightFrames()) {
      // Replacing the output targets already requires GPU completion. Drain while the
      // previous extent and revision are still valid so its preview can reach Qt.
      m_scratchPool->reclaimVulkanScratchMemory(Z3DScratchResourcePool::VulkanScratchReclaimMode::WaitForIdle);
    }
    // Input can precede the next preview. Its coordinates no longer address
    // the previous picking attachments. The compositor rebinds them when drawn.
    m_globalParas->pickingManager.resetRenderTarget();
  }
  m_canvasOutputSize = newSize;
  m_canvasLogicalSize = glm::uvec2(logicalWidth, logicalHeight);
  m_canvasDevicePixelRatio = devicePixelRatio;
  m_globalParas->setDevicePixelRatio(static_cast<float>(devicePixelRatio));
  if (m_vulkanTileWorkerPool == nullptr) {
    onCanvasMotion();
    setOutputSize(m_canvasOutputSize);
    return;
  }
  if (static_cast<RenderBackend>(m_globalParas->renderBackend.associatedData()) == RenderBackend::Vulkan) {
    const bool wasPresentingRegions = m_vulkanInteractivePresentationActive;
    if (wasPresentingRegions) {
      cancelVulkanInteractiveMouseGestures();
    }
    prepareCanonicalEngineForNonRegionalRendering();
    updateVulkanInteractivePresentation();
    if (m_vulkanInteractivePresentationActive) {
      QCoreApplication::postEvent(this, new QEvent(QEvent::UpdateRequest), Qt::LowEventPriority);
      return;
    }
    if (wasPresentingRegions) {
      QCoreApplication::postEvent(this, new QEvent(QEvent::UpdateRequest), Qt::LowEventPriority);
    }
    setOutputSize(m_canvasOutputSize);
    return;
  }
  restoreDirectRenderingConfiguration();
  setOutputSize(m_canvasOutputSize);
}

std::unique_ptr<Z3DContext> Z3DRenderingEngine::createGLContext(Z3DGpuInfo& gpuInfo)
{
  // Only publish a context after creation, activation and capability checks succeed.
  CHECK(!m_context);
  std::unique_ptr<Z3DContext> context;
#if defined(__linux__)
  if (!m_canvas && absl::GetFlag(FLAGS___use_EGL)) {
    context = std::make_unique<Z3DContext>();
  }
#endif
  if (!context) {
    CHECK(m_offscreenSurface);
    if (!m_offscreenSurface->isValid()) {
      throw ZException("Cannot create an OpenGL offscreen surface");
    }
#if defined(ATLAS_USE_OPENGLWIDGET)
    context = std::make_unique<Z3DContext>(*m_offscreenSurface, m_canvas ? m_canvas->context() : nullptr);
#else
    context = std::make_unique<Z3DContext>(*m_offscreenSurface);
#endif
  }
  if (!context->makeCurrent()) {
    throw ZException("Cannot make the OpenGL rendering context current");
  }

  glbinding::initialize(Z3DContext::getProcAddress);
  glbinding::useContext(0);

  // Populate GL-backed caps and log info
  gpuInfo.initializeFromOpenGL();
  gpuInfo.logGpuInfo();
  if (!gpuInfo.isSupported()) {
    glbinding::releaseContext(0);
    throw ZException(fmt::format("3D rendering not supported: {}", gpuInfo.notSupportedReason()));
  }

  if (absl::GetFlag(FLAGS_atlas_debug_opengl)) {
    glbinding::setCallbackMaskExcept(glbinding::CallbackMask::After |
                                       glbinding::CallbackMask::ParametersAndReturnValue |
                                       glbinding::CallbackMask::Unresolved,
                                     {"glGetError"});
    glbinding::setAfterCallback([](const glbinding::FunctionCall& call) {
      GLenum error = glGetError();
      if (error != GL_NO_ERROR) {
        std::ostringstream os;

        os << call.function->name() << "(";
        for (size_t i = 0; i < call.parameters.size(); ++i) {
          os << call.parameters[i].get();
          if (i + 1 < call.parameters.size()) {
            os << ", ";
          }
        }
        os << ")";

        if (call.returnValue) {
          os << " -> " << call.returnValue.get();
        }

        LOG(ERROR) << "OpenGL error: " << glbinding::aux::Meta::getString(error) << " with " << os.str();
      }
    });
  } else {
    glbinding::setCallbackMask(glbinding::CallbackMask::Unresolved);
  }

  glbinding::setUnresolvedCallback([](const glbinding::AbstractFunction& call) {
    LOG(ERROR) << "OpenGL function " << call.name() << " can not be resolved.";
  });

  static bool contextSwitchCallbackRegistered = false;
  if (absl::GetFlag(FLAGS_atlas_log_glbinding_context_switch) && !contextSwitchCallbackRegistered) {
    glbinding::addContextSwitchCallback([](glbinding::ContextHandle handle) {
      LOG(INFO) << "Switching to OpenGL context " << handle;
    });
    contextSwitchCallbackRegistered = true;
  }
  return context;
}

void Z3DRenderingEngine::rotateX()
{
  for (auto listener : m_listeners) {
    listener->rotateX();
  }
}

void Z3DRenderingEngine::rotateY()
{
  for (auto listener : m_listeners) {
    listener->rotateY();
  }
}

void Z3DRenderingEngine::rotateZ()
{
  for (auto listener : m_listeners) {
    listener->rotateZ();
  }
}

void Z3DRenderingEngine::rotateXM()
{
  for (auto listener : m_listeners) {
    listener->rotateXM();
  }
}

void Z3DRenderingEngine::rotateYM()
{
  for (auto listener : m_listeners) {
    listener->rotateYM();
  }
}

void Z3DRenderingEngine::rotateZM()
{
  for (auto listener : m_listeners) {
    listener->rotateZM();
  }
}

bool Z3DRenderingEngine::event(QEvent* e)
{
  // VLOG(1) << e->type();
  if (m_shuttingDown.load(std::memory_order_relaxed)) {
    // Ignore any late events posted during shutdown
    e->ignore();
    return true;
  }
  if (m_eventTypes.contains(e->type())) {
    if (e->type() == QEvent::UpdateRequest) {
      m_refinementPending = false;
      renderFast(m_interactiveStereo);
      e->accept();
      return true;
    } else if (e->type() == QEvent::LayoutRequest) {
      // An older queued refinement may have been superseded by new input.
      if (!m_motionTimer || m_vulkanTileWorkerPool ||
          (!m_motionTimer->isActive() && std::exchange(m_refinementPending, false))) {
        render(m_interactiveStereo);
      }
      e->accept();
      return true;
    }

    if (e->type() == QEvent::MouseButtonRelease && m_motionTimer && m_motionTimer->isActive()) {
      resumeCanvasRefinement();
    }

    auto outputSize = m_outputSize;
    int w = static_cast<int>(outputSize.x);
    int h = static_cast<int>(outputSize.y);
    if (m_canvas) {
      CHECK_LE(m_canvasLogicalSize.x, static_cast<uint32_t>(std::numeric_limits<int>::max()));
      CHECK_LE(m_canvasLogicalSize.y, static_cast<uint32_t>(std::numeric_limits<int>::max()));
      w = static_cast<int>(m_canvasLogicalSize.x);
      h = static_cast<int>(m_canvasLogicalSize.y);
    }

    if (shouldUseVulkanTileWorkersForInteractiveRendering(false)) {
      CHECK(m_vulkanTileWorkerPool != nullptr);
      CHECK(m_compositor != nullptr);
      CHECK_GT(w, 0);
      CHECK_GT(h, 0);
      try {
        if (e->type() == QEvent::FocusOut || e->type() == QEvent::WindowDeactivate ||
            e->type() == QEvent::UngrabMouse) {
          cancelVulkanInteractiveMouseGestures();
        }
        m_vulkanTileWorkerPool->dispatchCanonicalInteractiveEvent(e, w, h, m_canvasDevicePixelRatio);
      }
      catch (const ZCancellationException&) {
        m_vulkanTileWorkerPool->invalidateInteractiveRegions();
        e->ignore();
        QCoreApplication::postEvent(this, new QEvent(QEvent::UpdateRequest), Qt::LowEventPriority);
        return true;
      }
      catch (const std::exception& error) {
        const QString message =
          QString::fromStdString(fmt::format("Interactive Vulkan input dispatch failed: {}", error.what()));
        LOG(ERROR) << message;
        releaseVulkanTileWorkerPoolAfterFailure("a Vulkan input-dispatch failure");
        reportRenderingError(message);
        e->ignore();
        QCoreApplication::postEvent(this, new QEvent(QEvent::UpdateRequest), Qt::LowEventPriority);
        return true;
      }
      catch (...) {
        const QString message = QStringLiteral("Interactive Vulkan input dispatch failed with an unknown exception");
        LOG(ERROR) << message;
        releaseVulkanTileWorkerPoolAfterFailure("a Vulkan input-dispatch failure");
        reportRenderingError(message);
        e->ignore();
        QCoreApplication::postEvent(this, new QEvent(QEvent::UpdateRequest), Qt::LowEventPriority);
        return true;
      }

      if (e->isAccepted()) {
        QCoreApplication::postEvent(this, new QEvent(QEvent::UpdateRequest), Qt::LowEventPriority);
      }
      return true;
    }

    if (!m_listeners.empty()) {
      const auto pickingScope = m_globalParas->pickingManager.scopedInputEvent();
      for (auto listener : m_listeners) {
        listener->onEvent(e, w, h);
        if (e->isAccepted()) {
          return true;
        }
      }
    }
  }
  return QObject::event(e);
}

void Z3DRenderingEngine::getGLFocus()
{
  // In Vulkan/headless paths there may be no GL context; treat as no-op.
  if (!m_context) {
    return;
  }
  m_context->makeCurrent();
}

bool Z3DRenderingEngine::shouldUseVulkanTileWorkersForInteractiveRendering(bool stereo) const
{
  if (m_vulkanTileWorkerPool == nullptr || !m_vulkanInteractivePresentationActive || !m_canvas) {
    return false;
  }
  const auto configuredBackend = static_cast<RenderBackend>(m_globalParas->renderBackend.associatedData());
  if (configuredBackend != RenderBackend::Vulkan ||
      m_compositor->rendererBase().activeBackend() != RenderBackend::Vulkan) {
    return false;
  }
  if (stereo) {
    return false;
  }
  return true;
}

void Z3DRenderingEngine::restoreDirectRenderingConfiguration()
{
  CHECK(QThread::currentThread() == thread());
  CHECK(m_pendingVulkanTile == nullptr);

  prepareCanonicalEngineForNonRegionalRendering();
  if (m_vulkanInteractivePresentationActive && m_canvas) {
    const QPointer<Z3DCanvas> canvas = m_canvas;
    const bool queued = QMetaObject::invokeMethod(
      canvas.data(),
      [canvas]() {
        if (canvas) {
          canvas->setRegionalPresentationEnabled(false);
        }
      },
      Qt::QueuedConnection);
    CHECK(queued) << "Failed to disable regional Vulkan presentation";
  }
  m_vulkanInteractivePresentationActive = false;
}

void Z3DRenderingEngine::prepareForCapture(Z3DScreenShotType type)
{
  prepareCanonicalEngineForNonRegionalRendering();
  // Restore the canvas and its picking target after capture even when the
  // output size is unchanged. The right eye shares the mono output buffers.
  if (m_canvas && (m_vulkanInteractivePresentationActive || type != Z3DScreenShotType::MonoView)) {
    QCoreApplication::postEvent(this, new QEvent(QEvent::UpdateRequest), Qt::LowEventPriority);
  }
}

void Z3DRenderingEngine::prepareCanonicalEngineForNonRegionalRendering()
{
  CHECK(QThread::currentThread() == thread());
  CHECK(m_pendingVulkanTile == nullptr);
  if (m_vulkanTileWorkerPool == nullptr && !m_vulkanInteractivePresentationActive &&
      !m_vulkanInteractiveRegion.has_value()) {
    return;
  }

  // Participant notifications borrow their engine's current ready buffer.
  // Detach notifications using the old geometry before reusing those buffers.
  if (m_vulkanTileWorkerPool != nullptr) {
    if (m_vulkanInteractivePresentationActive || m_vulkanInteractiveRegion.has_value()) {
      m_vulkanTileWorkerPool->detachRegionalPresentationSources();
    }
    m_vulkanTileWorkerPool->invalidateInteractiveRegions();
  }
  const bool hadInteractiveRegion = m_vulkanInteractiveRegion.has_value();
  m_vulkanInteractiveRegion.reset();
  if ((hadInteractiveRegion || m_vulkanInteractivePresentationActive) && m_globalParas && m_compositor) {
    clearNewRenderingFlag();
    setRenderingRegion();
  }
  if (m_canvas) {
    CHECK_GT(m_canvasOutputSize.x, 0u);
    CHECK_GT(m_canvasOutputSize.y, 0u);
    setOutputSize(m_canvasOutputSize);
  }
  m_progress = 0.0;
}

void Z3DRenderingEngine::renderVulkanInteractiveFrame(bool finishProgressiveRendering)
{
  CHECK(QThread::currentThread() == thread());
  CHECK(shouldUseVulkanTileWorkersForInteractiveRendering(false));

  auto& globalRenderState = Z3DRenderGlobalState::instance();
  const auto cancellationCheckpoint = globalRenderState.idleCancellationCheckpoint();
  if (!cancellationCheckpoint.has_value()) {
    globalRenderState.requestCancellation();
    QCoreApplication::postEvent(this, new QEvent(QEvent::UpdateRequest), Qt::LowEventPriority);
    return;
  }
  if (shouldDeferVulkanNetworkProcessing()) {
    deferRenderUntilVulkanIdle(QEvent::UpdateRequest);
    return;
  }

  const auto benchmarkStart = std::chrono::steady_clock::now();
  Q_EMIT progressChanged(10);

  QString failure;
  bool cancelled = false;
  try {
    const size_t participantCount = m_vulkanTileWorkerPool->participantCount();
    CHECK_GE(participantCount, 2u);
    CHECK_GE(m_canvasOutputSize.x, participantCount);

    const uint32_t guardPixels = m_compositor->requiredScreenSpaceGuardPixels();
    if (m_vulkanInteractiveRegion.has_value() && (m_vulkanInteractiveRegion->fullOutputExtent() != m_canvasOutputSize ||
                                                  m_vulkanInteractiveRegion->guardPixels() != guardPixels)) {
      // Queued UI conversions borrow the current ready target. Finish conversions
      // described by the old region geometry before reusing that target with a
      // different attachment extent.
      m_vulkanTileWorkerPool->detachRegionalPresentationSources();
    }
    const auto regions = makeZ3DFixedRegionDescriptors(m_canvasOutputSize, participantCount, guardPixels);
    m_vulkanTileWorkerPool->beginInteractiveRegions(regions);
    m_progress = 0.0;

    // Applying a worker snapshot and preparing fixed region geometry
    // intentionally invalidates each participant. Keep the source absent so
    // controlled preparation cannot cancel itself. A real cancellation request
    // changes the checkpoint and prevents this prepared state from rendering.
    auto cancellationSource = globalRenderState.tryAcquireCancellationSource(*cancellationCheckpoint);
    if (!cancellationSource) {
      globalRenderState.requestCancellation();
      cancelled = true;
    } else {
      auto cancellationGuard = folly::makeGuard([&globalRenderState, &cancellationSource]() {
        globalRenderState.releaseCancellationSource(cancellationSource);
      });
      const folly::CancellationToken token = cancellationSource->getToken();

      do {
        maybeCancel(token);
        CHECK(m_canvas);
        m_progress = m_vulkanTileWorkerPool->renderInteractiveRegions(token, *m_canvas);
        clearNewRenderingFlag();
        Q_EMIT progressChanged(std::clamp<int>(m_progress * 100., 0, 100));
      } while (finishProgressiveRendering && m_progress < 1.0);
    }
  }
  catch (const ZCancellationException&) {
    cancelled = true;
  }
  catch (const folly::OperationCancelled&) {
    cancelled = true;
  }
  catch (const std::exception& e) {
    failure = QString::fromStdString(fmt::format("Interactive Vulkan regional rendering failed: {}", e.what()));
  }
  catch (...) {
    failure = QStringLiteral("Interactive Vulkan regional rendering failed with an unknown exception");
  }

  if (!failure.isEmpty()) {
    m_progress = 0.0;
    releaseVulkanTileWorkerPoolAfterFailure("a Vulkan regional failure");
    LOG(ERROR) << failure;
    reportRenderingError(failure);
    Q_EMIT progressChanged(100);
    QCoreApplication::postEvent(this, new QEvent(QEvent::UpdateRequest), Qt::LowEventPriority);
    return;
  }
  if (cancelled) {
    m_progress = 0.0;
    Q_EMIT progressChanged(100);
    QCoreApplication::postEvent(this, new QEvent(QEvent::UpdateRequest), Qt::LowEventPriority);
    return;
  }

  if (m_progress < 1.0) {
    QCoreApplication::postEvent(this, new QEvent(QEvent::LayoutRequest), Qt::LowEventPriority - 1);
  } else {
    Q_EMIT progressChanged(100);
  }
  if (absl::GetFlag(FLAGS_atlas_log_benchmark_render_timings)) {
    const double elapsedMs =
      std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - benchmarkStart).count();
    if (!finishProgressiveRendering) {
      LOG(INFO) << "ATLAS_BENCHMARK_FAST_PREVIEW_DONE"
                << " elapsed_ms=" << elapsedMs << " progress=" << m_progress;
    }
    if (m_progress >= 1.0) {
      LOG(INFO) << "ATLAS_BENCHMARK_RENDER_FINISHED"
                << " elapsed_ms=" << elapsedMs << " progress=" << m_progress << " source=vulkan_fixed_regions";
    }
  }
}

void Z3DRenderingEngine::renderFast(bool stereo)
{
  m_interactiveStereo = stereo;
  if (m_vulkanTileWorkerPool != nullptr) {
    if (stereo && m_vulkanInteractivePresentationActive) {
      restoreDirectRenderingConfiguration();
      QCoreApplication::postEvent(this, new QEvent(QEvent::UpdateRequest), Qt::LowEventPriority);
    } else if (!stereo && !m_vulkanInteractivePresentationActive) {
      updateVulkanInteractivePresentation();
    }
    if (shouldUseVulkanTileWorkersForInteractiveRendering(stereo)) {
      renderVulkanInteractiveFrame(false);
      return;
    }
  }

  const auto benchmarkStart = std::chrono::steady_clock::now();
  auto& renderState = Z3DRenderGlobalState::instance();
  const auto cancellationCheckpoint = renderState.idleCancellationCheckpoint();
  if (!cancellationCheckpoint.has_value()) {
    renderState.requestCancellation();
    LOG(INFO) << "cancel rendering, schedule a update later";
    QCoreApplication::postEvent(this, new QEvent(QEvent::UpdateRequest), Qt::LowEventPriority);
    return;
  }
  if (shouldDeferVulkanNetworkProcessing()) {
    // Vulkan async readback mode: avoid starting expensive CPU network processing
    // while the previous presentable frame is still in flight. This coalesces
    // bursty parameter changes into a single render once the GPU is ready.
    deferRenderUntilVulkanIdle(QEvent::UpdateRequest);
    return;
  }

  VLOG(1) << "renderFast";
  Q_EMIT progressChanged(10);

  auto cancellationSource = renderState.tryAcquireCancellationSource(*cancellationCheckpoint);
  if (!cancellationSource) {
    renderState.requestCancellation();
    LOG(INFO) << "cancel rendering, schedule a update later";
    QCoreApplication::postEvent(this, new QEvent(QEvent::UpdateRequest), Qt::LowEventPriority);
    Q_EMIT progressChanged(100);
    return;
  }
  auto cancellationGuard = folly::makeGuard([&renderState, &cancellationSource]() {
    renderState.releaseCancellationSource(cancellationSource);
  });
  try {
    const auto token = cancellationSource->getToken();
    if (m_motionTimer && m_motionTimer->isActive()) {
      const std::scoped_lock lock(m_previewMutex);
      m_motionPreview = cancellationSource;
      m_previewDeadline = std::chrono::steady_clock::now() + kMotionPreviewLimit;
      m_previewCancellationScheduled = false;
    }
    m_progress = processFrame(stereo, true, token);
    maybeStartVulkanCompletionPolling();
  }
  catch (const ZCancellationException&) {
    LOG(INFO) << "cancelled, schedule a update later";
    QCoreApplication::postEvent(this, new QEvent(QEvent::UpdateRequest), Qt::LowEventPriority);
    Q_EMIT progressChanged(100);
    return;
  }
  catch (const folly::OperationCancelled&) {
    LOG(INFO) << "cancelled (folly), schedule a update later";
    QCoreApplication::postEvent(this, new QEvent(QEvent::UpdateRequest), Qt::LowEventPriority);
    Q_EMIT progressChanged(100);
    return;
  }
  catch (const ZException& e) {
    m_progress = 0.0;
    const auto error = fmt::format("3D rendering failed: {}", e.what());
    LOG(ERROR) << error;
    reportRenderingError(error);
    // progressChanged(100) terminates the UI progress indicator; m_progress
    // remains non-complete and no benchmark completion marker is emitted.
    Q_EMIT progressChanged(100);
    maybeStartVulkanCompletionPolling();
    return;
  }

  if (absl::GetFlag(FLAGS_atlas_log_benchmark_render_timings)) {
    const double elapsedMs =
      std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - benchmarkStart).count();
    LOG(INFO) << "ATLAS_BENCHMARK_FAST_PREVIEW_DONE"
              << " elapsed_ms=" << elapsedMs << " progress=" << m_progress;
    if (m_progress >= 1.0) {
      LOG(INFO) << "ATLAS_BENCHMARK_RENDER_FINISHED"
                << " elapsed_ms=" << elapsedMs << " progress=" << m_progress << " source=renderFast";
    }
  }

  Q_EMIT progressChanged(std::clamp<int>(m_progress * 100., 0, 100));
  if (m_progress < 1.) {
    m_refinementPending = m_motionTimer != nullptr;
    if (!m_motionTimer || !m_motionTimer->isActive()) {
      QCoreApplication::postEvent(this, new QEvent(QEvent::LayoutRequest), Qt::LowEventPriority - 1);
    }
  } else {
    Q_EMIT progressChanged(100);
  }
}

void Z3DRenderingEngine::render(bool stereo)
{
  m_interactiveStereo = stereo;
  if (m_vulkanTileWorkerPool != nullptr) {
    if (stereo && m_vulkanInteractivePresentationActive) {
      restoreDirectRenderingConfiguration();
      QCoreApplication::postEvent(this, new QEvent(QEvent::UpdateRequest), Qt::LowEventPriority);
    } else if (!stereo && !m_vulkanInteractivePresentationActive) {
      updateVulkanInteractivePresentation();
    }
    if (shouldUseVulkanTileWorkersForInteractiveRendering(stereo)) {
      renderVulkanInteractiveFrame(true);
      return;
    }
  }

  const auto benchmarkStart = std::chrono::steady_clock::now();
  auto& renderState = Z3DRenderGlobalState::instance();
  const auto cancellationCheckpoint = renderState.idleCancellationCheckpoint();
  if (!cancellationCheckpoint.has_value()) {
    renderState.requestCancellation();
    QCoreApplication::postEvent(this, new QEvent(QEvent::UpdateRequest), Qt::LowEventPriority);
    return;
  }
  auto cancellationSource = renderState.tryAcquireCancellationSource(*cancellationCheckpoint);
  if (!cancellationSource) {
    renderState.requestCancellation();
    QCoreApplication::postEvent(this, new QEvent(QEvent::UpdateRequest), Qt::LowEventPriority);
    return;
  }
  auto cancellationGuard = folly::makeGuard([&renderState, &cancellationSource]() {
    renderState.releaseCancellationSource(cancellationSource);
  });
  bool renderFailed = false;

  VLOG(1) << "render";
  auto completionPollGuard = folly::makeGuard([this]() {
    // Arm completion polling when returning to the event loop. The QTimer cannot
    // fire while we are inside this tight progressive loop.
    maybeStartVulkanCompletionPolling();
  });
  try {
    while (m_progress < 1.0) {
      auto token = cancellationSource->getToken();
      m_progress = processFrame(stereo, true, token);
      pollVulkanCompletionsOnce();
      Q_EMIT progressChanged(std::clamp<int>(m_progress * 100., 0, 100));
    }
  }
  catch (const ZCancellationException&) {
    LOG(INFO) << "cancelled, schedule a update later";
    QCoreApplication::postEvent(this, new QEvent(QEvent::UpdateRequest), Qt::LowEventPriority);
  }
  catch (const folly::OperationCancelled&) {
    LOG(INFO) << "cancelled (folly), schedule a update later";
    QCoreApplication::postEvent(this, new QEvent(QEvent::UpdateRequest), Qt::LowEventPriority);
  }
  catch (const ZException& e) {
    m_progress = 0.0;
    const auto error = fmt::format("3D rendering failed: {}", e.what());
    LOG(ERROR) << error;
    reportRenderingError(error);
    renderFailed = true;
  }
  if (!renderFailed && absl::GetFlag(FLAGS_atlas_log_benchmark_render_timings) && m_progress >= 1.0) {
    const double elapsedMs =
      std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - benchmarkStart).count();
    LOG(INFO) << "ATLAS_BENCHMARK_RENDER_FINISHED"
              << " elapsed_ms=" << elapsedMs << " progress=" << m_progress << " source=render";
  }
  Q_EMIT progressChanged(100);
}

Z3DLocalColorBuffer* Z3DRenderingEngine::monoReadyLocalBuffer() const
{
  return m_compositor->monoReadyLocalBuffer();
}

Z3DLocalColorBuffer* Z3DRenderingEngine::leftReadyLocalBuffer() const
{
  return m_compositor->leftReadyLocalBuffer();
}

Z3DLocalColorBuffer* Z3DRenderingEngine::rightReadyLocalBuffer() const
{
  return m_compositor->rightReadyLocalBuffer();
}

Z3DRenderedTile Z3DRenderingEngine::renderDirectExportTile(const Z3DTileDescriptor& tile,
                                                           bool stereo,
                                                           const folly::CancellationToken& cancellationToken)
{
  const auto backend = static_cast<RenderBackend>(m_globalParas->renderBackend.associatedData());
  auto render = [&](const Z3DTileDescriptor& region) {
    maybeCancel(cancellationToken);
    // The caller has already sized an untiled capture. Its border applies only
    // to smaller regions if the original working set does not fit.
    const bool wholeFrame = region.validOutputExtent() == region.fullOutputExtent();
    if (!wholeFrame) {
      setRenderSize(region.attachmentExtent(), region.fullOutputExtent());
      setRenderingRegion(region);
    }

    auto reclaimScratch = [this, backend]() {
      if (backend == RenderBackend::Vulkan) {
        m_scratchPool->reclaimVulkanScratchMemory(Z3DScratchResourcePool::VulkanScratchReclaimMode::WaitForIdle);
      }
    };
    try {
      processFrame(stereo, false, cancellationToken);
    }
    catch (const Z3DExportCapacityError&) {
      reclaimScratch();
      throw;
    }
    maybeCancel(cancellationToken);
    auto pixels = [&](const Z3DLocalColorBuffer* buffer) {
      CHECK(buffer != nullptr);
      if (wholeFrame) {
        return localColorBufferToRGBAImg(*buffer);
      }
      // Direct still and animation assembly apply any Y flip to the final image.
      return colorBufferToValidRGBAImg(*buffer, region, backend, /*flipY=*/false);
    };
    Z3DRenderedTile result;
    result.primaryColor = pixels(stereo ? m_compositor->leftReadyLocalBuffer() : m_compositor->monoReadyLocalBuffer());
    if (stereo) {
      result.rightColor = pixels(m_compositor->rightReadyLocalBuffer());
    }
    if (!wholeFrame) {
      // The host owns the pixels now. Reuse scratch leases across changing extents.
      reclaimScratch();
    }
    return result;
  };
  return renderZ3DExportTile(tile, stereo, shouldFlipYWhenSaving(backend), render);
}

void Z3DRenderingEngine::takeFixedSizeScreenShotWithoutResetCanvasSizePrivate(
  const QString& filename,
  int width,
  int height,
  Z3DScreenShotType sst,
  bool allowVulkanWorkerPool,
  bool reportProgress,
  folly::CancellationToken cancellationToken,
  int tileSize,
  int tileBorder,
  const std::function<void(ZImg)>& saveDirectFrame,
  const std::function<void(double)>& tileProgress)
{
  CHECK_GT(width, 0);
  CHECK_GT(height, 0);
  CHECK(tileSize >= 0 && tileBorder >= 0);
  constexpr int kDefaultTileSize = 2048;
  const int resolvedTileSize = tileSize > 0 ? tileSize : kDefaultTileSize;
  const int resolvedTileBorder = (tileSize > 0 || tileBorder > 0) ? tileBorder : kDefaultTileBorder;
  const auto backend = static_cast<RenderBackend>(m_globalParas->renderBackend.associatedData());
  if (allowVulkanWorkerPool && m_vulkanTileWorkerPool != nullptr) {
    CHECK(backend == RenderBackend::Vulkan) << "Vulkan tile workers require the canonical Vulkan backend";
  }

  maybeCancel(cancellationToken);

  if (width <= resolvedTileSize && height <= resolvedTileSize) {
    if (reportProgress) {
      Q_EMIT progressChanged(15);
    }
    // resize texture container to desired image dimensions and propagate change
    setOutputSize(glm::uvec2(width, height));
    if (reportProgress) {
      Q_EMIT progressChanged(20);
    }

    auto image = renderScreenShot(sst, reportProgress, cancellationToken, static_cast<uint32_t>(resolvedTileBorder));
    if (saveDirectFrame) {
      saveDirectFrame(std::move(image));
    } else {
      saveRenderedImage(image, filename);
    }
    if (reportProgress) {
      Q_EMIT progressChanged(95);
    }
  } else {
    m_globalParas->camera.viewportChanged(glm::uvec2(width, height));
    const bool useWorkerPool = allowVulkanWorkerPool && m_vulkanTileWorkerPool != nullptr;
    const bool logVulkanTiledCapture =
      !saveDirectFrame && backend == RenderBackend::Vulkan && sst == Z3DScreenShotType::MonoView && VLOG_IS_ON(1);
    const auto tilePhaseStart =
      logVulkanTiledCapture ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
    double tilePhaseMilliseconds = 0.0;
    if (!useWorkerPool) {
      prepareMeshFiltersForExport(glm::uvec2(width, height), sst != Z3DScreenShotType::MonoView, cancellationToken);
    }
    if (reportProgress) {
      Q_EMIT progressChanged(20);
    }
    auto meshExportGuard = folly::makeGuard([this, useWorkerPool]() {
      if (!useWorkerPool) {
        finishMeshFiltersForExport();
      }
    });

    // Guard against leaving a tile frustum / compositor rendering region active
    // if the render is cancelled or throws (Vulkan path can propagate cancellation
    // exceptions via linear-script flush). A stale tile frustum can look like a
    // clean "half viewport" cut that is not reflected in clip plane UI.
    auto tileRegionGuard = folly::makeGuard([this]() {
      setRenderingRegion();
    });

    const bool flipYForSave = !useWorkerPool && shouldFlipYWhenSaving(backend);

    ZImg img;
    ZImg rightImg;

    const auto tileDescriptors = makeZ3DTileDescriptors(glm::uvec2(width, height),
                                                        glm::uvec2(resolvedTileSize),
                                                        static_cast<uint32_t>(resolvedTileBorder));
    CHECK(!tileDescriptors.empty());
    if (useWorkerPool) {
      Z3DRenderedFrame frame = [&]() {
        try {
          return m_vulkanTileWorkerPool->renderFrame(tileDescriptors,
                                                     sst != Z3DScreenShotType::MonoView,
                                                     cancellationToken);
        }
        catch (const ZCancellationException&) {
          throw;
        }
        catch (const folly::OperationCancelled&) {
          throw;
        }
        catch (...) {
          // A failed batch is never reused: worker engines can have submitted
          // device-local work or partially applied a new state publication.
          const std::exception_ptr batchFailure = std::current_exception();
          releaseVulkanTileWorkerPoolAfterFailure("a Vulkan tile-batch failure");
          std::rethrow_exception(batchFailure);
        }
      }();
      img = std::move(frame.primaryColor);
      if (sst == Z3DScreenShotType::MonoView) {
        CHECK(!frame.rightColor.has_value());
      } else {
        CHECK(frame.rightColor.has_value());
        rightImg = std::move(*frame.rightColor);
      }
      if (reportProgress) {
        Q_EMIT progressChanged(90);
      }
    } else {
      img = ZImg(ZImgInfo(width, height, 1, 4));
      img.infoRef().lastChannelIsAlphaChannel = true;
      if (sst != Z3DScreenShotType::MonoView) {
        rightImg = ZImg(ZImgInfo(width, height, 1, 4));
        rightImg.infoRef().lastChannelIsAlphaChannel = true;
      }

      uint64_t completedTiles = 0;
      for (const Z3DTileDescriptor& tile : tileDescriptors) {
        maybeCancel(cancellationToken);

        const auto pixels = renderDirectExportTile(tile, sst != Z3DScreenShotType::MonoView, cancellationToken);
        const glm::uvec2 pasteOrigin = saveAssemblyOrigin(tile, flipYForSave);
        const ZVoxelCoordinate pasteCoordinate(pasteOrigin.x, pasteOrigin.y);
        img.pasteImg(pixels.primaryColor, pasteCoordinate);
        if (pixels.rightColor) {
          rightImg.pasteImg(*pixels.rightColor, pasteCoordinate);
        }

        ++completedTiles;
        if (tileProgress) {
          tileProgress(static_cast<double>(completedTiles) / tileDescriptors.size());
        }
        if (reportProgress) {
          const auto progress = static_cast<int>(
            std::floor(static_cast<double>(completedTiles) * 70.0 / static_cast<double>(tileDescriptors.size())));
          Q_EMIT progressChanged(20 + progress);
        }
      }
    }

    if (logVulkanTiledCapture) {
      tilePhaseMilliseconds =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - tilePhaseStart).count();
    }

    maybeCancel(cancellationToken);
    const auto finalOutputStart =
      logVulkanTiledCapture ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
    if (sst != Z3DScreenShotType::MonoView) {
      img = packZ3DStereoPair(std::move(img), std::move(rightImg), sst);
    }
    if (flipYForSave) {
      img.flip(Dimension::Y);
    }
    if (saveDirectFrame) {
      saveDirectFrame(std::move(img));
      return;
    }
    img.save(filename);
    if (sst == Z3DScreenShotType::MonoView) {
      if (logVulkanTiledCapture) {
        const double finalOutputMilliseconds =
          std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - finalOutputStart).count();
        VLOG(1) << fmt::format(
          "ATLAS_VULKAN_TILED_CAPTURE_FINISHED route={} width={} height={} tiles={} tile_phase_ms={:.3f} "
          "final_output_ms={:.3f}",
          useWorkerPool ? "worker_pool" : "direct",
          width,
          height,
          tileDescriptors.size(),
          tilePhaseMilliseconds,
          finalOutputMilliseconds);
      }
      LOG(INFO) << "Saved rendering (" << img.width() << ", " << img.height() << ") to file: " << filename;
    } else if (sst == Z3DScreenShotType::FullSideBySideStereoView) {
      LOG(INFO) << "Saved stereo rendering (" << width << " x 2, " << height << ") to file: " << filename;
    } else {
      LOG(INFO) << "Saved half sbs stereo rendering (" << width << ", " << height << ") to file:" << filename;
    }
    if (reportProgress) {
      Q_EMIT progressChanged(95);
    }
  }
}

void Z3DRenderingEngine::takeFixedSizeScreenShotWithoutResetCanvasSizeByTilePrivate(
  const QString& filename,
  const QString& rightFilename,
  Z3DScreenShotType sst,
  const Z3DTileDescriptor& tile,
  folly::CancellationToken cancellationToken)
{
  maybeCancel(cancellationToken);

  const glm::uvec2 fullOutputExtent = tile.fullOutputExtent();
  const glm::uvec2 validOutputOrigin = tile.validOutputOrigin();
  const glm::uvec2 validOutputExtent = tile.validOutputExtent();

  m_globalParas->camera.viewportChanged(fullOutputExtent);
  prepareMeshFiltersForExport(fullOutputExtent, sst != Z3DScreenShotType::MonoView, cancellationToken);
  auto meshExportGuard = folly::makeGuard([this]() {
    finishMeshFiltersForExport();
  });

  auto regionGuard = folly::makeGuard([this]() {
    setRenderingRegion();
  });
  auto pixels = renderDirectExportTile(tile, sst != Z3DScreenShotType::MonoView, cancellationToken);
  maybeCancel(cancellationToken);
  Z3DAnimationTile::write(filename, std::move(pixels.primaryColor));
  if (sst == Z3DScreenShotType::MonoView) {
    LOG(INFO) << fmt::format("Saved tiled rendering (total: {} x {}, tile: X {}, Y {}, valid: {} x {}, border {}) "
                             "to file: {}",
                             fullOutputExtent.x,
                             fullOutputExtent.y,
                             validOutputOrigin.x,
                             validOutputOrigin.y,
                             validOutputExtent.x,
                             validOutputExtent.y,
                             tile.guardPixels(),
                             filename);
  } else {
    LOG(INFO) << fmt::format(
      "Saved left tiled rendering (total: {} x {}, tile: X {}, Y {}, valid: {} x {}, border {}) to file: {}",
      fullOutputExtent.x,
      fullOutputExtent.y,
      validOutputOrigin.x,
      validOutputOrigin.y,
      validOutputExtent.x,
      validOutputExtent.y,
      tile.guardPixels(),
      filename);
    Z3DAnimationTile::write(rightFilename, std::move(*pixels.rightColor));
    LOG(INFO) << fmt::format(
      "Saved right tiled rendering (total: {} x {}, tile: X {}, Y {}, valid: {} x {}, border {}) to file: {}",
      fullOutputExtent.x,
      fullOutputExtent.y,
      validOutputOrigin.x,
      validOutputOrigin.y,
      validOutputExtent.x,
      validOutputExtent.y,
      tile.guardPixels(),
      rightFilename);
  }
}

ZImg Z3DRenderingEngine::renderScreenShot(Z3DScreenShotType sst,
                                          bool reportProgress,
                                          folly::CancellationToken cancellationToken,
                                          uint32_t retryBorder)
{
  maybeCancel(cancellationToken);

  if (reportProgress) {
    Q_EMIT progressChanged(25);
  }
  prepareMeshFiltersForExport(m_outputSize, sst != Z3DScreenShotType::MonoView, cancellationToken);
  if (reportProgress) {
    Q_EMIT progressChanged(45);
  }
  auto meshExportGuard = folly::makeGuard([this]() {
    finishMeshFiltersForExport();
  });

  const auto backend = static_cast<RenderBackend>(m_globalParas->renderBackend.associatedData());
  const bool flipYForSave = shouldFlipYWhenSaving(backend);
  const Z3DTileDescriptor fullFrame(m_outputSize, glm::uvec2(0u), m_outputSize, retryBorder);
  auto regionGuard = folly::makeGuard([this, size = m_outputSize]() {
    if (m_globalParas->renderingTile || m_outputSize != size) {
      setRenderingRegion();
      restoreOutputSizeAfterCapture(size);
    }
  });
  auto pixels = renderDirectExportTile(fullFrame, sst != Z3DScreenShotType::MonoView, cancellationToken);
  if (reportProgress) {
    Q_EMIT progressChanged(85);
  }
  maybeCancel(cancellationToken);

  // Finish assembly and orientation on the rendering thread. A subsequent
  // animation key can change the backend before this frame reaches disk.
  ZImg image = std::move(pixels.primaryColor);
  if (sst != Z3DScreenShotType::MonoView) {
    CHECK(pixels.rightColor);
    image = packZ3DStereoPair(std::move(image), std::move(*pixels.rightColor), sst);
  }
  if (flipYForSave) {
    image.flip(Dimension::Y);
  }
  return image;
}

void Z3DRenderingEngine::saveCurrentFrameColor(const QString& filename, Z3DEye eye)
{
  m_compositor->saveOutputColorToImage(filename, eye);
}

void Z3DRenderingEngine::saveCurrentFrameDepth(const QString& filename, Z3DEye eye)
{
  m_compositor->saveOutputDepthToImage(filename, eye);
}

void Z3DRenderingEngine::restoreOutputSizeAfterCapture(glm::uvec2 size) noexcept
{
  CHECK_GT(size.x, 0u);
  CHECK_GT(size.y, 0u);
  try {
    setOutputSize(size);
  }
  catch (const std::exception& error) {
    const auto message = fmt::format("Failed to restore the 3D canvas output size after capture: {}", error.what());
    LOG(ERROR) << message;
    reportRenderingError(message);
  }
  catch (...) {
    constexpr const char* message = "Failed to restore the 3D canvas output size after capture";
    LOG(ERROR) << message;
    reportRenderingError(message);
  }
}

void Z3DRenderingEngine::handleRenderBackendChanged()
{
  CHECK(m_role == Role::Canonical) << "A Vulkan tile worker has immutable Vulkan backend affinity";
  VLOG(1) << "Render backend configuration changed";
  if (Z3DRenderGlobalState::instance().hasCancellationSource()) {
    Z3DRenderGlobalState::instance().requestCancellation();
    VLOG(1) << "Active render detected; queuing backend switch after cancellation.";

    if (!m_backendSwitchScheduled) {
      m_backendSwitchScheduled = true;
      QMetaObject::invokeMethod(
        this,
        [this]() {
          applyBackendSwitch();
        },
        Qt::QueuedConnection);
    }
  } else {
    VLOG(1) << "No active render; applying backend switch immediately";
    applyBackendSwitch();
  }
}

void Z3DRenderingEngine::recoverFromVulkanInitializationFailure(const QString& error)
{
  CHECK(QThread::currentThread() == thread()) << "Vulkan initialization recovery must run on the rendering thread";
  CHECK(m_globalParas != nullptr);
  CHECK(m_compositor != nullptr);
  CHECK(m_compositor->rendererBase().activeBackend() == RenderBackend::OpenGL)
    << "Failed Vulkan initialization can only recover while OpenGL is still active";
  CHECK(m_vkDevice == nullptr) << "Vulkan initialization reported failure after publishing a device";

  // Restore the source of truth before logging or emitting the user-facing
  // error, because those callbacks may immediately inspect engine parameters.
  m_globalParas->restoreBackendAfterFailedInitialization(RenderBackend::OpenGL);
  LOG(ERROR) << error;
  reportRenderingError(error);
  QCoreApplication::postEvent(this, new QEvent(QEvent::UpdateRequest), Qt::LowEventPriority);
}

void Z3DRenderingEngine::applyBackendSwitch()
{
  VLOG(1) << "Entering applyBackendSwitch";
  auto resetScheduleGuard = folly::makeGuard([this]() {
    m_backendSwitchScheduled = false;
  });

  const auto backend = static_cast<RenderBackend>(m_globalParas->renderBackend.associatedData());
  const RenderBackend sourceBackend = m_compositor->rendererBase().activeBackend();
  CHECK(backend == RenderBackend::OpenGL || backend == RenderBackend::Vulkan);
  CHECK(sourceBackend == RenderBackend::OpenGL || sourceBackend == RenderBackend::Vulkan);
  if (backend == sourceBackend) {
    VLOG(1) << "Requested rendering backend is already active";
    // A queued switch can coalesce OpenGL->Vulkan->OpenGL while the first
    // request cancels an active render. Resume that render even though no
    // backend resources need to change.
    QCoreApplication::postEvent(this, new QEvent(QEvent::UpdateRequest), Qt::LowEventPriority);
    return;
  }

  // Validate OpenGL before releasing Vulkan workers, stopping completion polling
  // or replacing the capabilities used by the active renderer.
  std::unique_ptr<Z3DContext> glContext;
  Z3DGpuInfo glInfo;
  if (backend == RenderBackend::OpenGL) {
    try {
      glContext = createGLContext(glInfo);
    }
    catch (const ZException& e) {
      m_globalParas->restoreBackendAfterFailedInitialization(sourceBackend);
      reportRenderingError(e.what());
      QCoreApplication::postEvent(this, new QEvent(QEvent::UpdateRequest), Qt::LowEventPriority);
      return;
    }
    if (m_vulkanTileWorkerPool) {
      releaseVulkanTileWorkerPool();
    }
  }

  std::unique_lock lock(targetSwitchMutex());

  stopVulkanCompletionPolling();
  // Deferred render requests are tied to the previous Vulkan backend state.
  // Drop any queued Vulkan backpressure work before rebuilding backend-owned
  // resources so a stale deferred event cannot fire after the switch.
  m_vkDeferredRenderEventType.reset();
  VLOG(1) << fmt::format("Switching rendering backend to {}", enumToStringOr(backend, "<unknown>"));

  if (backend == RenderBackend::OpenGL) {
    // If switching away from Vulkan, ensure the GPU is idle before destroying scratch resources
    CHECK(sourceBackend == RenderBackend::Vulkan);
    CHECK(m_vkDevice != nullptr) << "Active Vulkan backend has no Vulkan device";
    VLOG(1) << "Waiting for Vulkan device to become idle before switching to OpenGL";
    try {
      m_vkDevice->context().device().waitIdle();
    }
    catch (const std::exception& e) {
      LOG(ERROR) << "Vulkan waitIdle before pool reset failed: " << e.what();
    }

    m_context = std::move(glContext);
    Z3DGpuInfo::instance() = std::move(glInfo);
    VLOG(1) << "OpenGL context ready for backend switch";
  }

  // Prepare Vulkan device if targeting Vulkan; inject into scratch pool before any Vulkan allocations
  if (backend == RenderBackend::Vulkan) {
    // Make GL current to safely tear down any GL resources in release paths
    VLOG(1) << "Preparing to switch to Vulkan backend";
    getGLFocus();

    if (!m_vkContext) {
      VLOG(1) << "Creating Vulkan context";
      try {
        m_vkContext = std::make_unique<ZVulkanContext>();
      }
      catch (const std::exception& e) {
        recoverFromVulkanInitializationFailure(
          QString::fromStdString(fmt::format("Failed to create Vulkan context: {}", e.what())));
        return;
      }
      catch (...) {
        recoverFromVulkanInitializationFailure(QStringLiteral("Failed to create Vulkan context: unknown exception"));
        return;
      }
      VLOG(1) << "Vulkan context created";
    } else {
      VLOG(1) << "Reusing existing Vulkan context";
    }
    if (!m_vkDevice) {
      VLOG(1) << "Creating Vulkan device";
      try {
        m_vkDevice = m_vkContext->createDevice();
      }
      catch (const std::exception& e) {
        recoverFromVulkanInitializationFailure(
          QString::fromStdString(fmt::format("Failed to create Vulkan device: {}", e.what())));
        return;
      }
      catch (...) {
        recoverFromVulkanInitializationFailure(QStringLiteral("Failed to create Vulkan device: unknown exception"));
        return;
      }
      if (!m_vkDevice) {
        recoverFromVulkanInitializationFailure(
          QStringLiteral("Failed to create Vulkan device: device creation returned no device"));
        return;
      }
      VLOG(1) << "Vulkan device created";
    } else {
      VLOG(1) << "Reusing existing Vulkan device";
    }

    // Populate generic GPU caps from the selected Vulkan physical device so
    // shared code (e.g., image scaling limits) uses device-accurate numbers.
    updateGenericGpuInfoFromVulkanPhysicalDevice(m_vkContext->physicalDevice());

    // Log Vulkan device/capabilities in a consistent style
    m_vkContext->logGpuInfo();

    // The scratch pool outlives the backend(s) and simply stores a borrowed pointer. All
    // command buffers and attachments retrieved through the Vulkan backend assume the active
    // device matches this pointer, so refresh it immediately after (re-)creating the device.
    m_scratchPool->setVulkanDevice(m_vkDevice.get());
    VLOG(1) << "Updated scratch pool to use active Vulkan device";
  }

  // Ensure scratch-pool deferred-release scheduler is cleared before propagating
  // the backend switch to filters. This avoids callbacks into a soon-to-be-
  // destroyed Vulkan backend when filters release their persistent Vulkan leases
  // during the switch.
  if (m_scratchPool) {
    m_scratchPool->setVulkanReleaseScheduler(std::function<void(std::function<void()>)>());
    m_scratchPool->setVulkanMemoryPressureHandler({});
  }

  // Switch renderer backends for compositor + connected filters (this will idle Vulkan via preBackendSwitch)
  VLOG(1) << "Switching compositor and pipeline filters to new backend";
  m_compositor->switchBackend(backend, lock);

  // Propagate backend change to all filters in the current pipeline. The
  // compositor is already switched above, so skip it here.
  std::unordered_set<Z3DBoundedFilter*> seen;
  for (auto* filter : m_pipeline) {
    if (!filter || filter == m_compositor.get()) {
      continue;
    }
    if (auto* bounded = dynamic_cast<Z3DBoundedFilter*>(filter)) {
      if (seen.insert(bounded).second) {
        VLOG(1) << fmt::format("Propagating backend to filter {}", static_cast<const void*>(bounded));
        bounded->switchRendererBackend(backend);
      }
    }
  }

  // PerfCollector aggregation spans multiple Vulkan backends (one per filter).
  // Each Vulkan backend ingests its own submissions during preBackendSwitch().
  //
  // Force-flushing per-backend is unsafe because it can prune token state before
  // other backends ingest their submissions for the same real-frame token. Now
  // that all filters have switched away from Vulkan, it is safe to force-flush
  // any closed tokens to prevent incomplete tokens (e.g. dropped submissions)
  // from blocking ordered summaries in subsequent frames.
  if (sourceBackend == RenderBackend::Vulkan) {
    Z3DPerfCollector::instance().maybeFlush(true);
  }

  // Set the pool default backend so subsequent allocations use the new API
  VLOG(1) << "Resetting scratch pool state after backend switch";
  m_scratchPool->reset();
  m_scratchPool->setDefaultBackend(backend);
  VLOG(1) << fmt::format("Scratch pool default backend set to {}", enumToStringOr(backend, "<unknown>"));

  if (sourceBackend == RenderBackend::Vulkan) {
    CHECK(m_vkDevice != nullptr);
    // Replacing the Vulkan backends and resetting the scratch pool can destroy
    // registered textures after each backend's pre-switch drain. No Vulkan
    // frame will consume those new retirements while OpenGL remains active, so
    // finish them at this final device-wide descriptor-mutation safe point.
    CHECK(m_vkDevice->waitForAllFramesAndDrainBindlessRetirements())
      << "Vulkan-to-OpenGL switch left a command buffer recording during the final bindless retirement drain";
  }

  if (backend == RenderBackend::Vulkan) {
    // Drop any cached GL shaders tied to the current GL context before
    // destroying it. This ensures their glDeleteShader calls happen with
    // a valid context and prevents late deletions against a different or
    // nonexistent context.
    VLOG(1) << "Clearing GL shader cache before releasing GL context";
    Z3DShaderManager::instance().clear();

    // Drop GL context after transition to Vulkan to avoid accidental usage
    m_context.reset();
    VLOG(1) << "Released GL context after switching to Vulkan";
  }

  m_globalParas->camera.get().setBackend(backend);

  // After switching clip space conventions, recompute near/far to avoid
  // accidental clipping differences between backends.
  resetCameraClippingRange();

  m_progress = 0.0;
  VLOG(1) << "Backend switch state reset; requesting update";

  QCoreApplication::postEvent(this, new QEvent(QEvent::UpdateRequest), Qt::LowEventPriority);
  VLOG(1) << fmt::format("Backend switch to {} complete; update event posted", enumToStringOr(backend, "<unknown>"));
}

void Z3DRenderingEngine::pollVulkanCompletionsOnce()
{
  CHECK(QThread::currentThread() == this->thread()) << "pollVulkanCompletionsOnce must run on engine thread";

  if (!m_vkDevice || !m_globalParas || !m_compositor) {
    return;
  }
  const auto backend = static_cast<RenderBackend>(m_globalParas->renderBackend.associatedData());
  if (backend != RenderBackend::Vulkan) {
    return;
  }

  auto* backendImpl = m_compositor->rendererBase().backend();
  if (!backendImpl) {
    return;
  }

  // Pump completion callbacks without posting any deferred render events. This
  // is safe inside the tight progressive render loop and allows async readback
  // consumers (e.g. presentable RGBA8) to run as soon as fences signal.
  try {
    backendImpl->pollCompletionsAndPumpSafePoints();
  }
  catch (const ZCancellationException&) {
    VLOG(1) << "Vulkan completion poll cancelled (ZCancellationException)";
  }
  catch (const folly::OperationCancelled&) {
    VLOG(1) << "Vulkan completion poll cancelled (folly::OperationCancelled)";
  }
  catch (const std::exception& e) {
    LOG(ERROR) << "Vulkan completion poll failed: " << e.what();
    CHECK(false) << "Vulkan completion poll failed (exception).";
  }
  catch (...) {
    LOG(ERROR) << "Vulkan completion poll failed (unknown exception)";
    CHECK(false) << "Vulkan completion poll failed (unknown exception).";
  }
}

void Z3DRenderingEngine::maybeStartVulkanCompletionPolling()
{
  CHECK(QThread::currentThread() == this->thread()) << "maybeStartVulkanCompletionPolling must run on engine thread";

  if (!m_vkCompletionPollTimer || !m_vkDevice || !m_globalParas || !m_compositor) {
    return;
  }
  const auto backend = static_cast<RenderBackend>(m_globalParas->renderBackend.associatedData());
  if (backend != RenderBackend::Vulkan) {
    stopVulkanCompletionPolling();
    return;
  }

  auto* backendImpl = m_compositor->rendererBase().backend();
  if (!backendImpl) {
    stopVulkanCompletionPolling();
    return;
  }

  // Poll once immediately so frames that finish quickly are presented with
  // minimal latency, then arm a timer while submissions remain in flight.
  try {
    backendImpl->pollCompletionsAndPumpSafePoints();
  }
  catch (const ZCancellationException&) {
    VLOG(1) << "Vulkan completion polling cancelled (ZCancellationException)";
  }
  catch (const folly::OperationCancelled&) {
    VLOG(1) << "Vulkan completion polling cancelled (folly::OperationCancelled)";
  }
  catch (const std::exception& e) {
    LOG(ERROR) << "Vulkan completion polling failed: " << e.what();
    CHECK(false) << "Vulkan completion polling failed (exception).";
  }
  catch (...) {
    LOG(ERROR) << "Vulkan completion polling failed (unknown exception)";
    CHECK(false) << "Vulkan completion polling failed (unknown exception).";
  }
  maybeKickDeferredRenderAfterVulkanPoll();
  if (backendImpl->hasInFlightFrames()) {
    if (!m_vkCompletionPollTimer->isActive()) {
      m_vkCompletionPollTimer->start();
    }
  } else {
    stopVulkanCompletionPolling();
  }
}

void Z3DRenderingEngine::stopVulkanCompletionPolling()
{
  if (!m_vkCompletionPollTimer) {
    return;
  }

  // QTimer::stop() (QBasicTimer) must be called from the timer's owning thread.
  // In rare teardown/cancellation sequences we may attempt to stop polling from
  // a different thread, which causes:
  //   "QBasicTimer::stop: Failed. Possibly trying to stop from a different thread"
  QTimer* timer = m_vkCompletionPollTimer;
  auto stopIfActive = [timer]() {
    if (timer->isActive()) {
      timer->stop();
    }
  };

  if (QThread::currentThread() == timer->thread()) {
    stopIfActive();
    return;
  }

  QMetaObject::invokeMethod(timer, std::move(stopIfActive), Qt::QueuedConnection);
}

bool Z3DRenderingEngine::shouldDeferVulkanNetworkProcessing() const
{
  CHECK(QThread::currentThread() == this->thread()) << "shouldDeferVulkanNetworkProcessing must run on engine thread";

  if (!m_vkDevice || !m_globalParas || !m_compositor) {
    return false;
  }
  const auto backend = static_cast<RenderBackend>(m_globalParas->renderBackend.associatedData());
  if (backend != RenderBackend::Vulkan) {
    return false;
  }
  auto* backendImpl = m_compositor->rendererBase().backend();
  if (!backendImpl) {
    return false;
  }

  const uint32_t inFlight = backendImpl->inFlightCount();
  const uint32_t maxInFlight = backendImpl->maxFramesInFlight();
  if (maxInFlight == 0u) {
    // Backend does not expose an in-flight frame limit; do not apply Vulkan-style backpressure.
    return false;
  }
  // Defer starting CPU network processing if we'd have to block in beginFrame()
  // waiting for a frame slot fence. Allow pipelining up to maxFramesInFlight.
  return inFlight >= maxInFlight;
}

void Z3DRenderingEngine::deferRenderUntilVulkanIdle(QEvent::Type deferredType)
{
  CHECK(QThread::currentThread() == this->thread()) << "deferRenderUntilVulkanIdle must run on engine thread";

  if (!m_vkDeferredRenderEventType.has_value()) {
    m_vkDeferredRenderEventType = deferredType;
  } else if (deferredType == QEvent::UpdateRequest) {
    // Interactive updates always win over progressive refinement.
    m_vkDeferredRenderEventType = QEvent::UpdateRequest;
  } else if (*m_vkDeferredRenderEventType != QEvent::UpdateRequest) {
    m_vkDeferredRenderEventType = deferredType;
  }

  maybeStartVulkanCompletionPolling();
}

void Z3DRenderingEngine::maybeKickDeferredRenderAfterVulkanPoll()
{
  CHECK(QThread::currentThread() == this->thread())
    << "maybeKickDeferredRenderAfterVulkanPoll must run on engine thread";

  if (m_shuttingDown.load(std::memory_order_relaxed)) {
    return;
  }
  if (!m_vkDeferredRenderEventType.has_value() || !m_vkDevice) {
    return;
  }
  if (!m_globalParas || !m_compositor ||
      static_cast<RenderBackend>(m_globalParas->renderBackend.associatedData()) != RenderBackend::Vulkan) {
    return;
  }
  auto* backendImpl = m_compositor->rendererBase().backend();
  if (!backendImpl) {
    return;
  }

  const uint32_t inFlight = backendImpl->inFlightCount();
  const uint32_t maxInFlight = backendImpl->maxFramesInFlight();
  if (maxInFlight == 0u) {
    // Backend does not expose an in-flight frame limit; treat as unconstrained.
    // (This should not happen for Vulkan, but keep the engine backend-agnostic.)
  } else if (inFlight >= maxInFlight) {
    return;
  }

  const QEvent::Type type = *m_vkDeferredRenderEventType;
  m_vkDeferredRenderEventType.reset();
  QCoreApplication::postEvent(this, new QEvent(type), Qt::LowEventPriority);
}

} // namespace nim
