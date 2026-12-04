#include "engine/capture.h"

#include <array>
#include <atomic>
#include <catch2/catch_test_macros.hpp>
#include <limits>
#include <thread>
#include <vector>

namespace sonare::engine {

struct CaptureLossTestAccess {
  static void seed(CaptureSink& owner, uint64_t count) {
    owner.dropped_frames_.store(count, std::memory_order_relaxed);
  }
};

}  // namespace sonare::engine

TEST_CASE("CaptureSink captures only armed punch range with sample accuracy", "[engine][capture]") {
  std::array<float, 8> in_l{0.0f, 1.0f, 2.0f, 3.0f, 4.0f, 5.0f, 6.0f, 7.0f};
  std::array<float, 8> in_r{10.0f, 11.0f, 12.0f, 13.0f, 14.0f, 15.0f, 16.0f, 17.0f};
  const float* input[] = {in_l.data(), in_r.data()};

  std::array<float, 4> cap_l{};
  std::array<float, 4> cap_r{};
  float* capture[] = {cap_l.data(), cap_r.data()};

  sonare::engine::CaptureSink sink;
  sink.prepare({capture, 2, 4});
  sink.set_punch(102, 106, true);
  sink.arm(true);
  sink.process(input, 2, 8, 100);

  REQUIRE(sink.captured_frames() == 4);
  REQUIRE(cap_l[0] == 2.0f);
  REQUIRE(cap_l[3] == 5.0f);
  REQUIRE(cap_r[0] == 12.0f);
  REQUIRE(cap_r[3] == 15.0f);
  REQUIRE(sink.dropped_frames() == 0);
}

TEST_CASE("CaptureSink records overflow without writing beyond capacity",
          "[engine][capture][loss-tally]") {
  std::array<float, 4> input_data{1.0f, 2.0f, 3.0f, 4.0f};
  const float* input[] = {input_data.data(), input_data.data()};
  std::array<float, 2> capture_left{};
  std::array<float, 2> capture_right{};
  float* capture[] = {capture_left.data(), capture_right.data()};

  sonare::engine::CaptureSink sink;
  sink.prepare({capture, 2, 2});
  sink.arm(true);
  constexpr uint64_t kInitialDrops = std::numeric_limits<uint32_t>::max();
  sonare::engine::CaptureLossTestAccess::seed(sink, kInitialDrops);
  REQUIRE(sink.dropped_frames() == kInitialDrops);
  sink.process(input, 2, 4, 0);

  REQUIRE(sink.captured_frames() == 2);
  REQUIRE(sink.dropped_frames() == kInitialDrops + 2);
  sink.process(input, 2, 4, 4);
  REQUIRE(sink.captured_frames() == 2);
  REQUIRE(sink.dropped_frames() == kInitialDrops + 6);
  REQUIRE(capture_left[0] == 1.0f);
  REQUIRE(capture_left[1] == 2.0f);
  REQUIRE(capture_right == capture_left);

  sink.arm(false);
  sink.reset();
  sink.arm(true);
  REQUIRE(sink.captured_frames() == 0);
  REQUIRE(sink.dropped_frames() == 0);
  sink.process(input, 2, 4, 8);
  REQUIRE(sink.dropped_frames() == 2);
}

TEST_CASE("CaptureSink stops recording when disarmed mid-region", "[engine][capture]") {
  std::array<float, 8> in_l{0.0f, 1.0f, 2.0f, 3.0f, 4.0f, 5.0f, 6.0f, 7.0f};
  const float* input[] = {in_l.data()};

  std::array<float, 8> cap_l{};
  cap_l.fill(-1.0f);
  float* capture[] = {cap_l.data()};

  sonare::engine::CaptureSink sink;
  sink.prepare({capture, 1, 8});
  sink.arm(true);

  // First sub-block: capture frames 0..3 (timeline 0..3).
  sink.process(input, 1, 4, 0);
  REQUIRE(sink.captured_frames() == 4);

  // Disarm between sub-blocks (control-thread action), then process the rest of
  // the region. Nothing further should be captured.
  sink.arm(false);
  sink.process(input + 0, 1, 4, 4);

  REQUIRE_FALSE(sink.armed());
  REQUIRE(sink.captured_frames() == 4);
  REQUIRE(cap_l[0] == 0.0f);
  REQUIRE(cap_l[3] == 3.0f);
  // The slot after the disarm point was never written.
  REQUIRE(cap_l[4] == -1.0f);
  REQUIRE(sink.dropped_frames() == 0);
}

