#pragma once

#include "zimgpack.h"

#include "zvoxelvolume.h"

#include "zlog.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

namespace nim {

// Read-only voxel-volume adapter over ZImgPack, intended for tracing code paths that must operate
// on disk-cached datasets without materializing `wholeImg()`.
//
// This adapter provides random-access reads on a single channel/time (c,t). Each worker uses its own adapter.
class ZImgPackVoxelVolume final : public ZVoxelVolume
{
public:
  ZImgPackVoxelVolume(std::shared_ptr<const ZImgPack> imgPack, size_t c, size_t t)
    : m_imgPack(std::move(imgPack))
    , m_c(c)
    , m_t(t)
  {
    CHECK(m_imgPack != nullptr);
    const ZImgInfo info = m_imgPack->imgInfo();
    CHECK(m_c < info.numChannels);
    CHECK(m_t < info.numTimes);

    m_width = info.width;
    m_height = info.height;
    m_depth = info.depth;

    m_voxelSizeX = info.voxelSizeX;
    m_voxelSizeY = info.voxelSizeY;
    m_voxelSizeZ = info.voxelSizeZ;

    if (info.voxelFormat == VoxelFormat::Float) {
      if (info.bytesPerVoxel == 4) {
        m_valueType = ZVoxelValueType::Float32;
      } else if (info.bytesPerVoxel == 8) {
        m_valueType = ZVoxelValueType::Float64;
      } else {
        CHECK(false) << "ZImgPackVoxelVolume: unsupported float voxel bytes " << info.bytesPerVoxel;
      }
    } else if (info.voxelFormat == VoxelFormat::Unsigned) {
      if (info.bytesPerVoxel == 1) {
        m_valueType = ZVoxelValueType::Uint8;
      } else if (info.bytesPerVoxel == 2) {
        m_valueType = ZVoxelValueType::Uint16;
      } else {
        CHECK(false) << "ZImgPackVoxelVolume: unsupported unsigned voxel bytes " << info.bytesPerVoxel;
      }
    } else {
      CHECK(false) << "ZImgPackVoxelVolume: unsupported voxel format " << static_cast<int>(info.voxelFormat);
    }
  }

  [[nodiscard]] bool isEmpty() const override
  {
    return m_imgPack == nullptr || m_width == 0 || m_height == 0 || m_depth == 0;
  }

  [[nodiscard]] size_t width() const override
  {
    return m_width;
  }

  [[nodiscard]] size_t height() const override
  {
    return m_height;
  }

  [[nodiscard]] size_t depth() const override
  {
    return m_depth;
  }

  [[nodiscard]] double voxelSizeX() const override
  {
    return m_voxelSizeX;
  }

  [[nodiscard]] double voxelSizeY() const override
  {
    return m_voxelSizeY;
  }

  [[nodiscard]] double voxelSizeZ() const override
  {
    return m_voxelSizeZ;
  }

  [[nodiscard]] ZVoxelValueType valueType() const override
  {
    return m_valueType;
  }

  [[nodiscard]] double valueAsDouble(int x, int y, int z) const override
  {
    if (isEmpty()) {
      return 0.0;
    }
    if (x < 0 || y < 0 || z < 0) {
      return 0.0;
    }

    const size_t ux = static_cast<size_t>(x);
    const size_t uy = static_cast<size_t>(y);
    const size_t uz = static_cast<size_t>(z);
    if (ux >= m_width || uy >= m_height || uz >= m_depth) {
      return 0.0;
    }

    if (!m_imgPack->isDiskCached()) {
      return m_imgPack->img().value<double>(ux, uy, uz, m_c, m_t);
    }

    if (m_imgPack->isNeuroglancerPrecomputed()) {
      return m_imgPack->value(ux, uy, uz, m_c, m_t, /*mip=*/false);
    }

    if (!m_active || !m_tiles[m_last].contains(x, y, z)) {
      // Trilinear samples repeatedly alternate between adjacent source planes.
      // Keep only the active tile alive. Revisiting a cached plane can skip both
      // spatial lookups while its image is still resident in the shared cache.
      m_last = uz % m_tiles.size();
      auto& entry = m_tiles[m_last];
      m_active = entry.contains(x, y, z) ? entry.image.lock() : nullptr;
      if (!m_active) {
        const auto index = m_imgPack->tryFindBaseTileIndexForVoxel(ux, uy, uz, m_t, &entry.occlusions);
        if (!index) {
          return 0.0;
        }
        const auto& tile = m_imgPack->tileByIndex(*index);
        entry.bounds =
          ZImgRegion(tile.x, tile.x + tile.width, tile.y, tile.y + tile.height, tile.z, tile.z + tile.depth);
        entry.image.reset();
        m_active = m_imgPack->readTileBlocking(*index);
        entry.image = m_active;
      }
    }
    const auto& start = m_tiles[m_last].bounds.start;
    return m_active->value<double>(x - start.x, y - start.y, z - start.z, m_c, 0);
  }

private:
  struct CachedTile
  {
    ZImgRegion bounds;
    std::vector<ZImgRegion> occlusions;
    std::weak_ptr<ZImg> image;

    [[nodiscard]] bool contains(int x, int y, int z) const
    {
      const auto inside = [&](const ZImgRegion& region) {
        return x >= region.start.x && x < region.end.x && y >= region.start.y && y < region.end.y &&
               z >= region.start.z && z < region.end.z;
      };
      return inside(bounds) && std::none_of(occlusions.begin(), occlusions.end(), inside);
    }
  };

  std::shared_ptr<const ZImgPack> m_imgPack;
  size_t m_c = 0;
  size_t m_t = 0;

  size_t m_width = 0;
  size_t m_height = 0;
  size_t m_depth = 0;

  double m_voxelSizeX = 1.0;
  double m_voxelSizeY = 1.0;
  double m_voxelSizeZ = 1.0;

  ZVoxelValueType m_valueType = ZVoxelValueType::Uint8;

  mutable std::array<CachedTile, 64> m_tiles;
  mutable size_t m_last = 0;
  mutable std::shared_ptr<ZImg> m_active;
};

// Capture on the document thread. One worker can reuse the selected channel
// across trials. The view shares storage with the pack until the read ends.
struct ZTraceSignal
{
  ZTraceSignal(std::shared_ptr<const ZImgPack> pack, size_t channel, size_t time)
    : image(std::move(pack))
    , read(image->acquireVoxelRead())
  {
    if (image->isDiskCached()) {
      tiled = std::make_shared<ZImgPackVoxelVolume>(image, channel, time);
    } else {
      dense =
        std::make_shared<ZImg>(image->img().createView(static_cast<index_t>(channel), static_cast<index_t>(time)));
    }
  }

  std::shared_ptr<const ZImgPack> image;
  std::shared_ptr<const ZImgPack::VoxelSource> read;
  std::shared_ptr<const ZImgPackVoxelVolume> tiled;
  std::shared_ptr<const ZImg> dense;
};

} // namespace nim
