#include "zvaa3dproject.h"

#include "zexception.h"
#include "zimg.h"
#include "zswc.h"

#include <gtest/gtest.h>

#include <QDir>
#include <QDirListing>
#include <QFile>
#include <QFileInfo>
#include <QSet>
#include <QTemporaryDir>

namespace nim {
namespace {

bool writeFile(const QString& path, const QByteArray& bytes = {})
{
  QFile file(path);
  return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size() && file.flush();
}

TEST(ZVaa3DProjectTest, ResolvesRelativePathsAndKeepsLandmarksInSourceVoxels)
{
  QTemporaryDir tmp;
  ASSERT_TRUE(tmp.isValid());
  ASSERT_TRUE(QDir(tmp.path()).mkdir("trees"));
  const QString path = tmp.filePath("project.ano");
  ASSERT_TRUE(writeFile(path,
                        "\xef\xbb\xbf# Vaa3D\r\nSWCFILE = trees\\a.swc\r\nRAWIMG=stack = 1.v3dpbd\r\n"
                        "GRAYIMG=./stack = 1.v3dpbd\r\n\nSWCFILE=trees/a.swc\r\nSWCFILE=b.swc\r\n"));

  // A single literal packet. The two landmarks are at the origin and at
  // (2, 1, 3) in a 3 x 2 x 5 stack, stored X-fastest.
  QByteArray voxels(30, 0);
  voxels[0] = 51;
  voxels[23] = 103;
  ASSERT_TRUE(writeFile(tmp.filePath("stack = 1.v3dpbd"),
                        QByteArray("v3d_volume_pkbitdf_encodL") +
                          QByteArray::fromHex("0100 03000000 02000000 05000000 01000000 1d") + voxels));
  ASSERT_TRUE(writeFile(tmp.filePath("trees/a.swc"), "1 1 0 0 0 1 -1\n2 3 2 1 3 0.5 1\n"));
  ASSERT_TRUE(writeFile(tmp.filePath("b.swc"), "7 1 1.5 0.25 1.75 0.875 -1\n"));

  const auto project = ZVaa3DProject::read(path);
  ASSERT_TRUE(project.errors.isEmpty()) << project.errors.join('\n').toStdString();
  EXPECT_TRUE(project.relinked.isEmpty());
  ASSERT_EQ(project.images.size(), 1);
  ASSERT_EQ(project.swcs.size(), 2);

  const ZImg image(project.images[0]);
  EXPECT_EQ(image.voxelSizeUnit(), VoxelSizeUnit::none);
  EXPECT_EQ(image.voxelSizeZ(), 1.);
  ASSERT_EQ(image.width(), 3u);
  ASSERT_EQ(image.height(), 2u);
  ASSERT_EQ(image.depth(), 5u);
  const ZSwc tree(project.swcs[0]);
  auto node = tree.begin();
  ASSERT_NE(node, tree.end());
  EXPECT_EQ(node->x, 0.);
  EXPECT_EQ(node->y, 0.);
  EXPECT_EQ(node->z, 0.);
  EXPECT_EQ(*image.data<uint8_t>(0, 0, 0), 51);
  ++node;
  ASSERT_NE(node, tree.end());
  EXPECT_EQ(node->x, 2.);
  EXPECT_EQ(node->y, 1.);
  EXPECT_EQ(node->z, 3.);
  EXPECT_EQ(node->radius, 0.5);
  EXPECT_EQ(ZSwc::parentID(node), 1);
  EXPECT_EQ(*image.data<uint8_t>(2, 1, 3), 103);
  const ZSwc other(project.swcs[1]);
  ASSERT_FALSE(other.empty());
  EXPECT_EQ(other.begin()->x, 1.5);
  EXPECT_EQ(other.begin()->y, 0.25);
  EXPECT_EQ(other.begin()->z, 1.75);
}

TEST(ZVaa3DProjectTest, RelinksOnlyUnambiguousMissingAbsolutePathsBesideTheProject)
{
  QTemporaryDir tmp;
  ASSERT_TRUE(tmp.isValid());
  const QString path = tmp.filePath("project.ano");
  ASSERT_TRUE(writeFile(tmp.filePath("image.v3draw")));
  ASSERT_TRUE(writeFile(tmp.filePath("tree.swc")));
  const QByteArray links = "GRAYIMG=/missing/old/image.v3draw\nSWCFILE=C:\\old\\tree.swc\nSWCFILE=C:\\old\\tree.swc\n";
  ASSERT_TRUE(writeFile(path, links));
  auto project = ZVaa3DProject::read(path);
  ASSERT_TRUE(project.errors.isEmpty()) << project.errors.join('\n').toStdString();
  EXPECT_EQ(project.images, QStringList{QFileInfo(tmp.filePath("image.v3draw")).canonicalFilePath()});
  EXPECT_EQ(project.swcs, QStringList{QFileInfo(tmp.filePath("tree.swc")).canonicalFilePath()});
  EXPECT_EQ(project.relinked.size(), 2);

  ASSERT_TRUE(writeFile(path, links + "SWCFILE=C:\\other\\tree.swc\n"));
  project = ZVaa3DProject::read(path);
  EXPECT_TRUE(project.swcs.isEmpty());
  EXPECT_EQ(project.relinked, project.images);
  ASSERT_EQ(project.errors.size(), 1);
  EXPECT_TRUE(project.errors[0].contains("Ambiguous"));

  ASSERT_TRUE(writeFile(path, "SWCFILE=tree.swc\n" + links + "SWCFILE=C:\\other\\tree.swc\n"));
  project = ZVaa3DProject::read(path);
  EXPECT_EQ(project.swcs.size(), 1);
  EXPECT_EQ(project.relinked, project.images);
  EXPECT_EQ(project.errors.size(), 1);
}

TEST(ZVaa3DProjectTest, ReportsBrokenReferencesWithoutGuessingOrDroppingValidTrees)
{
  QTemporaryDir tmp;
  ASSERT_TRUE(tmp.isValid());
  const QString path = tmp.filePath("project.ano");
  ASSERT_TRUE(writeFile(tmp.filePath("image.v3draw")));
  ASSERT_TRUE(writeFile(tmp.filePath("tree.swc")));
  ASSERT_TRUE(writeFile(path,
                        "RAWIMG=image.v3draw\nSWCFILE=trees/tree.swc\n_sorted.swc\nSWCFILE=\n"
                        "SWCFILE=image.v3draw\nSWCFILE=tree.swc\nUNKNOWN=foo\n"));
  const auto project = ZVaa3DProject::read(path);
  EXPECT_EQ(project.images.size(), 1);
  EXPECT_EQ(project.swcs.size(), 1);
  ASSERT_EQ(project.errors.size(), 5);
  EXPECT_TRUE(project.errors[0].contains("trees/tree.swc"));
  EXPECT_TRUE(project.errors[1].contains("Line 3"));
  EXPECT_TRUE(project.relinked.isEmpty());

  ASSERT_TRUE(writeFile(path, "SWCFILE=tree.swc\n"));
  EXPECT_FALSE(ZVaa3DProject::read(path).errors.isEmpty());
}

TEST(ZVaa3DProjectTest, DuplicateSwcIdsAndCyclesAreRejected)
{
  QTemporaryDir tmp;
  ASSERT_TRUE(tmp.isValid());
  const auto path = tmp.filePath("bad.swc");
  for (const auto& data :
       {"1 3 1 2 3 1 -1\n1 3 2 3 4 1 -1\n", "1 3 1 2 3 1 1\n", "1 3 1 2 3 1 -1\n2 3 2 3 4 1 3\n3 3 1 2 3 1 2\n"}) {
    ASSERT_TRUE(writeFile(path, data));
    EXPECT_THROW((void)ZSwc(path), ZException);
  }
}

TEST(ZVaa3DProjectTest, Gold166References)
{
  const auto root = qEnvironmentVariable("ATLAS_GOLD166_DIR");
  if (root.isEmpty()) {
    GTEST_SKIP() << "Set ATLAS_GOLD166_DIR to check the local Gold166 linkers.";
  }
  QSet<QString> images;
  QSet<QString> swcs;
  qsizetype linkers = 0, broken = 0, partial = 0, relinked = 0, trees = 0;
  using Flag = QDirListing::IteratorFlag;
  for (const auto& entry : QDirListing(root, {"*.ano"}, Flag::FilesOnly | Flag::Recursive)) {
    SCOPED_TRACE(entry.fileName().toStdString());
    ++linkers;
    const auto project = ZVaa3DProject::read(entry.filePath());
    ASSERT_EQ(project.images.size(), 1);
    images.insert(project.images.front());
    if (!project.errors.isEmpty()) {
      ++broken;
      // One project has a valid first tree and a missing second tree.
      partial += !project.swcs.isEmpty();
      EXPECT_TRUE(project.errors.join('\n').contains("SWCFILE"));
    } else {
      EXPECT_FALSE(project.swcs.isEmpty());
    }
    relinked += project.relinked.size();
    trees += project.swcs.size();
    for (const auto& path : project.swcs) {
      swcs.insert(path);
    }
  }
  EXPECT_EQ(linkers, 331);
  EXPECT_EQ(images.size(), 164);
  EXPECT_EQ(broken, 2);
  EXPECT_EQ(partial, 1);
  EXPECT_EQ(relinked, 14);
  EXPECT_EQ(trees, 332);
  EXPECT_EQ(swcs.size(), 328);

  int duplicateIds = 0;
  for (const auto& path : swcs) {
    SCOPED_TRACE(path.toStdString());
    try {
      const ZSwc tree(path);
      EXPECT_FALSE(tree.empty());
    }
    catch (const ZException& ex) {
      EXPECT_TRUE(QString::fromUtf8(ex.what()).contains("Duplicate SWC node ID")) << ex.what();
      ++duplicateIds;
    }
  }
  EXPECT_EQ(duplicateIds, 11);
}

} // namespace
} // namespace nim
