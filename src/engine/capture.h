#pragma once

/// @file capture.h
/// @brief Realtime-safe punch in/out capture sink.

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "rt/seqlock_cell.h"

namespace sonare::engine {

struct CaptureSegment {
  float* const* channels = nullptr;
  int num_channels = 0;
  int64_t capacity_frames = 0;
};

/// @brief Single-writer / single-reader punch in/out capture sink.
///
/// Threading contract:
///  - @ref prepare, @ref arm, @ref set_punch and @ref reset are CONTROL-thread
///    setters. They mutate the published control state (capture segment, armed
///    flag, punch window) and are NOT real-time safe — call them from the
///    control thread only.
///  - @ref process runs on the AUDIO thread. @ref captured_frames may be
///    polled by the control thread; observing N frames synchronizes with the
///    audio-thread writes to the published prefix [0, N).
///  - The published control state is handed across the thread boundary through a
///    seqlock (@ref rt::SeqlockCell), so any reader observes a consistent
///    whole-snapshot (no torn reads, no data race) even while the control thread
///    is mid-update: a setter republishes the whole snapshot guarded by an
///    even/odd counter, and a reader that observes an in-progress write retries.
///    The setter is the single seqlock writer (control thread).
///  - @ref process reads through the seqlock's non-spinning reader handle so the
///    audio callback never waits for a preempted control-thread store. Accessor
///    getters use the spinning @c load() path and are control-thread helpers.
///
/// @ref prepare and @ref reset start a new take by bumping a generation in the
/// published snapshot; the audio thread, the counter's only writer, zeroes it
/// when it first sees the new generation, and @ref captured_frames reports 0
/// until then. A replaced buffer must stay valid until the next @ref process
/// call returns, since a block already in flight finishes on its snapshot.
class CaptureSink {
 public:
  void prepare(CaptureSegment segment) noexcept;
  void arm(bool armed) noexcept;
  void set_punch(int64_t start_sample, int64_t end_sample, bool enabled) noexcept;
  void reset() noexcept;

  void process(const float* const* input, int num_channels, int num_frames,
               int64_t timeline_sample) noexcept;

  /// CONTROL thread: frames written into the current segment.
  int64_t captured_frames() const noexcept {
    if (counter_generation_.load(std::memory_order_acquire) != control_state_.generation) return 0;
    return captured_frames_.load(std::memory_order_acquire);
  }
  uint64_t dropped_frames() const noexcept {
    return dropped_frames_.load(std::memory_order_relaxed);
  }
  bool armed() const noexcept { return snapshot().armed; }
  bool punch_enabled() const noexcept { return snapshot().punch_enabled; }
  int64_t punch_start_sample() const noexcept { return snapshot().punch_start_sample; }
  int64_t punch_end_sample() const noexcept { return snapshot().punch_end_sample; }

  /// AUDIO thread: whole arm/punch state read through the non-spinning seqlock
  /// path. RT-safe (no spin, no alloc). Prefer this on the audio thread over the
  /// individual armed()/punch_*() getters above, which spin (@c load()) and are
  /// control-thread helpers.
  struct PunchState {
    bool armed = false;
    bool punch_enabled = false;
    int64_t punch_start_sample = 0;
    int64_t punch_end_sample = 0;
  };
  PunchState punch_state_rt() const noexcept {
    const Control c = snapshot_rt();
    return {c.armed, c.punch_enabled, c.punch_start_sample, c.punch_end_sample};
  }

 private:
  friend struct CaptureLossTestAccess;

  // Trivially-copyable snapshot of the control-thread state, published across
  // the thread boundary via a seqlock. Kept POD so SeqlockCell can hand it to a
  // reader without a lock or allocation. Setters republish the whole snapshot so
  // a partial (torn) update is never visible.
  struct Control {
    CaptureSegment segment{};
    bool armed = false;
    bool punch_enabled = false;
    int64_t punch_start_sample = 0;
    int64_t punch_end_sample = 0;
    uint32_t generation = 0;
  };

  Control snapshot() const noexcept { return control_.load(); }
  Control snapshot_rt() const noexcept { return control_reader_.try_load(); }

  // Control-thread shadow of the published state. The setters mutate this then
  // republish the whole snapshot so partial updates are never visible.
  Control control_state_{};
  rt::SeqlockCell<Control> control_{};
  // The one audio-thread reader of the cell above (process, via
  // punch_state_rt). Mutable because those reads run from const members and the
  // handle owns the stale-value cache the non-spinning path falls back on.
  mutable rt::SeqlockCell<Control>::Reader control_reader_ = control_.reader();

  // Written only by the audio thread; counter_generation_ names the take it counts.
  std::atomic<int64_t> captured_frames_{0};
  std::atomic<uint32_t> counter_generation_{0};
  // The audio thread publishes discarded frames for control-thread readers.
  static_assert(std::atomic<uint64_t>::is_always_lock_free);
  std::atomic<uint64_t> dropped_frames_{0};
};

}  // namespace sonare::engine
