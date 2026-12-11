/// @file clip_fade_reference_test.cpp
/// @brief A clip-wide fade shared by several audio clips through their fade window: the
///        segments must play the same gain curve as one clip carrying the fades, live and offline.

#include <sonare/sonare_c.h>
#include <sonare/sonare_c_engine.h>

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <cstdint>
#include <vector>

namespace {

constexpr int kSampleRate = 48000;
constexpr int kBlockSize = 128;
// 120 BPM at 48 kHz: a beat is a whole number of frames, so starts and offsets agree exactly.
constexpr int64_t kBeat = 24000;
constexpr int64_t kClipLength = kBeat * 17 / 4;  // 4.25 beats
constexpr int64_t kTotalFrames = 864 * kBlockSize;
constexpr uint32_t kTrack = 1;

// A constant 1.0 source, so the rendered sample is the clip gain times the lane's unity path.
struct Source {
  explicit Source(int64_t frames)
      : plane(static_cast<size_t>(frames), 1.0f), channels{plane.data(), plane.data()} {}
  std::vector<float> plane;
  const float* channels[2];
};

struct Segment {
  int64_t start = 0;
  int64_t length = 0;
  bool loop = false;
  int64_t fade_in = 0;
  int64_t fade_out = 0;
  int64_t offset = 0;
  int64_t window = 0;
};

SonareEngineClip make_clip(uint32_t id, const Source& source, const Segment& segment) {
  SonareEngineClip clip;
  sonare_engine_clip_init(&clip);
  clip.id = id;
  clip.track_id = kTrack;
  clip.channels = source.channels;
  clip.num_channels = 2;
  clip.num_samples = static_cast<int64_t>(source.plane.size());
  clip.start_ppq = static_cast<double>(segment.start) / static_cast<double>(kBeat);
  clip.length_samples = segment.length;
  clip.loop = segment.loop ? 1 : 0;
  clip.fade_in_samples = segment.fade_in;
  clip.fade_out_samples = segment.fade_out;
  clip.fade_reference_offset_samples = segment.offset;
  clip.fade_reference_length_samples = segment.window;
  return clip;
}

SonareEngine* make_engine(const std::vector<SonareEngineClip>& clips) {
  SonareEngine* engine = nullptr;
  REQUIRE(sonare_engine_create(&engine) == SONARE_OK);
  REQUIRE(sonare_engine_prepare(engine, kSampleRate, kBlockSize, 64, 16, 0) == SONARE_OK);
  REQUIRE(sonare_engine_set_tempo(engine, 120.0) == SONARE_OK);
  const SonareEngineTrackLane lane{kTrack, nullptr, 0, 0,
                                   static_cast<uint8_t>(SONARE_CHANNEL_LAYOUT_STEREO)};
  REQUIRE(sonare_engine_set_track_lanes(engine, &lane, 1) == SONARE_OK);
  REQUIRE(sonare_engine_set_clips(engine, clips.data(), clips.size()) == SONARE_OK);
  REQUIRE(sonare_engine_settle_parameters(engine) == SONARE_OK);
  return engine;
}

std::vector<float> render_offline(SonareEngine* engine) {
  std::vector<float> left(static_cast<size_t>(kTotalFrames));
  std::vector<float> right(static_cast<size_t>(kTotalFrames));
  float* planes[2] = {left.data(), right.data()};
  REQUIRE(sonare_engine_render_offline(engine, planes, 2, kTotalFrames, kBlockSize, nullptr) ==
          SONARE_OK);
  sonare_engine_destroy(engine);
  return left;
}

std::vector<float> render_live(SonareEngine* engine) {
  REQUIRE(sonare_engine_play(engine, -1) == SONARE_OK);
  std::vector<float> out(static_cast<size_t>(kTotalFrames));
  std::vector<float> left(kBlockSize);
  std::vector<float> right(kBlockSize);
  float* io[2] = {left.data(), right.data()};
  for (int64_t b = 0; b < kTotalFrames / kBlockSize; ++b) {
    std::fill(left.begin(), left.end(), 0.0f);
    std::fill(right.begin(), right.end(), 0.0f);
    REQUIRE(sonare_engine_process(engine, io, nullptr, 2, kBlockSize) == SONARE_OK);
    std::copy(left.begin(), left.end(), out.begin() + b * kBlockSize);
  }
  sonare_engine_destroy(engine);
  return out;
}

std::vector<float> render_segments(const Source& source, const std::vector<Segment>& segments) {
  std::vector<SonareEngineClip> clips;
  for (size_t i = 0; i < segments.size(); ++i) {
    clips.push_back(make_clip(static_cast<uint32_t>(i + 1), source, segments[i]));
  }
  return render_offline(make_engine(clips));
}

// One clip over the whole span carrying the fades itself: the gain curve the segments must match.
std::vector<float> render_whole_clip(int64_t fade_in, int64_t fade_out) {
  const Source source(kClipLength);
  return render_segments(source, {{0, kClipLength, false, fade_in, fade_out, 0, 0}});
}

// The level an unfaded clip renders at, so the checks read gains rather than the path's level.
float unity_level() {
  const Source source(kClipLength);
  const std::vector<float> out = render_segments(source, {{0, kClipLength, false, 0, 0, 0, 0}});
  REQUIRE(std::fabs(out[static_cast<size_t>(kBeat)]) > 0.1f);
  return out[static_cast<size_t>(kBeat)];
}

double gain_at(const std::vector<float>& out, int64_t frame, float unity) {
  return static_cast<double>(out[static_cast<size_t>(frame)]) / static_cast<double>(unity);
}

void require_same_curve(const std::vector<float>& actual, const std::vector<float>& expected) {
  REQUIRE(actual.size() == expected.size());
  double worst = 0.0;
  int64_t worst_frame = 0;
  for (size_t i = 0; i < actual.size(); ++i) {
    const double diff = std::fabs(static_cast<double>(actual[i]) - expected[i]);
    if (diff > worst) {
      worst = diff;
      worst_frame = static_cast<int64_t>(i);
    }
  }
  INFO("worst difference " << worst << " at frame " << worst_frame);
  CHECK(worst <= 1e-6);
}

// A one-beat source window looped over the first two beats, then single beats, then a quarter.
std::vector<Segment> looped_segments(int64_t fade_in, int64_t fade_out) {
  return {{0, 2 * kBeat, true, fade_in, fade_out, 0, kClipLength},
          {2 * kBeat, kBeat, false, fade_in, fade_out, 2 * kBeat, kClipLength},
          {3 * kBeat, kBeat, false, fade_in, fade_out, 3 * kBeat, kClipLength},
          {4 * kBeat, kBeat / 4, false, fade_in, fade_out, 4 * kBeat, kClipLength}};
}

}  // namespace

