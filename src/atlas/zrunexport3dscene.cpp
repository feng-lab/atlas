#include "zrunexport3dscene.h"

#include "z2danimationdoc.h"
#include "z3drenderingengine.h"
#include "z3danimationdoc.h"
#include "zcpuinfo.h"
#include "zdoc.h"
#include "zjson.h"
#include "zscenejsonio.h"
#include "zlog.h"
#include "zstringutils.h"
#include "zview.h"

#include "zcommandlineflags.h"

#include <folly/ScopeGuard.h>

#include <QDir>
#include <QFile>
#include <QFileInfo>

#include <cstdint>
#include <limits>
#include <string>
#include <utility>
#include <vector>

ABSL_FLAG(bool, run_export_3d_scene, false, "Enable exporting a 3D scene screenshot via command line");

ABSL_DECLARE_FLAG(std::vector<std::string>, atlas_vk_multi_device_tile_worker_indices);
ABSL_DECLARE_FLAG(std::string, filename);
ABSL_DECLARE_FLAG(std::string, output_filename);
ABSL_DECLARE_FLAG(int32_t, output_width);
ABSL_DECLARE_FLAG(int32_t, output_height);
ABSL_DECLARE_FLAG(bool, overwrite);
ABSL_DECLARE_FLAG(uint64_t, limit_memory_usage_in_gb_to);
ABSL_DECLARE_FLAG(int32_t, maximum_output_width);
ABSL_DECLARE_FLAG(int32_t, maximum_output_height);
ABSL_DECLARE_FLAG(int32_t, output_tile_size);
ABSL_DECLARE_FLAG(int32_t, output_tile_border);
ABSL_DECLARE_FLAG(std::vector<std::string>, use_gpu_devices);
ABSL_DECLARE_FLAG(uint32_t, use_gpu_device);
ABSL_DECLARE_FLAG(nim::RenderBackend, atlas_default_render_backend);
ABSL_DECLARE_FLAG(int32_t, atlas_vk_device_index);

#if defined(__linux__)
ABSL_DECLARE_FLAG(bool, __use_EGL);
#endif

