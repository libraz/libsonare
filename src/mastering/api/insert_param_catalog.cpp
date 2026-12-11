// Parameter, slot and chain catalogs: measured descriptors of every insert and chain key.
#include <algorithm>
#include <cctype>
#include <cmath>
#include <functional>
#include <limits>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "core/audio.h"
#include "mastering/api/chain.h"
#include "mastering/api/insert_construction.h"
#include "mastering/api/insert_factory.h"
#include "mastering/api/named_processor.h"
#include "mastering/api/param_field_tables.h"
#include "mastering/api/processor_params.h"
#include "mastering/api/retired_names.h"
#include "util/exception.h"
#include "util/insertion_sort.h"
#include "util/json_schema.h"
#include "util/number_format.h"
#include "util/parameter_checks.h"

namespace sonare::mastering::api {

using detail::build_insert;
using detail::ParamKind;
using detail::ParamMap;

namespace {

// Every key an empty build read or declared, sorted. A band's keys are read only
// while the band is active, so an empty build declares them instead.
std::vector<std::string> construction_keys(const ParamMap& params) {
  std::unordered_set<std::string> keys(params.probed_keys().begin(), params.probed_keys().end());
  for (const auto& [key, kind] : params.probed_kinds()) keys.insert(key);
  std::vector<std::string> names(keys.begin(), keys.end());
  insertion_sort(names.begin(), names.end());
  return names;
}

}  // namespace

void require_insert_metadata_processor(const std::string& name, bool insert_only) {
  static const auto inserts = insert_factory_names();
  if (std::find(inserts.begin(), inserts.end(), name) != inserts.end()) return;
  if (!insert_only) {
    static const auto offline = processor_names();
    static const auto pairs = pair_processor_names();
    if (std::find(offline.begin(), offline.end(), name) != offline.end() ||
        std::find(pairs.begin(), pairs.end(), name) != pairs.end()) {
      return;
    }
  }
  throw SonareException(ErrorCode::InvalidParameter,
                        "unknown insert processor: " + name + retired_processor_note(name));
}

std::vector<std::string> insert_param_names(const std::string& name) {
  require_insert_metadata_processor(name, /*insert_only=*/true);
  // Build the processor against an empty param map: every config builder probes
  // or declares the keys it reads (falling back to defaults when absent), so
  // those are exactly the parameter names this processor consumes. The
  // throwaway processor is discarded immediately.
  ParamMap params;
  auto processor = build_insert(name, params);
  if (processor == nullptr) {
    return {};
  }
  return construction_keys(params);
}

namespace {

// Reads and validates the configuration the offline form of @p name reads from @p params; false
// when that form has no reader of its own. A repair stage is not an insert, and the offline amp
// sim has no IR channel, so the catalog measures these builders where it would otherwise measure
// an insert's construction.
bool read_offline_config(const std::string& name, const ParamMap& params) {
  if (name == "repair.declick") {
    (void)detail::declick_config(params);
  } else if (name == "repair.declip") {
    (void)detail::declip_config(params);
  } else if (name == "repair.decrackle") {
    (void)detail::decrackle_config(params);
  } else if (name == "repair.dehum") {
    (void)detail::dehum_config(params);
  } else if (name == "repair.denoiseClassical") {
    (void)detail::denoise_classical_config(params);
  } else if (name == "repair.dereverbClassical") {
    (void)detail::dereverb_classical_config(params);
  } else if (name == "repair.trimSilence") {
    (void)detail::trim_silence_config(params);
  } else if (name == "saturation.ampSim") {
    saturation::AmpSim amp(detail::amp_sim_config(params));
    detail::apply_amp_cab_ir(params, amp);
  } else {
    return false;
  }
  return true;
}

// True when @p name is a repair stage, whose ids all sit under `repair.`.
bool is_repair_stage(const std::string& name) { return name.rfind("repair.", 0) == 0; }

// Set while the offline descriptor of a processor is measured. One with an insert form is
// otherwise measured as that insert, which reads a different set.
thread_local bool measuring_offline_form = false;

class OfflineFormMeasurement {
 public:
  OfflineFormMeasurement() : previous_(measuring_offline_form) { measuring_offline_form = true; }
  ~OfflineFormMeasurement() { measuring_offline_form = previous_; }
  OfflineFormMeasurement(const OfflineFormMeasurement&) = delete;
  OfflineFormMeasurement& operator=(const OfflineFormMeasurement&) = delete;

 private:
  bool previous_;
};

// Set while a coupled key's own domain is measured: a refusal that only relates the value to a
// sibling's default then counts as accepted, so the bounds found are the key's alone.
thread_local bool measuring_own_domain = false;

class OwnDomainMeasurement {
 public:
  OwnDomainMeasurement() : previous_(measuring_own_domain) { measuring_own_domain = true; }
  ~OwnDomainMeasurement() { measuring_own_domain = previous_; }
  OwnDomainMeasurement(const OwnDomainMeasurement&) = delete;
  OwnDomainMeasurement& operator=(const OwnDomainMeasurement&) = delete;

