#include "zneuroglancerexternalsource.h"
#include "zneuroglancerprecomputedmesh.h"
#include "zexception.h"
#include "zremoteobjectstore.h"

#include <gtest/gtest.h>

#include <array>
#include <bit>
#include <deque>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace nim {
namespace {

using DesiredChunk = ZNeuroglancerPrecomputedMeshSource::MultiLodDesiredChunk;
using DrawChunk = ZNeuroglancerPrecomputedMeshSource::MultiLodDrawChunk;
using Manifest = ZNeuroglancerPrecomputedMeshSource::MultiLodManifest;
using OctreeNode = ZNeuroglancerPrecomputedMeshSource::MultiLodOctreeNode;

class FakeRemoteObjectStore final : public ZRemoteObjectStore
{
public:
  struct Request
  {
    std::string url;
    std::chrono::milliseconds timeout{0};
    std::vector<std::pair<std::string, std::string>> headers;
    std::optional<ZHttpByteRange> exactByteRange;
  };

  [[nodiscard]] folly::coro::Task<std::optional<ZHttpGetBytesResult>> getBytes(ZHttpGetRequest request) const override
  {
    requests.push_back(Request{.url = std::move(request.url),
                               .timeout = request.timeout,
                               .headers = std::move(request.headers),
                               .exactByteRange = request.exactByteRange});
    if (responses.empty()) {
      throw ZException("FakeRemoteObjectStore called without a queued response");
    }
    auto next = std::move(responses.front());
    responses.pop_front();
    co_return next;
  }

