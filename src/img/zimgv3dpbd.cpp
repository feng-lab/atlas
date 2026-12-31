#include "zimgv3dpbd.h"

#include "zioreadstats.h"
#include <QFile>
#include <QFileInfo>
#include <QtEndian>
#include <array>
#include <filesystem>
#include <mutex>

namespace nim {
namespace {

constexpr size_t headerBytes = 43;

template<typename T>
T word(const uint8_t* data, bool bigEndian)
{
  return bigEndian ? qFromBigEndian<T>(data) : qFromLittleEndian<T>(data);
}

struct Stack
{
  QFile file;
  QByteArray header;
  ZImgInfo info;
  bool bigEndian;
  size_t size;

  Stack(const QString& filename, size_t scene)
    : file(filename)
  {
    if (scene != 0) {
      throw ZException("V3DPBD has only one scene");
    }
    if (!file.open(QIODevice::ReadOnly | QIODevice::Unbuffered)) {
      throw ZException(file.errorString().toStdString());
    }
    header = file.read(headerBytes);
    reportFileReadBytes(header.size());
    if (header.size() != headerBytes || !header.startsWith("v3d_volume_pkbitdf_encod")) {
      throw ZException("Invalid or incomplete V3DPBD header");
    }
    const auto* data = reinterpret_cast<const uint8_t*>(header.constData());
    bigEndian = data[24] == 'B';
    if (!bigEndian && data[24] != 'L') {
      throw ZException("Invalid V3DPBD byte order");
    }

    const auto bytes = word<uint16_t>(data + 25, bigEndian);
    if (bytes != 1 && bytes != 2) {
      throw ZException(fmt::format("Unsupported V3DPBD sample type {}", bytes));
    }
    std::array<size_t, 4> shape;
    size_t voxels = 1;
    for (size_t i = 0; i < shape.size(); ++i) {
      shape[i] = word<uint32_t>(data + 27 + i * 4, bigEndian);
      if (shape[i] == 0 || shape[i] > std::numeric_limits<ptrdiff_t>::max() / bytes / voxels) {
        throw ZException("Invalid or overflowing V3DPBD dimensions");
      }
      voxels *= shape[i];
    }
    const qint64 fileSize = file.size();
    if (fileSize < qint64(headerBytes)) {
      throw ZException("Cannot determine V3DPBD stream length");
    }
    size = fileSize;
    // The densest packet repeats 128 bytes or 33 words. Check this lower
    // bound before allocating even the channel descriptions.
    const size_t maxRun = bytes == 1 ? 128 : 33;
    if ((size - headerBytes) / (1 + bytes) < (voxels + maxRun - 1) / maxRun) {
      throw ZException("V3DPBD stream is too short for its dimensions");
    }
    info = ZImgInfo(shape[0], shape[1], shape[2], shape[3], 1, bytes);
  }
};

// A delta packet can depend on the entire preceding stream. Save the
// predictor as well as both positions at a packet boundary every 16K voxels.
constexpr size_t checkpointStride = 16 * 1024;

struct Cursor
{
  size_t voxel = 0;
  size_t offset = headerBytes;
  uint16_t previous = 0;
};

struct Index
{
  std::filesystem::path path;
  std::filesystem::file_time_type modified;
  size_t size;
  QByteArray header;
  std::once_flag initialized;
  std::vector<Cursor> checkpoints;
};

// ZImgIO is thread-local. Share the current stack's immutable index so
// concurrent tile requests do not all have to decompress the stream first.
std::shared_ptr<Index> indexFor(const Stack& stack)
{
  const auto path = QFileInfo(stack.file).filesystemAbsoluteFilePath();
  std::error_code ec;
  const auto modified = std::filesystem::last_write_time(path, ec);
  static std::mutex mutex;
  static std::shared_ptr<Index> current;
  std::lock_guard lock(mutex);
  if (ec || !current || current->path != path || current->modified != modified || current->size != stack.size ||
      current->header != stack.header) {
    auto index = std::make_shared<Index>();
    index->path = path;
    index->modified = modified;
    index->size = stack.size;
    index->header = stack.header;
    current = std::move(index);
  }
  return current;
}

template<typename T>
class Decoder
{
public:
  explicit Decoder(Stack& stack)
    : m_stack(stack)
    , m_total(stack.info.voxelNumber())
    , m_index(indexFor(stack))
  {}