TEST_CASE("CaptureSink publishes each control-thread setter to readers", "[engine][capture]") {
  std::array<float, 8> cap_l{};
  float* capture[] = {cap_l.data()};

  sonare::engine::CaptureSink sink;

  // Defaults before any setter: disarmed, no punch.
  REQUIRE_FALSE(sink.armed());
  REQUIRE_FALSE(sink.punch_enabled());

  sink.prepare({capture, 1, 8});
  sink.arm(true);
  REQUIRE(sink.armed());

  // A coherent punch window must be readable in full after a single setter call
  // (whole-snapshot publish: enabled implies both endpoints are visible).
  sink.set_punch(120, 140, true);
  REQUIRE(sink.punch_enabled());
  REQUIRE(sink.punch_start_sample() == 120);
  REQUIRE(sink.punch_end_sample() == 140);

  // Re-publishing the same fields through a different setter must not disturb the
  // previously published punch window.
  sink.arm(false);
  REQUIRE_FALSE(sink.armed());
  REQUIRE(sink.punch_enabled());
  REQUIRE(sink.punch_start_sample() == 120);
  REQUIRE(sink.punch_end_sample() == 140);

  // Disabling punch with an empty range is normalized to disabled.
  sink.set_punch(200, 200, true);
  REQUIRE_FALSE(sink.punch_enabled());
}

TEST_CASE("CaptureSink hands a coherent snapshot across control/audio threads",
          "[engine][capture]") {
  // The control thread continuously re-publishes the capture control state while
  // the audio thread reads snapshots and processes. The published values must
  // always be observed in-range (no torn 64-bit endpoint, no garbage), and the
  // run must complete without a crash. ThreadSanitizer (if enabled) additionally
  // flags any data race between the writer's store() and the readers' load().
  //
  // Each public accessor is its own seqlock read, so start/end may legitimately
  // come from adjacent generations; we therefore assert each field independently
  // lies within the range the writer ever published rather than a cross-field
  // relation. A torn 64-bit read would surface as an out-of-range value.
  std::array<float, 64> in_l{};
  for (size_t i = 0; i < in_l.size(); ++i) in_l[i] = static_cast<float>(i);
  const float* input[] = {in_l.data()};

  std::array<float, 4096> cap_l{};
  float* capture[] = {cap_l.data()};

  sonare::engine::CaptureSink sink;
  sink.prepare({capture, 1, static_cast<int64_t>(cap_l.size())});

  std::atomic<bool> stop{false};
  std::atomic<bool> torn{false};
  constexpr int kIterations = 20000;
  constexpr int64_t kMinStart = 100;
  constexpr int64_t kMaxStart = 100 + 499;  // i % 500 ranges over [0, 499]

  // Prime an in-range window so the reader never observes the pre-publish zeros.
  sink.set_punch(kMinStart, kMinStart + 20, true);

  std::thread control([&] {
    for (int i = 0; i < kIterations && !stop.load(); ++i) {
      const int64_t start = kMinStart + (i % 500);
      sink.arm((i & 1) != 0);
      sink.set_punch(start, start + 20, (i & 2) != 0);
    }
    stop.store(true);
  });

  std::thread audio([&] {
    while (!stop.load()) {
      const int64_t s = sink.punch_start_sample();
      const int64_t e = sink.punch_end_sample();
      // A torn 64-bit read or a data race would surface as an out-of-range value.
      if (s < kMinStart || s > kMaxStart) torn.store(true);
      if (e < kMinStart + 20 || e > kMaxStart + 20) torn.store(true);
      sink.process(input, 1, static_cast<int>(in_l.size()), 0);
    }
  });

  control.join();
  audio.join();

  REQUIRE_FALSE(torn.load());
}