 private:
  bool previous_;
};

// A relation refusal is the value held against its siblings; only an own-domain probe accepts it.
bool accepted_despite(const SonareParameterRefusal& e) {
  return measuring_own_domain && e.form() == SonareParameterRefusal::Form::Relation;
}

// A flat chain stage: its key prefix and the catalog processor its keys are, or nullptr.
struct ChainStage {
  const char* prefix;
  const char* processor;
};

// In execution order. The multiband prefix covers the crossover; its bands are kChainBandList.
constexpr ChainStage kChainStages[] = {
    {"repair.declick", "repair.declick"},
    {"repair.declip", "repair.declip"},
    {"repair.decrackle", "repair.decrackle"},
    {"repair.dehum", "repair.dehum"},
    {"repair.dereverb", "repair.dereverbClassical"},
    {"repair.denoise", "repair.denoiseClassical"},
    {"eq.tilt", "eq.tilt"},
    {"dynamics.deesser", "dynamics.deesser"},
    {"dynamics.transientShaper", "dynamics.transientShaper"},
    {"dynamics.compressor", "dynamics.compressor"},
    {"dynamics.multibandComp", "multiband.compressor"},
    {"saturation.tape", "saturation.tape"},
    {"saturation.exciter", "saturation.exciter"},
    {"spectral.airBand", "spectral.airBand"},
    {"stereo.imager", "stereo.imager"},
    {"stereo.monoMaker", "stereo.monoMaker"},
    {"maximizer.truePeakLimiter", "maximizer.truePeakLimiter"},
    {"loudness", nullptr},
};

// A multiband band is the chain compressor's fields at any index, past the insert's nine bands.
constexpr const char* kChainBandList = "dynamics.multibandComp.bands";
constexpr const char* kChainBandProcessor = "dynamics.compressor";
constexpr const char* kChainCutoffList = "dynamics.multibandComp.crossover.cutoffsHz";
constexpr const char* kChainCutoffScalarPattern = "dynamics.multibandComp.cutoff{i}Hz";
constexpr std::size_t kChainMinCutoffs = kMinMultibandBands - 1u;
constexpr std::size_t kChainMaxCutoffs = kMaxMultibandBands - 1u;

struct ChainList {
  const char* key;
  const char* processor;
  std::size_t min_items;
  std::size_t max_items;
};

constexpr ChainList kChainLists[] = {
    {kChainCutoffList, nullptr, kChainMinCutoffs, kChainMaxCutoffs},
    {kChainBandList, kChainBandProcessor, kMinMultibandBands, kMaxMultibandBands},
    {kChainCutoffScalarPattern, nullptr, kChainMinCutoffs, kChainMaxCutoffs},
};

// The name the chain-only keys are measured under; no processor id starts with '#'.
constexpr const char* kChainOnlyProbe = "#chain";

std::string chain_enabled_key(const ChainStage& stage) {
  return std::string(stage.prefix) + ".enabled";
}

// Declares the flat chain keys no processor describes and applies @p params through the chain's
// own parser and validator, so a measured bound is the one the chain refuses past.
bool read_chain_only_config(const ParamMap& params) {
  const MasteringChainConfig defaults;
  std::vector<Param> supplied;
  const auto supply_if_given = [&](const std::string& key, const std::string& spelled,
                                   double value) {
    if (params.find(key) != params.end()) supplied.push_back(Param{spelled, value});
  };
  for (const ChainStage& stage : kChainStages) {
    const std::string key = chain_enabled_key(stage);
    bool enabled = chain_config_parameter_value(defaults, key).value_or(0.0) != 0.0;
    detail::read_field(params, key.c_str(), enabled);
    supply_if_given(key, key, enabled ? 1.0 : 0.0);
  }
  // The field table names its metadata as detail does.
  using detail::kDb;
  using detail::kDbfs;
  using detail::kDbtp;
  using detail::kLufs;
  using detail::kMsLog;
  using detail::kNone;
  using detail::kRatio;
#define X(jkey, member, meta)                                                            \
  {                                                                                      \
    auto field = defaults.loudness.member;                                               \
    detail::read_field(params, "loudness." jkey, field, meta);                           \
    supply_if_given("loudness." jkey, "loudness." jkey, detail::field_as_double(field)); \
  }
  SONARE_FIELDS_LOUDNESS(X)
#undef X
  // The chain refuses a kernel outside [1, kMaxFirKernelSize] whatever the crossover mode.
  const std::string fir_key = "dynamics.multibandComp.crossover.firKernelSize";
  int fir_kernel_size = defaults.dynamics.multiband_comp.config.crossover.fir_kernel_size;
  detail::read_field(params, fir_key.c_str(), fir_kernel_size, detail::kSamples);
  supply_if_given(fir_key, fir_key, fir_kernel_size);
  // The crossover's slope and mode are chain keys too, read as the multiband insert reads them.
  const auto& crossover = defaults.dynamics.multiband_comp.config.crossover;
  const std::string slope_key = "dynamics.multibandComp.crossover.slope";
  const std::string mode_key = "dynamics.multibandComp.crossover.mode";
  supply_if_given(
      slope_key, slope_key,
      static_cast<double>(detail::read_enum(params, slope_key.c_str(), crossover.slope)));
  supply_if_given(mode_key, mode_key,
                  static_cast<double>(detail::read_enum(params, mode_key.c_str(), crossover.mode)));
  // A cutoff element has no single default: declared, not read.
  const std::pair<std::string, detail::ParamMeta> undefaulted[] = {
      {kChainCutoffList, detail::kHzLog}, {kChainCutoffScalarPattern, detail::kHzLog}};
  for (const auto& [key, meta] : undefaulted) {
    detail::declare_number(params, key, meta);
    const auto given = params.find(key);
    if (given == params.end()) continue;
    supplied.push_back(Param{std::string(kChainCutoffList) + ".0", given->second});
  }
  validate_mastering_chain_config(parse_chain_config_params(supplied.data(), supplied.size()));
  return true;
}

// Whether @p name, an insert or a repair stage, constructs from @p params. Throws what
// construction throws.
bool constructs(const std::string& name, const ParamMap& params) {
  if (name == kChainOnlyProbe) return read_chain_only_config(params);
  if (measuring_offline_form) return read_offline_config(name, params);
  return build_insert(name, params) != nullptr || read_offline_config(name, params);
}

// What an insert's empty build declares, memoized because every probe of the
// catalog's measurement asks for it.
const ParamMap& empty_build(const std::string& name) {
  static thread_local std::unordered_map<std::string, ParamMap> memo;
  const std::string key = measuring_offline_form ? name + "#offline" : name;
  const auto cached = memo.find(key);
  if (cached != memo.end()) return cached->second;
  ParamMap params;
  (void)constructs(name, params);
  return memo.emplace(key, std::move(params)).first->second;
}

using SlotList = std::vector<std::pair<std::string, detail::SlotDeclaration>>;

const std::pair<std::string, detail::SlotDeclaration>* find_slot(const SlotList& slots,
                                                                 const std::string& name) {
  for (const auto& slot : slots) {
    if (slot.first == name) return &slot;
  }
  return nullptr;
}

// The innermost slot @p key belongs to: the longest declared name it extends
// by a dot. Membership is by prefix because a slot's keys are built as
// `<slot>.<field>`.
const std::pair<std::string, detail::SlotDeclaration>* slot_of(const SlotList& slots,
                                                               const std::string& key) {
  const std::pair<std::string, detail::SlotDeclaration>* best = nullptr;
  for (const auto& slot : slots) {
    const std::string& prefix = slot.first;
    if (key.size() > prefix.size() && key.compare(0, prefix.size(), prefix) == 0 &&
        key[prefix.size()] == '.' && (best == nullptr || prefix.size() > best->first.size())) {
      best = &slot;
    }
  }
  return best;
}

// Cutoffs the crossover must have for @p key's slot, and each enclosing one, to exist.
int required_crossover_cutoffs(const SlotList& slots, const std::string& key) {
  int required = 0;
  for (const auto* slot = slot_of(slots, key); slot != nullptr;
       slot = slot->second.parent.empty() ? nullptr : find_slot(slots, slot->second.parent)) {
    required = std::max(required, slot->second.min_crossover_cutoffs);
  }
  return required;
}

}  // namespace

std::vector<Param> insert_probe_params(const std::string& name, const std::string& key,
                                       double value) {
  std::vector<Param> params{Param{key, value}};
  if (name == "effects.gsEfx") {
    // TYPE is a paired selector, so a single-key probe gets the other byte at zero.
    if (key == "typeMsb") params.push_back(Param{"typeLsb", 0.0});
    if (key == "typeLsb") params.push_back(Param{"typeMsb", 0.0});
  }
  // A presence-gated slot exists once @p key itself is supplied. A crossover
  // band past the default split needs more cutoffs: the default ones as they
  // are, then the rest spread log-evenly above the last of them.
  const ParamMap& declared = empty_build(name);
  const int required = required_crossover_cutoffs(declared.declared_slots(), key);
  const std::vector<float> defaults = multiband::CrossoverConfig{}.cutoffs_hz;
  const int default_count = static_cast<int>(defaults.size());
  if (required > default_count) {
    constexpr double kHighestCutoffHz = 16000.0;
    const double last_default = defaults.empty() ? 20.0 : static_cast<double>(defaults.back());
    const int extra = required - default_count;
    for (int index = 0; index < required; ++index) {
      const double cutoff =
          index < default_count
              ? static_cast<double>(defaults[static_cast<size_t>(index)])
              : last_default * std::pow(kHighestCutoffHz / last_default,
                                        static_cast<double>(index - default_count + 1) / extra);
      params.push_back(Param{"cutoff" + std::to_string(index) + "Hz", cutoff});
    }
  }
  return params;
}

namespace {

void append_json_string(std::string& out, const std::string& text) {
  out += '"';
  out += text;
  out += '"';
}

// ---------------------------------------------------------------------------
// Parameter bound measurement
//
// Validation is hand-written per processor as a throw out of the config
// constructor, with no declared bounds interface, so the catalog MEASURES the
// bounds rather than mirroring them — the same discipline as the synth's clamp
// probe. A candidate goes through `build_insert` with every other parameter at
// its default, and whether construction throws is the answer. What is published
// is a hard constraint (outside it is an error, not a clip), not a recommended
// UI range: an unvalidated gain reports as unbounded.
//
// Measuring at the DEFAULT configuration makes a bound conservative rather than
// wrong: a validator coupling two parameters yields the interval one accepts
// while the other sits at its default (`maximizer.adaptiveRelease`), and a
// sample-rate-derived bound reflects the pre-prepare rate (the EQ band ceiling
// reads 24 kHz and rises once prepared higher). The siblings that move a bound beyond what a
// `dependsOn` relation states are published as `coupledWith`.
//
// Measuring rather than declaring costs three things. The probe visits
// |value| <= kBoundProbeLimit, and anything beyond reports null, which reads the
// same as "no validation". A boundary is bisected and rounded, so an EXCLUSIVE
// bound publishes its limit value — a `> 0` validator reports `min: 0` and still
// rejects 0 — which is why each published bound is probed once more and
// flagged exclusive when it is itself rejected. Parameters the config builder
// never reads, and booleans, are not probed at all.
// ---------------------------------------------------------------------------

constexpr double kBoundProbeLimit = 1.0e6;
constexpr double kBoundZeroSnap = 1.0e-9;
constexpr double kBoundAbsoluteTolerance = 1.0e-12;
constexpr double kBoundRelativeTolerance = 1.0e-9;
constexpr int kBoundSignificantDigits = 6;
constexpr int kBoundMaxBisections = 64;

// Probe points, ascending. Decade-spaced so a boundary anywhere in the window is
// bracketed by two neighbours, with the sub-unit decades filled in because most
// audio parameters that ARE bounded are bounded at 0, 1 or 2.
const std::vector<double>& bound_probe_points() {
  static const std::vector<double> points = [] {
    static constexpr double kMagnitudes[] = {
        1.0e-6, 1.0e-3, 1.0e-2, 1.0e-1, 1.0, 10.0, 100.0, 1.0e3, 1.0e4, 1.0e5, kBoundProbeLimit};
    std::vector<double> values;
    values.reserve(2 * std::size(kMagnitudes) + 1);
    for (size_t index = std::size(kMagnitudes); index > 0; --index) {
      values.push_back(-kMagnitudes[index - 1]);
    }
    values.push_back(0.0);
    for (const double magnitude : kMagnitudes) values.push_back(magnitude);
    return values;
  }();
  return points;
}

ParamMap probe_map(const std::string& name, const std::string& key, double value,
                   const std::vector<Param>& siblings = {}) {
  std::vector<Param> list = insert_probe_params(name, key, value);
  list.insert(list.end(), siblings.begin(), siblings.end());
  ParamMap probe = detail::make_map(list);
  probe.stop_recording_declarations();
  return probe;
}

// Whether a value is accepted, as measured through one construction path.
using AcceptFn = std::function<bool(double)>;

// Probe verdicts shared, while one insert is catalogued, by keys that differ only in their
// indices: `band3.q` builds with a value exactly when `band0.q` does, so each index-free shape
// is built once per value. A slow test holds every insert to the key-by-key measurement.
using SharedProbeVerdicts = std::unordered_map<std::string, bool>;
thread_local SharedProbeVerdicts* t_shared_probe_verdicts = nullptr;

class ScopedSharedProbeVerdicts {
 public:
  ScopedSharedProbeVerdicts() : previous_(t_shared_probe_verdicts) {
    t_shared_probe_verdicts = &verdicts_;
  }
  ~ScopedSharedProbeVerdicts() { t_shared_probe_verdicts = previous_; }
  ScopedSharedProbeVerdicts(const ScopedSharedProbeVerdicts&) = delete;
  ScopedSharedProbeVerdicts& operator=(const ScopedSharedProbeVerdicts&) = delete;

