#include "midi/synth/sample_bank.h"

#include <algorithm>
#include <cmath>

namespace sonare::midi::synth {

namespace {

bool zone_matches(const SampleZone& zone, uint8_t key, Velocity16 velocity) noexcept {
  const uint8_t velocity7 = velocity.u7();
  return key >= zone.key_lo && key <= zone.key_hi && velocity7 >= zone.vel_lo &&
         velocity7 <= zone.vel_hi;
}

}  // namespace

bool SampleBank::add_sample(const float* data, size_t n_frames, const SampleDesc& desc,
                            uint32_t* out_index) {
  if (data == nullptr || n_frames == 0) return false;
  // Refused before the pool grows, because what a stored one costs is paid at
  // render: the reader's interpolation smears one non-finite frame over the
  // whole sustain, and a non-finite tuning offset silences the voice outright.
  if (!std::isfinite(desc.fine_tune_cents) || !std::isfinite(desc.source_rate) ||
      desc.source_rate < 0.0) {
    return false;
  }
  for (size_t frame = 0; frame < n_frames; ++frame) {
    if (!std::isfinite(data[frame])) return false;
  }

  const uint32_t start = static_cast<uint32_t>(pool_.size());
  pool_.insert(pool_.end(), data, data + n_frames);

  Sample s;
  s.region.start = start;
  s.region.end = static_cast<uint32_t>(pool_.size());
  // Loops are clamped into the sample, and a loop mode that survives the clamp
  // as an empty span is dropped — SampleReader reads both taps unchecked.
  const uint32_t loop_start = start + std::min(desc.loop_start, static_cast<uint32_t>(n_frames));
  const uint32_t loop_end = start + std::min(desc.loop_end, static_cast<uint32_t>(n_frames));
  s.region.loop_start = loop_start;
  s.region.loop_end = std::max(loop_start, loop_end);
  s.region.loop_mode =
      (desc.loop_mode == 1 || desc.loop_mode == 3) && s.region.loop_end > s.region.loop_start
          ? desc.loop_mode
          : 0;
  s.root_key = static_cast<uint8_t>(std::min<int>(desc.root_key, 127));
  s.fine_tune_cents = desc.fine_tune_cents;
  s.source_rate = desc.source_rate;
  samples_.push_back(s);

  if (out_index != nullptr) *out_index = static_cast<uint32_t>(samples_.size() - 1);
  return true;
}

bool SampleBank::add_zone(uint32_t set, const SampleZoneDesc& zone) {
  if (zone.sample_index >= samples_.size()) return false;
  if (zone.key_lo > zone.key_hi || zone.vel_lo > zone.vel_hi) return false;
  if (!std::isfinite(zone.tune_cents) || !std::isfinite(zone.gain) ||
      !std::isfinite(zone.pan_units)) {
    return false;
  }

  const Sample& s = samples_[zone.sample_index];
  const float resolved_tune_cents = s.fine_tune_cents + zone.tune_cents;
  if (!std::isfinite(resolved_tune_cents)) return false;

  if (set >= sets_.size()) sets_.resize(static_cast<size_t>(set) + 1);

  SampleZone z;
  z.region = s.region;
  z.key_lo = zone.key_lo;
  z.key_hi = zone.key_hi;
  z.vel_lo = zone.vel_lo;
  z.vel_hi = zone.vel_hi;
  z.root_key = s.root_key;
  z.tune_cents = resolved_tune_cents;
  z.gain = zone.gain;
  z.pan_units = zone.pan_units;
  z.source_rate = s.source_rate;
  sets_[set].push_back(z);
  return true;
}

const SampleZone* SampleBank::find(int32_t set, uint8_t key, Velocity16 velocity) const noexcept {
  if (set < 0 || static_cast<size_t>(set) >= sets_.size()) return nullptr;
  for (const SampleZone& z : sets_[static_cast<size_t>(set)]) {
    if (zone_matches(z, key, velocity)) {
      return &z;
    }
  }
  return nullptr;
}

SampleZoneMix SampleBank::find_mix(int32_t set, uint8_t key, Velocity16 velocity) const noexcept {
  SampleZoneMix out;
  if (set < 0 || static_cast<size_t>(set) >= sets_.size()) return out;
  const SampleZone* first = nullptr;
  const SampleZone* second = nullptr;
  for (const SampleZone& z : sets_[static_cast<size_t>(set)]) {
    if (!zone_matches(z, key, velocity)) continue;
    if (first == nullptr) {
      first = &z;
    } else {
      second = &z;
      break;
    }
  }
  out.low = first;
  if (first == nullptr || second == nullptr) return out;
  // Equal or nested velocity ranges are an override/fallback pair, not layers:
  // the first-listed zone sounds alone.
  const bool first_contains = first->vel_lo <= second->vel_lo && first->vel_hi >= second->vel_hi;
  const bool second_contains = second->vel_lo <= first->vel_lo && second->vel_hi >= first->vel_hi;
  if (first_contains || second_contains) return out;

  // The zone with the higher floor is the one velocity rises INTO.
  const bool first_is_low = first->vel_lo <= second->vel_lo;
  out.low = first_is_low ? first : second;
  out.high = first_is_low ? second : first;
  const int lo = std::max(out.low->vel_lo, out.high->vel_lo);
  const int hi = std::min(out.low->vel_hi, out.high->vel_hi);
  // Linear rather than equal-power: velocity layers of one instrument are
  // correlated enough that an equal-power law bulges through the middle.
  // A one-value overlap has no interval to travel, so it sits at the midpoint.
  out.high_weight =
      hi > lo ? static_cast<float>(velocity.u7() - lo) / static_cast<float>(hi - lo) : 0.5f;
  return out;
}

}  // namespace sonare::midi::synth
