#include "c_api/features_internal.h"
#include "util/constants.h"

namespace {

const std::array<CName, 1> kChromaCqtOptionNames{{{"bins_per_octave", "options.bins_per_octave"}}};
const std::array<CName, 3> kNnlsChromaOptionNames{
    {{"stft_blend_n_fft", "options.stft_blend_n_fft"},
     {"stft_blend_weight", "options.stft_blend_weight"},
     {"hop_length", "options.hop_length"}}};

SonareError fill_chroma_result(const Chroma& chroma, SonareChromaResult* out) {
  out->n_chroma = chroma.n_chroma();
  out->n_frames = chroma.n_frames();
  out->sample_rate = chroma.sample_rate();
  out->hop_length = static_cast<size_t>(chroma.hop_length());

  const size_t total = static_cast<size_t>(chroma.n_chroma()) * chroma.n_frames();
  if (total > 0) {
    std::unique_ptr<float[]> features(new float[total]);
    std::memcpy(features.get(), chroma.data(), total * sizeof(float));
    out->features = release_array(features);
  }

  auto mean = chroma.mean_energy();
  if (!mean.empty()) {
    std::unique_ptr<float[]> mean_out(new float[mean.size()]);
    std::memcpy(mean_out.get(), mean.data(), mean.size() * sizeof(float));
    out->mean_energy = release_array(mean_out);
  }
  return SONARE_OK;
}

// Shared body of the chroma-from-CQT entry points. ChromaCensConfig nests the
// chroma-CQT config under `base`; ChromaCqtConfig is that config.
inline ChromaCqtConfig& chroma_cqt_base(ChromaCqtConfig& config) { return config; }
inline ChromaCqtConfig& chroma_cqt_base(ChromaCensConfig& config) { return config.base; }

template <typename Config, typename Transform>
SonareError run_chroma_cqt_family(const char* name, const float* samples, size_t length,
                                  int sample_rate, size_t hop_length, int n_chroma,
                                  int bins_per_octave, SonareChromaResult* out,
                                  Transform&& transform) {
  SONARE_C_API_ENTRY;
  SONARE_C_ZERO_OUTS(out);
  Config config;
  if (const SonareError err = run_validation([&] {
        with_c_names(kChromaCqtOptionNames, [&] {
          chroma_cqt_base(config) =
              make_chroma_cqt_config(core_length(hop_length), n_chroma, bins_per_octave);
        });
      });
      err != SONARE_OK) {
    return err;
  }
  SONARE_C_REQUIRE_NONNULL(out);

  return run_offline(name, samples, length, sample_rate, [&](const Audio& audio) -> SonareError {
    Chroma chroma = sonare::detail::with_derived_cqt_grid("options.bins_per_octave", "sample_rate",
                                                          [&] { return transform(audio, config); });
    return fill_chroma_result(chroma, out);
  });
}

}  // namespace

// Features - Onset
// ============================================================================

SonareError sonare_onset_strength(const float* samples, size_t length, int sample_rate, int n_fft,
                                  size_t hop_length, int n_mels, float** out, size_t* out_length) {
  SONARE_C_API_ENTRY;
  SONARE_C_ZERO_OUTS(out, out_length);
  SONARE_C_REQUIRE_NONNULL(out);
  SONARE_C_REQUIRE_NONNULL(out_length);

  return run_offline(
      "samples", samples, length, sample_rate, [&](const Audio& audio) -> SonareError {
        MelConfig mel_config;
        mel_config.n_fft = n_fft;
        mel_config.hop_length = core_length(hop_length);
        mel_config.n_mels = n_mels;
        std::vector<float> env = compute_onset_strength(audio, mel_config, OnsetConfig());

        return copy_vector(env, out, out_length);
      });
}

SonareError sonare_onset_strength_multi(const float* samples, size_t length, int sample_rate,
                                        int n_fft, size_t hop_length, int n_mels, int n_bands,
                                        float** out, size_t* out_length, int* out_n_frames) {
  SONARE_C_API_ENTRY;
  SONARE_C_ZERO_OUTS(out, out_length, out_n_frames);
  if (const SonareError err = run_validation([&] { validate_onset_n_bands(n_bands); });
      err != SONARE_OK) {
    return err;
  }
  SONARE_C_REQUIRE_NONNULL(out);
  SONARE_C_REQUIRE_NONNULL(out_length);
  SONARE_C_REQUIRE_NONNULL(out_n_frames);

  return run_offline("samples", samples, length, sample_rate,
                     [&](const Audio& audio) -> SonareError {
                       MelConfig mel_config;
                       mel_config.n_fft = n_fft;
                       mel_config.hop_length = core_length(hop_length);
                       mel_config.n_mels = n_mels;
                       MelSpectrogram mel = MelSpectrogram::compute(audio, mel_config);
                       std::vector<float> env = onset_strength_multi(mel, n_bands, OnsetConfig());

                       *out_n_frames = mel.n_frames();
                       return copy_vector(env, out, out_length);
                     });
}

// Features - Chroma
// ============================================================================

SonareError sonare_chroma(const float* samples, size_t length, int sample_rate, int n_fft,
                          size_t hop_length, SonareChromaResult* out) {
  SONARE_C_API_ENTRY;

  SONARE_C_ZERO_OUTS(out);
  SONARE_C_REQUIRE_NONNULL(out);

  return run_offline("samples", samples, length, sample_rate,
                     [&](const Audio& audio) -> SonareError {
                       ChromaConfig config;
                       config.n_fft = n_fft;
                       config.hop_length = core_length(hop_length);
                       Chroma chroma = Chroma::compute(audio, config);

                       return fill_chroma_result(chroma, out);
                     });
}

