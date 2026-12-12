#include "transport/transport.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <cmath>
#include <cstdint>
#include <limits>
#include <string>
#include <vector>

#include "transport/musical_time.h"
#include "transport/tempo_map.h"
#include "util/exception.h"

using Catch::Matchers::WithinAbs;

TEST_CASE("TempoMap::ppq_to_sample guards non-finite input", "[transport]") {
  sonare::transport::TempoMap map;
  map.prepare(48000.0);
  map.set_segments({{0.0, 120.0, 0.0}});
  const double inf = std::numeric_limits<double>::infinity();
  const double nan = std::numeric_limits<double>::quiet_NaN();
  // Non-finite input must not reach llround (UB); it returns 0 instead.
  REQUIRE(map.ppq_to_sample(nan) == 0);
  REQUIRE(map.ppq_to_sample(-inf) == 0);
  REQUIRE(map.ppq_to_sample(inf) == 0);
  // A finite value still converts normally.
  REQUIRE(map.ppq_to_sample(1.0) == 24000);
}

TEST_CASE("TempoMap::ppq_to_sample saturates before the int64 rounding boundary",
          "[transport][validation]") {
  sonare::transport::TempoMap map;
  // At 60 BPM and a 1 Hz sample rate, one PPQ is exactly one sample. 2^63 is
  // exactly representable as double whereas INT64_MAX is not.
  map.prepare(1.0);
  map.set_segments({{0.0, 60.0, 0.0}});
  const double two_to_63 = std::ldexp(1.0, 63);
  const double below = std::nextafter(two_to_63, 0.0);

  REQUIRE(map.ppq_to_sample(two_to_63) == std::numeric_limits<int64_t>::max());
  REQUIRE(map.ppq_to_sample(std::nextafter(two_to_63, std::numeric_limits<double>::infinity())) ==
          std::numeric_limits<int64_t>::max());
  REQUIRE(map.ppq_to_sample(1.0e300) == std::numeric_limits<int64_t>::max());
  REQUIRE(map.ppq_to_sample(below) == static_cast<int64_t>(below));
}

TEST_CASE("Transport::set_loop rejects non-finite bounds", "[transport]") {
  sonare::transport::TempoMap map;
  map.prepare(48000.0);
  sonare::transport::Transport transport;
  transport.prepare(48000.0, &map);

  const double nan = std::numeric_limits<double>::quiet_NaN();
  transport.set_loop(2.0, nan, true);
  auto state = transport.snapshot();
  REQUIRE_FALSE(state.looping);

  // A valid loop still engages.
  transport.set_loop(2.0, 4.0, true);
  state = transport.snapshot();
  REQUIRE(state.looping);
}

TEST_CASE("TempoMap converts samples and PPQ across tempo segments", "[transport]") {
  sonare::transport::TempoMap map;
  map.prepare(48000.0);
  map.set_segments({{0.0, 120.0, 0.0}, {4.0, 60.0, 0.0}});

  REQUIRE(map.ppq_to_sample(0.0) == 0);
  REQUIRE(map.ppq_to_sample(1.0) == 24000);
  REQUIRE(map.ppq_to_sample(4.0) == 96000);
  REQUIRE(map.ppq_to_sample(5.0) == 144000);
  REQUIRE_THAT(map.sample_to_ppq(144000), WithinAbs(5.0, 1.0e-9));
  REQUIRE_THAT(map.sample_to_ppq(map.ppq_to_sample(7.25)), WithinAbs(7.25, 1.0e-9));
  REQUIRE_THAT(map.bpm_at_sample(96000), WithinAbs(60.0, 1.0e-9));
}

