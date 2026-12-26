#include "z3dpagedprobe.h"

#include "z3dcontext.h"
#include "z3dgpuinfo.h"
#include "z3dpagedshader.h"
#include "z3drendertarget.h"
#include "z3dshadermanager.h"
#include "z3dtexture.h"
#include "z3dvertexarrayobject.h"
#include "zcommandlineflags.h"
#include "zexception.h"
#include "zstringutils.h"

#include <glbinding/glbinding.h>
#include <QOffscreenSurface>
#include <QSurfaceFormat>
#include <optional>
#include <thread>

#if defined(__linux__)
ABSL_DECLARE_FLAG(bool, __use_EGL);
ABSL_DECLARE_FLAG(uint32_t, use_gpu_device);
ABSL_DECLARE_FLAG(std::vector<std::string>, use_gpu_devices);
#endif

namespace nim {

struct Z3DPagedProbe::Impl
{
  const std::thread::id owner = std::this_thread::get_id();
#if !defined(__linux__)
  QOffscreenSurface surface;
#endif
  std::unique_ptr<Z3DContext> context;
  std::optional<Z3DPagedShader> programs;

  Impl()
  {
#if defined(__linux__)
    // Match single-device headless scene export, including surfaceless EGL.
    const auto devices = absl::GetFlag(FLAGS_use_gpu_devices);
    if (!devices.empty()) {
      uint32_t index = 0;
      if (devices.size() != 1 || !stringToValueNoThrow(devices.front(), index)) {
        throw ZException("OpenGL sampling probe requires a single EGL device index");
      }
      absl::SetFlag(&FLAGS_use_gpu_device, index);
    }
    absl::SetFlag(&FLAGS___use_EGL, true);
    context = std::make_unique<Z3DContext>();
#else
    surface.setFormat(QSurfaceFormat::defaultFormat());
    surface.create();
    if (!surface.isValid()) {
      throw ZException("Cannot create the OpenGL sampling probe offscreen surface");
    }
    context = std::make_unique<Z3DContext>(surface);
#endif
    if (!context->makeCurrent()) {
      throw ZException("Cannot make the OpenGL sampling probe context current");
    }
    glbinding::initialize(Z3DContext::getProcAddress);
    glbinding::useContext(0);
  }

