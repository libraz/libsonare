#pragma once

#include <stddef.h>
#include <stdint.h>

#include "sonare_c_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/// @section voice_changer_threading Thread safety
/// @details
/// - `sonare_realtime_voice_changer_process_mono`,
///   `sonare_realtime_voice_changer_process_interleaved`,
///   `sonare_realtime_voice_changer_process_planar_stereo` and
///   `sonare_realtime_voice_changer_latency_samples` are realtime-safe when compiled in: they
///   neither allocate nor throw. They also do not access or clear the
///   thread-local `sonare_last_error_message()` / `sonare_last_diagnostic()`
///   channels, because first-touch TLS setup is not realtime-safe: they report
///   a rejected argument through their return code only, and leave whatever a
///   previous call on the same thread recorded untouched. Validate arguments on
///   the configuration thread before entering the render callback.
/// - `sonare_realtime_voice_changer_create*`,
///   `sonare_realtime_voice_changer_destroy`,
///   `sonare_realtime_voice_changer_set_config`,
///   `sonare_realtime_voice_changer_config_from_json` and the JSON validator
///   entry points allocate and parse — call them only from the configuration
///   thread.
/// - On a single handle, the realtime thread and the configuration thread may
///   run concurrently, but two threads MUST NOT call any `_process_*` function
///   on the same handle simultaneously.
/// - `sonare_realtime_voice_changer_set_config` is itself safe to
///   call concurrently with a `_process_*` function on the same handle: the
///   new configuration is published through a lock-free snapshot mechanism and
///   adopted by the realtime thread at the next block boundary. Two threads
///   MUST NOT call `set_config*` concurrently with each other on the same
///   handle (single-producer hand-off).

