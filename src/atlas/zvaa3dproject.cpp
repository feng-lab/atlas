#include "zvaa3dproject.h"

#include "zimg.h"
#include "zswc.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QMap>
#include <QObject>
#include <QSet>
#include <QTextStream>

namespace nim {

ZVaa3DProject ZVaa3DProject::read(const QString& path)
{
  ZVaa3DProject project;
  QFile file(path);
  if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) {
    project.errors << file.errorString();
    return project;
  }

  const QDir directory = QFileInfo(path).absoluteDir();
  QTextStream input(&file);
  QMap<QString, QSet<QString>> replacements;
  QSet<QString> directLinks;
  for (qsizetype lineNumber = 1; !input.atEnd(); ++lineNumber) {
    const QString line = input.readLine().trimmed();
    if (line.isEmpty() || line.startsWith('#')) {
      continue;
    }
    const auto report = [&](const QString& message) {
      project.errors << QObject::tr("Line %1 — %2").arg(lineNumber).arg(message);
    };
    const auto split = line.indexOf('=');
    if (split <= 0 || line.contains(QChar::Null)) {
      report(QObject::tr("Expected a Vaa3D entry of the form KEY=path."));
      continue;
    }
    const QString key = line.left(split).trimmed().toUpper();
    const bool swc = key == "SWCFILE";
    if (!swc && key != "GRAYIMG" && key != "RAWIMG") {
      report(QObject::tr("Unsupported Vaa3D entry %1.").arg(key));
      continue;
    }

    // Accept projects copied from a different host, including Windows paths.
    const QString reference = line.mid(split + 1).trimmed().replace('\\', '/');
    if (reference.isEmpty() || reference.contains("://")) {
      report(QObject::tr("Expected a local path for %1.").arg(key));
      continue;
    }
    const bool drivePath = reference.size() >= 3 && reference[0].isLetter() && reference.mid(1, 2) == ":/";
    const bool absolute = drivePath || reference.startsWith('/');
    QFileInfo target(absolute ? reference : directory.filePath(reference));
    // A drive letter is relative on Unix. Never look for it under the process CWD.
    const bool relocate = absolute && (!target.isAbsolute() || !target.exists());
    if (relocate) {
      target = QFileInfo(directory, target.fileName());
    }
    if (!target.isFile() || !target.isReadable()) {
      report(QObject::tr("Missing or unreadable file for %1 — %2").arg(key, reference));
      continue;
    }
    const QString resolved = target.canonicalFilePath();
    if (swc ? !ZSwc::canReadFile(resolved) : !ZImg::fileExtensionReadSupported(resolved)) {
      report(QObject::tr("Unsupported file for %1 — %2").arg(key, reference));
      continue;
    }

    if (relocate) {
      replacements[resolved].insert(reference);
    } else {
      directLinks.insert(resolved);
    }
    auto& files = swc ? project.swcs : project.images;
    if (!files.contains(resolved)) {
      files << resolved;
    }
  }

  // Two distinct missing paths cannot both be identified by one basename.
  // Check after reading every line so an explicit link always takes precedence.
  for (const auto& [target, sources] : replacements.asKeyValueRange()) {
    if (sources.size() > 1) {
      project.errors << QObject::tr("Ambiguous local replacement. Several missing paths refer to %1.").arg(target);
      if (!directLinks.contains(target)) {
        project.images.removeAll(target);
        project.swcs.removeAll(target);
      }
    } else if (!directLinks.contains(target)) {
      project.relinked << target;
    }
  }
  if (file.error() != QFileDevice::NoError) {
    project.errors << file.errorString();
  }
  if (project.images.isEmpty() && project.errors.isEmpty()) {
    project.errors << QObject::tr("No GRAYIMG or RAWIMG entry in this Vaa3D project.");
  }
  return project;
}

} // namespace nim
