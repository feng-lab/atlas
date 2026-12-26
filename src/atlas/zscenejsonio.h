#pragma once

#include "zjson.h"
#include <map>
#include <optional>
#include <vector>

namespace nim {

class ZDoc;
class ZView;
class Z3DRenderingEngine;

struct ZSceneView3D
{
  std::optional<size_t> objectId; // Empty for the global view.
  json::object settings;
};

// Centralized scene (.scene) JSON read/write helpers.
//
// This exists so:
// - UI menu actions and RPC calls share the exact same serialization logic.
// - Cross-thread engine snapshots fail cleanly instead of deadlocking.
class ZSceneJsonIO
{
public:
  // Apply 2D settings here and keep 3D settings in file order for the rendering thread.
  [[nodiscard]] static std::vector<ZSceneView3D>
  readViews(const json::object& scene, const std::map<size_t, size_t>& idMap, ZView& view, QString& error);

  [[nodiscard]] static bool
  saveToPath(ZDoc* doc, ZView* view, Z3DRenderingEngine* engineOrNull, const QString& path, QString& error);
};

} // namespace nim
