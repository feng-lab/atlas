#include "zvulkanuniforms.h"

#include "z3dimg.h"
#include "zlog.h"

#include <cmath>
#include <cstring>

namespace nim {

std::vector<uint8_t> ImgPageDataUBOStd140::pack(const glm::vec4& sampling,
                                                const Z3DImg& image,
                                                size_t channel,
                                                float zeToScreenPixelVoxelSize,
                                                uint32_t levelCount)
{
  // The specialization and descriptor use the same device-clamped level count.
  CHECK_GT(levelCount, 0u) << "Image has zero paging levels (incomplete setup)";
  CHECK_LT(channel, image.numChannels()) << "Channel index out of range in buildPageDataBuffer: channel=" << channel
                                         << " channels=" << image.numChannels();

  const auto& pageDirectoryBases = image.pageDirectoryBases();
  const auto& imageDimensions = image.imageDimensionsLevels();
  const auto& voxelWorldSizes = image.voxelWorldSizesLevels();
  const auto& posToBlockIDs = image.posToBlockIDsLevels();
  CHECK_GE(pageDirectoryBases.size(), levelCount)
    << "Insufficient pageDirectoryBases for requested levels: have=" << pageDirectoryBases.size()
    << " need=" << levelCount;
  CHECK_GE(imageDimensions.size(), levelCount)
    << "Insufficient imageDimensionsLevels for requested levels: have=" << imageDimensions.size()
    << " need=" << levelCount;
  CHECK_GE(voxelWorldSizes.size(), levelCount)
    << "Insufficient voxelWorldSizesLevels for requested levels: have=" << voxelWorldSizes.size()
    << " need=" << levelCount;
  CHECK_GE(posToBlockIDs.size(), levelCount)
    << "Insufficient posToBlockIDsLevels for requested levels: have=" << posToBlockIDs.size() << " need=" << levelCount;

  const glm::uvec3 ptb = image.pageTableBlockSize();
  CHECK(ptb.x > 0u && ptb.y > 0u && ptb.z > 0u)
    << "Invalid pageTableBlockSize: (" << ptb.x << ", " << ptb.y << ", " << ptb.z << ")";
  const glm::uvec3 ibs = image.imageBlockSize();
  CHECK(ibs.x > 0u && ibs.y > 0u && ibs.z > 0u)
    << "Invalid imageBlockSize: (" << ibs.x << ", " << ibs.y << ", " << ibs.z << ")";

  const Header header{.page_table_block_size = glm::uvec4(ptb, 0u),
                      .image_block_size = glm::uvec4(ibs, 0u),
                      .image_address_to_normalized_texture_coord = sampling,
                      .ze_to_screen_pixel_voxel_size = zeToScreenPixelVoxelSize};
  std::vector<uint8_t> data(byteSize(levelCount));
  std::memcpy(data.data(), &header, sizeof(header));
  size_t offset = sizeof(header);
  for (uint32_t level = 0; level < levelCount; ++level) {
    const glm::uvec3 dims = imageDimensions[level];
    CHECK(dims.x > 0u && dims.y > 0u && dims.z > 0u)
      << "Invalid image dimensions at level " << level << ": (" << dims.x << ", " << dims.y << ", " << dims.z
      << ") levelCount=" << levelCount;
    const float vws = voxelWorldSizes[level];
    CHECK(std::isfinite(vws) && vws > 0.0f) << "Invalid voxelWorldSize at level " << level << ": " << vws;
    const Level entry{.page_directory_base = glm::uvec4(pageDirectoryBases[level], 0u),
                      .image_dimensions = glm::uvec4(dims, 0u),
                      .pos_to_block_ids = glm::uvec4(posToBlockIDs[level], 0u),
                      .voxel_world_size_pad = glm::vec4(vws, 0.f, 0.f, 0.f)};
    std::memcpy(data.data() + offset, &entry, sizeof(entry));
    offset += sizeof(entry);
  }
  CHECK_EQ(offset, data.size()) << "Unexpected PageData UBO size: got=" << offset << " expected=" << data.size()
                                << " (levels=" << levelCount << ")";
  return data;
}

} // namespace nim
