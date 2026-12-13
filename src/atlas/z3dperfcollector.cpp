#include "z3dperfcollector.h"

#include "zabslflagtypes.h"
#include "zioutils.h"
#include "zlog.h"
#include "zcommandlineflags.h"

#include <QFileInfo>

#include <algorithm>
#include <array>
#include <cctype>
#include <limits>
#include <mutex>
#include <optional>
#include <unordered_map>
#include "zjson.h"

namespace nim {

enum class PerfMode
{
  Off,
  Light,
  Full,
};

inline constexpr std::array<AbslEnumFlagValue<PerfMode>, 3> kPerfModeFlagValues{
  {
   {"off", PerfMode::Off},
   {"light", PerfMode::Light},
   {"full", PerfMode::Full},
   }
};

inline bool AbslParseFlag(absl::string_view text, PerfMode* value, std::string* error)
{
  return parseAbslEnumFlag(text, value, error, "PerfMode", kPerfModeFlagValues);
}

inline std::string AbslUnparseFlag(PerfMode value)
{
  return unparseAbslEnumFlag(value, kPerfModeFlagValues);
}

} // namespace nim

ABSL_FLAG(nim::PerfMode, atlas_perf_mode, nim::PerfMode::Light, "Perf mode: off|light|full");
ABSL_FLAG(std::optional<std::string>,
          atlas_perf_trace,
          std::nullopt,
          "If non-empty, write Chrome trace JSON for each flushed frame to this path (overwrites)");
ABSL_FLAG(std::optional<std::string>,
          atlas_perf_trace_append,
          std::nullopt,
          "If non-empty, append this frame's Chrome trace events into the given file (accumulates frames)");
ABSL_FLAG(std::optional<std::string>,
          atlas_perf_summary,
          std::nullopt,
          "Summary export. Format 'csv:path' or 'json:path'. Appends per-frame totals, top labels, and stats");
ABSL_FLAG(bool,
          atlas_perf_trace_calibrated,
          false,
          "If true and supported, align GPU events to CPU time axis in trace output (best-effort)");