  mutable std::deque<std::optional<ZHttpGetBytesResult>> responses;
  mutable std::vector<Request> requests;
};

void appendU32LE(std::vector<uint8_t>& bytes, uint32_t value)
{
  bytes.push_back(static_cast<uint8_t>(value >> 0U));
  bytes.push_back(static_cast<uint8_t>(value >> 8U));
  bytes.push_back(static_cast<uint8_t>(value >> 16U));
  bytes.push_back(static_cast<uint8_t>(value >> 24U));
}

void appendF32LE(std::vector<uint8_t>& bytes, float value)
{
  appendU32LE(bytes, std::bit_cast<uint32_t>(value));
}

[[nodiscard]] ZHttpGetBytesResult makeHttpBytesResult(std::vector<uint8_t> body, uint16_t status = 200)
{
  ZHttpGetBytesResult result;
  result.status = status;
  result.encodedBodyBytes = body.size();
  result.body = std::move(body);
  result.source = ZHttpGetBytesSource::Network;
  return result;
}

[[nodiscard]] std::vector<uint8_t> makeSingleFragmentManifestBytes()
{
  std::vector<uint8_t> bytes;

  appendF32LE(bytes, 11.0F);
  appendF32LE(bytes, 22.0F);
  appendF32LE(bytes, 33.0F);

  appendF32LE(bytes, 44.0F);
  appendF32LE(bytes, 55.0F);
  appendF32LE(bytes, 66.0F);

  appendU32LE(bytes, 1U);

  appendF32LE(bytes, 1.0F);

  appendF32LE(bytes, 7.0F);
  appendF32LE(bytes, 8.0F);
  appendF32LE(bytes, 9.0F);

  appendU32LE(bytes, 1U);

  appendU32LE(bytes, 2U);
  appendU32LE(bytes, 3U);
  appendU32LE(bytes, 4U);
  appendU32LE(bytes, 0U);

  return bytes;
}

[[nodiscard]] Manifest makeSimpleManifest()
{
  Manifest manifest;
  manifest.chunkShape = glm::vec3(10.0F, 20.0F, 30.0F);
  manifest.gridOrigin = glm::vec3(5.0F, 6.0F, -50.0F);
  manifest.clipLowerBound = glm::vec3(20.0F, 23.0F, -50.0F);
  manifest.clipUpperBound = glm::vec3(40.0F, 45.0F, -20.0F);
  manifest.lodScales = {20.0F, 40.0F};
  manifest.vertexOffsets = {glm::vec3(0.0F), glm::vec3(0.0F)};
  manifest.octreeNodes = {
    OctreeNode{glm::uvec3(0U, 0U, 0U), 0U, 0U},
    OctreeNode{glm::uvec3(0U, 0U, 0U), 0U, 1U},
  };
  manifest.rowLods = {0U, 1U};
  manifest.offsets = {0U, 0U, 0U};
  return manifest;
}

[[nodiscard]] Manifest makeEightChildManifest()
{
  Manifest manifest;
  manifest.chunkShape = glm::vec3(10.0F, 20.0F, 30.0F);
  manifest.gridOrigin = glm::vec3(5.0F, 6.0F, -50.0F);
  manifest.clipLowerBound = glm::vec3(5.0F, 6.0F, -50.0F);
  manifest.clipUpperBound = glm::vec3(100.0F, 200.0F, 10.0F);
  manifest.lodScales = {20.0F, 40.0F};
  manifest.vertexOffsets = {glm::vec3(0.0F), glm::vec3(0.0F)};
  manifest.octreeNodes = {
    OctreeNode{glm::uvec3(0U, 0U, 0U), 0U, 0U},
    OctreeNode{glm::uvec3(1U, 0U, 0U), 0U, 0U},
    OctreeNode{glm::uvec3(0U, 1U, 0U), 0U, 0U},
    OctreeNode{glm::uvec3(1U, 1U, 0U), 0U, 0U},
    OctreeNode{glm::uvec3(0U, 0U, 1U), 0U, 0U},
    OctreeNode{glm::uvec3(1U, 0U, 1U), 0U, 0U},
    OctreeNode{glm::uvec3(0U, 1U, 1U), 0U, 0U},
    OctreeNode{glm::uvec3(1U, 1U, 1U), 0U, 0U},
    OctreeNode{glm::uvec3(0U, 0U, 0U), 0U, 8U},
  };
  manifest.rowLods = {0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 1U};
  manifest.offsets = std::vector<uint64_t>(manifest.octreeNodes.size() + 1U, 0U);
  return manifest;
}

[[nodiscard]] glm::mat4 makePerspectiveMvp(uint32_t viewportWidth, uint32_t viewportHeight)
{
  return glm::perspective(glm::half_pi<float>(), static_cast<float>(viewportWidth) / viewportHeight, 5.0F, 100.0F);
}

void expectDesiredChunk(const DesiredChunk& actual, uint32_t lod, uint32_t row, float renderScale, bool empty)
{
  EXPECT_EQ(actual.lod, lod);
  EXPECT_EQ(actual.row, row);
  EXPECT_FLOAT_EQ(actual.renderScale, renderScale);
  EXPECT_EQ(actual.empty, empty);
}

void expectDrawChunk(const DrawChunk& actual,
                     uint32_t lod,
                     uint32_t row,
                     uint32_t subChunkBegin,
                     uint32_t subChunkEnd,
                     float renderScale)
{
  EXPECT_EQ(actual.lod, lod);
  EXPECT_EQ(actual.row, row);
  EXPECT_EQ(actual.subChunkBegin, subChunkBegin);
  EXPECT_EQ(actual.subChunkEnd, subChunkEnd);
  EXPECT_FLOAT_EQ(actual.renderScale, renderScale);
}

TEST(ZNeuroglancerPrecomputedMeshTest, DesiredChunksSimpleManifestMatchesNeuroglancer)
{
  const Manifest manifest = makeSimpleManifest();
  const uint32_t viewportWidth = 640;
  const uint32_t viewportHeight = 480;
  const glm::mat4 modelViewProjection = makePerspectiveMvp(viewportWidth, viewportHeight);
  const auto clippingPlanes = ZNeuroglancerPrecomputedMeshSource::getFrustumPlanes(modelViewProjection);

  const auto coarseOnly = ZNeuroglancerPrecomputedMeshSource::desiredChunksForView(manifest,
                                                                                   modelViewProjection,
                                                                                   clippingPlanes,
                                                                                   1000.0F,
                                                                                   viewportWidth,
                                                                                   viewportHeight);
  ASSERT_EQ(coarseOnly.size(), 1U);
  expectDesiredChunk(coarseOnly[0], 1U, 1U, 960.0F, false);

  const auto refined = ZNeuroglancerPrecomputedMeshSource::desiredChunksForView(manifest,
                                                                                modelViewProjection,
                                                                                clippingPlanes,
                                                                                800.0F,
                                                                                viewportWidth,
                                                                                viewportHeight);
  ASSERT_EQ(refined.size(), 2U);
  expectDesiredChunk(refined[0], 1U, 1U, 960.0F, false);
  expectDesiredChunk(refined[1], 0U, 0U, 480.0F, false);
}

TEST(ZNeuroglancerPrecomputedMeshTest, DrawChunksFallBackToLoadedParents)
{
  const Manifest manifest = makeEightChildManifest();
  const uint32_t viewportWidth = 640;
  const uint32_t viewportHeight = 480;
  const glm::mat4 modelViewProjection = makePerspectiveMvp(viewportWidth, viewportHeight);
  const auto clippingPlanes = ZNeuroglancerPrecomputedMeshSource::getFrustumPlanes(modelViewProjection);

  const auto allLoaded = ZNeuroglancerPrecomputedMeshSource::chunksToDrawForView(
    manifest,
    modelViewProjection,
    clippingPlanes,
    4000.0F,
    viewportWidth,
    viewportHeight,
    [](uint32_t /*lod*/, uint32_t /*row*/, float /*renderScale*/) {
      return true;
    });
  ASSERT_EQ(allLoaded.size(), 1U);
  expectDrawChunk(allLoaded[0], 1U, 8U, 0U, 8U, 3840.0F);

  const auto mixed =
    ZNeuroglancerPrecomputedMeshSource::chunksToDrawForView(manifest,
                                                            modelViewProjection,
                                                            clippingPlanes,
                                                            1000.0F,
                                                            viewportWidth,
                                                            viewportHeight,
                                                            [](uint32_t /*lod*/, uint32_t row, float /*renderScale*/) {
                                                              return row != 4U;
                                                            });
  ASSERT_EQ(mixed.size(), 3U);
  expectDrawChunk(mixed[0], 1U, 8U, 0U, 5U, 3840.0F);
  expectDrawChunk(mixed[1], 0U, 5U, 0U, 1U, 1920.0F);
  expectDrawChunk(mixed[2], 1U, 8U, 6U, 8U, 3840.0F);
}

TEST(ZNeuroglancerPrecomputedMeshTest, StereoSelectsBothEdgesInOctreeOrderAndResolvesParentOnce)
{
  using Source = ZNeuroglancerPrecomputedMeshSource;
  const Manifest manifest = makeEightChildManifest();
  // Each eye sees a different child of the same parent.
  const auto left = glm::ortho(6.f, 14.f, 7.f, 23.f, 21.f, 49.f);
  const auto right = glm::ortho(16.f, 24.f, 7.f, 23.f, 21.f, 49.f);
  const auto leftOnly = Source::desiredChunksForViews(manifest, std::array{left}, 1000.f, 640, 480);
  const auto rightOnly = Source::desiredChunksForViews(manifest, std::array{right}, 1000.f, 640, 480);
  ASSERT_EQ(leftOnly.size(), 2U);
  ASSERT_EQ(rightOnly.size(), 2U);
  EXPECT_EQ(leftOnly[1].row, 0U);
  EXPECT_EQ(rightOnly[1].row, 1U);

  for (const auto& eyes : {
         std::array{left,  right},
         std::array{right, left }
  }) {
    const auto desired = Source::desiredChunksForViews(manifest, eyes, 1000.f, 640, 480);
    ASSERT_EQ(desired.size(), 3U);
    expectDesiredChunk(desired[0], 1U, 8U, 6400.f, false);
    expectDesiredChunk(desired[1], 0U, 0U, 3200.f, false);
    expectDesiredChunk(desired[2], 0U, 1U, 3200.f, false);

    const auto loaded = Source::chunksToDraw(manifest, desired, [](uint32_t, uint32_t, float) {
      return true;
    });
    ASSERT_EQ(loaded.size(), 3U);
    expectDrawChunk(loaded[0], 0U, 0U, 0U, 1U, 3200.f);
    expectDrawChunk(loaded[1], 0U, 1U, 0U, 1U, 3200.f);
    expectDrawChunk(loaded[2], 1U, 8U, 2U, 8U, 6400.f);

    const auto missingLeft = Source::chunksToDraw(manifest, desired, [](uint32_t, uint32_t row, float) {
      return row != 0U;
    });
    ASSERT_EQ(missingLeft.size(), 3U);
    expectDrawChunk(missingLeft[0], 1U, 8U, 0U, 1U, 6400.f);
    expectDrawChunk(missingLeft[1], 0U, 1U, 0U, 1U, 3200.f);
    expectDrawChunk(missingLeft[2], 1U, 8U, 2U, 8U, 6400.f);
  }
}

TEST(ZNeuroglancerPrecomputedMeshTest, StereoUsesFinestDetailOnlyWhereThatEyeCanSee)
{
  using Source = ZNeuroglancerPrecomputedMeshSource;
  const Manifest manifest = makeEightChildManifest();
  // The wide view sees both children but requests only the parent. The other
  // view needs finer detail on the right and cannot see the left child.
  const auto wide = glm::ortho(4.f, 36.f, 0.f, 32.f, 21.f, 49.f);
  const auto narrow = glm::ortho(16.f, 24.f, 7.f, 23.f, 21.f, 49.f);
  const auto coarse = Source::desiredChunksForViews(manifest, std::array{wide}, 2000.f, 640, 480);
  ASSERT_EQ(coarse.size(), 1U);
  expectDesiredChunk(coarse[0], 1U, 8U, 1600.f, false);
  for (const auto& eyes : {
         std::array{wide,   narrow},
         std::array{narrow, wide  }
  }) {
    const auto desired = Source::desiredChunksForViews(manifest, eyes, 2000.f, 640, 480);
    ASSERT_EQ(desired.size(), 2U);
    expectDesiredChunk(desired[0], 1U, 8U, 6400.f, false);
    expectDesiredChunk(desired[1], 0U, 1U, 3200.f, false);
  }
}

TEST(ZNeuroglancerPrecomputedMeshTest, IdenticalPerspectiveEyesMatchMonoWithoutDuplicates)
{
  using Source = ZNeuroglancerPrecomputedMeshSource;
  const Manifest manifest = makeEightChildManifest();
  const auto mvp = makePerspectiveMvp(640, 480);
  const auto mono = Source::desiredChunksForView(manifest, mvp, Source::getFrustumPlanes(mvp), 1000.f, 640, 480);
  const auto stereo = Source::desiredChunksForViews(manifest, std::array{mvp, mvp}, 1000.f, 640, 480);
  ASSERT_EQ(mono.size(), 3U);
  ASSERT_EQ(stereo.size(), mono.size());
  for (size_t i = 0; i < mono.size(); ++i) {
    expectDesiredChunk(stereo[i], mono[i].lod, mono[i].row, mono[i].renderScale, mono[i].empty);
  }
}

TEST(ZNeuroglancerPrecomputedMeshTest, ExternalSourceJsonRoundTripsBaseGeometry)
{
  const json::value v = makeNeuroglancerMeshExternalSourceJson(QStringLiteral("precomputed://gs://bucket/seg"),
                                                               QStringLiteral("precomputed://gs://bucket/seg/mesh/"),
                                                               42,
                                                               std::array<double, 3>{8.0, 8.0, 30.0},
                                                               std::array<int64_t, 3>{1, 2, 3});

  const auto keyOpt = parseNeuroglancerMeshExternalSourceKey(v);
  ASSERT_TRUE(keyOpt.has_value());
  const auto& sourceObj = v.as_object();
  EXPECT_EQ(keyOpt->rootUrl, json::value_to<QString>(sourceObj.at("segmentation_root_url")));
  EXPECT_EQ(keyOpt->meshSourceDirUrl, json::value_to<QString>(sourceObj.at("mesh_source_url")));
  EXPECT_EQ(keyOpt->segmentId, 42U);
  ASSERT_TRUE(keyOpt->baseResolutionNm.has_value());
  ASSERT_TRUE(keyOpt->baseVoxelOffset.has_value());
  EXPECT_EQ(*keyOpt->baseResolutionNm, (std::array<double, 3>{8.0, 8.0, 30.0}));
  EXPECT_EQ(*keyOpt->baseVoxelOffset, (std::array<int64_t, 3>{1, 2, 3}));

  const QString keyWithGeometry = neuroglancerMeshKeyString(keyOpt->rootUrl,
                                                            keyOpt->meshSourceDirUrl,
                                                            keyOpt->segmentId,
                                                            keyOpt->baseResolutionNm,
                                                            keyOpt->baseVoxelOffset);
  const QString keyWithoutGeometry =
    neuroglancerMeshKeyString(keyOpt->rootUrl, keyOpt->meshSourceDirUrl, keyOpt->segmentId);
  EXPECT_NE(keyWithGeometry, keyWithoutGeometry);
}

TEST(ZNeuroglancerPrecomputedMeshTest, ExternalSourceCompatTreatsMissingGeometryAsSameObject)
{
  const json::value legacy =
    makeNeuroglancerMeshExternalSourceJson(QStringLiteral("precomputed://gs://bucket/seg"),
                                           QStringLiteral("precomputed://gs://bucket/seg/mesh/"),
                                           42);
  const json::value normalized =
    makeNeuroglancerMeshExternalSourceJson(QStringLiteral("precomputed://gs://bucket/seg"),
                                           QStringLiteral("precomputed://gs://bucket/seg/mesh/"),
                                           42,
                                           std::array<double, 3>{8.0, 8.0, 30.0},
                                           std::array<int64_t, 3>{1, 2, 3});
  const json::value differentGeometry =
    makeNeuroglancerMeshExternalSourceJson(QStringLiteral("precomputed://gs://bucket/seg"),
                                           QStringLiteral("precomputed://gs://bucket/seg/mesh/"),
                                           42,
                                           std::array<double, 3>{16.0, 16.0, 30.0},
                                           std::array<int64_t, 3>{1, 2, 3});

  const auto legacyKey = parseNeuroglancerMeshExternalSourceKey(legacy);
  const auto normalizedKey = parseNeuroglancerMeshExternalSourceKey(normalized);
  const auto differentGeometryKey = parseNeuroglancerMeshExternalSourceKey(differentGeometry);
  ASSERT_TRUE(legacyKey.has_value());
  ASSERT_TRUE(normalizedKey.has_value());
  ASSERT_TRUE(differentGeometryKey.has_value());

  EXPECT_TRUE(sameNeuroglancerMeshSourceCompat(*legacyKey, *normalizedKey));
  EXPECT_TRUE(sameNeuroglancerMeshSourceCompat(*normalizedKey, *legacyKey));
  EXPECT_FALSE(sameNeuroglancerMeshSourceCompat(*normalizedKey, *differentGeometryKey));
}

TEST(ZNeuroglancerPrecomputedMeshTest, ParsesMultiLodManifestVectorsInStorageOrder)
{
  auto store = std::make_shared<FakeRemoteObjectStore>();

  const std::string infoJson = R"json(
{
  "@type": "neuroglancer_multilod_draco",
  "lod_scale_multiplier": 1,
  "vertex_quantization_bits": 16
}
)json";
  store->responses.push_back(makeHttpBytesResult(std::vector<uint8_t>(infoJson.begin(), infoJson.end())));
  store->responses.push_back(makeHttpBytesResult(makeSingleFragmentManifestBytes()));