TEST_CASE("TempoMap linear tempo ramp round-trips and reduces to constant", "[transport][tempo]") {
  SECTION("ramped segment ppq<->sample conversions are inverses") {
    sonare::transport::TempoMap map;
    map.prepare(48000.0);
    // Ramp 120 -> 240 BPM over ppq [0, 4); a constant tail keeps the ramp span
    // finite (end_ppq is the next segment's start_ppq).
    sonare::transport::TempoSegment ramp{};
    ramp.start_ppq = 0.0;
    ramp.bpm = 120.0;
    ramp.end_bpm = 240.0;
    sonare::transport::TempoSegment tail{};
    tail.start_ppq = 4.0;
    tail.bpm = 240.0;
    map.set_segments({ramp, tail});

    for (double ppq : {0.0, 0.5, 1.0, 2.0, 3.5, 3.999}) {
      const int64_t sample = map.ppq_to_sample(ppq);
      // Sample resolution is integer, so allow a hair of round-trip tolerance.
      REQUIRE_THAT(map.sample_to_ppq(sample), WithinAbs(ppq, 5.0e-4));
    }
    // The instantaneous tempo rises monotonically across the ramp.
    REQUIRE(map.bpm_at_sample(0) < map.bpm_at_sample(map.ppq_to_sample(3.999)));
    REQUIRE_THAT(map.bpm_at_sample(0), WithinAbs(120.0, 1.0e-3));
  }

  SECTION("constant segment (end_bpm == 0) matches legacy constant-tempo math") {
    sonare::transport::TempoMap ramped;
    ramped.prepare(48000.0);
    sonare::transport::TempoSegment constant{};
    constant.start_ppq = 0.0;
    constant.bpm = 120.0;
    constant.end_bpm = 0.0;  // explicitly disabled ramp.
    ramped.set_segments({constant});

    sonare::transport::TempoMap legacy;
    legacy.prepare(48000.0);
    legacy.set_segments({{0.0, 120.0, 0.0}});

    for (double ppq : {0.0, 1.0, 4.0, 7.25, 16.0}) {
      REQUIRE(ramped.ppq_to_sample(ppq) == legacy.ppq_to_sample(ppq));
    }
    REQUIRE(ramped.ppq_to_sample(1.0) == 24000);
    for (int64_t sample : {int64_t{0}, int64_t{24000}, int64_t{96000}}) {
      REQUIRE_THAT(ramped.sample_to_ppq(sample), WithinAbs(legacy.sample_to_ppq(sample), 1.0e-12));
    }
  }
}

TEST_CASE("TempoMap keeps a barely-ramped segment monotonic and invertible", "[transport][tempo]") {
  // A BPM change just above the constant-tempo cutoff spread over a long span:
  // the per-ppq tempo change is far below one ulp of the tempo itself.
  for (double end_bpm : {120.0 + 1.1e-9, 120.0 - 1.1e-9}) {
    sonare::transport::TempoMap map;
    map.prepare(48000.0);
    sonare::transport::TempoSegment ramp{};
    ramp.start_ppq = 0.0;
    ramp.bpm = 120.0;
    ramp.end_bpm = end_bpm;
    sonare::transport::TempoSegment tail{};
    tail.start_ppq = 1.0e6;
    tail.bpm = end_bpm;
    map.set_segments({ramp, tail});

    const double samples_per_ppq = 24000.0;
    for (int64_t sample : {int64_t{1}, int64_t{24000}, int64_t{1000000}, int64_t{1000000000}}) {
      const double ppq = map.sample_to_ppq(sample);
      // Agrees with the constant-tempo result in the small-slope limit.
      REQUIRE_THAT(ppq, WithinAbs(static_cast<double>(sample) / samples_per_ppq, 1.0e-6));
      // Strictly monotonic one sample later, and round-trips to the same sample.
      REQUIRE(map.sample_to_ppq(sample + 1) > ppq);
      REQUIRE(map.ppq_to_sample(ppq) == sample);
    }
  }
}

TEST_CASE("TempoMap bar total saturates when several segments each saturate", "[transport]") {
  sonare::transport::TempoMap map;
  map.prepare(48000.0);
  const int max_den = std::numeric_limits<int>::max();
  map.set_time_signatures({{0.0, {1, max_den}}, {1.0e11, {1, max_den}}});

  const auto position = map.ppq_to_bar_beat(1.0e12);
  REQUIRE(position.bar == std::numeric_limits<int64_t>::max());
  REQUIRE(position.beat >= 1);
}