/// @brief Flat POD mirror of @c editing::voice_changer::RealtimeVoiceChangerConfig
///        for C callers that want to avoid the JSON round-trip.
/// @details Field ordering follows the nested C++ struct (top-level →
///          retune → formant → eq → gate → compressor → deesser → reverb →
///          limiter → voice engine → pitch correction → harmony → vocoder →
///          character → reverb variation → midi). Enum fields hold the ordinals of the
///          matching Sonare* enums; an unknown ordinal is refused. A non-finite or out-of-range
///          entry is refused with
///          @c SONARE_ERROR_INVALID_PARAMETER (the message names the field, its range and the
///          value) and the handle keeps its previous configuration, as the JSON entry points do.
typedef struct {
  /// @brief sizeof(SonareRealtimeVoiceChangerConfig), set by
  ///        @ref sonare_realtime_voice_changer_config_init. A smaller value is refused with
  ///        SONARE_ERROR_INVALID_PARAMETER.
  uint32_t struct_size;

  /// Gain applied before the chain in dB, [-24, 24].
  float input_gain_db;
  /// Gain applied after the chain in dB, [-36, 12].
  float output_gain_db;
  /// Dry/wet ratio of the whole chain, [0, 1]; 1 is fully processed.
  float wet_mix;

  /// Fixed pitch shift of the retune stage in semitones, [-24, 24].
  float retune_pitch_semitones;
  /// Retune dry/wet ratio, [0, 1].
  float retune_mix;
  /// Retune grain length in samples, [0, 8192]; 0 derives about 46 ms from the sample rate. Applied
  /// only when the handle is prepared; reads back as configured, so automatic stays 0.
  int retune_grain_size_samples;

  /// Formant scale factor, [0.55, 1.65]; 1 leaves formants unchanged.
  float formant_factor;
  /// How much of formant_factor the colour stage applies after the retune, [0, 1]. Ignored in
  /// absolute mode.
  float formant_amount;
  /// Low-formant body colour, [-1, 1]; 0 is neutral.
  float formant_body;
  /// Formant brightness colour, [-1, 1]; 0 is neutral.
  float formant_brightness;
  /// Formant nasality colour, [-1, 1]; 0 is neutral.
  float formant_nasal;
  /// @brief A @ref SonareFormantMode. Relative (0, the default) leaves @ref formant_factor to the
  ///        colour stage after the retune; absolute (1) warps the formants to
  ///        @ref formant_factor times the input's ahead of the retune, adds one analysis frame of
  ///        latency and ignores @ref formant_amount. Fixed when the handle is created: a
  ///        set_config carrying a different mode is SONARE_ERROR_INVALID_PARAMETER. Absolute
  ///        mode needs formant_factor / 2^(retune_pitch_semitones / 12) within [0.55, 1.65]; the
  ///        call is refused otherwise, with the reachable formant-factor range in
  ///        sonare_last_error_message().
  int32_t formant_mode;

  /// High-pass corner in Hz, [20, 300].
  float eq_high_pass_hz;
  /// Body band gain in dB, [-12, 12].
  float eq_body_db;
  /// Presence band gain in dB, [-12, 12].
  float eq_presence_db;
  /// Air band gain in dB, [-12, 12].
  float eq_air_db;

  /* Gate, compressor and limiter attack/release times are one time constant:
     about 63% of the way at the set time. */
  /// Gate threshold in dB, [-90, -12].
  float gate_threshold_db;
  /// Gate attack time in milliseconds, [0.05, 100].
  float gate_attack_ms;
  /// Gate release time in milliseconds, [5, 1000].
  float gate_release_ms;
  /// Maximum gate attenuation in dB, [0, 80].
  float gate_range_db;

  /// Compressor threshold in dB, [-60, 0].
  float compressor_threshold_db;
  /// Compression ratio above the threshold, [1, 20]; 1 is no reduction.
  float compressor_ratio;
  /// Compressor attack time in milliseconds, [0.05, 200].
  float compressor_attack_ms;
  /// Compressor release time in milliseconds, [5, 2000].
  float compressor_release_ms;
  /// Compressor make-up gain in dB, [-12, 12].
  float compressor_makeup_gain_db;

  /// De-esser centre frequency in Hz, [3000, 12000].
  float deesser_frequency_hz;
  /// De-esser threshold in dB, [-60, -6].
  float deesser_threshold_db;
  /// De-esser slope above the threshold, [1, 20]; 1 is no reduction.
  float deesser_ratio;
  /// Maximum sibilance gain reduction in dB, [0, 24].
  float deesser_range_db;

  /// Reverb wet level, [0, 0.45].
  float reverb_mix;
  /// Reverb decay time in milliseconds, [40, 1800].
  float reverb_time_ms;
  /// High-frequency damping of the reverb tail, [0, 1].
  float reverb_damping;
  /// Seed of the reverb delay-line randomisation; any int32 is accepted.
  int reverb_seed;

  /// Sample-domain limiter ceiling in dB, [-12, -1].
  float limiter_ceiling_db;
  /// Limiter release time in milliseconds, [1, 500].
  float limiter_release_ms;

  /// @brief Enables the optional 4x-oversampled inter-sample peak (true-peak)
  ///        limiter as the final output stage (non-zero = enabled). Mirrors
  ///        editing::voice_changer::LimiterConfig::enable_isp_limiter. Defaults
  ///        to 1 (enabled).
  int limiter_enable_isp_limiter;
  /// @brief True-peak ceiling in dBTP applied by the ISP limiter when
  ///        @ref limiter_enable_isp_limiter is non-zero. Mirrors
  ///        editing::voice_changer::LimiterConfig::isp_ceiling_dbtp. Defaults to
  ///        -1.0 dBTP.
  float limiter_isp_ceiling_dbtp;

  /// @brief A @ref SonarePitchEngine. Psola (the default) tracks f0; grain is the f0-less SOLA
  ///        retune and refuses pitch correction, harmony and the vocoder. Fixed at creation.
  int32_t voice_engine;
  /// @brief Lowest tracked f0 in Hz, [50, 200]; sets the psola latency. Fixed at creation.
  float voice_engine_f0_min_hz;

  /// @brief A @ref SonarePitchCorrectionMode.
  int32_t pitch_correction_mode;
  /// Pitch correction strength, [0, 1]; 1 snaps fully to the target.
  float pitch_correction_amount;
  /// Time the correction takes to reach the target pitch in milliseconds, [0, 400].
  float pitch_correction_speed_ms;
  /// @brief Scale root, 0 = C .. 11 = B; validated but unused for a chromatic scale.
  int32_t pitch_correction_key_root;
  /// @brief A @ref SonareScaleKind.
  int32_t pitch_correction_scale;
  /// Octave offset of the robot-mode pitch, [-1, 1].
  int32_t pitch_correction_robot_octave;

  /// @brief Harmony voices beside the lead, [0, 3].
  int32_t harmony_voices;
  /// @brief Scale degrees of each harmony voice from the lead (0 = unison, +2 = a third up).
  int32_t harmony_steps[3];
  /// Harmony voices level, [0, 1].
  float harmony_level;
  /// Lead voice level while harmony is active, [0, 1].
  float harmony_lead_level;
  /// Detune applied to the harmony voices in cents, [0, 30].
  float harmony_detune_cents;
  /// Delay of the harmony voices in milliseconds, [0, 40].
  float harmony_delay_ms;

  /// @brief Non-zero enables the channel vocoder.
  int32_t vocoder_enabled;
  /// @brief Band count, [8, 32]. Fixed at creation.
  int32_t vocoder_bands;
  /// Vocoder envelope attack time in milliseconds, [0.5, 50].
  float vocoder_attack_ms;
  /// Vocoder envelope release time in milliseconds, [2, 300].
  float vocoder_release_ms;
  /// Amount of the input sibilance mixed into the vocoder output, [0, 1].
  float vocoder_sibilance;
  /// @brief A @ref SonareVocoderCarrierSource. External reads the carrier passed to the
  ///        process entries.
  int32_t vocoder_carrier_source;
  /// @brief A @ref SonareVocoderCarrierWave.
  int32_t vocoder_carrier_wave;
  /// Detune of the ensemble carrier wave in cents, [0, 30].
  float vocoder_ensemble_detune_cents;
  /// Vocoder output level, [0, 1].
  float vocoder_level;

  /// @brief A @ref SonareCharacterType.
  int32_t character_type;
  /// Character effect depth, [0, 1].
  float character_amount;
  /// Tone tilt of the character effect, [-1, 1]; 0 is neutral.
  float character_tone;

  /// @brief A @ref SonareReverbVariation; every variation shares @ref reverb_mix.
  int32_t reverb_variation;
  /// Delay time of the echo variations in milliseconds, [1, 3000].
  float reverb_variation_delay_ms;
  /// Feedback of the echo variations, [0, 0.95].
  float reverb_variation_feedback;
  /// Tempo of the tempo-delay variation in BPM, [30, 300].
  float reverb_variation_tempo_bpm;
  /// @brief A @ref SonareNoteDivision for the tempo delay.
  int32_t reverb_variation_division;

  /// @brief A @ref SonareMidiRelease: what the voices do once every held note is released.
  int32_t midi_release;
} SonareRealtimeVoiceChangerConfig;

