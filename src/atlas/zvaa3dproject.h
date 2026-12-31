#pragma once

#include <QStringList>

namespace nim {

// Vaa3D uses .ano as a text linker. Open it explicitly because Bio-Formats
// also uses that suffix for an unrelated image format.
struct ZVaa3DProject
{
  QStringList images;
  QStringList swcs;
  QStringList errors;
  QStringList relinked;

  [[nodiscard]] static ZVaa3DProject read(const QString& path);
};

} // namespace nim
