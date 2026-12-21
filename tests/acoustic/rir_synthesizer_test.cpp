#include "acoustic/rir_synthesizer.h"

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <cmath>
#include <limits>
#include <string>
#include <utility>
#include <vector>

#include "acoustic/image_source.h"
#include "acoustic/late_reverb.h"
#include "acoustic/material.h"
#include "acoustic/room_model.h"
#include "analysis/acoustic_analyzer.h"
#include "support/float_roundoff.h"
#include "util/constants.h"
#include "util/resource_limits.h"

using Catch::Matchers::WithinRel;
using namespace sonare;
using namespace sonare::acoustic;

namespace {

ShoeboxRoom uniform_room(float length, float width, float height, float absorption) {
  ShoeboxRoom room;
  room.dims = {length, width, height};
  for (Material& w : room.walls) w = uniform_material(absorption, 0.0f);
  return room;
}

bool has_code(const std::vector<Diagnostic>& diags, const std::string& code) {
  return std::any_of(diags.begin(), diags.end(),
                     [&](const Diagnostic& d) { return d.code == code; });
}

}  // namespace

TEST_CASE("synthesize_rir produces a usable mono RIR", "[acoustic][rir]") {
  const int sr = 48000;
  const ShoeboxRoom room = uniform_room(7.0f, 5.0f, 3.0f, 0.15f);
  const SourceListener pl{{1.5f, 1.0f, 1.2f}, {5.0f, 4.0f, 1.7f}};

  const RirSynthResult res = synthesize_rir(room, pl, sr);
  REQUIRE_FALSE(has_error(res.diagnostics));
  REQUIRE(res.rir.size() > 0);
  REQUIRE(res.rir.sample_rate() == sr);

  // Tail length tracks the longest band RT60 (late tail dominates the length).
  const ReverbTime rt = shoebox_reverb_time(room, ReverbModel::Eyring);
  const float longest = *std::max_element(rt.rt60_bands.begin(), rt.rt60_bands.end());
  REQUIRE(static_cast<float>(res.rir.size()) >= longest * static_cast<float>(sr));
}

TEST_CASE("synthesize_rir is deterministic for a fixed seed", "[acoustic][rir]") {
  const int sr = 48000;
  const ShoeboxRoom room = uniform_room(7.0f, 5.0f, 3.0f, 0.15f);
  const SourceListener pl{{1.5f, 1.0f, 1.2f}, {5.0f, 4.0f, 1.7f}};

  const Audio a = synthesize_rir(room, pl, sr, {/*ism_order=*/3}).rir;
  const Audio b = synthesize_rir(room, pl, sr, {/*ism_order=*/3}).rir;
  REQUIRE(a.size() == b.size());
  REQUIRE(a.size() > 0);
  for (size_t i = 0; i < a.size(); ++i) REQUIRE(a[i] == b[i]);  // bit-exact
}

TEST_CASE("synthesize_rir reports geometry errors and yields no RIR", "[acoustic][rir]") {
  const ShoeboxRoom room = uniform_room(7.0f, 5.0f, 3.0f, 0.15f);
  // Source outside the room.
  const SourceListener pl{{99.0f, 1.0f, 1.0f}, {5.0f, 4.0f, 1.7f}};

  const RirSynthResult res = synthesize_rir(room, pl, 48000);
  REQUIRE(has_error(res.diagnostics));
  REQUIRE(has_code(res.diagnostics, "acoustic.source_outside_room"));
  REQUIRE(res.rir.empty());
}

TEST_CASE("synthesize_rir clamps length to max_seconds with a diagnostic", "[acoustic][rir]") {
  const int sr = 48000;
  const ShoeboxRoom room = uniform_room(10.0f, 8.0f, 4.0f, 0.06f);  // long RT60
  const SourceListener pl{{2.0f, 2.0f, 1.5f}, {8.0f, 6.0f, 2.0f}};

  RirSynthConfig cfg;
  cfg.max_seconds = 0.1f;  // far shorter than the natural tail
  const RirSynthResult res = synthesize_rir(room, pl, sr, cfg);
  REQUIRE_FALSE(has_error(res.diagnostics));
  REQUIRE(has_code(res.diagnostics, "acoustic.rir_length_clamped"));
  REQUIRE(static_cast<int>(res.rir.size()) <= static_cast<int>(std::ceil(0.1f * sr)));

  // The clamp is a real truncation: the unclamped RIR is genuinely longer, and
  // it carries no clamp diagnostic.
  const RirSynthResult full = synthesize_rir(room, pl, sr, {/*ism_order=*/3});
  REQUIRE(full.rir.size() > res.rir.size());
  REQUIRE_FALSE(has_code(full.diagnostics, "acoustic.rir_length_clamped"));
}

TEST_CASE("a max_seconds below the direct arrival still renders the direct sound",
          "[acoustic][rir]") {
  // A cap shorter than the source->listener flight time used to truncate every
  // synthesized buffer before the first tap was written, so the RIR came back
  // all zeros with no error: digital silence on a convolution insert, and worse
  // than the dry passthrough an empty RIR would have given.
  const int sr = 48000;
  const ShoeboxRoom room = uniform_room(8.0f, 6.0f, 3.5f, 0.15f);
  const SourceListener pl{{1.0f, 1.0f, 1.2f}, {5.0f, 4.0f, 1.7f}};
  const float direct_dist = length(pl.listener - pl.source);
  const int direct_sample = static_cast<int>(std::lround(direct_dist / kSoundSpeed * sr));

  RirSynthConfig cfg;
  cfg.max_seconds = 0.005f;  // ~5 ms, well inside the ~15 ms direct arrival
  REQUIRE(static_cast<int>(std::ceil(cfg.max_seconds * sr)) < direct_sample);

  const RirSynthResult res = synthesize_rir(room, pl, sr, cfg);
  REQUIRE_FALSE(has_error(res.diagnostics));
  // The request was widened rather than honoured, and the caller is told so.
  REQUIRE(has_code(res.diagnostics, "acoustic.rir_length_floored"));
  REQUIRE(static_cast<int>(res.rir.size()) > direct_sample);

  // The direct sound is present, and it is the loudest sample in the RIR.
  float peak = 0.0f;
  int peak_index = 0;
  for (size_t i = 0; i < res.rir.size(); ++i) {
    if (std::fabs(res.rir[i]) > peak) {
      peak = std::fabs(res.rir[i]);
      peak_index = static_cast<int>(i);
    }
  }
  REQUIRE(peak > 0.0f);
  REQUIRE(peak_index == direct_sample);

  // A cap comfortably past the direct arrival keeps its upper-bound meaning:
  // no floor, no widening.
  RirSynthConfig roomy = cfg;
  roomy.max_seconds = 0.1f;
  const RirSynthResult wide = synthesize_rir(room, pl, sr, roomy);
  REQUIRE_FALSE(has_code(wide.diagnostics, "acoustic.rir_length_floored"));
  REQUIRE(static_cast<int>(wide.rir.size()) <= static_cast<int>(std::ceil(0.1f * sr)));
}

TEST_CASE("synthesize_rir reports a late-tail resource clamp", "[acoustic][rir][resource_limit]") {
  const int sr = 384000;
  ShoeboxRoom room;
  room.dims = {1.0f, 1.0f, 1.0f};
  for (Material& w : room.walls) w = uniform_material(0.000001f, 0.0f, 1);
  const SourceListener pl{{0.25f, 0.25f, 0.25f}, {0.75f, 0.75f, 0.75f}};

  RirSynthConfig cfg;
  cfg.ism_order = 0;
  const RirSynthResult res = synthesize_rir(room, pl, sr, cfg);
  REQUIRE_FALSE(has_error(res.diagnostics));
  REQUIRE(has_code(res.diagnostics, "acoustic.rir_length_clamped"));
  REQUIRE(res.rir.size() == resource::kMaxAcousticRirSamples);
}

