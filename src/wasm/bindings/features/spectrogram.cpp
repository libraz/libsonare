/// @file feature_spectrogram.cpp
/// @brief Embind bindings for spectrogram, mel, inverse, and MFCC feature APIs.

#ifdef __EMSCRIPTEN__

#include <limits>

#include "c_api/feature_admission.h"
#include "c_api/feature_input_domains.h"
#include "c_api/inverse_input_domains.h"
#include "c_api/mel_refusal_names.h"
#include "core/spectrum.h"
#include "feature/cqt.h"
#include "feature/inverse.h"
#include "feature/mel_spectrogram.h"
#include "feature/vqt.h"
#include "filters/mel.h"
#include "util/numeric_validation.h"
#include "util/parameter_checks.h"
#include "util/refusal_predicates.h"
#include "wasm/bindings/common/common.h"

namespace {

template <std::size_t N, typename Call>
auto withMelRefusalNames(std::string_view entry, const std::array<sonare_c_detail::CName, N>& names,
                         Call&& call) -> decltype(call()) {
  try {
    return sonare_c_detail::with_c_names(names, call);
  } catch (const sonare::SonareParameterRefusal& refusal) {
    throw sonare_field_spelling::wasm::Spelled(refusal, entry);
  }
}

void validate_positive(int value, const char* arg_name) {
  if (value <= 0) {
    throw WasmRangeError(std::string(arg_name) + " must be an integer in [1, 2147483647]");
  }
}

void validate_sample_rate(int sample_rate) {
  if (sample_rate < sonare::kMinAudioSampleRate || sample_rate > sonare::kMaxAudioSampleRate) {
    throw WasmRangeError("sampleRate " +
                         sonare::util::refusal::integer_range_predicate(
                             sonare::kMinAudioSampleRate, sonare::kMaxAudioSampleRate));
  }
}

/// Validates a JS matrix argument's size against its already domain-checked shape and copies it
/// out. The non-finite element case is deliberately absent: the core transforms this helper feeds
/// reject it themselves, so the rule has a single home shared with every other
/// surface.
std::vector<float> load_validated_matrix(val input, int rows, int frames, const char* data_name) {
  std::size_t expected = 0;
  if (!sonare::numeric::checked_size_product(static_cast<std::size_t>(rows),
                                             static_cast<std::size_t>(frames),
                                             wasmHeapElementCapacity(sizeof(float)), &expected)) {
    throw WasmRangeError("matrix shape exceeds WASM budget");
  }
  const std::size_t actual = wasmFloat32ArrayLength(input, data_name);
  if (expected != actual) {
    throw WasmRangeError(std::string(data_name) + " length must equal rows * nFrames");
  }
  return float32ArrayToVector(input, data_name);
}

std::vector<float> copy_checked_mel_input(const val& input, const char* subject,
                                          std::size_t length) {
  auto data = float32ArrayToVector(input, subject);
  if (data.size() != length) {
    throw WasmRangeError(std::string(subject) + " length changed while copying");
  }
  validate_offline_audio_samples(subject, data.data(), length, 0);
  return data;
}

}  // namespace

// ============================================================================
// Features - Spectrogram
// ============================================================================

// Optional planes are returned only when requested.
val js_stft(val samples, const val& sample_rate_val, const val& n_fft_val,
            const val& hop_length_val, const val& db_val, const val& phase_val) {
  const int sample_rate = sampleRateFromVal(sample_rate_val);
  const int n_fft = formedIntFromVal(n_fft_val, "nFft", kStftNFftDomain, IntegerForm::Even);
  const int hop_length = domainNumberFromVal<int>(hop_length_val, "hopLength", kStftHopDomain);
  const bool with_db = optionalBool(db_val, "db").value_or(false);
  const bool with_phase = optionalBool(phase_val, "phase").value_or(false);
  Audio audio = loadValidatedAudio("samples", samples, sample_rate);

  StftConfig config;
  config.n_fft = n_fft;
  config.hop_length = hop_length;

  Spectrogram spec = Spectrogram::compute(audio, config);

  val out = val::object();
  out.set("nBins", spec.n_bins());
  out.set("nFrames", spec.n_frames());
  out.set("nFft", spec.n_fft());
  out.set("hopLength", spec.hop_length());
  out.set("sampleRate", spec.sample_rate());
  out.set("magnitude", vectorToFloat32Array(spec.magnitude()));
  out.set("power", vectorToFloat32Array(spec.power()));
  if (with_db) out.set("db", vectorToFloat32Array(spec.to_db()));
  if (with_phase) {
    const size_t count = static_cast<size_t>(spec.n_bins()) * spec.n_frames();
    std::vector<float> phase(count);
    spec.phase(phase.data());
    out.set("phase", vectorToFloat32Array(phase));
  }

  return out;
}

