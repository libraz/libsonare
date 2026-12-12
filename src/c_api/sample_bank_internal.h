#pragma once

/// @file sample_bank_internal.h
/// @brief Definition of the opaque SonareSampleBank handle, shared by the bank
///        surface, the instrument binds that keep a synth on the bank, and the
///        bounce that takes a snapshot of it.
///
/// The handle owns a shared_ptr rather than the bank itself so a bounce can take
/// a reference for the length of the render: a caller that destroys its handle
/// while audio is still being produced then frees nothing a voice is reading.
/// A bank shared with anyone is immutable; an addition goes to a copy, which is
/// then published to every synth still bound (sample_bank_binding.h).

#include <memory>
#include <mutex>
#include <vector>

#include "midi/synth/sample_bank.h"
#include "rt/rt_publisher.h"

struct SonareSampleBank {
  std::shared_ptr<sonare::midi::synth::SampleBank> bank =
      std::make_shared<sonare::midi::synth::SampleBank>();
  /// Guards @c bank and @c bindings, and makes this handle the one producer of
  /// each binding's publisher.
  std::mutex mutex;
  /// One publisher per bound synth; a synth that is gone has let its expire.
  std::vector<std::weak_ptr<sonare::rt::RtPublisher<sonare::midi::synth::SampleBank>>> bindings;
};
