#include "z3dpagedprobe_p.h"

#include <gtest/gtest.h>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace nim {
namespace {

TEST(Z3DPagedProbeTest, FullSweepCoversBothFacesAndLastAlignedSlotOnEveryAxis)
{
  // The endpoint sweep keeps the layout of the original qualification results.
  constexpr size_t interior = 60;
  constexpr size_t phases = 256;
  constexpr size_t gridPoints = interior * phases + 1;
  constexpr size_t pairs = gridPoints + interior * phases + 2 * phases;
  constexpr size_t controls = 4;
  for (int axis = 0; axis < 3; ++axis) {
    for (uint32_t edge = 128; edge <= 2048; edge += 64) {
      glm::uvec3 extent(8);
      extent[axis] = edge;
      const auto records = paged_probe::makeInputs(extent, axis, paged_probe::Sweep::Full);
      ASSERT_EQ(records.size(), 2 * (pairs + controls));
      EXPECT_EQ(records.front()[axis], 0.f);
      EXPECT_EQ(records[2 * (gridPoints - 1)][axis], float(interior));
      EXPECT_EQ(records[2 * gridPoints][axis], 0.5f / phases);
      glm::uvec3 expected(0);
      expected[axis] = edge - 64;
      EXPECT_EQ(glm::uvec3(records[1]), expected);
      EXPECT_EQ(glm::uvec3(records[2 * pairs - 1]), expected);
      EXPECT_EQ(records.back()[axis], 1.f); // Deliberately shift one texel.
    }
  }
}

TEST(Z3DPagedProbeTest, FragmentScreenExercisesBothSlotsAndEveryRoundingBoundary)
{
  constexpr size_t phases = 256;
  constexpr size_t pairsPerSlot = 3 + 4 * phases; // Linear control, both faces, then four values per phase.
  constexpr size_t screenSentinels = 6; // Four shared controls and two physical slot markers.
  const auto checkMarkers = [](glm::uvec3 extent, int axis, const auto& records) {
    const auto texels = paged_probe::makeVolume(extent, axis, paged_probe::Sweep::Screen);
    const auto middle = glm::uvec3(records[1]);
    const auto last = glm::uvec3(records[2 * pairsPerSlot + 1]);
    for (size_t marker = 0; marker < 2; ++marker) {
      const size_t i = records.size() - 4 + 2 * marker;
      glm::vec3 local(4.5f);
      local[axis] = 0.5f + float(marker);
      EXPECT_EQ(glm::vec3(records[i]), local);
      EXPECT_EQ(glm::uvec3(records[i + 1]), marker == 0 ? middle : last);
      const auto at = [&](glm::uvec3 origin) {
        const auto p = origin + glm::uvec3(local) + 2u;
        return texels[p.x + extent.x * (p.y + extent.y * p.z)];
      };
      EXPECT_EQ(at(glm::uvec3(0u)), 0u);
      EXPECT_EQ(at(middle), marker == 0 ? 255u : 0u);
      EXPECT_EQ(at(last), marker == 1 ? 255u : 0u);
    }
  };
  for (int axis = 0; axis < 3; ++axis) {
    for (uint32_t width : {1920u, 1984u, 2048u}) {
      glm::uvec3 extent(8u);
      extent[axis] = width;
      const auto records = paged_probe::makeInputs(extent, axis, paged_probe::Sweep::Screen);
      ASSERT_EQ(records.size(), 2 * (2 * pairsPerSlot + screenSentinels));
      checkMarkers(extent, axis, records);
      for (size_t slot = 0; slot < 2; ++slot) {
        const size_t start = 2 * slot * pairsPerSlot;
        glm::uvec3 expected(0);
        expected[axis] = slot == 0 ? (width / 128) * 64 : width - 64;
        for (size_t j = 0; j < pairsPerSlot; ++j) {
          ASSERT_EQ(glm::uvec3(records[start + 2 * j + 1]), expected);
        }
        EXPECT_EQ(records[start][axis], 1.f);
        EXPECT_EQ(records[start + 2][axis], 0.f);
        EXPECT_EQ(records[start + 4][axis], 60.f);
        for (size_t phase = 0; phase < phases; ++phase) {
          const size_t i = start + 2 * (3 + 4 * phase);
          const float point = records[i][axis];
          const float midpoint = point + 0.5f / phases;
          EXPECT_EQ(glm::fract(point), float(phase) / phases);
          EXPECT_EQ(records[i + 2][axis], midpoint);
          EXPECT_EQ(records[i + 4][axis], std::nextafter(midpoint, 0.f));
          EXPECT_EQ(records[i + 6][axis], std::nextafter(midpoint, 60.f));
        }
      }
    }
  }
  const auto mixed = paged_probe::makeInputs({192, 320, 128}, 0, paged_probe::Sweep::Screen);
  ASSERT_EQ(mixed.size(), 2 * (2 * pairsPerSlot + screenSentinels));
  EXPECT_EQ(glm::uvec3(mixed[1]), glm::uvec3(64, 128, 64));
  EXPECT_EQ(glm::uvec3(mixed[2 * pairsPerSlot + 1]), glm::uvec3(128, 256, 64));
  checkMarkers({192, 320, 128}, 0, mixed);
}

TEST(Z3DPagedProbeTest, ScreenRejectsCollapsedFilteringAndIncorrectSlotTranslations)
{
  using namespace paged_probe;
  constexpr size_t phases = 256;
  constexpr size_t pairsPerSlot = 3 + 4 * phases;
  constexpr size_t n = 2 * pairsPerSlot;
  const auto records = makeInputs({1984, 8, 8}, 0, Sweep::Screen);
  std::vector<glm::vec2> samples(n, glm::vec2(0.5f));
  samples.insert(samples.end(),
                 {
                   {0, 0},
                   {1, 1},
                   {0, 1},
                   {1, 0},
                   {0, 1},
                   {0, 1}
  });
  ASSERT_EQ(records.size(), 2 * samples.size());
  EXPECT_FALSE(controlsPassed(samples, Sweep::Screen)); // Constant half intensity with correct sentinels.
  for (size_t start : {size_t{0}, pairsPerSlot}) {
    for (size_t phase = 0; phase < phases; ++phase) {
      const size_t i = start + 3 + 4 * phase;
      // Distance to the closest black center in the two-texel repeating pattern.
      samples[i] = glm::vec2(std::abs(std::remainder(records[2 * i].x - 0.5f, 2.f)));
    }
  }
  ASSERT_TRUE(controlsPassed(samples, Sweep::Screen));
  for (size_t start : {size_t{0}, pairsPerSlot}) {
    samples[start] = glm::vec2(1.f); // Nearest filtering.
    EXPECT_FALSE(controlsPassed(samples, Sweep::Screen));
    samples[start] = glm::vec2(0.5f);
    for (int lane = 0; lane < 2; ++lane) {
      for (size_t phase = 0; phase < phases; ++phase) {
        auto& value = samples[start + 3 + 4 * phase][lane];
        const auto original = value;
        value = original < 0.5f ? 1.f : 0.f;
        EXPECT_FALSE(controlsPassed(samples, Sweep::Screen));
        value = original;
      }
      auto& black = samples[start + 3 + 4 * (phases / 2)][lane];
      black = 1.f / 255.f;
      EXPECT_TRUE(controlsPassed(samples, Sweep::Screen));
      black = 2.f / 255.f;
      EXPECT_FALSE(controlsPassed(samples, Sweep::Screen));
      black = 0.f;
    }
  }
  // Ignoring either translation reads black. Swapping the two origins
  // misses both markers, even when the one-texel shifts still work.
  for (size_t marker : {n + 4, n + 5}) {
    samples[marker].y = 0.f;
    EXPECT_FALSE(controlsPassed(samples, Sweep::Screen));
    samples[marker].y = 1.f;
  }
  samples[n + 4].y = samples[n + 5].y = 0.f;
  EXPECT_FALSE(controlsPassed(samples, Sweep::Screen));
  samples.resize(n + 4);
  EXPECT_TRUE(controlsPassed(samples, Sweep::Full));
  samples.back().y = samples.back().x;
  EXPECT_FALSE(controlsPassed(samples, Sweep::Full));
}

} // namespace
} // namespace nim