val js_istft(val magnitude, const val& n_bins_val, const val& n_frames_val, val phase,
             const val& phase_bins_val, const val& phase_frames_val, const val& n_fft_val,
             const val& hop_length_val, const val& length_samples_val) {
  const int n_bins = domainNumberFromVal<int>(n_bins_val, "nBins",
                                              sonare_c_detail::kInverseSpectrogramExtentDomain);
  const int n_frames = domainNumberFromVal<int>(n_frames_val, "nFrames",
                                                sonare_c_detail::kInverseSpectrogramExtentDomain);
  const int phase_bins = domainNumberFromVal<int>(phase_bins_val, "phase.rows",
                                                  sonare_c_detail::kInverseSpectrogramExtentDomain);
  const int phase_frames = domainNumberFromVal<int>(
      phase_frames_val, "phase.cols", sonare_c_detail::kInverseSpectrogramExtentDomain);
  if (n_bins != phase_bins || n_frames != phase_frames) {
    throw WasmRangeError("magnitude and phase must have the same shape");
  }
  const int n_fft = checkedIntFromVal(n_fft_val, "nFft");
  const size_t hop_length = checkedSizeTFromVal(hop_length_val, "hopLength");
  std::vector<float> magnitude_data =
      load_validated_matrix(magnitude, n_bins, n_frames, "magnitude.data");
  std::vector<float> phase_data =
      load_validated_matrix(phase, phase_bins, phase_frames, "phase.data");

  SonareIstftOptions options;
  sonare_istft_options_init(&options);
  if (!length_samples_val.isUndefined() && !length_samples_val.isNull()) {
    options.length_samples = checkedSizeTFromVal(length_samples_val, "lengthSamples");
    if (options.length_samples == 0) {
      throw WasmRangeError("lengthSamples must not be 0; omit it for the natural length");
    }
  }

  float* data = nullptr;
  size_t length = 0;
  const SonareError err = sonare_istft(elementData(magnitude_data), elementData(phase_data), n_bins,
                                       n_frames, n_fft, hop_length, &options, &data, &length);
  if (err != SONARE_OK) throwCodedCError(err, CErrorReasonMode::kCurrentEntry);
  std::unique_ptr<float, decltype(&sonare_free_floats)> guard(data, sonare_free_floats);
  return vectorToFloat32Array(guard.get(), length);
}

// ============================================================================
// Features - Mel Spectrogram
// ============================================================================

val js_mel_spectrogram(val samples, const val& sample_rate_val, const val& n_fft_val,
                       const val& hop_length_val, const val& n_mels_val, const val& fmin_val,
                       const val& fmax_val, bool htk) {
  const auto length = wasmFloat32ArrayLength(samples, "samples");
  (void)integerNumberFromVal(sample_rate_val, "sampleRate");
  (void)integerNumberFromVal(n_fft_val, "nFft");
  (void)integerNumberFromVal(hop_length_val, "hopLength");
  (void)integerNumberFromVal(n_mels_val, "nMels");
  const float fmin = domainFloatFromVal(fmin_val, "fminHz");
  const float fmax = domainFloatFromVal(fmax_val, "fmaxHz");
  const int sample_rate = sampleRateFromVal(sample_rate_val);

  MelConfig config;
  MelSpectrogram mel = withMelRefusalNames("mel_spectrogram", sonare_c_detail::kMelRangeNames, [&] {
    validate_offline_audio_extent("samples", length, sample_rate);
    auto data = copy_checked_mel_input(samples, "samples", length);
    // The Mel edges answer before the STFT geometry, as the C admission orders them.
    validate_mel_bounds(fmin, fmax, sample_rate);
    config.n_fft = formedIntFromVal(n_fft_val, "nFft", kStftNFftDomain, IntegerForm::Even);
    config.hop_length = domainNumberFromVal<int>(hop_length_val, "hopLength", kStftHopDomain);
    config.n_mels = checkedIntFromVal(n_mels_val, "nMels");
    config.fmin = fmin;
    config.fmax = fmax;
    config.htk = htk;
    sonare_c_detail::admit_forward_mel_config(sample_rate, config);
    const auto audio = Audio::from_vector(std::move(data), sample_rate);
    return MelSpectrogram::compute(audio, config);
  });

  val out = val::object();
  out.set("nMels", mel.n_mels());
  out.set("nFrames", mel.n_frames());
  out.set("sampleRate", mel.sample_rate());
  out.set("hopLength", mel.hop_length());
  out.set("nFft", config.n_fft);
  out.set("fmin", config.fmin);
  out.set("fmax", config.resolved_fmax(mel.sample_rate()));
  out.set("htk", config.htk);
  out.set("isDb", false);

  // Power values
  std::vector<float> power_vec(mel.power_data(), mel.power_data() + mel.n_mels() * mel.n_frames());
  out.set("power", vectorToFloat32Array(power_vec));

  // dB values
  out.set("db", vectorToFloat32Array(mel.to_db()));

  return out;
}