TEST_CASE("receiver-pair RIR applies the full-pair resource cap",
          "[acoustic][rir][resource_limit][.][slow]") {
  const int sr = 384000;
  ShoeboxRoom room;
  room.dims = {2.0f, 2.0f, 2.0f};
  for (Material& wall : room.walls) wall = uniform_material(0.000001f, 0.0f, 1);
  const SourceListener pl{{0.5f, 0.5f, 0.5f}, {1.5f, 1.5f, 1.5f}};

  RirSynthConfig config;
  config.ism_order = 0;
  const RirPairResult res = synthesize_rir_pair(room, pl, 0.5f, sr, config);
  REQUIRE_FALSE(has_error(res.diagnostics));
  REQUIRE(res.left.size() == resource::kMaxAcousticRirPairSamples);
  REQUIRE(res.right.size() == resource::kMaxAcousticRirPairSamples);
  REQUIRE(res.left.size() == res.right.size());
  REQUIRE(has_code(res.diagnostics, "acoustic.rir_length_clamped"));
  const auto clamp = std::find_if(res.diagnostics.begin(), res.diagnostics.end(),
                                  [](const Diagnostic& diagnostic) {
                                    return diagnostic.code == "acoustic.rir_length_clamped";
                                  });
  REQUIRE(clamp != res.diagnostics.end());
  REQUIRE(clamp->message == "synthesized RIR length exceeded its resource limit and was clamped");
}

TEST_CASE("receiver-pair max_seconds keeps its diagnostic classification",
          "[acoustic][rir][resource_limit]") {
  const int sr = 48000;
  const ShoeboxRoom room = uniform_room(8.0f, 6.0f, 3.5f, 0.15f);
  const SourceListener pl{{2.0f, 3.0f, 1.2f}, {6.0f, 3.0f, 1.5f}};
  RirSynthConfig config;
  config.max_seconds = 0.25f;

  const RirPairResult res = synthesize_rir_pair(room, pl, 0.5f, sr, config);
  REQUIRE_FALSE(has_error(res.diagnostics));
  const auto clamp = std::find_if(res.diagnostics.begin(), res.diagnostics.end(),
                                  [](const Diagnostic& diagnostic) {
                                    return diagnostic.code == "acoustic.rir_length_clamped";
                                  });
  REQUIRE(clamp != res.diagnostics.end());
  REQUIRE(clamp->message == "synthesized RIR length exceeded max_seconds and was clamped");
}

TEST_CASE("rir_length_clamped is not raised by an above-Nyquist band's huge RT60",
          "[acoustic][rir]") {
  const int sr = 8000;  // nyquist = 4000 Hz
  // A 6-band material (nominal 125/250/500/1k/2k/4k Hz): the sub-Nyquist bands
  // (up to 2k) get ordinary absorption -> a short, finite RT60. The 4k band
  // sits at/above Nyquist (4000 * sqrt(2) >= 4000) and is never synthesized by
  // the late tail, so its near-zero absorption -> enormous RT60 must not be
  // read into the length-clamp estimate.
  ShoeboxRoom room;
  room.dims = {8.0f, 6.0f, 3.5f};
  Material m;
  m.absorption = {0.3f, 0.3f, 0.3f, 0.3f, 0.3f, 0.0001f};
  m.scattering = {0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f};
  for (Material& w : room.walls) w = m;
  const SourceListener pl{{2.0f, 1.5f, 1.5f}, {6.0f, 4.5f, 1.8f}};

  // Comfortably above the sub-Nyquist natural tail length, but far below what
  // the (buggy) unfiltered longest-band RT60 would have demanded.
  RirSynthConfig cfg;
  cfg.ism_order = 3;
  cfg.max_seconds = 1.0f;
  const RirSynthResult res = synthesize_rir(room, pl, sr, cfg);
  REQUIRE_FALSE(has_error(res.diagnostics));
  REQUIRE_FALSE(has_code(res.diagnostics, "acoustic.rir_length_clamped"));
  REQUIRE(res.rir.size() > 0);
}

TEST_CASE("synthesized RIR renders the direct sound at full level", "[acoustic][rir]") {
  const int sr = 48000;
  const ShoeboxRoom room = uniform_room(8.0f, 6.0f, 3.5f, 0.12f);
  const SourceListener pl{{2.0f, 1.5f, 1.5f}, {6.0f, 4.5f, 1.8f}};

  // The direct sound is the loudest, first-arriving image; the crossover must
  // not attenuate it. Compare the RIR's direct-region peak against the
  // early-only IR's direct peak (full level == no fade applied there).
  const std::vector<ImageSource> images = shoebox_image_sources(room, pl, 3);
  const Audio early = synthesize_early_ir(images, sr);
  const Audio rir = synthesize_rir(room, pl, sr, {/*ism_order=*/3}).rir;

  const float direct_dist = length(pl.listener - pl.source);
  const int direct_sample = static_cast<int>(std::lround(direct_dist / kSoundSpeed * sr));
  const int lo = std::max(0, direct_sample - 8);
  const int hi = std::min(static_cast<int>(early.size()), direct_sample + 8);
  REQUIRE(hi > lo);

  float early_peak = 0.0f;
  float rir_peak = 0.0f;
  for (int i = lo; i < hi; ++i) {
    early_peak = std::max(early_peak, std::fabs(early[static_cast<size_t>(i)]));
    rir_peak = std::max(rir_peak, std::fabs(rir[static_cast<size_t>(i)]));
  }
  REQUIRE(early_peak > 0.0f);
  // Full level (within rounding); a faded direct would be visibly lower.
  REQUIRE_THAT(rir_peak, WithinRel(early_peak, 0.02f));
}

TEST_CASE("synthesize_rir honours mixing-time and crossfade overrides", "[acoustic][rir]") {
  const int sr = 48000;
  const ShoeboxRoom room = uniform_room(7.0f, 5.0f, 3.0f, 0.15f);
  const SourceListener pl{{1.5f, 1.0f, 1.2f}, {5.0f, 4.0f, 1.7f}};

  RirSynthConfig cfg;
  cfg.mixing_time_ms = 40.0f;
  cfg.crossfade_ms = 10.0f;
  const RirSynthResult res = synthesize_rir(room, pl, sr, cfg);
  REQUIRE_FALSE(has_error(res.diagnostics));
  REQUIRE(res.rir.size() > 0);
  // A different seed must yield a different tail (seed is actually used).
  RirSynthConfig other = cfg;
  other.seed = 99u;
  const Audio b = synthesize_rir(room, pl, sr, other).rir;
  bool differs = false;
  for (size_t i = 0; i < res.rir.size() && !differs; ++i) differs = (res.rir[i] != b[i]);
  REQUIRE(differs);

  // Explicit values use the documented public range rather than the narrower
  // auto-estimate clamp (150 ms). A 250 ms request must not collapse to 150.
  RirSynthConfig at_auto_limit = cfg;
  at_auto_limit.mixing_time_ms = 150.0f;
  const Audio at_150 = synthesize_rir(room, pl, sr, at_auto_limit).rir;
  RirSynthConfig beyond_auto_limit = cfg;
  beyond_auto_limit.mixing_time_ms = 250.0f;
  const Audio at_250 = synthesize_rir(room, pl, sr, beyond_auto_limit).rir;
  REQUIRE(at_150.size() == at_250.size());
  bool explicit_time_differs = false;
  for (size_t i = 0; i < at_150.size() && !explicit_time_differs; ++i) {
    explicit_time_differs = at_150[i] != at_250[i];
  }
  REQUIRE(explicit_time_differs);
}