// Verify the POD struct layout is stable. The ABI version constant
// SONARE_VOICE_CHANGER_ABI_VERSION below MUST be bumped whenever this size
// or any field offset changes. Bindings that rely on POD memcpy across the
// FFI boundary (Rust FFI, raw C ABI consumers) read this size at compile
// time and detect ABI drift before a single byte is exchanged.
//
// Layout: 69 four-byte scalar fields and one 3-element int32 array, every
// member 4-byte aligned -> no struct padding on any target we ship. Exact
// equality (not >=) so silent padding insertion fails the check too.
#ifdef __cplusplus
static_assert(sizeof(SonareRealtimeVoiceChangerConfig) == 72u * sizeof(float),
              "SonareRealtimeVoiceChangerConfig unexpected size");
#endif

/// @brief Compile-time mirror of the runtime ABI version returned by
///        @ref sonare_voice_changer_abi_version. Bindings can `static_assert` /
///        `assertEqual` the runtime value against this at attach time.
#define SONARE_VOICE_CHANGER_ABI_VERSION 4u

/// @brief Returns the runtime ABI version of the
///        @ref SonareRealtimeVoiceChangerConfig POD layout.
/// @details Bindings that pass the POD struct across the C ABI (Rust, raw C
///          consumers) call this at attach time and compare against their
///          compile-time expectation; a mismatch means the host libsonare was
///          built against a different struct layout and the POD path would
///          corrupt memory. JSON-based bindings (Node/Python via
///          @ref sonare_realtime_voice_changer_config_from_json) are tolerant of
///          layout drift and do not need to gate on this.
///
///          Distinct from @ref sonare_engine_abi_version (which tracks the
///          realtime engine's queue layout and headers) so that voice-changer-only
///          consumers can pin a narrower compatibility envelope.
///
///          Returns @ref SONARE_VOICE_CHANGER_ABI_VERSION when the voice changer
///          is compiled in, or zero otherwise.
uint32_t sonare_voice_changer_abi_version(void);

/// @brief Populates @p out with the canonical (normalized) defaults for the
///        named preset.
SonareError sonare_realtime_voice_changer_preset_config(SonareVoiceCharacterPreset preset,
                                                        SonareRealtimeVoiceChangerConfig* out);