TEST_CASE("clips sharing a fade window play one clip-wide fade",
          "[engine][clip_fade_reference]") {
  const float unity = unity_level();
  const int64_t fade_in = 4 * kBeat;
  const int64_t fade_out = 2 * kBeat;
  const Source window_source(kBeat);
  const std::vector<float> segmented =
      render_segments(window_source, looped_segments(fade_in, fade_out));

  CHECK(std::fabs(gain_at(segmented, kBeat / 2, unity) - 0.125) <= 0.125 * 1e-4);
  // The fade-in (0.8125) is still rising where the fade-out (0.5) has begun; the two multiply.
  CHECK(std::fabs(gain_at(segmented, 13 * kBeat / 4, unity) - 0.40625) <= 0.40625 * 1e-4);
  require_same_curve(segmented, render_whole_clip(fade_in, fade_out));
}

TEST_CASE("a clip-wide fade plays the same live and offline", "[engine][clip_fade_reference]") {
  const Source window_source(kBeat);
  std::vector<SonareEngineClip> clips;
  const std::vector<Segment> segments = looped_segments(4 * kBeat, 2 * kBeat);
  for (size_t i = 0; i < segments.size(); ++i) {
    clips.push_back(make_clip(static_cast<uint32_t>(i + 1), window_source, segments[i]));
  }
  require_same_curve(render_live(make_engine(clips)), render_offline(make_engine(clips)));
}

TEST_CASE("a comped take continues the fade the previous take started",
          "[engine][clip_fade_reference]") {
  const float unity = unity_level();
  const int64_t fade_in = 4 * kBeat;
  const Source take(kClipLength);
  const std::vector<float> comped =
      render_segments(take, {{0, kBeat, false, fade_in, 0, 0, kClipLength},
                             {kBeat, kClipLength - kBeat, false, fade_in, 0, kBeat, kClipLength}});

  CHECK(std::fabs(gain_at(comped, kBeat, unity) - 0.25) <= 0.25 * 1e-4);
  require_same_curve(comped, render_whole_clip(fade_in, 0));
}

TEST_CASE("an upserted segment keeps its place in the clip-wide fade",
          "[engine][clip_fade_reference]") {
  const Source window_source(kBeat);
  const std::vector<Segment> segments = looped_segments(4 * kBeat, 2 * kBeat);
  std::vector<SonareEngineClip> clips;
  for (size_t i = 0; i < segments.size(); ++i) {
    clips.push_back(make_clip(static_cast<uint32_t>(i + 1), window_source, segments[i]));
  }
  // Publish the third segment without its window, then put the window back through upsert.
  Segment unwindowed = segments[2];
  unwindowed.offset = 0;
  unwindowed.window = 0;
  std::vector<SonareEngineClip> first = clips;
  first[2] = make_clip(3, window_source, unwindowed);
  SonareEngine* engine = make_engine(first);
  REQUIRE(sonare_engine_upsert_clip(engine, &clips[2]) == SONARE_OK);
  require_same_curve(render_offline(engine), render_whole_clip(4 * kBeat, 2 * kBeat));
}