TEST_CASE("synthesized RIR round-trips RT60 within 10%", "[acoustic][rir]") {
  const int sr = 48000;
  const ShoeboxRoom room = uniform_room(8.0f, 6.0f, 3.5f, 0.12f);
  const SourceListener pl{{2.0f, 1.5f, 1.5f}, {6.0f, 4.5f, 1.8f}};

  // Design target: the analyzer's broadband RT60 sits on the 1-4 kHz bands, which the default
  // air term shortens; with it off a uniform room has one RT60 at every band.
  RirSynthConfig geometry_only{/*ism_order=*/3};
  geometry_only.air_absorption_enabled = false;
  const ReverbTime rt = shoebox_reverb_time(room, ReverbModel::Eyring);
  const float target = rt.rt60_bands.front();
  const RirSynthResult res = synthesize_rir(room, pl, sr, geometry_only);
  REQUIRE_FALSE(has_error(res.diagnostics));

  const AcousticParameters params = AcousticAnalyzer::from_impulse_response(res.rir).parameters();
  REQUIRE(std::isfinite(params.rt60));
  REQUIRE_THAT(params.rt60, WithinRel(target, 0.10f));
  // The splice keeps the early energy, so clarity is finite and well-defined.
  REQUIRE(std::isfinite(params.c50));
  REQUIRE(std::isfinite(params.d50));
}

TEST_CASE("synthesize_rir applies air absorption at the ISO reference climate by default",
          "[acoustic][rir]") {
  const int sr = 48000;
  const ShoeboxRoom hall = uniform_room(30.0f, 24.0f, 15.0f, 0.08f);
  const SourceListener pl{{5.0f, 5.0f, 1.5f}, {20.0f, 15.0f, 1.7f}};

  RirSynthConfig by_default;
  by_default.ism_order = 2;
  by_default.seed = 3u;
  RirSynthConfig iso = by_default;
  iso.air_absorption_enabled = true;
  iso.air = AirAbsorption{20.0f, 50.0f};
  RirSynthConfig off = by_default;
  off.air_absorption_enabled = false;
  off.air = AirAbsorption{35.0f, 90.0f};  // ignored while disabled
  RirSynthConfig off_plain = off;
  off_plain.air = AirAbsorption{};

  const RirSynthResult a = synthesize_rir(hall, pl, sr, by_default);
  const RirSynthResult b = synthesize_rir(hall, pl, sr, iso);
  REQUIRE_FALSE(has_error(a.diagnostics));
  REQUIRE(a.rir.size() == b.rir.size());
  for (size_t i = 0; i < a.rir.size(); ++i) REQUIRE(a.rir[i] == b.rir[i]);

  const RirSynthResult c = synthesize_rir(hall, pl, sr, off);
  const RirSynthResult d = synthesize_rir(hall, pl, sr, off_plain);
  REQUIRE(c.rir.size() == d.rir.size());
  for (size_t i = 0; i < c.rir.size(); ++i) REQUIRE(c.rir[i] == d.rir[i]);
  REQUIRE(c.rir.size() > a.rir.size());  // the dry hall's tail is sized from its longer RT60
}

TEST_CASE("synthesize_rir air absorption shortens the round-tripped high-band RT60",
          "[acoustic][rir]") {
  // A large hall with moderate absorption: big enough for the air term to bias
  // the high bands clearly, but with an RT60 short enough (a few seconds) that
  // the per-band decay analysis below stays inside its reliable operating
  // range (a design RT60 approaching the 60s auto-length ceiling has been
  // observed to make the analyzer's longest-band estimate unreliable; that is
  // an AcousticAnalyzer limitation unrelated to air absorption, so this test
  // picks parameters that avoid it rather than exercising it).
  const int sr = 48000;
  const ShoeboxRoom hall = uniform_room(30.0f, 24.0f, 15.0f, 0.2f);
  const SourceListener pl{{3.0f, 3.0f, 1.5f}, {10.0f, 8.0f, 1.7f}};

  RirSynthConfig config;
  config.ism_order = 3;
  config.seed = 3u;
  config.air_absorption_enabled = false;
  const RirSynthResult dry = synthesize_rir(hall, pl, sr, config);
  config.air_absorption_enabled = true;
  config.air = AirAbsorption{};  // ISO reference climate (20 degC, 50% RH)
  const RirSynthResult wet = synthesize_rir(hall, pl, sr, config);
  REQUIRE_FALSE(has_error(dry.diagnostics));
  REQUIRE_FALSE(has_error(wet.diagnostics));

  AcousticConfig ac;
  ac.mode = AcousticConfig::Mode::ImpulseResponse;
  const AcousticParameters dry_params = analyze_impulse_response(dry.rir, ac);
  const AcousticParameters wet_params = analyze_impulse_response(wet.rir, ac);
  REQUIRE(dry_params.rt60_bands.size() == wet_params.rt60_bands.size());
  REQUIRE(dry_params.rt60_bands.size() >= 6);
  // Sanity floor: every per-band estimate must land in a physically plausible
  // range before trusting the ratios below (guards against a decay-fit landing
  // on a spurious short segment instead of the room's actual tail).
  for (float v : dry_params.rt60_bands) REQUIRE(v > 1.0f);
  for (float v : wet_params.rt60_bands) REQUIRE(v > 0.5f);

  // Non-vacuity: at the ISO reference climate this is already a large,
  // unmistakable effect (not a fraction of a dB) -- no parameter sweep was
  // needed to find a defensible threshold. The bottom band is barely touched,
  // confirming the shortening is the frequency-dependent air term and not a
  // broadband bug.
  const float low_ratio = wet_params.rt60_bands.front() / dry_params.rt60_bands.front();
  const float high_ratio = wet_params.rt60_bands.back() / dry_params.rt60_bands.back();
  CAPTURE(dry_params.rt60_bands.front(), wet_params.rt60_bands.front(),
          dry_params.rt60_bands.back(), wet_params.rt60_bands.back());
  REQUIRE(high_ratio < 0.80f);  // top band RT60 shortens by at least 20%
  REQUIRE(low_ratio > 0.95f);   // bottom band RT60 shifts by less than 5%
  REQUIRE(high_ratio < low_ratio);
}

TEST_CASE("synthesize_rir rejects a nonphysical air absorption temperature or humidity",
          "[acoustic][rir]") {
  const int sr = 48000;
  const ShoeboxRoom room = uniform_room(8.0f, 6.0f, 3.5f, 0.12f);
  const SourceListener pl{{2.0f, 1.5f, 1.5f}, {6.0f, 4.5f, 1.8f}};

  RirSynthConfig below_absolute_zero;
  below_absolute_zero.air_absorption_enabled = true;
  below_absolute_zero.air = AirAbsorption{-500.0f, 50.0f};
  const RirSynthResult a = synthesize_rir(room, pl, sr, below_absolute_zero);
  REQUIRE(has_error(a.diagnostics));
  REQUIRE(has_code(a.diagnostics, "acoustic.invalid_air_absorption"));
  REQUIRE(a.rir.size() == 0);

  RirSynthConfig humidity_out_of_range;
  humidity_out_of_range.air_absorption_enabled = true;
  humidity_out_of_range.air = AirAbsorption{20.0f, 150.0f};
  const RirSynthResult b = synthesize_rir(room, pl, sr, humidity_out_of_range);
  REQUIRE(has_error(b.diagnostics));
  REQUIRE(has_code(b.diagnostics, "acoustic.invalid_air_absorption"));

  // A disabled block is never validated, however implausible its (unused) values.
  RirSynthConfig disabled_but_implausible;
  disabled_but_implausible.air_absorption_enabled = false;
  disabled_but_implausible.air = AirAbsorption{-500.0f, 150.0f};
  const RirSynthResult c = synthesize_rir(room, pl, sr, disabled_but_implausible);
  REQUIRE_FALSE(has_error(c.diagnostics));
}

namespace {
// Uniform room with an explicit per-wall scattering coefficient.
ShoeboxRoom uniform_room_scatter(float length, float width, float height, float absorption,
                                 float scattering) {
  ShoeboxRoom room;
  room.dims = {length, width, height};
  for (Material& w : room.walls) w = uniform_material(absorption, scattering);
  return room;
}
}  // namespace