namespace nim {

namespace {

constexpr uint64_t kBytesPerGiB = 1024u * 1024u * 1024u;

bool prepareOutputFile(const QString& outputFilename, bool overwriteExisting, QString& error)
{
  const QString trimmed = outputFilename.trimmed();
  if (trimmed.isEmpty()) {
    error = "output file name is empty";
    return false;
  }

  QFileInfo outputInfo(trimmed);
  QDir outputDir(outputInfo.absolutePath());
  if (!outputDir.exists() && !outputDir.mkpath(".")) {
    error = QString("Can not create folder %1").arg(outputDir.absolutePath());
    return false;
  }

  if (!overwriteExisting && outputInfo.exists()) {
    error = QString("File %1 already exists").arg(outputInfo.absoluteFilePath());
    return false;
  }

  return true;
}

bool configureSingleGpuFromFlags(QString& error)
{
  const std::vector<std::string> gpuDevices = absl::GetFlag(FLAGS_use_gpu_devices);
  if (gpuDevices.empty()) {
    return true;
  }

#if defined(__linux__)
  if (gpuDevices.size() != 1) {
    error = "Scene export supports exactly one GPU device id in --use_gpu_devices";
    return false;
  }

  uint32_t gpuId = 0;
  if (!stringToValueNoThrow(gpuDevices.front(), gpuId)) {
    error = QString("invalid gpu device %1").arg(QString::fromStdString(gpuDevices.front()));
    return false;
  }

  if (absl::GetFlag(FLAGS_atlas_default_render_backend) == RenderBackend::Vulkan) {
    if (gpuId > static_cast<uint32_t>(std::numeric_limits<int32_t>::max())) {
      error = QString("Vulkan device index %1 exceeds the supported command-line range").arg(gpuId);
      return false;
    }
    absl::SetFlag(&FLAGS_atlas_vk_device_index, static_cast<int32_t>(gpuId));
  } else {
    absl::SetFlag(&FLAGS_use_gpu_device, gpuId);
    absl::SetFlag(&FLAGS___use_EGL, true);
  }
  return true;
#else
  error = "Flag --use_gpu_devices is Linux only";
  return false;
#endif
}

std::pair<int, int> resolveSceneTileSettings()
{
  if (!wasCommandLineFlagSpecified("output_tile_size") && !wasCommandLineFlagSpecified("output_tile_border")) {
    return {0, 0};
  }
  return {absl::GetFlag(FLAGS_output_tile_size), absl::GetFlag(FLAGS_output_tile_border)};
}

bool loadSceneForExport(const QString& filename, ZDoc& doc, ZView& view, Z3DRenderingEngine& engine, QString& error)
{
  auto loadObj = loadJsonObject(filename);
  if (!loadObj.contains("Scene") || !loadObj.at("Scene").is_object()) {
    error = "File is not scene format";
    return false;
  }

  const auto& sceneObj = loadObj.at("Scene").as_object();
  if (!sceneObj.contains("Doc") || !sceneObj.at("Doc").is_object()) {
    error = "Scene payload is missing the Doc object";
    return false;
  }

  QDir::setCurrent(QFileInfo(filename).absolutePath());

  std::map<size_t, size_t> idmap = doc.read(sceneObj.at("Doc").as_object(), error);
  if (idmap.empty()) {
    LOG(WARNING) << "Scene " << filename << " contains zero objects";
  }

  auto views = ZSceneJsonIO::readViews(sceneObj, idmap, view, error);
  if (!engine.applyScene3D(std::move(views))) {
    error = "Failed to apply 3D scene settings";
    return false;
  }
  LOG(INFO) << "Finish loading scene";
  return true;
}

} // namespace

int ZRunExport3DScene::run()
{
  LOG(INFO) << "Export 3D Scene Start";
  auto guard = folly::makeGuard([]() {
    LOG(INFO) << "Export 3D Scene End";
  });

  m_hasError = false;

  const uint64_t configuredMemoryLimitGiB = absl::GetFlag(FLAGS_limit_memory_usage_in_gb_to);
  if (configuredMemoryLimitGiB > std::numeric_limits<uint64_t>::max() / kBytesPerGiB) {
    LOG(ERROR) << "memory limit is too large";
    return 1;
  }
  if (configuredMemoryLimitGiB > 0u) {
    ZCpuInfo::instance().setMemoryLimitInBytes(configuredMemoryLimitGiB * kBytesPerGiB);
  }

  const QString filename = QString::fromStdString(absl::GetFlag(FLAGS_filename)).trimmed();
  if (!QFile::exists(filename)) {
    LOG(ERROR) << fmt::format("input file ({}) does not exist", absl::GetFlag(FLAGS_filename));
    return 1;
  }

  const QString outputFilename = QString::fromStdString(absl::GetFlag(FLAGS_output_filename)).trimmed();
  QString errorMsg;
  if (!prepareOutputFile(outputFilename, absl::GetFlag(FLAGS_overwrite), errorMsg)) {
    LOG(ERROR) << errorMsg;
    return 1;
  }

  if (absl::GetFlag(FLAGS_output_width) <= 0 || absl::GetFlag(FLAGS_output_height) <= 0) {
    LOG(ERROR) << fmt::format("Invalid width {} or height {}",
                              absl::GetFlag(FLAGS_output_width),
                              absl::GetFlag(FLAGS_output_height));
    return 1;
  }
  if (absl::GetFlag(FLAGS_output_width) > absl::GetFlag(FLAGS_maximum_output_width) ||
      absl::GetFlag(FLAGS_output_height) > absl::GetFlag(FLAGS_maximum_output_height)) {
    LOG(ERROR) << fmt::format("Does not support output size larger than {} x {}",
                              absl::GetFlag(FLAGS_maximum_output_width),
                              absl::GetFlag(FLAGS_maximum_output_height));
    return 1;
  }

  if (!configureSingleGpuFromFlags(errorMsg)) {
    LOG(ERROR) << errorMsg;
    return 1;
  }

#if defined(__linux__)
  if (absl::GetFlag(FLAGS_use_gpu_devices).empty()) {
    absl::SetFlag(&FLAGS___use_EGL, true);
  }
#endif

  ZDoc doc;
  ZView view(doc);
  doc.animation2DDoc().bindView(&view);

  Z3DRenderingEngine engine(doc);
  m_engine = &engine;
  auto resetEngineGuard = folly::makeGuard([this]() {
    m_engine = nullptr;
  });
  connect(&engine, &Z3DRenderingEngine::renderingError, this, &ZRunExport3DScene::logError);
  const auto workerIndices = absl::GetFlag(FLAGS_atlas_vk_multi_device_tile_worker_indices);
  using Fallback = Z3DRenderingEngine::BackendFallback;
  engine.init(!workerIndices.empty() || absl::GetFlag(FLAGS_atlas_vk_device_index) >= 0 ? Fallback::Forbid
                                                                                        : Fallback::Allow);
  doc.animation3DDoc().bindView(&engine);

  if (!loadSceneForExport(filename, doc, view, engine, errorMsg)) {
    LOG(ERROR) << "load scene file error: " << errorMsg;
    return 1;
  }
  if (!errorMsg.isEmpty()) {
    LOG(ERROR) << "load scene file error: " << errorMsg;
    return 1;
  }

  doc.hideAnimation3DView();
  doc.deselectAllObjs();
  if (m_hasError) {
    return 1;
  }

  const auto [tileSize, tileBorder] = resolveSceneTileSettings();
  if (!engine.configureVulkanTileWorkersFromPreferenceIndices(workerIndices, errorMsg)) {
    LOG(ERROR) << errorMsg;
    return 1;
  }
  const bool saved = engine.takeFixedSizeScreenShot(outputFilename,
                                                    absl::GetFlag(FLAGS_output_width),
                                                    absl::GetFlag(FLAGS_output_height),
                                                    Z3DScreenShotType::MonoView,
                                                    tileSize,
                                                    tileBorder);
  if (m_hasError) {
    return 1;
  }
  if (!saved || !QFileInfo(outputFilename).isFile()) {
    LOG(ERROR) << "scene export did not produce an output image";
    return 1;
  }

  return 0;
}

void ZRunExport3DScene::logError(const QString& err)
{
  LOG(ERROR) << err;
  m_hasError = true;
  if (m_engine != nullptr) {
    m_engine->cancelCapture();
    m_engine->cancelLongRendering();
  }
}

} // namespace nim
