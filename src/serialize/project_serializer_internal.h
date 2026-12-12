#pragma once

/// @file project_serializer_internal.h
/// @brief Declarations shared across the project serializer translation units.
///
/// The encode/decode walker bodies are split across sibling TUs; this header
/// declares the small read helpers and the per-struct walkers once so every TU
/// (including the public-entry driver) sees the same declarations. It is
/// installed with the C++ header tree but is not a supported API. Borrowing
/// implementation seams live in the non-installed project_serializer_private.h.

#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "arrangement/edit_model.h"
#include "arrangement/harmonic_timeline.h"
#include "automation/automation_lane.h"
#include "mixing/api/scene.h"
#include "serialize/project_serializer.h"
#include "serialize/serialized_enum_bounds.h"
#include "transport/tempo_map.h"
#include "util/exception.h"
#include "util/json.h"
#include "util/json_schema.h"

namespace sonare::serialize {
namespace detail {

namespace json = sonare::util::json;
using json::Array;
using json::Object;
using json::Value;

// ===========================================================================
// Deterministic base64 (for opaque AssistSidecar binary payloads).
// ===========================================================================

std::string base64_encode(const std::vector<uint8_t>& bytes);

// Entity ids the model admits. 0 is the failure/sentinel value and UINT32_MAX
// is the exhausted-counter sentinel; the id allocator hands out neither, so a
// document carrying one describes a project no edit sequence could build.
inline bool valid_entity_id(uint32_t id) noexcept {
  return id != 0 && id != std::numeric_limits<uint32_t>::max();
}

// ===========================================================================
// Bounded decode-path diagnostics.
// ===========================================================================

// Upper bound on the number of decode-path warning diagnostics retained. A
// malformed document can carry millions of out-of-range clips or MIDI events;
// emitting one diagnostic string per entry would make reporting a far larger
// allocation than the input itself. Past the cap warnings are counted, not
// stored, and finalize() appends a single summary. Matches the referential
// integrity cap in the deserialize driver.
constexpr std::size_t kMaxDecodeDiagnostics = 128;

// Bounded sink for decode-path warning diagnostics. Wraps the result diagnostic
// vector and drops (but counts) warnings once the cap is reached; call
// finalize() once after decoding to append the suppression summary. Error
// diagnostics are appended to the vector directly and are never bounded.
class BoundedDiagnostics {
 public:
  explicit BoundedDiagnostics(std::vector<Diagnostic>* out, std::size_t cap = kMaxDecodeDiagnostics)
      : out_(out), cap_(cap) {}

  // Appends a warning, or counts it toward the suppressed total once the cap is
  // reached.
  void warn(std::string code, std::string message) {
    if (emitted_ < cap_) {
      out_->push_back({DiagnosticSeverity::kWarning, std::move(code), std::move(message)});
      ++emitted_;
    } else {
      ++suppressed_;
    }
  }

  // Appends a single summary diagnostic if any warnings were suppressed.
  void finalize() {
    if (suppressed_ > 0) {
      out_->push_back(
          {DiagnosticSeverity::kWarning, "decode_diagnostics_truncated",
           std::to_string(suppressed_) + " additional decode diagnostics were suppressed"});
    }
  }