namespace {
// Energy in the late region (after `from` samples) of an RIR.
double late_energy(const Audio& a, size_t from) {
  double e = 0.0;
  for (size_t i = from; i < a.size(); ++i) e += static_cast<double>(a[i]) * a[i];
  return e;
}
}  // namespace

TEST_CASE("wall scattering biases the early/late energy balance and the RIR", "[acoustic][rir]") {
  const int sr = 48000;
  const SourceListener pl{{2.0f, 1.5f, 1.5f}, {6.0f, 4.5f, 1.8f}};
  // Two rooms identical in geometry, absorption and seed; only wall scattering
  // differs. Rougher surfaces diffuse more specular energy into the late field,
  // so the spliced RIR genuinely changes and carries more diffuse late energy.
  const ShoeboxRoom smooth = uniform_room_scatter(8.0f, 6.0f, 3.5f, 0.12f, 0.0f);
  const ShoeboxRoom rough = uniform_room_scatter(8.0f, 6.0f, 3.5f, 0.12f, 0.8f);

  REQUIRE(shoebox_mean_scattering(rough) > shoebox_mean_scattering(smooth));
  REQUIRE_THAT(shoebox_mean_scattering(smooth), WithinRel(0.0f, 1e-6f));

  RirSynthConfig cfg;  // auto mixing time (mixing_time_ms == 0) so scattering applies
  cfg.ism_order = 3;
  const Audio smooth_rir = synthesize_rir(smooth, pl, sr, cfg).rir;
  const Audio rough_rir = synthesize_rir(rough, pl, sr, cfg).rir;
  REQUIRE(smooth_rir.size() > 0);
  REQUIRE(rough_rir.size() > 0);

  bool differs = smooth_rir.size() != rough_rir.size();
  const size_t common = std::min(smooth_rir.size(), rough_rir.size());
  for (size_t i = 0; i < common && !differs; ++i) {
    differs = (smooth_rir[i] != rough_rir[i]);
  }
  REQUIRE(differs);

  // The diffuse late field carries more energy for the rougher room. Measure well
  // past the (auto) crossover so the comparison is dominated by the late tail.
  const size_t late_from = static_cast<size_t>(0.08f * sr);
  REQUIRE(late_energy(rough_rir, late_from) > late_energy(smooth_rir, late_from));

  // The diffusion is a material property, so the energy bias survives even an
  // explicit mixing_time_ms override (which only fixes the crossover position):
  // the rougher room still reads louder in the late field.
  RirSynthConfig fixed = cfg;
  fixed.mixing_time_ms = 30.0f;
  const Audio smooth_fixed = synthesize_rir(smooth, pl, sr, fixed).rir;
  const Audio rough_fixed = synthesize_rir(rough, pl, sr, fixed).rir;
  REQUIRE(smooth_fixed.size() == rough_fixed.size());
  REQUIRE(late_energy(rough_fixed, late_from) > late_energy(smooth_fixed, late_from));
}

TEST_CASE("late tail sits at the diffuse-field level wherever the listener is", "[acoustic][rir]") {
  // A large room at a low ISM order: whether an image lands near the crossover flips with a
  // few decimetres of listener travel, and the tail level must not follow it.
  const int sr = 16000;
  const ShoeboxRoom room = uniform_room(40.0f, 26.0f, 17.0f, 0.24f);
  RirSynthConfig cfg;
  cfg.air_absorption_enabled = false;
  cfg.max_seconds = 1.0f;
  const float rt60 = shoebox_reverb_time(room, cfg.late_model).rt60_bands.front();
  const double volume = 40.0 * 26.0 * 17.0;
  const size_t from = static_cast<size_t>(0.3f * sr);

  for (const int order : {0, 2, 3}) {
    for (const float distance : {3.0f, 3.5f, 3.9f, 4.5f, 9.0f}) {
      cfg.ism_order = order;
      const SourceListener pl{{6.0f, 13.0f, 1.2f}, {6.0f + distance, 13.0f, 1.2f}};
      const Audio rir = synthesize_rir(room, pl, sr, cfg).rir;
      REQUIRE(rir.size() > from);
      // Diffuse energy per sample c / (4 pi V sr) relative to a direct amplitude 1 / (4 pi r).
      double expected = 0.0;
      for (size_t i = from; i < rir.size(); ++i) {
        expected += std::exp(-2.0 * std::log(1000.0) * static_cast<double>(i) / sr / rt60);
      }
      expected *= kSoundSpeed / (4.0 * sonare::constants::kPiD * volume * sr);
      const double level_db = 10.0 * std::log10(late_energy(rir, from) / expected);
      INFO("ism_order " << order << " distance " << distance << " level " << level_db << " dB");
      REQUIRE(std::fabs(level_db) < 1.5);
    }
  }
}

// A rigid room's RT60 == 0 bands are the unbounded-decay sentinel, so the RIR
// carries the maximal clamped late tail rather than early reflections only.
TEST_CASE("fully-rigid room synthesizes a real late tail instead of early-only silence",
          "[acoustic][rir]") {
  const int sr = 48000;
  ShoeboxRoom rigid;
  rigid.dims = {7.0f, 5.0f, 3.0f};  // walls default-constructed: rigid
  const SourceListener pl{{1.5f, 1.0f, 1.2f}, {5.0f, 4.0f, 1.7f}};

  RirSynthConfig cfg;
  cfg.ism_order = 3;
  // Bounds the otherwise ~60 s (kMaxRt60Seconds) render to keep the test fast;
  // still far past the auto mixing time (~sqrt(V) ms, a few ms here), so it
  // does not itself starve the late tail below the crossover.
  cfg.max_seconds = 0.3f;
  const RirSynthResult res = synthesize_rir(rigid, pl, sr, cfg);
  REQUIRE_FALSE(has_error(res.diagnostics));
  REQUIRE_FALSE(has_code(res.diagnostics, "acoustic.no_late_tail"));
  REQUIRE(res.rir.size() > 0);
  for (float v : res.rir) REQUIRE(std::isfinite(v));

  // The late field now carries the synthesized decay's own energy, so the RIR
  // must no longer equal the early-only IR -- exactly what the old (buggy)
  // empty-late-tail behavior produced.
  const std::vector<ImageSource> images = shoebox_image_sources(rigid, pl, 3);
  const Audio early = synthesize_early_ir(images, sr);
  const size_t n = std::min(res.rir.size(), early.size());
  REQUIRE(n > 0);
  bool matches_early = true;
  for (size_t i = 0; i < n && matches_early; ++i) {
    matches_early = (std::fabs(res.rir[i] - early[i]) < 1e-6f);
  }
  REQUIRE_FALSE(matches_early);

  // The last quarter of the (0.3 s) render, comfortably past any mixing time
  // this small a room can auto-derive (capped at 150 ms) and past the sparse,
  // finite-order early reflections' own natural end -- only the synthesized
  // tail can still be sounding there.
  double late_energy = 0.0;
  const size_t late_from = res.rir.size() * 3 / 4;
  REQUIRE(late_from < res.rir.size());
  for (size_t i = late_from; i < res.rir.size(); ++i) {
    late_energy += static_cast<double>(res.rir[i]) * res.rir[i];
  }
  REQUIRE(late_energy > 0.0);
}

TEST_CASE("synthesize_rir bounds the RIR length to max_seconds", "[acoustic][rir]") {
  const int sr = 48000;
  const ShoeboxRoom room = uniform_room(12.0f, 9.0f, 4.0f, 0.1f);
  const SourceListener pl{{2.0f, 2.0f, 1.2f}, {9.0f, 7.0f, 1.7f}};

  RirSynthConfig cfg;
  cfg.max_seconds = 0.25f;
  const RirSynthResult res = synthesize_rir(room, pl, sr, cfg);
  REQUIRE_FALSE(has_error(res.diagnostics));
  // The synthesized RIR must never exceed the requested cap, and every early and
  // late buffer feeding it is now sized to that same cap up front.
  const auto cap = static_cast<size_t>(std::ceil(cfg.max_seconds * static_cast<float>(sr)));
  REQUIRE(res.rir.size() <= cap);
  for (float v : res.rir) REQUIRE(std::isfinite(v));
}

