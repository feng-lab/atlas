#pragma once

#include <compare>
#include <memory>

class QOpenGLContext;
class QOffscreenSurface;

namespace nim {

using ProcAddress = void (*)();

class Z3DContext
{
public:
  explicit Z3DContext(QOffscreenSurface& offscreenSurface, QOpenGLContext* sharedContext = nullptr);

  // note: Linux only
  Z3DContext();

  ~Z3DContext();

  // glbinding can retain the resolver beyond the lifetime of any one context.
  static ProcAddress getProcAddress(/*nullable*/ const char* name);

  bool makeCurrent() const;

private:
  std::unique_ptr<QOpenGLContext> m_context;
  QOffscreenSurface* m_offscreenSurface = nullptr;
#if defined(__linux__)
  void* m_eglContext = nullptr;
  void* m_eglDisplay = nullptr;
#endif
};

class Z3DContextGroup
{
public:
  Z3DContextGroup();

  Z3DContextGroup(const Z3DContextGroup&) = default;

  Z3DContextGroup& operator=(const Z3DContextGroup&) = default;

  auto operator<=>(const Z3DContextGroup& rhs) const = default;

private:
  void* m_contextGroup = nullptr;
};

} // namespace nim