  // When the first request is for a complete stack, fill it during the scan.
  bool prepareIndex(T* output = nullptr)
  {
    bool copied = false;
    std::call_once(m_index->initialized, [&] {
      std::vector<Cursor> checkpoints;
      checkpoints.reserve((m_total + checkpointStride - 1) / checkpointStride);
      Cursor cursor;
      while (cursor.voxel < m_total) {
        const auto before = cursor;
        const size_t count = next(cursor);
        if (cursor.voxel > checkpoints.size() * checkpointStride) {
          checkpoints.push_back(before);
        }
        if (output) {
          std::copy_n(m_packet.data(), count, output + before.voxel);
        }
      }
      if (cursor.offset != m_stack.size) {
        throw ZException("Trailing data after the declared V3DPBD voxels");
      }
      m_index->checkpoints = std::move(checkpoints);
      copied = output != nullptr;
    });
    return copied;
  }

  void read(ZImg& img, const ZImgRegion& region)
  {
    const auto& info = m_stack.info;
    auto* output = img.timeData<T>(0);
    if (prepareIndex(region.containsWholeImg(info) ? output : nullptr)) {
      return;
    }

    // Rows are requested in increasing file order. Keep the current packet
    // across row and plane boundaries, jumping only over large gaps.
    Cursor cursor;
    size_t packetStart = 0;
    for (size_t c = region.start.c; c < region.start.c + img.numChannels(); ++c) {
      for (size_t z = region.start.z; z < region.start.z + img.depth(); ++z) {
        for (size_t y = region.start.y; y < region.start.y + img.height(); ++y) {
          size_t pos = ((c * info.depth + z) * info.height + y) * info.width + region.start.x;
          const size_t end = pos + img.width();
          const auto& checkpoint = m_index->checkpoints[pos / checkpointStride];
          if (checkpoint.voxel > cursor.voxel) {
            cursor = checkpoint;
          }
          while (pos < end) {
            while (pos >= cursor.voxel) {
              packetStart = cursor.voxel;
              next(cursor);
            }
            const auto count = std::min(cursor.voxel, end) - pos;
            output = std::copy_n(m_packet.data() + (pos - packetStart), count, output);
            pos += count;
          }
        }
      }
    }
  }

private:
  const uint8_t* take(Cursor& cursor, size_t bytes)
  {
    if (cursor.offset < m_begin || cursor.offset + bytes > m_end) {
      if (cursor.offset + bytes > m_stack.size) {
        throw ZException(
          fmt::format("Truncated V3DPBD at byte {}, {} voxels remaining", cursor.offset, m_total - cursor.voxel));
      }
      m_begin = cursor.offset;
      const auto n = std::min(m_buffer.size(), m_stack.size - m_begin);
      if (!m_stack.file.seek(m_begin) || m_stack.file.read(reinterpret_cast<char*>(m_buffer.data()), n) != qint64(n)) {
        throw ZException(fmt::format("Could not read V3DPBD at byte {}", m_begin));
      }
      reportFileReadBytes(n);
      m_end = m_begin + n;
    }
    const auto* p = m_buffer.data() + (cursor.offset - m_begin);
    cursor.offset += bytes;
    return p;
  }

