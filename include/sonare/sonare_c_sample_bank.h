#pragma once

/// @file sonare_c_sample_bank.h
/// @brief Host-supplied PCM for the sample synthesis engine: a bank of float
///        samples plus key/velocity keymaps, bound alongside a synth patch.
///
/// The SoundFont path (@ref sonare_project_load_sound_font) parses a container
/// and brings its own generator model. This is the other door: PCM the caller
/// prepared elsewhere, described by nothing but a keymap, so a host that
/// already has its own waveforms does not have to author an SF2 to play them.
/// Decoding is the caller's job — the bank takes float frames.
///
/// A bank is built on the CONTROL thread and then read as immutable data. Add
/// every sample and zone before a render starts: the pool is contiguous and
/// moves as it grows, so a sample added while something sounds invalidates the
/// voices reading it.

#include <stddef.h>
#include <stdint.h>

#include "sonare_c_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/// @brief Opaque bank of samples and keymaps.
typedef struct SonareSampleBank SonareSampleBank;

/// @brief Tuning and looping of one sample, in units relative to that sample.
/// Zero-initialize then override: a zero-init desc is an unlooped sample rooted
/// at middle C and played at the render's own rate.
typedef struct {
  uint8_t root_key;       ///< MIDI key [0, 127] at recorded pitch; 0 => 60
  float fine_tune_cents;  ///< Fine tuning of the whole sample in cents; must be finite
  double source_rate;  ///< Rate in Hz the sample was recorded at, finite and not negative; 0 => the
                       ///< render's own rate
  uint32_t loop_start;  ///< Loop start as a frame offset inside this sample
  uint32_t loop_end;    ///< Loop end as a frame offset inside this sample
  /// SoundFont sampleModes, the same values an SF2 zone carries: 0 = no loop,
  /// 1 = continuous, 3 = loop while the key is held, and 2, which the SoundFont
  /// spec defines as unused and read as no loop. Any other value is refused
  /// with SONARE_ERROR_INVALID_PARAMETER. This is the sample's own looping;
  /// SonareSynthPatch.sample_loop overrides it per patch.
  int loop_mode;
} SonareSampleDesc;

/// @brief One key/velocity rectangle mapped onto a sample.
/// Zero-initialize then override: every bound defaults on its own, so narrowing
/// one edge never collapses another into an empty range. An upper bound of zero
/// reads as its maximum (127) and @c vel_lo of zero reads as 1, velocity zero
/// being a note-off rather than a dynamic; @c key_lo of zero is simply the
/// lowest key. So `{ .key_lo = 48 }` is 48..127 at every velocity, and an
/// untouched rectangle is the whole keyboard. The one rectangle this cannot
/// express is the single key 0. Every key and velocity value must be in [0, 127];
/// an out-of-range field is refused without changing the bank.
typedef struct {
  uint8_t key_lo;         ///< Lowest MIDI key covered (inclusive); 0 is the lowest key
  uint8_t key_hi;         ///< Highest MIDI key covered (inclusive); 0 => 127
  uint8_t vel_lo;         ///< Lowest velocity covered (inclusive); 0 => 1
  uint8_t vel_hi;         ///< Highest velocity covered (inclusive); 0 => 127
  uint32_t sample_index;  ///< Index of the sample, as returned by sonare_sample_bank_add_sample
  float tune_cents;       ///< Tuning in cents added to the sample's own fine tuning
  float gain;  ///< Linear gain applied to the sample; 0 => 1.0 (a negative one inverts polarity)
  float pan_units;  ///< Pan in the voice mixer's units, -500..500; finite values are clamped
} SonareSampleZoneDesc;

/// @brief Creates an empty bank.
/// @param out Receives the handle on success, NULL on failure; destroy with
///        @ref sonare_sample_bank_destroy, which is what invalidates it; no other call does.
/// @return SONARE_OK, SONARE_ERROR_NOT_SUPPORTED when the library was built without the
///         arrangement subsystem, or another error code on allocation failure.
SonareError sonare_sample_bank_create(SonareSampleBank** out);

/// @brief Releases a bank. NULL is a no-op. Nothing rendering may still hold it.
void sonare_sample_bank_destroy(SonareSampleBank* bank);

/// @brief CONTROL thread: copies @p n_frames mono float frames into the bank and
///        writes the new sample's index to @p out_index (optional).
/// @details Loop points are clamped inside the sample and a loop mode whose loop
///          survives the clamp empty is dropped, so a malformed loop plays as an
///          unlooped sample rather than as a wrap over nothing.
///          SONARE_ERROR_INVALID_PARAMETER for a NULL bank/@p data, a zero
///          @p n_frames, a NULL @p desc, a non-finite frame or @c
///          fine_tune_cents, or a @c source_rate that is negative or not
///          finite; SONARE_ERROR_OUT_OF_MEMORY when
///          the bank would exceed 67,108,864 sample points, the same ceiling the
///          SoundFont loader applies so neither door is the cheaper way to
///          exhaust memory.
/// @details A non-finite input is refused here rather than stored, because it is
///          unattributable by the time it is audible: the reader's interpolation
///          spreads one such frame across the whole sustain, and a non-finite
///          tuning offset renders the voice silent with no error raised. The
///          bank is left unchanged by a refusal. An engine or synth that was
///          bound to this bank keeps the contents it was bound with: adding to
///          a shared bank moves the handle onto a copy, so a sounding voice never
///          reads memory that grew under it. Bind again to pick up the addition.
SonareError sonare_sample_bank_add_sample(SonareSampleBank* bank, const float* data,
                                          size_t n_frames, const SonareSampleDesc* desc,
                                          uint32_t* out_index);

/// @brief CONTROL thread: appends a zone to keymap set @p set_index, creating any
///        sets below it. A patch names a set; the first zone in it covering a
///        note is the one that sounds, except that two zones with staggered
///        velocity ranges (overlapping, neither containing the other) crossfade
///        across the overlap. Like @ref sonare_sample_bank_add_sample, it leaves
///        instruments already bound to the bank on their own snapshot.
/// @details SONARE_ERROR_INVALID_PARAMETER for a NULL bank/@p zone, a
///          sample_index the bank does not have, an inverted key or velocity
///          range, a non-finite @p tune_cents, @p gain, or @p pan_units, a
///          tuning sum with the sample's fine tuning that is not finite, or a
///          @p set_index at or above 4096. A refused call leaves the bank's
///          set and zone counts unchanged. Finite pan is clamped to -500..500.
SonareError sonare_sample_bank_add_zone(SonareSampleBank* bank, uint32_t set_index,
                                        const SonareSampleZoneDesc* zone);

/// @brief Samples added so far.
SonareError sonare_sample_bank_sample_count(const SonareSampleBank* bank, size_t* out_count);

/// @brief Keymap sets the bank has (one past the highest index used).
SonareError sonare_sample_bank_set_count(const SonareSampleBank* bank, size_t* out_count);

#ifdef __cplusplus
}
#endif