TEST_CASE("synthesize_rir preserves early reflections past the late tail", "[acoustic][rir]") {
  // A large, highly absorptive room has a short RT60 (short late tail) while a
  // high image-source order keeps producing early reflections well past that
  // tail. Those late-arriving early reflections must survive instead of being
  // crossfaded toward the (already ended) diffuse field and silenced.
  const int sr = 48000;
  const ShoeboxRoom room = uniform_room(40.0f, 30.0f, 15.0f, 0.9f);
  const SourceListener pl{{5.0f, 5.0f, 2.0f}, {35.0f, 25.0f, 2.0f}};
  RirSynthConfig cfg;
  cfg.ism_order = 10;

  const RirSynthResult res = synthesize_rir(room, pl, sr, cfg);
  REQUIRE_FALSE(has_error(res.diagnostics));
  for (float v : res.rir) REQUIRE(std::isfinite(v));

  const std::vector<ImageSource> images = shoebox_image_sources(room, pl, cfg.ism_order);
  const Audio early = synthesize_early_ir(images, sr);
  const ReverbTime rt =
      shoebox_reverb_time(room, cfg.late_model, cfg.air_absorption_enabled ? &cfg.air : nullptr);
  const Audio late = synthesize_late_tail(rt, sr, {});
  const size_t late_n = late.size();
  const size_t early_n = early.size();

  // This configuration must exercise the regressed region (early extends past
  // the late tail); otherwise the test would silently prove nothing.
  REQUIRE(early_n > late_n);
  REQUIRE(res.rir.size() > late_n);

  // Some real early-reflection energy must remain in [late_n, early_n): before
  // the fix this whole span was zeroed by an equal-power crossfade into a tail
  // that had already ended.
  float max_beyond_tail = 0.0f;
  for (size_t i = late_n; i < std::min(res.rir.size(), early_n); ++i) {
    max_beyond_tail = std::max(max_beyond_tail, std::fabs(res.rir[i]));
  }
  REQUIRE(max_beyond_tail > 0.0f);
}

namespace {
// Energy of `window` after isolating a single octave band, using the same
// complementary octave split the synthesizer shapes bands with.
double octave_energy(std::vector<float> window, int band, int sample_rate) {
  octave_band_zero_phase(window, band, kDefaultOctaveBands, sample_rate);
  double e = 0.0;
  for (float s : window) e += static_cast<double>(s) * s;
  return e;
}
}  // namespace

TEST_CASE("early reflections carry per-band material colour", "[acoustic][rir]") {
  // Two rooms whose walls have the SAME per-band beta multiset (bright is the
  // band-reversed absorption of dark), so their broadband RMS reflection gain is
  // identical. A broadband-scalar early IR would therefore render bit-identical
  // early reflections for both; the per-band colourer must instead give the
  // "bright" room more high-octave energy and the "dark" room more low-octave
  // energy in the early-reflection region.
  const int sr = 48000;
  Material dark;  // absorbs highs, reflects lows
  dark.absorption = {0.05f, 0.05f, 0.10f, 0.20f, 0.50f, 0.70f};
  dark.scattering = {0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f};
  Material bright;  // band-reversed: absorbs lows, reflects highs
  bright.absorption = {0.70f, 0.50f, 0.20f, 0.10f, 0.05f, 0.05f};
  bright.scattering = dark.scattering;

  ShoeboxRoom dark_room;
  dark_room.dims = {7.0f, 5.0f, 3.0f};
  for (Material& w : dark_room.walls) w = dark;
  ShoeboxRoom bright_room = dark_room;
  for (Material& w : bright_room.walls) w = bright;

  const SourceListener pl{{1.5f, 1.0f, 1.2f}, {5.0f, 4.0f, 1.7f}};
  RirSynthConfig cfg;
  cfg.ism_order = 3;
  cfg.mixing_time_ms = 40.0f;  // wide pure-early region before the crossover
  cfg.crossfade_ms = 2.0f;
  const Audio dark_rir = synthesize_rir(dark_room, pl, sr, cfg).rir;
  const Audio bright_rir = synthesize_rir(bright_room, pl, sr, cfg).rir;

  // Pure early-reflection window: after the direct arrival, before the crossover
  // begins (samples there are exactly the coloured early IR, no late tail mixed).
  const float direct_dist = length(pl.listener - pl.source);
  const int direct_sample = static_cast<int>(std::lround(direct_dist / kSoundSpeed * sr));
  const int lo = direct_sample + 2;
  const int hi = static_cast<int>(std::lround(0.035f * sr));  // < 40 ms crossover start
  REQUIRE(hi > lo);
  REQUIRE(static_cast<int>(dark_rir.size()) > hi);
  REQUIRE(static_cast<int>(bright_rir.size()) > hi);

  std::vector<float> dark_win(dark_rir.data() + lo, dark_rir.data() + hi);
  std::vector<float> bright_win(bright_rir.data() + lo, bright_rir.data() + hi);

  // Same beta multiset => a broadband-scalar early IR would make these identical.
  bool differs = false;
  for (size_t i = 0; i < dark_win.size() && !differs; ++i) differs = dark_win[i] != bright_win[i];
  REQUIRE(differs);

  // High octave (2-4 kHz, band 5): the bright room reflects highs, the dark room
  // absorbs them.
  REQUIRE(octave_energy(bright_win, 5, sr) > octave_energy(dark_win, 5, sr));
  // Low octave (125 Hz, band 0): the dark room reflects lows, the bright room
  // absorbs them.
  REQUIRE(octave_energy(dark_win, 0, sr) > octave_energy(bright_win, 0, sr));
}

TEST_CASE("synthesize_rir treats max_seconds as an upper bound, not an exact length",
          "[acoustic][rir]") {
  // A short, absorptive room yields a naturally short RIR. A max_seconds far
  // larger than that natural length must NOT zero-pad the output out to the cap
  // (which inflates convolution cost and, near kMaxRirSeconds, is an OOM risk).
  const int sr = 48000;
  const ShoeboxRoom room = uniform_room(6.0f, 4.0f, 3.0f, 0.8f);
  const SourceListener pl{{1.0f, 1.0f, 1.2f}, {5.0f, 3.0f, 1.7f}};

  const RirSynthResult natural = synthesize_rir(room, pl, sr, {/*ism_order=*/3});
  REQUIRE_FALSE(has_error(natural.diagnostics));

  RirSynthConfig cfg;
  cfg.ism_order = 3;
  cfg.max_seconds = 5.0f;  // far larger than the natural length
  const auto cap = static_cast<size_t>(std::ceil(cfg.max_seconds * static_cast<float>(sr)));
  REQUIRE(natural.rir.size() < cap);  // precondition: natural is shorter than the cap

  const RirSynthResult capped = synthesize_rir(room, pl, sr, cfg);
  REQUIRE_FALSE(has_error(capped.diagnostics));
  // Upper-bound semantics: a cap above the natural length leaves the RIR untouched.
  REQUIRE(capped.rir.size() == natural.rir.size());
  REQUIRE(capped.rir.size() < cap);
  // Nothing was truncated, so the clamp diagnostic must not fire.
  REQUIRE_FALSE(has_code(capped.diagnostics, "acoustic.rir_length_clamped"));
}