TEST_CASE("CaptureSink publishes captured samples before captured_frames", "[engine][capture]") {
  constexpr size_t kFrames = 1024;
  std::array<float, kFrames> input_data{};
  std::array<float, kFrames> capture_data{};
  for (size_t i = 0; i < kFrames; ++i) {
    input_data[i] = static_cast<float>(i + 1);
  }
  float* capture[] = {capture_data.data()};

  sonare::engine::CaptureSink sink;
  sink.prepare({capture, 1, static_cast<int64_t>(capture_data.size())});
  sink.arm(true);

  std::atomic<bool> done{false};
  std::atomic<bool> stale_prefix{false};

  std::thread audio([&] {
    for (size_t i = 0; i < kFrames; ++i) {
      const float* input[] = {&input_data[i]};
      sink.process(input, 1, 1, static_cast<int64_t>(i));
    }
    done.store(true, std::memory_order_release);
  });

  std::thread control([&] {
    int64_t checked = 0;
    while (!done.load(std::memory_order_acquire) || checked < sink.captured_frames()) {
      const int64_t published = sink.captured_frames();
      while (checked < published) {
        const float expected = static_cast<float>(checked + 1);
        if (capture_data[static_cast<size_t>(checked)] != expected) {
          stale_prefix.store(true, std::memory_order_relaxed);
          return;
        }
        ++checked;
      }
    }
  });

  audio.join();
  control.join();

  REQUIRE(sink.captured_frames() == static_cast<int64_t>(kFrames));
  REQUIRE_FALSE(stale_prefix.load(std::memory_order_relaxed));
}

TEST_CASE("CaptureSink starts a swapped buffer at index 0 while armed", "[engine][capture]") {
  std::array<float, 4> in{1.0f, 2.0f, 3.0f, 4.0f};
  const float* input[] = {in.data()};
  std::array<float, 8> first{};
  std::array<float, 8> second{};
  float* first_channels[] = {first.data()};
  float* second_channels[] = {second.data()};

  sonare::engine::CaptureSink sink;
  sink.prepare({first_channels, 1, 8});
  sink.arm(true);
  sink.process(input, 1, 3, 0);
  REQUIRE(sink.captured_frames() == 3);

  sink.prepare({second_channels, 1, 8});
  // Counted against the new take before the audio thread has seen it.
  REQUIRE(sink.captured_frames() == 0);
  sink.process(input, 1, 2, 3);
  REQUIRE(sink.captured_frames() == 2);
  REQUIRE(second[0] == 1.0f);
  REQUIRE(second[1] == 2.0f);
  REQUIRE(second[2] == 0.0f);
  REQUIRE(first[3] == 0.0f);
}

TEST_CASE("CaptureSink buffer swaps racing the audio thread never offset the new take",
          "[engine][capture]") {
  constexpr int kBlock = 16;
  constexpr int kCapacity = 4096;
  constexpr int kSwaps = 400;
  std::array<float, kBlock> block{};
  block.fill(1.0f);
  const float* input[] = {block.data()};
  std::vector<std::vector<float>> buffers(kSwaps, std::vector<float>(kCapacity, 0.0f));

  sonare::engine::CaptureSink sink;
  std::vector<std::array<float*, 1>> channel_sets(kSwaps);
  for (int i = 0; i < kSwaps; ++i) channel_sets[i][0] = buffers[i].data();
  sink.prepare({channel_sets[0].data(), 1, kCapacity});
  sink.arm(true);

  std::atomic<bool> stop{false};
  std::thread audio([&] {
    int64_t position = 0;
    while (!stop.load(std::memory_order_acquire)) {
      sink.process(input, 1, kBlock, position);
      position += kBlock;
    }
  });
  bool offset_take = false;
  for (int i = 1; i < kSwaps && !offset_take; ++i) {
    sink.prepare({channel_sets[i].data(), 1, kCapacity});
    // Wait until the audio thread has written into the new take.
    while (sink.captured_frames() == 0) std::this_thread::yield();
    const int64_t frames = sink.captured_frames();
    // Every counted frame is a written frame, starting at index 0.
    for (int64_t f = 0; f < frames; ++f) {
      if (buffers[i][static_cast<size_t>(f)] != 1.0f) offset_take = true;
    }
  }
  stop.store(true, std::memory_order_release);
  audio.join();
  REQUIRE_FALSE(offset_take);
}