  const auto source = ZNeuroglancerPrecomputedMeshSource::open(QUrl(QStringLiteral("https://example.com/mesh_order/")),
                                                               std::array<double, 3>{1.0, 1.0, 1.0},
                                                               std::array<int64_t, 3>{0, 0, 0},
                                                               std::chrono::milliseconds{123},
                                                               store);
  ASSERT_TRUE(source);
  ASSERT_TRUE(source->supportsRuntimeLod());

  const auto manifest = source->loadManifestBlocking(42U);
  ASSERT_TRUE(manifest);

  EXPECT_FLOAT_EQ(manifest->chunkShape.x, 11.0F);
  EXPECT_FLOAT_EQ(manifest->chunkShape.y, 22.0F);
  EXPECT_FLOAT_EQ(manifest->chunkShape.z, 33.0F);

  EXPECT_FLOAT_EQ(manifest->gridOrigin.x, 44.0F);
  EXPECT_FLOAT_EQ(manifest->gridOrigin.y, 55.0F);
  EXPECT_FLOAT_EQ(manifest->gridOrigin.z, 66.0F);

  ASSERT_EQ(manifest->vertexOffsets.size(), 1U);
  EXPECT_FLOAT_EQ(manifest->vertexOffsets[0].x, 7.0F);
  EXPECT_FLOAT_EQ(manifest->vertexOffsets[0].y, 8.0F);
  EXPECT_FLOAT_EQ(manifest->vertexOffsets[0].z, 9.0F);

