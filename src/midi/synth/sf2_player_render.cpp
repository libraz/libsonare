#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "midi/builtin_synth.h"
#include "midi/synth/gm_fallback_map.h"
#include "midi/synth/mix_dc_blocker.h"
#include "midi/synth/piano_resonance.h"
#include "midi/synth/sf2_player.h"
#include "midi/ump.h"
#include "util/constants.h"
#include "util/non_finite_sample.h"

namespace sonare::midi::synth {

namespace {

using sonare::constants::kInvSqrt2;

}  // namespace

bool Sf2Player::render_chunk(int n, const MidiInstrumentSourceOutput* source_outputs,
                             size_t source_output_count, int output_offset,
                             int num_channels) noexcept {
  // Set by either voice loop below when a recursive-state scrub actually
  // discarded a sample; process_impl() folds this chunk's result into its own
  // call-scoped flag rather than bumping the counter here.
  bool discarded = false;
  std::memset(mix_l_.data(), 0, sizeof(float) * static_cast<size_t>(n));
  std::memset(mix_r_.data(), 0, sizeof(float) * static_cast<size_t>(n));
  const bool source_render = source_outputs != nullptr;
  float attributed_l[kChunkFrames] = {};
  float attributed_r[kChunkFrames] = {};
  const auto target_for = [&](uint32_t source_track_id) noexcept -> float* const* {
    if (!source_render) return nullptr;
    for (size_t index = 1; index < source_output_count; ++index) {
      if (source_outputs[index].source_track_id == source_track_id &&
          source_outputs[index].channels != nullptr) {
        return source_outputs[index].channels;
      }
    }
    return source_outputs[0].channels;
  };
  const auto add_output = [&](float* const* target, int sample, float l, float r) noexcept {
    if (target == nullptr) return;
    if (target[0] != nullptr) {
      target[0][sample] += num_channels == 1 ? kInvSqrt2 * (l + r) : l;
    }
    if (num_channels > 1 && target[1] != nullptr) target[1][sample] += r;
    for (int ch = 2; ch < num_channels; ++ch) {
      if (target[ch] != nullptr) target[ch][sample] += kInvSqrt2 * (l + r);
    }
  };
  // Master tuning (RPN 00 01 fine / 00 02 coarse, and GS MASTER TUNE at
  // 40 00 00) is a static per-part pitch offset, and both voice hosts take pitch
  // offsets through Sf2ChannelMod; fold it in once per chunk rather than per
  // voice. Zero at the power-on defaults, which leaves a render that was never
  // tuned bit-identical.
  const float master_cents = gs_master_tune_cents(master_);
  // Key shift is the one pitch offset that stops at a rhythm part: "Even if you
  // adjust Key Shift for all Parts, the pitch of the Drum Part will not be
  // affected" is in the manual beside both the master and the part parameter.
  const float master_key_shift_cents = gs_key_shift_cents(master_.key_shift);
  std::array<Sf2ChannelMod, 16> mods = channel_mods_;
  for (size_t part = 0; part < mods.size(); ++part) {
    mods[part].pitch_cents += channels_[part].tune_cents() + master_cents;
    if (!channels_[part].is_drum()) {
      mods[part].pitch_cents +=
          master_key_shift_cents + gs_key_shift_cents(channels_[part].pitch_key_shift);
    }
  }
  // GS MASTER VOLUME (40 00 04) and MASTER PAN (40 00 06) are a master, so they
  // multiply everything the host's own gain does — including the per-source-
  // track legs, or a source render would attribute the whole difference to the
  // residual. Both are 1 at the power-on values.
  float out_gain_l = 1.0f;
  float out_gain_r = 1.0f;
  output_gains(&out_gain_l, &out_gain_r);
  // Splits one destination-scoped component across the lanes that produced it.
  // It joins attributed_l/r pre-gain, since the remainder below is taken
  // pre-gain, and reaches the lanes through the output gain like dry audio.
  float scaled_l[kChunkFrames];
  float scaled_r[kChunkFrames];
  const auto flush_component = [&](SourceResidualSplitter& splitter, const float* l,
                                   const float* r) noexcept {
    for (int i = 0; i < n; ++i) {
      attributed_l[i] += l[i];
      attributed_r[i] += r[i];
      scaled_l[i] = l[i] * out_gain_l;
      scaled_r[i] = r[i] * out_gain_r;
    }
    splitter.flush(source_outputs, source_output_count, n, scaled_l, scaled_r, output_offset,
                   add_output);
  };
  // Read the realised-EFX routing for this block from the snapshot the control
  // thread published (adopted in process() via acquire()). A null snapshot (none
  // published yet) or an all-dry one routes everything straight to the dry mix.
  const PartFxSnapshot* efx = part_fx_.current();
  static constexpr std::array<bool, 16> kNoBus{};
  static constexpr std::array<uint8_t, 16> kNoPrefix{};
  static constexpr std::array<bool, kGsEfxUnitCount> kNoUnitFed{};
  const bool prepared = prepared_runtime_active_;
  const std::array<bool, 16>& part_bussed =
      prepared ? prepared_part_bussed_ : (efx != nullptr ? efx->part_bussed : kNoBus);
  // A rig with an amplifier takes the mono pickup up to its last amplifier.
  const std::array<uint8_t, 16>& mono_prefix =
      prepared ? prepared_mono_prefix_ : (efx != nullptr ? efx->mono_prefix : kNoPrefix);
  const auto mono_rig = [&](int part) noexcept -> bool {
    return mono_prefix[static_cast<size_t>(part)] != 0;
  };
  const bool any_bussed = prepared ? prepared_any_bussed_ : (efx != nullptr && efx->any_bussed);
  // The insertion unit a bussed part merges into, or -1 when its own
  // post-insert bus reaches the mix directly; picks the splitter a bussed
  // voice's weight feeds.
  const auto unit_for = [&](int part) noexcept -> int {
    if (prepared) {
      const uint8_t u = prepared_part_unit_[static_cast<size_t>(part)];
      return u == PartFxSnapshot::kNoUnit ? -1 : static_cast<int>(u);
    }
    if (efx == nullptr) return -1;
    const uint8_t u = efx->part_unit[static_cast<size_t>(part)];
    return u == PartFxSnapshot::kNoUnit ? -1 : static_cast<int>(u);
  };
  const std::array<bool, kGsEfxUnitCount>& unit_fed =
      prepared ? prepared_unit_fed_ : (efx != nullptr ? efx->unit_fed : kNoUnitFed);
  // A prepared assignment can disappear while the selected unit still owns a
  // finite tail. Keep the input-routing mask above unchanged and use this
  // separate processing mask for the old unit's drain.
  std::array<bool, kGsEfxUnitCount> unit_process = unit_fed;
  if (prepared) {
    for (size_t unit = 0; unit < kGsEfxUnitCount; ++unit) {
      const Sf2EfxUnitRt* runtime = nullptr;
      if (prepared_unit_overridden_[unit]) {
        runtime = prepared_active_nodes_[unit] != nullptr ? &prepared_active_nodes_[unit]->unit_rt
                                                          : &prepared_empty_unit_;
      } else if (efx != nullptr && efx->unit_fed[unit]) {
        runtime = &efx->unit(unit);
      }
      PreparedUnitRenderState& state = prepared_unit_render_state_[unit];
      if (state.runtime != runtime) {
        state.runtime = runtime;
        state.remaining_tail = 0;
        state.eq_bypass = false;
      }
      if (unit_fed[unit]) {
        state.remaining_tail =
            runtime == nullptr ? 0 : std::max(0, sf2_efx_unit_tail_samples(*runtime));
        bool all_bypassed = true;
        bool has_feeder = false;
        for (size_t part = 0; part < 16; ++part) {
          if (unit_for(static_cast<int>(part)) != static_cast<int>(unit)) continue;
          has_feeder = true;
          all_bypassed = all_bypassed && eq_bypassed_[part];
        }
        state.eq_bypass = has_feeder && all_bypassed;
      }
      // A fed empty override still needs to preserve the existing routing's
      // dry signal; a drain requires a concrete runtime to process.
      unit_process[unit] = unit_fed[unit] || (runtime != nullptr && state.remaining_tail > 0);
    }
  }
  if (any_bussed) part_fx_.clear_part_buses();
  // Master EQ (GS 40 02 xx) is one stage on the output; a part switched out of
  // it (40 4x 20) accumulates into the bypass bus as well as into the mix, so
  // the EQ runs on the difference and that part passes through. Both are skipped
  // while the EQ is flat — the power-on state, and therefore bit-exact.
  float* eq_byp_l = nullptr;
  float* eq_byp_r = nullptr;
  if (eq_.active() && !eq_bypass_bus_.empty()) {
    bool need_bypass_bus = false;
    for (const bool bypassed : eq_bypassed_) {
      if (bypassed) {
        need_bypass_bus = true;
        break;
      }
    }
    if (!need_bypass_bus && prepared) {
      for (size_t unit = 0; unit < kGsEfxUnitCount; ++unit) {
        if (unit_process[unit] && prepared_unit_render_state_[unit].eq_bypass) {
          need_bypass_bus = true;
          break;
        }
      }
    }
    if (need_bypass_bus) {
      eq_byp_l = eq_bypass_bus_.data();
      eq_byp_r = eq_byp_l + kChunkFrames;
      std::memset(eq_byp_l, 0, sizeof(float) * eq_bypass_bus_.size());
    }
  }

#if defined(SONARE_MIDI_WITH_FX)
  // GS EFX -> system FX send routing. A part routed into an insertion unit
  // sends to the system reverb/chorus/delay from that unit's POST-effect bus by
  // the unit's own send amounts (GS 40 3u 17/18/19), so its pre-effect
  // CC91/93/94 send is suppressed below and the wet tail follows the processed
  // signal without double-sending. What decides it is the route, not whether the
  // part's chain is non-empty: a part running only its own insert or the bank's
  // default rig has no EFX sends to answer to and keeps the CC-driven send.
  std::array<bool, 16> efx_routed{};
  for (int part = 0; part < 16; ++part) {
    efx_routed[static_cast<size_t>(part)] = unit_for(part) >= 0;
  }
  float* rev_l = nullptr;
  float* rev_r = nullptr;
  float* cho_l = nullptr;
  float* cho_r = nullptr;
  float* dly_l = nullptr;
  float* dly_r = nullptr;
  if (effects_ != nullptr) {
    effects_->begin_chunk();
    rev_l = effects_->reverb_in(0);
    rev_r = effects_->reverb_in(1);
    cho_l = effects_->chorus_in(0);
    cho_r = effects_->chorus_in(1);
    dly_l = effects_->delay_in(0);
    dly_r = effects_->delay_in(1);
  }
  // Per-unit POST-effect send coefficients (GS 40 3u 17/18/19), read up front so
  // a routed voice's share of the effect return is weighted in the voice loop.
  std::array<float, kGsEfxUnitCount> unit_send_reverb{};
  std::array<float, kGsEfxUnitCount> unit_send_chorus{};
  std::array<float, kGsEfxUnitCount> unit_send_delay{};
  if (rev_l != nullptr) {
    for (size_t u = 0; u < kGsEfxUnitCount; ++u) {
      const GsEfx* unit_efx =
          prepared ? &prepared_efx_[u] : (efx != nullptr ? &efx->gs_efx_state[u] : nullptr);
      if (unit_efx == nullptr) continue;
      unit_send_reverb[u] = kCcSendDepth * static_cast<float>(unit_efx->send_reverb) / 127.0f;
      unit_send_chorus[u] = kCcSendDepth * static_cast<float>(unit_efx->send_chorus) / 127.0f;
      unit_send_delay[u] = kCcSendDepth * static_cast<float>(unit_efx->send_delay) / 127.0f;
    }
  }
#endif

  // Organ wind demand per part (sounding pipe-organ fallback voices): the
  // shared wind chest advances once per sample per part, not per voice.
  std::array<bool, 16> wind_active{};
  bool any_wind = false;
  for (size_t part = 0; part < wind_active.size(); ++part) {
    wind_active[part] = fallback_wind_params_[part].rate >= 0.0f && fallback_wind_[part].active();
    any_wind = any_wind || wind_active[part];
  }
  bool body_has_voice[16][kFallbackBodyKinds] = {};
  std::array<PianoHeldKeys, 16> piano_held_by_part{};
  std::array<float, kMaxSynthVoices> piano_position_by_voice{};
  std::array<float, kMaxSynthVoices> piano_color_by_voice{};
  // A halo voice whose key is still held keeps the hand off the part's open strings.
  bool halo_held[16] = {};
  for (size_t voice_index = 0; voice_index < fallback_pool_.size(); ++voice_index) {
    const NativeSynthVoice& v = fallback_pool_.data()[voice_index];
    if (!v.active || v.patch == nullptr) continue;
    const uint8_t part = v.channel & 0x0Fu;
    FallbackBodyKind kind{};
    if (fallback_body_kind(*v.patch, &kind)) {
      body_has_voice[part][static_cast<size_t>(kind)] = true;
      if (kind == FallbackBodyKind::kGuitarHalo && !v.releasing) halo_held[part] = true;
      if (kind == FallbackBodyKind::kPiano) {
        const uint8_t note = v.current_voiced_note();
        const float position = PianoSoundboard::bridge_position(note);
        const float treble = std::clamp((static_cast<float>(note) - 60.0f) / 12.0f, 0.0f, 1.0f);
        // Fade only the midrange boost out from C4 to C5. The spatial drive
        // continues to follow the physical bridge position through the treble.
        piano_position_by_voice[voice_index] = position;
        piano_color_by_voice[voice_index] =
            position + (1.0f - position) * treble * treble * (3.0f - 2.0f * treble);
        if (!v.releasing && (v.key_down || v.sostenuto)) piano_held_by_part[part].set(note);
      }
    }
  }
  for (size_t part = 0; part < piano_held_by_part.size(); ++part) {
    fallback_reso_[part].set_held_keys(piano_held_by_part[part]);
  }
  // Body resonators keep ringing for a bounded tail after the last voice dies
  // (the bank's own decay), then stop costing anything.
  bool body_active[16][kFallbackBodyKinds] = {};
  bool any_body = false;
  for (int part = 0; part < 16; ++part) {
    for (size_t k = 0; k < kFallbackBodyKinds; ++k) {
      FallbackBody& body = fallback_body_[static_cast<size_t>(part)].bodies[k];
      if (!body.prepared) continue;
      if (body_has_voice[part][k]) {
        body.ringout = static_cast<int64_t>(kPianoBodyRingS * sample_rate_);
      } else if (body.ringout > 0) {
        body.ringout = std::max<int64_t>(0, body.ringout - n);
      }
      body_active[part][k] = body_has_voice[part][k] || body.ringout > 0;
      if (!body_active[part][k]) {
        body_residual_splitters_[static_cast<size_t>(part) * kFallbackBodyKinds + k].reset();
      }
      any_body = any_body || body_active[part][k];
    }
  }

  // A sampled voice depends on nothing the mix loop below writes, so each renders its whole
  // chunk first; the loop then sums every voice in the order rendering it inline would.
  assert(voice_chunks_.size() >= pool_.size() * static_cast<size_t>(kChunkFrames));
  std::array<uint8_t, kMaxSynthVoices> sampled{};
  std::array<int, kMaxSynthVoices> sampled_frames{};
  size_t sampled_count = 0;
  for (size_t index = 0; index < pool_.size(); ++index) {
    Sf2Voice& v = pool_.data()[index];
    if (!v.active) continue;
    float* out = voice_chunks_.data() + index * static_cast<size_t>(kChunkFrames);
    sampled_frames[sampled_count] = v.render_block(mods[v.channel & 0x0Fu], out, n);
    sampled[sampled_count++] = static_cast<uint8_t>(index);
  }
  // No voice starts inside a chunk, so the fallback voices active now are all it renders.
  std::array<uint8_t, kMaxSynthVoices> fallback_active{};
  size_t fallback_count = 0;
  for (size_t index = 0; index < fallback_pool_.size(); ++index) {
    if (fallback_pool_.data()[index].active) {
      fallback_active[fallback_count++] = static_cast<uint8_t>(index);
    }
  }
  float body_dry[16][kFallbackBodyKinds];
  float body_position_drive[16];
  float body_color_drive[16];
  float body_attack[16];
  float plain_attack[16];

  for (int i = 0; i < n; ++i) {
    OrganWindSupply::State wind_state[16];
    if (any_wind) {
      int organ_demand[16] = {};
      for (const NativeSynthVoice& v : fallback_pool_) {
        if (v.active && v.patch != nullptr && v.patch->mode == SynthEngineMode::kPipeOrgan) {
          organ_demand[v.channel & 0x0Fu] += v.pipe_organ.sounding_pipe_count();
        }
      }
      for (int part = 0; part < 16; ++part) {
        if (wind_active[static_cast<size_t>(part)]) {
          wind_state[part] = fallback_wind_[static_cast<size_t>(part)].process(organ_demand[part]);
        }
      }
    }
    for (size_t k = 0; k < sampled_count; ++k) {
      if (i >= sampled_frames[k]) continue;
      Sf2Voice& v = pool_.data()[sampled[k]];
      const uint8_t part = v.channel & 0x0Fu;
      const Sf2ChannelMod& mod = mods[part];
      // Same non-finite scrub as the fallback loop below: this leg feeds the
      // insert bus and the system effect sends, which are persistent IIR state.
      float s = voice_chunks_[static_cast<size_t>(sampled[k]) * static_cast<size_t>(kChunkFrames) +
                              static_cast<size_t>(i)];
      discarded |= resolve_non_finite(SampleDestination::kRecursiveState, s);
      const float l = s * v.gain_left;
      const float r = s * v.gain_right;
      if (part_bussed[part]) {
        if (mono_rig(part)) {
          // A mono pickup feeds the rig's amp, so CC10 cannot move its drive.
          part_fx_.add_mono(part, i, kInvSqrt2 * s);
        } else {
          part_fx_.add_stereo(part, i, l, r);
        }
        if (source_render) {
          // The remainder follows every voice; the bus or unit output only the
          // voices feeding it.
          residual_splitter_.accumulate(v.source_track_id, l * out_gain_l, r * out_gain_r);
          const int unit = unit_for(part);
          if (unit >= 0) {
            unit_splitters_[static_cast<size_t>(unit)].accumulate(v.source_track_id, l * out_gain_l,
                                                                  r * out_gain_r);
          } else {
            part_bus_splitters_[part].accumulate(v.source_track_id, l * out_gain_l, r * out_gain_r);
          }
        }
      } else {
        mix_l_[static_cast<size_t>(i)] += l;
        mix_r_[static_cast<size_t>(i)] += r;
        if (eq_byp_l != nullptr && eq_bypassed_[part]) {
          eq_byp_l[i] += l;
          eq_byp_r[i] += r;
        }
        if (source_render) {
          add_output(target_for(v.source_track_id), output_offset + i, l * out_gain_l,
                     r * out_gain_r);
          residual_splitter_.accumulate(v.source_track_id, l * out_gain_l, r * out_gain_r);
          attributed_l[i] += l;
          attributed_r[i] += r;
        }
      }
#if defined(SONARE_MIDI_WITH_FX)
      // Suppressed for GS-EFX-routed parts: their send is taken post-effect.
      if (rev_l != nullptr && !efx_routed[part]) {
        // The zone's send and the part's are summed and clamped, then the drum
        // note's multiplicand attenuates the whole of it — unity for every voice
        // carrying no 41 m5/m6/m9 rr (NRPN 1D/1E/1F) edit.
        const float rs =
            std::min(1.0f, v.params.reverb_send + mod.reverb_send) * v.params.reverb_send_scale;
        if (rs > 0.0f) {
          rev_l[i] += l * rs;
          rev_r[i] += r * rs;
          if (source_render) send_residual_splitter_.accumulate(v.source_track_id, l * rs, r * rs);
        }
        const float cs =
            std::min(1.0f, v.params.chorus_send + mod.chorus_send) * v.params.chorus_send_scale;
        if (cs > 0.0f) {
          cho_l[i] += l * cs;
          cho_r[i] += r * cs;
          if (source_render) send_residual_splitter_.accumulate(v.source_track_id, l * cs, r * cs);
        }
        const float ds = mod.delay_send * v.params.delay_send_scale;
        if (ds > 0.0f) {
          dly_l[i] += l * ds;
          dly_r[i] += r * ds;
          if (source_render) send_residual_splitter_.accumulate(v.source_track_id, l * ds, r * ds);
        }
      } else if (rev_l != nullptr && source_render) {
        // Routed: the send leaves the unit post-effect, weighted by this
        // voice's dry signal times the unit's send amount.
        const int unit = unit_for(part);
        if (unit >= 0) {
          const float rs = unit_send_reverb[static_cast<size_t>(unit)];
          const float cs = unit_send_chorus[static_cast<size_t>(unit)];
          const float ds = unit_send_delay[static_cast<size_t>(unit)];
          if (rs > 0.0f) send_residual_splitter_.accumulate(v.source_track_id, l * rs, r * rs);
          if (cs > 0.0f) send_residual_splitter_.accumulate(v.source_track_id, l * cs, r * cs);
          if (ds > 0.0f) send_residual_splitter_.accumulate(v.source_track_id, l * ds, r * ds);
        }
      }
#endif
    }
    // Synth-fallback voices: same bus routing, channel-level (CC) sends only
    // (no zone send generators).
    if (any_body) {
      std::memset(body_dry, 0, sizeof(body_dry));
      std::memset(body_position_drive, 0, sizeof(body_position_drive));
      std::memset(body_color_drive, 0, sizeof(body_color_drive));
      std::memset(body_attack, 0, sizeof(body_attack));
      std::memset(plain_attack, 0, sizeof(plain_attack));
    }
    for (size_t f = 0; f < fallback_count; ++f) {
      NativeSynthVoice& v = fallback_pool_.data()[fallback_active[f]];
      if (!v.active) continue;
      const uint8_t part = v.channel & 0x0Fu;
      const Sf2ChannelMod& mod = mods[part];
      const bool pipe = v.patch != nullptr && v.patch->mode == SynthEngineMode::kPipeOrgan;
      const OrganWindSupply::State wind = pipe ? wind_state[part] : OrganWindSupply::State{};
      // Scrub any non-finite voice sample before it reaches a shared IIR state:
      // a single NaN/Inf would persist in the part's body resonators, the
      // insert bus and the reverb/chorus tanks and poison every later sample
      // for the whole render. Bit-identical for finite input, which is not the
      // same as safe for it -- those states are feedback cells, so a large
      // enough finite sample still leaves float range. The same guard the
      // NativeSynth host applies to its own physical-model mix bus.
      // A key carrying per-note pitch renders through a copy of the part's snapshot with its
      // offset added; every other voice reads the snapshot itself.
      Sf2ChannelMod tuned;
      const Sf2ChannelMod* render_mod = &mod;
      const float per_note_cents =
          fallback_per_note_[static_cast<size_t>(&v - fallback_pool_.data())].cents;
      if (per_note_cents != 0.0f) {
        tuned = mod;
        tuned.pitch_cents += per_note_cents;
        render_mod = &tuned;
      }
      float s = v.render(*render_mod, wind.pitch_ratio, wind.gain);
      discarded |= resolve_non_finite(SampleDestination::kRecursiveState, s);
      float l = 0.0f;
      float r = 0.0f;
      v.stereo_legs(s, &l, &r);
      // The body this voice was struck through, from its own patch.
      FallbackBodyKind body_kind{};
      const bool has_body = v.patch != nullptr && fallback_body_kind(*v.patch, &body_kind);
      const size_t k = static_cast<size_t>(body_kind);
      if (has_body && body_active[part][k]) {
        const float body_drive = mono_rig(part) ? kInvSqrt2 * s : 0.5f * (l + r);
        body_dry[part][k] += body_drive;
        if (body_kind == FallbackBodyKind::kPiano) {
          body_position_drive[part] += piano_position_by_voice[fallback_active[f]] * body_drive;
          body_color_drive[part] += piano_color_by_voice[fallback_active[f]] * body_drive;
          const int key = v.current_voiced_note();
          const float u =
              std::clamp(static_cast<float>(std::min(key - 30, 90 - key)) / 6.0f, 0.0f, 1.0f);
          const float blend = u * u * (3.0f - 2.0f * u);
          const float fill = std::clamp((72.0f - key) / 24.0f, 0.0f, 1.0f);
          body_attack[part] += blend * body_drive * v.piano.attack_weight(sample_rate_, true, fill);
          plain_attack[part] +=
              (1.0f - blend) * body_drive * v.piano.attack_weight(sample_rate_, false);
        }
        // Keep body ownership independent of its current bus assignment.
        if (source_render) {
          body_residual_splitters_[static_cast<size_t>(part) * kFallbackBodyKinds + k].accumulate(
              v.source_track_id, l * out_gain_l, r * out_gain_r);
        }
      }
      // Piano radiates mostly through the board (the body block below); only
      // the direct share of the raw string waveform stays in the voice path.
      if (has_body && body_kind == FallbackBodyKind::kPiano) {
        l *= kPianoDirectGain;
        r *= kPianoDirectGain;
        if (mono_rig(part)) s *= kPianoDirectGain;
      }
      if (part_bussed[part]) {
        if (mono_rig(part)) {
          // The same mono pickup as the sampled-voice path above.
          part_fx_.add_mono(part, i, kInvSqrt2 * s);
        } else {
          part_fx_.add_stereo(part, i, l, r);
        }
        if (source_render) {
          residual_splitter_.accumulate(v.source_track_id, l * out_gain_l, r * out_gain_r);
          const int unit = unit_for(part);
          if (unit >= 0) {
            unit_splitters_[static_cast<size_t>(unit)].accumulate(v.source_track_id, l * out_gain_l,
                                                                  r * out_gain_r);
          } else {
            part_bus_splitters_[part].accumulate(v.source_track_id, l * out_gain_l, r * out_gain_r);
          }
        }
      } else {
        mix_l_[static_cast<size_t>(i)] += l;
        mix_r_[static_cast<size_t>(i)] += r;
        if (eq_byp_l != nullptr && eq_bypassed_[part]) {
          eq_byp_l[i] += l;
          eq_byp_r[i] += r;
        }
        if (source_render) {
          add_output(target_for(v.source_track_id), output_offset + i, l * out_gain_l,
                     r * out_gain_r);
          residual_splitter_.accumulate(v.source_track_id, l * out_gain_l, r * out_gain_r);
          attributed_l[i] += l;
          attributed_r[i] += r;
        }
      }
#if defined(SONARE_MIDI_WITH_FX)
      // Suppressed for GS-EFX-routed parts: their send is taken post-effect.
      if (rev_l != nullptr && !efx_routed[part]) {
        // The drum note's multiplicands scale this bank's sends too: which bank
        // answered a program must not change what 41 m5/m6/m9 rr does.
        const float rs = mod.fallback_reverb_send * v.drum_reverb_scale;
        if (rs > 0.0f) {
          rev_l[i] += l * rs;
          rev_r[i] += r * rs;
          if (source_render) send_residual_splitter_.accumulate(v.source_track_id, l * rs, r * rs);
        }
        const float cs = mod.fallback_chorus_send * v.drum_chorus_scale;
        if (cs > 0.0f) {
          cho_l[i] += l * cs;
          cho_r[i] += r * cs;
          if (source_render) send_residual_splitter_.accumulate(v.source_track_id, l * cs, r * cs);
        }
        const float ds = mod.delay_send * v.drum_delay_scale;
        if (ds > 0.0f) {
          dly_l[i] += l * ds;
          dly_r[i] += r * ds;
          if (source_render) send_residual_splitter_.accumulate(v.source_track_id, l * ds, r * ds);
        }
      } else if (rev_l != nullptr && source_render) {
        const int unit = unit_for(part);
        if (unit >= 0) {
          const float rs = unit_send_reverb[static_cast<size_t>(unit)];
          const float cs = unit_send_chorus[static_cast<size_t>(unit)];
          const float ds = unit_send_delay[static_cast<size_t>(unit)];
          if (rs > 0.0f) send_residual_splitter_.accumulate(v.source_track_id, l * rs, r * rs);
          if (cs > 0.0f) send_residual_splitter_.accumulate(v.source_track_id, l * cs, r * cs);
          if (ds > 0.0f) send_residual_splitter_.accumulate(v.source_track_id, l * ds, r * ds);
        }
      }
#endif
    }
    // Shared body resonators, fed by the part's summed fallback dry signal and
    // folded back centre-panned (the same bus-level coupling the NativeSynth
    // host applies): the piano's soundboard + pedal-gated sympathetic bank,
    // and the plucked halo on the same per-part sustain gate.
    if (any_body) {
      for (int part = 0; part < 16; ++part) {
        for (size_t k = 0; k < kFallbackBodyKinds; ++k) {
          if (!body_active[part][k]) continue;
          const float dry = body_dry[part][k];
          float add = 0.0f;
          // The board's two radiation paths differ in phase, so its return is
          // added to one leg and subtracted from the other. Zero at a zero board
          // width, and never non-zero for a non-piano body.
          float side = 0.0f;
          if (static_cast<FallbackBodyKind>(k) == FallbackBodyKind::kPiano) {
            PianoSoundboard& board = fallback_board_[static_cast<size_t>(part)];
            const float body =
                board.process_projected(dry, body_position_drive[part], body_color_drive[part]);
            const float symp = fallback_reso_[static_cast<size_t>(part)].process(
                board.last_diffused(), channels_[static_cast<size_t>(part)].sustain);
            float lateral = 0.0f;
            const float prompt = board.early_radiation(body_attack[part], lateral);
            add = body + symp + (1.0f - kPianoDirectGain) * (prompt + plain_attack[part]);
            side = board.last_side() + (1.0f - kPianoDirectGain) * 0.8f * lateral;
          } else {
            // Plucked-string halo: damped exactly like the piano's bank above,
            // by whichever channel on this part is holding the sustain pedal.
            const bool sustain = channels_[static_cast<size_t>(part)].sustain;
            add = fallback_halo_[static_cast<size_t>(part)].process(dry, sustain,
                                                                    halo_held[part] || sustain);
          }
          if (source_render) {
            float* staged = body_residual_.data() +
                            (static_cast<size_t>(part) * kFallbackBodyKinds + k) * 2 * kChunkFrames;
            staged[i] = add + side;
            staged[kChunkFrames + i] = add - side;
          }
          if (add == 0.0f && side == 0.0f) continue;
          if (part_bussed[part]) {
            if (mono_rig(part)) {
              // Only the common body component reaches the mono pickup bus.
              part_fx_.add_mono(part, i, add);
            } else {
              part_fx_.add_stereo(part, i, add + side, add - side);
            }
          } else {
            mix_l_[static_cast<size_t>(i)] += add + side;
            mix_r_[static_cast<size_t>(i)] += add - side;
            if (eq_byp_l != nullptr && eq_bypassed_[static_cast<size_t>(part)]) {
              eq_byp_l[i] += add + side;
              eq_byp_r[i] += add - side;
            }
          }
#if defined(SONARE_MIDI_WITH_FX)
          // Suppressed for GS-EFX-routed parts: their send is taken post-effect.
          if (rev_l != nullptr && !efx_routed[part]) {
            const Sf2ChannelMod& mod = mods[part];
            if (mod.fallback_reverb_send > 0.0f) {
              rev_l[i] += (add + side) * mod.fallback_reverb_send;
              rev_r[i] += (add - side) * mod.fallback_reverb_send;
            }
            if (mod.fallback_chorus_send > 0.0f) {
              cho_l[i] += (add + side) * mod.fallback_chorus_send;
              cho_r[i] += (add - side) * mod.fallback_chorus_send;
            }
            if (mod.delay_send > 0.0f) {
              dly_l[i] += (add + side) * mod.delay_send;
              dly_r[i] += (add - side) * mod.delay_send;
            }
          }
#endif
        }
      }
    }
  }
  if (source_render && any_body) {
    // Learn body owners once per chunk, then carry their energy across the
    // current routing boundary. This also covers a body-only tail reassigned
    // after its last voice has finished.
    for (int part = 0; part < 16; ++part) {
      for (size_t k = 0; k < kFallbackBodyKinds; ++k) {
        if (!body_active[part][k]) continue;
        const size_t body = static_cast<size_t>(part) * kFallbackBodyKinds + k;
        const float* staged = body_residual_.data() + body * 2 * kChunkFrames;
        SourceResidualSplitter& owners = body_residual_splitters_[body];
        float energy = 0.0f;
#if defined(SONARE_MIDI_WITH_FX)
        float send_energy = 0.0f;
#endif
        for (int i = 0; i < n; ++i) {
          const float l = staged[i] * out_gain_l;
          const float r = staged[kChunkFrames + i] * out_gain_r;
          energy += l * l + r * r;
#if defined(SONARE_MIDI_WITH_FX)
          send_energy +=
              staged[i] * staged[i] + staged[kChunkFrames + i] * staged[kChunkFrames + i];
#endif
        }
        if (part_bussed[static_cast<size_t>(part)]) {
          owners.flush(source_outputs, source_output_count, n, staged, staged + kChunkFrames,
                       output_offset, [](float* const*, int, float, float) {});
          const int unit = unit_for(part);
          SourceResidualSplitter& destination =
              unit >= 0 ? unit_splitters_[static_cast<size_t>(unit)] : part_bus_splitters_[part];
          destination.accumulate_residual_energy(owners, energy);
        } else {
          flush_component(owners, staged, staged + kChunkFrames);
        }
#if defined(SONARE_MIDI_WITH_FX)
        if (rev_l != nullptr) {
          float rs = mods[part].fallback_reverb_send;
          float cs = mods[part].fallback_chorus_send;
          float ds = mods[part].delay_send;
          if (efx_routed[part]) {
            const int unit = unit_for(part);
            if (unit < 0) continue;
            rs = unit_send_reverb[static_cast<size_t>(unit)];
            cs = unit_send_chorus[static_cast<size_t>(unit)];
            ds = unit_send_delay[static_cast<size_t>(unit)];
          }
          send_residual_splitter_.accumulate_residual_energy(
              owners, send_energy * (rs * rs + cs * cs + ds * ds));
        }
#endif
      }
    }
  }

  // Per-part rig processing, then either into the part's insertion unit or
  // straight to the dry mix.
  const bool any_unit =
      std::any_of(unit_process.begin(), unit_process.end(), [](bool process) { return process; }) &&
      part_fx_.has_unit_buses();
  if (any_unit) part_fx_.clear_unit_buses();
  if (any_bussed) {
    part_fx_.run_part_chains(n, part_bussed, mono_prefix, *this);
    for (int part = 0; part < 16; ++part) {
      if (!part_bussed[static_cast<size_t>(part)]) continue;
      float* bus_l = part_fx_.bus_l(part);
      float* bus_r = part_fx_.bus_r(part);
      // Routed parts merge into their unit's bus instead of reaching the mix
      // here: the unit runs once on the sum, which is what makes two parts
      // through one distortion intermodulate as they do on the hardware.
      const int routed_unit = unit_for(part);
      const uint8_t unit =
          routed_unit < 0 ? PartFxSnapshot::kNoUnit : static_cast<uint8_t>(routed_unit);
      if (unit != PartFxSnapshot::kNoUnit && any_unit) {
        float* unit_l = part_fx_.unit_bus_l(unit);
        float* unit_r = part_fx_.unit_bus_r(unit);
        for (int i = 0; i < n; ++i) {
          unit_l[i] += bus_l[i];
          unit_r[i] += bus_r[i];
        }
        continue;
      }
      // A bussed part reaches the EQ bypass bus post-insert: what the mix gets
      // is what has to pass through unfiltered.
      const bool eq_bypass_part = eq_byp_l != nullptr && eq_bypassed_[static_cast<size_t>(part)];
      for (int i = 0; i < n; ++i) {
        mix_l_[static_cast<size_t>(i)] += bus_l[i];
        mix_r_[static_cast<size_t>(i)] += bus_r[i];
        if (eq_bypass_part) {
          eq_byp_l[i] += bus_l[i];
          eq_byp_r[i] += bus_r[i];
        }
      }
      if (source_render) flush_component(part_bus_splitters_[part], bus_l, bus_r);
    }
  }

  // The insertion units, one pass each over the sum of the parts feeding them.
  if (any_unit) {
    const PartFxUnitOverrides overrides =
        prepared ? prepared_unit_overrides() : PartFxUnitOverrides{};
    part_fx_.run_units(n, unit_process, prepared ? &overrides : nullptr);
    for (size_t unit = 0; unit < kGsEfxUnitCount; ++unit) {
      if (!unit_process[unit]) continue;
      float* unit_l = part_fx_.unit_bus_l(unit);
      float* unit_r = part_fx_.unit_bus_r(unit);
#if defined(SONARE_MIDI_WITH_FX)
      // GS EFX -> system FX: the unit's POST-effect bus into reverb/chorus/delay
      // by its own send amounts (the pre-effect CC send was suppressed for every
      // part feeding it), so the wet tail is generated from the processed signal
      // rather than from the clean input.
      // The send amounts come from the overlay while active, else the snapshot.
      if (rev_l != nullptr) {
        const float send_reverb = unit_send_reverb[unit];
        const float send_chorus = unit_send_chorus[unit];
        const float send_delay = unit_send_delay[unit];
        for (int i = 0; i < n; ++i) {
          if (send_reverb > 0.0f) {
            rev_l[i] += unit_l[i] * send_reverb;
            rev_r[i] += unit_r[i] * send_reverb;
          }
          if (send_chorus > 0.0f) {
            cho_l[i] += unit_l[i] * send_chorus;
            cho_r[i] += unit_r[i] * send_chorus;
          }
          if (send_delay > 0.0f) {
            dly_l[i] += unit_l[i] * send_delay;
            dly_r[i] += unit_r[i] * send_delay;
          }
        }
      }
#endif
      // A unit merges its parts, so a per-part EQ bypass downstream of it is no
      // longer separable: it holds only where every part feeding the unit asked
      // for it, and otherwise the unit takes the EQ, which is what every part
      // powers on with. Read live for the same reason the sends are — the part
      // EQ switch does not rebuild the chains.
      bool eq_bypass_unit = false;
      if (prepared) {
        eq_bypass_unit = prepared_unit_render_state_[unit].eq_bypass;
      } else if (eq_byp_l != nullptr) {
        eq_bypass_unit = true;
        for (size_t part = 0; part < 16; ++part) {
          if (unit_for(static_cast<int>(part)) != static_cast<int>(unit)) continue;
          eq_bypass_unit = eq_bypass_unit && eq_bypassed_[part];
        }
      }
      eq_bypass_unit = eq_bypass_unit && eq_byp_l != nullptr;
      for (int i = 0; i < n; ++i) {
        mix_l_[static_cast<size_t>(i)] += unit_l[i];
        mix_r_[static_cast<size_t>(i)] += unit_r[i];
        if (eq_bypass_unit) {
          eq_byp_l[i] += unit_l[i];
          eq_byp_r[i] += unit_r[i];
        }
      }
      if (source_render) flush_component(unit_splitters_[unit], unit_l, unit_r);
      if (prepared && !unit_fed[unit]) {
        PreparedUnitRenderState& state = prepared_unit_render_state_[unit];
        state.remaining_tail = std::max(0, state.remaining_tail - n);
      }
    }
  }

  // Advance unused bus ownership too: routing changes must not freeze the
  // weights of an old source until a different source reuses that bus.
  if (source_render) {
    static constexpr std::array<float, kChunkFrames> silence{};
    const auto age = [&](SourceResidualSplitter& splitter) {
      splitter.flush(source_outputs, source_output_count, n, silence.data(), silence.data(),
                     output_offset, [](float* const*, int, float, float) {});
    };
    for (size_t part = 0; part < 16; ++part) {
      const bool flushed =
          any_bussed && part_bussed[part] && (!any_unit || unit_for(static_cast<int>(part)) < 0);
      if (!flushed) age(part_bus_splitters_[part]);
    }
    for (size_t unit = 0; unit < kGsEfxUnitCount; ++unit) {
      if (!any_unit || !unit_process[unit]) age(unit_splitters_[unit]);
    }
  }

#if defined(SONARE_MIDI_WITH_FX)
  if (effects_ != nullptr) {
    if (source_render) {
      float pre_l[kChunkFrames];
      float pre_r[kChunkFrames];
      std::memcpy(pre_l, mix_l_.data(), sizeof(float) * static_cast<size_t>(n));
      std::memcpy(pre_r, mix_r_.data(), sizeof(float) * static_cast<size_t>(n));
      effects_->render_returns(mix_l_.data(), mix_r_.data(), n);
      // The effect return, weighted by each voice's send energy.
      for (int i = 0; i < n; ++i) {
        pre_l[i] = mix_l_[static_cast<size_t>(i)] - pre_l[i];
        pre_r[i] = mix_r_[static_cast<size_t>(i)] - pre_r[i];
      }
      flush_component(send_residual_splitter_, pre_l, pre_r);
    } else {
      effects_->render_returns(mix_l_.data(), mix_r_.data(), n);
    }
  }
#endif
  // Scrub the summed bus before the DC blocker: the part inserts are
  // host-injected processors and the effect returns are their own IIR state, so
  // whatever they produced has already been added by this point. A single
  // NaN/Inf reaching dc_x1_/dc_y1_ would persist there and poison every
  // remaining sample of the render. Bit-identical for finite input, which is not
  // the same as safe for it -- the blocker is a feedback cell whose worst-case
  // gain is well over unity, so a large enough finite sample still leaves float
  // range. The same guard the NativeSynth host applies ahead of its blocker.
  // The run returns a SAMPLE tally; it is narrowed here so the fold keeps the
  // published unit, which is one process() call rather than one sample.
  discarded |= resolve_non_finite_run(SampleDestination::kRecursiveState, mix_l_.data(),
                                      static_cast<size_t>(n)) != 0u;
  discarded |= resolve_non_finite_run(SampleDestination::kRecursiveState, mix_r_.data(),
                                      static_cast<size_t>(n)) != 0u;
  // Master EQ, ahead of the DC blocker so a low-shelf boost cannot leave the bus
  // with an offset the blocker was there to remove.
  if (eq_.active()) {
    if (eq_byp_l != nullptr) {
      for (int i = 0; i < n; ++i) {
        mix_l_[static_cast<size_t>(i)] -= eq_byp_l[i];
        mix_r_[static_cast<size_t>(i)] -= eq_byp_r[i];
      }
      eq_.process(mix_l_.data(), mix_r_.data(), n);
      for (int i = 0; i < n; ++i) {
        mix_l_[static_cast<size_t>(i)] += eq_byp_l[i];
        mix_r_[static_cast<size_t>(i)] += eq_byp_r[i];
      }
    } else {
      eq_.process(mix_l_.data(), mix_r_.data(), n);
    }
  }
  if (config_.dc_block) {
    // The fallback floor renders physical-model voices, which can carry a small
    // DC component; block it here rather than in process_impl so a source-track
    // render sees the same bus (the filtered delta lands in the target-zero
    // residual below, like the part inserts and the effect returns).
    for (int i = 0; i < n; ++i) {
      float& mix_l = mix_l_[static_cast<size_t>(i)];
      float& mix_r = mix_r_[static_cast<size_t>(i)];
      mix_l = mix_dc_blocker_step(mix_l, dc_r_, dc_x1_[0], dc_y1_[0]);
      mix_r = mix_dc_blocker_step(mix_r, dc_r_, dc_x1_[1], dc_y1_[1]);
    }
  }
  if (source_render) {
    // The remainder (master EQ, DC block): whatever the dry audio and the
    // components above did not claim, split by every voice's dry energy. With
    // one live source each split adds its share unmultiplied, so that source's
    // target is bit-identical to a slot-0-only render; with several it is exact
    // only up to floating-point rounding.
    for (int i = 0; i < n; ++i) {
      attributed_l[i] = (mix_l_[static_cast<size_t>(i)] - attributed_l[i]) * out_gain_l;
      attributed_r[i] = (mix_r_[static_cast<size_t>(i)] - attributed_r[i]) * out_gain_r;
    }
    residual_splitter_.flush(source_outputs, source_output_count, n, attributed_l, attributed_r,
                             output_offset, add_output);
  }
  return discarded;
}

void Sf2Player::process(float* const* channels, int num_channels, int num_samples) {
  process_impl(channels, nullptr, 0, num_channels, num_samples);
}

bool Sf2Player::process_source_tracks(const MidiInstrumentSourceOutput* outputs,
                                      size_t output_count, int num_channels,
                                      int num_samples) noexcept {
  if (outputs == nullptr || output_count == 0 || outputs[0].source_track_id != 0 ||
      outputs[0].channels == nullptr) {
    return false;
  }
  process_impl(nullptr, outputs, output_count, num_channels, num_samples);
  return true;
}

void Sf2Player::process_impl(float* const* channels,
                             const MidiInstrumentSourceOutput* source_outputs,
                             size_t source_output_count, int num_channels,
                             int num_samples) noexcept {
  const bool source_render = source_outputs != nullptr;
  if (!prepared_ || num_channels <= 0 || num_samples <= 0 ||
      (!source_render && channels == nullptr)) {
    return;
  }
  // Offline hosts realise a pending EFX change inline (an EFX SysEx dispatched
  // for this block installs its inserts before the block renders). This
  // allocates, so it is gated to single-threaded/offline use; the live engine
  // realises on the control thread via on_control_sysex instead.
  if (config_.realize_efx_inline && part_fx_.dirty()) realize_gs_efx();
  // GS system-effect / master-EQ state. Offline the render thread owns the
  // mirror and re-aims the units here; live direct writes arrive through the
  // stamped fixed-field mailbox. Both are coefficient-only, so an edit
  // mid-note keeps the reverb and delay tails it was already ringing.
  if (config_.realize_efx_inline && gs_system_dirty_) {
    gs_system_dirty_ = false;
    apply_gs_system_state(sys_fx_, master_eq_, eq_part_bypassed_);
  }
  // Adopt the newest realised-EFX snapshot for this block (wait-free, no alloc).
  // Offline this picks up the inline publish just above; live it picks up the
  // control thread's on_control_sysex publish.
  part_fx_.acquire();
  drain_direct_system_patch();
  drain_direct_gs_nodes();
  sync_prepared_base();
  // Pending GS EFX parameter automation, then EFX CONTROL modulation over it,
  // applied to the adopted chain on this (audio) thread before rendering. While
  // the prepared overlay is active it is the only writer of the CONTROL
  // destinations (drives_efx_controls), and raises its own tail after them.
  part_fx_.settle_block(*this);
  apply_prepared_efx_controls();
  // Diagnostic, offline only: the path this block renders through.
  if (path_recorder_ != nullptr) record_render_path();
  if (mix_l_.size() < static_cast<size_t>(kChunkFrames)) return;
  float* left = source_render ? nullptr : channels[0];
  float* right = !source_render && num_channels > 1 ? channels[1] : nullptr;
  const bool mono = right == nullptr;

  float out_gain_l = 1.0f;
  float out_gain_r = 1.0f;
  int offset = 0;
  // The master EQ and the realised EFX chains each run once per render_chunk()
  // below, so their combined delta is read once here and once after every chunk
  // has rendered; the call bumps at most once however many chunks or voices
  // discarded.
  const uint64_t member_discards_before = member_discard_sum();
  bool discarded = false;
  while (offset < num_samples) {
    const int n = std::min(kChunkFrames, num_samples - offset);
    discarded |= render_chunk(n, source_outputs, source_output_count, offset, num_channels);
    // Re-read per block rather than once: a SysEx dispatched between blocks
    // moves them, and the chunk that follows it has to hear that.
    output_gains(&out_gain_l, &out_gain_r);
    if (!source_render) {
      for (int i = 0; i < n; ++i) {
        const float mix_l = mix_l_[static_cast<size_t>(i)] * out_gain_l;
        const float mix_r = mix_r_[static_cast<size_t>(i)] * out_gain_r;
        if (left != nullptr) {
          // Mono host: fold both pan legs so centre-panned voices keep level.
          left[offset + i] += mono ? kInvSqrt2 * (mix_l + mix_r) : mix_l;
        }
        if (right != nullptr) right[offset + i] += mix_r;
        // Fan a mono fold-down to any additional channels.
        for (int ch = 2; ch < num_channels; ++ch) {
          if (channels[ch] != nullptr) channels[ch][offset + i] += kInvSqrt2 * (mix_l + mix_r);
        }
      }
    }
    offset += n;
  }
  discarded |= member_discard_sum() != member_discards_before;
  if (discarded) note_non_finite_discard();
}

uint64_t Sf2Player::member_discard_sum() const noexcept {
  const uint64_t eq_discards = eq_.non_finite_discard_count();
  const PartFxUnitOverrides overrides =
      prepared_runtime_active_ ? prepared_unit_overrides() : PartFxUnitOverrides{};
  return eq_discards + part_fx_.discard_sum(prepared_runtime_active_ ? &overrides : nullptr);
}

}  // namespace sonare::midi::synth