TEST_CASE("TempoMap reports bar and beat positions", "[transport]") {
  sonare::transport::TempoMap map;
  map.prepare(48000.0);
  map.set_time_signatures({{0.0, {4, 4}}, {8.0, {3, 4}}});

  auto start = map.ppq_to_bar_beat(0.0);
  REQUIRE(start.bar == 0);
  REQUIRE(start.beat == 1);
  REQUIRE_THAT(start.beat_fraction, WithinAbs(0.0, 1.0e-9));

  auto second_bar = map.ppq_to_bar_beat(5.5);
  REQUIRE(second_bar.bar == 1);
  REQUIRE(second_bar.beat == 2);
  REQUIRE_THAT(second_bar.beat_fraction, WithinAbs(0.5, 1.0e-9));

  auto three_four = map.ppq_to_bar_beat(10.0);
  REQUIRE(three_four.bar == 2);
  REQUIRE(three_four.beat == 3);
  REQUIRE_THAT(map.bar_start_ppq(10.0), WithinAbs(8.0, 1.0e-9));
}

TEST_CASE("TempoMap accepts the transport tempo floor exactly", "[transport][tempo]") {
  sonare::transport::TempoMap map;
  map.prepare(48000.0);
  map.set_segments({{0.0, sonare::transport::kMinPublicTempoBpm, 0.0}});

  constexpr int64_t kSamplesPerPpqAtFloor = 2'880'000'000'000;
  CHECK(map.ppq_to_sample(1.0) == kSamplesPerPpqAtFloor);
  CHECK_THAT(map.sample_to_ppq(kSamplesPerPpqAtFloor), WithinAbs(1.0, 1.0e-12));
  CHECK(map.bpm_at_ppq(0.0) == sonare::transport::kMinPublicTempoBpm);
  CHECK(map.bpm_at_sample(0) == sonare::transport::kMinPublicTempoBpm);
}

TEST_CASE("TempoMap retains the internal domain above the public ceiling", "[transport][tempo]") {
  sonare::transport::TempoMap map;
  map.prepare(48000.0);
  const double bpm = sonare::transport::kMaxPublicTempoBpm + 1.0;
  map.set_segments({{0.0, bpm, 0.0}});
  CHECK(map.bpm_at_ppq(0.0) == bpm);
}

TEST_CASE("TempoMap refuses sub-floor endpoints without replacing the installed map",
          "[transport][tempo]") {
  sonare::transport::TempoMap map;
  map.prepare(48000.0);
  map.set_segments({{0.0, 120.0, 0.0}});
  const int64_t installed_sample = map.ppq_to_sample(1.0);

  const auto expect_refusal = [](auto install, const char* expected) {
    bool refused = false;
    try {
      install();
    } catch (const sonare::SonareException& error) {
      refused = true;
      CHECK(error.code() == sonare::ErrorCode::InvalidParameter);
      CHECK(std::string(error.what()) == expected);
    }
    CHECK(refused);
  };

  expect_refusal([&] { map.set_segments({{0.0, 1.0e-8, 0.0}}); },
                 "segments[0].bpm must be finite and at least 1e-6");
  CHECK(map.ppq_to_sample(1.0) == installed_sample);

  sonare::transport::TempoSegment ramp{0.0, 120.0, 0.0, 1.0e-8};
  sonare::transport::TempoSegment tail{4.0, 60.0, 0.0};
  expect_refusal([&] { map.set_segments({ramp, tail}); },
                 "segments[0].end_bpm must be finite and at least 1e-6");
  CHECK(map.ppq_to_sample(1.0) == installed_sample);
}

TEST_CASE("TempoMap integrates and inverts a steep ramp ending at the floor",
          "[transport][tempo]") {
  sonare::transport::TempoMap map;
  map.prepare(48000.0);
  const double floor = sonare::transport::kMinPublicTempoBpm;
  map.set_segments({{0.0, 100000.0, 0.0, floor}, {4.0, floor, 0.0}});

  double previous_seconds = -1.0;
  for (const double ppq : {0.0, 0.25, 1.0, 2.0, 3.0, 3.75, 4.0}) {
    const double seconds = map.ppq_to_seconds(ppq);
    REQUIRE(std::isfinite(seconds));
    CHECK(seconds > previous_seconds);
    previous_seconds = seconds;
    CHECK_THAT(map.seconds_to_ppq(seconds), WithinAbs(ppq, 2.0e-10));
  }
  CHECK(map.bpm_at_ppq(0.0) == 100000.0);
  CHECK(map.bpm_at_ppq(4.0) == floor);
  CHECK_THAT(map.bpm_at_sample(map.ppq_to_sample(4.0)), WithinAbs(floor, floor * 1.0e-5));
}