val js_mfcc(val samples, const val& sample_rate_val, const val& n_fft_val,
            const val& hop_length_val, const val& n_mels_val, const val& n_mfcc_val,
            const val& fmin_val, const val& fmax_val, bool htk, const val& lifter_val) {
  const int sample_rate = sampleRateFromVal(sample_rate_val);
  (void)integerNumberFromVal(n_fft_val, "nFft");
  (void)integerNumberFromVal(hop_length_val, "hopLength");
  const int n_mels = checkedIntFromVal(n_mels_val, "nMels");
  const int n_mfcc = checkedIntFromVal(n_mfcc_val, "nMfcc");
  const float fmin = domainFloatFromVal(fmin_val, "fminHz");
  const float fmax = domainFloatFromVal(fmax_val, "fmaxHz");
  const double lifter = numberFromVal(lifter_val, "lifter");

  MelConfig config;
  config.n_mels = n_mels;
  config.fmin = fmin;
  config.fmax = fmax;
  config.htk = htk;

  MelSpectrogram mel = withMelRefusalNames("mfcc", sonare_c_detail::kMelRangeNames, [&] {
    const auto length = wasmFloat32ArrayLength(samples, "samples");
    // The Mel edges answer before the STFT geometry, as the C admission orders them.
    validate_offline_audio_extent("samples", length, sample_rate);
    validate_mel_bounds(fmin, fmax, sample_rate);
    config.n_fft = formedIntFromVal(n_fft_val, "nFft", kStftNFftDomain, IntegerForm::Even);
    config.hop_length = domainNumberFromVal<int>(hop_length_val, "hopLength", kStftHopDomain);
    std::vector<float> data;
    sonare_c_detail::admit_forward_mel(
        length, sample_rate, config,
        [&] { data = copy_checked_mel_input(samples, "samples", length); },
        sonare_c_detail::MfccAdmission{n_mfcc, lifter});
    const auto audio = Audio::from_vector(std::move(data), sample_rate);
    return MelSpectrogram::compute(audio, config);
  });
  const auto narrowed_lifter = static_cast<float>(lifter);
  std::vector<float> mfcc = mel.mfcc(n_mfcc, narrowed_lifter);

  val out = val::object();
  out.set("nMfcc", n_mfcc);
  out.set("nFrames", mel.n_frames());
  out.set("sampleRate", mel.sample_rate());
  out.set("hopLength", mel.hop_length());
  out.set("nFft", config.n_fft);
  out.set("nMels", mel.n_mels());
  out.set("fmin", config.fmin);
  out.set("fmax", config.resolved_fmax(mel.sample_rate()));
  out.set("htk", config.htk);
  out.set("isDb", false);
  out.set("lifter", narrowed_lifter);
  out.set("coefficients", vectorToFloat32Array(mfcc));

  return out;
}

val js_mel_delta(val features, const val& n_features_val, const val& n_frames_val,
                 const val& width_val) {
  const int n_features =
      domainNumberFromVal<int>(n_features_val, "nFeatures", sonare_c_detail::kMelDeltaShapeDomain);
  const int n_frames =
      domainNumberFromVal<int>(n_frames_val, "nFrames", sonare_c_detail::kMelDeltaShapeDomain);
  const int width = checkedIntFromVal(width_val, "width");
  std::vector<float> data = load_validated_matrix(features, n_features, n_frames, "features");
  return vectorToFloat32Array(MelSpectrogram::delta(data.data(), n_features, n_frames, width));
}

