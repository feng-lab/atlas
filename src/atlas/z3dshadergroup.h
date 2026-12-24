#pragma once

#include "z3drendererbase.h"
#include "z3dshaderprogram.h"
#include <map>
#include <memory>

namespace nim {

class Z3DShaderGroup
{
public:
  explicit Z3DShaderGroup(Z3DRendererBase& rendererBase);

  void init(const QStringList& shaderFiles,
            const std::string& header,
            const std::string& geomHeader = "",
            const QStringList& normalShaderFiles = QStringList());

  void bind();

  void release();

  Z3DShaderProgram& get();

  void setHeader(const std::string& header, const std::string& geomHeader = "");

private:
  [[nodiscard]] QStringList shaderFiles(ShaderHookType hook) const;

  QStringList m_shaderFiles;
  std::string m_header;
  std::string m_geomHeader;
  Z3DRendererBase& m_base;
  QStringList m_normalShaderFiles;
  std::map<ShaderHookType, std::unique_ptr<Z3DShaderProgram>> m_shaders;
};

} // namespace nim
