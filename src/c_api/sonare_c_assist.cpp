#include <sonare/sonare_c_assist.h>

#include <memory>

#include "c_api/project_internal.h"

#if defined(SONARE_WITH_ARRANGEMENT) && defined(SONARE_WITH_ASSIST)
#include "midi/assist/assist_registry.h"
#include "midi/assist/assist_request.h"
#include "midi/assist/composition_assist.h"
#include "midi/assist/modules/chord_tone_generator.h"
#include "midi/assist/modules/diatonic_harmonizer.h"
#include "midi/assist/modules/dissonance_analyzer.h"
#include "midi/assist/modules/generator_params.h"
#include "midi/assist/modules/harmony_context.h"
#include "midi/assist/modules/placement_judge.h"
#include "util/json_budget.h"
#include "util/json_schema.h"
#endif

// ============================================================================
// Composition assist
// ============================================================================

#if defined(SONARE_WITH_ARRANGEMENT) && defined(SONARE_WITH_ASSIST)
namespace {

namespace assist = sonare::midi::assist;
namespace mods = sonare::midi::assist::modules;
namespace json = sonare::util::json;
namespace schema = sonare::util::json::schema;

/// The built-in module set, held together so the query slots the generators
/// point at outlive them. Constructed per call: every module is stateless, so
/// there is nothing to carry between runs and nothing to lock.
struct BuiltinModules {
  mods::TimelineHarmonyContext harmony;
  mods::IntervalDissonanceAnalyzer dissonance{&harmony};
  mods::RangeScaleJudge judge{&harmony, &dissonance};
  mods::ChordToneGenerator generator{&harmony, &judge};
  mods::DiatonicHarmonizer harmonizer{};
};

const char* const kGeneratorId = mods::ChordToneGenerator::kModuleId;
const char* const kHarmonizerId = mods::DiatonicHarmonizer::kModuleId;
// The request object is the caller's argument; every refusal of it names its path under here.
constexpr std::string_view kRequestRoot = "request";
const std::string kScopePath = schema::child_path(kRequestRoot, "scope");

/// Reads the requested module ids. An unknown id is an error rather than a
/// silent skip: a caller that misspells a module would otherwise get an empty
/// result that looks exactly like "the module ran and found nothing".
bool select_modules(const json::Value& root, bool* out_generator, bool* out_harmonizer,
                    std::string* error) {
  const json::Value* modules = root.find("modules");
  if (modules == nullptr) {
    *out_generator = true;
    *out_harmonizer = true;
    return true;
  }
  if (!modules->is_array()) {
    *error = schema::must_be(schema::child_path(kRequestRoot, "modules"), schema::Kind::Array);
    return false;
  }
  *out_generator = false;
  *out_harmonizer = false;
  std::size_t index = 0;
  for (const json::Value& entry : modules->as_array()) {
    const std::string at = schema::index_path(schema::child_path(kRequestRoot, "modules"), index++);
    if (!entry.is_string()) {
      *error = schema::must_be(at, schema::Kind::String);
      return false;
    }
    if (entry.as_string() == kGeneratorId) {
      *out_generator = true;
    } else if (entry.as_string() == kHarmonizerId) {
      *out_harmonizer = true;
    } else {
      *error =
          schema::refusal(at, std::string("must be one of ") + kGeneratorId + ", " + kHarmonizerId);
      return false;
    }
  }
  return true;
}

bool read_optional_ppq(const json::Value& scope, const char* key, std::optional<double>* out,
                       std::string* error) {
  const json::Value* value = scope.find(key);
  if (value == nullptr) return true;
  if (!value->is_number()) {
    *error = schema::must_be(schema::child_path(kScopePath, key), schema::Kind::Number);
    return false;
  }
  const double ppq = value->as_number();
  if (!sonare::transport::valid_public_ppq(ppq)) {
    *error = schema::refusal(schema::child_path(kScopePath, key),
                             "must be inside the representable PPQ range");
    return false;
  }
  *out = ppq;
  return true;
}

bool read_u32_value(const json::Value& value, const std::string& at, uint32_t* out,
                    std::string* error) {
  if (!value.is_number()) {
    *error = schema::must_be(at, schema::Kind::Number);
    return false;
  }
  const double number = value.as_number();
  if (!std::isfinite(number) || number < 0.0 || number > 4294967295.0 ||
      number != std::floor(number)) {
    *error = schema::refusal(at, schema::integer_range_predicate(0.0, 4294967295.0));
    return false;
  }
  *out = static_cast<uint32_t>(number);
  return true;
}

bool read_u32(const json::Value& root, const char* key, std::string_view parent, uint32_t* out,
              std::string* error) {
  const json::Value* value = root.find(key);
  if (value == nullptr) return true;
  return read_u32_value(*value, schema::child_path(parent, key), out, error);
}

/// Builds the AssistRequest. `params` is handed through verbatim once its keys pass: the
/// modules own the reading of its values, so re-encoding it here would put a second parser
/// in front of the one that matters.
bool read_request(const char* request_json, assist::AssistRequest* out, bool* out_generator,
                  bool* out_harmonizer, std::string* error) {
  json::Value root;
  if (request_json == nullptr || *request_json == '\0') {
    *error =
        schema::refusal(kRequestRoot, "must name at least a params object with target_clip_id");
    return false;
  }
  try {
    root = json::admit_strict(request_json);
  } catch (const json::JsonError& parse_error) {
    *error =
        schema::refusal(kRequestRoot, std::string("must be valid JSON: ") + parse_error.what());
    return false;
  }
  if (!root.is_object()) {
    *error = schema::must_be(kRequestRoot, schema::Kind::Object);
    return false;
  }
  schema::refuse_undeclared_keys(root, {"budget", "modules", "params", "scope", "seed"},
                                 kRequestRoot, sonare::ErrorCode::InvalidParameter);
  if (!select_modules(root, out_generator, out_harmonizer, error)) return false;
  if (!read_u32(root, "seed", kRequestRoot, &out->seed, error)) return false;

  if (const json::Value* scope = root.find("scope")) {
    if (!scope->is_object()) {
      *error = schema::must_be(kScopePath, schema::Kind::Object);
      return false;
    }
    schema::refuse_undeclared_keys(*scope, {"endPpq", "startPpq", "trackIds"}, kScopePath,
                                   sonare::ErrorCode::InvalidParameter);
    if (!read_optional_ppq(*scope, "startPpq", &out->scope.start_ppq, error)) return false;
    if (!read_optional_ppq(*scope, "endPpq", &out->scope.end_ppq, error)) return false;
    if (const json::Value* ids = scope->find("trackIds")) {
      const std::string ids_path = schema::child_path(kScopePath, "trackIds");
      if (!ids->is_array()) {
        *error = schema::must_be(ids_path, schema::Kind::Array);
        return false;
      }
      std::size_t index = 0;
      for (const json::Value& entry : ids->as_array()) {
        sonare::arrangement::TrackId track_id = 0;
        if (!read_u32_value(entry, schema::index_path(ids_path, index), &track_id, error)) {
          return false;
        }
        ++index;
        out->scope.track_ids.push_back(track_id);
      }
    }
  }
  if (const json::Value* budget = root.find("budget")) {
    const std::string budget_path = schema::child_path(kRequestRoot, "budget");
    if (!budget->is_object()) {
      *error = schema::must_be(budget_path, schema::Kind::Object);
      return false;
    }
    schema::refuse_undeclared_keys(*budget, {"maxIterations", "maxTimeMs"}, budget_path,
                                   sonare::ErrorCode::InvalidParameter);
    if (!read_u32(*budget, "maxTimeMs", budget_path, &out->budget.max_time_ms, error)) return false;
    if (!read_u32(*budget, "maxIterations", budget_path, &out->budget.max_iterations, error))
      return false;
  }
  if (const json::Value* params = root.find("params")) {
    if (!params->is_object()) {
      *error = schema::must_be(mods::kGeneratorParamsPath, schema::Kind::Object);
      return false;
    }
    // Only the built-in modules run here, so their shared reader's keys are the declared set.
    schema::refuse_undeclared_keys(*params, mods::kGeneratorParamKeys, mods::kGeneratorParamsPath,
                                   sonare::ErrorCode::InvalidParameter);
    out->params_json = json::dump(*params);
  }
  return true;
}

const char* status_text(assist::AssistStatus status) noexcept {
  switch (status) {
    case assist::AssistStatus::kOk:
      return "ok";
    case assist::AssistStatus::kEmpty:
      return "empty";
    case assist::AssistStatus::kBudgetTruncated:
      return "budgetTruncated";
    case assist::AssistStatus::kDiscarded:
      return "discarded";
    case assist::AssistStatus::kRejected:
      return "rejected";
  }
  return "empty";
}

/// Describes the proposed commands. A command this surface cannot render as a
/// patch is reported by type name rather than dropped: silence would read as
/// "the module proposed nothing".
void describe_commands(const assist::AssistResult& result, json::Object* document) {
  json::Array patches;
  json::Array unrendered;
  for (const auto& command : result.commands) {
    const auto* patch_command =
        dynamic_cast<const sonare::arrangement::PatchMidiClip*>(command.get());
    if (patch_command == nullptr) {
      unrendered.emplace_back(std::string(command->type_name()));
      continue;
    }
    const sonare::arrangement::MidiClipPatch& patch = patch_command->patch();
    json::Array added;
    for (const sonare::arrangement::MidiClipEvent& event : patch.add) {
      json::Object pod;
      pod["ppq"] = json::Value(event.ppq);
      pod["word0"] = json::Value(static_cast<double>(event.word0));
      pod["word1"] = json::Value(static_cast<double>(event.word1));
      added.emplace_back(std::move(pod));
    }
    json::Object entry;
    entry["clipId"] = json::Value(static_cast<double>(patch.clip_id));
    entry["add"] = json::Value(std::move(added));
    patches.emplace_back(std::move(entry));
  }
  (*document)["patches"] = json::Value(std::move(patches));
  (*document)["unrenderedCommands"] = json::Value(std::move(unrendered));
}

std::string build_document(const assist::AssistResult& result) {
  json::Object document;
  document["status"] = json::Value(std::string(status_text(result.diagnostics.status)));
  document["reason"] = json::Value(result.diagnostics.reason);
  document["iterationsConsumed"] =
      json::Value(static_cast<double>(result.diagnostics.iterations_consumed));
  document["slotsDiscarded"] = json::Value(static_cast<double>(result.diagnostics.slots_discarded));
  describe_commands(result, &document);
  json::Array payloads;
  for (const std::string& payload : result.candidate_payloads) {
    payloads.emplace_back(payload);
  }
  document["payloads"] = json::Value(std::move(payloads));
  return json::dump(json::Value(std::move(document)));
}

SonareError run_assist(SonareProject* project, const char* request_json, bool apply,
                       char** out_json) {
  SONARE_C_ZERO_OUTS(out_json);
  SONARE_C_REQUIRE_NONNULL(project);
  SONARE_C_REQUIRE_NONNULL(request_json);
  assist::AssistRequest request;
  bool want_generator = false;
  bool want_harmonizer = false;
  std::string error;
  if (!read_request(request_json, &request, &want_generator, &want_harmonizer, &error)) {
    return sonare_c_detail::refuse_with(SONARE_ERROR_INVALID_PARAMETER, error);
  }

  SONARE_C_REQUIRE_NONNULL(out_json);

  BuiltinModules modules;
  assist::AssistRegistry registry;
  registry.register_harmony_context(&modules.harmony);
  registry.register_dissonance_analyzer(&modules.dissonance);
  registry.register_judge(&modules.judge);
  if (want_generator) registry.register_generator(&modules.generator);
  if (want_harmonizer) registry.register_counterpoint(&modules.harmonizer);

  const sonare::arrangement::ProjectView view(project->history.project(),
                                              project->history.midi_content(), "sonare.builtin");
  assist::AssistResult result = assist::CompositionAssist(registry).run(view, request);

  if (result.diagnostics.status == assist::AssistStatus::kRejected) {
    return sonare_c_detail::refuse_with(SONARE_ERROR_INVALID_PARAMETER, result.diagnostics.reason);
  }

  // Allocate the success report before moving the commands into history.
  std::unique_ptr<char[]> document(copy_string(build_document(result)));

  // Applied as ONE transaction, so an assist run is one undo step rather than a
  // pile of per-module ones a user has to walk back individually.
  // A preview that stopped at a cooperative budget boundary may still carry
  // useful partial patches, but apply is a transaction boundary: only a fully
  // successful run is allowed to change the model or its undo history.
  if (apply && result.diagnostics.status == assist::AssistStatus::kOk && !result.commands.empty()) {
    if (!project->history.apply_transaction(std::move(result.commands))) {
      return sonare_c_detail::refuse_with(SONARE_ERROR_INVALID_STATE,
                                          "the assist edit was not applied to the project");
    }
  }

  *out_json = document.release();
  return SONARE_OK;
}

}  // namespace
#endif