val js_reassigned_spectrogram(val samples, const val& sample_rate_val, const val& n_fft_val,
                              const val& hop_length_val, const val& ref_power_val, bool fill_nan) {
  const int sample_rate = sampleRateFromVal(sample_rate_val);
  const int n_fft = checkedIntFromVal(n_fft_val, "nFft");
  const int hop_length = domainNumberFromVal<int>(hop_length_val, "hopLength", kStftHopDomain);
  const float ref_power = checkedFloatFromVal(ref_power_val, "refPower");
  const Audio audio = loadValidatedAudio("samples", samples, sample_rate);
  if (ref_power < 0.0f) {
    throw WasmRangeError("refPower must be at least 0");
  }
  StftConfig config;
  config.n_fft = n_fft;
  config.hop_length = hop_length;
  const ReassignedSpectrogram result = reassigned_spectrogram(audio, config, ref_power, fill_nan);
  const int n_bins = n_fft / 2 + 1;
  val out = val::object();
  out.set("nBins", n_bins);
  out.set("nFrames", static_cast<int>(result.magnitude.size() / static_cast<size_t>(n_bins)));
  out.set("magnitude", vectorToFloat32Array(result.magnitude));
  out.set("times", vectorToFloat32Array(result.times));
  out.set("frequencies", vectorToFloat32Array(result.frequencies));
  return out;
}

/// Copies a C-owned float array into a Float32Array and frees the C copy.
static val takeCFloats(float* data, size_t length) {
  val out = vectorToFloat32Array(data, length);
  sonare_free_floats(data);
  return out;
}

val js_mel_filterbank(const val& sample_rate_val, const val& n_fft_val, const val& n_mels_val,
                      const val& fmin_val, const val& fmax_val, bool htk, const val& norm_val) {
  const int sample_rate = checkedIntFromVal(sample_rate_val, "sampleRate");
  const int n_fft = checkedIntFromVal(n_fft_val, "nFft");
  const int n_mels = checkedIntFromVal(n_mels_val, "nMels");
  SonareMelFilterbankOptions options;
  sonare_mel_filterbank_options_init(&options);
  options.fmin_hz = domainFloatFromVal(fmin_val, "fminHz");
  options.fmax_hz = domainFloatFromVal(fmax_val, "fmaxHz");
  options.htk = htk ? 1 : 0;
  options.norm = checkedIntFromVal(norm_val, "norm");
  float* data = nullptr;
  size_t length = 0;
  int rows = 0;
  int cols = 0;
  const SonareError err =
      sonare_mel_filterbank(sample_rate, n_fft, n_mels, &options, &data, &length, &rows, &cols);
  if (err != SONARE_OK) {
    throwCodedCErrorFlattening(err, "options");
  }
  val out = val::object();
  out.set("data", takeCFloats(data, length));
  out.set("nMels", rows);
  out.set("nBins", cols);
  return out;
}

val js_mel_frequencies(const val& n_mels_val, const val& fmin_val, const val& fmax_val, bool htk) {
  const int n_mels = checkedIntFromVal(n_mels_val, "nMels");
  const float fmin_hz = domainFloatFromVal(fmin_val, "fminHz");
  const float fmax_hz = domainFloatFromVal(fmax_val, "fmaxHz");
  float* data = nullptr;
  size_t length = 0;
  const SonareError err =
      sonare_mel_frequencies(n_mels, fmin_hz, fmax_hz, htk ? 1 : 0, &data, &length);
  if (err != SONARE_OK) {
    throwCodedCError(err);
  }
  return takeCFloats(data, length);
}

