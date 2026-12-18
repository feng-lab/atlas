#include "zrunpagedsamplingprobe.h"

#include "z3dpagedprobe.h"
#include "z3dpagedprobe_p.h"
#include "z3dtypes.h"
#include "zcommandlineflags.h"
#include "zlog.h"
#include "zvulkanpagedprobe.h"

#include <QCryptographicHash>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <type_traits>

ABSL_DECLARE_FLAG(nim::RenderBackend, atlas_default_render_backend);
ABSL_FLAG(bool, atlas_run_paged_sampling_probe, false, "Measure R8 paged interpolation across physical slots");
ABSL_FLAG(std::string, atlas_paged_sampling_report, "", "New JSON file for --atlas_run_paged_sampling_probe");

namespace nim {
namespace paged_probe {

constexpr uint32_t kSlot = 64;
constexpr uint32_t kHalo = 2;
constexpr int kInterior = kSlot - 2 * kHalo;
constexpr int kGrid = 256;
constexpr int kFineGrid = 8192;
constexpr int kReportSchema = 2;
constexpr int kScreenRevision = 2;
constexpr size_t kScreenPrefix = 3; // Half intensity, lower face, upper face.
constexpr size_t kPairsPerPhase = 4; // Grid point, midpoint and both adjacent floats.
constexpr size_t kPairsPerSlot = kScreenPrefix + kPairsPerPhase * kGrid;
constexpr uint32_t kMarkerRow = 6; // Ordinary trilinear samples reach at most row 5 in each transverse axis.
constexpr float kMarkerCoord = float(kMarkerRow - kHalo) + 0.5f;
constexpr float kR8Code = 1.f / 255.f;

constexpr size_t kCommonSentinels = 4;
const std::array<glm::vec2, kCommonSentinels + 2> kSentinels{
  {{0, 0}, {1, 1}, {0, 1}, {1, 0}, {0, 1}, {0, 1}}
};

static std::span<const glm::vec2> sentinels(Sweep sweep)
{
  return {kSentinels.data(), sweep == Sweep::Full ? kCommonSentinels : kSentinels.size()};
}

static glm::uvec3 lastSlot(glm::uvec3 extent)
{
  return extent - glm::min(extent, glm::uvec3(kSlot));
}

static glm::uvec3 middleSlot(glm::uvec3 last)
{
  const glm::uvec3 middle = ((last / kSlot + 1u) / 2u) * kSlot;
  CHECK(middle != last && middle != glm::uvec3(0u));
  return middle;
}

static size_t indexOf(glm::uvec3 p, glm::uvec3 extent)
{
  return p.x + size_t(extent.x) * (p.y + size_t(extent.y) * p.z);
}

// Rotate the sweep and the pattern together. The center row alternates
// full contrast, the other rows exercise all eight interpolation weights.
std::vector<uint8_t> makeVolume(glm::uvec3 extent, int axis, Sweep sweep)
{
  CHECK_GE(axis, 0);
  CHECK_LT(axis, 3);
  std::vector<uint8_t> texels(size_t(extent.x) * extent.y * extent.z);
  glm::uvec3 p;
  for (p.z = 0; p.z < extent.z; ++p.z) {
    for (p.y = 0; p.y < extent.y; ++p.y) {
      for (p.x = 0; p.x < extent.x; ++p.x) {
        const auto j = p[axis] % kSlot;
        const auto u = p[(axis + 1) % 3] % kSlot;
        const auto v = p[(axis + 2) % 3] % kSlot;
        auto& value = texels[indexOf(p, extent)];
        if (sweep == Sweep::Screen && u == kMarkerRow && v == kMarkerRow) {
          value = 0;
        } else {
          value = uint8_t(u == kHalo && v == kHalo ? 255 * (j & 1)
                                                   : (151 * j + 77 * u + 39 * v + 13 * u * j + 11 * u * v) % 256);
        }
      }
    }
  }
  if (sweep == Sweep::Screen) {
    // The repeating data alone cannot detect a sampler that masks off the
    // high slot bits. Only the intended 3D origin can reach each white texel.
    const auto last = lastSlot(extent);
    CHECK(glm::all(glm::greaterThan(extent - last, glm::uvec3(kMarkerRow))));
    glm::uvec3 marker(kMarkerRow);
    marker[axis] = kHalo;
    texels[indexOf(middleSlot(last) + marker, extent)] = 255;
    ++marker[axis];
    texels[indexOf(last + marker, extent)] = 255;
  }
  return texels;
}

std::vector<glm::vec4> makeInputs(glm::uvec3 extent, int axis, Sweep sweep)
{
  CHECK_GE(axis, 0);
  CHECK_LT(axis, 3);
  std::vector<glm::vec4> records;
  const auto last = lastSlot(extent);
  auto move = last;
  auto add = [&](float t, float u = 0.5f, float v = 0.5f) {
    glm::vec3 p;
    p[axis] = t;
    p[(axis + 1) % 3] = u;
    p[(axis + 2) % 3] = v;
    records.emplace_back(p, float(kInterior - 1));
    records.emplace_back(move, 0.f);
  };
  if (sweep == Sweep::Full) {
    // Keep the original endpoint sequence and its hashes comparable with earlier packages.
    for (int i = 0; i <= kInterior * kGrid; ++i) {
      add(float(i) / kGrid);
    }
    for (int i = 0; i < kInterior * kGrid; ++i) {
      add((float(i) + 0.5f) / kGrid);
    }
    for (int i = 0; i < kGrid; ++i) {
      const float t = float(i % kInterior) + (float(i) + 0.5f) / kGrid;
      add(std::nextafter(t, 0.f), 1.125f, 2.75f);
      add(std::nextafter(t, float(kInterior)), 1.125f, 2.75f);
    }
  } else {
    // Compare slot zero with a central aligned slot and the final slot. Rotate
    // through local voxels while covering each phase and both sides of its tie.
    for (const auto& slot : {middleSlot(last), last}) {
      move = slot;
      add(1.f); // Halfway between black and white. Nearest filtering must fail.
      add(0.f);
      add(float(kInterior));
      for (int i = 0; i < kGrid; ++i) {
        const float base = float(i % kInterior) + float(i) / kGrid;
        const float tie = base + 0.5f / kGrid;
        add(base);
        add(tie);
        add(std::nextafter(tie, 0.f), 1.125f, 2.75f);
        add(std::nextafter(tie, float(kInterior)), 1.125f, 2.75f);
      }
    }
  }
  // Equal texel centers, then deliberately shift one texel. A shader that
  // ignores the slot or never writes the second lane cannot pass this test.
  add(0.5f);
  add(1.5f);
  move[axis] = 1;
  add(0.5f);
  add(1.5f);
  if (sweep == Sweep::Screen) {
    move = middleSlot(last);
    add(0.5f, kMarkerCoord, kMarkerCoord);
    move = last;
    add(1.5f, kMarkerCoord, kMarkerCoord);
  }
  return records;
}

bool controlsPassed(std::span<const glm::vec2> samples, Sweep sweep)
{
  const auto expected = sentinels(sweep);
  CHECK_GT(samples.size(), expected.size());
  const size_t count = samples.size() - expected.size();
  bool passed = std::equal(expected.begin(), expected.end(), samples.begin() + count);
  if (sweep == Sweep::Screen) {
    // Allow one R8 code against the linear reference. A separate comparison
    // still requires bitwise agreement between the two placements.
    CHECK_EQ(count, 2 * kPairsPerSlot);
    const auto matches = [](glm::vec2 pair, float value) {
      return glm::all(glm::lessThanEqual(glm::abs(pair - value), glm::vec2(kR8Code)));
    };
    for (size_t start = 0; start < count; start += kPairsPerSlot) {
      passed &= matches(samples[start], 0.5f);
      // The alternating row has a black center at each even local voxel
      // and a white center at each odd one. Wrapping preserves parity.
      static_assert(kInterior % 2 == 0);
      for (int i = 0; i < kGrid; ++i) {
        const float distance = std::abs(float(i) / kGrid - 0.5f);
        passed &= matches(samples[start + kScreenPrefix + kPairsPerPhase * i], i % 2 ? 1.f - distance : distance);
      }
    }
  }
  return passed;
}

// Unsnapped trilinear reference in R8 code units, separate from the bitwise
// relocation decision. Numerical accuracy and repeatability are distinct.
static double reference(glm::dvec3 p, glm::uvec3 extent, const std::vector<uint8_t>& texels)
{
  p += 1.5; // two halo voxels minus half a texel
  const auto base = glm::uvec3(p);
  const auto w = glm::fract(p);
  double value = 0;
  for (unsigned i = 0; i < 8; ++i) {
    const glm::uvec3 offset(i & 1, (i >> 1) & 1, i >> 2);
    const auto weights = glm::mix(1.0 - w, w, glm::dvec3(offset));
    value += texels[indexOf(base + offset, extent)] * weights.x * weights.y * weights.z;
  }
  return value;
}

template<typename Sample>
bool measureSweep(QJsonObject& report, Sweep kind, Sample sample)
{
  QElapsedTimer timer;
  timer.start();
  int total = 0;
  int failures = 0;
  QJsonArray cases;
  auto sweep = [&](glm::uvec3 extent, int axis) {
    const auto texels = makeVolume(extent, axis, kind);
    const auto inputs = makeInputs(extent, axis, kind);
    const int count = int(inputs.size() / 2 - sentinels(kind).size());
    // Keep the test matrix independent of renderer policy. Only the forced
    // fine grid on an irregular layout is a sensitivity control.
    const bool regular =
      std::has_single_bit(extent.x) && std::has_single_bit(extent.y) && std::has_single_bit(extent.z);
    for (int grid : {0, kGrid, kFineGrid}) {
      if (kind == Sweep::Screen && grid == 0) {
        continue; // The small screen evaluates only the two hardware grids.
      }
      const auto samples = sample(extent, texels, inputs, float(grid));
      CHECK_EQ(samples.size(), inputs.size() / 2);
      const bool sentinels = controlsPassed(samples, kind);
      const bool required = grid != kFineGrid || regular;
      int changed = 0;
      int invalid = 0;
      double maxError = 0;
      for (int i = 0; i < count; ++i) {
        const float a = samples[i].x;
        const float b = samples[i].y;
        if (!(a >= 0 && a <= 1 && b >= 0 && b <= 1)) {
          ++invalid;
          continue;
        }
        changed += std::bit_cast<uint32_t>(a) != std::bit_cast<uint32_t>(b);
        const auto ref = reference(glm::dvec3(inputs[2 * i]), extent, texels);
        maxError = std::max({maxError, std::abs(255.0 * a - ref), std::abs(255.0 * b - ref)});
      }
      total += count;
      failures += invalid + !sentinels + (required ? changed : 0);
      const QByteArrayView bytes(reinterpret_cast<const char*>(samples.data()), qsizetype(count * sizeof(glm::vec2)));
      const auto hash = QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex();
      cases.append(QJsonObject{
        {"extent",             QJsonArray{int(extent.x), int(extent.y), int(extent.z)}},
        {"stepsPerVoxel",      grid                                                   },
        {"required",           required                                               },
        {"comparisons",        count                                                  },
        {"changed",            changed                                                },
        {"invalid",            invalid                                                },
        {"sentinelsPassed",    sentinels                                              },
        {"maxAbsoluteErrorR8", maxError                                               },
        {"sha256",             QString::fromLatin1(hash)                              }
      });
    }
  };
  for (int axis = 0; axis < 3; ++axis) {
    // 1984 exposed midpoint instability on all measured GPU families. 1920
    // also exposes the opposite rounding direction in the 12-bit CPU model.
    constexpr uint32_t maxEdge = 2048;
    constexpr uint32_t firstScreenEdge = 1920;
    for (uint32_t width = kind == Sweep::Screen ? firstScreenEdge : 2 * kSlot; width <= maxEdge; width += kSlot) {
      glm::uvec3 thin(8);
      thin[axis] = width;
      sweep(thin, axis);
    }
    if (kind == Sweep::Screen && axis != 0) {
      continue; // One additional layout moves all three coordinates together.
    }
    glm::uvec3 mixed;
    mixed[axis] = 192;
    mixed[(axis + 1) % 3] = 320;
    mixed[(axis + 2) % 3] = 128;
    sweep(mixed, axis);
  }
  report["cases"] = cases;
  report["comparisons"] = total;
  report["failures"] = failures;
  report["passed"] = failures == 0;
  report["elapsedMs"] = double(timer.nsecsElapsed()) / 1e6;
  return failures == 0;
}

template<typename Probe>
bool measure(QJsonObject& report)
{
  Probe probe;
  report["device"] = probe.deviceInfo();
  const auto sample = [&](auto extent, const auto& texels, const auto& inputs, float steps) {
    return probe.sample(extent, texels, inputs, steps);
  };

  // Keep the original matrix and each screen independent, including on a
  // numerical failure. A successful diagnostic never changes device policy.
  const bool fullPassed = measureSweep(report, Sweep::Full, sample);
  report["fullPassed"] = fullPassed;
  QJsonObject fragment{
    {"revision", kScreenRevision}
  };
  const bool fragmentPassed =
    measureSweep(fragment, Sweep::Screen, [&](auto extent, const auto& texels, const auto& inputs, float steps) {
      if constexpr (std::is_same_v<Probe, ZVulkanPagedProbe>) {
        return probe.sampleFragment(extent, texels, inputs, steps);
      } else {
        return sample(extent, texels, inputs, steps);
      }
    });
  report["fragmentScreen"] = fragment;
  if constexpr (std::is_same_v<Probe, ZVulkanPagedProbe>) {
    QJsonObject compute{
      {"revision", kScreenRevision}
    };
    const bool computePassed = measureSweep(compute, Sweep::Screen, sample);
    report["computeScreen"] = compute;
    return fullPassed && fragmentPassed && computePassed;
  }
  return fullPassed && fragmentPassed;
}

} // namespace paged_probe

int runPagedSamplingProbe(std::string_view gitVersion)
{
  QFile file(QString::fromStdString(absl::GetFlag(FLAGS_atlas_paged_sampling_report)));
  if (file.fileName().isEmpty() || !file.open(QIODevice::WriteOnly | QIODevice::NewOnly)) {
    LOG(ERROR) << "--atlas_paged_sampling_report must specify a new writable file";
    return 1;
  }
  const bool vk = absl::GetFlag(FLAGS_atlas_default_render_backend) == RenderBackend::Vulkan;
  QJsonObject report{
    {"schema", paged_probe::kReportSchema},
    {"gitVersion", QString::fromUtf8(gitVersion.data(), qsizetype(gitVersion.size()))},
    {"backend", vk ? "vulkan" : "opengl"},
    {"passed", false}
  };
  bool passed = false;
  try {
    passed = vk ? paged_probe::measure<ZVulkanPagedProbe>(report) : paged_probe::measure<Z3DPagedProbe>(report);
  }
  catch (const std::exception& e) {
    LOG(ERROR) << "Paged sampling probe failed: " << e.what();
    report["error"] = QString::fromUtf8(e.what());
  }
  report["passed"] = passed;
  const auto bytes = QJsonDocument(report).toJson();
  if (file.write(bytes) != bytes.size() || !file.flush()) {
    LOG(ERROR) << "Could not write paged sampling report: " << file.errorString();
    return 1;
  }
  LOG(INFO) << "Paged sampling probe passed=" << passed << " full comparisons=" << report["comparisons"].toInt()
            << " fragment screen comparisons=" << report["fragmentScreen"].toObject()["comparisons"].toInt();
  return passed ? 0 : 1;
}

} // namespace nim
