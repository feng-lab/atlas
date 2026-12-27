#pragma once

#include "zvulkan.h"
#include <chrono>
#include <exception>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace nim {

class ZVulkanDevice;

/**
 * Lightweight executor that manages a ring of command buffers, fences, and semaphores
 * for per-frame submissions (resource uploads, layout transitions, etc.). The executor
 * keeps a small pool of frames in flight and waits on their fences instead of forcing
 * device-wide idle synchronisation.
 */
class ZVulkanFrameExecutor
{
  struct Frame;

public:
  class ActiveFrame
  {
  public:
    ActiveFrame() = default;
    ActiveFrame(const ActiveFrame&) = delete;
    ActiveFrame& operator=(const ActiveFrame&) = delete;
    ActiveFrame(ActiveFrame&& other) noexcept;
    ActiveFrame& operator=(ActiveFrame&& other) noexcept;
    ~ActiveFrame();

    [[nodiscard]] bool valid() const;

    explicit operator bool() const
    {
      return valid();
    }

    [[nodiscard]] vk::raii::CommandBuffer& commandBuffer() const;
    [[nodiscard]] vk::raii::Fence& fence() const;
    [[nodiscard]] vk::raii::Semaphore& acquireSemaphore() const;
    [[nodiscard]] vk::raii::Semaphore& releaseSemaphore() const;
    [[nodiscard]] void* key() const;
    [[nodiscard]] uint32_t slotIndex() const;
    [[nodiscard]] uint64_t acquisitionSerial() const;
    [[nodiscard]] bool waitedForReuse() const;

  private:
    friend class ZVulkanFrameExecutor;
    ActiveFrame(Frame* frame, ZVulkanFrameExecutor* executor);
    void release() noexcept;

    Frame* m_frame = nullptr;
    ZVulkanFrameExecutor* m_executor = nullptr;
    uint64_t m_acquisitionSerial = 0u;
  };

  explicit ZVulkanFrameExecutor(ZVulkanDevice& device, uint32_t maxFramesInFlight);
  ~ZVulkanFrameExecutor();

  ZVulkanFrameExecutor(const ZVulkanFrameExecutor&) = delete;
  ZVulkanFrameExecutor& operator=(const ZVulkanFrameExecutor&) = delete;

  [[nodiscard]] uint32_t maxFramesInFlight() const
  {
    return m_maxFramesInFlight;
  }

  ActiveFrame beginFrame();
  [[nodiscard]] bool owns(const ActiveFrame& frame) const;
  // Descriptor writes are safe only for the current slot acquisition and
  // before its command buffer is first exposed for recording. This excludes
  // submitted frames, completed-but-not-reacquired frames, and stale handles
  // whose slot has since been reused.
  [[nodiscard]] bool isPreRecordSafePoint(const ActiveFrame& frame) const;
  // True when no current acquisition has exposed a command buffer that could
  // still be submitted. Call after waitForAllInFlight() before mutating shared
  // descriptor state across every frame slot.
  [[nodiscard]] bool allFrameSlotsDescriptorMutationSafe() const;
  // Queue ownership has already transferred when this is called; therefore
  // this commit performs only validated scalar state changes.
  void markSubmitted(ActiveFrame& frame) noexcept;
  // Schedule a callback to run once the frame's submission fence signals.
  // Callbacks are executed on the caller thread when the executor observes
  // fence completion (waitForCompletion, acquireFrame reuse, or waitForAllInFlight).
  // Releasing a definitely-unsubmitted acquisition discards these callbacks
  // because no submission fence can complete.
  void scheduleAfterCompletion(ActiveFrame& frame, std::function<void()> fn);
  // Wait only for a signal or the next poll deadline. Leave the slot in flight
  // so pollCompletions() still delivers its callbacks and key exactly once.
  void waitForFenceOrTimeout(const ActiveFrame& frame, std::chrono::nanoseconds timeout);
  // One bounded wait across all submitted slots. The caller must have work
  // in flight and poll again to retire it, even when a fence wakes the wait.
  void waitForAnyFenceOrTimeout(std::chrono::nanoseconds timeout);
  void waitForCompletion(ActiveFrame& frame);
  // Wait for all in-flight frames managed by this executor. This is intended
  // for teardown paths that need to guarantee GPU-idle with respect to all
  // per-frame submissions before releasing resources.
  void waitForAllInFlight();
  // Query whether any frames are currently marked in flight. This reflects
  // whether the executor believes there are outstanding GPU submissions.
  [[nodiscard]] bool hasInFlightFrames();
  [[nodiscard]] uint32_t inFlightCount();

  // At most one submission can be pending. Callers keep resources alive
  // until wait(), the next submit(), or scope exit, including cancellation.
  class ImmediateSubmission
  {
  public:
    explicit ImmediateSubmission(ZVulkanFrameExecutor& executor);
    ImmediateSubmission(const ImmediateSubmission&) = delete;
    ImmediateSubmission& operator=(const ImmediateSubmission&) = delete;
    ~ImmediateSubmission();

    void submit(const std::function<void(vk::raii::CommandBuffer&)>& record, std::string_view debugLabel);
    void wait() noexcept;

  private:
    ZVulkanFrameExecutor& m_executor;
    ZVulkanDevice& m_device;
    vk::raii::CommandBuffer m_commandBuffer{nullptr};
    vk::raii::Fence m_fence{nullptr};
    std::string m_label;
    double m_submitMs = 0.;
    bool m_logTiming = false;
  };

  void executeImmediate(const std::function<void(vk::raii::CommandBuffer&)>& record, std::string_view debugLabel = {});

  // Poll in-flight fences without blocking and run completion callbacks for any
  // frame that has already finished. Intended to reduce latency for CPU-side
  // releases (residency unpins, retained UBO lifetimes, etc.).
  // If completedKeys is non-null, appends the ActiveFrame::key() values for any
  // frames whose fences were observed complete during this poll (after running
  // their completion callbacks).
  void pollCompletions(std::vector<void*>* completedKeys = nullptr);

private:
  struct Frame
  {
    enum class Phase : uint8_t
    {
      FenceSafe,
      Acquired,
      Recording,
      Submitted,
    };

    vk::raii::CommandBuffer commandBuffer{nullptr};
    vk::raii::Fence fence{nullptr};
    vk::raii::Semaphore acquireSemaphore{nullptr};
    vk::raii::Semaphore releaseSemaphore{nullptr};
    uint32_t slotIndex = 0u;
    uint64_t acquisitionSerial = 0u;
    bool inFlight = false;
    bool waitedForReuse = false;
    Phase phase = Phase::FenceSafe;
    std::vector<std::function<void()>> completionCallbacks;
  };

  Frame& acquireFrame();
  void releaseFrameLease(ActiveFrame& frame) noexcept;
  [[nodiscard]] bool observeFenceCompletion(Frame& frame, uint64_t timeoutNs);
  [[nodiscard]] std::exception_ptr runCompletionCallbacks(Frame& frame) noexcept;
  void discardCompletionCallbacks(Frame& frame) noexcept;
  void ensureFrames();
  void createFrames();
  void checkOwnerThread(std::string_view operation) const;

  ZVulkanDevice& m_device;
  const uint32_t m_maxFramesInFlight;
  std::vector<Frame> m_frames;
  std::vector<vk::Fence> m_waitFencesScratch;
  size_t m_cursor = 0;
  uint64_t m_nextAcquisitionSerial = 1u;
  uint32_t m_activeLeaseCount = 0u;
};

} // namespace nim