  size_t next(Cursor& cursor)
  {
    const auto code = *take(cursor, 1);
    constexpr bool byte = sizeof(T) == 1;
    constexpr unsigned literalLimit = byte ? 32 : 31;
    constexpr unsigned differenceLimit = byte ? 127 : 79;
    constexpr unsigned repeatStart = byte ? 128 : 223;
    size_t count;
    if (code <= literalLimit) {
      count = code + 1;
      const auto* data = take(cursor, count * sizeof(T));
      if constexpr (byte) {
        std::copy_n(data, count, m_packet.data());
      } else {
        for (size_t i = 0; i < count; ++i) {
          m_packet[i] = word<T>(data + i * sizeof(T), m_stack.bigEndian);
        }
      }
    } else if (code <= differenceLimit) {
      count = code - literalLimit;
      T value = cursor.previous;
      if constexpr (byte) {
        // Eight-bit differences are packed from the least significant bit.
        const auto* data = take(cursor, (count + 3) / 4);
        for (size_t i = 0; i < count; ++i) {
          const int d = (data[i / 4] >> (2 * (i % 4))) & 3;
          value += d == 3 ? -1 : d;
          m_packet[i] = value;
        }
      } else {
        // Three-bit differences are MSB first, independent of word byte order.
        const auto* data = take(cursor, (count * 3 + 7) / 8);
        unsigned bits = 0;
        int available = 0;
        for (size_t i = 0; i < count; ++i) {
          if (available < 3) {
            bits = (bits << 8) | *data++;
            available += 8;
          }
          available -= 3;
          const int d = (bits >> available) & 7;
          value += d > 4 ? 4 - d : d;
          m_packet[i] = value;
        }
      }
    } else if (code >= repeatStart) {
      count = code - repeatStart + 1;
      const auto value = word<T>(take(cursor, sizeof(T)), m_stack.bigEndian);
      std::fill_n(m_packet.data(), count, value);
    } else {
      throw ZException(fmt::format("Unsupported 16-bit V3DPBD packet code {}", code));
    }
    if (count > m_total - cursor.voxel) {
      throw ZException("V3DPBD packet exceeds the declared voxel count");
    }
    cursor.voxel += count;
    cursor.previous = m_packet[count - 1];
    return count;
  }

  Stack& m_stack;
  const size_t m_total;
  const std::shared_ptr<Index> m_index;
  std::array<T, 128> m_packet;
  std::array<uint8_t, 64 * 1024> m_buffer;
  size_t m_begin = 0;
  size_t m_end = 0;
};

} // namespace

void ZImgV3DPbd::readInfo(const QString& filename,
                          std::vector<ZImgInfo>& infos,
                          std::vector<std::vector<std::shared_ptr<ZImgSubBlock>>>* subBlocks)
{
  Stack stack(filename, 0);
  infos = {stack.info};
  if (subBlocks) {
    // Validate the stream before publishing any tiles. Otherwise a damaged
    // large stack can open successfully and fail on every deferred tile read.
    if (stack.info.bytesPerVoxel == 1) {
      Decoder<uint8_t>(stack).prepareIndex();
    } else {
      Decoder<uint16_t>(stack).prepareIndex();
    }
    createTiledSubBlocks(filename, infos, subBlocks, 512, 512, format());
  }
}

void ZImgV3DPbd::readMetadata(const QString& filename, ZImgMetadata&, size_t scene)
{
  Stack(filename, scene);
}

void ZImgV3DPbd::readThumbnail(const QString& filename, ZImgThumbernail&, const ZImgRegion&, size_t scene)
{
  Stack(filename, scene);
}

void ZImgV3DPbd::readImg(const QString& filename,
                         ZImg& img,
                         const ZImgRegion& region,
                         size_t scene,
                         const ZImgReadOptions&)
{
  Stack stack(filename, scene);
  if (region.isEmpty() || !region.isValid(stack.info)) {
    throw ZException(fmt::format("Invalid V3DPBD image region {}", region));
  }
  img = ZImg(region.clip(stack.info));
  if (stack.info.bytesPerVoxel == 1) {
    Decoder<uint8_t>(stack).read(img, region);
  } else {
    Decoder<uint16_t>(stack).read(img, region);
  }
}

} // namespace nim
