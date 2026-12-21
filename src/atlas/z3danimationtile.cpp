#include "z3danimationtile.h"

#include "zexception.h"
#include "zlog.h"

// Match the linked static library. Older system headers hide ZSTD_getFrameHeader.
#include "../3rdparty/build/include/zstd.h"

#include <QDataStream>
#include <QFile>
#include <QSaveFile>

#include <algorithm>
#include <functional>
#include <limits>
#include <memory>

namespace nim {

namespace {

// "ATT1", width and height as big-endian uint32s, followed by one checksummed Zstd frame.
constexpr quint32 tileMagic = 0x41545431;
constexpr int compressionLevel = 1;

// Store R-G, G, B-G, A. Unsigned byte arithmetic wraps modulo 256 in both directions.
void transformColors(ZImg& tile, auto operation)
{
  const auto* green = tile.channelData(1);
  for (const auto channel : {0, 2}) {
    auto* plane = tile.channelData(channel);
    std::transform(plane, plane + tile.channelVoxelNumber(), green, plane, operation);
  }
}

qsizetype compressedBound(size_t bytes)
{
  const size_t bound = ZSTD_compressBound(bytes);
  if (ZSTD_isError(bound) || bound > std::numeric_limits<qsizetype>::max()) {
    throw ZException("Animation tile is too large for Zstd compression");
  }
  return static_cast<qsizetype>(bound);
}

} // namespace

void Z3DAnimationTile::write(const QString& path, ZImg&& tile)
{
  CHECK(!tile.isEmpty() && tile.isType<uint8_t>());
  CHECK_EQ(tile.depth(), 1u);
  CHECK_EQ(tile.numTimes(), 1u);
  CHECK_EQ(tile.numChannels(), 4u);
  CHECK(tile.info().lastChannelIsAlphaChannel);
  CHECK_LE(tile.width(), std::numeric_limits<quint32>::max());
  CHECK_LE(tile.height(), std::numeric_limits<quint32>::max());

  std::unique_ptr<ZSTD_CCtx, decltype(&ZSTD_freeCCtx)> context(ZSTD_createCCtx(), ZSTD_freeCCtx);
  if (!context || ZSTD_isError(ZSTD_CCtx_setParameter(context.get(), ZSTD_c_compressionLevel, compressionLevel)) ||
      ZSTD_isError(ZSTD_CCtx_setParameter(context.get(), ZSTD_c_checksumFlag, 1))) {
    throw ZException(fmt::format("Cannot initialize Zstd for animation tile '{}'", path));
  }
  QByteArray frame(compressedBound(tile.byteNumber()), Qt::Uninitialized);
  transformColors(tile, std::minus<uint8_t>{});
  const size_t size = ZSTD_compress2(context.get(), frame.data(), frame.size(), tile.timeData(0), tile.byteNumber());
  if (ZSTD_isError(size)) {
    throw ZException(fmt::format("Cannot compress animation tile '{}': {}", path, ZSTD_getErrorName(size)));
  }

  QSaveFile file(path);
  if (!file.open(QIODevice::WriteOnly)) {
    throw ZException(fmt::format("Cannot create animation tile '{}': {}", path, file.errorString()));
  }
  QDataStream header(&file);
  header << tileMagic << static_cast<quint32>(tile.width()) << static_cast<quint32>(tile.height());
  const auto writtenSize = static_cast<qint64>(size);
  if (header.status() != QDataStream::Ok || file.write(frame.constData(), writtenSize) != writtenSize ||
      !file.commit()) {
    throw ZException(fmt::format("Cannot write animation tile '{}': {}", path, file.errorString()));
  }
}

ZImg Z3DAnimationTile::read(const QString& path, glm::uvec2 expectedExtent)
{
  CHECK_GT(expectedExtent.x, 0u);
  CHECK_GT(expectedExtent.y, 0u);
  QFile file(path);
  if (!file.open(QIODevice::ReadOnly)) {
    throw ZException(fmt::format("Cannot open animation tile '{}': {}", path, file.errorString()));
  }
  QDataStream header(&file);
  quint32 magic, width, height;
  header >> magic >> width >> height;
  if (header.status() != QDataStream::Ok || magic != tileMagic || width != expectedExtent.x ||
      height != expectedExtent.y) {
    throw ZException(fmt::format("Invalid header or dimensions for animation tile '{}'", path));
  }

  // Bound both allocations from the render descriptor, never from the on-disk frame.
  const uint64_t pixels = uint64_t{expectedExtent.x} * expectedExtent.y;
  if (pixels > std::numeric_limits<size_t>::max() / 4) {
    throw ZException(fmt::format("Animation tile '{}' exceeds addressable memory", path));
  }
  const auto bytes = static_cast<size_t>(pixels) * 4;
  const qint64 size = file.size() - file.pos();
  if (size <= 0 || size > compressedBound(bytes)) {
    throw ZException(fmt::format("Invalid size for animation tile '{}'", path));
  }
  const QByteArray frame = file.read(size);
  ZSTD_FrameHeader info{};
  if (frame.size() != size || !file.atEnd() || ZSTD_getFrameHeader(&info, frame.constData(), size) != 0 ||
      info.frameType != ZSTD_frame || !info.checksumFlag || info.frameContentSize != bytes ||
      ZSTD_findFrameCompressedSize(frame.constData(), size) != static_cast<size_t>(size)) {
    throw ZException(fmt::format("Invalid Zstd frame for animation tile '{}'", path));
  }

  ZImg tile(ZImgInfo(expectedExtent.x, expectedExtent.y, 1, 4));
  tile.infoRef().lastChannelIsAlphaChannel = true;
  if (ZSTD_decompress(tile.timeData(0), bytes, frame.constData(), size) != bytes) {
    throw ZException(fmt::format("Corrupt animation tile '{}'", path));
  }
  transformColors(tile, std::plus<uint8_t>{});
  return tile;
}

} // namespace nim