TEST_CASE("TempoMap extrapolates a ramp before its first segment", "[transport][tempo]") {
  sonare::transport::TempoMap map;
  map.prepare(48000.0);
  map.set_segments({{-4.0, 120.0, 0.0, 60.0}, {0.0, 60.0, 0.0}});

  const double seconds = -4.0 * std::log(1.5);
  CHECK_THAT(map.ppq_to_seconds(-8.0), WithinAbs(seconds, 1.0e-12));
  CHECK_THAT(map.seconds_to_ppq(seconds), WithinAbs(-8.0, 1.0e-12));
  CHECK(map.bpm_at_ppq(-8.0) == 180.0);
}

TEST_CASE("TempoMap numbers bars across an off-grid time-signature change", "[transport]") {
  // The 4/4 segment spans ppq [0, 5): 5 is not a whole number of 4/4 bars
  // (bar length 4.0), so it leaves a partial bar that has already STARTED. The
  // ceil branch must count that partial bar as one so the 3/4 segment's bar 0
  // does not collide with it. (The existing multi-signature test uses an exact
  // 2-bar boundary and never exercises this path.)
  sonare::transport::TempoMap map;
  map.prepare(48000.0);
  map.set_time_signatures({{0.0, {4, 4}}, {5.0, {3, 4}}});

  // ppq 4.0 is bar 1 within the 4/4 segment (one full 4-quarter bar elapsed).
  REQUIRE(map.ppq_to_bar_beat(4.0).bar == 1);
  // ppq 4.5 is still inside the partial second bar of the 4/4 segment.
  REQUIRE(map.ppq_to_bar_beat(4.5).bar == 1);
  // At the boundary the partial 4/4 bar (bars 0 and 1) is counted, so the first
  // 3/4 bar is bar 2 -- not a collision with the partial bar's number.
  REQUIRE(map.ppq_to_bar_beat(5.0).bar == 2);
  REQUIRE(map.ppq_to_bar_beat(8.0).bar == 3);  // one 3/4 bar (length 3.0) later
}

TEST_CASE("TempoMap bar count is saturating, not undefined, at extreme denominators",
          "[transport]") {
  // An individually-valid time signature with a huge denominator makes the bar
  // length tiny; combined with a large seek, the raw bar count exceeds INT64_MAX.
  // The floor/ceil -> int64 conversion must saturate instead of invoking the
  // [conv.fpint] UB that a bare static_cast would (ASan/UBSan catches the old bug).
  sonare::transport::TempoMap map;
  map.prepare(48000.0);
  map.set_time_signatures({{0.0, {1, 1000000000}}});

  auto extreme = map.ppq_to_bar_beat(1.0e12);
  REQUIRE(extreme.bar == std::numeric_limits<int64_t>::max());
  REQUIRE(extreme.beat >= 1);

  // A normal signature still produces an exact, non-saturated count.
  map.set_time_signatures({{0.0, {4, 4}}});
  auto normal = map.ppq_to_bar_beat(40.0);
  REQUIRE(normal.bar == 10);
}

TEST_CASE("Musical time helpers convert note values", "[transport]") {
  using sonare::transport::NoteModifier;

  REQUIRE_THAT(sonare::transport::note_length_ppq(4), WithinAbs(1.0, 1.0e-9));
  REQUIRE_THAT(sonare::transport::note_length_ppq(8, NoteModifier::kDotted),
               WithinAbs(0.75, 1.0e-9));
  REQUIRE_THAT(sonare::transport::note_length_ppq(4, NoteModifier::kTriplet),
               WithinAbs(2.0 / 3.0, 1.0e-9));
  REQUIRE(sonare::transport::ppq_duration_to_samples(1.0, 120.0, 48000.0) == 24000);
  REQUIRE(sonare::transport::ppq_duration_to_samples(1e300, 1.0, 192000.0) ==
          std::numeric_limits<int64_t>::max());
  REQUIRE_THAT(sonare::transport::samples_to_ppq_duration(24000, 120.0, 48000.0),
               WithinAbs(1.0, 1.0e-9));
}