 private:
  SharedProbeVerdicts verdicts_;
  SharedProbeVerdicts* previous_;
};

// @p probe's verdict, or the one an earlier key of the same shape got for the same value and rate.
template <typename Probe>
bool shared_probe_verdict(const std::string& name, const std::string& key, double value,
                          double sample_rate, const Probe& probe) {
  if (t_shared_probe_verdicts == nullptr) return probe();
  std::string shape = name;
  shape += '\n';
  for (const char c : key) {
    if (std::isdigit(static_cast<unsigned char>(c)) == 0) {
      shape += c;
    } else if (shape.back() != '#') {
      shape += '#';
    }
  }
  shape += '\n';
  shape.append(reinterpret_cast<const char*>(&value), sizeof(value));
  shape.append(reinterpret_cast<const char*>(&sample_rate), sizeof(sample_rate));
  shape += measuring_own_domain ? 'd' : 'a';
  const auto found = t_shared_probe_verdicts->find(shape);
  if (found != t_shared_probe_verdicts->end()) return found->second;
  const bool verdict = probe();
  t_shared_probe_verdicts->emplace(std::move(shape), verdict);
  return verdict;
}

// Whether construction accepts @p value for @p key with every other parameter
// at its default, or at the value @p siblings gives it (released to 1, or pinned to a choice).
// An unknown name yields no processor and so accepts nothing, which keeps a caller from
// measuring bounds against a processor that does not exist in this build configuration.
bool insert_accepts(const std::string& name, const std::string& key, double value,
                    const std::vector<Param>& siblings = {}) {
  const auto probe = [&] {
    try {
      return constructs(name, probe_map(name, key, value, siblings));
    } catch (const SonareParameterRefusal& e) {
      return accepted_despite(e);
    } catch (...) {
      return false;
    }
  };
  // Given siblings are named by index, so such a probe is the key's own.
  return siblings.empty() ? shared_probe_verdict(name, key, value, 0.0, probe) : probe();
}

// insert_accepts, then prepared: a processor may refuse a selection only once
// it knows its rate (a linear-phase EQ has no all-pass response to realize).
bool insert_accepts_at_rate(const std::string& name, const std::string& key, double value,
                            double sample_rate) {
  return shared_probe_verdict(name, key, value, sample_rate, [&] {
    try {
      const ParamMap probe = probe_map(name, key, value);
      if (name == kChainOnlyProbe) return read_chain_only_config(probe);
      if (measuring_offline_form) return read_offline_config(name, probe);
      auto processor = build_insert(name, probe, nullptr, sample_rate);
      if (processor == nullptr) return read_offline_config(name, probe);
      processor->prepare(sample_rate, kInsertProbeBlockSize, 1);
      return true;
    } catch (const SonareParameterRefusal& e) {
      return accepted_despite(e);
    } catch (...) {
      return false;
    }
  });
}

bool insert_accepts_prepared(const std::string& name, const std::string& key, double value) {
  return insert_accepts_at_rate(name, key, value, kInsertProbeSampleRate);
}

// Narrows a bracket whose ends disagree down to the extreme value construction
// still accepts. Integer-valued parameters bisect over integers: the flat
// surface rounds the value before it reaches the field, so a real-valued
// midpoint would report a bound halfway between two accepted settings.
double bisect_accepted_boundary(const AcceptFn& accepts, double rejected, double accepted,
                                bool integer_valued) {
  if (integer_valued) {
    long long accepted_step = std::llround(accepted);
    long long rejected_step = std::llround(rejected);
    while (std::llabs(rejected_step - accepted_step) > 1) {
      const long long middle = accepted_step + (rejected_step - accepted_step) / 2;
      if (accepts(static_cast<double>(middle))) {
        accepted_step = middle;
      } else {
        rejected_step = middle;
      }
    }
    return static_cast<double>(accepted_step);
  }
  for (int step = 0; step < kBoundMaxBisections; ++step) {
    const double tolerance =
        std::max(kBoundAbsoluteTolerance, kBoundRelativeTolerance * std::fabs(accepted));
    if (std::fabs(accepted - rejected) <= tolerance) break;
    const double middle = 0.5 * (rejected + accepted);
    if (middle == rejected || middle == accepted) break;
    if (accepts(middle)) {
      accepted = middle;
    } else {
      rejected = middle;
    }
  }
  return accepted;
}

// Rounds the accepted end of a bisected bracket toward the accepted side, so a
// published bound is never beyond what construction accepts. The bisection
// residue and the config fields' float resolution are added back first: an
// accepted value a hair inside a limit that is itself a 6-digit number must
// publish that number, not the step below it.
double settle_measured_bound(double accepted, bool is_max) {
  if (std::fabs(accepted) < kBoundZeroSnap || !std::isfinite(accepted)) return 0.0;
  const double slack =
      std::max(kBoundAbsoluteTolerance,
               std::max(kBoundRelativeTolerance,
                        static_cast<double>(std::numeric_limits<float>::epsilon())) *
                   std::fabs(accepted));
  const double exponent = std::ceil(std::log10(std::fabs(accepted)));
  const double scale = std::pow(10.0, static_cast<double>(kBoundSignificantDigits) - exponent);
  if (!std::isfinite(scale) || scale == 0.0) return accepted;
  const double settled = is_max ? std::floor((accepted + slack) * scale) / scale
                                : std::ceil((accepted - slack) * scale) / scale;
  return std::fabs(settled) < kBoundZeroSnap ? 0.0 : settled;
}

// Bisects from @p rejected to @p accepted, settles the bound toward the accepted side and
// reports whether construction refuses the settled value itself.
double settle_side(const AcceptFn& accepts, double rejected, double accepted, bool integer_valued,
                   bool is_max, bool* exclusive) {
  const double bound = settle_measured_bound(
      bisect_accepted_boundary(accepts, rejected, accepted, integer_valued), is_max);
  *exclusive = !accepts(bound);
  return bound;
}

struct MeasuredBounds {
  bool has_min = false;
  double min = 0.0;
  bool min_exclusive = false;
  bool has_max = false;
  double max = 0.0;
  bool max_exclusive = false;
  bool max_follows_nyquist = false;
};

MeasuredBounds measure_bounds(const std::string& name, const std::string& key, bool integer_valued,
                              const std::vector<Param>& siblings = {}) {
  const AcceptFn accepts = [&](double value) { return insert_accepts(name, key, value, siblings); };
  // The default is accepted by construction, so an accepted interval that sits between two
  // decades (a gate threshold in [-90, -12]) still has a probe point inside it.
  std::vector<double> points = bound_probe_points();
  size_t default_index = points.size();
  const auto& declared_defaults = empty_build(name).probed_defaults();
  const auto declared_default = declared_defaults.find(key);
  if (declared_default != declared_defaults.end() && !declared_default->second.ambiguous &&
      std::isfinite(declared_default->second.value) &&
      std::fabs(declared_default->second.value) <= kBoundProbeLimit &&
      std::find(points.begin(), points.end(), declared_default->second.value) == points.end()) {
    const auto at = points.insert(
        std::upper_bound(points.begin(), points.end(), declared_default->second.value),
        declared_default->second.value);
    default_index = static_cast<size_t>(at - points.begin());
  }
  // Each side stops at the first probe point it accepts, so an unconstrained
  // parameter — the majority — costs exactly two builds: the window's two ends
  // both build and there is nothing to narrow. Walking inward is also what makes
  // the answer independent of any assumption about the accepted set's shape:
  // the extreme probe alone decides whether a bound is reported at all.
  size_t lowest_accepted = points.size();
  for (size_t index = 0; index < points.size(); ++index) {
    if (accepts(points[index])) {
      lowest_accepted = index;
      break;
    }
  }
  // Nothing in the window builds. That is not a bound, it is a processor this
  // key cannot configure at all, so the catalog states no limit rather than an
  // empty interval no host could satisfy.
  if (lowest_accepted == points.size()) return {};
  size_t highest_accepted = lowest_accepted;
  for (size_t index = points.size(); index > lowest_accepted; --index) {
    if (accepts(points[index - 1])) {
      highest_accepted = index - 1;
      break;
    }
  }

  MeasuredBounds bounds;
  if (lowest_accepted > 0) {
    bounds.has_min = true;
    bounds.min = settle_side(accepts, points[lowest_accepted - 1], points[lowest_accepted],
                             integer_valued, false, &bounds.min_exclusive);
  }
  if (highest_accepted + 1 < points.size()) {
    bounds.has_max = true;
    bounds.max = settle_side(accepts, points[highest_accepted + 1], points[highest_accepted],
                             integer_valued, true, &bounds.max_exclusive);
  }
  // Only the default builds, and bisecting from it finds no width: it is accepted because a
  // sibling sits at its own default, which bounds nothing, so the key is reported unbounded
  // as when no point builds at all.
  if (lowest_accepted == default_index && highest_accepted == default_index && bounds.has_min &&
      bounds.has_max && bounds.min >= bounds.max) {
    return {};
  }
  return bounds;
}

// Second rate the ceiling is measured at, to tell a ceiling that follows the
// processing rate's Nyquist from one that does not.
constexpr double kNyquistProbeSampleRate = 44100.0;
constexpr double kNyquistMatchTolerance = 1.0e-4;

// Whether the ceiling of @p key rises and falls with half the processing rate:
// prepared at a second rate, the largest accepted value lands on that rate's
// Nyquist. Only an exclusive ceiling can follow it, and the measured `max` is
// kept as the number at the probe rate.
bool max_follows_nyquist(const std::string& name, const std::string& key,
                         const MeasuredBounds& bounds) {
  if (!bounds.has_max || !bounds.max_exclusive) return false;
  const AcceptFn accepts = [&](double value) {
    return insert_accepts_at_rate(name, key, value, kNyquistProbeSampleRate);
  };
  const double inside = bounds.max * (1.0 - 1.0e-3);
  if (accepts(inside)) return false;
  const double accepted = bounds.has_min ? 0.5 * (bounds.min + bounds.max) : 0.5 * bounds.max;
  if (!accepts(accepted)) return false;
  const double nyquist = 0.5 * kNyquistProbeSampleRate;
  const double ceiling = bisect_accepted_boundary(accepts, inside, accepted, false);
  return std::fabs(ceiling - nyquist) <= kNyquistMatchTolerance * nyquist;
}

// Replaces the ceiling of a Nyquist-following key with the one accepted when the
// insert is built and prepared at @p sample_rate.
void measure_ceiling_at_rate(const std::string& name, const std::string& key, double sample_rate,
                             MeasuredBounds* bounds) {
  const AcceptFn accepts = [&](double value) {
    return insert_accepts_at_rate(name, key, value, sample_rate);
  };
  // The insert is built at @p sample_rate, so its ceiling is that rate's Nyquist, not the
  // rate-less probe cap in `bounds->max`.
  const double ceiling = 0.5 * sample_rate;
  const double rejected = std::max(bounds->max, ceiling) * (1.0 + 1.0e-3);
  const double accepted = bounds->has_min ? 0.5 * (bounds->min + ceiling) : 0.5 * ceiling;
  if (accepts(rejected) || !accepts(accepted)) return;
  bounds->max = settle_side(accepts, rejected, accepted, false, true, &bounds->max_exclusive);
}

// The declared values of an enum key that construction accepts.
std::vector<detail::EnumChoice> measure_enum_choices(
    const std::string& name, const std::string& key,
    const std::vector<detail::EnumChoice>& declared) {
  std::vector<detail::EnumChoice> accepted;
  for (const detail::EnumChoice& choice : declared) {
    if (insert_accepts_prepared(name, key, static_cast<double>(choice.value))) {
      accepted.push_back(choice);
    }
  }
  return accepted;
}

// Integers scanned above a whole-number key's measured minimum. Bisection stops
// at the first hole of a set such as {1, 2, 4, 8}, so the scan does not start
// from the measured maximum.
constexpr long long kIntegerChoiceScanWidth = 64;

// The accepted integers of @p key when they are a closed set with holes. An
// interval is left to the bounds; a set with holes still open at the top of the
// scan keeps its minimum only, since bisecting it for a maximum lands in a hole.
// @p stride receives the spacing of such an open set when it is every scanned
// integer one stride apart from the minimum, and 0 otherwise.
bool measure_integer_choices(const std::string& name, const std::string& key, double min,
                             std::vector<detail::EnumChoice>* out, bool* open_with_holes,
                             long long* stride, const std::vector<Param>& siblings) {
  const long long first = std::llround(min);
  std::vector<long long> accepted;
  bool top_accepted = false;
  for (long long value = first; value <= first + kIntegerChoiceScanWidth; ++value) {
    top_accepted = insert_accepts(name, key, static_cast<double>(value), siblings);
    if (top_accepted) accepted.push_back(value);
  }
  if (accepted.empty()) return false;
  const bool contiguous =
      accepted.back() - accepted.front() + 1 == static_cast<long long>(accepted.size());
  if (contiguous) return false;
  if (top_accepted) {
    *open_with_holes = true;
    *stride = accepted.size() > 1 ? accepted[1] - accepted[0] : 0;
    for (size_t index = 1; index < accepted.size() && *stride > 0; ++index) {
      if (accepted[index] - accepted[index - 1] != *stride) *stride = 0;
    }
    return false;
  }
  out->clear();
  for (const long long value : accepted) {
    out->push_back(detail::EnumChoice{std::to_string(value), static_cast<int>(value)});
  }
  return true;
}

// The ceiling of an open integer set one @p stride apart from @p base (a grain taking 0 and
// the multiples of 4), bisected over the stride so no probe lands in a hole. False when the
// set is still accepted at the probe limit.
bool measure_strided_ceiling(const std::string& name, const std::string& key, long long base,
                             long long stride, const std::vector<Param>& siblings, double* out) {
  const auto accepts = [&](long long step) {
    return insert_accepts(name, key, static_cast<double>(base + step * stride), siblings);
  };
  const long long limit = static_cast<long long>(kBoundProbeLimit) / stride;
  long long accepted = kIntegerChoiceScanWidth / stride;
  long long rejected = accepted;
  while (accepts(rejected)) {
    accepted = rejected;
    if (rejected >= limit) return false;
    rejected = std::min(limit, rejected * 2);
  }
  while (rejected - accepted > 1) {
    const long long middle = accepted + (rejected - accepted) / 2;
    if (accepts(middle)) {
      accepted = middle;
    } else {
      rejected = middle;
    }
  }
  *out = static_cast<double>(base + accepted * stride);
  return true;
}

// The lowest member of an open integer set one @p stride apart from the accepted @p origin.
// Bisecting over the integers can stop at any member once a hole sits between the probes.
long long measure_strided_floor(const std::string& name, const std::string& key, long long origin,
                                long long stride, const std::vector<Param>& siblings) {
  const auto accepts = [&](long long step) {
    return insert_accepts(name, key, static_cast<double>(origin - step * stride), siblings);
  };
  const long long limit = static_cast<long long>(kBoundProbeLimit) / stride;
  long long accepted = 0;
  long long rejected = 1;
  while (accepts(rejected)) {
    accepted = rejected;
    if (rejected >= limit) return origin - accepted * stride;
    rejected = std::min(limit, rejected * 2);
  }
  while (rejected - accepted > 1) {
    const long long middle = accepted + (rejected - accepted) / 2;
    if (accepts(middle)) {
      accepted = middle;
    } else {
      rejected = middle;
    }
  }
  return origin - accepted * stride;
}

// Largest power of two scanned for a size-like key. A set that still accepts it has no closed
// top to list, and is left to its bounds.
constexpr int kMaxPowerOfTwoExponent = 20;

// The accepted powers of two of a whole-number key whose default is one and whose
// neighbours are all refused. Every accepted power of two is checked against the
// integers beside it, so a key that merely accepts a range containing powers of two
// is left to its bounds. @p released puts the siblings that bound the key from below at 1, so
// the list holds every size the stage takes at some valid sibling value.
bool measure_power_of_two_choices(const std::string& name, const std::string& key, double fallback,
                                  const std::vector<Param>& released,
                                  std::vector<detail::EnumChoice>* out) {
  const auto accepts = [&](double value) { return insert_accepts(name, key, value, released); };
  const long long start = std::llround(fallback);
  if (start < 2 || (start & (start - 1)) != 0) return false;
  if (accepts(static_cast<double>(start + 1)) || accepts(static_cast<double>(start - 1))) {
    return false;
  }
  out->clear();
  for (int exponent = 0; exponent <= kMaxPowerOfTwoExponent; ++exponent) {
    const long long value = 1LL << exponent;
    if (!accepts(static_cast<double>(value))) continue;
    if (exponent == kMaxPowerOfTwoExponent) return false;
    if (value > 2 &&
        (accepts(static_cast<double>(value + 1)) || accepts(static_cast<double>(value - 1)) ||
         accepts(static_cast<double>(value + value / 2)))) {
      return false;
    }
    out->push_back(detail::EnumChoice{std::to_string(value), static_cast<int>(value)});
  }
  return out->size() > 1;
}

// The siblings that bound @p key from below (`key ge/gt factor * sibling`), each at 1.
std::vector<Param> lower_bounding_siblings_at_one(const ParamMap& params, const std::string& key) {
  std::vector<Param> released;
  const auto depends = params.probed_depends().find(key);
  if (depends == params.probed_depends().end()) return released;
  for (const auto& dependency : depends->second) {
    if (dependency.relation == detail::Relation::Ge ||
        dependency.relation == detail::Relation::Gt) {
      released.push_back(Param{dependency.key, 1.0});
    }
  }
  return released;
}

// Renders a catalog number as JSON text. The precision is the shortest that
// round-trips through `float` — the storage nearly every mastering config field
// uses — widened so a value with an integer part never comes out in exponent
// form. Formatting is locale-independent because a host that switched
// LC_NUMERIC would otherwise emit a decimal comma into a JSON document.
std::string format_catalog_number(double value) {
  if (!std::isfinite(value)) return "null";
  int integer_digits = 1;
  const double magnitude = std::fabs(value);
  if (magnitude >= 1.0) {
    integer_digits = static_cast<int>(std::floor(std::log10(magnitude))) + 1;
  }
  std::string widest;
  for (int precision = 1; precision <= std::numeric_limits<double>::max_digits10; ++precision) {
    widest = sonare::util::format_general(value, std::max(precision, integer_digits));
    double round_trip = 0.0;
    if (!sonare::util::parse_double(widest.data(), widest.data() + widest.size(), &round_trip)) {
      continue;
    }
    if (static_cast<float>(round_trip) == static_cast<float>(value)) return widest;
  }
  return widest;
}

const char* catalog_type(ParamKind kind, bool is_enum) {
  switch (kind) {
    case ParamKind::Boolean:
      return "boolean";
    case ParamKind::String:
      return "string";
    case ParamKind::Array:
      return "array";
    case ParamKind::Integer:
    case ParamKind::Number:
      break;
  }
  return is_enum ? "enum" : "number";
}

// A bound that is the sibling's default scaled by the declared factor is that dependency read at
// the sibling's default, not a limit of the key's own; dependsOn carries it live, so it is not
// published.
void drop_dependency_bounds(const ParamMap& params, const std::string& key, long long stride,
                            MeasuredBounds* bounds) {
  const auto depends = params.probed_depends().find(key);
  if (depends == params.probed_depends().end()) return;
  constexpr double kRestatesTolerance = 1.0e-9;
  for (const auto& dependency : depends->second) {
    const auto sibling = params.probed_defaults().find(dependency.key);
    if (sibling == params.probed_defaults().end() || sibling->second.ambiguous) continue;
    const double at_default = dependency.factor * sibling->second.value;
    const bool upper =
        dependency.relation == detail::Relation::Le || dependency.relation == detail::Relation::Lt;
    // A strided key stops at the last stride inside the sibling's limit, which restates it too.
    const double reach = static_cast<double>(std::max(stride - 1, 0LL)) + kRestatesTolerance;
    if (upper && bounds->has_max && bounds->max - at_default <= kRestatesTolerance &&
        at_default - bounds->max <= reach) {
      bounds->has_max = false;
      bounds->max_exclusive = false;
    } else if (!upper && bounds->has_min && at_default - bounds->min <= kRestatesTolerance &&
               bounds->min - at_default <= reach) {
      bounds->has_min = false;
      bounds->min_exclusive = false;
    }
  }
}

// A logarithmic axis needs a positive lower end and a finite top: the unit's floor and ceiling
// fill what the reader left undeclared, and a positive accepted minimum is already the floor.
void resolve_log_axis(detail::Unit unit, const MeasuredBounds& bounds, double* ui_min,
                      double* ui_max) {
  const bool minimum_is_floor = bounds.has_min && bounds.min > 0.0;
  if (std::isnan(*ui_min) && !minimum_is_floor) *ui_min = detail::log_axis_floor(unit);
  const double low = std::isnan(*ui_min) ? bounds.min : *ui_min;
  if (std::isnan(*ui_max) && !bounds.has_max) {
    *ui_max = std::max(detail::log_axis_ceiling(unit), low * 10.0);
  }
  const double top = std::isnan(*ui_max) ? bounds.max : *ui_max;
  if (!std::isnan(*ui_min) && *ui_min >= top) *ui_min = top / 1000.0;
}

// The accepted range of a non-enum number with every other key at its default, or its choices
// through @p has_choices / @p choices when the accepted values form a closed set. @p stride
// receives the spacing of an open set with holes, 0 otherwise; @p pinned gives siblings a value.
MeasuredBounds measure_numeric_range(const std::string& name, const std::string& key,
                                     const ParamMap& params, ParamKind param_kind, bool unit_is_hz,
                                     double sample_rate, bool* has_choices,
                                     std::vector<detail::EnumChoice>* choices, long long* stride,
                                     const std::vector<Param>& pinned = {}) {
  MeasuredBounds bounds = measure_bounds(name, key, param_kind == ParamKind::Integer, pinned);
  *stride = 0;
  if (param_kind == ParamKind::Integer && bounds.has_min) {
    bool open_with_holes = false;
    *has_choices =
        measure_integer_choices(name, key, bounds.min, choices, &open_with_holes, stride, pinned);
    if (open_with_holes) {
      const long long origin = std::llround(bounds.min);
      bounds.max_exclusive = false;
      bounds.has_max =
          *stride > 0 && measure_strided_ceiling(name, key, origin, *stride, pinned, &bounds.max);
      if (*stride > 0) {
        bounds.min = static_cast<double>(measure_strided_floor(name, key, origin, *stride, pinned));
        bounds.min_exclusive = false;
      }
    }
  }
  const auto& defaults = params.probed_defaults();
  const auto fallback = defaults.find(key);
  if (param_kind == ParamKind::Integer && !*has_choices && !bounds.has_min && !bounds.has_max &&
      fallback != defaults.end() && !fallback->second.ambiguous) {
    std::vector<Param> siblings = lower_bounding_siblings_at_one(params, key);
    siblings.insert(siblings.end(), pinned.begin(), pinned.end());
    *has_choices =
        measure_power_of_two_choices(name, key, fallback->second.value, siblings, choices);
  }
  if (!*has_choices) drop_dependency_bounds(params, key, *stride, &bounds);
  // A ceiling following the rate is measured at the siblings' defaults only.
  if (unit_is_hz && pinned.empty()) {
    bounds.max_follows_nyquist = max_follows_nyquist(name, key, bounds);
  }
  if (bounds.max_follows_nyquist && sample_rate > 0.0) {
    measure_ceiling_at_rate(name, key, sample_rate, &bounds);
  }
  return bounds;
}

// One key's measurement, as append_param_entry() publishes it.
struct MeasuredParam {
  std::string key;
  // The automation id, or "null" for a key only construction reads.
  std::string id_json;
  bool rt_safe = false;
  ParamKind kind = ParamKind::Number;
  bool is_enum = false;
  bool has_choices = false;
  std::vector<detail::EnumChoice> choices;
  MeasuredBounds bounds;
  // A coupled number's own range, measured with the relations to its coupled siblings set aside.
  bool publishes_domain = false;
  MeasuredBounds domain;
  // Spacing of the accepted integers from the published base; 0 publishes no step.
  long long step = 0;
};

// The domain and stride of a coupled number no bound or stride constrains at its siblings'
// defaults, measured under each choice of a coupled enum sibling in value order: the first choice
// that bounds it gives both (a FIR kernel size is checked in the FIR crossover mode only).
bool measure_domain_under_sibling_choice(const std::string& name, const std::string& key,
                                         const ParamMap& params, ParamKind param_kind,
                                         MeasuredBounds* domain, long long* stride) {
  const auto coupled = params.probed_coupled().find(key);
  if (coupled == params.probed_coupled().end()) return false;
  const auto& enums = params.probed_choices();
  for (const std::string& sibling : coupled->second) {
    const auto declared = enums.find(sibling);
    if (declared == enums.end()) continue;
    std::vector<int> values;
    for (const detail::EnumChoice& choice : declared->second) values.push_back(choice.value);
    insertion_sort(values.begin(), values.end());
    for (const int value : values) {
      const OwnDomainMeasurement own_domain;
      bool has_choices = false;
      std::vector<detail::EnumChoice> choices;
      long long pinned_stride = 0;
      const MeasuredBounds measured =
          measure_numeric_range(name, key, params, param_kind, false, 0.0, &has_choices, &choices,
                                &pinned_stride, {Param{sibling, static_cast<double>(value)}});
      if (has_choices || (!measured.has_min && !measured.has_max)) continue;
      *domain = measured;
      *stride = pinned_stride;
      return true;
    }
  }
  return false;
}

MeasuredParam measure_param(const std::string& name, const std::string& key,
                            const std::string& id_json, bool rt_safe, const ParamMap& params,
                            double sample_rate) {
  const auto& kinds = params.probed_kinds();
  const auto& probed = params.probed_keys();
  const auto& enum_choices = params.probed_choices();

  MeasuredParam entry;
  entry.key = key;
  entry.id_json = id_json;
  entry.rt_safe = rt_safe;
  // A descriptor key the builder never probed has no declared field to read a
  // type from; those are numeric automation targets, which is also the
  // catalog's neutral value.
  const auto kind = kinds.find(key);
  entry.kind = kind != kinds.end() ? kind->second : ParamKind::Number;
  const bool measurable = entry.kind == ParamKind::Integer || entry.kind == ParamKind::Number;
  // A declared band key is read once its band is active, which the probe arranges.
  const bool construction_reads_key = probed.find(key) != probed.end() || kind != kinds.end();
  // GS TYPE accepts byte pairs, so a scalar probe cannot bound either byte.
  const bool coupled_gs_type_selector =
      name == "effects.gsEfx" && (key == "typeMsb" || key == "typeLsb");
  const auto declared = enum_choices.find(key);
  entry.is_enum = declared != enum_choices.end();
  const auto declared_meta = params.probed_meta().find(key);
  const bool unit_is_hz =
      declared_meta != params.probed_meta().end() && declared_meta->second.unit == detail::Unit::Hz;
  long long stride = 0;
  if (construction_reads_key && measurable && !coupled_gs_type_selector) {
    if (entry.is_enum) {
      entry.choices = measure_enum_choices(name, key, declared->second);
      entry.has_choices = true;
    } else {
      entry.bounds = measure_numeric_range(name, key, params, entry.kind, unit_is_hz, sample_rate,
                                           &entry.has_choices, &entry.choices, &stride);
      const auto coupled = params.probed_coupled().find(key);
      if (!entry.has_choices && coupled != params.probed_coupled().end() &&
          !coupled->second.empty()) {
        bool domain_has_choices = false;
        std::vector<detail::EnumChoice> domain_choices;
        long long domain_stride = 0;
        {
          const OwnDomainMeasurement own_domain;
          entry.domain =
              measure_numeric_range(name, key, params, entry.kind, unit_is_hz, sample_rate,
                                    &domain_has_choices, &domain_choices, &domain_stride);
        }
        entry.publishes_domain = !domain_has_choices;
        if (entry.publishes_domain && stride == 0 && !entry.bounds.has_min &&
            !entry.bounds.has_max && !entry.domain.has_min && !entry.domain.has_max) {
          (void)measure_domain_under_sibling_choice(name, key, params, entry.kind, &entry.domain,
                                                    &stride);
        }
      }
    }
  }
  if (entry.has_choices) entry.bounds = MeasuredBounds{};
  if (entry.kind == ParamKind::Integer && !entry.has_choices) entry.step = std::max(stride, 1LL);
  return entry;
}

// A sibling value a choice is refused beside.
struct ChoiceExclusion {
  std::string key;
  std::string value_json;
};

// Per choice value of one key, the sibling values it is refused beside.
using ChoiceExclusions = std::unordered_map<int, std::vector<ChoiceExclusion>>;

// Whether @p name constructs from exactly @p given, every other key omitted.
bool constructs_with(const std::string& name, const std::vector<Param>& given) {
  ParamMap map = detail::make_map(given);
  map.stop_recording_declarations();
  try {
    return constructs(name, map);
  } catch (...) {
    return false;
  }
}

// The sibling values each choice of @p entries is refused beside. Every pair of discrete keys
// outside a slot (an enum, a number with choices, a boolean) is built with each pair of values
// accepted alone and nothing else; a refused pair is listed on each side that has choices, so a
// pair of booleans is not built.
std::vector<ChoiceExclusions> measure_choice_exclusions(const std::string& name,
                                                        const std::vector<MeasuredParam>& entries,
                                                        const ParamMap& params) {
  std::vector<ChoiceExclusions> exclusions(entries.size());
  std::vector<std::vector<double>> values(entries.size());
  for (size_t index = 0; index < entries.size(); ++index) {
    const MeasuredParam& entry = entries[index];
    if (slot_of(params.declared_slots(), entry.key) != nullptr) continue;
    std::vector<double> candidates;
    if (entry.kind == ParamKind::Boolean) {
      candidates = {0.0, 1.0};
    } else if (entry.has_choices) {
      for (const detail::EnumChoice& choice : entry.choices) candidates.push_back(choice.value);
    }
    for (const double value : candidates) {
      if (constructs_with(name, {Param{entry.key, value}})) values[index].push_back(value);
    }
  }
  const auto value_json = [](const MeasuredParam& entry, double value) {
    if (entry.kind == ParamKind::Boolean) return std::string(value != 0.0 ? "true" : "false");
    return std::to_string(static_cast<int>(value));
  };
  for (size_t first = 0; first < entries.size(); ++first) {
    const MeasuredParam& a = entries[first];
    for (size_t second = first + 1; second < entries.size(); ++second) {
      const MeasuredParam& b = entries[second];
      if (!a.has_choices && !b.has_choices) continue;
      for (const double va : values[first]) {
        for (const double vb : values[second]) {
          if (constructs_with(name, {Param{a.key, va}, Param{b.key, vb}})) continue;
          if (a.has_choices) {
            exclusions[first][static_cast<int>(va)].push_back({b.key, value_json(b, vb)});
          }
          if (b.has_choices) {
            exclusions[second][static_cast<int>(vb)].push_back({a.key, value_json(a, va)});
          }
        }
      }
    }
  }
  return exclusions;
}

void append_json_string_list(std::string& out,
                             const std::unordered_map<std::string, std::vector<std::string>>& lists,
                             const std::string& key) {
  out += '[';
  const auto found = lists.find(key);
  if (found != lists.end()) {
    for (size_t index = 0; index < found->second.size(); ++index) {
      if (index > 0) out += ',';
      append_json_string(out, found->second[index]);
    }
  }
  out += ']';
}

// Appends one measured entry. @p exclusions is null for a form whose pairs are not measured.
void append_param_entry(std::string& out, const MeasuredParam& entry, const ParamMap& params,
                        const ChoiceExclusions* exclusions) {
  const std::string& key = entry.key;
  const ParamKind param_kind = entry.kind;
  const bool is_enum = entry.is_enum;
  const bool has_choices = entry.has_choices;
  const std::vector<detail::EnumChoice>& choices = entry.choices;
  const MeasuredBounds& bounds = entry.bounds;
  const bool publishes_domain = entry.publishes_domain;
  const MeasuredBounds& domain = entry.domain;
  const auto& defaults = params.probed_defaults();
  const auto* slot = slot_of(params.declared_slots(), key);
  const bool measurable = param_kind == ParamKind::Integer || param_kind == ParamKind::Number;
  // The declaration the reader made beside the type and default; a key no
  // reader declared carries none, which the catalog test refuses for a number.
  const auto declared_meta = params.probed_meta().find(key);
  const bool has_meta = declared_meta != params.probed_meta().end();
  const detail::ParamMeta meta = has_meta ? declared_meta->second : detail::ParamMeta{};

  out += "{\"name\":\"";
  out += key;
  out += "\",\"id\":";
  out += entry.id_json;
  out += ",\"rtSafe\":";
  out += entry.rt_safe ? "true" : "false";
  out += ",\"type\":\"";
  out += catalog_type(param_kind, is_enum);
  out += "\",\"min\":";
  out += bounds.has_min ? format_catalog_number(bounds.min) : "null";
  out += ",\"max\":";
  out += bounds.has_max ? format_catalog_number(bounds.max) : "null";
  out += ",\"minExclusive\":";
  out += bounds.min_exclusive ? "true" : "false";
  out += ",\"maxExclusive\":";
  out += bounds.max_exclusive ? "true" : "false";
  out += ",\"maxRelativeTo\":";
  out += bounds.max_follows_nyquist ? "\"nyquist\"" : "null";
  // A coupled number states its own domain on both sides; null where it has no bound of its own.
  if (publishes_domain) {
    out += ",\"domainMin\":";
    out += domain.has_min ? format_catalog_number(domain.min) : "null";
    out += ",\"domainMinExclusive\":";
    out += domain.has_min && domain.min_exclusive ? "true" : "false";
    out += ",\"domainMax\":";
    out += domain.has_max ? format_catalog_number(domain.max) : "null";
    out += ",\"domainMaxExclusive\":";
    out += domain.has_max && domain.max_exclusive ? "true" : "false";
  }

  out += ",\"default\":";
  const auto fallback = defaults.find(key);
  if (!measurable && param_kind != ParamKind::Boolean) {
    out += "null";
  } else if (fallback == defaults.end() || fallback->second.ambiguous) {
    out += "null";
  } else if (param_kind == ParamKind::Boolean) {
    out += fallback->second.value != 0.0 ? "true" : "false";
  } else {
    out += format_catalog_number(fallback->second.value);
  }

  // A unit is a numeric parameter's declaration; a toggle, a selector or an array has none.
  const bool numeric_param = measurable && !is_enum;
  out += ",\"unit\":";
  if (numeric_param && has_meta) {
    append_json_string(out, detail::unit_name(meta.unit));
  } else {
    out += "null";
  }
  double ui_min = meta.ui_min;
  double ui_max = meta.ui_max;
  if (numeric_param && meta.scale == detail::Scale::Log) {
    resolve_log_axis(meta.unit, bounds, &ui_min, &ui_max);
  }
  out += ",\"uiMin\":";
  out += std::isnan(ui_min) ? "null" : format_catalog_number(ui_min);
  out += ",\"uiMax\":";
  out += std::isnan(ui_max) ? "null" : format_catalog_number(ui_max);
  out += ",\"scale\":\"";
  out += meta.scale == detail::Scale::Log ? "log" : "linear";
  out += '"';

  out += ",\"choices\":";
  if (!has_choices) {
    out += "null";
  } else {
    out += '[';
    for (size_t index = 0; index < choices.size(); ++index) {
      if (index > 0) out += ',';
      out += "{\"name\":\"";
      out += choices[index].name;
      out += "\",\"value\":";
      out += std::to_string(choices[index].value);
      out += ",\"excludes\":[";
      const auto listed = exclusions == nullptr ? ChoiceExclusions::const_iterator{}
                                                : exclusions->find(choices[index].value);
      if (exclusions != nullptr && listed != exclusions->end()) {
        for (size_t at = 0; at < listed->second.size(); ++at) {
          if (at > 0) out += ',';
          out += "{\"key\":";
          append_json_string(out, listed->second[at].key);
          out += ",\"value\":";
          out += listed->second[at].value_json;
          out += '}';
        }
      }
      out += "]}";
    }
    out += ']';
  }

  out += ",\"slot\":";
  if (slot == nullptr) {
    out += "null";
  } else {
    append_json_string(out, slot->first);
  }

  out += ",\"dependsOn\":[";
  const auto depends = params.probed_depends().find(key);
  if (depends != params.probed_depends().end()) {
    bool first_dependency = true;
    for (const auto& dependency : depends->second) {
      if (!first_dependency) out += ',';
      first_dependency = false;
      out += "{\"key\":\"";
      out += dependency.key;
      out += "\",\"relation\":\"";
      out += detail::relation_name(dependency.relation);
      out += "\",\"factor\":";
      out += format_catalog_number(dependency.factor);
      out += '}';
    }
  }
  out += "],\"coupledWith\":";
  append_json_string_list(out, params.probed_coupled(), key);
  out += ",\"integer\":";
  out += param_kind == ParamKind::Integer ? "true" : "false";
  out += ",\"step\":";
  out += entry.step > 0 ? std::to_string(entry.step) : "null";
  out += ",\"exclusiveWith\":";
  append_json_string_list(out, params.probed_exclusive(), key);
  out += ",\"requires\":";
  append_json_string_list(out, params.probed_requires(), key);
  out += '}';
}

// Appends an entry for each key only construction reads.
void append_construction_entries(std::string& out, const std::string& name, const ParamMap& params,
                                 double sample_rate) {
  for (const std::string& key : construction_keys(params)) {
    if (out.size() > 1) out += ',';
    append_param_entry(out, measure_param(name, key, "null", false, params, sample_rate), params,
                       nullptr);
  }
}

// Whether a realtime build at the probe rate refuses @p key set to true as unsupported; the
// realtime descriptor leaves such a key to the offline form.
bool realtime_refuses_as_unsupported(const std::string& name, const std::string& key) {
  try {
    auto processor = build_insert(name, probe_map(name, key, 1.0), nullptr, kInsertProbeSampleRate);
    if (processor != nullptr) processor->prepare(kInsertProbeSampleRate, kInsertProbeBlockSize, 1);
    return false;
  } catch (const SonareException& e) {
    return e.code() == ErrorCode::NotSupported;
  } catch (...) {
    return false;
  }
}

std::string build_insert_param_info_json(const std::string& name, double sample_rate,
                                         bool share_indexed_verdicts = true) {
  // Build a throwaway processor (like insert_param_names). Its descriptor table
  // gives the automation targets; the same build recorded every key the config
  // builder read, the C++ type it read it as (ParamMap::note_kind, driven by the
  // accessors and the declared type of the SONARE_FIELDS_* destination field),
  // its fallback (ParamMap::note_default, which against this empty map is the
  // config struct's own field initializer) and, for an enum, its declared
  // values. Reporting from those instead of from the key's spelling is what
  // keeps `type` honest.
  ParamMap params;
  auto processor = build_insert(name, params);
  if (processor == nullptr) return "[]";
  std::optional<ScopedSharedProbeVerdicts> shared_verdicts;
  if (share_indexed_verdicts) shared_verdicts.emplace();
  // Keys already measured, and each boolean whose true a realtime build refuses: that key is
  // the offline form's alone.
  std::unordered_set<std::string> seen;
  for (const auto& [key, kind] : params.probed_kinds()) {
    if (kind == ParamKind::Boolean && realtime_refuses_as_unsupported(name, key)) {
      seen.insert(key);
    }
  }
  std::vector<MeasuredParam> entries;
  for (const auto& descriptor : processor->parameter_descriptors()) {
    if (!seen.insert(descriptor.key).second) continue;
    entries.push_back(measure_param(name, descriptor.key, std::to_string(descriptor.id),
                                    processor->parameter_is_realtime_safe(descriptor.id), params,
                                    sample_rate));
  }
  // Then the keys only construction reads, which take effect when the insert is built.
  for (const std::string& key : construction_keys(params)) {
    if (!seen.insert(key).second) continue;
    entries.push_back(measure_param(name, key, "null", false, params, sample_rate));
  }
  const std::vector<ChoiceExclusions> exclusions = measure_choice_exclusions(name, entries, params);
  std::string out = "[";
  for (size_t index = 0; index < entries.size(); ++index) {
    if (index > 0) out += ',';
    append_param_entry(out, entries[index], params, &exclusions[index]);
  }
  out += ']';
  return out;
}

}  // namespace

std::string offline_param_info_json(const std::string& name) {
  static thread_local std::unordered_map<std::string, std::string> memo;
  const auto cached = memo.find(name);
  if (cached != memo.end()) return cached->second;
  const OfflineFormMeasurement offline;
  ParamMap params;
  if (!read_offline_config(name, params)) return "[]";
  std::string out = "[";
  append_construction_entries(out, name, params, 0.0);
  out += ']';
  return memo.emplace(name, std::move(out)).first->second;
}

std::string repair_param_info_json(const std::string& name) {
  return is_repair_stage(name) ? offline_param_info_json(name) : "[]";
}

namespace {

// The processor and key a flat chain key is read as. The chain's enum keys are those of the
// stage's own processor. Every spelling is canonicalized first, so `crossover.slope`,
// `bands.<i>.detector` and the scalar spellings resolve alike.
bool chain_key_processor(const std::string& chain_key, std::string* processor, std::string* key) {
  std::string canonical_storage;
  const std::string& canonical = canonical_chain_param_key(chain_key, &canonical_storage);
  // A band before its stage: the multiband prefix names the crossover's processor.
  const std::string band_prefix = "dynamics.multibandComp.band";
  const std::size_t dot = canonical.find('.', band_prefix.size());
  // The chain's index spelling: decimal digits, no leading zero.
  if (canonical.compare(0, band_prefix.size(), band_prefix) == 0 && dot != std::string::npos &&
      dot != band_prefix.size() &&
      canonical.find_first_not_of("0123456789", band_prefix.size()) == dot &&
      (canonical[band_prefix.size()] != '0' || dot == band_prefix.size() + 1)) {
    *processor = kChainBandProcessor;
    *key = canonical.substr(dot + 1);
    return true;
  }
  for (const ChainStage& stage : kChainStages) {
    const std::string stage_prefix = std::string(stage.prefix) + '.';
    if (canonical.compare(0, stage_prefix.size(), stage_prefix) != 0) continue;
    if (stage.processor == nullptr) return false;
    *processor = stage.processor;
    *key = canonical.substr(stage_prefix.size());
    return true;
  }
  return false;
}

// The declared choices of enum parameter @p key, with its processor-local leaf; null when @p key
// is not an enum parameter.
const std::vector<detail::EnumChoice>* enum_choices_of(const std::string& processor,
                                                       const std::string& key, std::string* leaf) {
  std::string id = processor;
  *leaf = key;
  if (processor.empty() && !chain_key_processor(key, &id, leaf)) return nullptr;
  // A repair token names the offline form's setting, the superset a streaming insert narrows, so
  // an insert refuses a token it cannot run as unsupported rather than as unknown.
  std::optional<OfflineFormMeasurement> offline;
  if (is_repair_stage(id)) offline.emplace();
  const auto& declared_choices = empty_build(id).probed_choices();
  const auto declared = declared_choices.find(*leaf);
  return declared == declared_choices.end() ? nullptr : &declared->second;
}

std::string joined_names(const std::vector<detail::EnumChoice>& choices) {
  std::string valid;
  for (const detail::EnumChoice& entry : choices) {
    if (!valid.empty()) valid += ", ";
    valid += entry.name;
  }
  return valid;
}

}  // namespace

std::optional<double> mastering_enum_value(const std::string& processor, const std::string& key,
                                           const std::string& choice) {
  std::string leaf;
  const std::vector<detail::EnumChoice>* choices = enum_choices_of(processor, key, &leaf);
  if (choices == nullptr) return std::nullopt;
  for (const detail::EnumChoice& entry : *choices) {
    if (entry.name == choice) return static_cast<double>(entry.value);
  }
  std::string predicate = "must be one of " + joined_names(*choices);
  const std::string note = retired_choice_note(leaf, choice);
  if (!note.empty()) predicate += " (" + choice + " was " + note.substr(2);
  throw SonareParameterRefusal::predicate(ErrorCode::InvalidParameter, key, predicate);
}

std::optional<double> mastering_enum_argument_value(const std::string& processor,
                                                    const std::string& key,
                                                    const std::string& name) {
  try {
    return mastering_enum_value(processor, key, name);
  } catch (const SonareParameterRefusal& refusal) {
    if (refusal.subject() != key) throw;
    if (refusal.form() == SonareParameterRefusal::Form::UnknownKey) {
      throw SonareParameterRefusal::unknown_key_argument(refusal.code(), "key", key,
                                                         refusal.expected());
    }
    throw refusal.respelled(refusal.code(), [](const std::string&) { return "name"; }, false);
  }
}

std::optional<std::string> mastering_enum_names(const std::string& processor,
                                                const std::string& key) {
  std::string leaf;
  const std::vector<detail::EnumChoice>* choices = enum_choices_of(processor, key, &leaf);
  if (choices == nullptr) return std::nullopt;
  return joined_names(*choices);
}

namespace {

std::string chain_only_param_info_json() {
  ParamMap params;
  (void)read_chain_only_config(params);
  std::string out = "[";
  append_construction_entries(out, kChainOnlyProbe, params, 0.0);
  out += ']';
  return out;
}

std::vector<std::string> offline_key_names(const std::string& name) {
  ParamMap params;
  {
    const OfflineFormMeasurement offline;
    if (read_offline_config(name, params)) return construction_keys(params);
  }
  return insert_param_names(name);
}

std::string chain_expected_key_suffix() {
  // Chain-only declarations include the stage enable keys and crossover fields.
  ParamMap chain_only;
  (void)read_chain_only_config(chain_only);
  std::vector<std::string> keys = construction_keys(chain_only);

  // Stage field names come from the same offline readers used by the catalog.
  // The multiband stage keeps its processor link, but its key space is described
  // by the chain-only crossover and the indexed lists below.
  for (const ChainStage& stage : kChainStages) {
    keys.push_back(chain_enabled_key(stage));
    if (stage.processor == nullptr || std::string(stage.prefix) == "dynamics.multibandComp")
      continue;
    for (const std::string& field : offline_key_names(stage.processor)) {
      keys.push_back(std::string(stage.prefix) + "." + field);
    }
  }

  // A list's accepted grammar is published by its row and its processor's
  // offline field declarations, with no second list/range table here.
  for (const ChainList& list : kChainLists) {
    const std::string key = list.key;
    if (list.processor == nullptr) {
      if (key.find("{i}") == std::string::npos) {
        keys.erase(std::remove(keys.begin(), keys.end(), key), keys.end());
        keys.push_back(key + ".{i}");
      } else {
        keys.push_back(key);
      }
    } else {
      for (const std::string& field : offline_key_names(list.processor)) {
        keys.push_back(key + ".{i}." + field);
      }
    }
  }

  return sonare::util::json::schema::expected_keys(keys);
}

}  // namespace

const std::string& chain_expected_keys() {
  static const std::string expected = chain_expected_key_suffix();
  return expected;
}

std::string chain_catalog_json() {
  std::string out = "{\"stages\":[";
  for (const ChainStage& stage : kChainStages) {
    if (out.back() != '[') out += ',';
    out += "{\"prefix\":";
    append_json_string(out, stage.prefix);
    out += ",\"processor\":";
    if (stage.processor == nullptr) {
      out += "null";
    } else {
      append_json_string(out, stage.processor);
    }
    // A chain reads a stage's keys through its processor's offline declaration.
    out += stage.processor == nullptr ? ",\"form\":null" : ",\"form\":\"offline\"";
    out += ",\"enabledKey\":";
    append_json_string(out, chain_enabled_key(stage));
    out += '}';
  }
  out += "],\"lists\":[";
  for (const ChainList& list : kChainLists) {
    if (out.back() != '[') out += ',';
    out += "{\"key\":";
    append_json_string(out, list.key);
    out += ",\"processor\":";
    if (list.processor == nullptr) {
      out += "null";
    } else {
      append_json_string(out, list.processor);
    }
    out += list.processor == nullptr ? ",\"form\":null" : ",\"form\":\"offline\"";
    out += ",\"minItems\":" + std::to_string(list.min_items) +
           ",\"maxItems\":" + std::to_string(list.max_items) + "}";
  }
  out += "],\"params\":";
  out += chain_only_param_info_json();
  out += '}';
  return out;
}

namespace {

// An id that builds no insert may still be a repair stage, which has descriptors of its own.
std::string info_or_repair(std::string info, const std::string& name) {
  return info == "[]" ? repair_param_info_json(name) : std::move(info);
}

}  // namespace

std::string insert_slot_info_json(const std::string& name) {
  // Same declarations the param entries' `slot` field is read from.
  std::string out = "[";
  for (const auto& [slot_name, declaration] : empty_build(name).declared_slots()) {
    if (out.size() > 1) out += ',';
    out += "{\"name\":\"";
    out += slot_name;
    out += "\",\"parent\":";
    if (declaration.parent.empty()) {
      out += "null";
    } else {
      append_json_string(out, declaration.parent);
    }
    out += ",\"activation\":\"";
    out += declaration.any_key ? "anyKey" : "always";
    out += "\",\"minCrossoverCutoffs\":";
    out += std::to_string(declaration.min_crossover_cutoffs);
    out += '}';
  }
  out += ']';
  return out;
}

std::string insert_param_info_json(const std::string& name) {
  require_insert_metadata_processor(name);
  // Measuring the bounds costs one processor construction per probe point, so a
  // repeat query — and the capability catalog, which asks for every insert —
  // reads a memo instead of probing again. Thread-local because the C ABI's own
  // catalog buffers already are, and because the memo is pure derived data that
  // is cheaper to recompute per thread than to guard.
  static thread_local std::unordered_map<std::string, std::string> memo;
  const auto cached = memo.find(name);
  if (cached != memo.end()) return cached->second;
  return memo.emplace(name, info_or_repair(build_insert_param_info_json(name, 0.0), name))
      .first->second;
}

std::string insert_param_info_json_at_rate(const std::string& name, double sample_rate) {
  require_insert_metadata_processor(name);
  util::check::within(sample_rate, kAudioSampleRateDomain, "sample_rate");
  // Keyed apart from the rate-less memo, so the rate-less answer never depends on
  // an earlier call.
  static thread_local std::unordered_map<std::string, std::string> memo;
  const std::string memo_key = name + '@' + std::to_string(sample_rate);
  const auto cached = memo.find(memo_key);
  if (cached != memo.end()) return cached->second;
  return memo
      .emplace(memo_key, info_or_repair(build_insert_param_info_json(name, sample_rate), name))
      .first->second;
}

std::string insert_param_info_json_measured_per_key(const std::string& name, double sample_rate) {
  require_insert_metadata_processor(name);
  return info_or_repair(
      build_insert_param_info_json(name, sample_rate, /*share_indexed_verdicts=*/false), name);
}

const std::vector<std::string>& insert_param_info_schema_paths() {
  static const std::vector<std::string> paths = {
      "[].name",
      "[].id",
      "[].rtSafe",
      "[].type",
      "[].min",
      "[].max",
      "[].minExclusive",
      "[].maxExclusive",
      "[].maxRelativeTo",
      "[].domainMin",
      "[].domainMinExclusive",
      "[].domainMax",
      "[].domainMaxExclusive",
      "[].default",
      "[].unit",
      "[].uiMin",
      "[].uiMax",
      "[].scale",
      "[].choices",
      "[].choices[].name",
      "[].choices[].value",
      "[].choices[].excludes",
      "[].choices[].excludes[].key",
      "[].choices[].excludes[].value",
      "[].slot",
      "[].dependsOn",
      "[].dependsOn[].key",
      "[].dependsOn[].relation",
      "[].dependsOn[].factor",
      "[].coupledWith",
      "[].integer",
      "[].step",
      "[].exclusiveWith",
      "[].requires",
  };
  return paths;
}

const std::vector<std::string>& insert_slot_info_schema_paths() {
  static const std::vector<std::string> paths = {
      "[].name",
      "[].parent",
      "[].activation",
      "[].minCrossoverCutoffs",
  };
  return paths;
}

}  // namespace sonare::mastering::api