TEST_CASE("synthesize_rir reports a clamp when max_seconds truncates the early reflections",
          "[acoustic][rir]") {
  // Large, highly-absorptive room: early reflections (high ism order) extend well
  // past the short late tail. A cap between the two truncates the early IR while
  // leaving the late tail untouched, which must still raise rir_length_clamped.
  const int sr = 48000;
  const ShoeboxRoom room = uniform_room(40.0f, 30.0f, 15.0f, 0.9f);
  const SourceListener pl{{5.0f, 5.0f, 2.0f}, {35.0f, 25.0f, 2.0f}};

  RirSynthConfig probe;
  probe.ism_order = 10;
  const std::vector<ImageSource> images = shoebox_image_sources(room, pl, probe.ism_order);
  const Audio early = synthesize_early_ir(images, sr);
  const ReverbTime rt = shoebox_reverb_time(room, probe.late_model,
                                            probe.air_absorption_enabled ? &probe.air : nullptr);
  const Audio late = synthesize_late_tail(rt, sr, {});
  REQUIRE(early.size() > late.size());  // exercise early-past-late truncation

  const size_t cap_samples = (early.size() + late.size()) / 2;
  RirSynthConfig cfg;
  cfg.ism_order = 10;
  cfg.max_seconds = static_cast<float>(cap_samples) / static_cast<float>(sr);
  const RirSynthResult res = synthesize_rir(room, pl, sr, cfg);
  REQUIRE_FALSE(has_error(res.diagnostics));
  REQUIRE(has_code(res.diagnostics, "acoustic.rir_length_clamped"));
  const auto cap = static_cast<size_t>(std::ceil(cfg.max_seconds * static_cast<float>(sr)));
  REQUIRE(res.rir.size() <= cap);
  for (float v : res.rir) REQUIRE(std::isfinite(v));
}

namespace {
ShoeboxRoom preset_room(float length, float width, float height, MaterialPreset preset) {
  ShoeboxRoom room;
  room.dims = {length, width, height};
  for (Material& w : room.walls) w = make_material(preset);
  return room;
}

struct MeasuredRir {
  AcousticParameters params;
  std::vector<float> design;
  std::vector<Diagnostic> diagnostics;
};

MeasuredRir measure_rir(const ShoeboxRoom& room, const SourceListener& pl, int sr,
                        float max_seconds = 0.0f, bool air_absorption = true) {
  RirSynthConfig cfg;
  cfg.max_seconds = max_seconds;
  cfg.air_absorption_enabled = air_absorption;
  RirSynthResult res = synthesize_rir(room, pl, sr, cfg);
  REQUIRE_FALSE(has_error(res.diagnostics));
  AcousticConfig ac;
  ac.n_octave_bands = kDefaultOctaveBands;
  return {AcousticAnalyzer::from_impulse_response(res.rir, ac).parameters(),
          shoebox_reverb_time(room, cfg.late_model, cfg.air_absorption_enabled ? &cfg.air : nullptr)
              .rt60_bands,
          std::move(res.diagnostics)};
}
}  // namespace

TEST_CASE("single-material rooms read back their own per-band RT60", "[acoustic][rir]") {
  // Carpet and curtain span a 20-45x RT60 range across the octaves. With leaky band
  // splits every band above 1 kHz read the 125 Hz decay (carpet 4 kHz: 2.6 s for 0.11 s).
  const SourceListener pl{{1.0f, 1.0f, 1.2f}, {4.5f, 3.2f, 1.2f}};
  const auto preset = GENERATE(MaterialPreset::Carpet, MaterialPreset::Curtain);
  const MeasuredRir m = measure_rir(preset_room(6.5f, 4.8f, 3.0f, preset), pl, 48000);
  const std::vector<float>& got = m.params.rt60_bands;
  REQUIRE(got.size() == m.design.size());
  CAPTURE(got, m.design);
  REQUIRE_THAT(got[0], WithinRel(m.design[0], 0.10f));
  for (size_t b = 4; b < got.size(); ++b) REQUIRE_THAT(got[b], WithinRel(m.design[b], 0.25f));
  // From 500 Hz up every band covers at least half (in log) of its design drop from 125 Hz.
  // The 250 Hz band beside a 3-5x step reads high by construction: its lower third decays
  // toward 125 Hz, and an ideal band split reads it the same (carpet 2.6 s vs 1.9 s design).
  for (size_t b = 2; b < got.size(); ++b) {
    REQUIRE(got[b] < got[0] * std::sqrt(m.design[b] / m.design[0]));
  }
}

TEST_CASE("mixed-material room reads back its per-band RT60", "[acoustic][rir]") {
  ShoeboxRoom room;
  room.dims = {6.5f, 4.8f, 3.0f};
  room.walls[0] = make_material(MaterialPreset::Concrete);
  room.walls[1] = make_material(MaterialPreset::Glass);
  room.walls[2] = make_material(MaterialPreset::Wood);
  room.walls[3] = make_material(MaterialPreset::Curtain);
  room.walls[4] = make_material(MaterialPreset::Carpet);
  room.walls[5] = make_material(MaterialPreset::Wood);
  const MeasuredRir m = measure_rir(room, {{1.0f, 1.0f, 1.2f}, {4.5f, 3.2f, 1.2f}}, 48000);
  CAPTURE(m.params.rt60_bands, m.design);
  for (size_t b = 0; b < m.design.size(); ++b) {
    REQUIRE_THAT(m.params.rt60_bands[b], WithinRel(m.design[b], 0.15f));
  }
}

TEST_CASE("a max_seconds cut inside the longest RT60 is warned and never misread",
          "[acoustic][rir][.][slow]") {
  // A concrete hall cut at 12 s ends its 14-43 s bands on signal. The analyzer used to take
  // the last 10% as noise and report 0.02-0.04 s for every band. A band whose missing energy
  // sits far enough below its fit may still be read, and then it reads the design value.
  const SourceListener pl{{2.0f, 2.0f, 1.5f}, {14.0f, 9.0f, 1.5f}};
  // Geometry-only decays: the air term would shorten the 1-2 kHz bands past the cut.
  const MeasuredRir m = measure_rir(preset_room(24.0f, 16.0f, 12.0f, MaterialPreset::Concrete), pl,
                                    48000, 12.0f, false);
  REQUIRE(has_code(m.diagnostics, "acoustic.rir_tail_truncated"));
  CAPTURE(m.params.rt60_bands, m.design);
  bool any_refused = false;
  for (size_t b = 0; b + 1 < m.design.size(); ++b) {
    const float measured = m.params.rt60_bands[b];
    any_refused = any_refused || std::isnan(measured);
    if (!std::isnan(measured)) REQUIRE_THAT(measured, WithinRel(m.design[b], 0.10f));
  }
  REQUIRE(any_refused);
  // 4 kHz (14 s) is cut 51 dB down, enough for T30.
  REQUIRE_THAT(m.params.rt60_bands.back(), WithinRel(m.design.back(), 0.10f));

  // A cap past every band's RT60 stays silent.
  const MeasuredRir full = measure_rir(preset_room(6.5f, 4.8f, 3.0f, MaterialPreset::Curtain),
                                       {{1.0f, 1.0f, 1.2f}, {4.5f, 3.2f, 1.2f}}, 48000, 4.0f);
  REQUIRE_FALSE(has_code(full.diagnostics, "acoustic.rir_tail_truncated"));
}

namespace {

// Reference room of the receiver-pair cases: 8 x 6 x 3.5 m, uniform absorption.
ShoeboxRoom pair_reference_room(float absorption) {
  return uniform_room(8.0f, 6.0f, 3.5f, absorption);
}

std::vector<float> samples_of(const Audio& audio) {
  return std::vector<float>(audio.data(), audio.data() + audio.size());
}

// Last sample before the crossover ramp: max(mixing time, direct + half fade) - half fade.
int crossover_start(const SourceListener& pl, float mixing_ms, int sr) {
  const int half_xfade = static_cast<int>(std::lround(0.005f * static_cast<float>(sr) * 0.5f));
  const int direct = static_cast<int>(
      std::lround(length(pl.listener - pl.source) / kSoundSpeed * static_cast<float>(sr)));
  const int t_mix = static_cast<int>(std::lround(mixing_ms * 0.001f * static_cast<float>(sr)));
  return std::max(t_mix, direct + half_xfade) - half_xfade;
}

}  // namespace

