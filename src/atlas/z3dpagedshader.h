#pragma once

#include "z3dshaderprogram.h"
#include "zlog.h"
#include <QString>
#include <memory>
#include <string>
#include <utility>

namespace nim {

// Per-renderer OpenGL programs. Link each sampling method only on first use
// with the current header. Both hardware phase grids share a program.
class Z3DPagedShader
{
public:
  Z3DPagedShader(QString vertex, QString fragment, std::string header)
    : m_vertex(std::move(vertex))
    , m_fragment(std::move(fragment))
    , m_header(std::move(header))
  {}

  void setHeader(const std::string& header)
  {
    if (header != m_header) {
      m_header = header;
      m_hardware.reset();
      m_explicit.reset();
    }
  }

  [[nodiscard]] Z3DShaderProgram& bind(const glm::vec4& sampling)
  {
    const bool hardware = sampling.w > 0.f;
    auto& program = hardware ? m_hardware : m_explicit;
    if (!program) {
      auto variant = std::make_unique<Z3DShaderProgram>();
      variant->loadFromSourceFile(m_vertex,
                                  m_fragment,
                                  hardware ? m_header + "#define ATLAS_PAGED_HARDWARE\n" : m_header);
      VLOG(1) << "GL paged interpolation program: fragment=" << m_fragment.toStdString()
              << " method=" << (hardware ? "hardware" : "explicit");
      program = std::move(variant);
    }
    program->bind();
    if (hardware) {
      program->setUniform("image_address_to_normalized_texture_coord", sampling);
    }
    return *program;
  }

private:
  QString m_vertex;
  QString m_fragment;
  std::string m_header;
  std::unique_ptr<Z3DShaderProgram> m_hardware;
  std::unique_ptr<Z3DShaderProgram> m_explicit;
};

} // namespace nim