TEST_CASE("Transport play stop seek and render clock are independent", "[transport]") {
  sonare::transport::TempoMap map;
  map.prepare(48000.0);

  sonare::transport::Transport transport;
  transport.prepare(48000.0, &map);

  transport.advance(128);
  auto state = transport.snapshot();
  REQUIRE(state.render_frame == 128);
  REQUIRE(state.sample_position == 0);
  REQUIRE_FALSE(state.playing);

  transport.play();
  transport.advance(256);
  state = transport.snapshot();
  REQUIRE(state.render_frame == 384);
  REQUIRE(state.sample_position == 256);
  REQUIRE(state.playing);

  transport.seek_ppq(2.0);
  state = transport.snapshot();
  REQUIRE(state.sample_position == 48000);
  REQUIRE_THAT(state.ppq_position, WithinAbs(2.0, 1.0e-9));

  transport.stop();
  transport.advance(64);
  state = transport.snapshot();
  REQUIRE(state.render_frame == 448);
  REQUIRE(state.sample_position == 48000);
  REQUIRE_FALSE(state.playing);
}

TEST_CASE("Transport snapshot surfaces the one-based beat and fractional beat", "[transport]") {
  sonare::transport::TempoMap map;
  map.prepare(48000.0);
  map.set_time_signatures({{0.0, {4, 4}}});

  sonare::transport::Transport transport;
  transport.prepare(48000.0, &map);

  // PPQ 5.5 in 4/4 is 1.5 quarters into the second bar: bar 1, beat 2, +0.5.
  transport.seek_ppq(5.5);
  const auto state = transport.snapshot();
  REQUIRE(state.bar_count == 1);
  REQUIRE(state.beat == 2);
  REQUIRE_THAT(state.beat_fraction, WithinAbs(0.5, 1.0e-9));

  // The downbeat of a bar reports beat 1 with no fractional remainder.
  transport.seek_ppq(4.0);
  const auto downbeat = transport.snapshot();
  REQUIRE(downbeat.bar_count == 1);
  REQUIRE(downbeat.beat == 1);
  REQUIRE_THAT(downbeat.beat_fraction, WithinAbs(0.0, 1.0e-9));
}

TEST_CASE("Transport without a tempo map advances musical time via the fallback", "[transport]") {
  // No tempo map set: the transport must fall back to a prepared default-tempo
  // map so musical time advances instead of freezing at PPQ 0.
  sonare::transport::Transport transport;
  transport.prepare(48000.0, nullptr);
  transport.play();
  transport.advance(48000);  // one second of playback
  const auto state = transport.snapshot();
  REQUIRE(state.sample_position == 48000);
  REQUIRE(state.ppq_position > 0.0);
  REQUIRE(state.bpm > 0.0);
}

TEST_CASE("Transport fallback tempo maps follow each instance's sample rate",
          "[transport][tempo]") {
  sonare::transport::Transport at_44100;
  sonare::transport::Transport at_96000;
  at_44100.prepare(44100.0, nullptr);
  at_96000.prepare(96000.0, nullptr);

  at_44100.play();
  at_96000.play();
  at_44100.advance(44100);
  at_96000.advance(96000);

  auto state_44100 = at_44100.snapshot();
  auto state_96000 = at_96000.snapshot();
  REQUIRE(state_44100.sample_position == 44100);
  REQUIRE(state_96000.sample_position == 96000);
  REQUIRE_THAT(state_44100.ppq_position, WithinAbs(2.0, 1.0e-12));
  REQUIRE_THAT(state_96000.ppq_position, WithinAbs(2.0, 1.0e-12));
  REQUIRE_THAT(state_44100.sample_rate, WithinAbs(44100.0, 1.0e-12));
  REQUIRE_THAT(state_96000.sample_rate, WithinAbs(96000.0, 1.0e-12));

  // Seeking and loop conversion must use the same per-instance map. The two
  // transports share no fallback state: a seek in one does not affect the other.
  at_44100.seek_ppq(1.0);
  at_96000.seek_ppq(1.0);
  REQUIRE(at_44100.sample_position() == 22050);
  REQUIRE(at_96000.sample_position() == 48000);

  at_44100.set_loop(0.0, 1.0, true);
  at_96000.set_loop(0.0, 1.0, true);
  at_44100.advance(1);
  at_96000.advance(1);
  REQUIRE(at_44100.sample_position() == 1);
  REQUIRE(at_96000.sample_position() == 1);
  REQUIRE(at_44100.snapshot().looping);
  REQUIRE(at_96000.snapshot().looping);
}

