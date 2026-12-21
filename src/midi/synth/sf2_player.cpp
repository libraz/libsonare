#include "midi/synth/sf2_player.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <string>
#include <utility>
#include <vector>

#include "midi/builtin_synth.h"
#include "midi/synth/gm_fallback_map.h"
#include "midi/synth/gm_fallback_tail_bounds.h"
#include "midi/synth/mix_dc_blocker.h"
#include "midi/synth/piano_resonance.h"
#include "midi/ump.h"
#include "rt/biquad_design.h"
#include "rt/tail_budget.h"
#include "util/constants.h"
#include "util/exception.h"
#include "util/numeric_validation.h"

namespace sonare::midi::synth {

using sonare::constants::kDefaultDawSampleRate;

namespace {

constexpr uint8_t kDrumChannel = 9;  // MIDI channel 10

/// GS power-on per-part effect sends (CC91 reverb, CC93 chorus).
constexpr uint8_t kGsPowerOnReverbSend = 40;
constexpr uint8_t kGsPowerOnChorusSend = 0;

/// Shared-bus residual attribution memory: how quickly a source's learned
/// share of the bus-wide residual (part insert/body/reverb tail after its dry
/// voice stops) decays toward the other live sources.
constexpr float kResidualTauSeconds = 0.5f;

/// Ring of the two master EQ shelves in series, as the filter designs them.
int64_t master_eq_ring_samples(const GsMasterEq& eq, double sample_rate) noexcept {
  rt::TailBudget low;
  rt::TailBudget high;
  const float low_db = gs_eq_gain_db(eq.low_gain);
  const float high_db = gs_eq_gain_db(eq.high_gain);
  if (low_db != 0.0f) {
    low.section(rt::rbj_low_shelf(rt::frequency_to_w0(gs_eq_low_freq_hz(eq.low_freq), sample_rate),
                                  constants::kButterworthQ, low_db));
  }
  if (high_db != 0.0f) {
    high.section(
        rt::rbj_high_shelf(rt::frequency_to_w0(gs_eq_high_freq_hz(eq.high_freq), sample_rate),
                           constants::kButterworthQ, high_db));
  }
  return rt::tail_budget_samples(low.then(high));
}

bool ranges_overlap(const Sf2Zone& lhs, const Sf2Zone& rhs) noexcept {
  return std::max(lhs.key_lo, rhs.key_lo) <= std::min(lhs.key_hi, rhs.key_hi) &&
         std::max(lhs.vel_lo, rhs.vel_lo) <= std::min(lhs.vel_hi, rhs.vel_hi);
}

int64_t instrument_release_timecents(const Sf2Zone* global, const Sf2Zone& local) noexcept {
  int64_t release = kMinTimecents;
  const auto apply = [&release](const Sf2Zone& zone) noexcept {
    for (const Sf2Gen& gen : zone.gens) {
      if (gen.oper == kGenReleaseVolEnv) release = gen.amount;
    }
  };
  if (global != nullptr) apply(*global);
  apply(local);
  return release;
}

int64_t preset_release_delta(const Sf2Zone* global, const Sf2Zone& local) noexcept {
  int64_t delta = 0;
  const auto add = [&delta](const Sf2Zone* zone) noexcept {
    if (zone == nullptr) return;
    for (const Sf2Gen& gen : zone->gens) {
      if (gen.oper == kGenReleaseVolEnv) {
        delta = numeric::saturating_add(delta, static_cast<int64_t>(gen.amount));
      }
    }
  };
  add(global);
  add(&local);
  return delta;
}

bool renderable_sample(const Sf2File& soundfont, const Sf2Zone& zone) noexcept {
  if (zone.sample < 0 || static_cast<size_t>(zone.sample) >= soundfont.samples().size())
    return false;
  const Sf2Sample& sample = soundfont.samples()[static_cast<size_t>(zone.sample)];
  return !sample.is_rom() && valid_sf2_sample_rate(sample.sample_rate) &&
         sample.end > sample.start && sample.end <= soundfont.sample_pool().size();
}

}  // namespace

Sf2Player::Sf2Player(const Sf2PlayerConfig& config) : config_(config) {
  direct_system_patch_reader_ =
      std::make_unique<DirectSystemPatchCell::Reader>(direct_system_patch_->reader());
  per_note_bend_sensitivity_.fill(kDefaultPerNoteBendSensitivity);
  // An explicit 0 is silence; only a negative or non-finite gain is not a level.
  if (config_.gain < 0.0f || !std::isfinite(config_.gain)) config_.gain = 0.5f;
  config_.gain = std::min(config_.gain, kMaxSynthGain);
  config_.polyphony = config_.polyphony > 0 ? std::min(config_.polyphony, kMaxSynthVoices) : 48;
  // The stage owns the factory, the realisation and the bank-rig switch from here
  // on. A player with a factory is EFX-capable: its part buses exist so a GS EFX
  // switch can install a unit on any part at run time, while parts it does not
  // buss stay bit-identical to a render built without one.
  PartFxStageConfig fx;
  fx.insert_factory = std::move(config_.insert_factory);
  fx.bank_rig_binding = config_.bank_rig_binding;
  fx.realization = config_.gs_efx_realization;
  part_fx_ = PartFxStage(std::move(fx));
  for (uint8_t part = 0; part < 16; ++part) {
    const PartRig& rig = config_.part_rigs[part];
    if (rig.mode != PartRigMode::kBank && !part_fx_.set_part_rig(part, rig)) {
      throw SonareParameterRefusal::predicate(ErrorCode::InvalidParameter,
                                              "part_rigs[" + std::to_string(part) + "]",
                                              "is not a rig this player can build");
    }
  }
#if defined(SONARE_MIDI_WITH_FX)
  effects_ = std::make_unique<GsEffectBus>(config_.effects);
#endif
}

Sf2Player::~Sf2Player() = default;

void Sf2Player::clear_control_owned_gs_state() {
  // prepare() and reset() are quiescent boundaries; no stale delta may cross one.
  part_fx_.clear_mirror();
  direct_legacy_efx_fallback_.fill(false);
  sys_fx_ = {};
  master_eq_ = {};
  eq_part_bypassed_ = {};
  gs_system_dirty_ = false;
  clear_direct_gs_queue();
  direct_system_patch_control_ = {};
  direct_system_audio_fx_ = {};
  direct_system_audio_eq_ = {};
  direct_system_audio_bypassed_ = {};
  last_system_direct_seq_ = 0;
  direct_system_patch_->store(direct_system_patch_control_);
  clear_prepared_audio_state();
  seed_prepared_from_control_state();
  prepared_audio_domain_ = prepared_domain_;
  release_prepared_nodes();
}

void Sf2Player::clear_prepared_audio_state() noexcept {
  prepared_part_fx_tail_->store(0, std::memory_order_relaxed);
  for (PreparedEfxNode*& node : prepared_active_nodes_) {
    if (node != nullptr) {
      node->audio_pins.fetch_sub(1, std::memory_order_acq_rel);
      node = nullptr;
    }
  }
  prepared_unit_overridden_.fill(false);
  for (GsEfx& efx : prepared_efx_) efx = {};
  prepared_assign_.fill(0);
  prepared_sys_fx_ = {};
  prepared_master_eq_ = {};
  prepared_eq_part_bypassed_ = {};
  prepared_part_unit_.fill(PartFxSnapshot::kNoUnit);
  prepared_part_bussed_.fill(false);
  prepared_mono_prefix_.fill(0);
  prepared_unit_fed_.fill(false);
  prepared_host_part_bussed_.fill(false);
  prepared_host_mono_prefix_.fill(0);
  prepared_host_any_bussed_ = false;
  prepared_any_bussed_ = false;
  prepared_runtime_active_ = false;
  prepared_base_synced_ = false;
  prepared_empty_unit_ = {};
  prepared_unit_render_state_ = {};
}

void Sf2Player::seed_prepared_from_control_state() noexcept {
  prepared_efx_ = part_fx_.efx();
  prepared_assign_ = part_fx_.part_assign();
  prepared_sys_fx_ = sys_fx_;
  prepared_master_eq_ = master_eq_;
  prepared_eq_part_bypassed_ = eq_part_bypassed_;
}

void Sf2Player::release_prepared_nodes() noexcept {
  // CONTROL only: erase nodes neither a token lease nor an audio pin holds.
  for (auto it = prepared_nodes_.begin(); it != prepared_nodes_.end();) {
    PreparedEfxNode* node = it->get();
    if (it->use_count() == 1 && node->audio_pins.load(std::memory_order_acquire) == 0) {
      it = prepared_nodes_.erase(it);
    } else {
      ++it;
    }
  }
}

void Sf2Player::rebuild_prepared_routing() noexcept {
  prepared_part_unit_.fill(PartFxSnapshot::kNoUnit);
  prepared_part_bussed_ = prepared_host_part_bussed_;
  prepared_mono_prefix_ = prepared_host_mono_prefix_;
  prepared_unit_fed_.fill(false);
  prepared_any_bussed_ = prepared_host_any_bussed_;
  if (!part_fx_.enabled()) return;
  for (size_t part = 0; part < prepared_assign_.size(); ++part) {
    const int unit = gs_efx_assign_unit(prepared_assign_[part]);
    if (unit < 0 || !prepared_efx_[static_cast<size_t>(unit)].assigned) continue;
    prepared_part_unit_[part] = static_cast<uint8_t>(unit);
    prepared_part_bussed_[part] = true;
    prepared_unit_fed_[static_cast<size_t>(unit)] = true;
    prepared_any_bussed_ = true;
  }
}

void Sf2Player::sync_prepared_base() noexcept {
  if (!prepared_runtime_active_) return;
  // Recomputed per boundary: a program change can publish a new default rig.
  prepared_host_part_bussed_.fill(false);
  prepared_host_mono_prefix_.fill(0);
  prepared_host_any_bussed_ = false;
  const PartFxSnapshot* snapshot = part_fx_.current();
  for (size_t part = 0; part < prepared_host_part_bussed_.size(); ++part) {
    // The snapshot's tags, never gm_rig_chain(), which allocates.
    const bool host_bussed = snapshot != nullptr && snapshot->host_part_bussed[part];
    if (snapshot != nullptr) prepared_host_mono_prefix_[part] = snapshot->mono_prefix[part];
    prepared_host_part_bussed_[part] = host_bussed;
    prepared_host_any_bussed_ = prepared_host_any_bussed_ || prepared_host_part_bussed_[part];
  }
  rebuild_prepared_routing();
  prepared_base_synced_ = true;
  raise_prepared_fx_tail();
}

void Sf2Player::set_soundfont(std::shared_ptr<const Sf2File> soundfont) {
  // Sounding SF2 voices read the previous sample pool, which this assignment may free.
  pool_.reset();
  offline_sf2_tail_samples_ = 0;
  offline_sf2_next_age_ = pool_.next_age();
  soundfont_ = std::move(soundfont);
  // Longest release over reachable (preset zone, instrument zone) pairs, not independent maxima.
  max_release_timecents_ = kMinTimecents;
  if (soundfont_ != nullptr) {
    for (size_t preset_index = 0; preset_index < soundfont_->presets().size(); ++preset_index) {
      const Sf2Preset& preset = soundfont_->presets()[preset_index];
      // Only the first exact (bank, program) record can play; a duplicate cannot lengthen the tail.
      if (soundfont_->find_preset(preset.bank, preset.program) != static_cast<int>(preset_index)) {
        continue;
      }
      const Sf2Zone* preset_global =
          !preset.zones.empty() && preset.zones[0].is_global() ? &preset.zones[0] : nullptr;
      for (const Sf2Zone& pzone : preset.zones) {
        if (pzone.is_global() || pzone.instrument < 0 ||
            static_cast<size_t>(pzone.instrument) >= soundfont_->instruments().size()) {
          continue;
        }
        const Sf2Instrument& instrument =
            soundfont_->instruments()[static_cast<size_t>(pzone.instrument)];
        const Sf2Zone* instrument_global =
            !instrument.zones.empty() && instrument.zones[0].is_global() ? &instrument.zones[0]
                                                                         : nullptr;
        for (const Sf2Zone& izone : instrument.zones) {
          if (izone.is_global() || !ranges_overlap(pzone, izone) ||
              !renderable_sample(*soundfont_, izone)) {
            continue;
          }
          const int64_t instrument_tc = instrument_release_timecents(instrument_global, izone);
          const int64_t preset_tc = preset_release_delta(preset_global, pzone);
          const int64_t release_tc = numeric::saturating_add(instrument_tc, preset_tc);
          max_release_timecents_ = static_cast<int32_t>(
              std::clamp(std::max<int64_t>(max_release_timecents_, release_tc),
                         static_cast<int64_t>(std::numeric_limits<int32_t>::lowest()),
                         static_cast<int64_t>(std::numeric_limits<int32_t>::max())));
        }
      }
    }
  }
  // Which parts play the model floor just changed, and the bank rig follows it:
  // a SoundFont that covers program 30 takes that part off its amplifier, and
  // one that is unloaded puts it back on.
  for (uint8_t ch = 0; ch < 16; ++ch) refresh_part_rig(ch);
  if (prepared_) {
    // Tokens prepared for the previous instrument fail their domain check.
    ++prepared_domain_;
    clear_prepared_audio_state();
    seed_prepared_from_control_state();
    prepared_audio_domain_ = prepared_domain_;
    recompute_tail();
    // Every voice stopped with the swap, so no chain or unit carries over it.
    part_fx_.discard_runtimes();
    realize_gs_efx();
  }
}

bool Sf2Player::materialize_tail_probe() {
  if (!prepared_) return true;
  if (config_.realize_efx_inline) {
    if (gs_system_dirty_) {
      gs_system_dirty_ = false;
      apply_gs_system_state(sys_fx_, master_eq_, eq_part_bypassed_);
    }
    if (part_fx_.enabled()) {
      if (part_fx_.dirty()) realize_gs_efx();
      part_fx_.settle_quiescent(*this);
      sync_prepared_base();
      apply_prepared_efx_controls();
    }
  }
  update_offline_tail();
  return true;
}

void Sf2Player::recompute_tail() noexcept {
  tail_samples_->store(tail_bound(), std::memory_order_relaxed);
}

void Sf2Player::raise_tail() noexcept {
  if (!prepared_) return;
  const int64_t tail = tail_bound();
  int64_t current = tail_samples_->load(std::memory_order_relaxed);
  while (tail > current &&
         !tail_samples_->compare_exchange_weak(current, tail, std::memory_order_relaxed)) {
  }
}

void Sf2Player::raise_prepared_fx_tail() noexcept {
  if (!prepared_runtime_active_) return;
  const PartFxSnapshot* snapshot = part_fx_.current();
  int64_t maximum = 0;
  for (size_t part = 0; part < prepared_part_unit_.size(); ++part) {
    const int unit = prepared_part_unit_[part] == PartFxSnapshot::kNoUnit
                         ? -1
                         : static_cast<int>(prepared_part_unit_[part]);
    if (unit < 0 || static_cast<size_t>(unit) >= kGsEfxUnitCount) continue;
    const int64_t chain_tail =
        snapshot == nullptr ? 0 : std::max(0, snapshot->chain_tail_samples[part]);
    const Sf2EfxUnitRt* runtime = nullptr;
    if (prepared_unit_overridden_[static_cast<size_t>(unit)]) {
      runtime = prepared_active_nodes_[static_cast<size_t>(unit)] != nullptr
                    ? &prepared_active_nodes_[static_cast<size_t>(unit)]->unit_rt
                    : &prepared_empty_unit_;
    } else if (snapshot != nullptr && snapshot->unit_fed[static_cast<size_t>(unit)]) {
      runtime = &snapshot->unit(static_cast<size_t>(unit));
    }
    maximum = std::max(maximum, routed_part_tail_samples(chain_tail, runtime));
  }
  const int bounded = maximum > std::numeric_limits<int>::max() ? std::numeric_limits<int>::max()
                                                                : static_cast<int>(maximum);
  int current = prepared_part_fx_tail_->load(std::memory_order_relaxed);
  while (bounded > current && !prepared_part_fx_tail_->compare_exchange_weak(
                                  current, bounded, std::memory_order_relaxed)) {
  }
}

int64_t Sf2Player::tail_bound() const noexcept {
  const EnvelopeTimeScales scales = gs_slowest_eg_time_scales(
      channels_, [](const ChannelState& st) -> const GsPartParams& { return st.gs; });
  const float release_ms =
      std::max(5.0f, 1000.0f * timecents_to_seconds(max_release_timecents_)) * scales.release;
  int64_t tail = DahdsrEnvelope::release_tail_samples(sample_rate_, release_ms);
  if (config_.synth_fallback) {
    tail = std::max(tail, gm_fallback_max_tail_samples(sample_rate_, scales.attack, scales.decay,
                                                       scales.release));
    // The shared body resonators (piano soundboard / sympathetic banks) ring
    // past the last voice; bound their tail like the NativeSynth host does.
    tail =
        numeric::saturating_add(tail, numeric::ceil_sample_count(kPianoBodyRingS * sample_rate_));
  }
  return tail_bound_for_note(tail);
}

int64_t Sf2Player::tail_bound_for_note(int64_t tail) const noexcept {
#if defined(SONARE_MIDI_WITH_FX)
  // The note tail rings first, the effect tail decays after it.
  if (effects_ != nullptr) {
    tail =
        numeric::saturating_add(tail, std::max<int64_t>(0, effects_->tail_samples(sample_rate_)));
  }
#endif
  // The master EQ's state is set from any of these three tables, so the longest ring bounds it.
  tail = numeric::saturating_add(
      tail, std::max({master_eq_ring_samples(master_eq_, sample_rate_),
                      master_eq_ring_samples(prepared_master_eq_, sample_rate_),
                      master_eq_ring_samples(direct_system_audio_eq_, sample_rate_)}));
  // The bus DC blocker runs after the effect returns, so its decay comes last.
  if (config_.dc_block) {
    tail = numeric::saturating_add<int64_t>(tail, mix_dc_blocker_tail_samples(dc_r_));
  }
  return tail;
}

int Sf2Player::offline_tail_samples() const noexcept {
  const int64_t note_tail = std::max(offline_sf2_tail_samples_, offline_fallback_tail_samples_);
  const int64_t bounded = std::clamp<int64_t>(
      tail_bound_for_note(note_tail), 0, static_cast<int64_t>(std::numeric_limits<int>::max()));
  const int part_fx_tail = std::max(std::max(part_fx_.tail_samples(), 0),
                                    prepared_part_fx_tail_->load(std::memory_order_relaxed));
  return numeric::saturating_add(static_cast<int>(bounded), part_fx_tail);
}

void Sf2Player::update_offline_tail() noexcept {
  for (const Sf2Voice& voice : pool_) {
    if (!voice.active || voice.age < offline_sf2_next_age_) continue;
    offline_sf2_tail_samples_ = std::max(
        offline_sf2_tail_samples_,
        DahdsrEnvelope::release_tail_samples(sample_rate_, voice.params.volume_env.release_ms));
  }
  offline_sf2_next_age_ = pool_.next_age();

  for (const NativeSynthVoice& voice : fallback_pool_) {
    if (!voice.active || voice.age < offline_fallback_next_age_ || voice.patch == nullptr) continue;

    const ChannelState& channel = channels_[voice.channel & 0x0Fu];
    const uint16_t bank = effective_bank(voice.channel);
    const GsToneMap map = gs_effective_tone_map(channel.bank_msb, channel.bank_lsb);
    const EnvelopeTimeScales scales{voice.part_attack_scale, voice.part_decay_scale,
                                    voice.part_release_scale};
    int64_t note_tail = 0;
    if (bank == kDrumBank) {
      const GsUserDrumSource* source = user_drum_source(channel, true, voice.note);
      const uint8_t program = source == nullptr ? channel.program : source->program;
      const uint8_t kit = gm_fallback_drum_kit(program, map);
      note_tail = gm_fallback_drum_note_tail_samples(*voice.patch, kit, voice.base_voiced_note,
                                                     sample_rate_, scales);
    } else {
      note_tail = gm_fallback_program_tail_samples(*voice.patch, sample_rate_, scales);
    }

    FallbackBodyKind body_kind{};
    if (fallback_body_kind(*voice.patch, &body_kind)) {
      const double ring_seconds = body_kind == FallbackBodyKind::kPiano
                                      ? kPianoBodyRingS
                                      : PianoResonanceBank::kGuitarHaloRingT60S;
      note_tail = numeric::saturating_add(note_tail,
                                          numeric::ceil_sample_count(ring_seconds * sample_rate_));
    }
    offline_fallback_tail_samples_ = std::max(offline_fallback_tail_samples_, note_tail);
  }
  offline_fallback_next_age_ = fallback_pool_.next_age();
}

void Sf2Player::prepare(double sample_rate, int /*max_block_size*/) {
  ++prepared_domain_;
  release_prepared_nodes();
  sample_rate_ = sample_rate > 0.0 ? sample_rate : kDefaultDawSampleRate;
  const auto prepare_splitter = [this](SourceResidualSplitter& s) {
    prepare_source_residual_splitter(s, sample_rate_, kResidualTauSeconds);
  };
  prepare_splitter(residual_splitter_);
  for (SourceResidualSplitter& s : part_bus_splitters_) prepare_splitter(s);
  for (SourceResidualSplitter& s : unit_splitters_) prepare_splitter(s);
  prepare_splitter(send_residual_splitter_);
  for (SourceResidualSplitter& s : body_residual_splitters_) prepare_splitter(s);
  pool_.prepare(config_.polyphony);
  fallback_pool_.prepare(config_.synth_fallback ? config_.polyphony : 1);
  offline_sf2_tail_samples_ = 0;
  offline_fallback_tail_samples_ = 0;
  offline_sf2_next_age_ = pool_.next_age();
  offline_fallback_next_age_ = fallback_pool_.next_age();
  // Each fallback slot gets its delay slab, or nothing when the fallback is off.
  const auto assign_slab = [this](std::vector<float>& buffers, int slab_capacity) {
    buffers.assign(
        config_.synth_fallback ? fallback_pool_.size() * static_cast<size_t>(slab_capacity) : 0,
        0.0f);
  };
  fallback_per_note_.assign(fallback_pool_.size(), Sf2PerNoteVoice{});
  // Plucked GM fallback programs are Karplus-Strong voices: give every
  // fallback slot its delay span here (the only allocation site; voices
  // attach their span at note-on).
  fallback_ks_capacity_ = ks_buffer_capacity(sample_rate_);
  assign_slab(fallback_ks_buffers_, ks_slab_capacity(sample_rate_));
  fallback_piano_string_capacity_ = piano_string_capacity(sample_rate_);
  assign_slab(fallback_piano_buffers_, piano_slab_capacity(sample_rate_));
  // The Church Organ GM program is a flue-pipe waveguide voice; give every
  // fallback slot its full registration slab (kMaxPipeRanks pipe spans) here.
  fallback_pipe_organ_capacity_ = pipe_organ_buffer_capacity(sample_rate_);
  assign_slab(fallback_pipe_organ_buffers_, pipe_organ_slab_capacity(sample_rate_));
  // The acoustic waveguide GM families (bowed string / reed / brass / air-jet
  // flute) each get their per-slot delay slab here, sized by the engine's
  // *_slab_capacity(); voices attach their span at note-on.
  fallback_bowed_capacity_ = bowed_string_buffer_capacity(sample_rate_);
  assign_slab(fallback_bowed_buffers_, bowed_string_slab_capacity(sample_rate_));
  fallback_vocal_capacity_ = vocal_slab_capacity(sample_rate_);
  assign_slab(fallback_vocal_buffers_, fallback_vocal_capacity_);
  fallback_reed_capacity_ = reed_buffer_capacity(sample_rate_);
  assign_slab(fallback_reed_buffers_, reed_slab_capacity(sample_rate_));
  fallback_brass_capacity_ = brass_buffer_capacity(sample_rate_);
  assign_slab(fallback_brass_buffers_, brass_slab_capacity(sample_rate_));
  fallback_flute_capacity_ = flute_buffer_capacity(sample_rate_);
  assign_slab(fallback_flute_buffers_, flute_slab_capacity(sample_rate_));
  fallback_plucked_string_capacity_ = plucked_string_buffer_capacity(sample_rate_);
  assign_slab(fallback_plucked_string_buffers_, plucked_string_slab_capacity(sample_rate_));
  // A harpsichord fallback voice needs its whole registration reserved, not one
  // string: a stop drawn at note-on cannot allocate.
  fallback_harpsichord_capacity_ = harpsichord_buffer_capacity(sample_rate_);
  fallback_harpsichord_stride_ = harpsichord_slab_capacity(sample_rate_);
  assign_slab(fallback_harpsichord_buffers_, fallback_harpsichord_stride_);
  clear_control_owned_gs_state();
  // Power-on matches GS defaults (reverb send 40): a bare SMF that never
  // sends a reset SysEx should still land in the default room, as on
  // hardware, instead of rendering bone dry.
  reset_all_state(kGsPowerOnReverbSend, kGsPowerOnChorusSend);
  mix_l_.assign(kChunkFrames, 0.0f);
  mix_r_.assign(kChunkFrames, 0.0f);
  // Mix-bus polish: the same ~8 Hz DC blocker pole the NativeSynth host uses.
  dc_r_ = mix_dc_blocker_pole(sample_rate_);
  dc_x1_ = {};
  dc_y1_ = {};
  // One bus per part and per insertion unit, so parts sharing a unit sum into
  // it and it runs once (docs/gs.md).
  part_fx_.prepare(sample_rate_);
  body_residual_.assign(16 * kFallbackBodyKinds * 2 * static_cast<size_t>(kChunkFrames), 0.0f);
  eq_bypass_bus_.assign(2 * static_cast<size_t>(kChunkFrames), 0.0f);
  voice_chunks_.assign(pool_.size() * static_cast<size_t>(kChunkFrames), 0.0f);
#if defined(SONARE_MIDI_WITH_FX)
  if (effects_ != nullptr) effects_->prepare(sample_rate_);
#endif
  // The effect bus and the master EQ start on the GS power-on defaults, so a
  // file that sends GS Reset and nothing else gets the state it is entitled to
  // (docs/gs.md, "Reset defaults are part of the contract").
  eq_.prepare(sample_rate_);
  apply_gs_system_state(sys_fx_, master_eq_, eq_part_bypassed_);
  recompute_tail();
  prepared_ = true;
  // Publish the initial snapshot (the part rig entries, the bank rigs the parts'
  // current programs bind; no GS EFX assigned yet), so the audio thread routes
  // bussed parts from the first block.
  for (uint8_t ch = 0; ch < 16; ++ch) refresh_part_rig(ch);
  part_fx_.publish();
  // prepare() is a quiescent boundary, so adopt the initial publication now.
  // Prepared metadata can be queried immediately after an event, before the
  // first process() has had an opportunity to acquire the snapshot.
  part_fx_.settle_quiescent(*this);
  part_fx_.clear_dirty();
}

void Sf2Player::reset() {
  pool_.reset();
  fallback_pool_.reset();
  offline_sf2_tail_samples_ = 0;
  offline_fallback_tail_samples_ = 0;
  offline_sf2_next_age_ = pool_.next_age();
  offline_fallback_next_age_ = fallback_pool_.next_age();
  fallback_per_note_.assign(fallback_per_note_.size(), Sf2PerNoteVoice{});
  per_note_pitch_.clear();
  per_note_bend_sensitivity_.fill(kDefaultPerNoteBendSensitivity);
  skipped_events_ = 0;
  // The mix-bus DC blocker holds an IIR tail from whatever was sounding; a
  // reset means the next block starts from silence, so it goes with the voices.
  dc_x1_ = {};
  dc_y1_ = {};
  residual_splitter_.reset();
  for (SourceResidualSplitter& s : part_bus_splitters_) s.reset();
  for (SourceResidualSplitter& s : unit_splitters_) s.reset();
  send_residual_splitter_.reset();
  for (SourceResidualSplitter& s : body_residual_splitters_) s.reset();
  clear_control_owned_gs_state();
  reset_all_state(kGsPowerOnReverbSend, kGsPowerOnChorusSend);
#if defined(SONARE_MIDI_WITH_FX)
  if (effects_ != nullptr) effects_->reset();
#endif
  eq_.reset();
  // Push the cleared system-effect and master-EQ mirrors to the live consumers
  // through the same path an ordinary edit takes; it also recomputes the tail,
  // which a raised value covered voices the reset has just silenced.
  if (prepared_) apply_gs_system_state(sys_fx_, master_eq_, eq_part_bypassed_);
  // Republish a fresh realised-EFX snapshot: rebuilding the inserts gives them
  // clean DSP state (the discontinuity's equivalent of resetting them), and the
  // old snapshot is retired/freed by the control thread, never the audio thread.
  if (prepared_) {
    part_fx_.publish();
    // reset() is also quiescent; make the rebuilt host-chain metadata visible
    // to prepared events dispatched before the next audio block.
    part_fx_.settle_quiescent(*this);
    part_fx_.clear_dirty();
  }
}

void Sf2Player::reset_all_state(uint8_t reverb_send_default, uint8_t chorus_send_default) noexcept {
  channels_ = {};
  drum_params_ = {};
  user_drum_sources_ = {};
  user_drum_params_ = {};
  // Every GsMasterParams field default-constructs to its GS power-on value, so
  // the reset is the default-construct.
  master_ = {};
  // GS/GM reset selects EFX "Thru" and clears the part EFX switches. The EFX
  // mirror is owned by whichever thread realises it: offline (inline) clears it
  // here on the render thread; live leaves it to the control thread's
  // on_control_sysex, so the audio thread never writes the mirror the builder
  // reads. Live system state is similarly published by on_control_sysex.
  if (config_.realize_efx_inline) {
    part_fx_.clear_efx();
    // The system-effect and master-EQ mirror splits the same way, and every one
    // of its fields defaults to its GS power-on value.
    sys_fx_ = {};
    master_eq_ = {};
    eq_part_bypassed_ = {};
    gs_system_dirty_ = true;
  }
  for (uint8_t ch = 0; ch < 16; ++ch) {
    channels_[ch].drum_map = ch == kDrumChannel ? kGsDrumMap1 : kGsDrumMapNone;
    channels_[ch].reverb_send = reverb_send_default;
    channels_[ch].chorus_send = chorus_send_default;
    // Every part powers on listening to its own channel, which is the slot it
    // is stored in; one default cannot say sixteen different things.
    channels_[ch].rx_channel = ch;
    refresh_channel_mod(ch);
    refresh_part_rig(ch);
  }
  refresh_rx_channels();
  for (int part = 0; part < 16; ++part) {
    fallback_wind_[static_cast<size_t>(part)].reset();
    fallback_wind_params_[static_cast<size_t>(part)] = {};
    fallback_board_[static_cast<size_t>(part)].reset();
    fallback_reso_[static_cast<size_t>(part)].reset();
    fallback_halo_[static_cast<size_t>(part)].reset();
    fallback_body_[static_cast<size_t>(part)] = {};
  }
}

void Sf2Player::gs_reset() noexcept {
  for (uint8_t ch = 0; ch < 16; ++ch) all_sound_off(ch);
  // GS power-on: reverb send 40 (Roland default), everything else cleared.
  reset_all_state(kGsPowerOnReverbSend, kGsPowerOnChorusSend);
}

void Sf2Player::gm_reset(GmLevel level) noexcept {
  for (uint8_t ch = 0; ch < 16; ++ch) all_sound_off(ch);
  // GM Level 1 specifies no effect controls, but real GM devices (SC-55 in
  // GM mode) keep their power-on reverb level; match that rather than the
  // paper reading so plain GM files keep the default room.
  reset_all_state(kGsPowerOnReverbSend, kGsPowerOnChorusSend);
  // The receive switches a System On leaves differently from a GS Reset. NRPN
  // goes off at either level, since the NRPNs it would carry are Roland's rather
  // than either GM specification's; the two bank-select switches go off for GM1
  // alone, which is what keeps a GM1 file on the plain program it names and
  // still lets a GM2 file reach a variation (docs/gs.md, 40 1x 0A / 23 / 24).
  uint32_t off = gs_rx_switch_bit(GsRxSwitch::kNrpn);
  if (level == GmLevel::kGeneralMidi1) {
    off |= gs_rx_switch_bit(GsRxSwitch::kBankSelect);
    off |= gs_rx_switch_bit(GsRxSwitch::kBankSelectLsb);
  }
  for (ChannelState& part : channels_) part.rx_switches &= ~off;
}

}  // namespace sonare::midi::synth
