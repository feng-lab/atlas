#pragma once

#include "zexception.h"
#include <cstdint>
#include <memory>
#include <span>
#include <zstd.h>

namespace nim {

// Decode to CZI storage order. Axis permutations and BGR conversion happen
// afterwards, exactly as for an uncompressed sub-block.
inline void
decodeCziZstd(std::span<const uint8_t> data, int32_t compression, int32_t pixelType, std::span<uint8_t> decoded)
{
  bool split = false;
  if (compression == 6) {
    // Zstd1 prefixes the frame with a header length and an optional
    // two-byte preprocessing field (type 1, flags).
    if (data.size() > 1 && data[0] == 1) {
      data = data.subspan(1);
    } else if (data.size() > 3 && data[0] == 3 && data[1] == 1) {
      split = (data[2] & 1u) != 0;
      data = data.subspan(3);
    } else {
      throw ZException("Invalid CZI Zstd1 header");
    }
  } else if (compression != 5) {
    throw ZException("Unknown CZI Zstd compression");
  }

  // Zstd0 is a plain frame. Both modes must expand to the declared bitmap size.
  if (data.empty() || decoded.empty() || ZSTD_getFrameContentSize(data.data(), data.size()) != decoded.size()) {
    throw ZException("CZI Zstd frame size does not match tile");
  }
  std::unique_ptr<uint8_t[]> planes;
  if (split) {
    // Only Gray16 and BGR48 may store all low bytes followed by all high bytes.
    if ((pixelType != 1 && pixelType != 4) || decoded.size() % (pixelType == 1 ? 2 : 6) != 0) {
      throw ZException("Invalid CZI split-byte pixel type or size");
    }
    planes = std::make_unique_for_overwrite<uint8_t[]>(decoded.size());
  }
  const auto size = ZSTD_decompress(planes ? planes.get() : decoded.data(), decoded.size(), data.data(), data.size());
  if (ZSTD_isError(size) || size != decoded.size()) {
    throw ZException("Cannot decompress CZI Zstd tile");
  }
  if (split) {
    const size_t count = size / 2;
    for (size_t i = 0; i < count; ++i) {
      decoded[2 * i] = planes[i];
      decoded[2 * i + 1] = planes[i + count];
    }
  }
}

} // namespace nim