const char* sonare_assist_module_ids(void) {
  SONARE_C_API_ENTRY;
  SONARE_C_TRY
#if defined(SONARE_WITH_ARRANGEMENT) && defined(SONARE_WITH_ASSIST)
  static thread_local std::string ids;
  ids = std::string(kGeneratorId) + "\n" + kHarmonizerId;
  return ids.c_str();
#else
  return sonare_c_detail::refuse_not_compiled_in_handle<const char>(sonare_c_detail::first_missing(
      sonare_c_detail::Feature::kArrangement, sonare_c_detail::Feature::kAssist));
#endif
  SONARE_C_CATCH_RETURN("")
}

SonareError sonare_project_assist_preview_json(const SonareProject* project,
                                               const char* request_json, char** out_json) {
  SONARE_C_API_ENTRY;
  SONARE_C_ZERO_OUTS(out_json);
#if defined(SONARE_WITH_ARRANGEMENT) && defined(SONARE_WITH_ASSIST)
  SONARE_C_TRY
  // const_cast is safe on this path: run_assist is called with apply = false and
  // never reaches the history's mutating side. The parameter stays const because
  // a preview that could take a mutable project would read as one that might use it.
  return run_assist(const_cast<SonareProject*>(project), request_json, false, out_json);
  SONARE_C_CATCH
#else
  return sonare_c_detail::refuse_not_compiled_in(
      sonare_c_detail::first_missing(sonare_c_detail::Feature::kArrangement,
                                     sonare_c_detail::Feature::kAssist),
      project, request_json, out_json);
#endif
}

SonareError sonare_project_assist_apply_json(SonareProject* project, const char* request_json,
                                             char** out_json) {
  SONARE_C_API_ENTRY;
  SONARE_C_ZERO_OUTS(out_json);
#if defined(SONARE_WITH_ARRANGEMENT) && defined(SONARE_WITH_ASSIST)
  SONARE_C_TRY
  return run_assist(project, request_json, true, out_json);
  SONARE_C_CATCH
#else
  return sonare_c_detail::refuse_not_compiled_in(
      sonare_c_detail::first_missing(sonare_c_detail::Feature::kArrangement,
                                     sonare_c_detail::Feature::kAssist),
      project, request_json, out_json);
#endif
}