  ASSERT_EQ(manifest->octreeNodes.size(), 1U);
  EXPECT_EQ(manifest->octreeNodes[0].gridPosition.x, 2U);
  EXPECT_EQ(manifest->octreeNodes[0].gridPosition.y, 3U);
  EXPECT_EQ(manifest->octreeNodes[0].gridPosition.z, 4U);

  EXPECT_FLOAT_EQ(manifest->clipLowerBound.x, 66.0F);
  EXPECT_FLOAT_EQ(manifest->clipLowerBound.y, 121.0F);
  EXPECT_FLOAT_EQ(manifest->clipLowerBound.z, 198.0F);
  EXPECT_FLOAT_EQ(manifest->clipUpperBound.x, 77.0F);
  EXPECT_FLOAT_EQ(manifest->clipUpperBound.y, 143.0F);
  EXPECT_FLOAT_EQ(manifest->clipUpperBound.z, 231.0F);

  // The retained manifest must also serve row lookups. This empty row needs no fragment request.
  ASSERT_TRUE(source->loadChunkMeshBlocking(42U, 0U));
  EXPECT_EQ(source->loadManifestBlocking(42U), manifest);
  ASSERT_EQ(store->requests.size(), 2U);
  EXPECT_EQ(store->requests[0].url, "https://example.com/mesh_order/info");
  EXPECT_EQ(store->requests[1].url, "https://example.com/mesh_order/42.index");
}

} // namespace
} // namespace nim
