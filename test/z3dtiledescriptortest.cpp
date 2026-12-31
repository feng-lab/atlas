#include "z3dtiledescriptor.h"
#include "z3dcamera.h"
#include "z3dcameraparameter.h"
#include "z3dinteractionhandler.h"
#include "z3dperspectivebounds.h"
#include "z3draysetup.h"
#include "z3dtraceview.h"
#include "z3dvolumeprojection.h"
#include "zmesh.h"
#include "z3drenderedframe.h"
#include "z3drendererstates.h"
#include "z3dexportcapacityerror.h"
#include "zvulkanblockidplan.h"
#include "zvulkanppllstorage.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <vector>

namespace nim {
namespace {

// Compile the shared scalar GLSL function as C++ so the CPU oracle checks the shader's actual crossing.
using glm::vec2;
#include "Resources/shader/volume_projection.glslinc"
#include "Resources/shader/paged_lod_transition.glslinc"

const Z3DTileDescriptor& descriptorAt(const std::vector<Z3DTileDescriptor>& descriptors, glm::uvec2 validOutputOrigin)
{
  const auto tileIt = std::find_if(descriptors.begin(), descriptors.end(), [validOutputOrigin](const auto& tile) {
    return tile.validOutputOrigin() == validOutputOrigin;
  });
  CHECK(tileIt != descriptors.end());
  return *tileIt;
}

TEST(Z3DCameraClippingTest, ScreenDepthMatchesTheDepthAttachment)
{
  const glm::ivec4 viewport(11, 17, 320, 240);
  constexpr float nearPlane = 1.f;
  constexpr float farPlane = 16.f;
  for (const auto backend : {RenderBackend::OpenGL, RenderBackend::Vulkan}) {
    Z3DCamera camera(backend);
    camera.setCamera({0.f, 0.f, 0.f}, {0.f, 0.f, -4.f}, {0.f, 1.f, 0.f});
    camera.setFrustum(glm::radians(45.f), 1.f, nearPlane, farPlane);
    for (const auto projection : {Z3DCamera::ProjectionType::Perspective, Z3DCamera::ProjectionType::Orthographic}) {
      camera.setProjectionType(projection);
      for (const auto eye : {MonoEye, LeftEye, RightEye}) {
        for (const float distance : {nearPlane, 4.f, farPlane}) {
          // Use independently computed window depth. Two incorrect mappings can still round-trip.
          const float depth = camera.isPerspectiveProjection()
                                ? (1.f - nearPlane / distance) * farPlane / (farPlane - nearPlane)
                                : (distance - nearPlane) / (farPlane - nearPlane);
          const glm::vec3 world(0.125f, -0.25f, -distance);
          const auto screen = camera.worldToScreen(world, viewport, eye);
          EXPECT_NEAR(screen.z, depth, 1e-6f);
          const auto picked = camera.screenToWorld({screen.x, screen.y, depth}, viewport, eye);
          EXPECT_NEAR(glm::distance(picked, world), 0.f, 1e-4f);
        }
      }
    }
  }
}

TEST(Z3DCameraClippingTest, NearPlanePreservesFramingAndFallsBackForOrthographicViews)
{
  const ZBBox<glm::dvec3> bounds({-900., -900., -900.}, {900., 900., 900.});
  for (const auto backend : {RenderBackend::OpenGL, RenderBackend::Vulkan}) {
    Z3DCamera camera(backend);
    camera.setCamera({0.f, 0.f, 100.f}, {0.f, 0.f, 0.f}, {0.f, 1.f, 0.f});
    camera.setWindowAspectRatio(1.37f);
    camera.resetCameraNearFarPlane(bounds);
    const auto original = camera;
    camera.resetCameraNearFarPlane(bounds, 80.);
    EXPECT_FLOAT_EQ(camera.nearDist(), original.nearDist() * 64.f);
    EXPECT_FLOAT_EQ(camera.farDist(), original.farDist());
    for (const auto eye : {MonoEye, LeftEye, RightEye}) {
      for (int column = 0; column < 3; ++column) {
        EXPECT_EQ(glm::vec2(camera.projectionMatrix(eye)[column]), glm::vec2(original.projectionMatrix(eye)[column]));
      }
    }
    camera.resetCameraNearFarPlane(bounds, std::numeric_limits<double>::infinity());
    EXPECT_EQ(camera, original);
    camera.setProjectionType(Z3DCamera::ProjectionType::Orthographic);
    camera.resetCameraNearFarPlane(bounds, 80.);
    EXPECT_FLOAT_EQ(camera.nearDist(), original.nearDist());
  }
}

TEST(Z3DCameraClippingTest, TrackballPanAndObjectDragFollowScreenDelta)
{
  struct Trackball : Z3DTrackballInteractionHandler
  {
    using Z3DTrackballInteractionHandler::Z3DTrackballInteractionHandler;
    using Z3DTrackballInteractionHandler::shift;
  };
  const glm::ivec2 start(300, 220);
  const glm::ivec2 delta(13, -7);
  const glm::ivec4 viewport(0, 0, 1280, 960);
  const ZBBox<glm::dvec3> bounds({-900., -900., -900.}, {900., 900., 900.});
  for (const auto backend : {RenderBackend::OpenGL, RenderBackend::Vulkan}) {
    for (const auto projection : {Z3DCamera::ProjectionType::Perspective, Z3DCamera::ProjectionType::Orthographic}) {
      Z3DCamera camera(backend);
      camera.setProjectionType(projection);
      camera.setCamera({48.f, 20.f, 110.f}, {1.f, 2.f, 0.f}, {0.f, 1.f, 0.f});
      camera.setWindowAspectRatio(4.f / 3.f);
      camera.resetCameraNearFarPlane(bounds);
      Z3DCameraParameter parameter(QStringLiteral("Camera"), camera);
      Trackball trackball(QStringLiteral("Pan"), &parameter);
      glm::vec3 move(0.f);
      QObject::connect(&trackball, &Trackball::objectsMoved, [&](double x, double y, double z) {
        move = glm::vec3(x, y, z);
      });
      trackball.setMoveObjects(true);
      trackball.shift(start, start + delta, viewport.z, viewport.w);
      const auto& p = camera.projectionMatrix(MonoEye);
      const auto eye = camera.vectorWorldToEye(move);
      const float w = camera.isPerspectiveProjection() ? camera.centerDist() : 1.f;
      EXPECT_NEAR(eye.x * p[0][0] * viewport.z / (2.f * w), delta.x, 1e-4f);
      EXPECT_NEAR(eye.y * p[1][1] * viewport.w / (2.f * w), delta.y, 1e-4f);
      EXPECT_NEAR(eye.z, 0.f, 1e-5f);
      const auto original = move;
      parameter.resetCameraNearFarPlane(bounds, 80.);
      trackball.shift(start, start + delta, viewport.z, viewport.w);
      EXPECT_EQ(move, original);
      trackball.setMoveObjects(false);
      trackball.shift(start, start + delta, viewport.z, viewport.w);
      EXPECT_EQ(parameter.get().eye(), camera.eye() - original);
      EXPECT_EQ(parameter.get().center(), camera.center() - original);
    }
  }
}

TEST(Z3DTrackballTest, ReleaseCompletesOnlyAnActiveDrag)
{
  for (const auto modifier : {Qt::NoModifier, Qt::ControlModifier, Qt::ShiftModifier, Qt::AltModifier}) {
    SCOPED_TRACE(static_cast<int>(modifier));
    Z3DCamera camera;
    camera.setCamera({48.f, 20.f, 110.f}, {1.f, 2.f, 0.f}, {0.f, 1.f, 0.f});
    Z3DCameraParameter parameter(QStringLiteral("Camera"), camera);
    Z3DTrackballInteractionHandler trackball(QStringLiteral("Trackball"), &parameter);
    auto modifiers = Qt::KeyboardModifiers(modifier);
    const auto send = [&](QEvent::Type type, int x, int height = 960) {
      const QPointF pos(x, 220);
      QMouseEvent event(type,
                        pos,
                        pos,
                        type == QEvent::MouseMove ? Qt::NoButton : Qt::LeftButton,
                        type == QEvent::MouseButtonRelease ? Qt::NoButton : Qt::LeftButton,
                        modifiers);
      event.ignore();
      trackball.onEvent(&event, 1280, height);
      return event.isAccepted();
    };
    send(QEvent::MouseButtonPress, 300);
    EXPECT_FALSE(send(QEvent::MouseButtonRelease, 301));
    EXPECT_EQ(parameter.get(), camera);

    send(QEvent::MouseButtonPress, 300);
    send(QEvent::MouseMove, 340);
    const auto intermediate = parameter.get();
    trackball.cancelMouseGesture();
    EXPECT_FALSE(send(QEvent::MouseButtonRelease, 360));
    EXPECT_EQ(parameter.get(), intermediate);

    parameter.set(camera);
    send(QEvent::MouseButtonPress, 300);
    send(QEvent::MouseMove, 340);
    send(QEvent::MouseMove, 360);
    const auto expected = parameter.get();
    EXPECT_NE(expected, intermediate);
    EXPECT_FALSE(send(QEvent::MouseButtonRelease, 360, 980));
    EXPECT_EQ(parameter.get(), expected);

    parameter.set(camera);
    send(QEvent::MouseButtonPress, 300);
    send(QEvent::MouseMove, 340);
    EXPECT_FALSE(send(QEvent::MouseButtonRelease, 360));
    EXPECT_EQ(parameter.get(), expected);

    // Even an unbound modifier combination must terminate the previous drag.
    parameter.set(camera);
    send(QEvent::MouseButtonPress, 300);
    send(QEvent::MouseMove, 340);
    modifiers = Qt::ShiftModifier | Qt::ControlModifier;
    send(QEvent::MouseButtonRelease, 340);
    send(QEvent::MouseButtonPress, 350);
    modifiers = modifier;
    send(QEvent::MouseButtonRelease, 360);
    EXPECT_EQ(parameter.get(), intermediate);

    if (modifier == Qt::ShiftModifier) {
      std::vector<glm::dvec3> deltas;
      QObject::connect(&trackball, &Z3DTrackballInteractionHandler::objectsMoved, [&](double x, double y, double z) {
        deltas.emplace_back(x, y, z);
      });
      trackball.setMoveObjects(true);
      send(QEvent::MouseButtonPress, 300);
      send(QEvent::MouseMove, 340);
      send(QEvent::MouseButtonRelease, 360);
      ASSERT_EQ(deltas.size(), 2u);
      EXPECT_EQ(deltas[0], 2. * deltas[1]);
      EXPECT_EQ(parameter.get(), intermediate);
    }
  }
}

TEST(Z3DCameraClippingTest, FullFrameBoundsContainBothEyeFrustaAcrossConvergence)
{
  Z3DCamera camera;
  camera.setCamera({100.f, -200.f, 300.f}, {11.f, 18.f, 0.f}, {0.f, 1.f, 0.f});
  camera.setWindowAspectRatio(1.6f);
  const Z3DPerspectiveBounds view(camera);
  for (const auto eye : {MonoEye, LeftEye, RightEye}) {
    const auto& projection = camera.projectionMatrix(eye);
    for (const float depth : {1.f, camera.centerDist(), 2.f * camera.centerDist()}) {
      for (const float x : {-1.f, 1.f}) {
        for (const float y : {-1.f, 1.f}) {
          const glm::vec2 slope =
            (glm::vec2(x, y) + glm::vec2(projection[2])) / glm::vec2(projection[0].x, projection[1].y);
          const auto point = camera.inverseViewMatrix(eye) * glm::vec4(slope * depth, -depth, 1.f);
          EXPECT_LE(view.nearestDepth(ZBBox<glm::dvec3>(glm::dvec3(point))), depth);
        }
      }
    }
  }
}

void expectTileProjectionMatchesFullCamera(RenderBackend backend, Z3DCamera::ProjectionType projectionType)
{
  const glm::uvec2 fullExtent(700, 500);
  const auto descriptors = makeZ3DTileDescriptors(fullExtent, glm::uvec2(300, 200), 20);
  const Z3DTileDescriptor& tile = descriptorAt(descriptors, glm::uvec2(300, 200));

  Z3DCamera fullCamera(backend);
  fullCamera.setCamera(glm::vec3(0.f, 0.f, 5.f), glm::vec3(0.f), glm::vec3(0.f, 1.f, 0.f));
  fullCamera.setFrustum(glm::radians(45.f), 1.f, 0.1f, 50.f);
  fullCamera.setWindowAspectRatio(static_cast<float>(fullExtent.x) / fullExtent.y);
  fullCamera.setProjectionType(projectionType);

  Z3DCamera tileCamera = fullCamera;
  tileCamera.setTileFrustum(tile.normalizedLeft(),
                            tile.normalizedRight(),
                            tile.normalizedBottom(),
                            tile.normalizedTop());

  const std::vector<glm::vec3> worldPoints{
    glm::vec3(0.f, 0.f, 0.f),
    glm::vec3(0.2f, 0.1f, 0.f),
    glm::vec3(-0.2f, -0.1f, 0.f),
  };
  const glm::ivec4 fullViewport(0, 0, fullExtent.x, fullExtent.y);
  const glm::uvec2 attachmentExtent = tile.attachmentExtent();
  const glm::dvec2 expandedRenderOrigin(tile.normalizedLeft() * fullExtent.x, tile.normalizedBottom() * fullExtent.y);
  const glm::ivec4 tileViewport(0, 0, attachmentExtent.x, attachmentExtent.y);
  for (const auto eye : {MonoEye, LeftEye, RightEye}) {
    for (const glm::vec3& worldPoint : worldPoints) {
      const glm::vec3 fullScreen = fullCamera.worldToScreen(worldPoint, fullViewport, eye);
      const glm::vec3 tileScreen = tileCamera.worldToScreen(worldPoint, tileViewport, eye);
      EXPECT_NEAR(tileScreen.x, fullScreen.x - static_cast<float>(expandedRenderOrigin.x), 1e-3f);
      EXPECT_NEAR(tileScreen.y, fullScreen.y - static_cast<float>(expandedRenderOrigin.y), 1e-3f);
    }
  }
}

TEST(Z3DTileDescriptorTest, RejectsOnlyBoundsCompletelyOutsideTheGuardedPerspectiveTile)
{
  const Z3DTileDescriptor tile({400, 400}, {200, 100}, {100, 200}, 10);
  const auto outside = [&](glm::dvec3 lo, glm::dvec3 hi, float shift = 0.f) {
    return Z3DPerspectiveBounds::outsideViewport({lo, hi}, tile, {1.f, 1.f, shift, 0.f}, 1.);
  };
  // At depth 100 the guarded tile covers [-5,55] horizontally and [-55,55] vertically.
  EXPECT_TRUE(outside({-9., -1., -100.}, {-6., 1., -100.}));
  EXPECT_TRUE(outside({56., -1., -100.}, {60., 1., -100.}));
  EXPECT_TRUE(outside({0., -60., -100.}, {1., -56., -100.}));
  EXPECT_TRUE(outside({0., 56., -100.}, {1., 60., -100.}));
  EXPECT_FALSE(outside({-9., -1., -100.}, {-5., 1., -100.}));
  EXPECT_FALSE(outside({54., -1., -100.}, {60., 1., -100.}));
  // Crossing segment, far end entering the frustum, eye shift and near-plane crossing.
  EXPECT_FALSE(outside({-30., 0., -100.}, {70., 0., -100.}));
  EXPECT_FALSE(outside({56., -1., -110.}, {60., 1., -100.}));
  EXPECT_FALSE(outside({56., -1., -100.}, {60., 1., -100.}, 0.02f));
  EXPECT_FALSE(outside({56., -1., -100.}, {60., 1., -1.}));
  EXPECT_FALSE(outside({56., -1., -100.}, {60., 1., 5.}));
}

TEST(Z3DTileDescriptorTest, FullViewportKeepsPerspectiveBoundsTouchingEitherEye)
{
  const auto outside = [](glm::dvec3 lo, glm::dvec3 hi, float shift = 0.f) {
    return Z3DPerspectiveBounds::outsideViewport({lo, hi}, std::nullopt, {1.f, 0.5f, shift, 0.f}, 1.);
  };
  EXPECT_TRUE(outside({101., 0., -100.}, {104., 1., -100.}));
  EXPECT_FALSE(outside({101., 0., -100.}, {104., 1., -100.}, 0.02f));
  EXPECT_TRUE(outside({-104., 0., -100.}, {-101., 1., -100.}));
  EXPECT_FALSE(outside({-104., 0., -100.}, {-101., 1., -100.}, -0.02f));
  EXPECT_TRUE(outside({0., 51., -100.}, {1., 54., -100.}));
  EXPECT_FALSE(outside({0., 50., -100.}, {1., 54., -100.}));
  EXPECT_FALSE(outside({0., 51., -102.}, {1., 54., -100.}));
  EXPECT_FALSE(outside({0., 51., -100.}, {1., 54., -1.}));
}

TEST(Z3DTileDescriptorTest, StereoUsesCurrentPoseAndFrustumRegardlessOfUpdateOrder)
{
  for (const auto backend : {RenderBackend::OpenGL, RenderBackend::Vulkan}) {
    for (const auto projection : {Z3DCamera::ProjectionType::Perspective, Z3DCamera::ProjectionType::Orthographic}) {
      Z3DCamera camera(backend);
      camera.setProjectionType(projection);
      camera.setCamera({2, 3, 10}, {2, 3, 0}, {0, 1, 0.5f});
      camera.resetCameraNearFarPlane(-3, 3, -4, 4, -2, 2);
      Z3DCamera reference(backend);
      reference.setFrustum(camera.fieldOfView(), camera.aspectRatio(), camera.nearDist(), camera.farDist());
      reference.setCamera({2, 3, 10}, {2, 3, 0}, {0, 1, 0.5f});
      reference.setProjectionType(projection);
      for (const auto eye : {LeftEye, RightEye, MonoEye}) {
        EXPECT_EQ(camera.viewMatrix(eye), reference.viewMatrix(eye));
        EXPECT_EQ(camera.projectionViewMatrix(eye), reference.projectionViewMatrix(eye));
        EXPECT_EQ(camera.projectionViewMatrix(eye), camera.projectionMatrix(eye) * camera.viewMatrix(eye));
      }
    }
  }
}

TEST(Z3DTileDescriptorTest, SmallSceneClippingDoesNotDependOnPreviousBounds)
{
  for (const auto backend : {RenderBackend::OpenGL, RenderBackend::Vulkan}) {
    Z3DCamera camera(backend);
    camera.setProjectionType(Z3DCamera::ProjectionType::Orthographic);
    auto direct = camera;
    camera.resetCameraNearFarPlane(-1, 1, -1, 1, -2e-5, -1e-5);
    // Small absolute changes can still move a substantial fraction of the view.
    camera.resetCameraNearFarPlane(-1, 1, -1, 1, -2.05e-5, -1.05e-5);
    direct.resetCameraNearFarPlane(-1, 1, -1, 1, -2.05e-5, -1.05e-5);
    for (const auto eye : {MonoEye, LeftEye, RightEye}) {
      EXPECT_EQ(camera.projectionViewMatrix(eye), direct.projectionViewMatrix(eye));
    }
  }
}

TEST(Z3DTileDescriptorTest, PerspectiveStereoConvergesAtTargetAcrossClipRanges)
{
  const glm::ivec4 viewport(0, 0, 1280, 960);
  for (const auto backend : {RenderBackend::OpenGL, RenderBackend::Vulkan}) {
    Z3DCamera camera(backend);
    camera.setCamera({2, 3, 10}, {2, 3, 0}, {0, 1, 0.5f});
    const auto initial = camera;
    for (const auto nearPlane : {0.1f, 3.f}) {
      camera.setNearDist(nearPlane);
      for (const auto eye : {LeftEye, RightEye}) {
        EXPECT_EQ(camera.viewMatrix(eye), initial.viewMatrix(eye));
        const auto target = camera.worldToScreen({2, 3, 0}, viewport, eye);
        EXPECT_NEAR(target.x, 640.f, 1e-3f);
        const auto front = camera.worldToScreen({2, 3, 5}, viewport, eye);
        const auto back = camera.worldToScreen({2, 3, -5}, viewport, eye);
        EXPECT_GT(eye == LeftEye ? front.x - target.x : target.x - front.x, 0.f);
        EXPECT_LT(eye == LeftEye ? back.x - target.x : target.x - back.x, 0.f);
        EXPECT_EQ(front.y, target.y);
        EXPECT_EQ(front.z, camera.worldToScreen({2, 3, 5}, viewport).z);
      }
    }
  }
}

TEST(Z3DTileDescriptorTest, SupersamplingClampsAtFrameEdgesButKeepsInteriorGuards)
{
  RendererViewState view;
  const glm::vec4 unrestricted(0.f, 0.f, 1.f, 1.f);
  EXPECT_EQ(view.supersampleUvBounds({12, 12}, {24, 24}), unrestricted);

  view.tile = Z3DTileDescriptor({20, 17}, {0, 4}, {8, 8}, 2);
  EXPECT_EQ(view.supersampleUvBounds({12, 12}, {24, 24}), glm::vec4(2.5f / 12.f, 0.f, 1.f, 1.f));
  EXPECT_EQ(view.supersampleUvBounds({12, 12}, {12, 12}), unrestricted);
  EXPECT_EQ(view.supersampleUvBounds({24, 24}, {12, 12}), unrestricted);

  // The tile below a one-pixel tail can still sample that last row.
  view.tile = Z3DTileDescriptor({20, 17}, {8, 8}, {8, 8}, 2);
  EXPECT_EQ(view.supersampleUvBounds({12, 12}, {24, 24}), glm::vec4(0.f, 0.f, 1.f, 10.5f / 12.f));
  view.tile = Z3DTileDescriptor({20, 17}, {16, 16}, {4, 1}, 2);
  EXPECT_EQ(view.supersampleUvBounds({8, 5}, {16, 10}), glm::vec4(0.f, 0.f, 5.5f / 8.f, 2.5f / 5.f));
}

TEST(Z3DTileDescriptorTest, MeshClipCropMapsGuardedEdgesAndPartialTiles)
{
  RendererViewState view;
  EXPECT_EQ(view.meshClipCrop(), glm::vec4(0.f, 0.f, 1.f, 1.f));
  for (const auto& tile : makeZ3DTileDescriptors({100, 80}, {33, 30}, 3)) {
    view.tile = tile;
    const auto crop = view.meshClipCrop();
    const glm::vec2 center(crop.x, crop.y);
    const glm::vec2 scale(crop.z, crop.w);
    const auto origin = glm::vec2(tile.validOutputOrigin()) - glm::vec2(tile.validAttachmentOrigin());
    for (float side : {-1.f, 1.f}) {
      const auto corner = origin + (0.5f + 0.5f * side) * glm::vec2(tile.attachmentExtent());
      const auto ndc = 2.f * corner / glm::vec2(tile.fullOutputExtent()) - 1.f;
      const auto local = (ndc - center) * scale;
      EXPECT_NEAR(local.x, side, 2.e-6f);
      EXPECT_NEAR(local.y, side, 2.e-6f);
    }
  }
}

TEST(Z3DTileDescriptorTest, SingleTileRetainsFullGuardOutsideOutput)
{
  const auto descriptors = makeZ3DTileDescriptors(glm::uvec2(7, 5), glm::uvec2(16, 16), 3);

  ASSERT_EQ(descriptors.size(), 1u);
  const auto& tile = descriptors.front();
  EXPECT_EQ(tile.validOutputOrigin(), glm::uvec2(0, 0));
  EXPECT_EQ(tile.validOutputExtent(), glm::uvec2(7, 5));
  EXPECT_EQ(tile.attachmentExtent(), glm::uvec2(13, 11));
  EXPECT_EQ(tile.validAttachmentOrigin(), glm::uvec2(3, 3));
  EXPECT_EQ(tile.validAttachmentEnd(), glm::uvec2(10, 8));
  EXPECT_DOUBLE_EQ(tile.normalizedLeft(), -3.0 / 7.0);
  EXPECT_DOUBLE_EQ(tile.normalizedRight(), 10.0 / 7.0);
  EXPECT_DOUBLE_EQ(tile.normalizedBottom(), -3.0 / 5.0);
  EXPECT_DOUBLE_EQ(tile.normalizedTop(), 8.0 / 5.0);
}

TEST(Z3DTileDescriptorTest, LowerLeftInsetUsesFullFrameSizeRegardlessOfTileAndGuard)
{
  for (const auto tileSize : {4096u, 2048u, 1024u}) {
    for (const auto guard : {0u, 64u}) {
      const auto tiles = makeZ3DTileDescriptors(glm::uvec2(3840u, 2160u), glm::uvec2(tileSize), guard);
      for (const auto& tile : tiles) {
        const auto inset = tile.lowerLeftInset(0.25f);
        if (tile.validOutputOrigin() == glm::uvec2(0u)) {
          ASSERT_TRUE(inset);
          EXPECT_EQ(inset->fullOutputExtent(), glm::uvec2(540u));
          EXPECT_EQ(inset->validOutputExtent(), glm::uvec2(540u));
          EXPECT_EQ(tile.validAttachmentOrigin(), glm::uvec2(guard));
        } else {
          EXPECT_FALSE(inset);
        }
      }
    }
  }
}

TEST(Z3DTileDescriptorTest, LowerLeftInsetProjectsOnlyTheVisiblePartAcrossBothTileBoundaries)
{
  const auto tiles = makeZ3DTileDescriptors(glm::uvec2(1200u, 800u), glm::uvec2(256u), 16u);
  uint32_t coveredArea = 0;
  for (const auto& tile : tiles) {
    if (const auto inset = tile.lowerLeftInset(0.5f)) {
      EXPECT_EQ(inset->fullOutputExtent(), glm::uvec2(400u));
      EXPECT_EQ(inset->validOutputOrigin(), tile.validOutputOrigin());
      EXPECT_EQ(inset->guardPixels(), 0u);
      coveredArea += inset->validOutputExtent().x * inset->validOutputExtent().y;
    }
  }
  EXPECT_EQ(coveredArea, 400u * 400u);
  const auto upperRight = descriptorAt(tiles, glm::uvec2(256u)).lowerLeftInset(0.5f);
  ASSERT_TRUE(upperRight);
  EXPECT_EQ(upperRight->validOutputExtent(), glm::uvec2(144u));
  EXPECT_DOUBLE_EQ(upperRight->normalizedLeft(), 0.64);
  EXPECT_DOUBLE_EQ(upperRight->normalizedBottom(), 0.64);
  EXPECT_DOUBLE_EQ(upperRight->normalizedRight(), 1.);
  EXPECT_DOUBLE_EQ(upperRight->normalizedTop(), 1.);
}

TEST(Z3DTileDescriptorTest, LowerLeftInsetExcludesGuardOnlyIntersectionsAndKeepsOnePixelMinimum)
{
  const auto strips = makeZ3DFixedRegionDescriptors(glm::uvec2(11u, 7u), 3u, 2u);
  const auto left = strips.front().lowerLeftInset(0.6f);
  ASSERT_TRUE(left);
  EXPECT_EQ(left->fullOutputExtent(), glm::uvec2(4u));
  EXPECT_FALSE(descriptorAt(strips, glm::uvec2(4u, 0u)).lowerLeftInset(0.6f));
  const auto tiny = strips.front().lowerLeftInset(0.1f);
  ASSERT_TRUE(tiny);
  EXPECT_EQ(tiny->validOutputExtent(), glm::uvec2(1u));
}

TEST(Z3DTileDescriptorTest, OddExtentCoverageIsExactAndNonOverlapping)
{
  constexpr uint32_t width = 7;
  constexpr uint32_t height = 5;
  const auto descriptors = makeZ3DTileDescriptors(glm::uvec2(width, height), glm::uvec2(3, 2), 1);
  std::vector<uint32_t> coverage(static_cast<size_t>(width) * height, 0u);

  for (const auto& tile : descriptors) {
    const glm::uvec2 end = tile.validOutputOrigin() + tile.validOutputExtent();
    for (uint32_t y = tile.validOutputOrigin().y; y < end.y; ++y) {
      for (uint32_t x = tile.validOutputOrigin().x; x < end.x; ++x) {
        ++coverage[static_cast<size_t>(y) * width + x];
      }
    }
  }

  EXPECT_TRUE(std::all_of(coverage.begin(), coverage.end(), [](uint32_t count) {
    return count == 1u;
  }));
}

TEST(Z3DTileDescriptorTest, FixedRegionsSplitIntoStableVerticalStrips)
{
  const auto descriptors = makeZ3DFixedRegionDescriptors(glm::uvec2(11, 7), 3u, 2u);
  ASSERT_EQ(descriptors.size(), 3u);

  const std::vector<glm::uvec2> expectedOrigins{
    {0, 0},
    {4, 0},
    {8, 0}
  };
  const std::vector<glm::uvec2> expectedExtents{
    {4, 7},
    {4, 7},
    {3, 7}
  };
  for (size_t i = 0u; i < descriptors.size(); ++i) {
    EXPECT_EQ(descriptors[i].fullOutputExtent(), glm::uvec2(11, 7));
    EXPECT_EQ(descriptors[i].validOutputOrigin(), expectedOrigins[i]);
    EXPECT_EQ(descriptors[i].validOutputExtent(), expectedExtents[i]);
    EXPECT_EQ(descriptors[i].guardPixels(), 2u);
    EXPECT_EQ(descriptors[i].attachmentExtent(), expectedExtents[i] + glm::uvec2(4u));
  }
}

TEST(Z3DTileDescriptorTest, FixedRegionsCoverOddExtentExactlyOnce)
{
  constexpr uint32_t width = 13u;
  constexpr uint32_t height = 5u;
  const auto descriptors = makeZ3DFixedRegionDescriptors(glm::uvec2(width, height), 5u, 1u);
  std::vector<uint32_t> coverage(static_cast<size_t>(width) * height, 0u);

  for (const Z3DTileDescriptor& region : descriptors) {
    const glm::uvec2 end = region.validOutputOrigin() + region.validOutputExtent();
    for (uint32_t y = region.validOutputOrigin().y; y < end.y; ++y) {
      for (uint32_t x = region.validOutputOrigin().x; x < end.x; ++x) {
        ++coverage[static_cast<size_t>(y) * width + x];
      }
    }
  }

  EXPECT_TRUE(std::all_of(coverage.begin(), coverage.end(), [](uint32_t count) {
    return count == 1u;
  }));
}

TEST(Z3DTileDescriptorTest, FixedRegionsOwnAndMapTopLeftOutputPixels)
{
  GTEST_FLAG_SET(death_test_style, "threadsafe");

  constexpr uint32_t width = 11u;
  constexpr uint32_t height = 7u;
  constexpr uint32_t guardPixels = 2u;
  const auto descriptors = makeZ3DFixedRegionDescriptors(glm::uvec2(width, height), 3u, guardPixels);
  ASSERT_EQ(descriptors.size(), 3u);

  for (uint32_t y = 0u; y < height; ++y) {
    for (uint32_t x = 0u; x < width; ++x) {
      const glm::uvec2 pixel(x, y);
      const auto owner = std::find_if(descriptors.begin(), descriptors.end(), [pixel](const auto& descriptor) {
        return descriptor.containsTopLeftOutputPixel(pixel);
      });
      ASSERT_NE(owner, descriptors.end());
      EXPECT_EQ(std::count_if(descriptors.begin(),
                              descriptors.end(),
                              [pixel](const auto& descriptor) {
                                return descriptor.containsTopLeftOutputPixel(pixel);
                              }),
                1);

      const glm::uvec2 expectedAttachmentPixel =
        owner->validAttachmentOrigin() + pixel - owner->topLeftAssemblyOrigin();
      EXPECT_EQ(owner->topLeftAttachmentPixel(pixel), expectedAttachmentPixel);
    }
  }

  EXPECT_EQ(descriptors[0].topLeftAttachmentPixel(glm::uvec2(0u, 0u)), glm::uvec2(2u, 2u));
  EXPECT_EQ(descriptors[0].topLeftAttachmentPixel(glm::uvec2(3u, 6u)), glm::uvec2(5u, 8u));
  EXPECT_FALSE(descriptors[0].containsTopLeftOutputPixel(glm::uvec2(4u, 0u)));
  EXPECT_EQ(descriptors[1].topLeftAttachmentPixel(glm::uvec2(4u, 0u)), glm::uvec2(2u, 2u));
  EXPECT_FALSE(descriptors[1].containsTopLeftOutputPixel(glm::uvec2(8u, 6u)));
  EXPECT_EQ(descriptors[2].topLeftAttachmentPixel(glm::uvec2(8u, 6u)), glm::uvec2(2u, 8u));
  EXPECT_EQ(descriptors[2].topLeftAttachmentPixel(glm::uvec2(10u, 6u)), glm::uvec2(4u, 8u));

  for (const Z3DTileDescriptor& descriptor : descriptors) {
    EXPECT_FALSE(descriptor.containsTopLeftOutputPixel(glm::uvec2(width, 0u)));
    EXPECT_FALSE(descriptor.containsTopLeftOutputPixel(glm::uvec2(0u, height)));
  }
  EXPECT_DEATH_IF_SUPPORTED((void)descriptors[0].topLeftAttachmentPixel(glm::uvec2(4u, 0u)),
                            "must belong to this tile");
}

TEST(Z3DTileDescriptorTest, SingleFixedRegionUsesTheFullOutput)
{
  const auto descriptors = makeZ3DFixedRegionDescriptors(glm::uvec2(7, 5), 1u, 3u);

  ASSERT_EQ(descriptors.size(), 1u);
  EXPECT_EQ(descriptors.front().validOutputOrigin(), glm::uvec2(0u));
  EXPECT_EQ(descriptors.front().validOutputExtent(), glm::uvec2(7u, 5u));
  EXPECT_EQ(descriptors.front().attachmentExtent(), glm::uvec2(13u, 11u));
}

TEST(Z3DTileDescriptorTest, TraversalPreservesSerpentineExportOrder)
{
  const auto descriptors = makeZ3DTileDescriptors(glm::uvec2(7, 5), glm::uvec2(3, 2), 0);
  ASSERT_EQ(descriptors.size(), 9u);

  const std::vector<glm::uvec2> expectedOrigins{
    {0, 0},
    {3, 0},
    {6, 0},
    {6, 2},
    {3, 2},
    {0, 2},
    {0, 4},
    {3, 4},
    {6, 4},
  };
  for (size_t i = 0; i < descriptors.size(); ++i) {
    EXPECT_EQ(descriptors[i].validOutputOrigin(), expectedOrigins[i]);
  }
}

TEST(Z3DTileDescriptorTest, EdgeTilesKeepUnclippedGuardAndOneToOneProjection)
{
  const auto descriptors = makeZ3DTileDescriptors(glm::uvec2(7, 5), glm::uvec2(3, 2), 4);
  const auto tileIt = std::find_if(descriptors.begin(), descriptors.end(), [](const Z3DTileDescriptor& tile) {
    return tile.validOutputOrigin() == glm::uvec2(6, 4);
  });
  ASSERT_NE(tileIt, descriptors.end());

  EXPECT_EQ(tileIt->validOutputExtent(), glm::uvec2(1, 1));
  EXPECT_EQ(tileIt->attachmentExtent(), glm::uvec2(9, 9));
  EXPECT_EQ(tileIt->validAttachmentOrigin(), glm::uvec2(4, 4));
  EXPECT_EQ(tileIt->validAttachmentEnd(), glm::uvec2(5, 5));
  EXPECT_DOUBLE_EQ(tileIt->normalizedLeft(), 2.0 / 7.0);
  EXPECT_DOUBLE_EQ(tileIt->normalizedRight(), 11.0 / 7.0);
  EXPECT_DOUBLE_EQ(tileIt->normalizedBottom(), 0.0);
  EXPECT_DOUBLE_EQ(tileIt->normalizedTop(), 9.0 / 5.0);
}

TEST(Z3DTileDescriptorTest, PerspectiveTileProjectionMatchesFullCamera)
{
  expectTileProjectionMatchesFullCamera(RenderBackend::OpenGL, Z3DCamera::ProjectionType::Perspective);
  expectTileProjectionMatchesFullCamera(RenderBackend::Vulkan, Z3DCamera::ProjectionType::Perspective);
}

TEST(Z3DTileDescriptorTest, OrthographicTileProjectionMatchesFullCamera)
{
  expectTileProjectionMatchesFullCamera(RenderBackend::OpenGL, Z3DCamera::ProjectionType::Orthographic);
  expectTileProjectionMatchesFullCamera(RenderBackend::Vulkan, Z3DCamera::ProjectionType::Orthographic);
}

TEST(Z3DTileDescriptorTest, AnalyticRaysUseTheSameFullPixelAndFootprintForEveryEye)
{
  const glm::uvec2 size(701u, 503u);
  const auto worldToTex = glm::scale(glm::mat4(1.f), glm::vec3(0.25f, 0.5f, 2.f)) *
                          glm::translate(glm::mat4(1.f), glm::vec3(1.f, -2.f, 0.5f));
  const Z3DTileDescriptor direct(size, glm::uvec2(0u), size, 0u);
  const auto tiles = makeZ3DTileDescriptors(size, glm::uvec2(300u, 200u), 20u);
  for (const auto backend : {RenderBackend::OpenGL, RenderBackend::Vulkan}) {
    for (const auto projection : {Z3DCamera::ProjectionType::Perspective, Z3DCamera::ProjectionType::Orthographic}) {
      Z3DCamera camera(backend);
      camera.setCamera(glm::vec3(1.f, 2.f, 5.f), glm::vec3(0.f), glm::vec3(0.f, 1.f, 0.f));
      camera.setFrustum(glm::radians(45.f), 1.f, 0.1f, 50.f);
      camera.setWindowAspectRatio(static_cast<float>(size.x) / size.y);
      camera.setProjectionType(projection);
      for (const auto eye : {MonoEye, LeftEye, RightEye}) {
        Z3DAnalyticRaySetup full;
        full.setView(camera, eye, worldToTex, size, direct);
        for (const auto& tile : tiles) {
          auto cropped = camera;
          cropped.setTileFrustum(tile.normalizedLeft(),
                                 tile.normalizedRight(),
                                 tile.normalizedBottom(),
                                 tile.normalizedTop());
          Z3DAnalyticRaySetup part;
          part.setView(cropped, eye, worldToTex, tile.attachmentExtent(), tile);
          EXPECT_EQ(part.pixelToNear, full.pixelToNear);
          EXPECT_EQ(part.pixelToFar, full.pixelToFar);
          EXPECT_EQ(part.nearPixelSize, full.nearPixelSize);
          const glm::vec2 pixel = (glm::vec2(tile.validAttachmentOrigin()) + 0.5f) * glm::vec2(part.pixelScaleOffset) +
                                  glm::vec2(part.pixelScaleOffset.z, part.pixelScaleOffset.w);
          EXPECT_EQ(pixel, glm::vec2(tile.validOutputOrigin()) + 0.5f);
          // Compare positions with a double-precision unprojection at the
          // camera's actual clipping depths. Reprojecting a rounded position
          // to the screen would amplify error by the inverse near distance.
          const glm::dmat4 proj(camera.projectionMatrix(eye));
          const auto clipToTex =
            glm::dmat4(worldToTex) * glm::inverse(glm::dmat4(camera.viewMatrix(eye))) * glm::inverse(proj);
          const auto ndc = glm::dvec2(pixel) * 2.0 / glm::dvec2(size) - 1.0;
          const auto checkPlane = [&](const glm::mat4& plane, float depth) {
            const auto point = plane * glm::vec4(pixel, 0.f, 1.f);
            const auto center = proj * glm::dvec4(0., 0., -depth, 1.);
            const auto reference = clipToTex * glm::dvec4(ndc * center.w, center.z, center.w);
            const auto expected = glm::dvec3(reference) / reference.w;
            const auto tolerance = 8.0 * std::numeric_limits<float>::epsilon() * std::max(1.0, glm::length(expected));
            EXPECT_FLOAT_EQ(point.w, -depth);
            EXPECT_LE(glm::distance(glm::dvec3(point), expected), tolerance);
          };
          checkPlane(part.pixelToNear, camera.nearDist());
          checkPlane(part.pixelToFar, camera.farDist());
        }
      }
    }
  }
}

TEST(Z3DTileDescriptorTest, AnalyticRayKeepsCameraDepthRangeAndMapsScaledGuardedTargets)
{
  Z3DCamera camera(RenderBackend::Vulkan);
  camera.setFrustum(glm::radians(45.f), 1.f, 0.1f, 2000000.f);
  const Z3DTileDescriptor tile(glm::uvec2(800u), glm::uvec2(0u, 400u), glm::uvec2(400u), 16u);
  Z3DAnalyticRaySetup setup;
  setup.setView(camera, MonoEye, glm::mat4(1.f), tile.attachmentExtent() * 2u, tile);
  EXPECT_EQ(setup.pixelScaleOffset, glm::vec4(0.5f, 0.5f, -16.f, 384.f));
  EXPECT_EQ(setup.nearPixelSize, camera.frustumNearPlaneSize() / 1600.f);
  EXPECT_FLOAT_EQ(setup.pixelToNear[3].w, -camera.nearDist());
  EXPECT_FLOAT_EQ(setup.pixelToFar[3].w, -camera.farDist());
}

TEST(Z3DTraceViewTest, TopLeftScreenshotPixelsMapToBaseVoxelCenters)
{
  // The 90-degree orthographic frustum at depth four spans exactly eight rows.
  // The camera looks along +Z with +Y down. Image boundaries are voxel faces.
  const glm::uvec2 size(12, 8);
  const glm::uvec3 dims(12, 8, 6);
  const auto worldToTex = glm::scale(glm::mat4(1.f), 1.f / glm::vec3(dims));
  for (const auto backend : {RenderBackend::OpenGL, RenderBackend::Vulkan}) {
    Z3DCamera camera(backend);
    camera.setCamera({6, 4, -8}, {6, 4, 3}, {0, -1, 0});
    camera.setProjectionType(Z3DCamera::ProjectionType::Orthographic);
    camera.setFrustum(glm::radians(90.f), 1.f, 4.f, 24.f);
    camera.setWindowAspectRatio(1.5f);
    Z3DTraceView view{{}, size, dims};
    view.setup.enabled = true;
    const Z3DTileDescriptor tile(size, glm::uvec2(0u), size, 0u);
    view.setup.setView(camera, MonoEye, worldToTex, 2u * size, tile);
    for (const auto pixel : {glm::uvec2(0, 0), glm::uvec2(11, 7), glm::uvec2(7, 1)}) {
      const auto segment = tracePixelSegment(view, pixel);
      ASSERT_TRUE(segment);
      EXPECT_LT(glm::distance(segment->first, glm::dvec3(pixel, -.5)), 1e-5);
      EXPECT_LT(glm::distance(segment->second, glm::dvec3(pixel, 5.5)), 1e-5);
    }
    view.lower.y = 2.f;
    view.setup.boxMinTex.y = .25f;
    EXPECT_FALSE(tracePixelSegment(view, {7, 1}));
    EXPECT_TRUE(tracePixelSegment(view, {7, 2}));
  }
}

TEST(Z3DTraceViewTest, ObliqueRayThroughTransformedImageReprojectsToRequestedPixel)
{
  const glm::uvec2 size(341, 207);
  const glm::uvec3 dims(40, 32, 28);
  const glm::uvec2 pixel(177, 96);
  const glm::vec3 center(11, -2, 8);
  const auto localToWorld =
    glm::translate(glm::mat4(1.f), center) * glm::rotate(glm::mat4(1.f), glm::radians(30.f), glm::vec3(0, 0, 1)) *
    glm::scale(glm::mat4(1.f), glm::vec3(-1.f, 1.5f, 2.f)) * glm::translate(glm::mat4(1.f), -.5f * glm::vec3(dims));
  const auto worldToTex = glm::scale(glm::mat4(1.f), 1.f / glm::vec3(dims)) * glm::inverse(localToWorld);
  const Z3DTileDescriptor tile(size, glm::uvec2(0u), size, 0u);
  for (const auto backend : {RenderBackend::OpenGL, RenderBackend::Vulkan}) {
    for (const auto projection : {Z3DCamera::ProjectionType::Perspective, Z3DCamera::ProjectionType::Orthographic}) {
      Z3DCamera camera(backend);
      camera.setCamera(center + glm::vec3(60, 80, 100), center, {0, -1, 0});
      camera.setProjectionType(projection);
      camera.setFrustum(glm::radians(70.f), 1.f, 80.f, 220.f);
      camera.setWindowAspectRatio(static_cast<float>(size.x) / size.y);
      Z3DTraceView view{{}, size, dims};
      view.setup.enabled = true;
      view.setup.setView(camera, MonoEye, worldToTex, size, tile);
      const auto segment = tracePixelSegment(view, pixel);
      ASSERT_TRUE(segment);
      EXPECT_GT(segment->first.z, segment->second.z);
      for (const auto& point : {segment->first, segment->second}) {
        const auto world = localToWorld * glm::vec4(glm::vec3(point) + .5f, 1.f);
        const auto projected = camera.worldToScreen(glm::vec3(world), {0, 0, 341, 207});
        EXPECT_NEAR(projected.x, pixel.x + .5f, .001f);
        EXPECT_NEAR(projected.y, size.y - pixel.y - .5f, .001f);
      }
      EXPECT_FALSE(tracePixelSegment(view, {0, 0}));
    }
  }
}

TEST(Z3DTraceViewTest, NonBinaryCutFractionsEndExactlyOnVoxelFaces)
{
  Z3DTraceView view{
    {},
    {1, 1},
    {10, 10, 10}
  };
  view.lower.z = 1.f;
  view.upper.z = 3.f;
  auto& setup = view.setup;
  setup.boxMinTex.z = view.lower.z / 10.f;
  setup.boxMaxTex.z = view.upper.z / 10.f;
  setup.pixelToNear = setup.pixelToFar = glm::mat4(0.f);
  setup.pixelToNear[3] = {.5f, .5f, -1.f, -1.f};
  setup.pixelToFar[3] = {.5f, .5f, 2.f, -10.f};
  const auto forward = tracePixelSegment(view, {0, 0});
  ASSERT_TRUE(forward);
  EXPECT_EQ(forward->first.z, .5);
  EXPECT_EQ(forward->second.z, 2.5);
  std::swap(setup.pixelToNear, setup.pixelToFar);
  const auto backward = tracePixelSegment(view, {0, 0});
  ASSERT_TRUE(backward);
  EXPECT_EQ(backward->first, forward->second);
  EXPECT_EQ(backward->second, forward->first);
}

TEST(Z3DTraceViewTest, ClipsBackwardsCornerRaysAgainstLocalFacesWorldPlanesAndCamera)
{
  Z3DTraceView view{
    {},
    {1, 1},
    {8, 8, 8}
  };
  auto& setup = view.setup;
  setup.enabled = true;
  setup.pixelToNear = setup.pixelToFar = glm::mat4(0.f);
  setup.pixelToNear[3] = {1.5f, .5f, 1.5f, -1.f};
  setup.pixelToFar[3] = {-.5f, .5f, -.5f, -10.f};
  view.upper = glm::vec3(6.f);
  setup.boxMaxTex = glm::vec3(.75f);
  const auto corner = tracePixelSegment(view, {0, 0});
  ASSERT_TRUE(corner);
  EXPECT_EQ(corner->first, glm::dvec3(5.5, 3.5, 5.5));
  EXPECT_EQ(corner->second, glm::dvec3(-.5, 3.5, -.5));

  setup.clipPlanes[0] = {-.5f, 0.f, -.5f, .5f};
  setup.clipPlanes[1] = {0.f, 0.f, 1.f, -.25f};
  setup.clipPlaneCount = 2;
  const auto clipped = tracePixelSegment(view, {0, 0});
  ASSERT_TRUE(clipped);
  EXPECT_EQ(clipped->first, glm::dvec3(3.5));
  EXPECT_EQ(clipped->second, glm::dvec3(1.5, 3.5, 1.5));
  setup.clipPlanes[1].w = -.5f;
  EXPECT_FALSE(tracePixelSegment(view, {0, 0})); // Touching at a single point.
  setup.clipPlanes[0] = {0.f, 1.f, 0.f, -.75f};
  setup.clipPlaneCount = 1;
  EXPECT_FALSE(tracePixelSegment(view, {0, 0})); // Parallel outside.

  setup.clipPlaneCount = 0;
  setup.pixelToNear[3] = {.5f, .5f, .5f, -1.f};
  setup.pixelToFar[3] = {.25f, .5f, .25f, -2.f};
  const auto interior = tracePixelSegment(view, {0, 0});
  ASSERT_TRUE(interior);
  EXPECT_EQ(interior->first, glm::dvec3(3.5));
  EXPECT_EQ(interior->second, glm::dvec3(1.5, 3.5, 1.5));
}

TEST(Z3DTileDescriptorTest, SliceDepthUsesTheSameProjectedPlaneForEveryTile)
{
  // Vertex zero is outside the slice, as in a clipped oblique mesh.
  ZMesh slice;
  slice.setVertices(std::vector<glm::vec3>{
    {32.f,   10.f,   40.f  },
    {-0.25f, -0.25f, 0.f   },
    {0.f,    -0.25f, 0.125f},
    {0.25f,  -0.25f, 0.25f },
    {0.25f,  0.25f,  0.f   },
    {-0.25f, 0.25f,  -0.25f}
  });
  slice.setIndices({1, 2, 3, 1, 3, 4, 1, 4, 5});
  auto degenerate = slice;
  degenerate.setIndices({1, 2, 3});
  const glm::uvec2 size(701u, 503u);
  const Z3DTileDescriptor direct(size, glm::uvec2(0u), size, 0u);
  for (const auto backend : {RenderBackend::OpenGL, RenderBackend::Vulkan}) {
    for (const auto projection : {Z3DCamera::ProjectionType::Perspective, Z3DCamera::ProjectionType::Orthographic}) {
      Z3DCamera camera(backend);
      camera.setCamera({1.f, 2.f, 5.f}, {0.f, 0.f, 0.f}, {0.f, 1.f, 0.f});
      camera.setFrustum(glm::radians(45.f), 1.f, 1.f, 30.f);
      camera.setWindowAspectRatio(static_cast<float>(size.x) / size.y);
      camera.setProjectionType(projection);
      for (const auto eye : {MonoEye, LeftEye, RightEye}) {
        Z3DSliceProjection full;
        full.setView(camera, eye, size, direct);
        const auto plane = full.depthPlane(slice);
        ASSERT_EQ(plane.w, 1.f);
        EXPECT_EQ(full.depthPlane(degenerate), glm::vec4(0.f));
        const auto worldToClip = glm::dmat4(camera.projectionMatrix(eye)) * glm::dmat4(camera.viewMatrix(eye));
        for (const auto idx : slice.indices()) {
          const auto clip = worldToClip * glm::dvec4(slice.vertices()[idx], 1.);
          const auto ndc = glm::dvec3(clip) / clip.w;
          const auto pixel = (glm::dvec2(ndc) + 1.) * 0.5 * glm::dvec2(size);
          const double depth = backend == RenderBackend::Vulkan ? ndc.z : 0.5 * (ndc.z + 1.);
          EXPECT_NEAR(glm::dot(glm::vec3(plane), glm::vec3(glm::vec2(pixel), 1.f)), depth, 2e-7);
        }
        for (const auto& tile : makeZ3DTileDescriptors(size, glm::uvec2(300u, 200u), 20u)) {
          auto cropped = camera;
          cropped.setTileFrustum(tile.normalizedLeft(),
                                 tile.normalizedRight(),
                                 tile.normalizedBottom(),
                                 tile.normalizedTop());
          Z3DSliceProjection part;
          part.setView(cropped, eye, tile.attachmentExtent() * 2u, tile);
          EXPECT_EQ(part.depthPlane(slice), plane);
          const auto offset = glm::vec2(tile.validOutputOrigin()) - glm::vec2(tile.validAttachmentOrigin());
          EXPECT_EQ(part.pixelScaleOffset, glm::vec4(0.5f, 0.5f, offset));
          EXPECT_EQ(part.nearPixelSize, full.nearPixelSize * 0.5f);
        }
      }
    }
  }
}

TEST(Z3DTileDescriptorTest, VolumeDepthAndPixelFootprintFollowTheCameraProjection)
{
  for (const bool perspective : {false, true}) {
    const auto [a, b] = volumeDepthCoefficients(1.f, 101.f, perspective);
    EXPECT_NEAR(atlasVolumeDepth(-1.f, a, b), 0.f, 1e-6f);
    EXPECT_NEAR(atlasVolumeDepth(-101.f, a, b), 1.f, 1e-6f);
    EXPECT_NEAR(atlasVolumeDepth(-51.f, a, b), perspective ? 101.f / 102.f : 0.5f, 1e-6f);
    const float pixelScale = volumePixelScale({0.25f, 0.5f}, 1.f, 2.f, perspective);
    const glm::vec2 footprint = atlasRayFootprint(-2.f, -20.f, pixelScale);
    EXPECT_FLOAT_EQ(footprint.x, perspective ? 1.f : 0.5f);
    EXPECT_FLOAT_EQ(footprint.y, perspective ? 10.f : 0.5f);
  }
}

TEST(Z3DTileDescriptorTest, AnalyticLodIncludesExactEndpointsAndHandlesConstantFootprints)
{
  EXPECT_EQ(atlasLodCrossing(4.f, 4.f, 2.f), 0.f);
  EXPECT_EQ(atlasLodCrossing(4.f, 4.f, 4.f), 0.f);
  EXPECT_GT(atlasLodCrossing(4.f, 4.f, 8.f), 1.f);
  EXPECT_EQ(atlasLodCrossing(std::nextafter(8.f, 0.f), 8.f, 8.f), 1.f);
  EXPECT_GT(atlasLodCrossing(4.f, 8.f, 16.f), 1.f);
}

TEST(Z3DTileDescriptorTest, AnalyticLodChangesAtTheFirstQualifyingSampleInsideABlock)
{
  // 3840 x 2160, pixel (2902, 1039) from the top left. The old L2 block entrances were
  // samples 270 and 390. Replay both measured rays on their original float sample grids.
  const auto checkRay = [](float frontZ, float step, int firstCoarseSample) {
    constexpr float backZ = -13800.8310546875f;
    constexpr float scale = -0.0007670621271245182f;
    constexpr float level3Size = 8.f;
    const float crossing = atlasLodCrossing(frontZ * scale, backZ * scale, level3Size);
    float t = 0.f;
    for (int i = 0; i <= 390; ++i, t += step) {
      const double footprint = (frontZ * (1.0 - t) + backZ * static_cast<double>(t)) * scale;
      ASSERT_EQ(t >= crossing, footprint >= level3Size) << "sample " << i;
      ASSERT_EQ(t >= crossing, i >= firstCoarseSample) << "sample " << i;
    }
  };
  checkRay(-9613.2861328125f, 0.0007218191749416292f, 271); // direct
  checkRay(-9613.2880859375f, 0.0007218202226795256f, 270); // tiled
}

TEST(Z3DTileDescriptorTest, AnalyticLodInterruptsPageSkipsAndResumesAtTheSavedSample)
{
  constexpr std::array voxelSizes{1.f, 2.f, 4.f, 8.f};
  constexpr std::array steps{0.125f, 0.25f, 0.5f, 1.f};
  const auto walk = [&](float backSize, float t, size_t level) {
    const auto crossing = [&]() {
      return level + 1 < voxelSizes.size() ? atlasLodCrossing(1.f, backSize, voxelSizes[level + 1]) : 2.f;
    };
    std::vector<float> samples;
    float next = crossing();
    while (t <= 1.f) {
      while (level + 1 < voxelSizes.size() && t >= next) {
        ++level;
        next = crossing();
      }
      // One page covers the remaining ray. Empty pages and missing-page lookahead may
      // skip fetches, but must return to level selection before passing the crossing.
      do {
        const double footprint = 1.0 + (backSize - 1.0) * t;
        const auto upper = std::upper_bound(voxelSizes.begin(), voxelSizes.end(), footprint);
        EXPECT_EQ(level, static_cast<size_t>(upper - voxelSizes.begin() - 1)) << "t = " << t;
        samples.push_back(t);
        t += steps[level];
      } while (t <= 1.f && t < next);
    }
    return samples;
  };

  EXPECT_EQ(walk(5.f, 0.f, 0u), (std::vector<float>{0.f, 0.125f, 0.25f, 0.5f, 0.75f}));
  const auto full = walk(9.f, 0.f, 0u);
  ASSERT_EQ(full, (std::vector<float>{0.f, 0.125f, 0.375f, 0.875f}));
  // Missing L2 data stops shading before sampling. A new draw starts at L0 at the saved t.
  EXPECT_EQ(walk(9.f, full[2], 0u), std::vector<float>(full.begin() + 2, full.end()));
  EXPECT_EQ(walk(9.f, full[2], 0u), walk(9.f, full[2], 2u));
  // A single fine step passes two thresholds. The next increment must already use the L2 step.
  EXPECT_EQ(walk(33.f, 0.f, 0u), (std::vector<float>{0.f, 0.125f, 0.625f}));
}

TEST(Z3DTileDescriptorTest, TopLeftAssemblyOriginConvertsBottomLeftOutputCoordinates)
{
  const auto descriptors = makeZ3DTileDescriptors(glm::uvec2(7, 5), glm::uvec2(3, 2), 0);
  const auto tileIt = std::find_if(descriptors.begin(), descriptors.end(), [](const Z3DTileDescriptor& tile) {
    return tile.validOutputOrigin() == glm::uvec2(3, 2);
  });
  ASSERT_NE(tileIt, descriptors.end());

  EXPECT_EQ(tileIt->validOutputOrigin(), glm::uvec2(3, 2));
  EXPECT_EQ(tileIt->topLeftAssemblyOrigin(), glm::uvec2(3, 1));
}

TEST(Z3DTileDescriptorTest, TopLeftPixelOwnershipConvertsBottomLeftTileCoordinates)
{
  const auto descriptors = makeZ3DTileDescriptors(glm::uvec2(7, 5), glm::uvec2(3, 2), 1);
  const Z3DTileDescriptor& tile = descriptorAt(descriptors, glm::uvec2(3, 2));

  EXPECT_EQ(tile.topLeftAssemblyOrigin(), glm::uvec2(3u, 1u));
  EXPECT_TRUE(tile.containsTopLeftOutputPixel(glm::uvec2(3u, 1u)));
  EXPECT_TRUE(tile.containsTopLeftOutputPixel(glm::uvec2(5u, 2u)));
  EXPECT_FALSE(tile.containsTopLeftOutputPixel(glm::uvec2(3u, 0u)));
  EXPECT_FALSE(tile.containsTopLeftOutputPixel(glm::uvec2(3u, 3u)));
  EXPECT_EQ(tile.topLeftAttachmentPixel(glm::uvec2(3u, 1u)), glm::uvec2(1u, 1u));
  EXPECT_EQ(tile.topLeftAttachmentPixel(glm::uvec2(5u, 2u)), glm::uvec2(3u, 2u));
}

TEST(Z3DTileDescriptorTest, RenderedFrameAssemblyPlacesMonoAndStereoTilesInTopLeftCoordinates)
{
  const auto descriptors = makeZ3DTileDescriptors(glm::uvec2(5, 3), glm::uvec2(2, 2), 1);
  Z3DRenderedFrame monoFrame(glm::uvec2(5, 3), false);
  Z3DRenderedFrame frame(glm::uvec2(5, 3), true);
  std::vector<Z3DRenderedTile> renderedTiles;
  renderedTiles.reserve(descriptors.size());
  for (const Z3DTileDescriptor& descriptor : descriptors) {
    const uint8_t primaryValue =
      static_cast<uint8_t>(1u + descriptor.validOutputOrigin().x + descriptor.validOutputOrigin().y * 10u);
    const uint8_t rightValue = static_cast<uint8_t>(primaryValue + 100u);
    Z3DRenderedTile renderedTile;
    renderedTile.primaryColor =
      ZImg(ZImgInfo(descriptor.validOutputExtent().x, descriptor.validOutputExtent().y, 1, 4));
    std::fill_n(renderedTile.primaryColor.timeData(0u), renderedTile.primaryColor.timeByteNumber(), primaryValue);
    renderedTile.rightColor = ZImg(ZImgInfo(descriptor.validOutputExtent().x, descriptor.validOutputExtent().y, 1, 4));
    std::fill_n(renderedTile.rightColor->timeData(0u), renderedTile.rightColor->timeByteNumber(), rightValue);

    Z3DRenderedTile monoTile;
    monoTile.primaryColor = renderedTile.primaryColor;
    monoFrame.pasteTile(descriptor, monoTile);
    frame.pasteTile(descriptor, renderedTile);
    renderedTiles.push_back(std::move(renderedTile));
  }

  EXPECT_FALSE(monoFrame.rightColor.has_value());
  ASSERT_TRUE(frame.rightColor.has_value());
  EXPECT_EQ(monoFrame.primaryColor.info().lastChannelIsAlphaChannel, true);
  EXPECT_EQ(frame.primaryColor.info().lastChannelIsAlphaChannel, true);
  EXPECT_EQ(frame.rightColor->info().lastChannelIsAlphaChannel, true);
  for (size_t tileIndex = 0u; tileIndex < descriptors.size(); ++tileIndex) {
    const Z3DTileDescriptor& descriptor = descriptors[tileIndex];
    const glm::uvec2 assemblyOrigin = descriptor.topLeftAssemblyOrigin();
    const uint8_t expectedPrimary = *renderedTiles[tileIndex].primaryColor.data(0u, 0u);
    const uint8_t expectedRight = *renderedTiles[tileIndex].rightColor->data(0u, 0u);
    for (uint32_t y = 0u; y < descriptor.validOutputExtent().y; ++y) {
      for (uint32_t x = 0u; x < descriptor.validOutputExtent().x; ++x) {
        for (size_t channel = 0u; channel < 4u; ++channel) {
          EXPECT_EQ(*frame.primaryColor.data(assemblyOrigin.x + x, assemblyOrigin.y + y, 0u, channel), expectedPrimary);
          EXPECT_EQ(*monoFrame.primaryColor.data(assemblyOrigin.x + x, assemblyOrigin.y + y, 0u, channel),
                    expectedPrimary);
          EXPECT_EQ(*frame.rightColor->data(assemblyOrigin.x + x, assemblyOrigin.y + y, 0u, channel), expectedRight);
        }
      }
    }
  }
}

TEST(Z3DTileDescriptorTest, HalfStereoFiltersEachEyeIndependently)
{
  for (size_t width : {2u, 31u, 32u}) {
    Z3DRenderedFrame pair({width, 4u}, true);
    pair.primaryColor.fill(0);
    pair.rightColor->fill(255);
    const auto image = packZ3DStereoPair(std::move(pair.primaryColor),
                                         std::move(*pair.rightColor),
                                         Z3DScreenShotType::HalfSideBySideStereoView);
    ASSERT_EQ(image.width(), width);
    ASSERT_EQ(image.height(), 4u);
    for (size_t c = 0; c < 4; ++c) {
      for (size_t x = 0; x < width; ++x) {
        EXPECT_EQ(*image.data(x, 1u, 0u, c), x < width / 2 ? 0 : 255);
      }
    }
  }
}

TEST(Z3DTileDescriptorTest, SliceRetryPreservesGuardFullProjectionAndStereoRowOrder)
{
  const Z3DTileDescriptor parent({19, 11}, {7, 3}, {5, 3}, 4);
  for (const bool bottomUp : {false, true}) {
    std::array<unsigned, 15> visits{};
    auto render = [&](const Z3DTileDescriptor& region) {
      EXPECT_EQ(region.guardPixels(), parent.guardPixels());
      EXPECT_EQ(region.fullOutputExtent(), parent.fullOutputExtent());
      if (region.validOutputExtent() != glm::uvec2(1u)) {
        throw Z3DExportCapacityError("test cache full");
      }
      const auto relative = region.validOutputOrigin() - parent.validOutputOrigin();
      const auto index = relative.y * 5u + relative.x;
      ++visits.at(index);
      Z3DRenderedTile pixel{ZImg(ZImgInfo(1, 1, 1, 4)), ZImg(ZImgInfo(1, 1, 1, 4))};
      pixel.primaryColor.fill(index);
      pixel.rightColor->fill(index + 100u);
      return pixel;
    };
    const auto output = renderZ3DExportTile(parent, true, bottomUp, render);
    ASSERT_TRUE(output.rightColor.has_value());
    for (unsigned y = 0; y < 3; ++y) {
      for (unsigned x = 0; x < 5; ++x) {
        const auto index = (bottomUp ? y : 2u - y) * 5u + x;
        EXPECT_EQ(visits.at(index), 1u);
        EXPECT_EQ(*output.primaryColor.data(x, y, 0u), index);
        EXPECT_EQ(*output.rightColor->data(x, y, 0u), index + 100u);
      }
    }
  }
}

TEST(Z3DTileDescriptorTest, PpllStorageCountsAllDeviceArraysAndTheLastScanBlock)
{
  const ZVulkanPPLLStorage count{257, 0};
  EXPECT_EQ(count.blocks(), 2u);
  EXPECT_EQ(count.fragmentBytes(), 24u);
  EXPECT_EQ(count.deviceBytes(), 2u * 257 * 4 + 2 * 4 + 24);
  const ZVulkanPPLLStorage store{257, 42};
  EXPECT_EQ(store.deviceBytes() - count.deviceBytes(), 41u * 24);
  const ZVulkanPPLLStorage large{4608u * 4608, 1u << 28};
  EXPECT_EQ(large.blocks(), 82944u);
  EXPECT_EQ(large.fragmentBytes(), 6ull << 30);
  EXPECT_EQ(large.deviceBytes(), large.fragmentBytes() + (2ull * large.pixels + large.blocks()) * sizeof(uint32_t));
}

TEST(Z3DTileDescriptorTest, SliceRetryStopsAtOnePixelAndPropagatesOtherFailures)
{
  const Z3DTileDescriptor tile({1, 5}, {0, 0}, {1, 5}, 16);
  int attempts = 0;
  auto full = [&](const Z3DTileDescriptor&) -> Z3DRenderedTile {
    ++attempts;
    throw Z3DExportCapacityError("test cache full");
  };
  EXPECT_THROW((void)renderZ3DExportTile(tile, false, false, full), Z3DExportCapacityError);
  EXPECT_EQ(attempts, 4); // Heights 5, 3, 2, 1.
  attempts = 0;
  auto failed = [&](const Z3DTileDescriptor&) -> Z3DRenderedTile {
    ++attempts;
    throw std::runtime_error("test read error");
  };
  EXPECT_THROW((void)renderZ3DExportTile(tile, false, false, failed), std::runtime_error);
  EXPECT_EQ(attempts, 1);
}

TEST(Z3DTileDescriptorTest, InvalidExtentsAndAttachmentOverflowFailFast)
{
  GTEST_FLAG_SET(death_test_style, "threadsafe");

  EXPECT_DEATH_IF_SUPPORTED((void)makeZ3DTileDescriptors(glm::uvec2(0, 5), glm::uvec2(3, 2), 0),
                            "width must be positive");
  EXPECT_DEATH_IF_SUPPORTED((void)makeZ3DTileDescriptors(glm::uvec2(7, 5), glm::uvec2(0, 2), 0),
                            "Tile width must be positive");
  EXPECT_DEATH_IF_SUPPORTED(
    (void)makeZ3DTileDescriptors(glm::uvec2(1, 1), glm::uvec2(1, 1), std::numeric_limits<uint32_t>::max()),
    "attachment extent exceeds");
  EXPECT_DEATH_IF_SUPPORTED((void)makeZ3DFixedRegionDescriptors(glm::uvec2(0, 5), 2u, 0u),
                            "output width must be positive");
  EXPECT_DEATH_IF_SUPPORTED((void)makeZ3DFixedRegionDescriptors(glm::uvec2(7, 0), 2u, 0u),
                            "output height must be positive");
  EXPECT_DEATH_IF_SUPPORTED((void)makeZ3DFixedRegionDescriptors(glm::uvec2(7, 5), 0u, 0u), "count must be positive");
  EXPECT_DEATH_IF_SUPPORTED((void)makeZ3DFixedRegionDescriptors(glm::uvec2(2, 5), 3u, 0u),
                            "cannot exceed the physical output width");
}

TEST(ZMeshTest, SplitKeepsSharedIndicesAndAttributeSeamsWithinEachPiece)
{
  // Two adjacent quads. Vertices 0 and 4 occupy the same position on a seam.
  ZMesh mesh;
  mesh.setVertices(std::vector<glm::vec3>{
    {0, 0, 0},
    {1, 0, 0},
    {1, 1, 0},
    {0, 1, 0},
    {0, 0, 0},
    {2, 0, 0},
    {2, 1, 0}
  });
  mesh.setIndices({2, 0, 1, 4, 2, 3, 1, 5, 2, 5, 6, 2});
  std::vector<glm::vec3> normals(mesh.numVertices(), {0, 0, 1});
  normals[4] = {0, 1, 0};
  mesh.setNormals(normals);
  std::vector<glm::vec4> colors;
  std::vector<float> tex1;
  std::vector<glm::vec2> tex2;
  std::vector<glm::vec3> tex3;
  for (size_t i = 0; i < mesh.numVertices(); ++i) {
    const float t = static_cast<float>(i) / 8.f;
    colors.emplace_back(1.f, 0.f, t, 1.f - t);
    tex1.push_back(t);
    tex2.emplace_back(t, 1.f);
    tex3.emplace_back(0.f, 1.f, t);
  }
  mesh.setColors(colors);
  mesh.setTextureCoordinates(tex1);
  mesh.setTextureCoordinates(tex2);
  mesh.setTextureCoordinates(tex3);

  const auto pieces = mesh.split(2);
  ASSERT_EQ(pieces.size(), 2u);
  EXPECT_EQ(pieces[0].numVertices(), 5u);
  EXPECT_EQ(pieces[1].numVertices(), 4u);
  size_t corner = 0;
  for (const auto& piece : pieces) {
    ASSERT_EQ(piece.indices().size(), 6u);
    ASSERT_EQ(piece.numNormals(), piece.numVertices());
    ASSERT_EQ(piece.numColors(), piece.numVertices());
    ASSERT_EQ(piece.num1DTextureCoordinates(), piece.numVertices());
    ASSERT_EQ(piece.num2DTextureCoordinates(), piece.numVertices());
    ASSERT_EQ(piece.num3DTextureCoordinates(), piece.numVertices());
    for (const auto local : piece.indices()) {
      SCOPED_TRACE(corner);
      const auto source = mesh.indices()[corner++];
      ASSERT_LT(local, piece.numVertices());
      EXPECT_EQ(piece.vertices()[local], mesh.vertices()[source]);
      EXPECT_EQ(piece.normals()[local], normals[source]);
      EXPECT_EQ(piece.colors()[local], colors[source]);
      EXPECT_EQ(piece.textureCoordinates1D()[local], tex1[source]);
      EXPECT_EQ(piece.textureCoordinates2D()[local], tex2[source]);
      EXPECT_EQ(piece.textureCoordinates3D()[local], tex3[source]);
    }
  }
}

TEST(ZMeshTest, SplitKeepsUnindexedTrianglesInOrder)
{
  ZMesh mesh;
  mesh.setVertices(std::vector<glm::vec3>{
    {0, 0, 0},
    {1, 0, 0},
    {1, 1, 0},
    {0, 0, 0},
    {1, 1, 0},
    {0, 1, 0}
  });
  const auto pieces = mesh.split(1);
  ASSERT_EQ(pieces.size(), 2u);
  for (size_t i = 0; i < pieces.size(); ++i) {
    EXPECT_FALSE(pieces[i].hasIndices());
    ASSERT_EQ(pieces[i].numTriangles(), 1u);
    EXPECT_EQ(pieces[i].vertices(), mesh.triangleVertices(i));
  }
}

TEST(ZMeshTest, SplitPreservesStripWindingAndFanCenterAcrossOddBoundary)
{
  for (const auto type : {ZMesh::Type::TRIANGLE_STRIP, ZMesh::Type::TRIANGLE_FAN}) {
    ZMesh mesh(type);
    mesh.setVertices(std::vector<glm::vec3>{
      {0,  0, 0},
      {1,  0, 0},
      {2,  1, 0},
      {2,  2, 0},
      {1,  3, 0},
      {0,  3, 0},
      {-1, 1, 0}
    });
    mesh.setNormals(std::vector<glm::vec3>(mesh.numVertices(), {0, 0, 1}));
    mesh.setIndices({6, 0, 1, 2, 3, 4, 5});
    const auto triangles = mesh.triangleIndices();
    ASSERT_EQ(triangles.size(), 5u);
    EXPECT_EQ(triangles[3], type == ZMesh::Type::TRIANGLE_STRIP ? glm::uvec3(3, 2, 4) : glm::uvec3(6, 3, 4));
    const auto pieces = mesh.split(3);
    ASSERT_EQ(pieces.size(), 2u);
    size_t triangle = 0;
    for (const auto& piece : pieces) {
      ASSERT_EQ(piece.type(), ZMesh::Type::TRIANGLES);
      ASSERT_EQ(piece.numTriangles(), triangle == 0 ? 3u : 2u);
      EXPECT_EQ(piece.numVertices(), piece.numTriangles() + 2);
      for (size_t i = 0; i < piece.numTriangles(); ++i) {
        EXPECT_EQ(piece.triangleVertices(i), mesh.triangleVertices(triangle++));
      }
    }
  }
}

TEST(ZMeshTest, SplitWithoutNormalsKeepsFlatShading)
{
  ZMesh mesh;
  mesh.setVertices(std::vector<glm::vec3>{
    {0, 0, 0},
    {1, 0, 0},
    {0, 1, 0},
    {0, 0, 1}
  });
  mesh.setIndices({0, 1, 2, 0, 3, 1, 0, 2, 3});
  auto pieces = mesh.split(2);
  ASSERT_EQ(pieces.size(), 2u);
  auto& corner = pieces.front();
  EXPECT_FALSE(corner.hasIndices());
  corner.generateNormals();
  ASSERT_EQ(corner.numNormals(), 6u);
  EXPECT_EQ(corner.normals()[0], glm::vec3(0, 0, 1));
  EXPECT_EQ(corner.normals()[3], glm::vec3(0, 1, 0));
}

TEST(ZMeshTest, SplitDropsUnusedIndicesAndIncompleteAttributes)
{
  ZMesh mesh;
  mesh.setVertices(std::vector<glm::vec3>{
    {0, 0, 0},
    {1, 0, 0},
    {1, 1, 0},
    {0, 1, 0}
  });
  mesh.setIndices({0, 1, 2, 0, 2, 3});
  mesh.setNormals(std::vector<glm::vec3>(4, {0, 0, 1}));
  mesh.setColors(std::vector<glm::vec4>(3, glm::vec4(1.f)));
  const auto pieces = mesh.split(1);
  ASSERT_EQ(pieces.size(), 2u);
  for (size_t i = 0; i < pieces.size(); ++i) {
    EXPECT_FALSE(pieces[i].hasIndices());
    EXPECT_EQ(pieces[i].vertices(), mesh.triangleVertices(i));
    EXPECT_TRUE(pieces[i].colors().empty());
  }
}

TEST(ZMeshTest, SplitHandlesShortPrimitivesAndRejectsMissingVertices)
{
  for (const auto type : {ZMesh::Type::TRIANGLES, ZMesh::Type::TRIANGLE_STRIP, ZMesh::Type::TRIANGLE_FAN}) {
    ZMesh mesh(type);
    EXPECT_TRUE(mesh.split(1).empty());
    EXPECT_TRUE(mesh.triangleIndices().empty());
    mesh.setVertices(std::vector<glm::vec3>{
      {0, 0, 0},
      {1, 0, 0}
    });
    EXPECT_TRUE(mesh.split(1).empty());
    mesh.setIndices({0});
    EXPECT_TRUE(mesh.triangleIndices().empty());
    mesh.setIndices({0, 1, 2});
    EXPECT_THROW((void)mesh.split(1), ZException);
  }
}

class ZVulkanBlockIdPlanTest : public ::testing::Test
{
protected:
  using Plan = ZVulkanBlockIdPlan;
  using Method = VulkanBlockIdCompactionMethod;
  static constexpr auto unique = Method::AppendStorageParallelFlushGpuUnique;