TEST_CASE("Transport::set_tempo_map(nullptr) restores the owned fallback", "[transport][tempo]") {
  sonare::transport::TempoMap custom;
  custom.prepare(44100.0);
  custom.set_segments({{0.0, 60.0, 0.0}});

  sonare::transport::Transport transport;
  transport.prepare(44100.0, &custom);
  transport.seek_ppq(1.0);
  REQUIRE(transport.sample_position() == 44100);

  transport.set_tempo_map(nullptr);
  transport.seek_ppq(1.0);
  REQUIRE(transport.sample_position() == 22050);
  REQUIRE_THAT(transport.snapshot().ppq_position, WithinAbs(1.0, 1.0e-12));
}

TEST_CASE("Transport rebuilds its fallback map when a prepared rate changes",
          "[transport][tempo]") {
  sonare::transport::Transport transport;
  transport.prepare(44100.0, nullptr);
  transport.seek_ppq(1.0);
  REQUIRE(transport.sample_position() == 22050);

  transport.prepare(96000.0, nullptr);
  transport.seek_ppq(1.0);
  REQUIRE(transport.sample_position() == 48000);
  REQUIRE_THAT(transport.snapshot().sample_rate, WithinAbs(96000.0, 1.0e-12));
}

TEST_CASE("Transport loop boundaries and wrap are sample accurate", "[transport]") {
  sonare::transport::TempoMap map;
  map.prepare(48000.0);

  sonare::transport::Transport transport;
  transport.prepare(48000.0, &map);
  transport.seek_ppq(3.99);
  transport.set_loop(2.0, 4.0, true);
  transport.play();

  sonare::transport::BoundaryList boundaries;
  REQUIRE(transport.collect_loop_boundaries(512, &boundaries));
  REQUIRE(boundaries.size() == 1);
  REQUIRE(boundaries[0].offset == 240);
  REQUIRE(boundaries[0].timeline_sample == 96000);

  transport.advance(512);
  const auto state = transport.snapshot();
  REQUIRE(state.render_frame == 512);
  REQUIRE(state.sample_position == 48272);
  REQUIRE_THAT(state.ppq_position, WithinAbs(2.0113333333333334, 1.0e-9));
}

TEST_CASE("Transport playhead exactly on loop_end wraps consistently", "[transport]") {
  // A playhead seeked exactly onto loop_end while looping must be reported as a
  // wrap at offset 0 by collect_loop_boundaries, matching advance()'s wrap, so
  // the sub-block splitter and the post-advance snapshot agree.
  sonare::transport::TempoMap map;
  map.prepare(48000.0);

  sonare::transport::Transport transport;
  transport.prepare(48000.0, &map);
  transport.set_loop(2.0, 4.0, true);  // loop_start=48000, loop_end=96000
  transport.play();
  transport.seek_ppq(4.0);  // sample_position == loop_end

  sonare::transport::BoundaryList boundaries;
  REQUIRE(transport.collect_loop_boundaries(512, &boundaries));
  REQUIRE(boundaries.size() == 1);
  REQUIRE(boundaries[0].offset == 0);
  REQUIRE(boundaries[0].timeline_sample == 96000);

  transport.advance(512);
  const auto state = transport.snapshot();
  REQUIRE(state.sample_position == 48512);  // loop_start + 512
}