/// @brief Fills @p config with sizeof and the default configuration used by
///        @ref sonare_realtime_voice_changer_create when its config is NULL.
/// @details This is the normalized neutralMonitor preset. A zero-initialized POD is refused
///          for its struct_size, and would disable the ISP limiter whereas the library default
///          enables it. A NULL @p config is ignored; a build without the voice changer sets
///          only struct_size.
void sonare_realtime_voice_changer_config_init(SonareRealtimeVoiceChangerConfig* config);

/// @brief Creates a streaming realtime voice changer handle from a flat POD config.
/// @details Pass NULL to start from the neutralMonitor preset. A config refused by validation, a
///        @p sample_rate outside the supported range or a @p max_block_size outside
///        [1, 1048576] is SONARE_ERROR_INVALID_PARAMETER.
///        @p max_block_size 0 selects the library default (128 frames); @p num_channels is
///        required (1 or 2), and 0 or a negative value is refused.
/// @note Release @p out with @ref sonare_realtime_voice_changer_destroy; it is a handle, not a
///       sonare_free_* buffer.
SonareError sonare_realtime_voice_changer_create(const SonareRealtimeVoiceChangerConfig* config,
                                                 int sample_rate, int max_block_size,
                                                 int num_channels,
                                                 SonareRealtimeVoiceChanger** out);

/// @brief Realtime-safe configuration update from a POD config.
SonareError sonare_realtime_voice_changer_set_config(
    SonareRealtimeVoiceChanger* handle, const SonareRealtimeVoiceChangerConfig* config);

/// @brief Reads the handle's current (normalized) configuration into @p out.
SonareError sonare_realtime_voice_changer_get_config(const SonareRealtimeVoiceChanger* handle,
                                                     SonareRealtimeVoiceChangerConfig* out);

/// @brief Parses a preset id or a full chain config JSON document into @p out.
/// @details @p document may be NULL or empty (neutralMonitor), one of the preset ids
///          returned by @ref sonare_realtime_voice_changer_preset_names, a JSON object following
///          the realtime-voice-changer-preset schema, or the flat
///          @ref SonareRealtimeVoiceChangerConfig field names used by bindings. JSON schema
///          documents and flat configs must be complete; partial documents are rejected rather
///          than silently filled with defaults. A document whose content is refused (an unknown
///          preset id, a malformed or out-of-range field, a combination the chain cannot run) is
///          SONARE_ERROR_INVALID_FORMAT and leaves @p out untouched. Pass the result to
///          @ref sonare_realtime_voice_changer_create or
///          @ref sonare_realtime_voice_changer_set_config.
SonareError sonare_realtime_voice_changer_config_from_json(const char* document,
                                                           SonareRealtimeVoiceChangerConfig* out);

/// @brief Renders a whole buffer through a temporary realtime voice changer.
/// @details Creates a temporary @ref SonareRealtimeVoiceChanger from @p config, processes the
///          whole mono or interleaved stereo buffer in realtime-sized blocks, and destroys the
///          handle before returning. A NULL @p config selects the neutralMonitor defaults (see
///          @ref sonare_realtime_voice_changer_config_init); a config that selects an external
///          vocoder carrier is refused, since the render has none to supply. @p channels must be
///          1 (mono) or 2 (interleaved stereo).
/// @details The chain's processing latency (retune grain + ISP-limiter lookahead)
///          is compensated: an equal-length silent tail is flushed and the
///          leading @c latency_samples of pre-roll are dropped, so the returned
///          buffer is the same length as @p samples AND time-aligned with the
///          input (no head silence / tail truncation).
/// @note The returned array is heap-allocated and MUST be released with
///       @ref sonare_free_floats.
SonareError sonare_realtime_voice_changer_render(const float* samples, size_t length,
                                                 int sample_rate,
                                                 const SonareRealtimeVoiceChangerConfig* config,
                                                 int channels, float** out, size_t* out_length);
/// @brief Releases a handle created by @ref sonare_realtime_voice_changer_create.
void sonare_realtime_voice_changer_destroy(SonareRealtimeVoiceChanger* handle);
/// @brief Resets streaming state (envelopes, reverb tails, smoothed gains).
/// @warning Control-thread operation: do not call concurrently with
///          sonare_realtime_voice_changer_process. For a live configuration
///          change, use sonare_realtime_voice_changer_set_config instead.
SonareError sonare_realtime_voice_changer_reset(SonareRealtimeVoiceChanger* handle);
/// @brief Processes a single mono block. @p num_samples must be <= max_block_size.
/// @param carrier External vocoder carrier of @p num_samples samples, or NULL for none. It is
///        read only while the vocoder is enabled with @c SONARE_VOCODER_CARRIER_EXTERNAL and
///        ignored otherwise; a NULL @p carrier while an external carrier is configured is
///        SONARE_ERROR_INVALID_STATE, writing no output.
SonareError sonare_realtime_voice_changer_process_mono(SonareRealtimeVoiceChanger* handle,
                                                       const float* input, const float* carrier,
                                                       float* output, size_t num_samples);
