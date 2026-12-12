#pragma once

/// @file metronome_c.h
/// @brief The one mapping from the core metronome settings to the C record.

#include <sonare/sonare_c.h>

#include "c_api/struct_extent.h"
#include "engine/metronome.h"

namespace sonare_c_detail {

/// @p config as the C record; the core spells the derived click length as 0.
inline SonareEngineMetronomeConfig metronome_to_c(const sonare::engine::MetronomeConfig& config) {
  return {sizeof(SonareEngineMetronomeConfig),
          config.enabled ? 1 : 0,
          config.beat_gain,
          config.accent_gain,
          config.click_samples == 0 ? SONARE_ENGINE_METRONOME_CLICK_FROM_SEC : config.click_samples,
          config.click_seconds};
}

}  // namespace sonare_c_detail

// Inline here because the engine and the project bounce entries both read this struct, and a
// build may compile either without the other.
inline void StructTraits<SonareEngineMetronomeConfig>::init_defaults(
    SonareEngineMetronomeConfig* config) noexcept {
  // Field by field, so the zeroed padding the caller handed in stays zero.
  const SonareEngineMetronomeConfig defaults =
      sonare_c_detail::metronome_to_c(sonare::engine::MetronomeConfig{});
  config->struct_size = defaults.struct_size;
  config->enabled = defaults.enabled;
  config->beat_gain = defaults.beat_gain;
  config->accent_gain = defaults.accent_gain;
  config->click_samples = defaults.click_samples;
  config->click_sec = defaults.click_sec;
}
