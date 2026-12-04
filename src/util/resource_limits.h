#pragma once

/// @file resource_limits.h
/// @brief Shared limits for caller-controlled offline resource expansion.

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>

#include "util/numeric_validation.h"

namespace sonare::resource {

/// Maximum number of float samples accepted by one offline audio operation.
inline constexpr std::size_t kMaxOfflineAudioSamples = 500'000'000;
/// Peak memory budget for an engine-owned offline bounce/freeze result. One
/// constant serves both the 64-bit host and WASM, so it is sized for wasm32's
/// practical heap inside a 4 GiB address space, not for the host.
inline constexpr std::size_t kMaxEngineOfflinePeakBytes = 1024u * 1024u * 1024u;
/// Full-size float copies a bounce holds at once: planar, interleaved, and the
/// caller-owned result. Dither adds one, because dither() copies its input into
/// a new buffer while the interleaved source it was built from is still live.
inline constexpr std::size_t kEngineBounceLiveFloatCopies = 3u;
inline constexpr std::size_t kEngineBounceDitherLiveFloatCopies = 4u;

/// Budget for a synthesized acoustic RIR helper's simultaneously live,
/// full-length float sample storage. This is not a whole-process RSS ceiling:
/// retained RIRs in callers such as RoomReverb/RoomMorph and bounded metadata
/// remain additive.
inline constexpr std::size_t kMaxAcousticRirPeakBytes = 256u * 1024u * 1024u;
inline constexpr std::size_t acoustic_sample_capacity(std::size_t live_buffers) noexcept {
  return live_buffers == 0u || live_buffers > kMaxAcousticRirPeakBytes / sizeof(float)
             ? 0u
             : kMaxAcousticRirPeakBytes / (live_buffers * sizeof(float));
}

inline constexpr std::size_t kAcousticRirMonoLiveFloatBuffers = 5u;
inline constexpr std::size_t kAcousticLateTailPairLiveFloatBuffers = 6u;
inline constexpr std::size_t kAcousticRirPairLiveFloatBuffers = 9u;
inline constexpr std::size_t kMaxAcousticRirSamples =
    acoustic_sample_capacity(kAcousticRirMonoLiveFloatBuffers);
inline constexpr std::size_t kMaxAcousticLateTailPairSamples =
    acoustic_sample_capacity(kAcousticLateTailPairLiveFloatBuffers);
inline constexpr std::size_t kMaxAcousticRirPairSamples =
    acoustic_sample_capacity(kAcousticRirPairLiveFloatBuffers);
static_assert(kMaxAcousticRirSamples * kAcousticRirMonoLiveFloatBuffers * sizeof(float) <=
                  kMaxAcousticRirPeakBytes,
              "mono acoustic RIR sample capacity must fit the float-storage budget");
static_assert((kMaxAcousticRirSamples + 1u) * kAcousticRirMonoLiveFloatBuffers * sizeof(float) >
                  kMaxAcousticRirPeakBytes,
              "mono acoustic RIR sample capacity must be the maximal integral floor");
static_assert(kMaxAcousticLateTailPairSamples * kAcousticLateTailPairLiveFloatBuffers *
                      sizeof(float) <=
                  kMaxAcousticRirPeakBytes,
              "pair late-tail sample capacity must fit the float-storage budget");
static_assert((kMaxAcousticLateTailPairSamples + 1u) * kAcousticLateTailPairLiveFloatBuffers *
                      sizeof(float) >
                  kMaxAcousticRirPeakBytes,
              "pair late-tail sample capacity must be the maximal integral floor");
static_assert(kMaxAcousticRirPairSamples * kAcousticRirPairLiveFloatBuffers * sizeof(float) <=
                  kMaxAcousticRirPeakBytes,
              "pair RIR sample capacity must fit the float-storage budget");
static_assert((kMaxAcousticRirPairSamples + 1u) * kAcousticRirPairLiveFloatBuffers * sizeof(float) >
                  kMaxAcousticRirPeakBytes,
              "pair RIR sample capacity must be the maximal integral floor");
static_assert(kMaxAcousticRirSamples == 13'421'772u &&
                  kMaxAcousticLateTailPairSamples == 11'184'810u &&
                  kMaxAcousticRirPairSamples == 7'456'540u,
              "acoustic sample capacities changed; update the documented limits");
static_assert(kMaxAcousticRirSamples <= static_cast<std::size_t>(std::numeric_limits<int>::max()) &&
                  kMaxAcousticLateTailPairSamples <=
                      static_cast<std::size_t>(std::numeric_limits<int>::max()) &&
                  kMaxAcousticRirPairSamples <=
                      static_cast<std::size_t>(std::numeric_limits<int>::max()),
              "acoustic sample capacities must fit synthesis loop indices");

/// Upper bound for caller-controlled iterative phase reconstruction.
inline constexpr int kMaxGriffinLimIterations = 256;

/// Maximum MIDI expansion performed by one project export operation.
inline constexpr std::size_t kMaxProjectMidiExportEvents = 1'000'000;
inline constexpr std::size_t kMaxMidiExportLoopIterations = 1'000'000;

/// Meter-spectrum allocations include result arrays, FFT work/config storage,
/// a windowed frame, complex bins, and a double-precision power accumulator.
struct SpectrumResourceLimits {
  std::size_t max_fft_size;
  std::size_t max_bins;
  std::size_t max_peak_bytes;
};

inline constexpr SpectrumResourceLimits kDefaultSpectrumResourceLimits{
    4u * 1024u * 1024u,       // 4M-point FFT; well above normal metering use
    2u * 1024u * 1024u + 1u,  // real-FFT bins for the limit above
    256u * 1024u * 1024u,     // conservative live working-set ceiling
};

struct AcousticBandResourceLimits {
  std::size_t max_octave_bands;
  std::size_t max_third_octave_bands;
};

inline constexpr AcousticBandResourceLimits kDefaultAcousticBandResourceLimits{
    64u,   // physically useful octave bands are far fewer at supported rates
    128u,  // likewise for third-octave analysis
};

// Where bytes are gated first (project_from_json, make_insert) and max_string_bytes >=
// max_json_bytes, the string-byte axis refuses nothing the byte gate admits, because the parser
// charges only decoded key and value bytes; it gates alone for a direct parse_with_limits caller.
struct ProjectImportResourceLimits {
  std::size_t max_json_bytes;
  std::size_t max_json_nodes;
  std::size_t max_entities;
  std::size_t max_string_bytes;
  std::size_t max_decoded_payload_bytes;
};

inline constexpr ProjectImportResourceLimits kDefaultProjectImportResourceLimits{
    64u * 1024u * 1024u,  // encoded document
    2'000'000u,           // objects, arrays, and scalar values
    1'000'000u,           // cumulative array elements decoded as entities
    64u * 1024u * 1024u,  // cumulative decoded JSON keys and string values
    32u * 1024u * 1024u,  // cumulative sidecar and SysEx payload bytes
};

struct MidiImportResourceLimits {
  std::size_t max_file_bytes;
  std::size_t max_tracks;
  std::size_t max_events;
  std::size_t max_metadata_bytes;
  std::size_t max_sysex_bytes;
};

inline constexpr MidiImportResourceLimits kDefaultMidiImportResourceLimits{
    64u * 1024u * 1024u,  // encoded SMF / MIDI Clip File
    4096u,                // data + conductor tracks
    1'000'000u,           // channel, tempo, signature, marker, and SysEx events
    16u * 1024u * 1024u,  // copied names / text / lyrics / cue points
    32u * 1024u * 1024u,  // copied SysEx payload bytes
};

/// A project-installed MIDI event must survive project JSON serialization and
/// deserialization. This is an explicit product policy, independent of the
/// raw parser's one-million-event ceiling and deliberately not derived from a
/// fraction of the JSON node budget.
inline constexpr std::size_t kMaxProjectMidiImportEvents = 250'000u;
static_assert(kMaxProjectMidiImportEvents == 250'000u,
              "project MIDI import cap must remain 250,000 events");

inline constexpr MidiImportResourceLimits kProjectMidiImportResourceLimits{
    kDefaultMidiImportResourceLimits.max_file_bytes,
    kDefaultMidiImportResourceLimits.max_tracks,
    kMaxProjectMidiImportEvents,
    kDefaultMidiImportResourceLimits.max_metadata_bytes,
    kDefaultMidiImportResourceLimits.max_sysex_bytes,
};

/// Returns the exact padded Base64 byte count, or SIZE_MAX when the result
/// cannot be represented in size_t. The split quotient/remainder arithmetic is
/// intentional: neither the input nor an intermediate `decoded + 2` can wrap.
inline constexpr std::size_t base64_encoded_size(std::size_t decoded_bytes) noexcept {
  constexpr std::size_t kMax = std::numeric_limits<std::size_t>::max();
  const std::size_t full_groups = decoded_bytes / 3u;
  const std::size_t remainder = decoded_bytes % 3u;
  if (full_groups > kMax / 4u) return kMax;
  const std::size_t encoded_full_groups = full_groups * 4u;
  if (remainder != 0u && encoded_full_groups > kMax - 4u) return kMax;
  return encoded_full_groups + (remainder != 0u ? 4u : 0u);
}

// A raw MIDI SysEx payload and a project sidecar/SysEx payload share the
// 32-MiB decoded ceiling. Their Base64 representation therefore fits inside
// both project persistence byte budgets before document overhead is counted;
// the exact aggregate document check remains the import preflight.
inline constexpr std::size_t kMaxMidiPayloadBase64Bytes =
    base64_encoded_size(kDefaultMidiImportResourceLimits.max_sysex_bytes);
inline constexpr std::size_t kMaxProjectPayloadBase64Bytes =
    base64_encoded_size(kDefaultProjectImportResourceLimits.max_decoded_payload_bytes);
static_assert(kMaxMidiPayloadBase64Bytes <= kDefaultProjectImportResourceLimits.max_string_bytes,
              "raw MIDI SysEx payload must fit the project string-byte budget");
static_assert(kMaxMidiPayloadBase64Bytes <= kDefaultProjectImportResourceLimits.max_json_bytes,
              "raw MIDI SysEx payload must fit the project JSON-byte budget");
static_assert(kMaxProjectPayloadBase64Bytes <= kDefaultProjectImportResourceLimits.max_string_bytes,
              "project decoded payload must fit the project string-byte budget");
static_assert(kMaxProjectPayloadBase64Bytes <= kDefaultProjectImportResourceLimits.max_json_bytes,
              "project decoded payload must fit the project JSON-byte budget");

// Static proof for the current project encoder's worst imported shape. The
// first line counts the fixed empty-project walk (25 + 9 nodes), one 36-node
// source/track/clip group per possible imported track, seven conservative
// nodes per MIDI event, and the enclosing MIDI content node. The second line
// counts the two fixed arrays, three entities per imported track, and one
// entity per MIDI event. Keep these assertions next to the policy constants so
// an encoder-field change must revisit the import budget explicitly.
inline constexpr std::size_t kProjectImportWorstJsonNodes =
    25u + 9u + 36u * kDefaultMidiImportResourceLimits.max_tracks +
    7u * kMaxProjectMidiImportEvents + 1u;
inline constexpr std::size_t kProjectImportWorstEntities =
    2u + 3u * kDefaultMidiImportResourceLimits.max_tracks + kMaxProjectMidiImportEvents;
static_assert(kProjectImportWorstJsonNodes <= kDefaultProjectImportResourceLimits.max_json_nodes,
              "project MIDI import worst-case JSON nodes exceed the persistence budget");
static_assert(kProjectImportWorstEntities <= kDefaultProjectImportResourceLimits.max_entities,
              "project MIDI import worst-case entities exceed the persistence budget");

/// Default file-size ceiling used by the general audio-file loaders.
inline constexpr std::size_t kMaxAudioFileBytes = 500u * 1024u * 1024u;

/// SoundFont parsing budgets. The peak estimate counts the caller-owned input
/// bytes plus the decoded float sample pool, which is the dominant expansion.
struct Sf2ResourceLimits {
  std::size_t max_file_bytes;
  std::size_t max_sample_points;
  std::size_t max_peak_bytes;
  std::size_t max_table_records;
};

inline constexpr Sf2ResourceLimits kDefaultSf2ResourceLimits{
    256u * 1024u * 1024u,  // input SF2 bytes
    64u * 1024u * 1024u,   // decoded sample points (256 MiB as float)
    512u * 1024u * 1024u,  // input + decoded float sample pool
    65'536u,               // one pdta table (indices are uint16_t)
};

struct EngineOfflineLimits {
  std::size_t max_total_samples;
  std::size_t max_peak_bytes;
};

inline constexpr EngineOfflineLimits kDefaultEngineOfflineLimits{kMaxOfflineAudioSamples,
                                                                 kMaxEngineOfflinePeakBytes};

inline bool bounded_accumulate(std::size_t additional, std::size_t limit,
                               std::size_t* total) noexcept {
  if (total == nullptr) return false;
  std::size_t next = 0;
  if (!numeric::checked_add(*total, additional, &next) || next > limit) return false;
  *total = next;
  return true;
}

inline bool spectrum_shape_fits(
    int n_fft, const SpectrumResourceLimits& limits = kDefaultSpectrumResourceLimits) noexcept {
  if (n_fft <= 0) return false;
  const std::size_t fft_size = static_cast<std::size_t>(n_fft);
  const std::size_t bins = fft_size / 2u + 1u;
  if (fft_size > limits.max_fft_size || bins > limits.max_bins) return false;

  std::size_t peak_bytes = 0;
  const auto add_array = [&](std::size_t count, std::size_t element_bytes,
                             std::size_t copies) noexcept {
    std::size_t bytes = 0;
    if (!numeric::checked_size_product(count, element_bytes, limits.max_peak_bytes, &bytes) ||
        !numeric::checked_size_product(bytes, copies, limits.max_peak_bytes, &bytes)) {
      return false;
    }
    return bounded_accumulate(bytes, limits.max_peak_bytes, &peak_bytes);
  };
  // frame + cached window; three conservative KissFFT complex work/config
  // buffers; result frequency/magnitude/power/db; output bins; power accumulator.
  return add_array(fft_size, sizeof(float), 2u) && add_array(fft_size, sizeof(float) * 2u, 3u) &&
         add_array(bins, sizeof(float), 4u) && add_array(bins, sizeof(float) * 2u, 1u) &&
         add_array(bins, sizeof(double), 1u);
}

inline bool acoustic_band_counts_fit(
    int octave_bands, int third_octave_bands,
    const AcousticBandResourceLimits& limits = kDefaultAcousticBandResourceLimits) noexcept {
  return octave_bands >= 0 && third_octave_bands >= 0 &&
         static_cast<std::size_t>(octave_bands) <= limits.max_octave_bands &&
         static_cast<std::size_t>(third_octave_bands) <= limits.max_third_octave_bands;
}

inline bool project_document_fits(
    std::size_t json_bytes, std::size_t nodes, std::size_t entities, std::size_t string_bytes,
    std::size_t decoded_payload_bytes,
    const ProjectImportResourceLimits& limits = kDefaultProjectImportResourceLimits) noexcept {
  return json_bytes <= limits.max_json_bytes && nodes <= limits.max_json_nodes &&
         entities <= limits.max_entities && string_bytes <= limits.max_string_bytes &&
         decoded_payload_bytes <= limits.max_decoded_payload_bytes;
}

inline bool midi_import_shape_fits(
    std::size_t file_bytes, std::size_t tracks, std::size_t events, std::size_t metadata_bytes,
    std::size_t sysex_bytes,
    const MidiImportResourceLimits& limits = kDefaultMidiImportResourceLimits) noexcept {
  return file_bytes <= limits.max_file_bytes && tracks <= limits.max_tracks &&
         events <= limits.max_events && metadata_bytes <= limits.max_metadata_bytes &&
         sysex_bytes <= limits.max_sysex_bytes;
}

/// Validates an engine-owned offline result before narrowing the signed frame
/// count to size_t or multiplying it by channels/copy count. `live_float_copies`
/// is the maximum number of full-size float buffers simultaneously retained by
/// the path (e.g. planar + interleaved + binding result for bounce).
inline bool engine_offline_shape_fits(
    int64_t frames, int channels, std::size_t live_float_copies,
    const EngineOfflineLimits& limits = kDefaultEngineOfflineLimits) noexcept {
  if (frames <= 0 || channels <= 0 || live_float_copies == 0) return false;
  const auto unsigned_frames = static_cast<uint64_t>(frames);
  if (unsigned_frames > static_cast<uint64_t>(std::numeric_limits<std::size_t>::max())) {
    return false;
  }
  std::size_t total_samples = 0;
  if (!numeric::checked_size_product(static_cast<std::size_t>(unsigned_frames),
                                     static_cast<std::size_t>(channels), limits.max_total_samples,
                                     &total_samples)) {
    return false;
  }
  std::size_t one_copy_bytes = 0;
  if (!numeric::checked_size_product(total_samples, sizeof(float), limits.max_peak_bytes,
                                     &one_copy_bytes)) {
    return false;
  }
  std::size_t peak_bytes = 0;
  return numeric::checked_size_product(one_copy_bytes, live_float_copies, limits.max_peak_bytes,
                                       &peak_bytes);
}

/// Validates both the source allocation and the rounded output size against the
/// same copy count. Resampling needs no higher count: it holds the source planar
/// set beside the projected one, which two checks at the same multiplier already
/// bound, and core/resample.cpp converts one block at a time rather than
/// retaining a whole-input double buffer. Checking the projected length here also
/// mirrors that file's rounded output-length contract while rejecting before its
/// floating-to-size_t cast.
inline bool engine_bounce_shape_fits(
    int64_t frames, int channels, int source_sample_rate, int target_sample_rate, bool dithering,
    const EngineOfflineLimits& limits = kDefaultEngineOfflineLimits) noexcept {
  if (source_sample_rate <= 0 || target_sample_rate <= 0) return false;
  const std::size_t live_float_copies =
      dithering ? kEngineBounceDitherLiveFloatCopies : kEngineBounceLiveFloatCopies;
  if (!engine_offline_shape_fits(frames, channels, live_float_copies, limits)) return false;

  const long double projected =
      std::round(static_cast<long double>(frames) * static_cast<long double>(target_sample_rate) /
                 static_cast<long double>(source_sample_rate));
  if (!std::isfinite(projected) || projected <= 0.0L ||
      projected > static_cast<long double>(limits.max_total_samples)) {
    return false;
  }
  return engine_offline_shape_fits(static_cast<int64_t>(projected), channels, live_float_copies,
                                   limits);
}

inline bool sf2_file_fits(std::size_t file_bytes,
                          const Sf2ResourceLimits& limits = kDefaultSf2ResourceLimits) noexcept {
  return file_bytes <= limits.max_file_bytes;
}

/// Checks the dominant SF2 expansion without allocating. This helper is also
/// used for exact boundary tests with small custom budgets.
inline bool sf2_sample_expansion_fits(
    std::size_t file_bytes, std::size_t sample_points,
    const Sf2ResourceLimits& limits = kDefaultSf2ResourceLimits) noexcept {
  if (!sf2_file_fits(file_bytes, limits) || sample_points > limits.max_sample_points) {
    return false;
  }
  std::size_t decoded_bytes = 0;
  if (!numeric::checked_size_product(sample_points, sizeof(float), limits.max_peak_bytes,
                                     &decoded_bytes)) {
    return false;
  }
  std::size_t peak_bytes = 0;
  return numeric::checked_add(file_bytes, decoded_bytes, &peak_bytes) &&
         peak_bytes <= limits.max_peak_bytes;
}

inline bool sf2_table_records_fit(
    std::size_t current_records, std::size_t additional_records,
    const Sf2ResourceLimits& limits = kDefaultSf2ResourceLimits) noexcept {
  std::size_t total = 0;
  return numeric::checked_add(current_records, additional_records, &total) &&
         total <= limits.max_table_records;
}

/// @brief Upper bound on path_enhance's filter count. librosa defaults to 7; at the default
/// tempo-ratio range [1/2, 2] a window of up to 65 taps rasterises to at most 872 distinct
/// kernels, so further filters only repeat one already applied.
inline constexpr int kMaxPathEnhanceFilters = 1024;

}  // namespace sonare::resource