// Inverse: Mel power spectrogram [n_mels x n_frames] -> STFT magnitude spectrogram
// [(n_fft/2 + 1) x n_frames]. Mirrors feature::mel_to_stft.
//
// hop_length is intentionally absent: feature::mel_to_stft does not consume it.
val js_mel_to_stft(val mel_power, const val& n_mels_val, const val& n_frames_val,
                   const val& sample_rate_val, const val& n_fft_val, const val& fmin_val,
                   const val& fmax_val, bool htk) {
  const int n_mels = checkedIntFromVal(n_mels_val, "power.rows");
  const int n_frames = checkedIntFromVal(n_frames_val, "power.cols");
  const int sample_rate = checkedIntFromVal(sample_rate_val, "sampleRate");
  const int n_fft = checkedIntFromVal(n_fft_val, "nFft");
  const float fmin = domainFloatFromVal(fmin_val, "fminHz");
  const float fmax = domainFloatFromVal(fmax_val, "fmaxHz");
  const auto length = wasmFloat32ArrayLength(mel_power, "power");

  MelConfig config;
  config.n_fft = n_fft;
  config.n_mels = n_mels;
  config.fmin = fmin;
  config.fmax = fmax;
  config.htk = htk;

  std::vector<float> stft =
      withMelRefusalNames("mel_to_stft", sonare_c_detail::kMelInverseNames, [&] {
        sonare_c_detail::admit_inverse_mel(sonare_c_detail::MelInverseKind::kStft, length, n_mels,
                                           n_frames, sample_rate, config);
        const auto data = float32ArrayToVector(mel_power, "power");
        return mel_to_stft(data.data(), n_mels, n_frames, config, sample_rate);
      });

  val out = val::object();
  out.set("nBins", n_fft / 2 + 1);
  out.set("nFrames", n_frames);
  out.set("magnitude", vectorToFloat32Array(stft));
  return out;
}

// Inverse: Mel power spectrogram -> audio via Griffin-Lim. Mirrors
// feature::mel_to_audio.
val js_mel_to_audio(val mel_power, const val& n_mels_val, const val& n_frames_val,
                    const val& sample_rate_val, const val& n_fft_val, const val& hop_length_val,
                    const val& fmin_val, const val& fmax_val, const val& n_iter_val, bool htk) {
  const int n_mels = checkedIntFromVal(n_mels_val, "power.rows");
  const int n_frames = checkedIntFromVal(n_frames_val, "power.cols");
  const int sample_rate = checkedIntFromVal(sample_rate_val, "sampleRate");
  const int n_fft = checkedIntFromVal(n_fft_val, "nFft");
  const int hop_length = checkedIntFromVal(hop_length_val, "hopLength");
  const int n_iter = checkedIntFromVal(n_iter_val, "nIter");
  const float fmin = domainFloatFromVal(fmin_val, "fminHz");
  const float fmax = domainFloatFromVal(fmax_val, "fmaxHz");
  const auto length = wasmFloat32ArrayLength(mel_power, "power");

  MelConfig config;
  config.n_fft = n_fft;
  config.hop_length = hop_length;
  config.n_mels = n_mels;
  config.fmin = fmin;
  config.fmax = fmax;
  config.htk = htk;

  Audio result = withMelRefusalNames("mel_to_audio", sonare_c_detail::kMelInverseNames, [&] {
    sonare_c_detail::admit_inverse_mel(sonare_c_detail::MelInverseKind::kMelAudio, length, n_mels,
                                       n_frames, sample_rate, config, n_iter);
    const auto data = float32ArrayToVector(mel_power, "power");
    return mel_to_audio(data.data(), n_mels, n_frames, config, n_iter, sample_rate);
  });
  return vectorToFloat32Array(result.data(), result.size());
}

val js_griffin_lim(val magnitude, const val& n_bins_val, const val& n_frames_val,
                   const val& sample_rate_val, const val& n_fft_val, const val& hop_length_val,
                   const val& n_iter_val, const val& momentum_val) {
  const int n_bins = domainNumberFromVal<int>(n_bins_val, "nBins",
                                              sonare_c_detail::kInverseSpectrogramExtentDomain);
  const int n_frames = domainNumberFromVal<int>(n_frames_val, "power.cols",
                                                sonare_c_detail::kInverseSpectrogramExtentDomain);
  const int sample_rate = checkedIntFromVal(sample_rate_val, "sampleRate");
  const int n_fft = checkedIntFromVal(n_fft_val, "nFft");
  const int hop_length = resynthesisHopFromVal(hop_length_val);
  const int n_iter =
      domainNumberFromVal<int>(n_iter_val, "nIter", sonare_c_detail::kGriffinLimIterationsDomain);
  const float momentum = checkedFloatFromVal(momentum_val, "momentum");
  validate_sample_rate(sample_rate);
  std::vector<float> data = load_validated_matrix(magnitude, n_bins, n_frames, "magnitude");
  if (n_bins != n_fft / 2 + 1 || momentum < 0.0f || momentum >= 1.0f) {
    throw WasmRangeError("invalid shape or options");
  }
  GriffinLimConfig config;
  config.n_iter = n_iter;
  config.momentum = momentum;
  const Audio result =
      griffin_lim(data.data(), n_bins, n_frames, n_fft, hop_length, sample_rate, config);
  return vectorToFloat32Array(result.data(), result.size());
}