TEST_CASE("receiver pair straddles the listener across the source direction", "[acoustic][rir]") {
  const SourceListener pl{{2.0f, 3.0f, 1.2f}, {6.0f, 3.0f, 1.5f}};
  // Facing the source (-x), the listener's left is -y.
  const ReceiverPair pair = receiver_pair(pl, 0.5f);
  REQUIRE(pair.left.x == 6.0f);
  REQUIRE(pair.left.y == 2.75f);
  REQUIRE(pair.left.z == 1.5f);
  REQUIRE(pair.right.x == 6.0f);
  REQUIRE(pair.right.y == 3.25f);
  REQUIRE(pair.right.z == 1.5f);

  // A source straight above the listener falls back to f = +x, so left is +y.
  const ReceiverPair above = receiver_pair({{6.0f, 3.0f, 3.0f}, {6.0f, 3.0f, 1.5f}}, 0.5f);
  REQUIRE(above.left.y == 3.25f);
  REQUIRE(above.right.y == 2.75f);

  // Off-axis placements keep both receivers equidistant from the source.
  const SourceListener diag{{1.0f, 1.0f, 1.2f}, {5.0f, 4.0f, 1.7f}};
  const ReceiverPair d = receiver_pair(diag, 1.0f);
  REQUIRE_THAT(length(d.left - diag.source), WithinRel(length(d.right - diag.source), 1e-5f));
  REQUIRE_THAT(length(d.left - d.right), WithinRel(1.0f, 1e-5f));
}

TEST_CASE("receiver pair validation refuses bad spacing and receivers outside the room",
          "[acoustic][rir]") {
  const ShoeboxRoom room = pair_reference_room(0.15f);
  const SourceListener pl{{2.0f, 3.0f, 1.2f}, {6.0f, 3.0f, 1.5f}};
  REQUIRE(validate_receiver_pair(room, pl, 0.5f).empty());
  REQUIRE(validate_receiver_pair(room, pl, 4.0f).empty());
  for (const float spacing : {0.0f, -0.5f, 4.5f, std::numeric_limits<float>::quiet_NaN(),
                              std::numeric_limits<float>::infinity()}) {
    INFO("spacing " << spacing);
    const std::vector<Diagnostic> diags = validate_receiver_pair(room, pl, spacing);
    REQUIRE(has_error(diags));
    REQUIRE(has_code(diags, "acoustic.receiver_spacing_out_of_range"));
  }

  // Listener 0.1 m from the y = 0 wall, facing -x: the left receiver lands at y = -0.15.
  const SourceListener wall{{2.0f, 0.1f, 1.2f}, {6.0f, 0.1f, 1.5f}};
  const std::vector<Diagnostic> diags = validate_receiver_pair(room, wall, 0.5f);
  REQUIRE(diags.size() == 1);
  REQUIRE(diags[0].severity == Diagnostic::Severity::Error);
  REQUIRE(diags[0].code == "acoustic.receiver_outside_room");
  REQUIRE(diags[0].message == "receiver_spacing_m must be finite and in (0, 0.2]");

  const RirPairResult res = synthesize_rir_pair(room, wall, 0.5f, 48000);
  REQUIRE(has_code(res.diagnostics, "acoustic.receiver_outside_room"));
  REQUIRE(res.left.size() == 0);
  REQUIRE(res.right.size() == 0);
}

TEST_CASE("RIR refusals read as the subject the caller spelled and its predicate",
          "[acoustic][rir]") {
  const ShoeboxRoom room = pair_reference_room(0.15f);
  const SourceListener inside{{2.0f, 3.0f, 1.2f}, {6.0f, 3.0f, 1.5f}};

  ShoeboxRoom flat = room;
  flat.dims.length = 0.0f;
  CHECK(first_error_text(validate_shoebox(flat, inside)) ==
        "length_m must be finite and in (0, 10000]");
  CHECK(first_error_text(validate_shoebox(flat, inside, kShoeboxJsFieldNames)) ==
        "lengthM must be finite and in (0, 10000]");
  CHECK(first_error_text(validate_shoebox(room, {{-1.0f, 3.0f, 1.2f}, inside.listener})) ==
        "source.x must be finite and in [0, 8]");
  CHECK(first_error_text(validate_shoebox(room, {inside.source, {6.0f, 3.0f, 4.0f}})) ==
        "listener.z must be finite and in [0, 3.5]");

  const auto config_text = [](void (*edit)(RirSynthConfig&), const RirSynthFieldNames& names) {
    RirSynthConfig config;
    edit(config);
    return first_error_text(validate_rir_synth_config(config, names));
  };
  CHECK(config_text([](RirSynthConfig& c) { c.ism_order = -1; }, kRirSynthFieldNames) ==
        "ism_order must be an integer in [0, 2147483647]");
  CHECK(config_text([](RirSynthConfig& c) { c.max_seconds = 700.0f; }, kRirSynthFieldNames) ==
        "max_sec must be finite and in [0, 600]");
  CHECK(config_text([](RirSynthConfig& c) { c.max_seconds = 700.0f; }, kRirSynthJsFieldNames) ==
        "maxSec must be finite and in [0, 600]");
  CHECK(config_text([](RirSynthConfig& c) { c.mixing_time_ms = -1.0f; }, kRirSynthFieldNames) ==
        "mixing_time_ms must be finite and in [0, 10000]");
  CHECK(config_text([](RirSynthConfig& c) { c.crossfade_ms = 2000.0f; }, kRirSynthFieldNames) ==
        "crossfade_ms must be finite and in [0, 1000]");
  CHECK(
      config_text([](RirSynthConfig& c) { c.air.temperature_c = -300.0f; }, kRirSynthFieldNames) ==
      "air_temperature_c must be finite and greater than -273.15");
  CHECK(config_text([](RirSynthConfig& c) { c.air.humidity_percent = 101.0f; },
                    kRirSynthFieldNames) == "air_humidity_percent must be finite and in [0, 100]");

  CHECK(first_error_text(synthesize_rir(room, inside, 100).diagnostics) ==
        "sample_rate must be an integer in [8000, 384000]");

  CHECK(first_error_text(validate_receiver_pair(room, inside, 5.0f)) ==
        "receiver_spacing_m must be finite and in (0, 4]");
  CHECK(first_error_text(validate_receiver_pair(room, inside, 5.0f, "receiverSpacingM")) ==
        "receiverSpacingM must be finite and in (0, 4]");
  // On the y = 0 wall the pair axis crosses, no spacing keeps both receivers inside.
  const SourceListener on_wall{{2.0f, 0.0f, 1.2f}, {6.0f, 0.0f, 1.5f}};
  CHECK(first_error_text(validate_receiver_pair(room, on_wall, 0.5f)) ==
        "listener.y must be finite and in (0, 6)");
}