 private:
  std::vector<Diagnostic>* out_;
  std::size_t cap_;
  std::size_t emitted_ = 0;
  std::size_t suppressed_ = 0;
};

// ===========================================================================
// Small read helpers. An ABSENT field falls back to the default (that is the
// forward-compatibility contract); a field that is PRESENT with the wrong JSON
// type throws InvalidFormat, uniformly across every scalar type and container.
// array_at / object_at return null only for an absent key, so an optional
// sub-tree stays optional.
// ===========================================================================

// Every reader takes the document path of @p obj ("" for the root) so a refusal names the field.
double num_or(const Value& obj, const std::string& path, const char* key, double fallback);
uint32_t uint_or(const Value& obj, const std::string& path, const char* key, uint32_t fallback);
int int_or(const Value& obj, const std::string& path, const char* key, int fallback);
int8_t int8_or(const Value& obj, const std::string& path, const char* key, int8_t fallback);
bool parse_uint32_key(const std::string& key, uint32_t* out);
/// A string field the document carries; one holding an embedded NUL is refused, because no
/// C-string setter can store it.
std::string str_or(const Value& obj, const std::string& path, const char* key,
                   const std::string& fallback);
/// Whether @p value holds an embedded NUL.
bool contains_nul(const std::string& value) noexcept;
/// Returns @p value, or throws InvalidFormat naming @p at when it holds an embedded NUL.
const std::string& refuse_embedded_nul(const std::string& value, const std::string& at);
bool bool_or(const Value& obj, const std::string& path, const char* key, bool fallback);

/// The enumerator the token at @p key names, or @p fallback when the key is absent. A number
/// or a token the enum does not declare is refused, naming the key and listing every token.
template <typename Enum>
Enum enum_or(const Value& obj, const std::string& path, const char* key, Enum fallback) {
  const Value* v = obj.find(key);
  if (v == nullptr) return fallback;
  Enum out = fallback;
  if (!v->is_string() || !serialized_enum_from_name(v->as_string(), &out)) {
    namespace schema = sonare::util::json::schema;
    throw SonareException(ErrorCode::InvalidFormat,
                          schema::refusal(schema::child_path(path, key),
                                          "must be one of " + serialized_enum_choices<Enum>()));
  }
  return out;
}

/// The token the document writes for @p value.
template <typename Enum>
Value enum_token(Enum value) {
  const char* name = serialized_enum_name(value);
  if (name == nullptr) {
    throw SonareException(ErrorCode::InvalidState, "a project enum holds a value with no name");
  }
  return Value(std::string(name));
}
uint32_t midi_word_or_warn(const Value& obj, const std::string& path, const char* key,
                           uint32_t clip_id, BoundedDiagnostics* diagnostics);
// Container readers: NULL when absent, InvalidFormat when present with the wrong type.
const Array* array_at(const Value& obj, const std::string& path, const char* key);
const Value* object_value_at(const Value& obj, const std::string& path, const char* key);
const Object* object_at(const Value& obj, const std::string& path, const char* key);
/// Returns @p element, or throws InvalidFormat naming @p element_path when it is not an object.
const Value& object_element(const Value& element, const std::string& element_path);

// ===========================================================================
// Encode: arrangement model -> util::json::Value
// ===========================================================================

Value tempo_segment_to_json(const transport::TempoSegment& s);
Value time_signature_to_json(const transport::TimeSignatureSegment& s);
Value automation_lane_to_json(const automation::AutomationLane& lane);
Value destination_instrument_to_json(uint32_t destination_id,
                                     const arrangement::DestinationInstrumentBinding& binding);
Value track_to_json(const arrangement::Track& t);
Value fade_to_json(const arrangement::ClipFade& f);
Value take_to_json(const arrangement::ClipTake& take);
Value comp_segment_to_json(const arrangement::ClipCompSegment& segment);
Value comp_render_part_to_json(const arrangement::ClipCompRenderPart& part);
Value clip_to_json(const arrangement::EditClip& c);
Value warp_map_to_json(const arrangement::WarpMapRef& map);
Value source_to_json(const arrangement::ClipSource& src);
Value marker_to_json(const arrangement::ProjectMarker& m);
Value chord_to_json(const arrangement::ChordSymbol& c);
Value key_segment_to_json(const arrangement::KeySegment& k);
Value annotation_to_json(const arrangement::ProjectAnnotation& a);
Value sidecar_to_json(const arrangement::AssistSidecar& s);
Value midi_content_to_json(const arrangement::MidiContentStore& midi);
Value scene_to_value(const mixing::api::Scene& scene);

// ===========================================================================
// Decode: util::json::Value -> arrangement model
// ===========================================================================

transport::TempoSegment tempo_segment_from_json(const Value& v, const std::string& path);
transport::TimeSignatureSegment time_signature_from_json(const Value& v, const std::string& path);
automation::AutomationLane automation_lane_from_json(const Value& v, const std::string& path);
void restore_destination_instrument_from_json(const Value& v, const std::string& path,
                                              arrangement::Project* project);
arrangement::Track track_from_json(const Value& v, const std::string& path);

// ===========================================================================
// Edit-API invariants on the load path
// ===========================================================================

/// A load-path invariant violation that has no meaningful repair.
struct InvariantViolation {
  std::string code;
  std::string message;
};

/// Brings a freshly decoded project into the state space the C ABI edit API can
/// produce, so a loaded model is never one the setters could neither have
/// created nor can now address. Repairable violations (duplicates the setter
/// would have overwritten in place) are normalized last-writer-wins and reported
/// through @p diagnostics; an unrepairable one is returned for the caller to
/// turn into an error diagnostic. Call once, on the assembled model, before
/// returning it.
///
/// @param midi The MIDI content store decoded alongside @p project, or NULL when
///        there is none. Clip events live there rather than on the project, so
///        passing it is what keeps their positions inside the same accepted
///        value set as everything the project itself carries. Event lists keyed
///        by no live clip, and events whose SysEx handle has no payload, are
///        dropped with a warning each.
std::optional<InvariantViolation> enforce_edit_api_invariants(arrangement::Project* project,
                                                              arrangement::MidiContentStore* midi,
                                                              BoundedDiagnostics* diagnostics);
arrangement::ClipFade fade_from_json(const Value& v, const std::string& path);
arrangement::ClipTake take_from_json(const Value& v, const std::string& path);
arrangement::ClipCompSegment comp_segment_from_json(const Value& v, const std::string& path);
arrangement::ClipCompRenderPart comp_render_part_from_json(const Value& v, const std::string& path);
arrangement::EditClip clip_from_json(const Value& v, const std::string& path);
arrangement::WarpMapRef warp_map_from_json(const Value& v, const std::string& path);
arrangement::ClipSource source_from_json(const Value& v, const std::string& path);
arrangement::ChordSymbol chord_from_json(const Value& v, const std::string& path);
arrangement::KeySegment key_segment_from_json(const Value& v, const std::string& path);
void annotation_from_json(const Value& v, const std::string& path,
                          arrangement::ProjectAnnotation* a);
/// Returns true when @p module_id is an earlier snake_case spelling of a built-in assist module
/// id, and stores the current lowerCamel id in @p current.
bool earlier_assist_module_id(const std::string& module_id, std::string* current);

bool sidecar_from_json(const Value& v, const std::string& path, arrangement::AssistSidecar* out,
                       size_t max_payload_bytes = std::numeric_limits<size_t>::max());
/// Decodes the document's `scene` subtree; every refusal, an unknown key included, is
/// InvalidFormat.
mixing::api::Scene scene_from_value(const Value& v);

}  // namespace detail
}  // namespace sonare::serialize
