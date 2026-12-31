#pragma once

#include "zimgformat.h"

namespace nim {

class ZImgV3DPbd final : public ZImgFormat
{
public:
  QString shortName() const override
  {
    return "V3DPBD";
  }
  QString fullName() const override
  {
    return "Vaa3D compressed stack";
  }
  QStringList extensions() const override
  {
    return {"v3dpbd"};
  }
  FileFormat format() const override
  {
    return FileFormat::Vaa3DPbd;
  }
  bool supportRead() const override
  {
    return true;
  }
  bool supportWrite() const override
  {
    return false;
  }

  void readInfo(const QString& filename,
                std::vector<ZImgInfo>& infos,
                std::vector<std::vector<std::shared_ptr<ZImgSubBlock>>>* subBlocks) override;
  void readMetadata(const QString& filename, ZImgMetadata& meta, size_t scene) override;
  void
  readThumbnail(const QString& filename, ZImgThumbernail& thumbnail, const ZImgRegion& region, size_t scene) override;
  void readImg(const QString& filename,
               ZImg& img,
               const ZImgRegion& region,
               size_t scene,
               const ZImgReadOptions& readOptions) override;
};

} // namespace nim
