#include "../version/version.h"
#include "zapplication.h"
#include "zbioformatsbridgeclient.h"
#include "zcpuinfo.h"
#include "zexception.h"
#include "zfolly.h"
#include "zimginit.h"
#include "zlog.h"
#include "zlogcache.h"
#include "zmainwindow.h"
#include "zservicemanager.h"
#include "zrpcservice.h"
#include "zsysteminfo.h"
#include "ztheme.h"
#include "zcommandlineflags.h"

#include "zrunexport3danimation.h"
#include "zrunexport3dscene.h"
#include "zrunpagedsamplingprobe.h"
#include "zrunneutucommand2.h"
#include "zrundumpanimation3dschema.h"
#include "zwindowsheader.h"

#include <QSurfaceFormat>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QMessageBox>
#include <QStringList>
#include <QTimer>
#include <QUrl>
#include <cstring>
#include <mutex>
#include <optional>
#include <string_view>

ABSL_FLAG(std::string, atlas_diagnostic_log, "", "Run a CLI diagnostic with a new log file and no saved flagfile");

ABSL_DECLARE_FLAG(bool, run_export_3d_animation);
ABSL_DECLARE_FLAG(bool, run_export_3d_scene);
ABSL_DECLARE_FLAG(bool, run_dump_animation3d_schema);
ABSL_DECLARE_FLAG(bool, atlas_run_paged_sampling_probe);
ABSL_DECLARE_FLAG(std::string, atlas_paged_sampling_report);
// Linux EGL headless switch for OpenGL context
#if defined(__linux__)
ABSL_DECLARE_FLAG(bool, __use_EGL);
#endif
#ifdef _WIN32
extern "C" {
// force NVidia Optimus to used dedicated graphics
__declspec(dllexport) unsigned long NvOptimusEnablement = 0x00000001;
}
#endif

using namespace nim;

#if !defined(ATLAS_SANITIZE_ADDRESS)
extern "C" {
const char* __asan_default_options()
{
  return "detect_leaks=0";
}
}
#else
extern "C" {
const char* __asan_default_options()
{
  return "detect_leaks=1:log_path=asan.log";
}
}
#endif

#if defined(Q_OS_MAC)
#include <mach-o/dyld.h>
#elif defined(Q_OS_LINUX)
#include <unistd.h>
#include <limits.h>
#endif

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

QString getExecutablePath()
{
#ifdef Q_OS_WIN
  wchar_t path[MAX_PATH] = {0};
  GetModuleFileNameW(NULL, path, MAX_PATH);
  return QString::fromWCharArray(path);
#elif defined(Q_OS_MAC)
  char path[1024];
  uint32_t size = sizeof(path);
  if (_NSGetExecutablePath(path, &size) == 0) {
    return QString::fromUtf8(path);
  }
  return {};
#elif defined(Q_OS_LINUX)
  char result[PATH_MAX];
  ssize_t count = readlink("/proc/self/exe", result, PATH_MAX);
  return QString::fromUtf8(result, (count > 0) ? count : 0);
#else
  return {};
#endif
}

namespace {

// Detect diagnostic runs before loading per-user flags. Changing HOME alone
// cannot redirect Qt's known folders on Windows.
bool hasExplicitArgument(int argc, char* argv[], std::string_view name)
{
  for (int i = 1; i < argc; ++i) {
    const std::string_view arg(argv[i]);
    if (arg == "--") {
      break;
    }
    if (arg.substr(0, arg.find('=')) == name) {
      return true;
    }
  }
  return false;
}

// An independent log for GUI-subsystem executables with no console. Use NewOnly
// so a mistyped path cannot truncate an existing file (including an input).
class DiagnosticLog final : public absl::LogSink
{
public:
  bool open(const QString& path)
  {
    m_file.setFileName(path);
    return m_file.open(QIODevice::WriteOnly | QIODevice::NewOnly);
  }

  void Send(const absl::LogEntry& entry) override
  {
    const auto line = entry.text_message_with_prefix_and_newline();
    std::scoped_lock lock(m_mutex);
    m_file.write(line.data(), qint64(line.size()));
    if (entry.log_severity() >= absl::LogSeverity::kWarning) {
      m_file.flush();
    }
  }