void StructTraits<SonareChromaCensOptions>::init_defaults(
    SonareChromaCensOptions* options) noexcept {
  options->struct_size = sizeof(*options);
  options->bins_per_octave = 36;
}

void sonare_chroma_cens_options_init(SonareChromaCensOptions* options) {
  if (options == nullptr) return;
  sonare_c_detail::init_prefix(options, StructTraits<SonareChromaCensOptions>::kReleased[0]);
}

SonareError sonare_chroma_cens(const float* samples, size_t length, int sample_rate,
                               size_t hop_length, int n_chroma,
                               const SonareChromaCensOptions* options, SonareChromaResult* out) {
  SONARE_C_API_ENTRY;
  SONARE_C_ZERO_OUTS(out);
  SonareChromaCensOptions resolved;
  if (const SonareError err =
          resolve_options(&resolved, [&] { return read_struct_or_default(options, "options"); });
      err != SONARE_OK) {
    return err;
  }
  return run_chroma_cqt_family<ChromaCensConfig>(
      "samples", samples, length, sample_rate, hop_length, n_chroma, resolved.bins_per_octave, out,
      [](const Audio& audio, const ChromaCensConfig& config) {
        return chroma_cens(audio, config);
      });
}

void StructTraits<SonareChromaCqtOptions>::init_defaults(SonareChromaCqtOptions* options) noexcept {
  options->struct_size = sizeof(*options);
  options->bins_per_octave = 36;
}

void sonare_chroma_cqt_options_init(SonareChromaCqtOptions* options) {
  if (options == nullptr) return;
  sonare_c_detail::init_prefix(options, StructTraits<SonareChromaCqtOptions>::kReleased[0]);
}

SonareError sonare_chroma_cqt(const float* samples, size_t length, int sample_rate,
                              size_t hop_length, int n_chroma,
                              const SonareChromaCqtOptions* options, SonareChromaResult* out) {
  SONARE_C_API_ENTRY;
  SONARE_C_ZERO_OUTS(out);
  SonareChromaCqtOptions resolved;
  if (const SonareError err =
          resolve_options(&resolved, [&] { return read_struct_or_default(options, "options"); });
      err != SONARE_OK) {
    return err;
  }
  return run_chroma_cqt_family<ChromaCqtConfig>(
      "samples", samples, length, sample_rate, hop_length, n_chroma, resolved.bins_per_octave, out,
      [](const Audio& audio, const ChromaCqtConfig& config) { return chroma_cqt(audio, config); });
}

SonareError sonare_bass_chroma(const float* samples, size_t length, int sample_rate,
                               size_t hop_length, int n_chroma, SonareChromaResult* out) {
  SONARE_C_API_ENTRY;
  SONARE_C_ZERO_OUTS(out);
  BassChromaConfig config;
  config.cqt.hop_length = core_length(hop_length);
  config.n_chroma = n_chroma;
  if (const SonareError err = run_validation([&] { validate_bass_chroma_config(config); });
      err != SONARE_OK) {
    return err;
  }
  SONARE_C_REQUIRE_NONNULL(out);

  return run_offline("samples", samples, length, sample_rate,
                     [&](const Audio& audio) -> SonareError {
                       Chroma chroma = bass_chroma(audio, config);
                       return fill_chroma_result(chroma, out);
                     });
}

void StructTraits<SonareNnlsChromaOptions>::init_defaults(
    SonareNnlsChromaOptions* options) noexcept {
  options->struct_size = sizeof(*options);
  options->enable_stft_blend = 1;
  options->stft_blend_weight = 0.55f;
  options->stft_blend_n_fft = 4096;
  options->hop_length = static_cast<size_t>(constants::kDefaultHopLength);
}

void sonare_nnls_chroma_options_init(SonareNnlsChromaOptions* options) {
  if (options == nullptr) return;
  sonare_c_detail::init_prefix(options, StructTraits<SonareNnlsChromaOptions>::kReleased[0]);
}

SonareError sonare_nnls_chroma(const float* samples, size_t length, int sample_rate,
                               const SonareNnlsChromaOptions* options, float** out,
                               size_t* out_length, int* out_n_frames) {
  SONARE_C_API_ENTRY;
  SONARE_C_ZERO_OUTS(out, out_length, out_n_frames);
  SonareNnlsChromaOptions resolved;
  if (const SonareError err =
          resolve_options(&resolved, [&] { return read_struct_or_default(options, "options"); });
      err != SONARE_OK) {
    return err;
  }
  NnlsChromaConfig config;
  if (const SonareError err = run_validation([&] {
        with_c_names(kNnlsChromaOptionNames, [&] {
          config = NnlsChromaConfig::fast(core_length(resolved.hop_length));
          config.enable_stft_blend = resolved.enable_stft_blend != 0;
          config.stft_blend_weight = resolved.stft_blend_weight;
          config.stft_blend_n_fft = resolved.stft_blend_n_fft;
          validate_nnls_chroma_config(config);
        });
      });
      err != SONARE_OK) {
    return err;
  }
  SONARE_C_REQUIRE_NONNULL(out);
  SONARE_C_REQUIRE_NONNULL(out_length);
  SONARE_C_REQUIRE_NONNULL(out_n_frames);

  return run_offline("samples", samples, length, sample_rate,
                     [&](const Audio& audio) -> SonareError {
                       Chroma chroma = nnls_chroma(audio, config);

                       *out_n_frames = chroma.n_frames();
                       size_t total = static_cast<size_t>(chroma.n_chroma()) * chroma.n_frames();
                       *out_length = total;
                       if (total == 0) return SONARE_OK;
                       std::unique_ptr<float[]> features(new float[total]);
                       std::memcpy(features.get(), chroma.data(), total * sizeof(float));
                       *out = release_array(features);
                       return SONARE_OK;
                     });
}