namespace nim {

namespace {

inline constexpr char kPerfFrameSchema[] = "atlas.perf.frame";
inline constexpr uint64_t kPerfFrameSchemaVersion = 1u;

std::mutex& perfOutputMutex()
{
  static std::mutex mutex;
  return mutex;
}

} // namespace

Z3DPerfCollector& Z3DPerfCollector::instance()
{
  thread_local Z3DPerfCollector inst;
  return inst;
}

bool Z3DPerfCollector::enabled()
{
  return absl::GetFlag(FLAGS_atlas_perf_mode) != PerfMode::Off;
}

bool Z3DPerfCollector::nestedGpuScopesEnabled()
{
  return absl::GetFlag(FLAGS_atlas_perf_mode) == PerfMode::Full;
}

void Z3DPerfCollector::addSubmission(uint64_t token,
                                     uint32_t submissionId,
                                     double cpuMs,
                                     std::vector<Scope> gpuScopes,
                                     std::vector<Scope> cpuScopes,
                                     Stats stats)
{
  auto& td = m_tokens[token];
  CHECK_GT(td.startedSubmissions, 0u) << "PerfCollector missing submission-start notifications for token " << token
                                      << " (did the backend forget to call noteSubmissionStarted?)";
  td.submissions.push_back(Submission{.submissionId = submissionId,
                                      .cpuMs = cpuMs,
                                      .gpuScopes = std::move(gpuScopes),
                                      .cpuScopes = std::move(cpuScopes),
                                      .stats = std::move(stats)});

  // Keep submissions ordered for readable summaries
  std::sort(td.submissions.begin(), td.submissions.end(), [](const Submission& a, const Submission& b) {
    return a.submissionId < b.submissionId;
  });

  // Ingesting a submission may complete one or more closed tokens; try flushing.
  maybeFlush(false);
}

Z3DPerfCollector::ImmediateStats Z3DPerfCollector::ImmediateStats::since(const ImmediateStats& start) const
{
  return {.submissions = submissions - start.submissions,
          .uploads = uploads - start.uploads,
          .uploadRegions = uploadRegions - start.uploadRegions,
          .uploadBytes = uploadBytes - start.uploadBytes,
          .hostRestores = hostRestores - start.hostRestores,
          .totalMs = totalMs - start.totalMs,
          .waitMs = waitMs - start.waitMs};
}

void Z3DPerfCollector::noteImmediate(double totalMs, double waitMs)
{
  ++m_immediate.submissions;
  m_immediate.totalMs += totalMs;
  m_immediate.waitMs += waitMs;
}

void Z3DPerfCollector::noteTextureUpload(size_t bytes, size_t regions)
{
  ++m_immediate.uploads;
  m_immediate.uploadRegions += regions;
  m_immediate.uploadBytes += bytes;
}

void Z3DPerfCollector::markClosed(uint64_t token, const ImmediateStats& start)
{
  auto& td = m_tokens[token];
  td.immediate = m_immediate.since(start);
  td.closed = true;

  // Closure can be the last missing piece for a token that has already ingested
  // its final submission (e.g. fast frames). Try flushing now.
  maybeFlush(false);
}

void Z3DPerfCollector::noteSubmissionStarted(uint64_t token, uint32_t submissionId)
{
  CHECK_GT(token, 0u);
  CHECK_GT(submissionId, 0u);
  auto& td = m_tokens[token];
  CHECK(!td.closed) << "PerfCollector token " << token << " started a submission after it was marked closed";
  td.startedSubmissions++;
}

void Z3DPerfCollector::maybeFlush(bool force)
{
  if (m_tokens.empty()) {
    return;
  }

  for (auto& [tok, td] : m_tokens) {
    if (td.flushed) {
      continue;
    }
    if (!td.closed) {
      // Keep summaries ordered: don't flush later tokens while an earlier token
      // is still open.
      break;
    }

    // We can flush once:
    // - the token is closed (no more submissions will be created for it), and
    // - we've ingested all submissions that were started for that token.
    //
    // Important: submissions for different tokens may be interleaved on the
    // GPU queue, so we cannot use token ordering (tok < maxSeenToken) as a
    // proxy for completeness.
    bool safeToFlush = force;
    if (!safeToFlush) {
      if (td.submissions.empty()) {
        // No ingested submissions; this is common in OpenGL mode (no producer)
        // or in frames where nothing recorded any GPU work. Prune once closed
        // to avoid unbounded growth.
        safeToFlush = (td.startedSubmissions == 0u);
      } else {
        CHECK_GT(td.startedSubmissions, 0u)
          << "PerfCollector token " << tok << " has submissions but no submission-start notifications";
        safeToFlush = (td.submissions.size() >= static_cast<size_t>(td.startedSubmissions));
      }
    }

    if (!safeToFlush) {
      // Keep summaries ordered: do not emit token N+1 while token N is still
      // waiting for submissions to arrive.
      break;
    }

    flush(tok);
    td.flushed = true;
  }

  // Optionally prune flushed tokens to keep memory bounded.
  for (auto it = m_tokens.begin(); it != m_tokens.end();) {
    if (it->second.flushed) {
      it = m_tokens.erase(it);
    } else {
      ++it;
    }
  }
}

void Z3DPerfCollector::flush(uint64_t token)
{
  auto it = m_tokens.find(token);
  if (it == m_tokens.end()) {
    return;
  }
  const auto& td = it->second;
  if (td.submissions.empty()) {
    return;
  }

  double totalCpuMs = 0.0;
  std::unordered_map<std::string, double> gpuByLabelAll;
  std::unordered_map<std::string, double> gpuByLabelPass;
  std::unordered_map<std::string, double> cpuByLabel;
  // "pre_cpu" (perf-frame-start → first CPU encode scope start) is reported
  // once per perf token (frame). Each submission carries its own preCpuStartMs,
  // but we only care about the earliest submission.
  std::optional<double> preCpuStartFirstMs;
  uint32_t preCpuStartFirstSubmissionId = 0;
  // Aggregate stats across submissions
  Stats agg{};

  for (const auto& sub : td.submissions) {
    totalCpuMs += sub.cpuMs;
    for (const auto& s : sub.gpuScopes) {
      gpuByLabelAll[s.label] += s.ms;
      if (s.isPassScope) {
        gpuByLabelPass[s.label] += s.ms;
      }
    }
    for (const auto& s : sub.cpuScopes) {
      cpuByLabel[s.label] += s.ms;
    }
    agg.drawsSubmitted += sub.stats.drawsSubmitted;
    agg.fenceWaits += sub.stats.fenceWaits;
    agg.descriptorSetsAllocated += sub.stats.descriptorSetsAllocated;
    agg.pipelinesCreated += sub.stats.pipelinesCreated;
    agg.pipelinesBoundCount += sub.stats.pipelinesBoundCount;
    agg.renderingSegmentsBegan += sub.stats.renderingSegmentsBegan;
    agg.attachmentClears += sub.stats.attachmentClears;
    agg.attachmentLoads += sub.stats.attachmentLoads;
    agg.descriptorWritesWhileRecording += sub.stats.descriptorWritesWhileRecording;
    agg.boundSetRewriteAttempts += sub.stats.boundSetRewriteAttempts;
    agg.uploadHighWatermarkBytes = std::max(agg.uploadHighWatermarkBytes, sub.stats.uploadHighWatermarkBytes);
    agg.uniformHighWatermarkBytes = std::max(agg.uniformHighWatermarkBytes, sub.stats.uniformHighWatermarkBytes);
    agg.staticBytesStaged += sub.stats.staticBytesStaged;
    agg.linesBytesStaged += sub.stats.linesBytesStaged;
    agg.fontsBytesStaged += sub.stats.fontsBytesStaged;
    agg.meshesBytesStaged += sub.stats.meshesBytesStaged;
    agg.spheresBytesStaged += sub.stats.spheresBytesStaged;
    agg.conesBytesStaged += sub.stats.conesBytesStaged;
    agg.ellipsoidsBytesStaged += sub.stats.ellipsoidsBytesStaged;
    agg.readbackBytesCopied += sub.stats.readbackBytesCopied;
    agg.readbackSlotsInFlight += sub.stats.readbackSlotsInFlight;
    if (sub.stats.preCpuStartSamples > 0) {
      if (!preCpuStartFirstMs.has_value() || sub.submissionId < preCpuStartFirstSubmissionId) {
        preCpuStartFirstSubmissionId = sub.submissionId;
        preCpuStartFirstMs = sub.stats.preCpuStartMs;
      }
    }
    agg.allSamples += sub.stats.allSamples;
    if (sub.stats.allSamples > 0 && sub.stats.allMaxMs > agg.allMaxMs) {
      agg.allMaxMs = sub.stats.allMaxMs;
    }
    agg.drawSecondaryCacheAttempts += sub.stats.drawSecondaryCacheAttempts;
    agg.drawSecondaryCacheKeyFound += sub.stats.drawSecondaryCacheKeyFound;
    agg.drawSecondaryCacheSignatureMismatches += sub.stats.drawSecondaryCacheSignatureMismatches;
    agg.drawSecondaryCacheSignatureMismatchMaskOr |= sub.stats.drawSecondaryCacheSignatureMismatchMaskOr;
    agg.drawSecondaryCacheHits += sub.stats.drawSecondaryCacheHits;
    agg.drawSecondaryCacheBuilds += sub.stats.drawSecondaryCacheBuilds;
    agg.drawSecondaryCacheExecutes += sub.stats.drawSecondaryCacheExecutes;

    // Vulkan CPU overhead attribution
    agg.vkBeginRenderPreambleMs += sub.stats.vkBeginRenderPreambleMs;
    agg.scriptUniformHintMs += sub.stats.scriptUniformHintMs;
    agg.scriptUniformHintBytes = std::max(agg.scriptUniformHintBytes, sub.stats.scriptUniformHintBytes);
    agg.scriptNodeCount += sub.stats.scriptNodeCount;
    agg.scriptRasterNodeCount += sub.stats.scriptRasterNodeCount;
    agg.scriptReplayNodeCount += sub.stats.scriptReplayNodeCount;
    agg.scriptCommandsNodeCount += sub.stats.scriptCommandsNodeCount;
    agg.scriptPreRecordNodeCount += sub.stats.scriptPreRecordNodeCount;
    agg.scriptBatchCount += sub.stats.scriptBatchCount;
  }

  const auto& gpuByLabelBaseline = gpuByLabelPass.empty() ? gpuByLabelAll : gpuByLabelPass;
  std::unordered_map<std::string, double> gpuByLabel = gpuByLabelBaseline;

  // Compute total GPU ms from top-level pass scopes (preferred). This avoids
  // double-counting when nested scopes are enabled (e.g. shader-stage micro
  // scopes inside a higher-level pass scope).
  double totalGpuScopedMs = 0.0;
  for (const auto& kv : gpuByLabelBaseline) {
    totalGpuScopedMs += kv.second;
  }
  const double totalGpuMs = totalGpuScopedMs;

  // Sort by contribution
  std::vector<std::pair<std::string, double>> sortedGpu(gpuByLabel.begin(), gpuByLabel.end());
  std::sort(sortedGpu.begin(), sortedGpu.end(), [](const auto& a, const auto& b) {
    return a.second > b.second;
  });

  std::vector<std::pair<std::string, double>> sortedCpu(cpuByLabel.begin(), cpuByLabel.end());
  std::sort(sortedCpu.begin(), sortedCpu.end(), [](const auto& a, const auto& b) {
    return a.second > b.second;
  });

  std::string msg = fmt::format("Frame#{} CPU {:.3f} ms, GPU {:.3f} ms", token, totalCpuMs, totalGpuMs);
  if (preCpuStartFirstMs.has_value() && *preCpuStartFirstMs >= 0.0) {
    msg += fmt::format(" | pre_cpu {:.3f} ms", *preCpuStartFirstMs);
  }
  if (agg.allSamples > 0 && agg.allMaxMs >= 0.0) {
    msg += fmt::format(" | all {:.3f} ms", agg.allMaxMs);
  }
  for (const auto& [label, ms] : sortedGpu) {
    double pct = (totalGpuMs > 0.0) ? (ms * 100.0 / totalGpuMs) : 0.0;
    msg += fmt::format(" | {} {:.3f} ms ({:.0f}%)", label, ms, pct);
  }

  // Rolling totals and jank detection
  auto pushHist = [](std::vector<double>& v, double x) {
    if (v.size() >= kHistory) {
      v.erase(v.begin());
    }
    v.push_back(x);
  };
  pushHist(m_totalGpuHistory, totalGpuMs);
  pushHist(m_totalCpuHistory, totalCpuMs);

  auto percentile = [](std::vector<double> v, double p) -> double {
    if (v.empty()) {
      return 0.0;
    }
    std::sort(v.begin(), v.end());
    double idx = p * (v.size() - 1);
    size_t lo = static_cast<size_t>(std::floor(idx));
    size_t hi = static_cast<size_t>(std::ceil(idx));
    if (hi == lo) {
      return v[lo];
    }
    double f = idx - lo;
    return v[lo] * (1.0 - f) + v[hi] * f;
  };

  double p95Gpu = percentile(m_totalGpuHistory, 0.95);
  double p95Cpu = percentile(m_totalCpuHistory, 0.95);
  bool jankGpu = (m_totalGpuHistory.size() >= 20) && (totalGpuMs > p95Gpu * 1.5);
  bool jankCpu = (m_totalCpuHistory.size() >= 20) && (totalCpuMs > p95Cpu * 1.5);
  if (p95Gpu > 0.0 || p95Cpu > 0.0) {
    msg += fmt::format(" [p95 gpu={:.3f} ms cpu={:.3f} ms]", p95Gpu, p95Cpu);
  }
  if (jankGpu || jankCpu) {
    msg += " JANK";
  }

  // One-line frame summary: include concise stats instead of a second line
  std::string stats =
    fmt::format(" | stats: submissions={} waits={} draws={} upload_hi={}B ubo_hi={}B static_staged={}B rb={}B",
                td.submissions.size(),
                agg.fenceWaits,
                agg.drawsSubmitted,
                agg.uploadHighWatermarkBytes,
                agg.uniformHighWatermarkBytes,
                agg.staticBytesStaged,
                agg.readbackBytesCopied);
  stats += fmt::format(
    " dsets={} pipes+={} bound={} segs={} clr={} ld={} dwr={} rew={} sec2=a{} f{} m{} h{} b{} e{} mask=0x{:x}",
    agg.descriptorSetsAllocated,
    agg.pipelinesCreated,
    agg.pipelinesBoundCount,
    agg.renderingSegmentsBegan,
    agg.attachmentClears,
    agg.attachmentLoads,
    agg.descriptorWritesWhileRecording,
    agg.boundSetRewriteAttempts,
    agg.drawSecondaryCacheAttempts,
    agg.drawSecondaryCacheKeyFound,
    agg.drawSecondaryCacheSignatureMismatches,
    agg.drawSecondaryCacheHits,
    agg.drawSecondaryCacheBuilds,
    agg.drawSecondaryCacheExecutes,
    agg.drawSecondaryCacheSignatureMismatchMaskOr);
  // Script + backend preamble attribution (pre_cpu breakdown support)
  if (agg.scriptNodeCount > 0 || agg.scriptUniformHintMs > 0.0 || agg.vkBeginRenderPreambleMs > 0.0) {
    stats += fmt::format(" pre_vk={:.3f}ms hint={:.3f}ms hintB={}B script:n{} r{} p{} c{} pre{} b{}",
                         agg.vkBeginRenderPreambleMs,
                         agg.scriptUniformHintMs,
                         agg.scriptUniformHintBytes,
                         agg.scriptNodeCount,
                         agg.scriptRasterNodeCount,
                         agg.scriptReplayNodeCount,
                         agg.scriptCommandsNodeCount,
                         agg.scriptPreRecordNodeCount,
                         agg.scriptBatchCount);
  }
  const auto& immediate = td.immediate;
  if (immediate.submissions > 0) {
    stats += fmt::format(" | immediate: submissions={} waits={} total_ms={:.3f} wait_ms={:.3f} "
                         "texture_uploads={} regions={} bytes={} host_restores={}",
                         immediate.submissions,
                         immediate.submissions,
                         immediate.totalMs,
                         immediate.waitMs,
                         immediate.uploads,
                         immediate.uploadRegions,
                         immediate.uploadBytes,
                         immediate.hostRestores);
  }
  LOG(INFO) << (msg + stats);

  if (!sortedCpu.empty()) {
    std::string cpuMsg = fmt::format("Frame#{} CPU scopes", token);
    for (const auto& [label, ms] : sortedCpu) {
      cpuMsg += fmt::format(" | {} {:.3f} ms", label, ms);
    }
    LOG(INFO) << cpuMsg;
  }

  // Optional file outputs are process-global command-line destinations. Keep
  // independent rendering lanes from interleaving writes to the same files.
  const bool traceCalibrated = absl::GetFlag(FLAGS_atlas_perf_trace_calibrated);
  const std::optional<std::string> tracePath = absl::GetFlag(FLAGS_atlas_perf_trace);
  const std::optional<std::string> traceAppendPath = absl::GetFlag(FLAGS_atlas_perf_trace_append);
  const std::optional<std::string> perfSummary = absl::GetFlag(FLAGS_atlas_perf_summary);
  std::unique_lock<std::mutex> outputLock;
  if (tracePath.has_value() || traceAppendPath.has_value() || perfSummary.has_value()) {
    outputLock = std::unique_lock(perfOutputMutex());
  }

  // Optional: emit a Chrome trace JSON for this frame
  if (tracePath.has_value()) {
    struct Ev
    {
      std::string name;
      const char* tid; // lane name
      double tsUs; // start time in microseconds
      double durUs; // duration in microseconds
    };

    std::vector<Ev> events;
    bool calibrated = traceCalibrated;
    double minGpuTs = std::numeric_limits<double>::infinity();
    if (calibrated) {
      for (const auto& sub : td.submissions) {
        for (const auto& s : sub.gpuScopes) {
          if (s.tsUs >= 0.0) {
            minGpuTs = std::min(minGpuTs, s.tsUs);
          }
        }
      }
      if (!std::isfinite(minGpuTs)) {
        calibrated = false;
      }
    }
    double cpuTs = calibrated ? minGpuTs : 0.0;
    for (const auto& sub : td.submissions) {
      if (sub.cpuMs > 0.0) {
        events.push_back(
          Ev{fmt::format("submit.{}.encode", sub.submissionId), "Render Thread", cpuTs, sub.cpuMs * 1000.0});
        cpuTs += sub.cpuMs * 1000.0;
      }
      for (const auto& s : sub.cpuScopes) {
        if (s.ms <= 0.0) {
          continue;
        }
        events.push_back(Ev{s.label, "Render Thread", cpuTs, s.ms * 1000.0});
        cpuTs += s.ms * 1000.0;
      }
      for (const auto& s : sub.gpuScopes) {
        if (s.ms <= 0.0) {
          continue;
        }
        double ts = calibrated ? s.tsUs : 0.0;
        events.push_back(Ev{s.label, "GPU Queue", ts, s.ms * 1000.0});
      }
    }
    double minTs = std::numeric_limits<double>::infinity();
    for (const auto& e : events) {
      minTs = std::min(minTs, e.tsUs);
    }
    if (std::isfinite(minTs) && minTs != 0.0) {
      for (auto& e : events) {
        e.tsUs -= minTs;
      }
    }

    try {
      std::ofstream ofs = openOFStream(QString::fromStdString(*tracePath));
      ofs << "{\n\"traceEvents\":[\n";
      for (size_t i = 0; i < events.size(); ++i) {
        const auto& e = events[i];
        ofs << fmt::format("{{\"name\":\"{}\",\"ph\":\"X\",\"ts\":{},\"dur\":{},\"pid\":1,\"tid\":\"{}\"}}{}\n",
                           e.name,
                           static_cast<long long>(e.tsUs),
                           static_cast<long long>(e.durUs),
                           e.tid,
                           (i + 1 < events.size()) ? "," : "");
      }
      ofs << "]\n}\n";
      ofs.close();
      VLOG(1) << "Wrote Chrome trace to " << *tracePath;
    }
    catch (const std::exception& ex) {
      LOG(ERROR) << "Failed to write perf trace: " << ex.what();
    }
  }

  // Optional: append this frame's trace events to a multi-frame Chrome trace file
  if (traceAppendPath.has_value()) {
    // Build events as above
    struct Ev
    {
      std::string name;
      const char* tid;
      double tsUs;
      double durUs;
    };
    std::vector<Ev> events;
    bool calibrated2 = traceCalibrated;
    double minGpuTs2 = std::numeric_limits<double>::infinity();
    if (calibrated2) {
      for (const auto& sub : td.submissions) {
        for (const auto& s : sub.gpuScopes) {
          if (s.tsUs >= 0.0) {
            minGpuTs2 = std::min(minGpuTs2, s.tsUs);
          }
        }
      }
      if (!std::isfinite(minGpuTs2)) {
        calibrated2 = false;
      }
    }
    double cpuTs = calibrated2 ? minGpuTs2 : 0.0;
    events.push_back(Ev{fmt::format("frame#{}", token), "Render Thread", cpuTs, 0.0});
    for (const auto& sub : td.submissions) {
      if (sub.cpuMs > 0.0) {
        events.push_back(
          Ev{fmt::format("submit.{}.encode", sub.submissionId), "Render Thread", cpuTs, sub.cpuMs * 1000.0});
        cpuTs += sub.cpuMs * 1000.0;
      }
      for (const auto& s : sub.cpuScopes) {
        if (s.ms <= 0.0) {
          continue;
        }
        events.push_back(Ev{s.label, "Render Thread", cpuTs, s.ms * 1000.0});
        cpuTs += s.ms * 1000.0;
      }
      for (const auto& s : sub.gpuScopes) {
        if (s.ms <= 0.0) {
          continue;
        }
        double ts = calibrated2 ? s.tsUs : 0.0;
        events.push_back(Ev{s.label, "GPU Queue", ts, s.ms * 1000.0});
      }
    }
    double minTs2 = std::numeric_limits<double>::infinity();
    for (const auto& e : events) {
      minTs2 = std::min(minTs2, e.tsUs);
    }
    if (std::isfinite(minTs2) && minTs2 != 0.0) {
      for (auto& e : events) {
        e.tsUs -= minTs2;
      }
    }

    try {
      // Append by reopening and inserting before closing ]}
      const QString traceAppendFilename = QString::fromStdString(*traceAppendPath);
      std::string existing;
      if (QFileInfo::exists(traceAppendFilename)) {
        existing = readFileIntoString(traceAppendFilename);
      }

      std::ofstream ofs = openOFStream(traceAppendFilename);
      if (existing.empty()) {
        ofs << "{\n\"traceEvents\":[\n";
        for (size_t i = 0; i < events.size(); ++i) {
          const auto& e = events[i];
          ofs << fmt::format("{{\"name\":\"{}\",\"ph\":\"X\",\"ts\":{},\"dur\":{},\"pid\":1,\"tid\":\"{}\"}}{}\n",
                             e.name,
                             static_cast<long long>(e.tsUs),
                             static_cast<long long>(e.durUs),
                             e.tid,
                             (i + 1 < events.size()) ? "," : "");
        }
        ofs << "]\n}\n";
      } else {
        // Insert new events before the final ]}
        auto pos = existing.rfind("]");
        if (pos == std::string::npos) {
          // Fallback: rewrite entire file
          ofs << "{\n\"traceEvents\":[\n";
          // no comma before first
          for (size_t i = 0; i < events.size(); ++i) {
            const auto& e = events[i];
            ofs << fmt::format("{{\"name\":\"{}\",\"ph\":\"X\",\"ts\":{},\"dur\":{},\"pid\":1,\"tid\":\"{}\"}}{}\n",
                               e.name,
                               static_cast<long long>(e.tsUs),
                               static_cast<long long>(e.durUs),
                               e.tid,
                               (i + 1 < events.size()) ? "," : "");
          }
          ofs << "]\n}\n";
        } else {
          // Determine if there's already at least one event; check if char before ']' is not '['
          bool needComma = true;
          auto bracketPos = existing.find("[", existing.find("traceEvents"));
          if (bracketPos != std::string::npos) {
            // if nothing between [ and ], then no preceding events
            std::string between = existing.substr(bracketPos + 1, pos - bracketPos - 1);
            // trim spaces/newlines
            bool hasContent = false;
            for (char c : between) {
              if (!std::isspace(static_cast<unsigned char>(c))) {
                hasContent = true;
                break;
              }
            }
            needComma = hasContent;
          }
          // Write up to before ']' (assuming trailing "\n}\n" after ])
          ofs << existing.substr(0, pos);
          if (needComma) {
            ofs << ",\n";
          }
          for (size_t i = 0; i < events.size(); ++i) {
            const auto& e = events[i];
            ofs << fmt::format("{{\"name\":\"{}\",\"ph\":\"X\",\"ts\":{},\"dur\":{},\"pid\":1,\"tid\":\"{}\"}}{}\n",
                               e.name,
                               static_cast<long long>(e.tsUs),
                               static_cast<long long>(e.durUs),
                               e.tid,
                               (i + 1 < events.size()) ? "," : "");
          }
          // Add rest of file from ']' onwards
          ofs << existing.substr(pos);
        }
      }
      ofs.close();
      VLOG(1) << "Appended Chrome trace events to " << *traceAppendPath;
    }
    catch (const std::exception& ex) {
      LOG(ERROR) << "Failed to append perf trace: " << ex.what();
    }
  }

  // Optional: per-frame summary export (CSV/JSON)
  if (perfSummary.has_value()) {
    try {
      // parse format:path
      const auto sep = perfSummary->find(":");
      if (sep == std::string::npos) {
        throw ZException("atlas_perf_summary must be 'csv:path' or 'json:path'");
      }
      const std::string fmtKind = perfSummary->substr(0, sep);
      const std::string outPath = perfSummary->substr(sep + 1);
      const QString outFilename = QString::fromStdString(outPath);
      if (fmtKind == "csv") {
        // Append CSV with header if file new. Top5 labels for stable columns.
        const bool exists = QFileInfo::exists(outFilename);
        std::ofstream ofs = openOFStream(outFilename, std::ios::binary | std::ios::app);
        if (!exists) {
          ofs
            << "frame,cpu_ms,gpu_ms,top1_label,top1_ms,top1_pct,top2_label,top2_ms,top2_pct,top3_label,top3_ms,top3_pct,top4_label,top4_ms,top4_pct,top5_label,top5_ms,top5_pct,upload_hi,static_staged,readback,all_ms,all_samples,dsets,pipes_created,pipes_bound,segs,clears,loads,dwr,rew,submissions,fence_waits\n";
        }
        auto getTop = [&](size_t i) {
          if (i < sortedGpu.size()) {
            return sortedGpu[i];
          }
          return std::pair<std::string, double>{"", 0.0};
        };
        auto t1 = getTop(0), t2 = getTop(1), t3 = getTop(2), t4 = getTop(3), t5 = getTop(4);
        auto pct = [&](double ms) {
          return (totalGpuMs > 0.0) ? (ms * 100.0 / totalGpuMs) : 0.0;
        };
        ofs << fmt::format(
          "{}, {:.3f}, {:.3f}, {}, {:.3f}, {:.0f}, {}, {:.3f}, {:.0f}, {}, {:.3f}, {:.0f}, {}, {:.3f}, {:.0f}, {}, {:.3f}, {:.0f}, {}, {}, {}, {:.3f}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}\n",
          token,
          totalCpuMs,
          totalGpuMs,
          t1.first,
          t1.second,
          pct(t1.second),
          t2.first,
          t2.second,
          pct(t2.second),
          t3.first,
          t3.second,
          pct(t3.second),
          t4.first,
          t4.second,
          pct(t4.second),
          t5.first,
          t5.second,
          pct(t5.second),
          agg.uploadHighWatermarkBytes,
          agg.staticBytesStaged,
          agg.readbackBytesCopied,
          agg.allMaxMs,
          agg.allSamples,
          agg.descriptorSetsAllocated,
          agg.pipelinesCreated,
          agg.pipelinesBoundCount,
          agg.renderingSegmentsBegan,
          agg.attachmentClears,
          agg.attachmentLoads,
          agg.descriptorWritesWhileRecording,
          agg.boundSetRewriteAttempts,
          td.submissions.size(),
          agg.fenceWaits);
        ofs.close();
      } else if (fmtKind == "json") {
        json::object jo;
        jo["schema"] = kPerfFrameSchema;
        jo["schema_version"] = kPerfFrameSchemaVersion;
        jo["frame"] = token;
        jo["cpu_ms"] = totalCpuMs;
        jo["gpu_ms"] = totalGpuMs;
        jo["gpu_scoped_ms"] = totalGpuScopedMs;
        json::array tops;
        for (const auto& [label, ms] : sortedGpu) {
          json::object t;
          t["label"] = label;
          t["ms"] = ms;
          t["pct"] = (totalGpuMs > 0.0) ? (ms * 100.0 / totalGpuMs) : 0.0;
          tops.push_back(std::move(t));
        }
        jo["top"] = std::move(tops);
        json::object st;
        st["upload_hi"] = agg.uploadHighWatermarkBytes;
        st["static_staged"] = agg.staticBytesStaged;
        st["lines_staged"] = agg.linesBytesStaged;
        st["fonts_staged"] = agg.fontsBytesStaged;
        st["meshes_staged"] = agg.meshesBytesStaged;
        st["spheres_staged"] = agg.spheresBytesStaged;
        st["cones_staged"] = agg.conesBytesStaged;
        st["ellipsoids_staged"] = agg.ellipsoidsBytesStaged;
        st["readback"] = agg.readbackBytesCopied;
        st["submissions"] = td.submissions.size();
        st["fence_waits"] = agg.fenceWaits;
        st["all_ms"] = agg.allMaxMs;
        st["all_samples"] = agg.allSamples;
        st["descriptor_sets"] = agg.descriptorSetsAllocated;
        st["pipelines_created"] = agg.pipelinesCreated;
        st["pipelines_bound"] = agg.pipelinesBoundCount;
        st["segments"] = agg.renderingSegmentsBegan;
        st["clears"] = agg.attachmentClears;
        st["loads"] = agg.attachmentLoads;
        st["descriptor_writes_recording"] = agg.descriptorWritesWhileRecording;
        st["bound_set_rewrites"] = agg.boundSetRewriteAttempts;
        jo["stats"] = std::move(st);
        // Append NDJSON: one JSON object per line
        std::ofstream ofs = openOFStream(outFilename, std::ios::binary | std::ios::app);
        ofs << jsonToString(jo) << "\n";
        ofs.close();
      } else {
        throw ZException("atlas_perf_summary format must be 'csv' or 'json'");
      }
    }
    catch (const std::exception& ex) {
      LOG(ERROR) << "Failed to write perf summary: " << ex.what();
    }
  }
}

} // namespace nim
