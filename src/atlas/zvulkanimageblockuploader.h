#pragma once

#include <tuple>
#include <cstdint>
#include <vector>

#include "zglmutils.h"

namespace folly {
class CancellationToken;
}

namespace nim {

class Z3DImg;
class ZBenchTimer;
class ZVulkanTexture;

// A fill owns its changes until publication or deferral. Each physical page-table block
// contributes at most one disjoint box, even when multiple slots are reused.
struct ZVulkanPageTableUpdate
{
  struct Box
  {
    glm::uvec3 begin{0};
    glm::uvec3 end{0}; // exclusive, zero for untouched blocks
  };

  void beginFill(const Z3DImg& image, size_t channel);
  void mark(glm::uvec3 position, bool wholeBlock = false);
  void includeEarlierChanges(const ZVulkanPageTableUpdate& earlier);

  glm::uvec3 blockSize{0};
  glm::uvec3 grid{0};
  std::vector<Box> boxes;
  uint64_t previousGeneration = 0;
  bool partial = false;
  bool measure = false;
  double brickMs = 0;
  double directoryMs = 0;
  double tableMs = 0;
  size_t tableBytes = 0;
  size_t directoryBytes = 0;
  bool usedPartial = false;
};

class ZVulkanImageBlockUploader
{
public:
  virtual ~ZVulkanImageBlockUploader() = default;

  virtual void ensureImageResources(Z3DImg& image) = 0;

  void bindToImage(Z3DImg& image);

  virtual void invalidatePageCaches(Z3DImg& image, size_t channel) = 0;

  virtual size_t readAndUploadImageBlocks(Z3DImg& image,
                                          size_t channel,
                                          const std::vector<std::tuple<glm::uvec4, glm::uvec4*>>& pendingTasks,
                                          ZVulkanPageTableUpdate& update,
                                          const folly::CancellationToken& cancellationToken,
                                          ZBenchTimer& timer) = 0;

  virtual void deferPageTableUpdate(Z3DImg& image, size_t channel, ZVulkanPageTableUpdate&& update) = 0;
  virtual void uploadPageCaches(Z3DImg& image, size_t channel, ZVulkanPageTableUpdate& update, ZBenchTimer& timer) = 0;

  virtual void
  logPagingMemory(const Z3DImg& image, size_t channel, uint32_t round, const ZVulkanPageTableUpdate& update) const = 0;

  [[nodiscard]] virtual ZVulkanTexture* pageDirectoryTexture(Z3DImg& image, size_t channel) = 0;

  [[nodiscard]] virtual ZVulkanTexture* pageTableTexture(Z3DImg& image, size_t channel) = 0;

  [[nodiscard]] virtual ZVulkanTexture* imageCacheTexture(Z3DImg& image, size_t channel) = 0;
};

} // namespace nim