  void Flush() override
  {
    std::scoped_lock lock(m_mutex);
    m_file.flush();
  }

private:
  QFile m_file;
  std::mutex m_mutex;
};

QStringList explicitQpaPlatformArguments(int argc, char* argv[])
{
  QStringList arguments;
  for (int index = 1; index + 1 < argc; ++index) {
    if (std::strcmp(argv[index], "-platform") == 0) {
      arguments << QString::fromLocal8Bit(argv[index]) << QString::fromLocal8Bit(argv[index + 1]);
      ++index;
    }
  }
  return arguments;
}

} // namespace

int main(int argc, char* argv[])
{
  // QGuiApplication removes recognized Qt options from argv. Retain an
  // explicit QPA choice so animation subprocesses can receive the same option.
  const QStringList childQpaPlatformArguments = explicitQpaPlatformArguments(argc, argv);

#ifdef _WIN32
  // Keep redirected CLI diagnostics available to the calling process.
  const auto redirected = [](DWORD handle) {
    const auto type = GetFileType(GetStdHandle(handle));
    return type == FILE_TYPE_PIPE || type == FILE_TYPE_DISK;
  };
  const bool redirectOut = redirected(STD_OUTPUT_HANDLE);
  const bool redirectErr = redirected(STD_ERROR_HANDLE);
  if ((!redirectOut || !redirectErr) && AttachConsole(ATTACH_PARENT_PROCESS)) {
    if (!redirectOut) {
      std::ignore = freopen("CONOUT$", "w", stdout);
    }
    if (!redirectErr) {
      std::ignore = freopen("CONOUT$", "w", stderr);
    }
  }
#endif

#ifndef Q_OS_MAC
  // Construct the Vulkan layers path
  // VLOG(1) << getExecutablePath();
#ifdef Q_OS_WIN
  QString vulkanLayerPath = QDir(QFileInfo(getExecutablePath()).absolutePath()).filePath("vulkan");
#elif defined(Q_OS_LINUX)
  QString vulkanLayerPath =
    QDir(QFileInfo(getExecutablePath()).absolutePath()).filePath("Resources/vulkan/explicit_layer.d");
#endif
  // Set the environment variable
  qputenv("VK_ADD_LAYER_PATH", vulkanLayerPath.toUtf8());
  qputenv("VK_LAYER_PATH", vulkanLayerPath.toUtf8()); // should remove in later version
#else
  qputenv("VK_LOADER_DRIVERS_SELECT", QByteArrayLiteral("*MoltenVK*"));
#endif

  QCoreApplication::setOrganizationName("fenglab");
  QCoreApplication::setApplicationName("Atlas");

  if (argc > 1 && strcmp(argv[1], "--command") == 0) {
    ZLogInit::instance(argv[0]);

    LOG(INFO) << "Version: " << GIT_VERSION;

    // CLI mode: prefer a Core-only application to allow headless execution on servers/CI.
    // (QApplication requires a platform plugin and can abort in environments without a GUI.)
    QCoreApplication app(argc, argv);

    ZImgInit::instance(ZSystemInfo::resourcesDirPath(),
                       ZCpuInfo::instance().isX86_64 ? ZSystemInfo::jreDirPath() : ZSystemInfo::jreArmDirPath(),
                       ZSystemInfo::jarsDirPath(),
                       true);
    auto shutdownImgRuntime = folly::makeGuard([]() {
      ZImgInit::shutdown();
    });

    // neuTube CLI runner (modernized, src/img).
    return ZRunNeuTuCommand2().run(argc, argv, ZSystemInfo::jsonDirPath());
  }

  QSurfaceFormat format;
#if defined(__APPLE__) && defined(ATLAS_USE_CORE_PROFILE)
  format.setVersion(3, 3);
  format.setProfile(QSurfaceFormat::CoreProfile);
#endif
  // format.setStereo(true);
  QSurfaceFormat::setDefaultFormat(format);

  QCoreApplication::setAttribute(Qt::AA_DontCreateNativeWidgetSiblings, true);
#ifdef Q_OS_LINUX
  QCoreApplication::setAttribute(Qt::AA_DontUseNativeMenuBar, true); // do not use linux global menu bar
#endif
#ifdef Q_OS_MACOS
  QCoreApplication::setAttribute(Qt::AA_DontShowIconsInMenus, true);
#endif
#if (QT_VERSION < QT_VERSION_CHECK(6, 0, 0))
  QCoreApplication::setAttribute(Qt::AA_UseHighDpiPixmaps, true);
  QCoreApplication::setAttribute(Qt::AA_EnableHighDpiScaling, true);
#endif
  QCoreApplication::setAttribute(Qt::AA_UseDesktopOpenGL, true);
  QCoreApplication::setAttribute(Qt::AA_ShareOpenGLContexts, true);
  QCoreApplication::setAttribute(Qt::AA_UseStyleSheetPropagationInWidgetStyles, true);
  QCoreApplication::setAttribute(Qt::AA_CompressHighFrequencyEvents, true);

  ZApplication app(argc, argv);

  const bool requestedLog = hasExplicitArgument(argc, argv, "--atlas_diagnostic_log");
  const bool requestedProbe = hasExplicitArgument(argc, argv, "--atlas_run_paged_sampling_probe");
  const bool requestedReport = hasExplicitArgument(argc, argv, "--atlas_paged_sampling_report");
  const bool isolated = requestedLog || requestedProbe || requestedReport;
  std::string defaultFlagfilePath;
  if (QString setting_filename = "user_settings_flagfile.txt";
      !isolated && ZSystemInfo::configDir().exists(setting_filename)) {
    defaultFlagfilePath = QFile::encodeName(ZSystemInfo::configDir().absoluteFilePath(setting_filename)).constData();
  }
  std::string usage("Atlas is a brain mapping platform.  Usage:\n");
  usage += std::string(argv[0]) + "";
  setCommandLineUsageMessage(usage);
  parseCommandLine(argc, argv, defaultFlagfilePath);

  const bool exporting = absl::GetFlag(FLAGS_run_export_3d_animation) || absl::GetFlag(FLAGS_run_export_3d_scene);
  const bool probe = absl::GetFlag(FLAGS_atlas_run_paged_sampling_probe);
  const bool dumpSchema = absl::GetFlag(FLAGS_run_dump_animation3d_schema);
  const bool isGUIMode = !(exporting || dumpSchema || probe);

  // Keep repeated test launches from rotating a user's regular Atlas logs.
  QString logPrefix;
  if (!isolated) {
    logPrefix = ZSystemInfo::logDir().filePath("atlas");
    ZSystemInfo::removeOldLogs();
  }
  ZLogInit::instance(argv[0], logPrefix);
  // Only an explicit invocation may create diagnostic files. Never start a
  // probe from a saved setting or allow it to share the exporter's context.
  if (probe && (!requestedProbe || exporting || dumpSchema)) {
    LOG(ERROR) << "Run --atlas_run_paged_sampling_probe explicitly and separately from other commands";
    return 1;
  }
  if (!probe && (requestedReport || !absl::GetFlag(FLAGS_atlas_paged_sampling_report).empty())) {
    LOG(ERROR) << "--atlas_paged_sampling_report requires --atlas_run_paged_sampling_probe";
    return 1;
  }
  std::optional<DiagnosticLog> diagnosticLog;
  const auto logPath = absl::GetFlag(FLAGS_atlas_diagnostic_log);
  if (requestedLog || !logPath.empty()) {
    if (!requestedLog || isGUIMode || logPath.empty() ||
        !diagnosticLog.emplace().open(QString::fromStdString(logPath))) {
      LOG(ERROR) << "--atlas_diagnostic_log requires a CLI command and a new writable file";
      return 1;
    }
    addLogSink(&*diagnosticLog);
  }
  auto removeDiagnosticLog = folly::makeGuard([&]() {
    if (diagnosticLog) {
      removeLogSink(&*diagnosticLog);
      diagnosticLog->Flush();
    }
  });
  bool guiLogCacheSinkAdded = false;
  auto removeGuiLogCacheSink = folly::makeGuard([&guiLogCacheSinkAdded]() {
    if (guiLogCacheSinkAdded) {
      removeLogSink(&ZLogCache::instance());
    }
  });
  if (isGUIMode) {
    addLogSink(&ZLogCache::instance());
    guiLogCacheSinkAdded = true;
  }

  try {
    LOG(INFO) << "Version: " << GIT_VERSION;
    if (diagnosticLog) {
      LOG(INFO) << "log location: " << logPath;
    } else if (!isolated) {
      LOG(INFO) << "log location: " << ZSystemInfo::logDir().absolutePath();
    }

    ZSystemInfo::instance().logOSInfo();
#ifdef _WIN32
    logActiveCodePage();
#endif
    LOG(INFO) << "ASAN_OPTIONS: " << __asan_default_options();

    if (!defaultFlagfilePath.empty()) {
      LOG(INFO) << "user setting file loaded: " << defaultFlagfilePath;
    } else {
      LOG(INFO) << "no user setting file";
    }
    logIgnoredCommandLineFlags();
    LOG(INFO) << "current settings: \n" << commandLineFlagsToString();

    if (probe) {
      return runPagedSamplingProbe(GIT_VERSION);
    }

    ZImgInit::instance(ZSystemInfo::resourcesDirPath(),
                       ZCpuInfo::instance().isX86_64 ? ZSystemInfo::jreDirPath() : ZSystemInfo::jreArmDirPath(),
                       ZSystemInfo::jarsDirPath(),
                       true);
    auto shutdownImgRuntime = folly::makeGuard([]() {
      ZImgInit::shutdown();
    });

    if (!isGUIMode) {
      // Offline jobs can load temporary volumes and SWCs. Keep the desktop's
      // recent files and file dialog locations independent of these inputs.
      ZSystemInfo::instance().disableFileHistory();
      // start non-GUI version...
      LOG(INFO) << "console mode";
      if (absl::GetFlag(FLAGS_run_export_3d_animation)) {
        ZRunExport3DAnimation rea;
        return rea.run(childQpaPlatformArguments);
      } else if (absl::GetFlag(FLAGS_run_export_3d_scene)) {
        ZRunExport3DScene res;
        return res.run();
      } else if (absl::GetFlag(FLAGS_run_dump_animation3d_schema)) {
        nim::ZRunDumpAnimation3DSchema dumper;
        return dumper.run();
      }
    } else {
      // start GUI version...
      LOG(INFO) << "GUI mode";
      // Start RPC service manager only in GUI mode. Avoid spawning RPC threads
      // for console utilities (export/schema dump) to ensure deterministic
      // teardown without cross-thread shutdown requirements.
      ZServiceManager sm(GIT_VERSION);
      ZTheme::instance();

      // ZMainWindow has Qt::WA_DeleteOnClose attribute
      auto mainWin = new ZMainWindow(GIT_VERSION);
      sm.setMainWindow(mainWin);
      QObject::connect(&app, &ZApplication::fileOpenRequest, mainWin, &ZMainWindow::loadUrls);
      mainWin->show();

      // Warmup is only an optimization; app shutdown should cancel it instead of letting it finish after close.
      QObject::connect(&app, &QCoreApplication::aboutToQuit, &app, []() {
        ZBioFormatsBridgeClient::requestShutdown();
      });

      QTimer::singleShot(0, mainWin, []() {
        getAtlasBackgroundExecutor()->add([]() {
          ZBioFormatsBridgeClient::warmUpInstanceBestEffort();
        });
      });

      // Support launching Atlas with a scene file (or directory of files) as a positional argument.
      // Example:
      //   Atlas /path/to/example.scene --atlas_default_render_backend=vulkan
      //
      // We intentionally ignore any args that look like flags ("-" / "--") and only attempt to load
      // paths that exist locally.
      QList<QUrl> startupUrls;
      const QStringList args = QCoreApplication::arguments();
      for (int i = 1; i < args.size(); ++i) {
        const QString& arg = args[i];
        if (arg.startsWith(u'-')) {
          continue;
        }
        QFileInfo pathInfo(arg);
        if (!pathInfo.exists()) {
          continue;
        }
        startupUrls.append(QUrl::fromLocalFile(pathInfo.absoluteFilePath()));
      }
      if (!startupUrls.isEmpty()) {
        // Defer until the event loop starts so any deferred initialization signals/events work normally.
        QTimer::singleShot(0, mainWin, [mainWin, startupUrls]() {
          LOG(INFO) << "Loading startup URLs: " << startupUrls.size();
          mainWin->loadUrls(startupUrls);
        });
      }

      return app.exec();
    }
  }
  catch (const ZException& e) {
    if (isGUIMode) {
      QMessageBox::critical(nullptr, QCoreApplication::applicationName(), e.what());
    }
    LOG(ERROR) << "exit with " << typeid(e).name() << ": " << e.what();
    return 1;
  }
  catch (const std::exception& e) {
    LOG(FATAL) << "exit with " << typeid(e).name() << ": " << e.what();
  }
  catch (...) {
    LOG(FATAL) << "exit with unknown exception";
  }
}
