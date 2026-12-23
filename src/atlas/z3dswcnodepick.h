#pragma once

#include <QPointer>
#include <cstddef>
#include <cstdint>

namespace nim {

class ZSwcPack;

// Object IDs identify rendered aliases, but can be reused after clearing the
// document. Keep a weak reference to the original tree and index its revision.
struct Z3DSwcNodePick
{
  QPointer<ZSwcPack> pack;
  size_t objectId;
  uint64_t revision;
  size_t nodeIndex;
};

} // namespace nim