  ZVulkanDeviceSupport limits;

  void SetUp() override
  {
    limits.maxComputeWorkGroupCountX = 65535u;
    limits.maxComputeWorkGroupCountY = 65535u;
    limits.maxBufferSize = 1024u * 1024u * 1024u;
    limits.maxStorageBufferRange = 128u * 1024u * 1024u;
    limits.maxMemoryAllocationSize = 1024u * 1024u * 1024u;
  }
};

TEST_F(ZVulkanBlockIdPlanTest, UniqueOutputIsBoundedByBothInputLanesAndInclusiveDomain)
{
  const auto volume = Plan::make(17u, 16u, 2u, 1000000u, unique, limits);
  EXPECT_EQ(volume.groupsX, 2u);
  EXPECT_EQ(volume.groupsY, 1u);
  EXPECT_EQ(volume.bitsetWords, 31251u);
  EXPECT_EQ(volume.payloadOffsetWords, 9u + 31251u);
  EXPECT_EQ(volume.capacity, 17u * 16u * 2u * 4u);
  EXPECT_EQ(volume.outputBytes, (9u + 31251u + volume.capacity) * sizeof(uint32_t));
  EXPECT_EQ(volume.emitGroups, 123u);

  const auto slice = Plan::make(17u, 16u, 1u, 1000000u, unique, limits, 1u);
  EXPECT_EQ(slice.bitsetWords, volume.bitsetWords);
  EXPECT_EQ(slice.capacity, 17u * 16u);
  EXPECT_EQ(slice.outputBytes, (9u + 31251u + slice.capacity) * sizeof(uint32_t));
  for (uint32_t lastId : {0u, 31u, 32u, 33u}) {
    const auto plan = Plan::make(17u, 16u, 1u, lastId, unique, limits);
    EXPECT_EQ(plan.bitsetWords, lastId < 32u ? 1u : 2u);
    EXPECT_EQ(plan.capacity, lastId);
  }
}

TEST_F(ZVulkanBlockIdPlanTest, DenseAndRawHaveDistinctPayloadBounds)
{
  for (auto method : {Method::DenseBitsetReadback, Method::DenseBitsetFlagsReadback}) {
    const auto dense = Plan::make(17u, 16u, 2u, 32u, method, limits);
    EXPECT_EQ(dense.capacity, 2u);
    EXPECT_EQ(dense.payloadOffsetWords, 9u);
    EXPECT_EQ(dense.outputBytes, (9u + 2u) * sizeof(uint32_t));
    EXPECT_EQ(dense.emitGroups, 0u);
  }
  for (auto method : {Method::AppendStorageParallelFlush, Method::AppendSampledParallelFlush}) {
    const auto raw = Plan::make(17u, 16u, 2u, 32u, method, limits);
    EXPECT_EQ(raw.bitsetWords, 0u);
    EXPECT_EQ(raw.capacity, 17u * 16u * 2u * 4u);
    EXPECT_EQ(raw.payloadOffsetWords, 9u);
    EXPECT_EQ(raw.outputBytes, (9u + raw.capacity) * sizeof(uint32_t));
    EXPECT_EQ(Plan::make(17u, 16u, 1u, 32u, method, limits, 1u).capacity, 17u * 16u);
    EXPECT_TRUE(Plan::rawFits(3840u, 2160u, 1u, limits));
    EXPECT_FALSE(Plan::rawFits(3840u, 2160u, 2u, limits));
    EXPECT_THROW((void)Plan::make(3840u, 2160u, 2u, 32u, method, limits), ZException);
  }
}

TEST_F(ZVulkanBlockIdPlanTest, StorageAndAllocationLimitsIncludeHeaderAndBitset)
{
  // One pixel emits at most four IDs. The inclusive domain through 32 needs two words.
  limits.maxStorageBufferRange = (9u + 2u + 4u) * sizeof(uint32_t);
  EXPECT_EQ(Plan::make(1u, 1u, 1u, 32u, unique, limits).outputBytes, limits.maxStorageBufferRange);
  --limits.maxStorageBufferRange;
  EXPECT_THROW((void)Plan::make(1u, 1u, 1u, 32u, unique, limits), ZException);
  limits.maxBufferSize = (9u + 4u) * sizeof(uint32_t);
  EXPECT_TRUE(Plan::rawFits(1u, 1u, 1u, limits));
  --limits.maxBufferSize;
  EXPECT_FALSE(Plan::rawFits(1u, 1u, 1u, limits));
  ++limits.maxBufferSize;
  limits.maxMemoryAllocationSize = (9u + 4u) * sizeof(uint32_t);
  EXPECT_TRUE(Plan::rawFits(1u, 1u, 1u, limits));
  --limits.maxMemoryAllocationSize;
  EXPECT_FALSE(Plan::rawFits(1u, 1u, 1u, limits));
  EXPECT_THROW((void)Plan::make(1u, 1u, 1u, 4u, unique, limits), ZException);
}

TEST_F(ZVulkanBlockIdPlanTest, EmitCanStrideButImageDispatchMustFit)
{
  limits.maxComputeWorkGroupCountX = 2u;
  limits.maxComputeWorkGroupCountY = 1u;
  const auto plan = Plan::make(32u, 16u, 1u, 16384u, unique, limits);
  EXPECT_EQ(plan.bitsetWords, 513u);
  EXPECT_EQ(plan.emitGroups, 2u);
  EXPECT_THROW((void)Plan::make(33u, 16u, 1u, 32u, unique, limits), ZException);
  EXPECT_THROW((void)Plan::make(32u, 17u, 1u, 32u, unique, limits), ZException);
}

TEST_F(ZVulkanBlockIdPlanTest, InvalidInputsAndCounterOverflowFailBeforeAllocation)
{
  constexpr auto maxUint = std::numeric_limits<uint32_t>::max();
  EXPECT_THROW((void)Plan::make(0u, 1u, 1u, 32u, unique, limits), ZException);
  EXPECT_THROW((void)Plan::make(1u, 1u, 9u, 32u, unique, limits), ZException);
  EXPECT_THROW((void)Plan::make(1u, 1u, 1u, maxUint, unique, limits), ZException);
  EXPECT_THROW((void)Plan::make(1u, 1u, 1u, 32u, unique, limits, 0u), ZException);
  // The invalid-ID flag shares bit 31 with a per-attachment count for GPU
  // unique, the global count for dense, and no counter in dense flags mode.
  EXPECT_THROW((void)Plan::make(32768u, 16384u, 1u, 1024u, unique, limits), ZException);
  EXPECT_EQ(Plan::make(16384u, 16384u, 2u, 1024u, unique, limits).capacity, 1024u);
  EXPECT_THROW((void)Plan::make(16384u, 16384u, 2u, 1024u, Method::DenseBitsetReadback, limits), ZException);
  EXPECT_EQ(Plan::make(16384u, 16384u, 2u, 1024u, Method::DenseBitsetFlagsReadback, limits).bitsetWords, 33u);
  limits.maxComputeWorkGroupCountX = limits.maxComputeWorkGroupCountY = maxUint;
  EXPECT_FALSE(Plan::rawFits(maxUint, maxUint, 8u, limits));
  EXPECT_THROW((void)Plan::make(maxUint, maxUint, 8u, 32u, unique, limits), ZException);
}

} // namespace
} // namespace nim