/// @brief Processes an interleaved block. Uses a pre-allocated planar scratch
///        buffer; never allocates at runtime.
/// @param carrier Mono external vocoder carrier of @p num_frames samples shared by every channel,
///        or NULL for none; see @ref sonare_realtime_voice_changer_process_mono.
/// @param output Caller-owned block written only on success and left untouched on failure, so a
///        rejected call leaves whatever the host had there rather than punching a gap in it.
SonareError sonare_realtime_voice_changer_process_interleaved(SonareRealtimeVoiceChanger* handle,
                                                              const float* input,
                                                              const float* carrier, float* output,
                                                              size_t num_frames, int num_channels);
/// @brief Process a block of planar (non-interleaved) stereo audio in place.
/// @details @p left and @p right point to separate float buffers of length
///          @p num_frames. The handle must have been prepared with at least
///          2 channels. Like the interleaved variant, this is realtime-safe.
/// @param carrier Mono external vocoder carrier of @p num_frames samples shared by both channels,
///        or NULL for none; see @ref sonare_realtime_voice_changer_process_mono.
SonareError sonare_realtime_voice_changer_process_planar_stereo(SonareRealtimeVoiceChanger* handle,
                                                                float* left, float* right,
                                                                const float* carrier,
                                                                size_t num_frames);
/// @brief Holds MIDI note @p note from the start of the next processed block.
/// @details Held notes become the voices' pitch targets whatever the pitch correction mode, the
///          newest leading, up to 1 + harmony_voices of them. Realtime-safe and lock-free; one
///          producer thread for the note entries. @p note outside [0, 127] or @p velocity outside
///          (0, 1] is SONARE_ERROR_INVALID_PARAMETER; an accepted @p velocity is reserved and
///          does not change the rendered output. A grain-engine handle, or a full event queue
///          (the event is dropped), is SONARE_ERROR_INVALID_STATE. Like the process entries it
///          reports through its return code only.
SonareError sonare_realtime_voice_changer_note_on(SonareRealtimeVoiceChanger* handle, int note,
                                                  float velocity);
/// @brief Releases MIDI note @p note from the start of the next processed block; releasing a note
///        that is not held succeeds and does nothing. Realtime-safe; errors as
///        @ref sonare_realtime_voice_changer_note_on.
SonareError sonare_realtime_voice_changer_note_off(SonareRealtimeVoiceChanger* handle, int note);
/// @brief Releases every held note from the start of the next processed block, bypassing the
///        event queue, so it succeeds even when the queue is full. Realtime-safe.
SonareError sonare_realtime_voice_changer_all_notes_off(SonareRealtimeVoiceChanger* handle);
/// @brief Reports the prepared chain's processing latency in samples. With the
///        psola engine the dry path, the voice stage and the vocoder are aligned to
///        max(ceil(sample_rate / voice_engine_f0_min_hz), the vocoder's lowest-band group delay);
///        with the grain engine to the retune OLA's fixed one-grain delay. Either way
///        the value is independent of `wet_mix`, `retune.mix` and the vocoder switch. When the
///        ISP limiter is enabled, it runs after that aligned mix and adds its
///        signal-path latency: a 6-sample FIR group delay plus the samples a
///        five-time-constant attack settle needs, 31 in total at 48 kHz. Ask
///        for the number rather than deriving it -- the settle term rounds up
///        in single precision, so a rate whose product is already whole gains a
///        sample. Other stages add <= 8 samples combined and are intentionally
///        omitted. The value is 0 before the handle has been prepared.
SonareError sonare_realtime_voice_changer_latency_samples(const SonareRealtimeVoiceChanger* handle,
                                                          int* out_latency_samples);
/// @brief Reports the largest block the process entries accept: the prepared
///        @p max_block_size, or the library default when 0 was passed.
/// @details @p out_max_block_size is written 0 first, and stays 0 before the handle is prepared.
///          Realtime-safe, like @ref sonare_realtime_voice_changer_latency_samples.
SonareError sonare_realtime_voice_changer_max_block_size(const SonareRealtimeVoiceChanger* handle,
                                                         int* out_max_block_size);
