#include "zcutspanparameter.h"

#include "zparameteranimation.h"
#include "zparameterkey.h"
#include "ztest.h"
#include <QThread>
#include <thread>

using namespace nim;

TEST(ZCutSpanParameterTest, SetValueSameAsCopiesBindingFields)
{
  ZCutSpanParameter src("Global X Cut", glm::vec2(0.0f, 0.0f), 0.0f, 0.0f);
  src.setMode(ZCutSpanParameter::Mode::Absolute);
  src.setPins(false, false);
  src.applyBounds(0.0, 200.0);
  src.set(glm::vec2(10.0f, 190.0f));
  src.setNormalized(glm::dvec2(0.25, 0.75));

  ZCutSpanParameter dst("Global X Cut", glm::vec2(0.0f, 0.0f), 0.0f, 200.0f);
  EXPECT_EQ(dst.mode(), ZCutSpanParameter::Mode::TrackEdges);
  EXPECT_TRUE(dst.pinLower());
  EXPECT_TRUE(dst.pinUpper());

  dst.setValueSameAs(src);

  EXPECT_EQ(dst.mode(), ZCutSpanParameter::Mode::Absolute);
  EXPECT_FALSE(dst.pinLower());
  EXPECT_FALSE(dst.pinUpper());
  EXPECT_DOUBLE_EQ(dst.normalized()[0], src.normalized()[0]);
  EXPECT_DOUBLE_EQ(dst.normalized()[1], src.normalized()[1]);
  EXPECT_FLOAT_EQ(dst.minimum(), 0.0f);
  EXPECT_FLOAT_EQ(dst.maximum(), 200.0f);
  EXPECT_FLOAT_EQ(dst.get()[0], 10.0f);
  EXPECT_FLOAT_EQ(dst.get()[1], 190.0f);
}

TEST(ZCutSpanParameterTest, ParameterKeyConstructorCopiesRangeAndValue)
{
  ZCutSpanParameter src("Global X Cut", glm::vec2(0.0f, 0.0f), 0.0f, 0.0f);
  src.setMode(ZCutSpanParameter::Mode::Absolute);
  src.setPins(false, false);
  src.applyBounds(0.0, 200.0);
  src.set(glm::vec2(10.0f, 190.0f));

  ZParameterKey key(1.0, src);
  auto* asCut = dynamic_cast<ZCutSpanParameter*>(&key.value());
  ASSERT_TRUE(asCut);

  EXPECT_EQ(asCut->mode(), ZCutSpanParameter::Mode::Absolute);
  EXPECT_FALSE(asCut->pinLower());
  EXPECT_FALSE(asCut->pinUpper());
  EXPECT_FLOAT_EQ(asCut->minimum(), 0.0f);
  EXPECT_FLOAT_EQ(asCut->maximum(), 200.0f);
  EXPECT_FLOAT_EQ(asCut->get()[0], 10.0f);
  EXPECT_FLOAT_EQ(asCut->get()[1], 190.0f);
}

TEST(ZCutSpanParameterTest, ReadValueSeedsRangeWhenUnbound)
{
  ZCutSpanParameter p("Global X Cut");
  EXPECT_FLOAT_EQ(p.minimum(), 0.0f);
  EXPECT_FLOAT_EQ(p.maximum(), 0.0f);

  json::object obj;
  obj["Mode StringIntOption"] = "Absolute";
  obj["Pin Lower Bool"] = false;
  obj["Pin Upper Bool"] = false;
  obj["Normalized [0..1] DoubleSpan"] = json::array{0.0, 1.0};
  obj["Range FloatSpan"] = json::array{1767.0, 13173.0};

  p.readValue(obj);

  EXPECT_FLOAT_EQ(p.minimum(), 1767.0f);
  EXPECT_FLOAT_EQ(p.maximum(), 13173.0f);
  EXPECT_FLOAT_EQ(p.get()[0], 1767.0f);
  EXPECT_FLOAT_EQ(p.get()[1], 13173.0f);
  EXPECT_EQ(p.mode(), ZCutSpanParameter::Mode::Absolute);
  EXPECT_FALSE(p.pinLower());
  EXPECT_FALSE(p.pinUpper());
}