  ~Impl()
  {
    CHECK(owner == std::this_thread::get_id());
    context->makeCurrent();
    programs.reset();
    Z3DShaderManager::instance().clear();
    glbinding::releaseContext(0);
  }
};

Z3DPagedProbe::Z3DPagedProbe()
  : m_impl(std::make_unique<Impl>())
{
  if (!glGetString(GL_VERSION)) {
    throw ZException("No current OpenGL context for the sampling probe");
  }
  auto& gpu = Z3DGpuInfo::instance();
  gpu.initializeFromOpenGL();
  if (!gpu.isSupported()) {
    throw ZException(gpu.notSupportedReason().toStdString());
  }
  // Some core profiles reject the legacy GL_EXTENSIONS capability query.
  // Keep setup diagnostics separate from the probe's own GL errors.
  if (const auto error = glGetError(); error != GL_NO_ERROR) {
    LOG(WARNING) << "OpenGL capability query error " << enumOrUnderlying(error, 16);
  }
  glDisable(GL_DITHER);
  // Match the renderer's GLSL version, including its precise qualifier on 4.x.
  std::string version = fmt::format("{}{}", gpu.glslMajorVersion(), gpu.glslMinorVersion());
  if (version.size() < 3) {
    version.push_back('0');
  }
  m_impl->programs.emplace(QStringLiteral("paged_probe.vert"),
                           QStringLiteral("paged_probe.frag"),
                           "#version " + version + "\n");
}

Z3DPagedProbe::~Z3DPagedProbe() = default;

QJsonObject Z3DPagedProbe::deviceInfo() const
{
  CHECK(m_impl->owner == std::this_thread::get_id());
  const auto& gpu = Z3DGpuInfo::instance();
  return {
    {QStringLiteral("name"),          gpu.glRendererString()},
    {QStringLiteral("vendor"),        gpu.glVendorString()  },
    {QStringLiteral("driverVersion"), gpu.glVersionString() }
  };
}

std::vector<glm::vec2> Z3DPagedProbe::sample(glm::uvec3 extent,
                                             std::span<const uint8_t> texels,
                                             std::span<const glm::vec4> inputs,
                                             float steps)
{
  CHECK(m_impl->owner == std::this_thread::get_id());
  CHECK(glm::all(glm::greaterThan(extent, glm::uvec3(0u))));
  CHECK(!inputs.empty() && inputs.size() % 2 == 0);
  CHECK(steps == 0.f || steps == 256.f || steps == 8192.f);
  static_assert(sizeof(glm::vec4) == 16 && sizeof(glm::vec2) == 8);
  constexpr uint32_t width = 256;
  const size_t count = inputs.size() / 2;
  const size_t rows = (count + width - 1) / width;
  const auto& gpu = Z3DGpuInfo::instance();
  if (glm::any(glm::greaterThan(extent, glm::uvec3(gpu.max3DTextureSize()))) || 2 * width > gpu.maxTextureSize() ||
      rows > gpu.maxTextureSize()) {
    throw ZException("OpenGL sampling probe exceeds the selected device's texture limits");
  }
  CHECK_EQ(texels.size(), size_t(extent.x) * extent.y * extent.z);
  const uint32_t height = static_cast<uint32_t>(rows);
  // A partial row still executes all fragments. Repeat a known valid pair.
  std::vector<glm::vec4> padded(inputs.begin(), inputs.end());
  while (padded.size() < 2 * width * rows) {
    padded.push_back(inputs[0]);
    padded.push_back(inputs[1]);
  }
  Z3DTexture cache(GL_TEXTURE_3D,
                   GLint(GL_R8),
                   extent,
                   GL_RED,
                   GL_UNSIGNED_BYTE,
                   texels.data(),
                   GLint(GL_LINEAR),
                   GLint(GL_LINEAR),
                   GLint(GL_CLAMP_TO_BORDER));
  cache.setBorderColor(glm::vec4(0.f));
  Z3DTexture positions(GL_TEXTURE_2D,
                       GLint(GL_RGBA32F),
                       glm::uvec3(2 * width, height, 1),
                       GL_RGBA,
                       GL_FLOAT,
                       padded.data(),
                       GLint(GL_NEAREST),
                       GLint(GL_NEAREST));

  // Negative values identify unwritten lanes, outside the normalized R8 range.
  std::vector<glm::vec2> result(width * rows, glm::vec2(-1.f));
  Z3DTexture output(GL_TEXTURE_2D,
                    GLint(GL_RG32F),
                    glm::uvec3(width, height, 1),
                    GL_RG,
                    GL_FLOAT,
                    result.data(),
                    GLint(GL_NEAREST),
                    GLint(GL_NEAREST));
  Z3DRenderTarget target(glm::uvec2(width, height));
  target.attachTextureToFBO(&output, GL_COLOR_ATTACHMENT0, false);
  if (!target.isFBOComplete()) {
    throw ZException("OpenGL sampling probe requires an RG32F framebuffer");
  }
  Z3DVertexArrayObject vao;
  auto& shader = m_impl->programs->bind(glm::vec4(1.f / glm::vec3(extent), steps));
  shader.bindTexture("image_cache", &cache);
  shader.bindTexture("positions", &positions);
  target.bind();
  vao.bind();
  glDrawArrays(GL_TRIANGLES, 0, 3);
  vao.release();
  shader.release();
  glReadPixels(0, 0, width, height, GL_RG, GL_FLOAT, result.data());
  target.release();
  if (const auto error = glGetError(); error != GL_NO_ERROR) {
    throw ZException(fmt::format("OpenGL sampling probe failed with error {}", enumOrUnderlying(error, 16)));
  }
  result.resize(count);
  return result;
}

} // namespace nim