TEST_CASE("receiver-pair RIRs match each receiver's mono RIR before the crossover",
          "[acoustic][rir]") {
  const int sr = 48000;
  const ShoeboxRoom room = pair_reference_room(0.15f);
  // The on-axis listener mirrors the two receivers in the room; the off-axis one does not.
  const float listener_y = GENERATE(3.0f, 2.0f);
  const SourceListener pl{{2.0f, 3.0f, 1.2f}, {6.0f, listener_y, 1.5f}};
  const float mixing_ms = GENERATE(0.0f, 40.0f);
  RirSynthConfig cfg;
  cfg.mixing_time_ms = mixing_ms;
  const float effective_mixing_ms = mixing_ms > 0.0f ? mixing_ms : std::sqrt(8.0f * 6.0f * 3.5f);

  const RirPairResult pair = synthesize_rir_pair(room, pl, 0.5f, sr, cfg);
  REQUIRE_FALSE(has_error(pair.diagnostics));
  REQUIRE(pair.left.size() == pair.right.size());
  const ReceiverPair receivers = receiver_pair(pl, 0.5f);
  const std::vector<float> left = samples_of(pair.left);
  const std::vector<float> right = samples_of(pair.right);

  const SourceListener left_pl{pl.source, receivers.left};
  const SourceListener right_pl{pl.source, receivers.right};
  const std::vector<float> mono_l = samples_of(synthesize_rir(room, left_pl, sr, cfg).rir);
  const std::vector<float> mono_r = samples_of(synthesize_rir(room, right_pl, sr, cfg).rir);
  const int t0_l = crossover_start(left_pl, effective_mixing_ms, sr);
  const int t0_r = crossover_start(right_pl, effective_mixing_ms, sr);
  REQUIRE(static_cast<size_t>(t0_l) < std::min(left.size(), mono_l.size()));
  REQUIRE(static_cast<size_t>(t0_r) < std::min(right.size(), mono_r.size()));
  REQUIRE(
      sonare::test::ranges_within_roundoff(left.begin(), left.begin() + t0_l + 1, mono_l.begin()));
  REQUIRE(sonare::test::ranges_within_roundoff(right.begin(), right.begin() + t0_r + 1,
                                               mono_r.begin()));

  // Past the crossover the right tail is not the left one.
  REQUIRE_FALSE(sonare::test::ranges_within_roundoff(
      left.begin() + t0_l + sr / 10, left.begin() + t0_l + sr / 5, right.begin() + t0_l + sr / 10));
}

TEST_CASE("receiver-pair RIRs without a late tail are each receiver's mono RIR",
          "[acoustic][rir]") {
  const int sr = 48000;
  const ShoeboxRoom room = pair_reference_room(0.99f);
  const SourceListener pl{{2.0f, 3.0f, 1.2f}, {6.0f, 3.0f, 1.5f}};
  RirSynthConfig cfg;
  cfg.mixing_time_ms = 65.0f;

  const RirPairResult pair = synthesize_rir_pair(room, pl, 0.5f, sr, cfg);
  REQUIRE_FALSE(has_error(pair.diagnostics));
  REQUIRE(has_code(pair.diagnostics, "acoustic.no_late_tail"));
  const ReceiverPair receivers = receiver_pair(pl, 0.5f);
  const std::vector<float> left = samples_of(pair.left);
  const std::vector<float> right = samples_of(pair.right);
  REQUIRE(left.size() == right.size());

  const std::pair<const std::vector<float>*, decltype(receivers.left)> channels[] = {
      {&left, receivers.left}, {&right, receivers.right}};
  for (const auto& [channel, receiver] : channels) {
    const std::vector<float> mono =
        samples_of(synthesize_rir(room, {pl.source, receiver}, sr, cfg).rir);
    REQUIRE(mono.size() <= channel->size());
    REQUIRE(sonare::test::ranges_within_roundoff(mono.begin(), mono.end(), channel->begin()));
    REQUIRE(std::all_of(channel->begin() + static_cast<std::ptrdiff_t>(mono.size()), channel->end(),
                        [](float v) { return v == 0.0f; }));
  }
}

TEST_CASE("receiver-pair no-tail padding preserves an asymmetric shorter prefix",
          "[acoustic][rir]") {
  ShoeboxRoom room;
  room.dims = {3.0f, 4.0f, 2.5f};
  for (Material& wall : room.walls) wall = uniform_material(0.99f, 0.0f);
  const SourceListener pl{{0.25f, 0.35f, 0.45f}, {2.7f, 3.4f, 2.1f}};
  RirSynthConfig config;
  config.ism_order = 3;
  config.mixing_time_ms = 10000.0f;

  const RirPairResult pair = synthesize_rir_pair(room, pl, 0.5f, 48000, config);
  REQUIRE_FALSE(has_error(pair.diagnostics));
  REQUIRE(has_code(pair.diagnostics, "acoustic.no_late_tail"));
  const ReceiverPair receivers = receiver_pair(pl, 0.5f);
  const std::vector<float> left_mono =
      samples_of(synthesize_rir(room, {pl.source, receivers.left}, 48000, config).rir);
  const std::vector<float> right_mono =
      samples_of(synthesize_rir(room, {pl.source, receivers.right}, 48000, config).rir);
  REQUIRE(left_mono.size() > right_mono.size());
  REQUIRE(pair.left.size() == left_mono.size());
  REQUIRE(pair.right.size() == left_mono.size());
  REQUIRE(
      sonare::test::ranges_within_roundoff(left_mono.begin(), left_mono.end(), pair.left.begin()));
  REQUIRE(sonare::test::ranges_within_roundoff(right_mono.begin(), right_mono.end(),
                                               pair.right.begin()));
  REQUIRE(std::all_of(pair.right.begin() + static_cast<std::ptrdiff_t>(right_mono.size()),
                      pair.right.end(), [](float value) { return value == 0.0f; }));
}

namespace {

// Direct-to-reverberant ratio (dB) of a rendered RIR: the energy inside the direct tap's
// +-12 sample support (wider than the 21-tap kernel's half-width of 10) against everything after
// it.
float measured_drr_db(const Audio& rir, float source_listener_distance, int sr) {
  const int direct = static_cast<int>(
      std::lround(source_listener_distance / kSoundSpeed * static_cast<float>(sr)));
  const int support = 12;
  double direct_energy = 0.0;
  double reverberant_energy = 0.0;
  for (int i = 0; i < static_cast<int>(rir.size()); ++i) {
    const double e = static_cast<double>(rir.data()[i]) * rir.data()[i];
    if (i <= direct + support) {
      if (i >= direct - support) direct_energy += e;
    } else {
      reverberant_energy += e;
    }
  }
  return static_cast<float>(10.0 * std::log10(direct_energy / reverberant_energy));
}

}  // namespace

TEST_CASE("RIR direct-to-reverberant ratio is stable across sample rates and sub-sample distances",
          "[acoustic][rir][drr]") {
  const ShoeboxRoom room = uniform_room(5.0f, 4.0f, 3.0f, 0.2f);
  const Vec3 source{1.0f, 1.0f, 1.5f};

  // Tail level is matched to the early reflections past the direct tap's kernel support, so
  // the ratio is a property of the room. Per-sample tail variance scales as 1/sr and the sample
  // count as sr, so tail energy is rate independent. Bounds: the leakage this guards moved
  // DRR ~1.7 dB; the cross-rate bound is 1.0 dB and the sub-sample bound 0.5 dB.
  SECTION("across 44.1, 48 and 96 kHz") {
    float lo = std::numeric_limits<float>::max();
    float hi = std::numeric_limits<float>::lowest();
    for (int sr : {44100, 48000, 96000}) {
      const SourceListener pl{source, {3.0f, 2.0f, 1.5f}};
      const RirSynthResult res = synthesize_rir(room, pl, sr);
      REQUIRE_FALSE(has_error(res.diagnostics));
      const float drr = measured_drr_db(res.rir, length(pl.listener - pl.source), sr);
      lo = std::min(lo, drr);
      hi = std::max(hi, drr);
    }
    REQUIRE(hi - lo < 1.0f);
  }

  SECTION("across fractional-sample direct distances at 48 kHz") {
    const int sr = 48000;
    const float step = kSoundSpeed / static_cast<float>(sr);  // one sample of path (m)
    float lo = std::numeric_limits<float>::max();
    float hi = std::numeric_limits<float>::lowest();
    for (float frac : {0.0f, 0.25f, 0.5f, 0.75f}) {
      const SourceListener pl{source, {3.0f + frac * step, 2.0f, 1.5f}};
      const RirSynthResult res = synthesize_rir(room, pl, sr);
      REQUIRE_FALSE(has_error(res.diagnostics));
      const float drr = measured_drr_db(res.rir, length(pl.listener - pl.source), sr);
      lo = std::min(lo, drr);
      hi = std::max(hi, drr);
    }
    REQUIRE(hi - lo < 0.5f);
  }
}
