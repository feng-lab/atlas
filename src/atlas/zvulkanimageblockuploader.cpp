#include "zvulkanimageblockuploader.h"

#include "z3dimg.h"
#include "zcommandlineflags.h"
#include "zlog.h"

ABSL_FLAG(bool,
          atlas_vk_partial_page_table,
          true,
          "Upload changed Vulkan page-table regions when the previous generation is resident.");
ABSL_FLAG(bool, atlas_vk_log_paging_memory, false, "Log per-fill Vulkan transfer costs and retained paging memory.");

namespace nim {

void ZVulkanPageTableUpdate::beginFill(const Z3DImg& image, size_t channel)
{
  partial = absl::GetFlag(FLAGS_atlas_vk_partial_page_table);
  measure = absl::GetFlag(FLAGS_atlas_vk_log_paging_memory);
  if (partial || measure) {
    previousGeneration = image.pageCacheGeneration(channel);
    blockSize = image.pageTableBlockSize();
    grid = image.pageTableCacheSize() / blockSize;
    CHECK(grid * blockSize == image.pageTableCacheSize());
    boxes.resize(size_t(grid.x) * grid.y * grid.z);
  }
}

void ZVulkanPageTableUpdate::mark(glm::uvec3 position, bool wholeBlock)
{
  if (boxes.empty()) {
    return; // Full uploads and OpenGL need no change tracking.
  }
  const auto key = position / blockSize;
  CHECK(glm::all(glm::lessThan(key, grid)));
  Box& box = boxes[(size_t(key.z) * grid.y + key.y) * grid.x + key.x];
  if (wholeBlock) {
    CHECK(position == key * blockSize);
    box = {position, position + blockSize};
  } else {
    box.begin = box.end.x == 0 ? position : glm::min(box.begin, position);
    box.end = glm::max(box.end, position + 1u);
  }
}

void ZVulkanPageTableUpdate::includeEarlierChanges(const ZVulkanPageTableUpdate& earlier)
{
  CHECK(grid == earlier.grid && blockSize == earlier.blockSize);
  CHECK_EQ(boxes.size(), earlier.boxes.size());
  for (size_t i = 0; i < boxes.size(); ++i) {
    const auto& src = earlier.boxes[i];
    if (src.end.x != 0) {
      auto& dst = boxes[i];
      dst.begin = dst.end.x == 0 ? src.begin : glm::min(dst.begin, src.begin);
      dst.end = glm::max(dst.end, src.end);
    }
  }
  previousGeneration = earlier.previousGeneration;
}

void ZVulkanImageBlockUploader::bindToImage(Z3DImg& image)
{
  image.attachVulkanImageBlockUploader(this);
}

} // namespace nim