TEST_CASE("Transport loop boundaries wrap blocks that start beyond loop_end", "[transport]") {
  sonare::transport::TempoMap map;
  map.prepare(48000.0);

  sonare::transport::Transport transport;
  transport.prepare(48000.0, &map);
  transport.set_loop(2.0, 4.0, true);  // loop_start=48000, loop_end=96000, len=48000
  transport.play();
  transport.seek_sample(96100);

  sonare::transport::BoundaryList boundaries;
  REQUIRE(transport.collect_loop_boundaries(48000, &boundaries));
  REQUIRE(boundaries.size() == 2);
  REQUIRE(boundaries[0].offset == 0);
  REQUIRE(boundaries[0].timeline_sample == 96000);
  REQUIRE(boundaries[1].offset == 47900);
  REQUIRE(boundaries[1].timeline_sample == 96000);

  transport.advance(512);
  const auto state = transport.snapshot();
  REQUIRE(state.sample_position == 48612);
}

TEST_CASE("Transport advance folds distant positions into loop with modulo", "[transport]") {
  sonare::transport::TempoMap map;
  map.prepare(48000.0);
  map.set_segments({{0.0, 120.0, 0.0}});  // 1 ppq == 24000 samples

  sonare::transport::Transport transport;
  transport.prepare(48000.0, &map);
  transport.set_loop(0.0, 100.0 / 24000.0, true);  // 100-sample loop
  transport.play();
  transport.seek_sample(10'000'000);

  transport.advance(128);
  const auto state = transport.snapshot();
  REQUIRE(state.sample_position == 28);
}

TEST_CASE("Transport surfaces a loop-boundary overflow counter", "[transport]") {
  // A loop far shorter than the block can wrap more than BoundaryList::kCapacity
  // times in a single block. Those extra wraps are dropped; the drop must be
  // observable via loop_overflow_count() (and BoundaryList::overflowed())
  // instead of being silently swallowed.
  sonare::transport::TempoMap map;
  map.prepare(48000.0);
  map.set_segments({{0.0, 120.0, 0.0}});  // 1 ppq == 24000 samples

  sonare::transport::Transport transport;
  transport.prepare(48000.0, &map);
  REQUIRE(transport.loop_overflow_count() == 0u);

  // loop_len = 100 samples (end_ppq = 100/24000). A 4096-sample block wraps ~40
  // times, well beyond kCapacity (16).
  const double end_ppq = 100.0 / 24000.0;
  transport.set_loop(0.0, end_ppq, true);
  transport.play();

  sonare::transport::BoundaryList boundaries;
  REQUIRE(transport.collect_loop_boundaries(4096, &boundaries));
  REQUIRE(boundaries.size() == sonare::transport::BoundaryList::kCapacity);
  REQUIRE(boundaries.overflowed());
  REQUIRE(transport.loop_overflow_count() == 1u);

  // A subsequent overflow increments the counter again.
  boundaries.clear();
  REQUIRE(transport.collect_loop_boundaries(4096, &boundaries));
  REQUIRE(transport.loop_overflow_count() == 2u);

  // prepare() resets the diagnostic stamp.
  transport.prepare(48000.0, &map);
  REQUIRE(transport.loop_overflow_count() == 0u);
}

TEST_CASE("TempoMap keeps the last tempo segment supplied at a duplicate start",
          "[transport][tempo]") {
  sonare::transport::TempoMap map;
  map.prepare(48000.0);
  // Enough duplicates that an unstable sort would reorder them.
  std::vector<sonare::transport::TempoSegment> segments = {{0.0, 120.0, 0.0}};
  for (int i = 0; i < 63; ++i) segments.push_back({4.0, 200.0 + i, 0.0});
  segments.push_back({4.0, 60.0, 0.0});
  map.set_segments(std::move(segments));

  // 4 quarters at 120 bpm (2 s) then 4 quarters at the last-supplied 60 bpm (4 s).
  REQUIRE(map.ppq_to_sample(8.0) == 6 * 48000);
}

TEST_CASE("TempoMap keeps the last time signature supplied at a duplicate start",
          "[transport][tempo]") {
  sonare::transport::TempoMap map;
  map.prepare(48000.0);
  std::vector<sonare::transport::TimeSignatureSegment> signatures = {{0.0, {4, 4}}};
  for (int i = 0; i < 63; ++i) signatures.push_back({4.0, {3 + i % 3, 4}});
  signatures.push_back({4.0, {7, 8}});
  map.set_time_signatures(std::move(signatures));

  const sonare::transport::TimeSignature at = map.time_signature_at_ppq(5.0);
  REQUIRE(at.numerator == 7);
  REQUIRE(at.denominator == 8);
}