/// @brief Number of blocks in which the chain discarded its own state because a
///        non-finite value had reached it.
/// @details Advisory telemetry, and the only thing that separates a degraded
///   stream from a clean one. Every stage of this chain leaves an in-domain
///   finite value where a non-finite one was -- the input scrub and the
///   inter-sample-peak limiter substitute silence, the sample-domain limiter
///   folds an infinity onto its ceiling -- so the output stays finite, in range
///   and free of any error while carrying samples unrelated to the input. A
///   non-zero count is what says the samples in between were not computed from
///   what was supplied.
///   Monotonic for the lifetime of the handle. The unit is one processed block,
///   never a channel, so a stereo block that discards on both channels adds one
///   and the number does not depend on a dimension the caller did not choose.
///   Realtime-safe.
SonareError sonare_realtime_voice_changer_non_finite_discard_count(
    const SonareRealtimeVoiceChanger* handle, size_t* out_count);
/// @brief Returns the live (normalized) configuration of the handle as a JSON
///        document. Useful for UI sync and for round-tripping the post-
///        normalize state across language boundaries.
/// @note The returned string is heap-allocated and MUST be released with
///       @ref sonare_free_string.
SonareError sonare_realtime_voice_changer_config_json(const SonareRealtimeVoiceChanger* handle,
                                                      char** out_json);
/// @brief Returns a newline-separated, NUL-terminated list of preset ids.
///        The pointer points to static storage and must NOT be freed.
/// @details Newline (`\n`) is used for the separator to match the convention of
///          every other `*_names` API in this header. Bindings should split
///          the returned string on `\n` and drop empty entries. The set of
///          preset identifiers is also available at compile time via
///          @ref SONARE_REALTIME_VOICE_CHANGER_PRESET_IDS. Never NULL: a build
///          without voice-changer support returns the empty string and records
///          SONARE_ERROR_NOT_SUPPORTED.
const char* sonare_realtime_voice_changer_preset_names(void);
/// @brief Canonical newline-separated list of voice-changer preset identifiers.
/// @details Bindings (TS unions, Python enums, etc.) should reference this
///          macro instead of hand-copying the literal strings. The separator
///          mirrors @ref sonare_realtime_voice_changer_preset_names.
#define SONARE_REALTIME_VOICE_CHANGER_PRESET_IDS \
  "neutralMonitor\n"                             \
  "brightIdol\n"                                 \
  "softWhisper\n"                                \
  "deepNarrator\n"                               \
  "robotMascot\n"                                \
  "darkVillain\n"                                \
  "hardTune\n"                                   \
  "robotMonotone\n"                              \
  "choirHarmony\n"                               \
  "vocoderStrings\n"                             \
  "megaphone\n"                                  \
  "radioVoice"
/// @brief Returns the canonical id string for a @ref SonareVoiceCharacterPreset enum.
/// @details Returns NULL for unknown enum values. The pointer is static storage
///          and must NOT be freed. A build without voice-changer support returns NULL and
///          records SONARE_ERROR_NOT_SUPPORTED.
const char* sonare_voice_character_preset_id(SonareVoiceCharacterPreset ordinal);
/// @brief Returns the canonical JSON document for the named preset.
/// @note The returned string is heap-allocated and MUST be released with
///       @ref sonare_free_string.
SonareError sonare_realtime_voice_changer_preset_json(const char* name, char** out_json);
/// @brief Validates a preset JSON document.
/// @details @p document is a preset as @ref sonare_realtime_voice_changer_preset_json writes it
///          (schemas/realtime-voice-changer-preset.schema.json). On success (return SONARE_OK), @p
///          out_normalized_json receives a canonicalized JSON copy and @p out_error stays NULL.
///          For malformed document content, returns SONARE_ERROR_INVALID_FORMAT with a diagnostic
///          in @p out_error and NULL in @p out_normalized_json. NULL arguments return
///          SONARE_ERROR_INVALID_PARAMETER when voice changer support is enabled. A build without
///          that support returns SONARE_ERROR_NOT_SUPPORTED. Failure to allocate a returned string
///          returns SONARE_ERROR_OUT_OF_MEMORY. For these errors, any provided output is set to
///          NULL.
/// @note In every case, any non-NULL pointer returned through @p out_normalized_json
///       or @p out_error MUST be released with @ref sonare_free_string by the
///       caller.
SonareError sonare_realtime_voice_changer_validate_preset_json(const char* document,
                                                               char** out_normalized_json,
                                                               char** out_error);

#ifdef __cplusplus
}
#endif