// Inverse: MFCC matrix [n_mfcc x n_frames] -> Mel power spectrogram.
// Mirrors feature::mfcc_to_mel.
val js_mfcc_to_mel(val mfcc, const val& n_mfcc_val, const val& n_frames_val, const val& n_mels_val,
                   const val& lifter_val) {
  const int n_mfcc = checkedIntFromVal(n_mfcc_val, "nMfcc");
  const int n_frames = checkedIntFromVal(n_frames_val, "nFrames");
  const int n_mels = checkedIntFromVal(n_mels_val, "nMels");
  const double lifter = numberFromVal(lifter_val, "lifter");
  const auto length = wasmFloat32ArrayLength(mfcc, "coefficients");

  std::vector<float> mel =
      withMelRefusalNames("mfcc_to_mel", sonare_c_detail::kMelInverseNames, [&] {
        std::vector<float> data;
        sonare_c_detail::admit_mfcc_to_mel(length, n_mfcc, n_frames, n_mels, lifter, [&] {
          data = copy_checked_mel_input(mfcc, "coefficients", length);
        });
        return mfcc_to_mel(data.data(), n_mfcc, n_frames, n_mels, static_cast<float>(lifter));
      });

  val out = val::object();
  out.set("nMels", n_mels);
  out.set("nFrames", n_frames);
  out.set("power", vectorToFloat32Array(mel));
  return out;
}

// Inverse: MFCC matrix -> audio via Griffin-Lim. Mirrors feature::mfcc_to_audio.
val js_mfcc_to_audio(val mfcc, const val& n_mfcc_val, const val& n_frames_val,
                     const val& n_mels_val, const val& sample_rate_val, const val& n_fft_val,
                     const val& hop_length_val, const val& fmin_val, const val& fmax_val,
                     const val& n_iter_val, bool htk, const val& lifter_val) {
  const int n_mfcc = checkedIntFromVal(n_mfcc_val, "nMfcc");
  const int n_frames = checkedIntFromVal(n_frames_val, "nFrames");
  const int n_mels = checkedIntFromVal(n_mels_val, "nMels");
  const int sample_rate = checkedIntFromVal(sample_rate_val, "sampleRate");
  const int n_fft = checkedIntFromVal(n_fft_val, "nFft");
  const int hop_length = checkedIntFromVal(hop_length_val, "hopLength");
  const int n_iter = checkedIntFromVal(n_iter_val, "nIter");
  const float fmin = domainFloatFromVal(fmin_val, "fminHz");
  const float fmax = domainFloatFromVal(fmax_val, "fmaxHz");
  const double lifter = numberFromVal(lifter_val, "lifter");
  const auto length = wasmFloat32ArrayLength(mfcc, "coefficients");

  MelConfig config;
  config.n_fft = n_fft;
  config.hop_length = hop_length;
  config.n_mels = n_mels;
  config.fmin = fmin;
  config.fmax = fmax;
  config.htk = htk;

  Audio result = withMelRefusalNames("mfcc_to_audio", sonare_c_detail::kMelInverseNames, [&] {
    std::vector<float> data;
    sonare_c_detail::admit_inverse_mel(
        sonare_c_detail::MelInverseKind::kMfccAudio, length, n_mfcc, n_frames, sample_rate, config,
        n_iter, lifter, [&] { data = copy_checked_mel_input(mfcc, "coefficients", length); });
    return mfcc_to_audio(data.data(), n_mfcc, n_frames, config, n_iter, sample_rate,
                         static_cast<float>(lifter));
  });
  return vectorToFloat32Array(result.data(), result.size());
}