TEST_CASE("bar_length_ppq follows the signature", "[transport]") {
  using sonare::transport::bar_length_ppq;
  using sonare::transport::TimeSignature;
  REQUIRE_THAT(bar_length_ppq(TimeSignature{4, 4}), WithinAbs(4.0, 1e-12));
  REQUIRE_THAT(bar_length_ppq(TimeSignature{3, 4}), WithinAbs(3.0, 1e-12));
  REQUIRE_THAT(bar_length_ppq(TimeSignature{6, 8}), WithinAbs(3.0, 1e-12));
  REQUIRE_THAT(bar_length_ppq(TimeSignature{7, 16}), WithinAbs(1.75, 1e-12));
  // Zero numerator and denominator clamp to 1, giving 1 * 4 / 1.
  REQUIRE_THAT(bar_length_ppq(TimeSignature{0, 0}), WithinAbs(4.0, 1e-12));
}

TEST_CASE("Transport snapshot classifies a seeked bar start in that bar at off-grid tempos",
          "[transport]") {
  sonare::transport::TempoMap map;
  map.prepare(44100.0);
  map.set_segments({{0.0, 130.0, 0.0}});
  sonare::transport::Transport transport;
  transport.prepare(44100.0, &map);

  for (int bar = 1; bar <= 200; ++bar) {
    const double bar_ppq = 4.0 * bar;
    transport.seek_ppq(bar_ppq);
    const auto state = transport.snapshot();
    REQUIRE(state.bar_count == bar);
    REQUIRE(state.beat == 1);
    REQUIRE(state.bar_start_ppq == bar_ppq);
    REQUIRE(map.bar_start_ppq(map.sample_to_ppq_classify(map.ppq_to_sample(bar_ppq))) == bar_ppq);
  }
}

TEST_CASE("Transport::set_loop zeroes the bounds of a loop with no positive length",
          "[transport]") {
  sonare::transport::TempoMap map;
  map.prepare(48000.0);
  sonare::transport::Transport transport;
  transport.prepare(48000.0, &map);

  transport.set_loop(4.0, 8.0, false);
  auto state = transport.snapshot();
  REQUIRE_FALSE(state.looping);
  REQUIRE(state.loop_start_ppq == 4.0);
  REQUIRE(state.loop_end_ppq == 8.0);

  transport.set_loop(8.0, 4.0, false);
  state = transport.snapshot();
  REQUIRE_FALSE(state.looping);
  REQUIRE(state.loop_start_ppq == 0.0);
  REQUIRE(state.loop_end_ppq == 0.0);

  transport.set_loop(4.0, 4.0, true);
  state = transport.snapshot();
  REQUIRE_FALSE(state.looping);
  REQUIRE(state.loop_start_ppq == 0.0);
  REQUIRE(state.loop_end_ppq == 0.0);
}

TEST_CASE("TempoMap bar queries stay exact with a very large time-signature list", "[transport]") {
  sonare::transport::TempoMap map;
  map.prepare(48000.0);
  constexpr int kCount = 100000;
  std::vector<sonare::transport::TimeSignatureSegment> sigs;
  using sonare::transport::TimeSignature;
  sigs.reserve(kCount);
  for (int i = 0; i < kCount; ++i) {
    // Alternating 4/4 and 2/2: both are 4 ppq, so each segment holds exactly one bar.
    sigs.push_back(
        {static_cast<double>(i) * 4.0, i % 2 == 0 ? TimeSignature{4, 4} : TimeSignature{2, 2}});
  }
  map.set_time_signatures(sigs);
  for (int i : {0, 1, 2, 777, kCount / 2, kCount - 1}) {
    const double start = static_cast<double>(i) * 4.0;
    REQUIRE(map.ppq_to_bar_beat(start).bar == i);
    REQUIRE_THAT(map.bar_index_start_ppq(i), WithinAbs(start, 1.0e-9));
  }
}