TEST(ZCutSpanParameterTest, ReadValueAcceptsIntegerJsonForFloatingSpan)
{
  ZCutSpanParameter p("Global X Cut");

  json::object obj;
  obj["Mode StringIntOption"] = "Absolute";
  obj["Pin Lower Bool"] = false;
  obj["Pin Upper Bool"] = false;
  obj["Normalized [0..1] DoubleSpan"] = json::array{0, 1};
  obj["Range FloatSpan"] = json::array{12, 34};

  p.readValue(obj);

  EXPECT_FLOAT_EQ(p.minimum(), 12.0f);
  EXPECT_FLOAT_EQ(p.maximum(), 34.0f);
  EXPECT_FLOAT_EQ(p.get()[0], 12.0f);
  EXPECT_FLOAT_EQ(p.get()[1], 34.0f);
}

TEST(ZParameterAnimationTest, QueuedFrameSkipsReleasedReboundAndDestroyedBindings)
{
  ZFloatParameter parameter("P", 0.f, 0.f, 10.f);
  auto track = [&](float value) {
    ZFloatParameter key("P", value, 0.f, 10.f);
    auto animation = std::make_unique<ZParameterAnimation>("P", key.type());
    animation->addKey(std::make_unique<ZParameterKey>(0., key));
    animation->bindParameter(parameter);
    return animation;
  };
  auto first = track(1.f);
  auto last = track(2.f);
  auto released = track(3.f);
  auto rebound = track(4.f);
  auto removed = track(5.f);
  auto expired = track(6.f);
  auto temporary = std::make_unique<ZFloatParameter>("P", 0.f, 0.f, 10.f);
  expired->bindParameter(*temporary);

  ZParameterAnimation::Frame frame(0., QThread::currentThread());
  // Collect from a different thread, but control exactly when the owner
  // consumes the frame, without depending on event-loop timing.
  std::thread sender([&] {
    for (const auto* item : {first.get(), last.get(), released.get(), rebound.get(), removed.get(), expired.get()}) {
      frame.dispatch(*item);
    }
  });
  sender.join();
  ASSERT_TRUE(frame.hasQueuedUpdates());
  ASSERT_FLOAT_EQ(parameter.get(), 0.f);
  released->releaseParameter();
  rebound->releaseParameter();
  rebound->bindParameter(parameter);
  removed.reset();
  temporary.reset();
  EXPECT_EQ(expired->boundParameter(), nullptr);
  frame.applyQueuedUpdates();
  EXPECT_FLOAT_EQ(parameter.get(), 2.f);

  rebound->setCurrentTime(0.);
  EXPECT_FLOAT_EQ(parameter.get(), 4.f);
}

TEST(ZParameterAnimationTest, RemoveRedundantKeysAlwaysKeepsLastKey)
{
  // Use a trivial float track: four identical keys should compress to just the
  // explicit endpoints (first + last).
  ZFloatParameter p("P", 5.0f, 0.0f, 10.0f);
  ZParameterAnimation anim("P", p.type());
  anim.addKey(std::make_unique<ZParameterKey>(0.0, p), /*keepRedundant=*/true);
  anim.addKey(std::make_unique<ZParameterKey>(1.0, p), /*keepRedundant=*/true);
  anim.addKey(std::make_unique<ZParameterKey>(2.0, p), /*keepRedundant=*/true);
  anim.addKey(std::make_unique<ZParameterKey>(3.0, p), /*keepRedundant=*/true);

  anim.removeRedundantKeys();

  ASSERT_EQ(anim.numKeys(), 2);
  EXPECT_DOUBLE_EQ(anim.keys().front()->time(), 0.0);
  EXPECT_DOUBLE_EQ(anim.keys().back()->time(), 3.0);
  EXPECT_TRUE(anim.keys().front()->value().jsonValue() == anim.keys().back()->value().jsonValue());
}

TEST(ZParameterAnimationTest, ReadValueAcceptsIntegerJsonForFloatingKeyTimeAndValue)
{
  json::object key;
  key["time"] = 5;
  key["type"] = "Linear";
  key["value"] = 1;

  json::object track;
  track["keys"] = json::array{key};

  std::unique_ptr<ZParameterAnimation> anim(ZParameterAnimation::create("Opacity Float", track));
  ASSERT_TRUE(anim);
  ASSERT_EQ(anim->numKeys(), 1);
  EXPECT_DOUBLE_EQ(anim->keys().front()->time(), 5.0);

  const auto* value = dynamic_cast<const ZFloatParameter*>(&anim->keys().front()->value());
  ASSERT_TRUE(value);
  EXPECT_FLOAT_EQ(value->get(), 1.0f);
}
