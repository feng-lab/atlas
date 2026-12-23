#pragma once

#include "zexception.h"
#include "zioutils.h"
#include <QXmlStreamReader>
#include <QtEndian>
#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>
#include <vector>

namespace nim {

// ZEISS valid-pixel masks apply to the stored bitmap, before any scaling.
// https://zeiss.github.io/libczi/pages/valid_pixel_mask_concept.html
class ZCziPixelMask
{
public:
  // Start at the sub-block metadata. Leave the stream at the first pixel byte.
  static std::optional<ZCziPixelMask>
  read(std::istream& input, int32_t metadataSize, int64_t dataSize, int32_t attachmentSize)
  {
    if (metadataSize < 0 || dataSize < 0 || attachmentSize < 0) {
      throw ZException("Negative CZI sub-block size");
    }
    if (attachmentSize == 0 || metadataSize == 0) {
      if (!input.seekg(metadataSize, std::ios::cur)) {
        throw ZException("Cannot skip CZI sub-block metadata");
      }
      return std::nullopt;
    }

    const auto start = input.tellg();
    input.seekg(0, std::ios::end);
    const auto available = input.tellg() - start;
    if (start < 0 || available - metadataSize - attachmentSize < dataSize || !input.seekg(start)) {
      throw ZException("Truncated CZI sub-block attachment");
    }
    QByteArray metadata(metadataSize, Qt::Uninitialized);
    readStream(input, metadata.data(), metadataSize);
    if (!isChunkContainer(metadata)) {
      return std::nullopt;
    }
    const auto pixels = input.tellg();
    if (!input.seekg(dataSize, std::ios::cur)) {
      throw ZException("Cannot locate CZI sub-block attachment");
    }
    auto mask = readChunks(input, attachmentSize);
    if (!input.seekg(pixels)) {
      throw ZException("Cannot locate CZI sub-block pixels");
    }
    return mask;
  }

  [[nodiscard]] bool valid(size_t x, size_t y) const
  {
    return x < m_width && y < m_height && (m_bits[y * m_stride + x / 8] & (0x80u >> (x % 8))) != 0;
  }

  // Emit half-open runs, skipping whole bytes in uniform areas. Short masks
  // leave the right and bottom uncovered. Surplus mask pixels are clipped.
  template<typename Callback>
  void forEachRun(size_t y, size_t xBegin, size_t xEnd, Callback&& emitRun) const
  {
    if (y >= m_height) {
      return;
    }
    const auto end = std::min(xEnd, m_width);
    const auto* row = m_bits.data() + y * m_stride;
    size_t run = end;
    for (size_t x = xBegin; x < end;) {
      const auto bits = row[x / 8];
      if (bits & (0x80u >> (x % 8))) {
        run = std::min(run, x);
      } else if (run < end) {
        emitRun(run, x);
        run = end;
      }
      x += bits == 0 || bits == 0xff ? 8 - x % 8 : 1;
    }
    if (run < end) {
      emitRun(run, end);
    }
  }

private:
  static bool isChunkContainer(const QByteArray& metadata)
  {
    QXmlStreamReader xml(metadata);
    if (xml.readNextStartElement() && xml.name() == u"METADATA") {
      while (xml.readNextStartElement()) {
        if (xml.name() == u"AttachmentSchema") {
          while (xml.readNextStartElement()) {
            if (xml.name() == u"DataFormat") {
              return xml.readElementText() == u"CHUNKCONTAINER";
            }
            xml.skipCurrentElement();
          }
        } else {
          xml.skipCurrentElement();
        }
      }
    }
    return false;
  }

  static std::optional<ZCziPixelMask> readChunks(std::istream& input, size_t remaining)
  {
    // CBE3EA67-5BFC-492B-A16A-ECE378031448 in CZI's little-endian GUID layout.
    constexpr std::array<uint8_t, 16> maskId =
      {0x67, 0xea, 0xe3, 0xcb, 0xfc, 0x5b, 0x2b, 0x49, 0xa1, 0x6a, 0xec, 0xe3, 0x78, 0x03, 0x14, 0x48};
    while (remaining > 0) {
      std::array<uint8_t, 20> header;
      if (remaining < header.size()) {
        throw ZException("Truncated CZI attachment chunk header");
      }
      readStream(input, header.data(), header.size());
      remaining -= header.size();
      const auto length = qFromLittleEndian<uint32_t>(header.data() + maskId.size());
      if (length > remaining) {
        throw ZException("Invalid CZI attachment chunk length");
      }
      if (!std::equal(maskId.begin(), maskId.end(), header.begin())) {
        input.seekg(length, std::ios::cur);
        remaining -= length;
        continue;
      }

      std::array<int32_t, 4> fields;
      if (length < sizeof(fields)) {
        throw ZException("Truncated CZI valid-pixel mask");
      }
      readStream(input, fields.data(), sizeof(fields));
      for (auto& field : fields) {
        field = qFromLittleEndian(field);
      }
      const auto [width, height, representation, stride] = fields;
      if (representation != 0) {
        throw ZException("Unsupported CZI valid-pixel mask encoding");
      }
      if (width <= 0 || height <= 0 || stride < (width + 7LL) / 8 ||
          static_cast<uint64_t>(stride) * height > length - sizeof(fields)) {
        throw ZException("Invalid CZI valid-pixel mask dimensions");
      }
      ZCziPixelMask mask;
      mask.m_width = width;
      mask.m_height = height;
      mask.m_stride = stride;
      mask.m_bits.resize(mask.m_height * mask.m_stride);
      readStream(input, mask.m_bits.data(), mask.m_bits.size());
      return mask;
    }
    return std::nullopt;
  }

  size_t m_width = 0;
  size_t m_height = 0;
  size_t m_stride = 0;
  std::vector<uint8_t> m_bits;
};

} // namespace nim
