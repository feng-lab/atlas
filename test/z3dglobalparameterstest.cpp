#include "z3dglobalparameters.h"
#include "z3drendererbase.h"
#include "z3dscratchresourcepool.h"
#include "z3dshadergroup.h"
#include "z3dtransferfunction.h"
#include "zcolormap.h"
#include "zimg.h"
#include "zparameteranimation.h"

#include <gtest/gtest.h>
#include <cstdint>
#include <utility>

namespace nim {
namespace {

template<class Parameter>
void checkLookupUpdates()
{
  const glm::col4 black(0, 0, 0, 255);
  const glm::col4 red(255, 0, 0, 255);
  const glm::col4 green(0, 255, 0, 255);
  Parameter live(QStringLiteral("Lookup"));
  Parameter key(live.name());
  live.get().reset(0., 1., black, red);
  key.get().reset(0., 1., black, green);

  // Both renderers reuse the uploaded table while its generation is unchanged.
  const auto previous = live.get().generation();
  live.readValue(key.jsonValue());
  EXPECT_EQ(live.get().mappedColor(1.), green);
  EXPECT_NE(live.get().generation(), previous);

  ZParameterAnimation track(live.name(), live.type());
  track.addKey(std::make_unique<ZParameterKey>(1., key));
  key.get().reset(0., 1., black, red);
  track.addKey(std::make_unique<ZParameterKey>(0., key));
  track.bindParameter(live);
  for (double time : {0., 1., 0.}) {
    SCOPED_TRACE(time);
    const auto generation = live.get().generation();
    track.setCurrentTime(time);
    EXPECT_EQ(live.get().mappedColor(1.), time == 0. ? red : green);
    EXPECT_NE(live.get().generation(), generation);
  }
}

TEST(Z3DColorLookupTest, SliceMapRefreshesOnSceneReadAndAnimation)
{
  checkLookupUpdates<ZColorMapParameter>();
}

TEST(Z3DColorLookupTest, TransferFunctionRefreshesOnSceneReadAndAnimation)
{
  checkLookupUpdates<Z3DTransferFunctionParameter>();
}

TEST(Z3DColorLookupTest, HistogramSourceDoesNotInvalidateUnchangedLookup)
{
  Z3DTransferFunctionParameter transfer(QStringLiteral("Lookup"));
  int edits = 0;
  int images = 0;
  QObject::connect(&transfer, &ZParameter::valueChanged, [&]() {
    ++edits;
  });
  QObject::connect(&transfer, &Z3DTransferFunctionParameter::histogramImageChanged, [&]() {
    ++images;
  });
  const auto generation = transfer.get().generation();
  const ZImgInfo info(4, 4, 1, 1, 1, 1, VoxelFormat::Unsigned);
  auto first = std::make_shared<ZImg>(info);
  transfer.setImage(first);
  transfer.setImage(first);
  transfer.setImage(std::make_shared<ZImg>(info));
  EXPECT_EQ(images, 2);
  EXPECT_EQ(edits, 0);
  EXPECT_EQ(transfer.get().generation(), generation);

  transfer.setImage(std::make_shared<ZImg>(ZImgInfo(4, 4, 1, 1, 1, 2, VoxelFormat::Unsigned)));
  EXPECT_EQ(images, 3);
  EXPECT_EQ(edits, 1);
}

TEST(Z3DColorLookupTest, MovedMapStillTracksEdits)
{
  ZColorMap source;
  ZColorMap moved(std::move(source));
  const auto generation = moved.generation();
  const glm::col4 red(255, 0, 0, 255);
  moved.setKeyColorL(0, red);
  EXPECT_EQ(moved.keyColorL(0), red);
  EXPECT_NE(moved.generation(), generation);
}

TEST(Z3DGlobalParametersTest, RendererStateAndScratchPoolAreInstanceLocal)
{
  Z3DScratchResourcePool firstPool(RenderBackend::OpenGL);
  Z3DScratchResourcePool secondPool(RenderBackend::OpenGL);
  Z3DGlobalParameters first(firstPool, RenderBackend::OpenGL);
  Z3DGlobalParameters second(secondPool, RenderBackend::OpenGL);

  EXPECT_EQ(&first.scratchPool(), &firstPool);
  EXPECT_EQ(&second.scratchPool(), &secondPool);
  EXPECT_NE(&first.rendererViewState(), &second.rendererViewState());
  EXPECT_NE(&first.rendererSceneState(), &second.rendererSceneState());

  first.ensureRendererState();
  second.ensureRendererState();
  const glm::vec4 firstCachedAmbient = first.rendererSceneState().sceneAmbient;
  const glm::vec4 secondCachedAmbient = second.rendererSceneState().sceneAmbient;

  const glm::vec4 updatedAmbient(0.7f, 0.6f, 0.5f, 1.0f);
  first.sceneAmbient.set(updatedAmbient);

  // Refreshing the second instance cannot consume the first instance's dirty
  // bit, and the first instance retains its cached value until it refreshes.
  second.ensureRendererState();
  EXPECT_EQ(first.rendererSceneState().sceneAmbient, firstCachedAmbient);
  EXPECT_EQ(second.rendererSceneState().sceneAmbient, secondCachedAmbient);

  first.ensureRendererState();
  EXPECT_EQ(first.rendererSceneState().sceneAmbient, updatedAmbient);
  EXPECT_EQ(second.rendererSceneState().sceneAmbient, secondCachedAmbient);
}

TEST(Z3DShaderGroupTest, SetupBeforeFirstDrawNeedsNoOpenGLContext)
{
  Z3DScratchResourcePool pool(RenderBackend::OpenGL);
  RendererParameterState parameters;
  RendererFrameState frame;
  RendererViewState view;
  RendererSceneState scene;
  Z3DRendererBase renderer(parameters, frame, view, scene, pool, RenderBackend::OpenGL);

  // This executable has no OpenGL context. Unused renderers must never
  // allocate a program, even if the scene changes while they are hidden.
  Z3DShaderGroup group(renderer);
  group.init({"line.vert", "line_func.frag"}, "", "", {"line.vert", "line.frag"});
  group.setHeader("#define USE_LINEAR_FOG\n");
  group.setHeader("");
}

TEST(Z3DRendererOwnershipTest, RejectsRenderTargetLeaseFromAnotherPhysicalPipeline)
{
  GTEST_FLAG_SET(death_test_style, "threadsafe");
  Z3DScratchResourcePool rendererPool(RenderBackend::OpenGL);
  Z3DScratchResourcePool foreignPool(RenderBackend::OpenGL);
  RendererParameterState parameters;
  RendererFrameState frame;
  RendererViewState view;
  RendererSceneState scene;
  Z3DRendererBase renderer(parameters, frame, view, scene, rendererPool, RenderBackend::OpenGL);

  // The ownership boundary runs before a backend can dereference the native
  // resource. A non-null sentinel therefore exercises only the pool-affinity
  // invariant and needs no OpenGL context or allocation.
  Z3DScratchResourcePool::RenderTargetLease foreignLease(foreignPool);
  foreignLease.renderTarget = reinterpret_cast<Z3DRenderTarget*>(std::uintptr_t{1u});
  EXPECT_DEATH((void)renderer.describeSurface(foreignLease), "different physical pipeline");
  foreignLease.renderTarget = nullptr;
}

TEST(Z3DRendererOwnershipTest, BorrowedLeasePreservesPoolAffinityWithoutSharingReleaseOwnership)
{
  Z3DScratchResourcePool pool(RenderBackend::OpenGL);
  bool sourceReleased = false;
  Z3DScratchResourcePool::RenderTargetLease source(pool);
  source.backend = RenderBackend::Vulkan;
  source.renderTarget = reinterpret_cast<Z3DRenderTarget*>(std::uintptr_t{1u});
  source.attachments = 2u;
  source.releaser = {[](void* payload) {
                       *static_cast<bool*>(payload) = true;
                     },
                     &sourceReleased};

  {
    auto view = source.borrowedView();
    EXPECT_EQ(view.ownerPool(), &pool);
    EXPECT_EQ(view.backend, source.backend);
    EXPECT_EQ(view.renderTarget, source.renderTarget);
    EXPECT_EQ(view.attachments, source.attachments);
    EXPECT_FALSE(view.releaser);
  }

  EXPECT_FALSE(sourceReleased);
  source.release();
  EXPECT_TRUE(sourceReleased);
}

TEST(Z3DRendererOwnershipTest, ScratchPoolRejectsDirectVulkanDeviceRetargeting)
{
  GTEST_FLAG_SET(death_test_style, "threadsafe");
  Z3DScratchResourcePool pool(RenderBackend::OpenGL);
  auto* firstDevice = reinterpret_cast<ZVulkanDevice*>(std::uintptr_t{1u});
  auto* secondDevice = reinterpret_cast<ZVulkanDevice*>(std::uintptr_t{2u});

  // No Vulkan method is called: sentinels exercise only the pool's immutable
  // binding transition contract.
  pool.setVulkanDevice(firstDevice);
  EXPECT_DEATH(pool.setVulkanDevice(secondDevice), "explicitly unbound");
  pool.setVulkanDevice(nullptr);
}

TEST(Z3DGlobalParametersTest, SavedPPLLUsesPeelingOnOpenGLAndCanReturnToVulkan)
{
  const QString ppll = QStringLiteral("Per-Pixel Fragment List (PPLL Exact)");
  const QString ddp = QStringLiteral("Dual Depth Peeling");
  Z3DScratchResourcePool sourcePool(RenderBackend::Vulkan);
  Z3DGlobalParameters source(sourcePool, RenderBackend::Vulkan);
  source.transparencyMethod.select(ppll);
  json::object saved;
  source.write(saved);
  ASSERT_TRUE(saved.contains("Transparency StringIntOption"));

  Z3DScratchResourcePool pool(RenderBackend::OpenGL);
  Z3DGlobalParameters parameters(pool, RenderBackend::OpenGL);
  parameters.read(saved);
  parameters.ensureRendererState();
  EXPECT_FALSE(parameters.transparencyMethod.hasOption(ppll));
  EXPECT_EQ(parameters.transparencyMethod.get(), ddp);
  EXPECT_EQ(parameters.rendererSceneState().transparency, TransparencyMode::DualDepthPeeling);

  parameters.renderBackend.select(enumToQString(RenderBackend::Vulkan));
  parameters.ensureRendererState();
  EXPECT_EQ(parameters.transparencyMethod.get(), ppll);
  EXPECT_EQ(parameters.rendererSceneState().transparency, TransparencyMode::PerPixelFragmentList);

  // Loading a deliberate DDP selection on Vulkan must still honor it.
  source.transparencyMethod.select(ddp);
  source.transparencyMethod.write(saved);
  parameters.read(saved);
  parameters.ensureRendererState();
  EXPECT_EQ(parameters.rendererSceneState().transparency, TransparencyMode::DualDepthPeeling);
}

TEST(Z3DGlobalParametersTest, PPLLAnimationKeyUsesPeelingOnOpenGL)
{
  Z3DScratchResourcePool pool(RenderBackend::OpenGL);
  Z3DGlobalParameters parameters(pool, RenderBackend::OpenGL);
  json::object key;
  key["time"] = 0.;
  key["type"] = "Switch";
  key["value"] = "Per-Pixel Fragment List (PPLL Exact)";
  json::object track;
  track["keys"] = json::array{key};
  std::unique_ptr<ZParameterAnimation> animation(ZParameterAnimation::create("Transparency StringIntOption", track));
  ASSERT_TRUE(animation);
  animation->bindParameter(parameters.transparencyMethod);
  animation->setCurrentTime(0.);
  parameters.ensureRendererState();
  EXPECT_EQ(parameters.rendererSceneState().transparency, TransparencyMode::DualDepthPeeling);
  EXPECT_FALSE(parameters.transparencyMethod.hasOption(QStringLiteral("Per-Pixel Fragment List (PPLL Exact)")));
}

TEST(Z3DGlobalParametersTest, FailedOpenGLInitializationKeepsVulkanTransparency)
{
  const auto ppll = QStringLiteral("Per-Pixel Fragment List (PPLL Exact)");
  const auto ddp = QStringLiteral("Dual Depth Peeling");
  for (const auto& method : {ppll, ddp, QStringLiteral("Weighted Average")}) {
    Z3DScratchResourcePool pool(RenderBackend::Vulkan);
    Z3DGlobalParameters parameters(pool, RenderBackend::Vulkan);
    parameters.transparencyMethod.select(method);
    int changes = 0;
    QObject::connect(&parameters.renderBackend, &ZStringIntOptionParameter::valueChanged, [&]() {
      ++changes;
      EXPECT_FALSE(parameters.transparencyMethod.hasOption(ppll));
      parameters.restoreBackendAfterFailedInitialization(RenderBackend::Vulkan);
    });
    parameters.renderBackend.select(enumToQString(RenderBackend::OpenGL));
    EXPECT_EQ(changes, 1);
    EXPECT_EQ(parameters.renderBackend.get(), enumToQString(RenderBackend::Vulkan));
    EXPECT_EQ(parameters.camera.get().getBackend(), RenderBackend::Vulkan);
    EXPECT_TRUE(parameters.transparencyMethod.hasOption(ppll));
    EXPECT_EQ(parameters.transparencyMethod.get(), method);
  }
}

TEST(Z3DGlobalParametersTest, FailedVulkanInitializationRestoresOpenGLAndCanRetry)
{
  Z3DScratchResourcePool scratchPool(RenderBackend::OpenGL);
  Z3DGlobalParameters parameters(scratchPool, RenderBackend::OpenGL);
  const QString openGL = enumToQString(RenderBackend::OpenGL);
  const QString vulkan = enumToQString(RenderBackend::Vulkan);
  const QString ddp = QStringLiteral("Dual Depth Peeling");
  const QString ppll = QStringLiteral("Per-Pixel Fragment List (PPLL Exact)");
  parameters.transparencyMethod.select(ddp);

  bool failFirstInitialization = true;
  int backendChangeCount = 0;
  QObject::connect(&parameters.renderBackend, &ZStringIntOptionParameter::valueChanged, [&]() {
    ++backendChangeCount;
    if (failFirstInitialization) {
      failFirstInitialization = false;
      EXPECT_EQ(parameters.renderBackend.get(), vulkan);
      EXPECT_EQ(parameters.transparencyMethod.get(), ppll);
      parameters.restoreBackendAfterFailedInitialization(RenderBackend::OpenGL);
    }
  });

  parameters.renderBackend.select(vulkan);
  EXPECT_EQ(backendChangeCount, 1);
  EXPECT_EQ(parameters.renderBackend.get(), openGL);
  EXPECT_EQ(parameters.renderBackend.associatedData(), static_cast<int>(RenderBackend::OpenGL));
  EXPECT_EQ(parameters.camera.get().getBackend(), RenderBackend::OpenGL);
  EXPECT_FALSE(parameters.transparencyMethod.hasOption(ppll));
  EXPECT_EQ(parameters.transparencyMethod.get(), ddp);

  // A retry must behave like the original OpenGL-to-Vulkan request.
  parameters.renderBackend.select(vulkan);
  EXPECT_EQ(backendChangeCount, 2);
  EXPECT_EQ(parameters.renderBackend.associatedData(), static_cast<int>(RenderBackend::Vulkan));
  EXPECT_TRUE(parameters.transparencyMethod.hasOption(ppll));
  EXPECT_EQ(parameters.transparencyMethod.get(), ppll);
}

} // namespace
} // namespace nim
