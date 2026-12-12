#pragma once

/// @file sample_bank_binding.h
/// @brief Keeps every synth bound to a SonareSampleBank on the bank's current
///        contents. Every surface binds a bank through bind_sample_bank(), so an
///        addition after the bind reaches the synth from its next block.

#include "c_api/sample_bank_internal.h"
#include "midi/synth/native_synth.h"

namespace sonare_c_detail {

/// CONTROL thread, before @p synth renders: gives @p synth the bank's current
/// contents and registers it for the additions that follow. May throw
/// std::bad_alloc, leaving @p synth unbound.
void bind_sample_bank(sonare::midi::synth::NativeSynth& synth, SonareSampleBank& bank);

/// CONTROL thread, with @p bank's mutex held: publishes @p bank's contents to
/// every synth still bound to it and forgets the ones that are gone. Never fails.
void publish_sample_bank_locked(SonareSampleBank& bank) noexcept;

}  // namespace sonare_c_detail