val js_cqt_to_audio(val magnitude, const val& n_bins_val, const val& n_frames_val,
                    const val& sample_rate_val, const val& hop_length_val, const val& fmin_val,
                    const val& bins_per_octave_val, const val& n_iter_val) {
  const int n_bins = domainNumberFromVal<int>(n_bins_val, "nBins", kCqtCountDomain);
  const int n_frames = domainNumberFromVal<int>(n_frames_val, "nFrames",
                                                sonare_c_detail::kInverseSpectrogramExtentDomain);
  const int sample_rate = checkedIntFromVal(sample_rate_val, "sampleRate");
  const int hop_length = checkedIntFromVal(hop_length_val, "hopLength");
  const int bins_per_octave = checkedIntFromVal(bins_per_octave_val, "binsPerOctave");
  const int n_iter =
      domainNumberFromVal<int>(n_iter_val, "nIter", sonare_c_detail::kGriffinLimIterationsDomain);
  const float fmin = checkedFloatFromVal(fmin_val, "fminHz");
  validate_sample_rate(sample_rate);
  std::vector<float> data = load_validated_matrix(magnitude, n_bins, n_frames, "magnitude");
  validate_positive(hop_length, "hopLength");
  validate_positive(bins_per_octave, "binsPerOctave");
  validate_cqt_fmin(fmin);
  CqtConfig config;
  config.hop_length = hop_length;
  config.fmin = fmin;
  config.n_bins = n_bins;
  config.bins_per_octave = bins_per_octave;
  const Audio result = sonare::util::check::with_camel_paths(
      [&] {
        return sonare::detail::with_fixed_filter_scale(
            {"fmin", "bins_per_octave"}, "sample_rate", [&] {
              return griffinlim_cqt(data.data(), n_bins, n_frames, config, sample_rate, n_iter);
            });
      },
      kCqtRequestKeys);
  return vectorToFloat32Array(result.data(), result.size());
}

val js_vqt_to_audio(val magnitude, const val& n_bins_val, const val& n_frames_val,
                    const val& sample_rate_val, const val& hop_length_val, const val& fmin_val,
                    const val& bins_per_octave_val, const val& gamma_val, const val& n_iter_val) {
  const int n_bins = domainNumberFromVal<int>(n_bins_val, "nBins", kCqtCountDomain);
  const int n_frames = domainNumberFromVal<int>(n_frames_val, "nFrames",
                                                sonare_c_detail::kInverseSpectrogramExtentDomain);
  const int sample_rate = checkedIntFromVal(sample_rate_val, "sampleRate");
  const int hop_length = checkedIntFromVal(hop_length_val, "hopLength");
  const int bins_per_octave = checkedIntFromVal(bins_per_octave_val, "binsPerOctave");
  const int n_iter =
      domainNumberFromVal<int>(n_iter_val, "nIter", sonare_c_detail::kGriffinLimIterationsDomain);
  const float fmin = checkedFloatFromVal(fmin_val, "fminHz");
  validate_sample_rate(sample_rate);
  std::vector<float> data = load_validated_matrix(magnitude, n_bins, n_frames, "magnitude");
  validate_positive(hop_length, "hopLength");
  validate_positive(bins_per_octave, "binsPerOctave");
  validate_cqt_fmin(fmin);
  VqtConfig config;
  config.hop_length = hop_length;
  config.fmin = fmin;
  config.n_bins = n_bins;
  config.bins_per_octave = bins_per_octave;
  // Absent is the C ABI's NaN, the ERB-derived automatic bandwidth.
  config.gamma = optionalDomainValue<float>(gamma_val, "gamma", kVqtGammaDomain)
                     .value_or(std::numeric_limits<float>::quiet_NaN());
  const Audio result = sonare::util::check::with_camel_paths(
      [&] {
        return sonare::detail::with_fixed_filter_scale(
            {"fmin", "bins_per_octave", "gamma"}, "sample_rate", [&] {
              return griffinlim_vqt(data.data(), n_bins, n_frames, config, sample_rate, n_iter);
            });
      },
      kCqtRequestKeys);
  return vectorToFloat32Array(result.data(), result.size());
}

void registerFeatureSpectrogramBindings() {
  function("stft", &js_stft);
  function("istft", &js_istft);
  function("melSpectrogram", &js_mel_spectrogram);
  function("mfcc", &js_mfcc);
  function("melDelta", &js_mel_delta);
  function("melFilterbank", &js_mel_filterbank);
  function("melFrequencies", &js_mel_frequencies);
  function("reassignedSpectrogram", &js_reassigned_spectrogram);
  function("melToStft", &js_mel_to_stft);
  function("melToAudio", &js_mel_to_audio);
  function("griffinLim", &js_griffin_lim);
  function("mfccToMel", &js_mfcc_to_mel);
  function("mfccToAudio", &js_mfcc_to_audio);
  function("cqtToAudio", &js_cqt_to_audio);
  function("vqtToAudio", &js_vqt_to_audio);
}

#endif  // __EMSCRIPTEN__
