#pragma once

/// @file engine_clip_fade_reference.h
/// @brief The checks on an audio clip's fade window, shared by the C ABI and the WASM binding,
///        which builds its clip schedule without passing through the C layer. The window lets a
///        clip sit inside a longer clip-wide fade; the core adds the offset to the playback
///        position unchecked, so the window relation below is what keeps that sum in range.

#include <cstdint>
#include <string>

#include "c_api/engine_config_domains.h"
#include "util/parameter_checks.h"
#include "util/refusal_predicates.h"

namespace sonare_c_detail {

/// @brief Refuses a fade window the clip schedule cannot be built from.
/// @param offset The clip's start inside the window, in frames.
/// @param window The window length in frames; 0 measures the fades over the clip itself.
/// @param playback_length The clip's resolved playback length in frames.
/// @param offset_subject The caller's name for @p offset.
/// @param window_subject The caller's name for @p window.
inline void check_clip_fade_reference(int64_t offset, int64_t window, int64_t playback_length,
                                      const std::string& offset_subject,
                                      const std::string& window_subject) {
  namespace check = sonare::util::check;
  namespace refusal = sonare::util::refusal;
  check::integer_within(offset, kEngineClipFadeReferenceOffsetDomain, offset_subject.c_str());
  if (window != 0) {
    check::integer_within(window, kEngineClipFadeReferenceLengthDomain, window_subject.c_str());
  }
  if (window == 0 && offset != 0) {
    check::refuse_relation({offset_subject, window_subject},
                           refusal::kClipFadeReferenceOffsetUnlessWindowRelation);
  }
  // Compared without adding, so no sum can overflow.
  if (window > 0 && offset > window - playback_length) {
    check::refuse_relation({offset_subject, window_subject},
                           refusal::kClipFadeReferenceWindowRelation);
  }
}

}  // namespace sonare_c_detail
