#pragma once

#include "zsqlitelrucache.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>

namespace nim {

class ZImg;

// Returns the compact-serialized header size (bytes) used by Atlas ZImg disk-cache entries.
[[nodiscard]] size_t zimgDiskCacheEntryHeaderBytes();

// A region below the display threshold has a measured maximum but no image payload.
[[nodiscard]] ZSqliteLRUCache::Blob serializeEmptyImgRegion(double sourceMaximum);
[[nodiscard]] std::optional<double> parseEmptyImgRegion(std::span<const std::uint8_t> bytes, double displayMinimum);

// The optional source maximum precedes display conversion. It is stored after
// the image payload so existing readers can still decode the image.
//
// Best-effort boundary:
// - Returns an empty blob on unsupported platforms (non-little-endian) or on serialization failure.
[[nodiscard]] ZSqliteLRUCache::Blob serializeZImgDiskCacheEntry(const ZImg& img,
                                                                const std::array<char, 8>& magic,
                                                                uint32_t version,
                                                                std::optional<double> sourceMaximum = std::nullopt);

// Missing or damaged maximum metadata leaves the image usable and the maximum unknown.
//
// Best-effort boundary:
// - Returns nullptr on parse or decompression failure.
[[nodiscard]] std::shared_ptr<ZImg>
parseZImgDiskCacheEntry(std::span<const std::uint8_t> bytes,
                        const std::array<char, 8>& expectedMagic,
                        uint32_t expectedVersion,
                        /*nullable*/ std::optional<double>* sourceMaximum = nullptr);

} // namespace nim

