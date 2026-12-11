// The host-facing parameter metadata every insert publishes: its type, its
// design default, the range construction accepts, and the unit, axis scale,
// display range and sibling bounds its reader declares.
//
// The type, default and bounds are DERIVED — the type and the default come
// from the config builder's own accessors, the bounds are measured by handing
// candidate values to the same construction path a caller uses. What these
// cases pin is the derivation: that it covers every construction key, that it
// agrees with the config structs, and that the published range really is the
// range construction enforces. The unit, scale, display range and sibling
// bounds are declared at the read site; the cases pin that every numeric key
// declares them consistently and that a declared bound is one construction
// enforces.

#include <sonare/sonare_c.h>

#include <algorithm>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include <cctype>
#include <cmath>
#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "acoustic/rir_synthesizer.h"
#include "mastering/api/chain.h"
#include "mastering/api/insert_construction.h"
#include "mastering/api/insert_factory.h"
#include "mastering/api/named_processor.h"
#include "mastering/api/param_field_tables.h"
#include "mastering/api/processor_params.h"
#include "mastering/dynamics/compressor.h"
#include "mastering/multiband/multiband_dynamic_eq.h"
#include "mastering/repair/dehum.h"
#include "mastering/saturation/tape.h"
#include "mastering/stereo/imager.h"
#include "rt/processor_base.h"
#include "support/c_strings.h"
#include "support/depends_on_probe.h"
#include "support/schema_paths.h"
#include "util/constants.h"
#include "util/exception.h"
#include "util/json.h"
#include "util/json_schema.h"

#ifdef SONARE_WITH_FX
#include "effects/delay/stereo_delay.h"
#include "effects/filter/vowel_filter.h"
#include "effects/modulation/auto_wah.h"
#include "effects/modulation/chorus.h"
#include "effects/modulation/ensemble.h"
#include "effects/modulation/flanger.h"
#include "effects/modulation/phaser.h"
#include "effects/modulation/pitch_shifter.h"
#include "effects/modulation/ring_modulator.h"
#include "effects/modulation/rotary.h"
#include "effects/modulation/wah.h"
#endif

namespace {

namespace json = sonare::util::json;
using sonare::mastering::api::insert_factory_names;
using sonare::mastering::api::insert_param_info_json;
using sonare::mastering::api::insert_param_info_json_at_rate;
using sonare::mastering::api::insert_param_info_json_measured_per_key;
using sonare::mastering::api::insert_param_names;
using sonare::mastering::api::insert_probe_params;
using sonare::mastering::api::make_insert;
using sonare::mastering::api::offline_param_info_json;
using sonare::mastering::api::repair_param_info_json;

json::Array repair_param_info(const std::string& name) {
  const json::Value parsed = json::parse_strict(repair_param_info_json(name));
  REQUIRE(parsed.is_array());
  return parsed.as_array();
}

json::Array offline_param_info(const std::string& name) {
  const json::Value parsed = json::parse_strict(offline_param_info_json(name));
  REQUIRE(parsed.is_array());
  return parsed.as_array();
}

json::Array param_info(const std::string& name) {
  const json::Value parsed = json::parse_strict(insert_param_info_json(name));
  REQUIRE(parsed.is_array());
  return parsed.as_array();
}

// The key is taken as a pointer rather than as const std::string&: every caller
// passes a literal, and a reference parameter would bind to a temporary string
// that GCC then reports as the possible referent of the returned reference.
const json::Value& field(const json::Value& parameter, const char* key) {
  const json::Value* value = parameter.find(key);
  REQUIRE(value != nullptr);
  return *value;
}

const json::Value* find_param(const json::Array& params, const std::string& name) {
  for (const json::Value& parameter : params) {
    if (field(parameter, "name").as_string() == name) return &parameter;
  }
  return nullptr;
}

// The config the catalog measures @p key through, carrying @p value, serialized
// the way a host would. Going through the JSON writer rather than std::to_string
// keeps a default that needs full float precision from being rounded on its way
// back in.
std::string probe_json(const std::string& name, const std::string& key, const json::Value& value,
                       bool coupled = false) {
  json::Object params;
  for (const auto& param : insert_probe_params(name, key, 0.0)) {
    if (param.key != key) params.emplace(param.key, json::Value(param.value));
  }
  // With @p coupled, the siblings a `dependsOn` relation couples to @p key move with it, so a
  // value legal at some setting of them is not refused for a sibling left at its default.
  if (coupled && value.is_number()) {
    for (const auto& [sibling, sibling_value] :
         sonare::test::depends_on_siblings(name, key, value.as_number())) {
      params[sibling] = json::Value(sibling_value);
    }
  }
  params.emplace(key, value);
  return json::dump(json::Value(std::move(params)));
}

bool builds_with(const std::string& name, const std::string& key, const json::Value& value) {
  try {
    return make_insert(name, probe_json(name, key, value)) != nullptr;
  } catch (...) {
    return false;
  }
}

// Build, then prepare at the catalog's probe rate: some processors refuse a
// setting only once they know the rate they run at.
bool prepares_with(const std::string& name, const std::string& key, double value,
                   bool coupled = false) {
  try {
    const std::unique_ptr<sonare::rt::ProcessorBase> processor =
        make_insert(name, probe_json(name, key, json::Value(value), coupled));
    if (processor == nullptr) return false;
    processor->prepare(sonare::mastering::api::kInsertProbeSampleRate,
                       sonare::mastering::api::kInsertProbeBlockSize);
    return true;
  } catch (...) {
    return false;
  }
}

// Whether the insert builds with @p key at @p value and prepares at @p sample_rate.
bool prepares_at(const std::string& name, const std::string& key, double value,
                 double sample_rate) {
  try {
    const std::unique_ptr<sonare::rt::ProcessorBase> processor =
        make_insert(name, probe_json(name, key, json::Value(value)));
    if (processor == nullptr) return false;
    processor->prepare(sample_rate, sonare::mastering::api::kInsertProbeBlockSize);
    return true;
  } catch (...) {
    return false;
  }
}

// Whether the realtime build, prepared at the probe rate, refuses @p key = true as unsupported.
bool realtime_refuses_as_unsupported(const std::string& name, const std::string& key) {
  try {
    const std::unique_ptr<sonare::rt::ProcessorBase> processor =
        sonare::mastering::api::make_insert_from_params(name, {{key, 1.0}});
    if (processor != nullptr) {
      processor->prepare(sonare::mastering::api::kInsertProbeSampleRate,
                         sonare::mastering::api::kInsertProbeBlockSize);
    }
    return false;
  } catch (const sonare::SonareException& error) {
    return error.code() == sonare::ErrorCode::NotSupported;
  }
}

// Whether one-shot processing at @p sample_rate accepts @p key = @p value: the build knows the
// rate, so an equalizer band is bounded by that rate's Nyquist frequency.
bool processes_at(const std::string& name, const std::string& key, double value, int sample_rate) {
  const std::vector<float> samples(1024, 0.1f);
  try {
    (void)sonare::mastering::api::apply_named_processor(
        name, samples.data(), samples.size(), sample_rate,
        std::vector<sonare::mastering::api::Param>{{key, value}});
    return true;
  } catch (const sonare::SonareException&) {
    return false;
  }
}

json::Array param_info_at(const std::string& name, double sample_rate) {
  const json::Value parsed = json::parse_strict(insert_param_info_json_at_rate(name, sample_rate));
  REQUIRE(parsed.is_array());
  return parsed.as_array();
}

std::vector<double> choice_values(const json::Value& parameter) {
  std::vector<double> values;
  for (const json::Value& choice : field(parameter, "choices").as_array()) {
    values.push_back(field(choice, "value").as_number());
  }
  return values;
}

std::vector<std::string> choice_names(const json::Value& parameter) {
  std::vector<std::string> names;
  for (const json::Value& choice : field(parameter, "choices").as_array()) {
    names.push_back(field(choice, "name").as_string());
  }
  return names;
}

#ifdef SONARE_WITH_FX
// Compares an insert's construction keys against the arity of the config struct
// behind it. The two sides come from different places — the keys from probing
// the factory, the arity from the struct's own declaration — so neither can be
// corrected into agreement with the other.
template <typename Config>
void require_a_key_per_config_field(const std::string& name, std::size_t unexposed = 0) {
  const std::vector<std::string> keys = insert_param_names(name);
  INFO(name);
  // A name the factory does not know, and one whose feature is off, both return
  // an empty list — which would agree with any config without the factory being
  // asked anything at all.
  REQUIRE_FALSE(keys.empty());
  CHECK(keys.size() + unexposed == sonare::mastering::api::detail::field_count<Config>());
}
#endif

}  // namespace

TEST_CASE("the parameter info lists every key construction reads", "[mastering][catalog]") {
  std::vector<std::string> missing;
  for (const std::string& name : insert_factory_names()) {
    std::set<std::string> listed;
    for (const json::Value& parameter : param_info(name)) {
      listed.insert(field(parameter, "name").as_string());
    }
    for (const std::string& key : insert_param_names(name)) {
      // A key the realtime build refuses as unsupported belongs to the offline form alone.
      if (listed.count(key) == 0 && !realtime_refuses_as_unsupported(name, key)) {
        missing.push_back(name + " " + key);
      }
    }
  }
  INFO(missing.size() << " construction keys missing; first: "
                      << (missing.empty() ? std::string() : missing.front()));
  REQUIRE(missing.empty());
}

TEST_CASE("automation targets come first in id order, then construction-only keys by name",
          "[mastering][catalog]") {
  std::size_t construction_only = 0;
  for (const std::string& name : insert_factory_names()) {
    INFO(name);
    const std::unique_ptr<sonare::rt::ProcessorBase> processor = make_insert(name, "{}");
    REQUIRE(processor != nullptr);
    const auto descriptors = processor->parameter_descriptors();
    const json::Array params = param_info(name);
    REQUIRE(params.size() >= descriptors.size());
    std::set<std::string> descriptor_keys;
    for (std::size_t index = 0; index < descriptors.size(); ++index) {
      INFO("entry " << index);
      REQUIRE(field(params[index], "name").as_string() == descriptors[index].key);
      REQUIRE(field(params[index], "id").as_number() == static_cast<double>(descriptors[index].id));
      descriptor_keys.insert(descriptors[index].key);
    }
    std::string previous;
    for (std::size_t index = descriptors.size(); index < params.size(); ++index) {
      const std::string key = field(params[index], "name").as_string();
      INFO("entry " << index << " " << key);
      REQUIRE(field(params[index], "id").is_null());
      REQUIRE(field(params[index], "rtSafe").as_bool() == false);
      REQUIRE(descriptor_keys.count(key) == 0);
      if (index > descriptors.size()) REQUIRE(previous < key);
      previous = key;
      ++construction_only;
    }
  }
  // Every insert listing only its automation targets passes the loop above.
  REQUIRE(construction_only > 0);
}

TEST_CASE("choices list exactly the values construction accepts", "[mastering][catalog][.][slow]") {
  std::size_t with_choices = 0;
  for (const std::string& name : insert_factory_names()) {
    for (const json::Value& parameter : param_info(name)) {
      const std::string key = field(parameter, "name").as_string();
      const std::string type = field(parameter, "type").as_string();
      INFO(name << " parameter " << key);
      if (field(parameter, "choices").is_null()) {
        REQUIRE(type != "enum");
        continue;
      }
      ++with_choices;
      REQUIRE(type != "boolean");
      REQUIRE(field(parameter, "min").is_null());
      REQUIRE(field(parameter, "max").is_null());
      const std::vector<double> values = choice_values(parameter);
      const std::vector<std::string> names = choice_names(parameter);
      REQUIRE_FALSE(values.empty());
      REQUIRE(std::is_sorted(values.begin(), values.end()));
      REQUIRE(std::adjacent_find(values.begin(), values.end()) == values.end());
      REQUIRE(std::set<std::string>(names.begin(), names.end()).size() == names.size());
      const json::Value& fallback = field(parameter, "default");
      if (fallback.is_number()) {
        REQUIRE(std::find(values.begin(), values.end(), fallback.as_number()) != values.end());
      }
      for (const double value : values) {
        INFO("choice " << value);
        REQUIRE(prepares_with(name, key, value, /*coupled=*/true));
      }
      // Every other value up to one past the largest listed must be refused: a
      // declared value the processor rejects is left out rather than listed.
      if (type != "enum") continue;
      for (double value = 0.0; value <= values.back() + 1.0; value += 1.0) {
        if (std::find(values.begin(), values.end(), value) != values.end()) continue;
        INFO("unlisted " << value);
        REQUIRE_FALSE(prepares_with(name, key, value));
      }
    }
  }
  REQUIRE(with_choices > 0);
}

TEST_CASE("a streaming repair insert publishes the subset a stream runs, its tokens the full set",
          "[mastering][catalog]") {
  using sonare::mastering::api::mastering_enum_names;
  // A token names the processor's setting whichever form reads it; the insert narrows what it runs.
  CHECK(mastering_enum_names("repair.decrackle", "mode") == "median, waveletShrinkage");
  CHECK(mastering_enum_names("", "repair.decrackle.mode") == "median, waveletShrinkage");
  CHECK(mastering_enum_names("repair.denoiseClassical", "noiseEstimator") ==
        "quantile, mcra, imcra, spp");
  CHECK(mastering_enum_names("", "repair.denoise.noiseEstimator") == "quantile, mcra, imcra, spp");
  for (const auto& [name, key, runs] :
       {std::tuple<const char*, const char*, const char*>{"repair.decrackle", "mode", "median"},
        {"repair.denoiseClassical", "noiseEstimator", "mcra, imcra, spp"}}) {
    INFO(name);
    const json::Array params = param_info(name);
    const json::Value* parameter = find_param(params, key);
    REQUIRE(parameter != nullptr);
    std::string joined;
    for (const std::string& choice : choice_names(*parameter)) {
      if (!joined.empty()) joined += ", ";
      joined += choice;
    }
    CHECK(joined == runs);
  }
}

TEST_CASE("a streaming repair insert refuses an offline-only token as unsupported",
          "[mastering][catalog]") {
  using sonare::mastering::api::mastering_enum_value;
  for (const auto& [name, chain_key, key, token] :
       {std::tuple<const char*, const char*, const char*, const char*>{
            "repair.decrackle", "repair.decrackle.mode", "mode", "waveletShrinkage"},
        {"repair.denoiseClassical", "repair.denoise.noiseEstimator", "noiseEstimator",
         "quantile"}}) {
    INFO(name);
    const std::optional<double> offline = mastering_enum_value("", chain_key, token);
    REQUIRE(offline.has_value());
    CHECK(mastering_enum_value(name, key, token) == offline);
    const std::string params = std::string("{\"") + key + "\":\"" + token + "\"}";
    try {
      (void)make_insert(name, params);
      FAIL("the streaming insert built with " << token);
    } catch (const sonare::SonareException& error) {
      CHECK(error.code() == sonare::ErrorCode::NotSupported);
    }
  }
}

TEST_CASE("choices leave out what the processor refuses and name an integer set by value",
          "[mastering][catalog]") {
  const json::Array exciter = param_info("saturation.exciter");
  const json::Value* aliasing = find_param(exciter, "aliasing");
  REQUIRE(aliasing != nullptr);
  REQUIRE(field(*aliasing, "type").as_string() == "enum");
  REQUIRE(choice_names(*aliasing) == std::vector<std::string>{"none", "oversample4x"});
  REQUIRE(choice_values(*aliasing) == std::vector<double>{0.0, 3.0});

  // A linear-phase EQ has no all-pass response to realize, and says so at prepare;
  // a build alone accepts it.
  const json::Array linear_phase = param_info("eq.linearPhase");
  const json::Value* band_type = find_param(linear_phase, "band0.type");
  REQUIRE(band_type != nullptr);
  REQUIRE(field(*band_type, "type").as_string() == "enum");
  const std::vector<std::string> band_types = choice_names(*band_type);
  REQUIRE(std::find(band_types.begin(), band_types.end(), "peak") != band_types.end());
  REQUIRE(std::find(band_types.begin(), band_types.end(), "allPass") == band_types.end());
  REQUIRE(builds_with("eq.linearPhase", "band0.type", json::Value(9.0)));

  // A whole-number control whose accepted set has holes: [1, 8] would invite a 3.
  const json::Array tube = param_info("saturation.tube");
  const json::Value* oversample = find_param(tube, "oversampleFactor");
  REQUIRE(oversample != nullptr);
  REQUIRE(field(*oversample, "type").as_string() == "number");
  REQUIRE(choice_values(*oversample) == std::vector<double>{1.0, 2.0, 4.0, 8.0});
  REQUIRE(choice_names(*oversample) == std::vector<std::string>{"1", "2", "4", "8"});
  REQUIRE(field(*oversample, "min").is_null());
  REQUIRE(field(*oversample, "max").is_null());
}

namespace {

// Names unique within the enum, and every declared value inside the scan with
// room to spare, so a value the scan cannot reach is a failure here first.
template <typename Enum>
std::vector<std::string> declared_names() {
  namespace detail = sonare::mastering::api::detail;
  const std::vector<detail::EnumChoice> choices = detail::enum_choices<Enum>();
  std::vector<std::string> names;
  for (const detail::EnumChoice& choice : choices) names.push_back(choice.name);
  REQUIRE_FALSE(choices.empty());
  REQUIRE(choices.back().value <= detail::kEnumOrdinalScanLimit - 1);
  REQUIRE(std::set<std::string>(names.begin(), names.end()).size() == names.size());
  return names;
}

}  // namespace

TEST_CASE("every enum a flat parameter selects has unique names within the scan",
          "[mastering][catalog]") {
  namespace m = sonare::mastering;
  (void)declared_names<sonare::rt::AliasingControl>();
  (void)declared_names<m::dynamics::DetectorMode>();
  (void)declared_names<m::saturation::WaveshaperCurve>();
  (void)declared_names<m::final::DitherType>();
  (void)declared_names<m::saturation::QuantizerMode>();
  (void)declared_names<sonare::effects::modulation::PhaserMixMode>();
  (void)declared_names<sonare::effects::modulation::PreFilterMode>();
  (void)declared_names<sonare::effects::modulation::DelayInterpolation>();
  (void)declared_names<sonare::effects::modulation::RotaryModel>();
  (void)declared_names<m::multiband::CrossoverMode>();
  (void)declared_names<m::eq::LinearPhaseEqConfig::Resolution>();
  (void)declared_names<m::eq::PassiveTubeComponentModel>();
  (void)declared_names<m::eq::StereoPlacement>();
  (void)declared_names<m::eq::PhaseMode>();
  (void)declared_names<m::eq::BiquadCoeffMode>();
  (void)declared_names<m::multiband::SaturationType>();
  (void)declared_names<m::saturation::AmpModel>();
  (void)declared_names<m::saturation::AmpTopology>();
  (void)declared_names<m::saturation::MicModel>();

  // The spelling rule on its awkward cases: an acronym, a `k` before a digit or
  // an acronym, and an interior capital.
  REQUIRE(declared_names<m::multiband::CrossoverSlope>() ==
          std::vector<std::string>{"lr2", "lr4", "lr8"});
  REQUIRE(declared_names<m::saturation::PowerTube>() ==
          std::vector<std::string>{"6l6", "el34", "el84", "6v6"});
  REQUIRE(declared_names<m::saturation::CabModel>() ==
          std::vector<std::string>{"guitar4x12", "bass8x10", "guitar1x12Combo", "guitar2x12Open"});
  REQUIRE(declared_names<m::eq::CutFilterSlope>().front() == "db12PerOct");
  REQUIRE(declared_names<m::eq::EqBandType>().back() == "allPass");
  REQUIRE(declared_names<m::dynamics::DetectorMode>().back() == "logRms");
}

TEST_CASE("every insert publishes a default for every construction key it automates",
          "[mastering][catalog]") {
  // The per-band EQ surface is the bulk of the flat parameter set and is only
  // read when the caller supplies a band, so it is the part that silently
  // publishes nothing unless the builders declare their bands explicitly.
  //
  // A few keys have no fallback, because absence means something else: a
  // cutoff beyond the default split adds a band, and a reverb's decaySec (or
  // the plate's preDelayMs) is used only when supplied. A string or an array
  // rides the JSON side-channel and has no numeric default at all.
  const std::set<std::string> no_fallback = {"cutoff2Hz", "cutoff3Hz", "cutoff4Hz", "cutoff5Hz",
                                             "cutoff6Hz", "cutoff7Hz", "decaySec",  "preDelayMs"};
  for (const std::string& name : insert_factory_names()) {
    const std::vector<std::string> construction_keys = insert_param_names(name);
    const std::set<std::string> keys(construction_keys.begin(), construction_keys.end());
    for (const json::Value& parameter : param_info(name)) {
      const std::string key = field(parameter, "name").as_string();
      const std::string type = field(parameter, "type").as_string();
      // A descriptor id with no construction key of the same name cannot have a
      // construction default, and correctly publishes none.
      if (keys.find(key) == keys.end()) continue;
      INFO(name << " parameter " << key);
      if (type == "string" || type == "array") {
        REQUIRE(field(parameter, "default").is_null());
        continue;
      }
      if (no_fallback.count(key) != 0) continue;
      REQUIRE_FALSE(field(parameter, "default").is_null());
    }
  }
}

#if SONARE_BUILD_ACOUSTIC_SIM && SONARE_BUILD_FX
TEST_CASE("room inserts publish enabled air absorption by default",
          "[mastering][catalog][acoustic]") {
  for (const char* name : {"effects.reverb.room", "effects.acoustic.roomMorph"}) {
    CAPTURE(name);
    const json::Array params = param_info(name);
    const json::Value* enabled = find_param(params, "airAbsorptionEnabled");
    REQUIRE(enabled != nullptr);
    CHECK(field(*enabled, "default").as_bool());
  }
}
#endif

TEST_CASE("a published default is a value construction accepts", "[mastering][catalog]") {
  for (const std::string& name : insert_factory_names()) {
    for (const json::Value& parameter : param_info(name)) {
      const json::Value& fallback = field(parameter, "default");
      if (fallback.is_null()) continue;
      const std::string key = field(parameter, "name").as_string();
      INFO(name << " parameter " << key);
      REQUIRE(builds_with(name, key, fallback));
    }
  }
}

#if SONARE_BUILD_FX
TEST_CASE("coupled GS TYPE selectors leave their pair-dependent domain open",
          "[mastering][catalog]") {
  const json::Array params = param_info("effects.gsEfx");
  const json::Value* type_msb = find_param(params, "typeMsb");
  const json::Value* type_lsb = find_param(params, "typeLsb");
  REQUIRE(type_msb != nullptr);
  REQUIRE(type_lsb != nullptr);

  // The valid values of either byte depend on its companion. A scalar probe
  // against the Thru companion cannot publish a bound or a choices list for it.
  for (const json::Value* selector : {type_msb, type_lsb}) {
    INFO(field(*selector, "name").as_string());
    CHECK(field(*selector, "min").is_null());
    CHECK(field(*selector, "max").is_null());
    CHECK(field(*selector, "choices").is_null());
  }

  // These documented non-Thru pairs must remain constructible even though a
  // single-key probe cannot measure their joint domain.
  REQUIRE(make_insert("effects.gsEfx", R"({"typeMsb":1,"typeLsb":16})") != nullptr);
  REQUIRE(make_insert("effects.gsEfx", R"({"typeMsb":2,"typeLsb":12})") != nullptr);
}
#endif

TEST_CASE("a published bound brackets the default and rejects the value beyond it",
          "[mastering][catalog]") {
  for (const std::string& name : insert_factory_names()) {
    for (const json::Value& parameter : param_info(name)) {
      const std::string key = field(parameter, "name").as_string();
      const json::Value& minimum = field(parameter, "min");
      const json::Value& maximum = field(parameter, "max");
      const json::Value& fallback = field(parameter, "default");
      INFO(name << " parameter " << key);

      if (!minimum.is_null() && !maximum.is_null()) {
        REQUIRE(minimum.as_number() <= maximum.as_number());
      }
      // The default has to sit inside the range the catalog publishes, or the
      // processor ships a configuration its own validation rejects.
      if (fallback.is_number()) {
        if (!minimum.is_null()) REQUIRE(fallback.as_number() >= minimum.as_number());
        if (!maximum.is_null()) REQUIRE(fallback.as_number() <= maximum.as_number());
      }
      // A bound is only worth publishing if it is enforced. One unit outside is
      // safely outside for every measured bound, whose resolution is far finer.
      if (!minimum.is_null()) {
        REQUIRE_FALSE(builds_with(name, key, json::Value(minimum.as_number() - 1.0)));
      }
      if (!maximum.is_null()) {
        REQUIRE_FALSE(builds_with(name, key, json::Value(maximum.as_number() + 1.0)));
      }
    }
  }
}

TEST_CASE("a bound builds exactly when it is not flagged exclusive", "[mastering][catalog]") {
  for (const std::string& name : insert_factory_names()) {
    for (const json::Value& parameter : param_info(name)) {
      const std::string key = field(parameter, "name").as_string();
      INFO(name << " parameter " << key);
      for (const char* side : {"min", "max"}) {
        const json::Value& bound = field(parameter, side);
        const bool exclusive =
            field(parameter, std::string(std::string(side) + "Exclusive").c_str()).as_bool();
        if (bound.is_null()) {
          REQUIRE_FALSE(exclusive);
          continue;
        }
        INFO(side << " " << bound.as_number());
        REQUIRE(builds_with(name, key, bound) == !exclusive);
        if (exclusive) {
          // A value strictly inside the limit builds, so the flag is the whole
          // story and the interval beyond the limit is not itself rejected.
          const double inside =
              bound.as_number() + (std::string(side) == "min" ? 1.0 : -1.0) *
                                      std::max(1.0e-4 * std::fabs(bound.as_number()), 1.0e-6);
          REQUIRE(builds_with(name, key, json::Value(inside)));
        }
      }
    }
  }
}

TEST_CASE("an EQ band ceiling follows the processing rate's Nyquist", "[mastering][catalog]") {
  const json::Array parametric = param_info("eq.parametric");
  const json::Value* frequency = find_param(parametric, "band0.frequencyHz");
  REQUIRE(frequency != nullptr);
  REQUIRE(field(*frequency, "maxRelativeTo").as_string() == "nyquist");
  REQUIRE(field(*frequency, "maxExclusive").as_bool());
  REQUIRE(field(*frequency, "max").as_number() == 24000.0);

  // The ceiling is the lower of `max` and the host's Nyquist: a band the probe
  // rate accepts is refused once the insert is prepared lower.
  const std::string below = R"({"band0.frequencyHz":12000})";
  const std::string above = R"({"band0.frequencyHz":20000})";
  auto prepared = make_insert("eq.parametric", above);
  REQUIRE(prepared != nullptr);
  REQUIRE_NOTHROW(prepared->prepare(48000.0, sonare::mastering::api::kInsertProbeBlockSize));
  auto narrow = make_insert("eq.parametric", above);
  REQUIRE_THROWS(narrow->prepare(22050.0, sonare::mastering::api::kInsertProbeBlockSize));
  auto fits = make_insert("eq.parametric", below);
  REQUIRE_NOTHROW(fits->prepare(32000.0, sonare::mastering::api::kInsertProbeBlockSize));

  // No other kind of key follows the rate.
  for (const std::string& name : insert_factory_names()) {
    for (const json::Value& parameter : param_info(name)) {
      if (field(parameter, "maxRelativeTo").is_null()) continue;
      INFO(name << " " << field(parameter, "name").as_string());
      REQUIRE(field(parameter, "maxRelativeTo").as_string() == "nyquist");
      REQUIRE(field(parameter, "unit").as_string() == "Hz");
      REQUIRE(field(parameter, "maxExclusive").as_bool());
    }
  }
  const json::Array compressor = param_info("dynamics.compressor");
  REQUIRE(field(*find_param(compressor, "ratio"), "maxRelativeTo").is_null());
  REQUIRE(field(*find_param(compressor, "makeupGainDb"), "maxRelativeTo").is_null());
}

TEST_CASE("a rate-specific descriptor publishes the ceiling accepted at that rate",
          "[mastering][catalog]") {
  const std::string rate_less = insert_param_info_json("eq.parametric");
  const std::string key = "band0.frequencyHz";

  // Below the probe rate the Nyquist is the ceiling, and it is exclusive.
  const json::Array at_44100 = param_info_at("eq.parametric", 44100.0);
  const json::Value* narrow = find_param(at_44100, key);
  REQUIRE(narrow != nullptr);
  CHECK(field(*narrow, "maxRelativeTo").as_string() == "nyquist");
  CHECK(field(*narrow, "max").as_number() == 22050.0);
  CHECK(field(*narrow, "maxExclusive").as_bool());
  CHECK_FALSE(prepares_at("eq.parametric", key, 22050.0, 44100.0));
  CHECK(prepares_at("eq.parametric", key, 22049.0, 44100.0));

  // A build that knows its rate reaches that rate's Nyquist frequency, so the published
  // ceiling is what one-shot processing accepts there; the rate-less build keeps 24000.
  const json::Array at_96000 = param_info_at("eq.parametric", 96000.0);
  const json::Value* wide = find_param(at_96000, key);
  REQUIRE(wide != nullptr);
  const double ceiling = field(*wide, "max").as_number();
  INFO("eq.parametric band0.frequencyHz max at 96000 = " << ceiling);
  CHECK(ceiling == 48000.0);
  CHECK(field(*wide, "maxExclusive").as_bool() ==
        !processes_at("eq.parametric", key, ceiling, 96000));
  CHECK(processes_at("eq.parametric", key, ceiling * (1.0 - 1.0e-4), 96000));
  CHECK_FALSE(processes_at("eq.parametric", key, ceiling * (1.0 + 1.0e-4), 96000));
  CHECK(field(*find_param(param_info("eq.parametric"), key), "max").as_number() == 24000.0);

  // Only the rate-following ceilings move; the rest of the descriptor is the
  // rate-less one.
  const json::Array base = param_info("eq.parametric");
  REQUIRE(at_44100.size() == base.size());
  for (size_t index = 0; index < base.size(); ++index) {
    if (field(base[index], "name").as_string() == key) continue;
    if (!field(base[index], "maxRelativeTo").is_null()) continue;
    CHECK(json::dump(at_44100[index]) == json::dump(base[index]));
  }
  const json::Array compressor = param_info_at("dynamics.compressor", 44100.0);
  CHECK(json::dump(json::Value(compressor)) ==
        json::dump(json::Value(param_info("dynamics.compressor"))));

  // The rate-less answer neither changes nor depends on an earlier rate query.
  CHECK(insert_param_info_json("eq.parametric") == rate_less);
  CHECK(insert_param_info_json_at_rate("eq.parametric", 44100.0) ==
        insert_param_info_json_at_rate("eq.parametric", 44100.0));
}

TEST_CASE("the rate-specific descriptor query refuses a rate outside the supported range",
          "[mastering][catalog]") {
  for (int rate : {-1, -48000, 7999, 100000000}) {
    CAPTURE(rate);
    CHECK(sonare_test::c_string_error(sonare_mastering_insert_param_info, "eq.parametric", rate) ==
          SONARE_ERROR_INVALID_PARAMETER);
    CHECK(sonare_last_error_code() == SONARE_ERROR_INVALID_PARAMETER);
    CHECK(std::string(sonare_last_error_message()) ==
          "sample_rate must be an integer in [8000, 384000]");
  }
  // The core query owns the check, so a fractional rate no C int can carry is refused there too.
  CHECK_THROWS_WITH(insert_param_info_json_at_rate("eq.parametric", 44100.5),
                    "sample_rate must be an integer in [8000, 384000]");

  CHECK(sonare_test::c_string(sonare_mastering_insert_param_info, "eq.parametric", 44100) ==
        insert_param_info_json_at_rate("eq.parametric", 44100.0));
  CHECK(sonare_test::c_string_error(sonare_mastering_insert_param_info, "no.such.insert", 44100) ==
        SONARE_ERROR_INVALID_PARAMETER);
  CHECK(sonare_test::c_string(sonare_mastering_insert_param_info, "eq.parametric", 0) ==
        insert_param_info_json("eq.parametric"));
}

TEST_CASE("published defaults come from the config struct's own initializers",
          "[mastering][catalog]") {
  const sonare::mastering::dynamics::CompressorConfig compressor;
  const json::Array compressor_params = param_info("dynamics.compressor");
  REQUIRE(find_param(compressor_params, "thresholdDb")->find("default")->as_number() ==
          static_cast<double>(compressor.threshold_db));
  REQUIRE(find_param(compressor_params, "ratio")->find("default")->as_number() ==
          static_cast<double>(compressor.ratio));
  REQUIRE(find_param(compressor_params, "releaseMs")->find("default")->as_number() ==
          static_cast<double>(compressor.release_ms));
  // auto_makeup is the standing example of a boolean config field whose key does
  // not end in "Enabled": it must publish as a JSON boolean, not as 0.
  const json::Value* auto_makeup = find_param(compressor_params, "autoMakeup");
  REQUIRE(auto_makeup->find("type")->as_string() == "boolean");
  REQUIRE(auto_makeup->find("default")->is_bool());
  REQUIRE(auto_makeup->find("default")->as_bool() == compressor.auto_makeup);
  // A boolean cannot be out of range, so it carries no measured bounds.
  REQUIRE(auto_makeup->find("min")->is_null());
  REQUIRE(auto_makeup->find("max")->is_null());

  const sonare::mastering::saturation::TapeConfig tape;
  REQUIRE(find_param(param_info("saturation.tape"), "driveDb")->find("default")->as_number() ==
          static_cast<double>(tape.drive_db));

  const sonare::mastering::stereo::ImagerConfig imager;
  REQUIRE(find_param(param_info("stereo.imager"), "width")->find("default")->as_number() ==
          static_cast<double>(imager.width));
}

TEST_CASE("measured bounds reproduce the validation they were measured through",
          "[mastering][catalog]") {
  // Compressor::validate_config demands ratio >= 1 and non-negative timings,
  // leaves thresholdDb open, and bounds makeupGainDb where its float gain overflows.
  const json::Array compressor = param_info("dynamics.compressor");
  REQUIRE(find_param(compressor, "ratio")->find("min")->as_number() == 1.0);
  REQUIRE(find_param(compressor, "ratio")->find("max")->is_null());
  REQUIRE(find_param(compressor, "attackMs")->find("min")->as_number() == 0.0);
  REQUIRE(find_param(compressor, "thresholdDb")->find("min")->is_null());
  REQUIRE(find_param(compressor, "makeupGainDb")->find("min")->is_null());
  const double makeup_max = find_param(compressor, "makeupGainDb")->find("max")->as_number();
  REQUIRE(makeup_max == 770.0);
  // sidechainHighPassHz is validated as non-negative: 0 passes everything.
  REQUIRE(find_param(compressor, "sidechainHighPassHz")->find("min")->as_number() == 0.0);
  REQUIRE_FALSE(find_param(compressor, "sidechainHighPassHz")->find("minExclusive")->as_bool());
  REQUIRE(builds_with("dynamics.compressor", "sidechainHighPassHz", json::Value(0.0)));
  // An inclusive bound carries a false flag, and an absent bound never an exclusive one.
  REQUIRE_FALSE(find_param(compressor, "attackMs")->find("minExclusive")->as_bool());
  REQUIRE_FALSE(find_param(compressor, "thresholdDb")->find("minExclusive")->as_bool());
  REQUIRE_FALSE(find_param(compressor, "thresholdDb")->find("maxExclusive")->as_bool());

  // The two-sided ranges the imager checks explicitly.
  const json::Array imager = param_info("stereo.imager");
  REQUIRE(find_param(imager, "width")->find("min")->as_number() == 0.0);
  REQUIRE(find_param(imager, "width")->find("max")->as_number() == 2.0);
  REQUIRE(find_param(imager, "decorrelationAmount")->find("max")->as_number() == 1.0);

  // A signed range, and an integer-valued parameter: the flat surface rounds
  // before the field sees it, so its bounds are whole numbers rather than the
  // midpoint between the last accepted and first rejected setting.
  REQUIRE(find_param(param_info("stereo.stereoBalance"), "balance")->find("min")->as_number() ==
          -1.0);
  const json::Array balance = param_info("stereo.stereoBalance");
  const json::Value* gain = find_param(balance, "gain");
  REQUIRE(gain != nullptr);
  REQUIRE(field(*gain, "min").as_number() == 0.0);
  REQUIRE(field(*gain, "max").is_null());
  REQUIRE(field(*gain, "uiMin").as_number() == 0.0);
  REQUIRE(field(*gain, "uiMax").as_number() == 2.0);
  REQUIRE(make_insert("stereo.stereoBalance", R"({"gain":3.0})") != nullptr);
  const json::Array bitcrusher = param_info("saturation.bitcrusher");
  REQUIRE(find_param(bitcrusher, "bitDepth")->find("min")->as_number() == 2.0);
  REQUIRE(find_param(bitcrusher, "bitDepth")->find("max")->as_number() == 24.0);
}

TEST_CASE("declaring a band's parameters does not make its keys count as read",
          "[mastering][catalog]") {
  // The band readers are replayed against a throwaway map so the catalog learns
  // every band key without the live map probing it. A crossover band the
  // default split does not create is declared that way, so its key must still
  // be reported as ignored.
  std::vector<std::string> ignored;
  REQUIRE(make_insert("multiband.compressor", R"({"band5.ratio":2.0})", &ignored) != nullptr);
  REQUIRE(ignored == std::vector<std::string>{"band5.ratio"});

  // And once the crossover has enough cutoffs for that band, it is read.
  ignored.clear();
  REQUIRE(make_insert("multiband.compressor",
                      R"({"cutoff0Hz":100,"cutoff1Hz":300,"cutoff2Hz":1000,"cutoff3Hz":3000,)"
                      R"("cutoff4Hz":8000,"band5.ratio":2.0})",
                      &ignored) != nullptr);
  REQUIRE(ignored.empty());
}

TEST_CASE("any one key of an EQ band makes the band exist", "[mastering][catalog]") {
  // One rule across every EQ family: a band a caller addresses by any of its
  // keys is built, so no supplied band key is dropped for lack of a frequency.
  for (const char* config : {R"({"band0.q":2.0})", R"({"band2.enabled":true})"}) {
    for (const char* name : {"eq.parametric", "eq.minimumPhase", "eq.linearPhase"}) {
      std::vector<std::string> ignored;
      REQUIRE(make_insert(name, config, &ignored) != nullptr);
      INFO(name << " " << config);
      REQUIRE(ignored.empty());
    }
  }
  std::vector<std::string> ignored;
  REQUIRE(make_insert("eq.dynamic", R"({"band0.ratio":3.0})", &ignored) != nullptr);
  REQUIRE(ignored.empty());
  REQUIRE(make_insert("eq.midSide", R"({"sideBand1.q":2.0})", &ignored) != nullptr);
  REQUIRE(ignored.empty());
  REQUIRE(make_insert("multiband.dynamicEq", R"({"band1.dyn2.ratio":3.0})", &ignored) != nullptr);
  REQUIRE(ignored.empty());
}

namespace {

unsigned int descriptor_id(const sonare::rt::ProcessorBase& processor, const std::string& key) {
  for (const auto& descriptor : processor.parameter_descriptors()) {
    if (descriptor.key == key) return descriptor.id;
  }
  FAIL("no descriptor " << key);
  return 0;
}

// Settled output RMS of a 60 Hz tone, which sits inside the lowest crossover band.
float settled_low_band_rms(sonare::rt::ProcessorBase& processor) {
  constexpr int kRate = 48000;
  constexpr int kBlock = 512;
  processor.prepare(kRate, kBlock);
  double sum = 0.0;
  int counted = 0;
  for (int block = 0; block < 60; ++block) {
    std::vector<float> left(kBlock);
    for (int i = 0; i < kBlock; ++i) {
      const double t = static_cast<double>(block * kBlock + i) / kRate;
      left[static_cast<size_t>(i)] =
          static_cast<float>(0.25 * std::sin(2.0 * sonare::constants::kPiD * 60.0 * t));
    }
    std::vector<float> right = left;
    float* channels[] = {left.data(), right.data()};
    processor.process(channels, 2, kBlock);
    if (block >= 40) {
      for (const float sample : left) sum += static_cast<double>(sample) * sample;
      counted += kBlock;
    }
  }
  return static_cast<float>(std::sqrt(sum / counted));
}

std::string static_cut_json(int slot) {
  const std::string prefix = "\"band0.dyn" + std::to_string(slot) + ".";
  return "{" + prefix + "frequencyHz\":60," + prefix + "staticGainDb\":-12," + prefix + "q\":1," +
         prefix + "ratio\":1," + prefix + "thresholdDb\":0}";
}

}  // namespace

TEST_CASE("sparse multiband dynamic EQ sub-bands keep the slot their keys name",
          "[mastering][catalog]") {
  using sonare::mastering::multiband::MultibandDynamicEq;
  auto dense = make_insert("multiband.dynamicEq", static_cut_json(0));
  auto sparse = make_insert("multiband.dynamicEq", static_cut_json(2));
  REQUIRE(dense != nullptr);
  REQUIRE(sparse != nullptr);

  const auto& sparse_bands = dynamic_cast<MultibandDynamicEq&>(*sparse).config().bands[0];
  REQUIRE(sparse_bands.size() == 3);
  REQUIRE_FALSE(sparse_bands[0].enabled);
  REQUIRE_FALSE(sparse_bands[1].enabled);
  REQUIRE(sparse_bands[2].enabled);
  REQUIRE(sparse_bands[2].static_gain_db == -12.0f);

  const float cut = settled_low_band_rms(*dense);
  REQUIRE(settled_low_band_rms(*sparse) == Catch::Approx(cut).margin(1.0e-5));

  // The absent dyn0 slot must not reach the supplied dyn2 filter.
  REQUIRE(sparse->set_parameter(descriptor_id(*sparse, "band0.dyn0.staticGainDb"), 6.0f));
  REQUIRE(settled_low_band_rms(*sparse) == Catch::Approx(cut).margin(1.0e-5));
  REQUIRE(sparse->set_parameter(descriptor_id(*sparse, "band0.dyn0.staticGainDb"), 0.0f));

  // The dyn2 descriptor reaches the dyn2 filter, as dyn0 does in the dense layout.
  REQUIRE(dense->set_parameter(descriptor_id(*dense, "band0.dyn0.staticGainDb"), 0.0f));
  REQUIRE(sparse->set_parameter(descriptor_id(*sparse, "band0.dyn2.staticGainDb"), 0.0f));
  const float open = settled_low_band_rms(*dense);
  REQUIRE(open > cut * 2.0f);
  REQUIRE(settled_low_band_rms(*sparse) == Catch::Approx(open).margin(1.0e-5));
  REQUIRE(dynamic_cast<MultibandDynamicEq&>(*sparse).config().bands[0][2].static_gain_db == 0.0f);

  // A gap between supplied slots keeps both at their own index.
  auto gapped = make_insert("multiband.dynamicEq",
                            R"({"band0.dyn0.frequencyHz":40,"band0.dyn2.frequencyHz":80})");
  REQUIRE(gapped != nullptr);
  const auto& gapped_bands = dynamic_cast<MultibandDynamicEq&>(*gapped).config().bands[0];
  REQUIRE(gapped_bands.size() == 3);
  REQUIRE(gapped_bands[0].frequency_hz == 40.0f);
  REQUIRE_FALSE(gapped_bands[1].enabled);
  REQUIRE(gapped_bands[2].frequency_hz == 80.0f);
}

TEST_CASE("the parameter info schema list matches what the writer emits", "[mastering][catalog]") {
  // Every insert, not one: the writer emits the same eight keys per descriptor
  // regardless of the processor, so a list derived from a single sample would
  // pass while describing nothing about the rest.
  std::set<std::string> actual;
  for (const auto& name : insert_factory_names()) {
    const auto paths = sonare::test::schema_paths_of(insert_param_info_json(name));
    actual.insert(paths.begin(), paths.end());
  }
  const auto& expected_paths = sonare::mastering::api::insert_param_info_schema_paths();
  const std::set<std::string> expected(expected_paths.begin(), expected_paths.end());
  REQUIRE_FALSE(actual.empty());
  REQUIRE(actual == expected);
}

TEST_CASE("the processor catalog schema list matches what the writer emits",
          "[mastering][catalog]") {
  const auto actual =
      sonare::test::schema_paths_of(sonare::mastering::api::processor_catalog_json());
  const auto& expected_paths = sonare::mastering::api::processor_catalog_schema_paths();
  const std::set<std::string> expected(expected_paths.begin(), expected_paths.end());
  REQUIRE(actual == expected);

  // The params interior is the parameter info schema under a prefix. Both lists
  // are written out literally so a reader outside this language can parse them,
  // which is exactly what lets the two copies drift; this is what stops them.
  std::set<std::string> prefixed;
  for (const auto& path : sonare::mastering::api::insert_param_info_schema_paths()) {
    prefixed.insert("[].params" + path);
  }
  std::set<std::string> interior;
  for (const auto& path : expected) {
    if (path.rfind("[].params[]", 0) == 0) interior.insert(path);
  }
  REQUIRE(interior == prefixed);

  std::set<std::string> slot_prefixed;
  for (const auto& path : sonare::mastering::api::insert_slot_info_schema_paths()) {
    slot_prefixed.insert("[].slots" + path);
  }
  std::set<std::string> slot_interior;
  for (const auto& path : expected) {
    if (path.rfind("[].slots[]", 0) == 0) slot_interior.insert(path);
  }
  REQUIRE(slot_interior == slot_prefixed);
}

TEST_CASE("each processor catalog entry has one specific description", "[mastering][catalog]") {
  const json::Value catalog = json::parse_strict(sonare::mastering::api::processor_catalog_json());
  std::set<std::string> actual_ids;
  for (const json::Value& entry : catalog.as_array()) {
    const std::string id = field(entry, "id").as_string();
    INFO(id);
    REQUIRE(actual_ids.insert(id).second);
    const json::Value* description_value = entry.find("description");
    REQUIRE(description_value != nullptr);
    REQUIRE(description_value->is_string());
    const std::string& description = description_value->as_string();
    REQUIRE_FALSE(description.empty());
    CHECK(description.back() == '.');
    CHECK(std::count(description.begin(), description.end(), '.') == 1);
    CHECK(description.find(id) == std::string::npos);

    for (const json::Value& parameter : field(entry, "params").as_array()) {
      CHECK_FALSE(parameter.contains("description"));
    }
    const json::Value* offline_params = entry.find("offlineParams");
    if (offline_params != nullptr) {
      for (const json::Value& parameter : offline_params->as_array()) {
        CHECK_FALSE(parameter.contains("description"));
      }
    }
  }

  std::set<std::string> expected_ids;
  for (const std::string& id : sonare::mastering::api::processor_names()) expected_ids.insert(id);
  for (const std::string& id : sonare::mastering::api::pair_processor_names()) {
    expected_ids.insert(id);
  }
  for (const std::string& id : insert_factory_names()) expected_ids.insert(id);
  CHECK(actual_ids == expected_ids);
}

TEST_CASE("the slot info schema list matches what the writer emits", "[mastering][catalog]") {
  std::set<std::string> actual;
  for (const auto& name : insert_factory_names()) {
    const auto paths =
        sonare::test::schema_paths_of(sonare::mastering::api::insert_slot_info_json(name));
    actual.insert(paths.begin(), paths.end());
  }
  const auto& expected_paths = sonare::mastering::api::insert_slot_info_schema_paths();
  const std::set<std::string> expected(expected_paths.begin(), expected_paths.end());
  REQUIRE_FALSE(actual.empty());
  REQUIRE(actual == expected);
}

TEST_CASE("a slotted key supplied the way its slot's rule says is read",
          "[mastering][catalog][.][slow]") {
  // The published rule is the one construction applies: supplying the key
  // alone, plus the cutoffs its crossover band needs, reaches the processor.
  // Without those cutoffs a band past the default split is not built, which is
  // what keeps minCrossoverCutoffs from being inflated.
  const int default_cutoffs =
      static_cast<int>(sonare::mastering::multiband::CrossoverConfig{}.cutoffs_hz.size());
  size_t slotted = 0;
  size_t gated_by_crossover = 0;
  for (const auto& name : insert_factory_names()) {
    const json::Value slots_value =
        json::parse_strict(sonare::mastering::api::insert_slot_info_json(name));
    const json::Array& slots = slots_value.as_array();
    for (const json::Value& parameter : param_info(name)) {
      if (field(parameter, "slot").is_null()) continue;
      const std::string key = field(parameter, "name").as_string();
      const json::Value& fallback = field(parameter, "default");
      if (!fallback.is_number() && !fallback.is_bool()) continue;
      ++slotted;
      INFO(name << " " << key);
      std::vector<std::string> ignored;
      REQUIRE(make_insert(name, probe_json(name, key, fallback), &ignored) != nullptr);
      REQUIRE(ignored.empty());

      int required = 0;
      for (std::string slot = field(parameter, "slot").as_string(); !slot.empty();) {
        std::string parent;
        for (const json::Value& entry : slots) {
          if (field(entry, "name").as_string() != slot) continue;
          required =
              std::max(required, static_cast<int>(field(entry, "minCrossoverCutoffs").as_number()));
          if (!field(entry, "parent").is_null()) parent = field(entry, "parent").as_string();
        }
        slot = parent;
      }
      if (required <= default_cutoffs) continue;
      ++gated_by_crossover;
      json::Object alone;
      alone.emplace(key, fallback);
      ignored.clear();
      REQUIRE(make_insert(name, json::dump(json::Value(std::move(alone))), &ignored) != nullptr);
      REQUIRE(ignored == std::vector<std::string>{key});
    }
  }
  REQUIRE(slotted > 0);
  REQUIRE(gated_by_crossover > 0);
}

namespace {

// The closed unit vocabulary the catalog schema publishes.
const std::set<std::string>& unit_vocabulary() {
  static const std::set<std::string> units = {
      "dB",        "dBFS",  "dBTP",  "LUFS",    "Hz",    "ms",  "s",        "samples",
      "m",         "cm",    "deg",   "percent", "degC",  "V",   "inPerSec", "dBPerOct",
      "semitones", "cents", "ratio", "bits",    "count", "bpm", "none"};
  return units;
}

// What is wrong with a descriptor list, one line per defect. Takes the parsed
// list rather than an insert name so a hand-built list can show each rule bites.
std::vector<std::string> descriptor_defects(const json::Array& params) {
  std::vector<std::string> defects;
  std::set<std::string> names;
  for (const json::Value& parameter : params) names.insert(field(parameter, "name").as_string());
  for (const json::Value& parameter : params) {
    const std::string name = field(parameter, "name").as_string();
    const json::Value& unit = field(parameter, "unit");
    if (field(parameter, "type").as_string() == "number") {
      if (!unit.is_string()) {
        defects.push_back(name + ": numeric parameter declares no unit");
      } else if (unit_vocabulary().count(unit.as_string()) == 0) {
        defects.push_back(name + ": unit " + unit.as_string() + " outside the vocabulary");
      }
    } else if (!unit.is_null()) {
      defects.push_back(name + ": non-numeric parameter carries a unit");
    }
    const std::string scale = field(parameter, "scale").as_string();
    if (scale != "linear" && scale != "log") defects.push_back(name + ": unknown scale");

    const json::Value& ui_min = field(parameter, "uiMin");
    const json::Value& ui_max = field(parameter, "uiMax");
    const json::Value& min = field(parameter, "min");
    const json::Value& max = field(parameter, "max");
    for (const json::Value* ui : {&ui_min, &ui_max}) {
      if (ui->is_null()) continue;
      const bool min_open = field(parameter, "minExclusive").as_bool();
      const bool max_open = field(parameter, "maxExclusive").as_bool();
      if (min.is_number() &&
          (ui->as_number() < min.as_number() || (min_open && ui->as_number() == min.as_number()))) {
        defects.push_back(name + ": display range below the accepted range");
      }
      if (max.is_number() &&
          (ui->as_number() > max.as_number() || (max_open && ui->as_number() == max.as_number()))) {
        defects.push_back(name + ": display range above the accepted range");
      }
    }
    if (ui_min.is_number() && ui_max.is_number() && ui_min.as_number() > ui_max.as_number()) {
      defects.push_back(name + ": display range is inverted");
    }

    for (const json::Value& dependency : field(parameter, "dependsOn").as_array()) {
      const std::string sibling = field(dependency, "key").as_string();
      const std::string relation = field(dependency, "relation").as_string();
      if (sibling == name || names.count(sibling) == 0) {
        defects.push_back(name + ": dependsOn names no sibling");
      }
      if (relation != "lt" && relation != "le" && relation != "gt" && relation != "ge") {
        defects.push_back(name + ": dependsOn relation is unknown");
      }
      const json::Value* factor = dependency.find("factor");
      if (factor == nullptr || !factor->is_number() || !(factor->as_number() > 0)) {
        defects.push_back(name + ": dependsOn factor is not a positive number");
      }
    }
    std::set<std::string> related;
    for (const json::Value& dependency : field(parameter, "dependsOn").as_array()) {
      related.insert(field(dependency, "key").as_string());
    }
    for (const json::Value& sibling : field(parameter, "coupledWith").as_array()) {
      const std::string other = sibling.as_string();
      if (other == name || names.count(other) == 0) {
        defects.push_back(name + ": coupledWith names no sibling");
      }
      if (!related.insert(other).second) {
        defects.push_back(name + ": coupledWith repeats a sibling already related");
      }
    }
  }
  return defects;
}

json::Array parse_descriptors(const std::string& text) {
  const json::Value parsed = json::parse_strict(text);
  REQUIRE(parsed.is_array());
  return parsed.as_array();
}

// One descriptor in the writer's shape, with @p overrides spliced over the valid defaults.
std::string descriptor_text(const std::string& overrides) {
  return R"([{"name":"a","id":null,"rtSafe":false,"type":"number","min":0,"max":10,)"
         R"("minExclusive":false,"maxExclusive":false,"maxRelativeTo":null,"default":1,)"
         R"("unit":"Hz","uiMin":null,"uiMax":null,"scale":"linear","choices":null,"slot":null,)"
         R"("dependsOn":[],"coupledWith":[]})" +
         overrides + "]";
}

}  // namespace

TEST_CASE("every numeric parameter declares a unit, a scale and a consistent display range",
          "[mastering][catalog]") {
  size_t numeric = 0;
  std::vector<std::string> defects;
  for (const std::string& name : insert_factory_names()) {
    const json::Array params = param_info(name);
    for (const json::Value& parameter : params) {
      if (field(parameter, "type").as_string() == "number") ++numeric;
    }
    for (const std::string& defect : descriptor_defects(params)) {
      defects.push_back(name + " " + defect);
    }
  }
  CHECK(numeric > 1000);
  INFO(defects.size() << " defects, first: " << (defects.empty() ? "" : defects.front()));
  CHECK(defects.empty());
}

TEST_CASE("the descriptor check reports each defect it exists to catch", "[mastering][catalog]") {
  REQUIRE(descriptor_defects(parse_descriptors(descriptor_text(""))).empty());

  const auto defects_of = [](const std::string& from, const std::string& to) {
    std::string text = descriptor_text("");
    const size_t at = text.find(from);
    REQUIRE(at != std::string::npos);
    text.replace(at, from.size(), to);
    return descriptor_defects(parse_descriptors(text));
  };
  CHECK(defects_of(R"("unit":"Hz")", R"("unit":null)").size() == 1);
  CHECK(defects_of(R"("unit":"Hz")", R"("unit":"furlongs")").size() == 1);
  CHECK(defects_of(R"("unit":"Hz")", R"("unit":"none")").empty());
  CHECK(defects_of(R"("scale":"linear")", R"("scale":"sideways")").size() == 1);
  CHECK(defects_of(R"("uiMin":null)", R"("uiMin":-1)").size() == 1);
  CHECK(defects_of(R"("uiMax":null)", R"("uiMax":11)").size() == 1);
  CHECK(defects_of(R"("uiMax":null)", R"("uiMax":10)").empty());
  CHECK(
      defects_of(
          R"("maxExclusive":false,"maxRelativeTo":null,"default":1,"unit":"Hz","uiMin":null,"uiMax":null)",
          R"("maxExclusive":true,"maxRelativeTo":null,"default":1,"unit":"Hz","uiMin":null,"uiMax":10)")
          .size() == 1);
  CHECK(defects_of(R"("uiMin":null,"uiMax":null)", R"("uiMin":6,"uiMax":5)").size() == 1);
  CHECK(defects_of(R"("dependsOn":[])", R"("dependsOn":[{"key":"b","relation":"le","factor":1}])")
            .size() == 1);
  CHECK(defects_of(R"("dependsOn":[])", R"("dependsOn":[{"key":"a","relation":"le","factor":1}])")
            .size() == 1);
  CHECK(defects_of(R"("dependsOn":[])", R"("dependsOn":[{"key":"b","relation":"le","factor":0}])")
            .size() == 2);
  CHECK(defects_of(R"("coupledWith":[])", R"("coupledWith":["b"])").size() == 1);
  CHECK(defects_of(R"("coupledWith":[])", R"("coupledWith":["a"])").size() == 1);
  CHECK(defects_of(R"("type":"number")", R"("type":"boolean")").size() == 1);
}

TEST_CASE("declared units follow what each reader declared, not the key's spelling",
          "[mastering][catalog]") {
  const auto unit_of = [](const std::string& insert, const std::string& key) {
    const json::Array params = param_info(insert);
    const json::Value* parameter = find_param(params, key);
    REQUIRE(parameter != nullptr);
    return field(*parameter, "unit").is_null() ? std::string("null")
                                               : field(*parameter, "unit").as_string();
  };
  const auto scale_of = [](const std::string& insert, const std::string& key) {
    const json::Array params = param_info(insert);
    const json::Value* parameter = find_param(params, key);
    REQUIRE(parameter != nullptr);
    return field(*parameter, "scale").as_string();
  };
  CHECK(unit_of("dynamics.compressor", "thresholdDb") == "dB");
  CHECK(unit_of("dynamics.compressor", "ratio") == "ratio");
  CHECK(unit_of("dynamics.compressor", "attackMs") == "ms");
  CHECK(unit_of("dynamics.compressor", "sidechainHighPassHz") == "Hz");
  CHECK(unit_of("maximizer.truePeakLimiter", "ceilingDbtp") == "dBTP");
  CHECK(unit_of("maximizer.truePeakLimiter", "oversampleFactor") == "ratio");
  CHECK(unit_of("eq.linearPhase", "fftSize") == "samples");
  CHECK(unit_of("eq.parametric", "band0.slopeDbOct") == "dBPerOct");
  CHECK(unit_of("eq.parametric", "band0.q") == "none");
  CHECK(unit_of("saturation.tape", "speedIps") == "inPerSec");
  CHECK(unit_of("saturation.tube", "biasV") == "V");
  CHECK(unit_of("saturation.bitcrusher", "bitDepth") == "bits");
  CHECK(unit_of("saturation.bitcrusher", "mix") == "none");
  CHECK(unit_of("stereo.binaural", "azimuthDeg") == "deg");
  CHECK(unit_of("stereo.autoPan", "phase") == "none");

  CHECK(scale_of("dynamics.compressor", "attackMs") == "log");
  CHECK(scale_of("dynamics.compressor", "thresholdDb") == "linear");
  CHECK(scale_of("dynamics.deesser", "frequencyHz") == "log");
  CHECK(scale_of("multiband.compressor", "cutoff0Hz") == "log");
  CHECK(scale_of("dynamics.compressor", "ratio") == "linear");

#ifdef SONARE_WITH_FX
  CHECK(unit_of("effects.reverb.room", "lengthM") == "m");
  CHECK(unit_of("effects.reverb.room", "airHumidityPercent") == "percent");
  CHECK(unit_of("effects.reverb.room", "airTemperatureC") == "degC");
  CHECK(unit_of("effects.reverb.fdn", "decaySec") == "s");
  CHECK(unit_of("effects.modulation.pitchShifter", "pitchCents") == "cents");
  CHECK(unit_of("effects.modulation.pitchShifter", "pitchSemitones") == "semitones");
  CHECK(unit_of("effects.reverb.plate", "modDepthSamples") == "samples");
  CHECK(unit_of("saturation.ampSim", "micDistanceCm") == "cm");
#endif
}

namespace {

struct DeclaredDependency {
  std::string insert;
  std::string key;
  std::string sibling;
  std::string relation;
};

std::vector<DeclaredDependency> declared_dependencies() {
  std::vector<DeclaredDependency> found;
  for (const std::string& name : insert_factory_names()) {
    for (const json::Value& parameter : param_info(name)) {
      for (const json::Value& dependency : field(parameter, "dependsOn").as_array()) {
        found.push_back({name, field(parameter, "name").as_string(),
                         field(dependency, "key").as_string(),
                         field(dependency, "relation").as_string()});
      }
    }
  }
  return found;
}

bool has_dependency(const std::vector<DeclaredDependency>& all, const std::string& insert,
                    const std::string& key, const std::string& sibling,
                    const std::string& relation) {
  for (const DeclaredDependency& entry : all) {
    if (entry.insert == insert && entry.key == key && entry.sibling == sibling &&
        entry.relation == relation) {
      return true;
    }
  }
  return false;
}

}  // namespace

TEST_CASE("common controls publish a display range inside their accepted range",
          "[mastering][catalog]") {
  const auto range_of = [](const std::string& insert, const std::string& key) {
    const json::Array params = param_info(insert);
    const json::Value* parameter = find_param(params, key);
    REQUIRE(parameter != nullptr);
    REQUIRE(field(*parameter, "uiMin").is_number());
    REQUIRE(field(*parameter, "uiMax").is_number());
    return std::pair<double, double>(field(*parameter, "uiMin").as_number(),
                                     field(*parameter, "uiMax").as_number());
  };
  CHECK(range_of("dynamics.compressor", "thresholdDb") == std::pair<double, double>(-60, 0));
  CHECK(range_of("effects.modulation.chorus", "rateHz") == std::pair<double, double>(0, 10));
  // The gate refuses a threshold below its close threshold's default, so the window starts there.
  CHECK(range_of("dynamics.gate", "thresholdDb") == std::pair<double, double>(-50, 0));
}

TEST_CASE("sibling dependencies are declared for every coupled pair", "[mastering][catalog]") {
  const auto all = declared_dependencies();
  CHECK(has_dependency(all, "dynamics.gate", "closeThresholdDb", "thresholdDb", "le"));
  CHECK(has_dependency(all, "dynamics.gate", "thresholdDb", "closeThresholdDb", "ge"));
  CHECK(has_dependency(all, "maximizer.adaptiveRelease", "minReleaseMs", "maxReleaseMs", "le"));
  CHECK(has_dependency(all, "maximizer.adaptiveRelease", "maxReleaseMs", "minReleaseMs", "ge"));
  CHECK(has_dependency(all, "maximizer.adaptiveRelease", "crestLow", "crestHigh", "le"));
  CHECK(has_dependency(all, "maximizer.adaptiveRelease", "crestHigh", "crestLow", "ge"));
  CHECK(has_dependency(all, "spectral.spectralShaper", "frequencyHz", "highFrequencyHz", "lt"));
  CHECK(has_dependency(all, "spectral.spectralShaper", "highFrequencyHz", "frequencyHz", "gt"));
  CHECK(has_dependency(all, "eq.linearPhase", "kernelSize", "fftSize", "le"));
  CHECK(has_dependency(all, "eq.equalizer", "kernelSize", "fftSize", "le"));
  CHECK(has_dependency(all, "multiband.compressor", "cutoff0Hz", "cutoff1Hz", "lt"));
  CHECK(has_dependency(all, "multiband.compressor", "cutoff1Hz", "cutoff0Hz", "gt"));
  CHECK(has_dependency(all, "saturation.multibandExciter", "cutoff1Hz", "cutoff0Hz", "gt"));
#ifdef SONARE_WITH_FX
  CHECK(has_dependency(all, "effects.reverb.room", "sourceX", "lengthM", "le"));
  CHECK(has_dependency(all, "effects.reverb.room", "listenerY", "widthM", "lt"));
  CHECK(has_dependency(all, "effects.reverb.room", "sourceZ", "heightM", "le"));
#endif
#ifdef SONARE_HAVE_ACOUSTIC
  CHECK(has_dependency(all, "effects.acoustic.roomMorph", "listenerX", "lengthM", "lt"));
#endif
}

TEST_CASE("a declared sibling bound is one construction enforces", "[mastering][catalog]") {
  // Every declaration is held to the validation it describes: with the sibling
  // at its default, a value on the wrong side of it is refused when the insert
  // is built.
  size_t checked = 0;
  std::vector<std::string> unenforced;
  // One representative per distinct pair: the indexed keys of a crossover and the
  // processors sharing a pair read it through the same builder.
  std::set<std::string> seen;
  const auto collapsed = [](std::string text) {
    text.erase(std::remove_if(text.begin(), text.end(),
                              [](unsigned char c) { return std::isdigit(c) != 0; }),
               text.end());
    return text;
  };
  for (const DeclaredDependency& entry : declared_dependencies()) {
    if (!seen.insert(collapsed(entry.key) + collapsed(entry.sibling) + entry.relation).second) {
      continue;
    }
    const json::Array params = param_info(entry.insert);
    const json::Value* sibling = find_param(params, entry.sibling);
    REQUIRE(sibling != nullptr);
    const json::Value& fallback = field(*sibling, "default");
    if (!fallback.is_number()) continue;
    const bool upper = entry.relation == "lt" || entry.relation == "le";
    const double violating = fallback.as_number() + (upper ? 1.0 : -1.0);

    json::Object body;
    for (const auto& param : insert_probe_params(entry.insert, entry.key, 0.0)) {
      if (param.key != entry.key && param.key != entry.sibling) {
        body.emplace(param.key, json::Value(param.value));
      }
    }
    body.emplace(entry.sibling, fallback);
    body.emplace(entry.key, json::Value(violating));
    ++checked;
    bool refused = false;
    try {
      auto processor = make_insert(entry.insert, json::dump(json::Value(std::move(body))));
      refused = processor == nullptr;
    } catch (...) {
      refused = true;
    }
    if (!refused) {
      unenforced.push_back(entry.insert + " " + entry.key + " " + entry.relation + " " +
                           entry.sibling);
    }
  }
  CHECK(checked >= 12);
  INFO(unenforced.size() << " unenforced, first: " << (unenforced.empty() ? "" : unenforced[0]));
  CHECK(unenforced.empty());
}

TEST_CASE("a linear-phase kernel longer than its FFT is refused when the insert is built",
          "[mastering][catalog]") {
  for (const char* name : {"eq.linearPhase", "eq.equalizer"}) {
    INFO(name);
    CHECK_THROWS(make_insert(name, R"({"fftSize":1024,"kernelSize":2047})"));
    CHECK_THROWS(make_insert(name, R"({"fftSize":1024,"kernelSize":1025})"));
    CHECK(make_insert(name, R"({"fftSize":1024,"kernelSize":1023})") != nullptr);
  }
}

#ifdef SONARE_WITH_FX
TEST_CASE("every effects-insert config field has a construction key", "[mastering][catalog]") {
  // A config field with no key is unreachable from every binding, and nothing
  // else here detects it: the DSP tests build the config struct directly and the
  // catalog only publishes keys someone already wrote. The mastering processors
  // are guarded at compile time by SONARE_ASSERT_TABLE_COVERS, which pairs a
  // field table with its struct. These have no table — insert_factory.cpp spells
  // their keys by hand — so the equivalent question is asked of the factory's
  // own behaviour instead.
  //
  // The population is every effects insert whose keys stand one to one with its
  // config's fields. The reverbs are outside it and an `unexposed` count would
  // misdescribe them in both directions: they probe alias keys for one field
  // (`damping` / `hfDamping`), derive one field from another key (`decaySec` ->
  // `decay`), and carry nested members that one field spans several keys of (a
  // room's dimensions, its endpoints, its air). Counting keys answers nothing
  // there, so they are guarded at compile time instead, by the arity assertions
  // beside their builders in insert_factory.cpp.
  namespace modulation = sonare::effects::modulation;
  require_a_key_per_config_field<modulation::PhaserConfig>("effects.modulation.phaser");
  require_a_key_per_config_field<modulation::RotaryConfig>("effects.modulation.rotary");
  require_a_key_per_config_field<modulation::ChorusConfig>("effects.modulation.chorus");
  require_a_key_per_config_field<modulation::FlangerConfig>("effects.modulation.flanger");
  require_a_key_per_config_field<modulation::PitchShifterConfig>("effects.modulation.pitchShifter");
  require_a_key_per_config_field<modulation::EnsembleConfig>("effects.modulation.ensemble");
  require_a_key_per_config_field<modulation::WahConfig>("effects.modulation.wah");
  require_a_key_per_config_field<modulation::AutoWahConfig>("effects.modulation.autoWah");
  require_a_key_per_config_field<sonare::effects::filter::VowelFilterConfig>(
      "effects.filter.vowel");
  require_a_key_per_config_field<modulation::RingModulatorConfig>(
      "effects.modulation.ringModulator");
  require_a_key_per_config_field<sonare::effects::delay::StereoDelayConfig>("effects.delay.stereo");

  // The same comparison against a struct carrying one field the factory does not
  // read must fail. A local specimen rather than a real config: a control naming
  // a live defect stops being one the day it is fixed.
  struct PhaserConfigPlusOne {
    float rate_hz;
    float min_hz;
    float max_hz;
    int stages;
    float dry_wet;
    float feedback;
    modulation::PhaserMixMode mix_mode;
    float depth;
    float never_read;
  };
  CHECK(insert_param_names("effects.modulation.phaser").size() !=
        sonare::mastering::api::detail::field_count<PhaserConfigPlusOne>());
}
#endif

namespace {

const std::vector<std::string>& repair_stage_ids() {
  static const std::vector<std::string> ids = {
      "repair.declick",    "repair.declip",           "repair.decrackle",
      "repair.dehum",      "repair.denoiseClassical", "repair.dereverbClassical",
      "repair.trimSilence"};
  return ids;
}

// A noise burst long enough for every stage's analysis geometry at the bounds below.
std::vector<float> repair_probe_signal() {
  std::vector<float> samples(8192);
  unsigned state = 12345u;
  for (float& sample : samples) {
    state = state * 1664525u + 1013904223u;
    sample = 0.1f * (static_cast<float>(state >> 8) / 8388608.0f - 1.0f);
  }
  return samples;
}

// Whether the offline named path accepts @p key = @p value on stage @p id.
bool repair_accepts(const std::string& id, const std::string& key, double value) {
  static const std::vector<float> samples = repair_probe_signal();
  try {
    (void)sonare::mastering::api::apply_named_processor(
        id, samples.data(), samples.size(), 48000,
        std::vector<sonare::mastering::api::Param>{{key, value}});
    return true;
  } catch (const sonare::SonareException&) {
    return false;
  }
}

}  // namespace

TEST_CASE("every repair stage publishes declared, finite-ranged parameters",
          "[mastering][catalog]") {
  // The transform size is accepted on a set of powers of two, which publishes as choices rather
  // than as a range; the hop is bounded only by that size and publishes no maximum.
  const std::set<std::string> gapped = {"nFft", "hopLength"};
  std::vector<std::string> defects;
  size_t numeric = 0;
  for (const std::string& id : repair_stage_ids()) {
    const json::Array params = repair_param_info(id);
    REQUIRE_FALSE(params.empty());
    for (const std::string& defect : descriptor_defects(params))
      defects.push_back(id + " " + defect);
    for (const json::Value& parameter : params) {
      const std::string name = field(parameter, "name").as_string();
      CHECK(field(parameter, "id").is_null());
      CHECK_FALSE(field(parameter, "rtSafe").as_bool());
      if (field(parameter, "type").as_string() != "number") continue;
      ++numeric;
      if (gapped.count(name) != 0) continue;
      INFO(id << " " << name);
      CHECK(field(parameter, "min").is_number());
      CHECK(field(parameter, "max").is_number());
    }
  }
  CHECK(numeric >= 39);
  INFO(defects.size() << " defects, first: " << (defects.empty() ? "" : defects.front()));
  CHECK(defects.empty());
}

TEST_CASE("each repair bound is published and enforced by the stage", "[mastering][catalog]") {
  struct Bound {
    const char* id;
    const char* key;
    double max;
  };
  const std::vector<Bound> bounds = {
      {"repair.declick", "threshold", 10.0},
      {"repair.declick", "neighborRatio", 100.0},
      {"repair.declick", "maxClickSamples", 512.0},
      {"repair.declick", "lpcOrder", 2048.0},
      {"repair.declick", "residualRatio", 1000.0},
      {"repair.declip", "lpcOrder", 2048.0},
      {"repair.declip", "iterations", 8.0},
      {"repair.decrackle", "threshold", 1000.0},
      {"repair.decrackle", "levels", 24.0},
      {"repair.dehum", "fundamentalHz", 5000.0},
      {"repair.dehum", "q", 100.0},
      {"repair.dehum", "searchRangeHz", 100.0},
      {"repair.dehum", "frameSize", 16384.0},
      {"repair.dehum", "pllBandwidth", 1.0},
      {"repair.denoiseClassical", "reductionDb", 120.0},
      {"repair.dereverbClassical", "t60Sec", 10.0},
      {"repair.dereverbClassical", "lateDelayMs", 500.0},
      {"repair.trimSilence", "thresholdDb", 0.0},
      {"repair.trimSilence", "paddingSamples", 960000.0},
      {"repair.trimSilence", "gateLufs", 0.0},
      {"repair.trimSilence", "windowMs", 10000.0},
  };
  for (const Bound& bound : bounds) {
    INFO(bound.id << " " << bound.key);
    const json::Array params = repair_param_info(bound.id);
    const json::Value* parameter = find_param(params, bound.key);
    REQUIRE(parameter != nullptr);
    REQUIRE(field(*parameter, "max").is_number());
    CHECK(field(*parameter, "max").as_number() == Catch::Approx(bound.max));
    CHECK_FALSE(field(*parameter, "maxExclusive").as_bool());
    CHECK(repair_accepts(bound.id, bound.key, bound.max));
    CHECK_FALSE(repair_accepts(bound.id, bound.key, bound.max * 1.01 + 1.0));
  }
}

TEST_CASE("a repair sibling bound is one the stage enforces", "[mastering][catalog]") {
  size_t checked = 0;
  for (const std::string& id : repair_stage_ids()) {
    for (const json::Value& parameter : repair_param_info(id)) {
      const std::string key = field(parameter, "name").as_string();
      for (const json::Value& dependency : field(parameter, "dependsOn").as_array()) {
        const std::string sibling = field(dependency, "key").as_string();
        const std::string relation = field(dependency, "relation").as_string();
        const double factor = field(dependency, "factor").as_number();
        const json::Array params = repair_param_info(id);
        const json::Value* other = find_param(params, sibling);
        REQUIRE(other != nullptr);
        REQUIRE(field(*other, "default").is_number());
        const bool upper = relation == "lt" || relation == "le";
        const bool inclusive = relation == "le" || relation == "ge";
        const double bound = factor * field(*other, "default").as_number();
        INFO(id << " " << key << " " << relation << " " << factor << " x " << sibling);
        CHECK(repair_accepts(id, key, bound) == inclusive);
        CHECK_FALSE(repair_accepts(id, key, bound + (upper ? 1.0 : -1.0)));
        ++checked;
      }
    }
  }
  CHECK(checked >= 4);
}

TEST_CASE("the catalog marks which repair stages can run causally", "[mastering][catalog]") {
  const json::Value catalog = json::parse_strict(sonare::mastering::api::processor_catalog_json());
  std::set<std::string> causal;
  std::set<std::string> acausal;
  for (const json::Value& entry : catalog.as_array()) {
    REQUIRE(field(entry, "causal").is_bool());
    const std::string id = field(entry, "id").as_string();
    (field(entry, "causal").as_bool() ? causal : acausal).insert(id);
    if (id.rfind("repair.", 0) == 0) CHECK_FALSE(field(entry, "params").as_array().empty());
  }
  CHECK(acausal.count("repair.declick") == 1);
  CHECK(acausal.count("repair.declip") == 1);
  CHECK(acausal.count("repair.trimSilence") == 1);
  for (const char* id : {"repair.decrackle", "repair.dehum", "repair.denoiseClassical",
                         "repair.dereverbClassical", "dynamics.compressor"}) {
    CHECK(causal.count(id) == 1);
  }
}

namespace {

// The catalog rows of every id the processor catalog lists: the realtime inserts, then the
// offline repair stages.
std::vector<std::string> catalog_ids() {
  std::vector<std::string> ids;
  const json::Value catalog = json::parse_strict(sonare::mastering::api::processor_catalog_json());
  for (const json::Value& entry : catalog.as_array()) ids.push_back(field(entry, "id").as_string());
  return ids;
}

}  // namespace

TEST_CASE("a logarithmic parameter publishes a positive floor and a finite top",
          "[mastering][catalog]") {
  size_t logarithmic = 0;
  std::vector<std::string> defects;
  for (const std::string& id : catalog_ids()) {
    for (const json::Value& parameter : param_info(id)) {
      if (field(parameter, "scale").as_string() != "log") continue;
      ++logarithmic;
      const std::string label = id + "." + field(parameter, "name").as_string();
      const json::Value& ui_min = field(parameter, "uiMin");
      const json::Value& ui_max = field(parameter, "uiMax");
      const json::Value& max = field(parameter, "max");
      const json::Value& min = field(parameter, "min");
      const json::Value& low = ui_min.is_null() ? min : ui_min;
      const json::Value& high = ui_max.is_null() ? max : ui_max;
      if (!low.is_number() || !(low.as_number() > 0.0)) {
        defects.push_back(label + " has no positive lower end");
      } else if (!high.is_number()) {
        defects.push_back(label + " has no finite upper end");
      } else if (!(low.as_number() < high.as_number())) {
        defects.push_back(label + " has an empty display range");
      } else if (min.is_number() && low.as_number() < min.as_number()) {
        defects.push_back(label + " starts below its minimum");
      } else if (max.is_number() && high.as_number() > max.as_number()) {
        defects.push_back(label + " ends above its maximum");
      }
    }
  }
  CHECK(logarithmic > 800);
  INFO(defects.size() << " defects, first: " << (defects.empty() ? "" : defects.front()));
  CHECK(defects.empty());
}

TEST_CASE("the parameter info of any catalog id is the catalog's params", "[mastering][catalog]") {
  const json::Value catalog = json::parse_strict(sonare::mastering::api::processor_catalog_json());
  for (const json::Value& entry : catalog.as_array()) {
    const std::string id = field(entry, "id").as_string();
    INFO(id);
    CHECK(json::dump(field(entry, "params")) == json::dump(json::Value(param_info(id))));
  }
  for (const char* id : {"repair.declick", "repair.declip", "repair.trimSilence"}) {
    INFO(id);
    CHECK_FALSE(param_info(id).empty());
    CHECK(json::dump(json::Value(param_info(id))) ==
          json::dump(json::Value(repair_param_info(id))));
  }
  CHECK_THROWS_WITH(param_info("repair.noSuchStage"),
                    "unknown insert processor: repair.noSuchStage");
}

TEST_CASE("an equalizer band is bounded by the Nyquist frequency of the rate it is built for",
          "[mastering][catalog]") {
  for (const char* id : {"eq.parametric", "eq.minimumPhase", "eq.bandPass", "eq.shelving"}) {
    const std::string key = std::string(id) == "eq.bandPass"   ? "bandPassFrequencyHz"
                            : std::string(id) == "eq.shelving" ? "highFrequencyHz"
                                                               : "band0.frequencyHz";
    INFO(id << " " << key);
    CHECK(processes_at(id, key, 30000.0, 96000));
    CHECK_FALSE(processes_at(id, key, 50000.0, 96000));
    CHECK_FALSE(processes_at(id, key, 30000.0, 48000));
    CHECK(processes_at(id, key, 20000.0, 48000));
  }
}

TEST_CASE("the refusal of an equalizer band frequency names the ceiling", "[mastering][catalog]") {
  const std::vector<float> samples(1024, 0.1f);
  const auto message = [&](double frequency, int sample_rate) {
    try {
      (void)sonare::mastering::api::apply_named_processor(
          "eq.parametric", samples.data(), samples.size(), sample_rate,
          std::vector<sonare::mastering::api::Param>{{"band0.frequencyHz", frequency}});
    } catch (const sonare::SonareException& error) {
      return std::string(error.what());
    }
    return std::string();
  };
  CHECK(message(60000.0, 96000) == "band0.frequencyHz must be finite and in (0, 48000)");
  CHECK(message(30000.0, 48000) == "band0.frequencyHz must be finite and in (0, 24000)");
  CHECK(message(30000.0, 44100) == "band0.frequencyHz must be finite and in (0, 22050)");
}

namespace {

// Whether the offline path accepts every key in @p params on stage @p id together.
bool repair_accepts_all(const std::string& id,
                        const std::vector<sonare::mastering::api::Param>& params) {
  static const std::vector<float> samples = repair_probe_signal();
  try {
    (void)sonare::mastering::api::apply_named_processor(id, samples.data(), samples.size(), 48000,
                                                        params);
    return true;
  } catch (const sonare::SonareException&) {
    return false;
  }
}

}  // namespace

TEST_CASE("the classical repair sizes publish exactly what the stage accepts",
          "[mastering][catalog][.][slow]") {
  for (const char* id : {"repair.denoiseClassical", "repair.dereverbClassical"}) {
    for (const bool offline : {false, true}) {
      INFO(id << (offline ? " offline" : " insert"));
      const json::Array params = offline ? repair_param_info(id) : param_info(id);
      const json::Value* n_fft = find_param(params, "nFft");
      const json::Value* hop = find_param(params, "hopLength");
      REQUIRE(n_fft != nullptr);
      REQUIRE(hop != nullptr);

      // nFft: a closed set of powers of two, named by their decimal text, and no range.
      CHECK(field(*n_fft, "min").is_null());
      CHECK(field(*n_fft, "max").is_null());
      REQUIRE(field(*n_fft, "choices").is_array());
      const std::vector<double> sizes = choice_values(*n_fft);
      REQUIRE(sizes.size() >= 2);
      for (size_t index = 0; index < sizes.size(); ++index) {
        const long long size = std::llround(sizes[index]);
        CHECK((size & (size - 1)) == 0);
        CHECK(choice_names(*n_fft)[index] == std::to_string(size));
      }
      CHECK(std::is_sorted(sizes.begin(), sizes.end()));
      CHECK(sizes.back() == 524288.0);
      // The hop dependency is released: the list starts below the default hop's own floor.
      CHECK(sizes.front() < 2.0 * field(*hop, "default").as_number());

      // hopLength: not restricted to powers of two, and bounded above by nFft / 2 alone.
      CHECK(field(*hop, "choices").is_null());
      CHECK(field(*hop, "min").as_number() == 1.0);
      CHECK(field(*hop, "max").is_null());
      const double n_fft_default = field(*n_fft, "default").as_number();
      if (!offline) {
        // Each listed size builds at the smallest hop, and the neighbours of the list do not.
        for (const double size : {sizes[0], sizes[1], sizes[3], 16384.0}) {
          CHECK(repair_accepts_all(id, {{"nFft", size}, {"hopLength", 1.0}}));
        }
        CHECK_FALSE(repair_accepts_all(id, {{"nFft", 2.0 * sizes.back()}, {"hopLength", 1.0}}));
        CHECK_FALSE(repair_accepts_all(id, {{"nFft", sizes.front() / 2.0}, {"hopLength", 1.0}}));
        for (const double size : {sizes[1], sizes[3]}) {
          CHECK_FALSE(repair_accepts_all(id, {{"nFft", size + 1.0}, {"hopLength", 1.0}}));
          CHECK_FALSE(repair_accepts_all(id, {{"nFft", size * 1.5}, {"hopLength", 1.0}}));
        }
        for (const double length : {1.0, 3.0, 100.0, 255.0, 257.0, 300.0, 511.0, 512.0}) {
          INFO("hop " << length);
          CHECK(repair_accepts(id, "hopLength", length));
        }
        CHECK_FALSE(repair_accepts(id, "hopLength", n_fft_default / 2.0 + 1.0));
      }
      REQUIRE(field(*hop, "dependsOn").as_array().size() == 1);
      const json::Value& dependency = field(*hop, "dependsOn").as_array()[0];
      CHECK(field(dependency, "key").as_string() == "nFft");
      CHECK(field(dependency, "relation").as_string() == "le");
      CHECK(field(dependency, "factor").as_number() == 0.5);
    }
  }
}

TEST_CASE("a bound that only restates a dependency at the sibling's default is not published",
          "[mastering][catalog]") {
  size_t dependent_rows = 0;
  std::vector<std::string> defects;
  for (const std::string& id : catalog_ids()) {
    const json::Array params = param_info(id);
    for (const json::Value& parameter : params) {
      for (const json::Value& dependency : field(parameter, "dependsOn").as_array()) {
        const json::Value* sibling = find_param(params, field(dependency, "key").as_string());
        if (sibling == nullptr || !field(*sibling, "default").is_number()) continue;
        ++dependent_rows;
        const std::string relation = field(dependency, "relation").as_string();
        const bool upper = relation == "le" || relation == "lt";
        const double implied =
            field(dependency, "factor").as_number() * field(*sibling, "default").as_number();
        const json::Value& bound = field(parameter, upper ? "max" : "min");
        if (bound.is_number() && std::fabs(bound.as_number() - implied) < 1.0e-6) {
          defects.push_back(id + "." + field(parameter, "name").as_string() + " publishes " +
                            (upper ? "max " : "min ") + std::to_string(bound.as_number()) +
                            ", the dependency on " + field(dependency, "key").as_string() +
                            " at its default");
        }
      }
    }
  }
  CHECK(dependent_rows > 40);
  INFO(defects.size() << " defects, first: " << (defects.empty() ? "" : defects.front()));
  CHECK(defects.empty());
}

namespace {

using Settings = std::vector<std::pair<std::string, double>>;

// make_insert's verdict for the probe configuration of @p key = @p value with @p held beside it.
bool builds_held(const std::string& name, const std::string& key, double value,
                 const Settings& held) {
  json::Object params;
  for (const auto& param : insert_probe_params(name, key, 0.0)) {
    params[param.key] = json::Value(param.value);
  }
  for (const auto& [held_key, held_value] : held) params[held_key] = json::Value(held_value);
  params[key] = json::Value(value);
  try {
    return make_insert(name, json::dump(json::Value(std::move(params)))) != nullptr;
  } catch (...) {
    return false;
  }
}

// What @p key accepts with @p held beside it: its accepted choices, or the interval a decade scan
// brackets and bisection narrows. Two equal vectors are the same accepted range.
std::vector<double> accepted_range(const std::string& name, const json::Value& key_info,
                                   const Settings& held) {
  const std::string key = field(key_info, "name").as_string();
  std::vector<double> range;
  if (!field(key_info, "choices").is_null()) {
    for (const double value : choice_values(key_info)) {
      if (builds_held(name, key, value, held)) range.push_back(value);
    }
    return range;
  }
  std::vector<double> points;
  for (const double magnitude : {1.0e6, 1.0e5, 1.0e4, 1.0e3, 100.0, 10.0, 1.0, 0.1, 0.01, 1.0e-3}) {
    points.push_back(-magnitude);
  }
  points.push_back(0.0);
  for (const double magnitude : {1.0e-3, 0.01, 0.1, 1.0, 10.0, 100.0, 1.0e3, 1.0e4, 1.0e5, 1.0e6}) {
    points.push_back(magnitude);
  }
  if (field(key_info, "default").is_number()) {
    points.push_back(field(key_info, "default").as_number());
    std::sort(points.begin(), points.end());
  }
  const auto accepts = [&](double value) { return builds_held(name, key, value, held); };
  size_t lowest = 0;
  while (lowest < points.size() && !accepts(points[lowest])) ++lowest;
  if (lowest == points.size()) return {};
  size_t highest = points.size() - 1;
  while (highest > lowest && !accepts(points[highest])) --highest;
  const auto edge = [&](double rejected, double accepted) {
    for (int step = 0; step < 30; ++step) {
      const double middle = 0.5 * (rejected + accepted);
      (accepts(middle) ? accepted : rejected) = middle;
    }
    return accepted;
  };
  range.push_back(lowest > 0 ? edge(points[lowest - 1], points[lowest]) : -INFINITY);
  range.push_back(highest + 1 < points.size() ? edge(points[highest + 1], points[highest])
                                              : INFINITY);
  return range;
}

bool same_range(const std::vector<double>& a, const std::vector<double>& b) {
  if (a.size() != b.size()) return false;
  for (size_t index = 0; index < a.size(); ++index) {
    if (a[index] == b[index]) continue;
    if (!std::isfinite(a[index]) || !std::isfinite(b[index])) return false;
    if (std::fabs(a[index] - b[index]) > 1.0e-3 * std::max(1.0e-3, std::fabs(a[index]))) {
      return false;
    }
  }
  return true;
}

// Values of @p sibling away from its default that the insert still builds with.
std::vector<double> legal_sibling_values(const std::string& name, const json::Value& sibling,
                                         const Settings& held) {
  const std::string key = field(sibling, "name").as_string();
  std::vector<double> candidates;
  const json::Value& fallback = field(sibling, "default");
  if (!field(sibling, "choices").is_null()) {
    candidates = choice_values(sibling);
  } else if (field(sibling, "type").as_string() == "boolean") {
    candidates = {fallback.is_bool() && fallback.as_bool() ? 0.0 : 1.0};
  } else if (fallback.is_number() && fallback.as_number() != 0.0) {
    const double base = fallback.as_number();
    candidates = {0.5 * base, 2.0 * base, 0.25 * base, 4.0 * base, base + 1.0, base - 1.0};
  } else {
    candidates = {0.5, 1.0, 2.0, 10.0, -1.0};
  }
  std::vector<double> legal;
  for (const double value : candidates) {
    if (fallback.is_number() && value == fallback.as_number()) continue;
    if (builds_held(name, key, value, held)) legal.push_back(value);
  }
  return legal;
}

// An omitted spacing shrinks to fit the room, so the pair couples the plan view only once a
// caller gives one.
const Settings& given_receiver_spacing() {
  static const Settings geometry = {
      {"receiverSpacingM", static_cast<double>(sonare::acoustic::kDefaultReceiverSpacingM)}};
  return geometry;
}

// Tight room geometry with a given spacing: the receiver pair meets the length wall first, which
// the default geometry never shows.
const Settings& tight_room_geometry() {
  static const Settings geometry = {
      {"sourceX", 3.0},
      {"sourceY", 0.5},
      {"listenerX", 6.0},
      {"listenerY", 4.0},
      {"receiverSpacingM", static_cast<double>(sonare::acoustic::kDefaultReceiverSpacingM)}};
  return geometry;
}

// The declared couplings of @p names (all inserts when empty) whose sibling moves nothing, limited
// to the keys in @p only when it is not empty. Returns the pair count through @p pairs.
std::vector<std::string> vacuous_couplings(const std::vector<std::string>& names,
                                           const std::set<std::string>& only, size_t* pairs) {
  std::vector<std::string> vacuous;
  for (const std::string& name : names.empty() ? insert_factory_names() : names) {
    const json::Array params = param_info(name);
    std::vector<Settings> geometries = {{}};
    if (find_param(params, "receiverSpacingM") != nullptr) {
      geometries.push_back(given_receiver_spacing());
      geometries.push_back(tight_room_geometry());
    }
    for (const json::Value& parameter : params) {
      if (!only.empty() && only.count(field(parameter, "name").as_string()) == 0) continue;
      if (field(parameter, "coupledWith").as_array().empty()) continue;
      std::vector<std::vector<double>> alone;
      for (const Settings& held : geometries)
        alone.push_back(accepted_range(name, parameter, held));
      for (const json::Value& sibling_name : field(parameter, "coupledWith").as_array()) {
        const json::Value* sibling = find_param(params, sibling_name.as_string());
        REQUIRE(sibling != nullptr);
        ++*pairs;
        bool moved = false;
        for (size_t index = 0; index < geometries.size() && !moved; ++index) {
          for (const double value : legal_sibling_values(name, *sibling, geometries[index])) {
            Settings moved_to = geometries[index];
            moved_to.emplace_back(sibling_name.as_string(), value);
            moved = !same_range(alone[index], accepted_range(name, parameter, moved_to));
            if (moved) break;
          }
        }
        if (!moved) {
          vacuous.push_back(name + "." + field(parameter, "name").as_string() + " <- " +
                            sibling_name.as_string());
        }
      }
    }
  }
  return vacuous;
}

}  // namespace

#ifdef SONARE_WITH_FX
TEST_CASE("a room's air pair and receiver spacing declare couplings that move their range",
          "[mastering][catalog]") {
  size_t pairs = 0;
  const std::vector<std::string> vacuous =
      vacuous_couplings({"effects.reverb.room"}, {"receiverSpacingM", "airTemperatureC"}, &pairs);
  CHECK(pairs >= 7);
  INFO(vacuous.size() << " declarations move nothing, first: "
                      << (vacuous.empty() ? "" : vacuous.front()));
  CHECK(vacuous.empty());
}
#endif

TEST_CASE("every declared coupling moves the key's accepted range",
          "[mastering][catalog][.][slow]") {
  size_t pairs = 0;
  const std::vector<std::string> vacuous = vacuous_couplings({}, {}, &pairs);
  CHECK(pairs > 20);
  INFO(vacuous.size() << " declarations move nothing, first: "
                      << (vacuous.empty() ? "" : vacuous.front()));
  CHECK(vacuous.empty());
}

#ifdef SONARE_WITH_FX
TEST_CASE("a receiver spacing past the default geometry's limit builds in a larger room",
          "[mastering][catalog]") {
  for (const std::string name : {"effects.reverb.room", "effects.acoustic.roomMorph"}) {
    const std::vector<std::string> names = insert_factory_names();
    if (std::find(names.begin(), names.end(), name) == names.end()) continue;
    INFO(name);
    const json::Array params = param_info(name);
    const json::Value* spacing = find_param(params, "receiverSpacingM");
    REQUIRE(spacing != nullptr);
    std::set<std::string> coupled;
    for (const json::Value& sibling : field(*spacing, "coupledWith").as_array()) {
      coupled.insert(sibling.as_string());
    }
    for (const char* key : {"lengthM", "widthM", "listenerX", "listenerY", "sourceX", "sourceY"}) {
      CHECK(coupled.count(key) == 1);
    }
    const Settings room = {
        {"lengthM", 20.0}, {"widthM", 15.0}, {"listenerX", 10.0}, {"listenerY", 9.0}};
    for (const double spacing_m : {3.0, 4.0}) {
      INFO("receiverSpacingM " << spacing_m);
      CHECK(builds_held(name, "receiverSpacingM", spacing_m, room));
      try {
        const std::string text =
            json::dump(json::Value(json::Object{{"receiverSpacingM", json::Value(spacing_m)}}));
        make_insert(name, text);
        FAIL("the default geometry accepted the spacing");
      } catch (const sonare::SonareParameterRefusal& error) {
        const std::vector<std::string>& subjects = error.subjects();
        CHECK(std::find(subjects.begin(), subjects.end(), "receiverSpacingM") != subjects.end());
      }
    }
  }
}
#endif

TEST_CASE("only a coupled number publishes its own domain, and its range sits inside it",
          "[mastering][catalog]") {
  size_t domains = 0;
  for (const std::string& name : insert_factory_names()) {
    for (const json::Value& parameter : param_info(name)) {
      const std::string key = name + "." + field(parameter, "name").as_string();
      INFO(key);
      const bool coupled_number = !field(parameter, "coupledWith").as_array().empty() &&
                                  field(parameter, "type").as_string() == "number" &&
                                  field(parameter, "choices").is_null();
      for (const char* bound : {"domainMin", "domainMax"}) {
        const std::string flag = std::string(bound) + "Exclusive";
        CHECK(parameter.contains(bound) == coupled_number);
        CHECK(parameter.contains(flag) == coupled_number);
        // An unbounded side is null with its flag false, as `min` / `max` spell it.
        if (coupled_number && field(parameter, bound).is_null()) {
          CHECK_FALSE(field(parameter, flag.c_str()).as_bool());
        }
      }
      if (!coupled_number) continue;
      ++domains;
      if (!field(parameter, "domainMin").is_null()) {
        const double low = field(parameter, "domainMin").as_number();
        // A domain measured under a sibling's choice belongs to a key unbounded at the defaults.
        if (field(parameter, "min").is_null()) {
          CHECK(field(parameter, "max").is_null());
        } else {
          CHECK(low <= field(parameter, "min").as_number());
        }
      }
      if (!field(parameter, "domainMax").is_null()) {
        const double high = field(parameter, "domainMax").as_number();
        if (!field(parameter, "max").is_null()) CHECK(field(parameter, "max").as_number() <= high);
      }
    }
  }
  CHECK(domains > 0);
}

#ifdef SONARE_WITH_FX
TEST_CASE("a receiver spacing's own domain is the library's limit, not the default room's",
          "[mastering][catalog]") {
  for (const std::string name : {"effects.reverb.room", "effects.acoustic.roomMorph"}) {
    const std::vector<std::string> names = insert_factory_names();
    if (std::find(names.begin(), names.end(), name) == names.end()) continue;
    INFO(name);
    const json::Array params = param_info(name);
    const json::Value* spacing = find_param(params, "receiverSpacingM");
    REQUIRE(spacing != nullptr);
    CHECK(field(*spacing, "domainMin").as_number() == 0.0);
    CHECK(field(*spacing, "domainMinExclusive").as_bool());
    CHECK(field(*spacing, "domainMax").as_number() ==
          static_cast<double>(sonare::acoustic::kMaxReceiverSpacingM));
    CHECK_FALSE(field(*spacing, "domainMaxExclusive").as_bool());
    CHECK(field(*spacing, "max").as_number() < field(*spacing, "domainMax").as_number());
  }
}
#endif

TEST_CASE("an enum parameter's name resolves to the number the flat lists carry",
          "[mastering][catalog]") {
  using sonare::mastering::api::mastering_enum_value;
  // The chain schema's keys and the processor's own keys name the same values.
  CHECK(mastering_enum_value("", "repair.denoise.noiseEstimator", "quantile") == 0.0);
  CHECK(mastering_enum_value("", "repair.denoise.noiseEstimator", "mcra") == 1.0);
  CHECK(mastering_enum_value("", "repair.denoise.noiseEstimator", "imcra") == 2.0);
  CHECK(mastering_enum_value("", "repair.denoise.noiseEstimator", "spp") == 3.0);
  CHECK(mastering_enum_value("repair.denoiseClassical", "noiseEstimator", "spp") == 3.0);
  CHECK(mastering_enum_value("repair.trimSilence", "mode", "lufsGated") == 1.0);
  CHECK(mastering_enum_value("", "repair.decrackle.mode", "waveletShrinkage") == 1.0);
  CHECK(mastering_enum_value("", "repair.dehum.mode", "notch") ==
        static_cast<double>(sonare::mastering::repair::DehumMode::Notch));

  // The compressor and multiband chain keys, at every band index.
  CHECK(mastering_enum_value("", "dynamics.compressor.detector", "logRms") == 2.0);
  CHECK(mastering_enum_value("", "dynamics.multibandComp.crossover.slope", "lr8") == 2.0);
  CHECK(mastering_enum_value("", "dynamics.multibandComp.crossover.mode", "bessel") == 2.0);
  for (const int band : {0, 2, 9, 63}) {
    CAPTURE(band);
    const std::string index = std::to_string(band);
    CHECK(mastering_enum_value("", "dynamics.multibandComp.bands." + index + ".detector",
                               "logRms") == 2.0);
  }
  // A retired spelling is refused as any other unknown key.
  for (const std::string retired : {"dynamics.multibandComp.slope", "dynamics.multibandComp.mode",
                                    "dynamics.multibandComp.band3.detector"}) {
    INFO(retired);
    CHECK_THROWS_WITH(mastering_enum_value("", retired, "lr2"),
                      "unknown key " + retired + " (expected " +
                          sonare::mastering::api::chain_expected_keys() + ")");
  }
  CHECK_FALSE(mastering_enum_value("", "dynamics.multibandComp.cutoff0Hz", "x").has_value());
  CHECK_FALSE(mastering_enum_value("", "dynamics.compressor.ratio", "x").has_value());
  std::string band_message;
  try {
    (void)mastering_enum_value("", "dynamics.multibandComp.bands.12.detector", "loud");
  } catch (const sonare::SonareException& error) {
    CHECK(error.code() == sonare::ErrorCode::InvalidParameter);
    band_message = error.what();
  }
  CHECK(band_message.find("dynamics.multibandComp.bands.12.detector") != std::string::npos);
  CHECK(band_message.find("logRms") != std::string::npos);

  // Every published choice resolves back to its value.
  const json::Array denoise = param_info("repair.denoiseClassical");
  for (const char* key : {"mode", "noiseEstimator"}) {
    const json::Value* parameter = find_param(denoise, key);
    REQUIRE(parameter != nullptr);
    const std::vector<double> values = choice_values(*parameter);
    const std::vector<std::string> names = choice_names(*parameter);
    REQUIRE_FALSE(values.empty());
    for (size_t index = 0; index < names.size(); ++index) {
      CHECK(mastering_enum_value("repair.denoiseClassical", key, names[index]) == values[index]);
    }
  }

  // A key that is not an enum has no value for any name; the caller owns that refusal.
  CHECK_FALSE(mastering_enum_value("", "repair.denoise.nFft", "1024").has_value());
  CHECK_FALSE(mastering_enum_value("dynamics.compressor", "ratio", "high").has_value());
  CHECK_FALSE(mastering_enum_value("", "loudness.targetLufs", "x").has_value());
  CHECK_FALSE(mastering_enum_value("no.such.processor", "mode", "x").has_value());

  std::string message;
  try {
    (void)mastering_enum_value("", "repair.denoise.noiseEstimator", "nope");
  } catch (const sonare::SonareException& error) {
    CHECK(error.code() == sonare::ErrorCode::InvalidParameter);
    message = error.what();
  }
  CHECK(message == "repair.denoise.noiseEstimator must be one of quantile, mcra, imcra, spp");

  int is_enum = -1;
  double value = -1.0;
  CHECK(sonare_mastering_enum_value(nullptr, "repair.denoise.noiseEstimator", "mcra", &is_enum,
                                    &value) == SONARE_OK);
  CHECK(is_enum == 1);
  CHECK(value == 1.0);
  CHECK(sonare_mastering_enum_value("", "loudness.targetLufs", "x", &is_enum, &value) == SONARE_OK);
  CHECK(is_enum == 0);
  CHECK(value == 0.0);
  CHECK(sonare_mastering_enum_value("", "repair.denoise.noiseEstimator", "nope", &is_enum,
                                    &value) == SONARE_ERROR_INVALID_PARAMETER);
  CHECK(is_enum == 0);
  CHECK(sonare_mastering_enum_value(nullptr, nullptr, "mcra", &is_enum, &value) ==
        SONARE_ERROR_INVALID_PARAMETER);
}

TEST_CASE("mastering enum query records the scalar key argument",
          "[mastering][parameter-subjects]") {
  int is_enum = -1;
  double value = -1.0;
  constexpr auto key = "dynamics.multibandComp.lowThresholdDb";
  REQUIRE(sonare_mastering_enum_value(nullptr, key, "nope", &is_enum, &value) ==
          SONARE_ERROR_INVALID_PARAMETER);
  REQUIRE(sonare_last_refusal_subject_count() == 1);
  CHECK(std::string(sonare_last_refusal_subject(0)) == "key");
  CHECK(std::string(sonare_last_error_message()) ==
        sonare::util::json::schema::unknown_key_expected(
            key, sonare::mastering::api::chain_expected_keys()));
  CHECK(is_enum == 0);
  CHECK(value == 0.0);
  REQUIRE(sonare_mastering_enum_value(nullptr, "repair.denoise.noiseEstimator", "nope", &is_enum,
                                      &value) == SONARE_ERROR_INVALID_PARAMETER);
  REQUIRE(sonare_last_refusal_subject_count() == 1);
  CHECK(std::string(sonare_last_refusal_subject(0)) == "name");
  CHECK(std::string(sonare_last_error_message()) ==
        "name must be one of quantile, mcra, imcra, spp");
}

TEST_CASE("named mastering pair and stereo refusals identify the parameter bag",
          "[mastering][parameter-subjects]") {
  constexpr auto rate = sonare::mastering::api::kInsertProbeSampleRate;
  constexpr auto length = sonare::mastering::api::kInsertProbeBlockSize;
  const std::vector<float> samples(length, 0.0f);
  const float* audio = samples.data();
  const SonareMasteringParam params[] = {{"undeclared", 0.0}};
  SonareMasteringResult mono{};
  SonareMasteringStereoResult stereo{};
  char* json = nullptr;
  SonareError rc = SONARE_OK;
  SECTION("mono pair processing") {
    rc = sonare_mastering_apply_pair_processor("match.abCrossfade", audio, length, audio, length,
                                               rate, rate, params, 1, &mono);
  }
  SECTION("stereo pair processing") {
    rc = sonare_mastering_apply_pair_processor_stereo("match.abCrossfade", audio, audio, length,
                                                      audio, audio, length, rate, rate, params, 1,
                                                      &stereo);
  }
  SECTION("mono pair analysis") {
    rc = sonare_mastering_analyze_pair("match.estimateReferenceDelaySamples", audio, length, audio,
                                       length, rate, rate, params, 1, &json);
  }
  SECTION("stereo pair analysis") {
    rc = sonare_mastering_analyze_pair_stereo("match.estimateReferenceDelaySamples", audio, audio,
                                              length, audio, audio, length, rate, rate, params, 1,
                                              &json);
  }
  SECTION("stereo analysis") {
    rc = sonare_mastering_analyze_stereo("stereo.monoCompatCheckLogBands", audio, audio, length,
                                         rate, params, 1, &json);
  }
  REQUIRE(rc == SONARE_ERROR_INVALID_PARAMETER);
  REQUIRE(sonare_last_refusal_subject_count() == 1);
  CHECK(std::string(sonare_last_refusal_subject(0)) == "params.undeclared");
  CHECK(std::string(sonare_last_error_message()).find("unknown key params.undeclared (expected ") ==
        0);
  CHECK(mono.samples == nullptr);
  CHECK(stereo.left == nullptr);
  CHECK(stereo.right == nullptr);
  CHECK(json == nullptr);
}

TEST_CASE(
    "an insert built for a known rate takes that rate's Nyquist frequency as its band ceiling",
    "[mastering][catalog]") {
  const std::string wide = R"({"band0.frequencyHz":30000,"band0.gainDb":3})";
  // Rate-less, the band is checked against the 48 kHz probe rate as it is set.
  CHECK_THROWS_AS(make_insert("eq.parametric", wide), sonare::SonareException);
  const auto limits = sonare::resource::kDefaultProjectImportResourceLimits;
  auto insert = make_insert("eq.parametric", wide, nullptr, limits, 96000.0);
  REQUIRE(insert != nullptr);
  CHECK_NOTHROW(insert->prepare(96000.0, sonare::mastering::api::kInsertProbeBlockSize));
  // Prepared later at a lower rate, a band that no longer fits is lowered to that rate's ceiling.
  CHECK_NOTHROW(insert->prepare(48000.0, sonare::mastering::api::kInsertProbeBlockSize));
  // The same band is refused by a build for a rate that cannot carry it.
  CHECK_THROWS_AS(make_insert("eq.parametric", wide, nullptr, limits, 48000.0),
                  sonare::SonareException);
}

TEST_CASE("sharing a probe verdict across indexed keys matches measuring every key",
          "[mastering][catalog][.][slow]") {
  // The catalog builds once per index-free key shape and value; every insert, at the rate-less
  // probe and at two host rates, must read exactly as the key-by-key measurement does.
  for (const std::string& name : insert_factory_names()) {
    INFO(name);
    CHECK(insert_param_info_json(name) == insert_param_info_json_measured_per_key(name, 0.0));
    for (const double sample_rate : {44100.0, 96000.0}) {
      INFO(sample_rate);
      CHECK(insert_param_info_json_at_rate(name, sample_rate) ==
            insert_param_info_json_measured_per_key(name, sample_rate));
    }
  }
}

namespace {

using sonare::mastering::api::Param;

// The set a form of a catalog entry reads: its offlineParams for the offline form when it has
// them, otherwise its params.
const json::Array& declared_set(const json::Value& entry, bool offline) {
  const json::Value* separate = entry.find("offlineParams");
  return offline && separate != nullptr ? separate->as_array() : field(entry, "params").as_array();
}

// One value of @p parameter the declaration admits: its default, else a value between its bounds.
std::optional<double> admitted_value(const json::Value& parameter) {
  const json::Value& fallback = field(parameter, "default");
  if (fallback.is_number()) return fallback.as_number();
  if (fallback.is_bool()) return fallback.as_bool() ? 1.0 : 0.0;
  const json::Value& min = field(parameter, "min");
  const json::Value& max = field(parameter, "max");
  if (min.is_number() && max.is_number()) return 0.5 * (min.as_number() + max.as_number());
  return std::nullopt;
}

// A value outside every choice @p parameter declares.
double undeclared_choice(const json::Value& parameter) {
  const std::vector<double> values = choice_values(parameter);
  return *std::max_element(values.begin(), values.end()) + 1.0;
}

// Why the named form of @p id refuses @p key at @p value, or nothing when it takes it: the
// offline form through the stereo entry on a short buffer, so a mid/side choice has its two
// channels, the realtime form through the insert factory.
std::optional<std::string> form_refusal(const std::string& id, bool offline, const std::string& key,
                                        double value) {
  const std::vector<Param> params = insert_probe_params(id, key, value);
  try {
    if (!offline) {
      if (sonare::mastering::api::make_insert_from_params(id, params) == nullptr) {
        return std::string("no insert built");
      }
      return std::nullopt;
    }
    const std::vector<float> buffer(1024, 0.1f);
    (void)sonare::mastering::api::apply_named_processor_stereo(id, buffer.data(), buffer.data(),
                                                               buffer.size(), 48000, params);
    return std::nullopt;
  } catch (const sonare::SonareException& error) {
    return std::string(error.what());
  }
}

std::set<std::string> registry_forms(const std::string& id) {
  std::set<std::string> forms;
  const auto inserts = insert_factory_names();
  const auto offline = sonare::mastering::api::processor_names();
  const auto pairs = sonare::mastering::api::pair_processor_names();
  if (std::find(inserts.begin(), inserts.end(), id) != inserts.end()) forms.insert("realtime");
  if (std::find(offline.begin(), offline.end(), id) != offline.end() ||
      std::find(pairs.begin(), pairs.end(), id) != pairs.end()) {
    forms.insert("offline");
  }
  return forms;
}

// A parameter list as its declarations, leaving out what only an insert form carries.
std::set<std::string> declaration_surface(const json::Array& params) {
  std::set<std::string> surface;
  for (json::Value parameter : params) {
    parameter.as_object().erase("id");
    parameter.as_object().erase("rtSafe");
    json::Value& choices = parameter.as_object().at("choices");
    if (choices.is_array()) {
      for (json::Value& choice : choices.as_array()) choice.as_object().erase("excludes");
    }
    surface.insert(json::dump(parameter));
  }
  return surface;
}

}  // namespace

TEST_CASE("a catalog entry's forms are the registries that run it", "[mastering][catalog]") {
  const json::Value catalog = json::parse_strict(sonare::mastering::api::processor_catalog_json());
  for (const json::Value& entry : catalog.as_array()) {
    const std::string id = field(entry, "id").as_string();
    INFO(id);
    std::vector<std::string> forms;
    for (const json::Value& form : field(entry, "forms").as_array()) {
      forms.push_back(form.as_string());
    }
    const std::set<std::string> expected = registry_forms(id);
    CHECK(std::set<std::string>(forms.begin(), forms.end()) == expected);
    CHECK(forms.size() == expected.size());
    CHECK(std::is_sorted(forms.begin(), forms.end(), std::greater<>()));
    CHECK((field(entry, "realtimeInsertable").as_bool() == (expected.count("realtime") == 1)));
  }
}

TEST_CASE("offlineParams appear exactly where the offline form declares another set",
          "[mastering][catalog]") {
  const json::Value catalog = json::parse_strict(sonare::mastering::api::processor_catalog_json());
  std::set<std::string> carrying;
  for (const json::Value& entry : catalog.as_array()) {
    const std::string id = field(entry, "id").as_string();
    INFO(id);
    const bool dual = registry_forms(id).size() == 2;
    const json::Array offline = offline_param_info(id);
    const bool separate = dual && !offline.empty() &&
                          declaration_surface(offline) != declaration_surface(param_info(id));
    const json::Value* listed = entry.find("offlineParams");
    REQUIRE((listed != nullptr) == separate);
    if (listed == nullptr) continue;
    carrying.insert(id);
    CHECK(json::dump(*listed) == json::dump(json::Value(offline)));
  }
  CHECK(carrying == std::set<std::string>{"repair.decrackle", "repair.denoiseClassical",
                                          "repair.dereverbClassical", "saturation.ampSim"});
}

TEST_CASE("each form of a dual-form processor takes the set the catalog declares for it",
          "[mastering][catalog][.][slow]") {
  const json::Value catalog = json::parse_strict(sonare::mastering::api::processor_catalog_json());
  std::size_t dual_forms = 0;
  std::size_t checked = 0;
  std::vector<std::string> defects;
  for (const json::Value& entry : catalog.as_array()) {
    const std::string id = field(entry, "id").as_string();
    if (field(entry, "forms").size() != 2) continue;
    ++dual_forms;
    const bool separate = entry.find("offlineParams") != nullptr;
    // One declaration describes both forms unless the entry carries a second; then each form
    // answers to its own.
    for (const bool offline : separate ? std::vector<bool>{false, true} : std::vector<bool>{true}) {
      const char* form = offline ? "offline" : "realtime";
      for (const json::Value& parameter : declared_set(entry, offline)) {
        const std::string key = field(parameter, "name").as_string();
        const std::string label = id + "." + key + " (" + form + ")";
        if (field(parameter, "type").as_string() == "enum") {
          for (const double value : choice_values(parameter)) {
            ++checked;
            if (const auto refusal = form_refusal(id, offline, key, value)) {
              defects.push_back(label + " refuses declared choice " + std::to_string(value) + ": " +
                                *refusal);
            }
          }
          if (!form_refusal(id, offline, key, undeclared_choice(parameter))) {
            defects.push_back(label + " takes an undeclared choice");
          }
          continue;
        }
        const std::optional<double> value = admitted_value(parameter);
        if (!value) continue;
        ++checked;
        if (const auto refusal = form_refusal(id, offline, key, *value)) {
          defects.push_back(label + " refuses " + std::to_string(*value) + ": " + *refusal);
        }
      }
    }
  }
  CHECK(dual_forms > 50);
  CHECK(checked > 1000);
  INFO(defects.size() << " defects, first: " << (defects.empty() ? "" : defects.front()));
  CHECK(defects.empty());
}

TEST_CASE("a chain stage takes the choices of the form it names", "[mastering][catalog]") {
  using sonare::mastering::api::mastering_enum_value;
  const json::Value catalog = json::parse_strict(sonare::mastering::api::processor_catalog_json());
  const json::Value chain = json::parse_strict(sonare::mastering::api::chain_catalog_json());
  std::size_t checked = 0;
  for (const char* section : {"stages", "lists"}) {
    for (const json::Value& stage : field(chain, section).as_array()) {
      const json::Value& processor = field(stage, "processor");
      const json::Value& form = field(stage, "form");
      // The form mirrors the processor: named exactly when there is one.
      REQUIRE(form.is_null() == processor.is_null());
      if (processor.is_null()) continue;
      REQUIRE(form.as_string() == "offline");
      const json::Value* entry = nullptr;
      for (const json::Value& candidate : catalog.as_array()) {
        if (field(candidate, "id").as_string() == processor.as_string()) entry = &candidate;
      }
      REQUIRE(entry != nullptr);
      const std::string prefix = std::string(section) == "stages"
                                     ? field(stage, "prefix").as_string() + "."
                                     : field(stage, "key").as_string() + ".0.";
      for (const json::Value& parameter : declared_set(*entry, true)) {
        if (field(parameter, "type").as_string() != "enum") continue;
        const std::string name = field(parameter, "name").as_string();
        // The chain document spells the multiband crossover's own leaves under `crossover.`.
        const bool crossover_leaf = processor.as_string() == "multiband.compressor" &&
                                    std::string(section) == "stages" &&
                                    (name == "slope" || name == "mode");
        const std::string key = prefix + (crossover_leaf ? "crossover." : "") + name;
        const std::vector<std::string> names = choice_names(parameter);
        const std::vector<double> values = choice_values(parameter);
        for (std::size_t index = 0; index < names.size(); ++index) {
          INFO(key << " = " << names[index]);
          CHECK(mastering_enum_value("", key, names[index]) ==
                std::optional<double>(values[index]));
          ++checked;
        }
      }
    }
  }
  CHECK(checked >= 4);
}

namespace {

// Keys whose accepted set no descriptor field can state: the reason, and when the entry leaves.
struct DescriptorExemption {
  const char* insert;
  const char* key;
  const char* reason;
};

constexpr DescriptorExemption kDescriptorExemptions[] = {
    {"dynamics.limiter", "ratio",
     "0 marks the brick-wall mode, so the accepted set is {0} and [1, inf); leaves when the "
     "brick-wall mode stops being spelled as a ratio"},
    {"effects.gsEfx", "typeMsb",
     "only the byte pairs naming a supported type build, which no per-key field states; leaves "
     "when the type is one selector key"},
    {"effects.gsEfx", "typeLsb",
     "only the byte pairs naming a supported type build, which no per-key field states; leaves "
     "when the type is one selector key"},
};

bool exempt_from_descriptor_sweep(const std::string& name, const std::string& key) {
  for (const DescriptorExemption& entry : kDescriptorExemptions) {
    if (name == entry.insert && key == entry.key) return true;
  }
  return false;
}

// Why the insert refuses to be built from exactly @p body, or nothing when it builds.
std::optional<std::string> build_refusal(const std::string& name, const json::Object& body) {
  try {
    if (make_insert(name, json::dump(json::Value(body))) == nullptr) {
      return std::string("no insert built");
    }
    return std::nullopt;
  } catch (const std::exception& error) {
    return std::string(error.what());
  }
}

// The value a sweep sends for a key it did not pick: the default, else a value inside the
// published bounds, else 0.
json::Value resting_value(const json::Value& parameter) {
  const json::Value& fallback = field(parameter, "default");
  if (!fallback.is_null()) return fallback;
  const json::Value& minimum = field(parameter, "min");
  const json::Value& maximum = field(parameter, "max");
  if (minimum.is_number() && maximum.is_number()) {
    return json::Value(0.5 * (minimum.as_number() + maximum.as_number()));
  }
  if (minimum.is_number()) {
    return json::Value(minimum.as_number() + (field(parameter, "minExclusive").as_bool() ? 1 : 0));
  }
  if (maximum.is_number()) {
    return json::Value(maximum.as_number() - (field(parameter, "maxExclusive").as_bool() ? 1 : 0));
  }
  return json::Value(0.0);
}

// @p key = @p value, with each key it requires at that key's resting value.
json::Object with_required(const json::Array& params, const std::string& key,
                           const json::Value& value, json::Object body = {}) {
  const json::Value* parameter = find_param(params, key);
  REQUIRE(parameter != nullptr);
  for (const json::Value& sibling : field(*parameter, "requires").as_array()) {
    const json::Value* partner = find_param(params, sibling.as_string());
    REQUIRE(partner != nullptr);
    body.emplace(sibling.as_string(), resting_value(*partner));
  }
  body[key] = value;
  return body;
}

// Whether @p value keeps every dependsOn of @p parameter with each sibling at its default.
bool honours_dependencies(const json::Array& params, const json::Value& parameter, double value) {
  for (const json::Value& dependency : field(parameter, "dependsOn").as_array()) {
    const json::Value* sibling = find_param(params, field(dependency, "key").as_string());
    if (sibling == nullptr || !field(*sibling, "default").is_number()) continue;
    const double limit =
        field(dependency, "factor").as_number() * field(*sibling, "default").as_number();
    const std::string relation = field(dependency, "relation").as_string();
    if ((relation == "lt" && !(value < limit)) || (relation == "le" && !(value <= limit)) ||
        (relation == "gt" && !(value > limit)) || (relation == "ge" && !(value >= limit))) {
      return false;
    }
  }
  return true;
}

// Whether @p value lies inside the published bounds and the published own domain.
bool inside_published_range(const json::Value& parameter, double value) {
  for (const auto& [low, low_flag, high, high_flag] :
       {std::tuple<const char*, const char*, const char*, const char*>{"min", "minExclusive", "max",
                                                                       "maxExclusive"},
        {"domainMin", "domainMinExclusive", "domainMax", "domainMaxExclusive"}}) {
    if (!parameter.contains(low)) continue;
    const json::Value& minimum = field(parameter, low);
    const json::Value& maximum = field(parameter, high);
    if (minimum.is_number() &&
        (value < minimum.as_number() ||
         (field(parameter, low_flag).as_bool() && value == minimum.as_number()))) {
      return false;
    }
    if (maximum.is_number() &&
        (value > maximum.as_number() ||
         (field(parameter, high_flag).as_bool() && value == maximum.as_number()))) {
      return false;
    }
  }
  return true;
}

// The value accepted values of a stepped key count from: min, else domainMin, else 0.
double step_base(const json::Value& parameter) {
  if (field(parameter, "min").is_number()) return field(parameter, "min").as_number();
  if (parameter.contains("domainMin") && field(parameter, "domainMin").is_number()) {
    return field(parameter, "domainMin").as_number();
  }
  return 0.0;
}

// Whether @p parameter's choice @p value lists @p sibling = @p sibling_value under `excludes`.
bool choice_excludes(const json::Value& parameter, const json::Value& value,
                     const std::string& sibling, const json::Value& sibling_value) {
  const json::Value& choices = field(parameter, "choices");
  if (!choices.is_array()) return false;
  for (const json::Value& choice : choices.as_array()) {
    if (field(choice, "value").as_number() != value.as_number()) continue;
    for (const json::Value& excluded : field(choice, "excludes").as_array()) {
      if (field(excluded, "key").as_string() != sibling) continue;
      const json::Value& listed = field(excluded, "value");
      if (listed.is_bool() != sibling_value.is_bool()) continue;
      if (listed.is_bool() ? listed.as_bool() == sibling_value.as_bool()
                           : listed.as_number() == sibling_value.as_number()) {
        return true;
      }
    }
  }
  return false;
}

bool names_key(const json::Value& parameter, const char* list, const std::string& key) {
  for (const json::Value& entry : field(parameter, list).as_array()) {
    const std::string named =
        entry.is_string() ? entry.as_string() : field(entry, "key").as_string();
    if (named == key) return true;
  }
  return false;
}

// Whether @p parameter requires a key other than @p present, so giving it beside @p present
// alone is refused as declared.
bool requires_other_than(const json::Value& parameter, const std::string& present) {
  for (const json::Value& entry : field(parameter, "requires").as_array()) {
    if (entry.as_string() != present) return true;
  }
  return false;
}

}  // namespace

TEST_CASE("every value a descriptor admits for one key builds", "[mastering][catalog][.][slow]") {
  std::size_t sent = 0;
  std::vector<std::string> refused;
  for (const std::string& name : insert_factory_names()) {
    const json::Array params = param_info(name);
    for (const json::Value& parameter : params) {
      if (!field(parameter, "slot").is_null()) continue;
      const std::string key = field(parameter, "name").as_string();
      const std::string type = field(parameter, "type").as_string();
      if (type == "string" || type == "array" || exempt_from_descriptor_sweep(name, key)) continue;
      std::vector<json::Value> values;
      const json::Value& fallback = field(parameter, "default");
      if (!fallback.is_null()) values.push_back(fallback);
      for (const char* side : {"min", "max"}) {
        const std::string flag = std::string(side) + "Exclusive";
        if (field(parameter, side).is_number() && !field(parameter, flag.c_str()).as_bool()) {
          values.push_back(field(parameter, side));
        }
      }
      if (field(parameter, "choices").is_array()) {
        for (const double value : choice_values(parameter)) values.emplace_back(value);
      }
      const json::Value& step = field(parameter, "step");
      if (step.is_number() && fallback.is_number()) {
        for (const double offset : {step.as_number(), -step.as_number()}) {
          const double value = fallback.as_number() + offset;
          if (inside_published_range(parameter, value)) values.emplace_back(value);
        }
      }
      for (const json::Value& value : values) {
        // A host following dependsOn sends no value that breaks it at the sibling's default.
        if (value.is_number() && !honours_dependencies(params, parameter, value.as_number())) {
          continue;
        }
        ++sent;
        if (const auto why = build_refusal(name, with_required(params, key, value))) {
          refused.push_back(name + " " + key + " = " + json::dump(value) + ": " + *why);
        }
      }
    }
  }
  CHECK(sent > 1000);
  INFO(refused.size() << " refused, first: " << (refused.empty() ? "" : refused.front()));
  CHECK(refused.empty());
}

TEST_CASE("an integer key refuses a fraction, a real key takes one, and a step spaces the values",
          "[mastering][catalog][.][slow]") {
  std::size_t integers = 0;
  std::size_t reals = 0;
  std::size_t steps = 0;
  std::vector<std::string> defects;
  for (const std::string& name : insert_factory_names()) {
    const json::Array params = param_info(name);
    for (const json::Value& parameter : params) {
      if (!field(parameter, "slot").is_null()) continue;
      if (field(parameter, "type").as_string() != "number") continue;
      const std::string key = field(parameter, "name").as_string();
      if (exempt_from_descriptor_sweep(name, key)) continue;
      const std::string label = name + " " + key;
      const bool integer = field(parameter, "integer").as_bool();
      const json::Value& fallback = field(parameter, "default");
      const auto admissible = [&](double value) {
        return inside_published_range(parameter, value) &&
               honours_dependencies(params, parameter, value);
      };
      if (fallback.is_number() && field(parameter, "choices").is_null()) {
        const double base = fallback.as_number();
        if (integer) {
          if (admissible(base + 0.5)) {
            ++integers;
            if (!build_refusal(name, with_required(params, key, json::Value(base + 0.5)))) {
              defects.push_back(label + " takes " + std::to_string(base + 0.5));
            }
          }
        } else {
          for (const double value : {base + 0.5, base - 0.5}) {
            if (!admissible(value) || value == std::floor(value)) continue;
            ++reals;
            if (const auto why =
                    build_refusal(name, with_required(params, key, json::Value(value)))) {
              defects.push_back(label + " refuses " + std::to_string(value) + ": " + *why);
            }
            break;
          }
        }
      }
      const json::Value& step = field(parameter, "step");
      if (!step.is_number() || step.as_number() <= 1.0) continue;
      ++steps;
      // A key the defaults leave unbounded was measured under the first choice of a coupled enum
      // sibling that bounds it; that choice is found here by construction and sent with it.
      json::Object context;
      if (field(parameter, "min").is_null() && field(parameter, "max").is_null() &&
          parameter.contains("domainMax") && field(parameter, "domainMax").is_number()) {
        const double beyond = field(parameter, "domainMax").as_number() + step.as_number();
        bool found = false;
        for (const json::Value& sibling_name : field(parameter, "coupledWith").as_array()) {
          const json::Value* sibling = find_param(params, sibling_name.as_string());
          if (sibling == nullptr || field(*sibling, "type").as_string() != "enum") continue;
          for (const double choice : choice_values(*sibling)) {
            json::Object pinned{{sibling_name.as_string(), json::Value(choice)}};
            if (build_refusal(name, with_required(params, key, json::Value(beyond), pinned))) {
              context = std::move(pinned);
              found = true;
              break;
            }
          }
          if (found) break;
        }
        if (!found) defects.push_back(label + " has a step and no choice that bounds it");
      }
      const double above = step_base(parameter) + step.as_number();
      const double between = above - 1.0;
      if (build_refusal(name, with_required(params, key, json::Value(above), context))) {
        defects.push_back(label + " refuses base + step " + std::to_string(above));
      }
      if (inside_published_range(parameter, between) &&
          !build_refusal(name, with_required(params, key, json::Value(between), context))) {
        defects.push_back(label + " takes " + std::to_string(between) + " between two steps");
      }
    }
  }
  CHECK(integers > 20);
  CHECK(reals > 200);
  CHECK(steps >= 3);
  INFO(defects.size() << " defects, first: " << (defects.empty() ? "" : defects.front()));
  CHECK(defects.empty());
}

TEST_CASE("choice exclusions are exactly the discrete pairs construction refuses",
          "[mastering][catalog][.][slow]") {
  std::size_t pairs = 0;
  std::size_t refused_pairs = 0;
  std::vector<std::string> defects;
  for (const std::string& name : insert_factory_names()) {
    const json::Array params = param_info(name);
    // Discrete keys outside a slot, each with the values construction takes alone.
    std::vector<std::pair<const json::Value*, std::vector<json::Value>>> discrete;
    for (const json::Value& parameter : params) {
      if (!field(parameter, "slot").is_null()) continue;
      const std::string key = field(parameter, "name").as_string();
      std::vector<json::Value> candidates;
      if (field(parameter, "type").as_string() == "boolean") {
        candidates = {json::Value(false), json::Value(true)};
      } else if (field(parameter, "choices").is_array()) {
        for (const double value : choice_values(parameter)) candidates.emplace_back(value);
      }
      std::vector<json::Value> alone;
      for (const json::Value& value : candidates) {
        if (!build_refusal(name, json::Object{{key, value}})) alone.push_back(value);
      }
      if (!alone.empty()) discrete.emplace_back(&parameter, std::move(alone));
    }
    for (std::size_t first = 0; first < discrete.size(); ++first) {
      for (std::size_t second = first + 1; second < discrete.size(); ++second) {
        const json::Value& a = *discrete[first].first;
        const json::Value& b = *discrete[second].first;
        const std::string a_key = field(a, "name").as_string();
        const std::string b_key = field(b, "name").as_string();
        for (const json::Value& va : discrete[first].second) {
          for (const json::Value& vb : discrete[second].second) {
            ++pairs;
            const bool refused =
                build_refusal(name, json::Object{{a_key, va}, {b_key, vb}}).has_value();
            const bool listed = (va.is_number() && choice_excludes(a, va, b_key, vb)) ||
                                (vb.is_number() && choice_excludes(b, vb, a_key, va));
            if (refused) ++refused_pairs;
            if (refused == listed) continue;
            const std::string pair =
                name + " " + a_key + "=" + json::dump(va) + " " + b_key + "=" + json::dump(vb);
            defects.push_back(pair + (refused ? " is refused and listed on neither side"
                                              : " builds and is listed"));
          }
        }
      }
    }
  }
  CHECK(pairs > 1000);
  CHECK(refused_pairs >= 1);
  INFO(defects.size() << " defects, first: " << (defects.empty() ? "" : defects.front()));
  CHECK(defects.empty());
}

TEST_CASE("every pair of keys refused together at rest is declared",
          "[mastering][catalog][.][slow]") {
  std::size_t pairs = 0;
  std::vector<std::string> undeclared;
  for (const std::string& name : insert_factory_names()) {
    const json::Array params = param_info(name);
    std::vector<std::pair<const json::Value*, json::Value>> keys;
    for (const json::Value& parameter : params) {
      if (!field(parameter, "slot").is_null()) continue;
      const std::string type = field(parameter, "type").as_string();
      if (type == "string" || type == "array") continue;
      const std::string key = field(parameter, "name").as_string();
      const json::Value value = resting_value(parameter);
      // A key refused alone has nothing to pair unless what it requires explains the refusal.
      if (field(parameter, "requires").as_array().empty() &&
          build_refusal(name, json::Object{{key, value}})) {
        continue;
      }
      keys.emplace_back(&parameter, value);
    }
    for (std::size_t first = 0; first < keys.size(); ++first) {
      for (std::size_t second = first + 1; second < keys.size(); ++second) {
        const json::Value& a = *keys[first].first;
        const json::Value& b = *keys[second].first;
        const std::string a_key = field(a, "name").as_string();
        const std::string b_key = field(b, "name").as_string();
        const json::Value& va = keys[first].second;
        const json::Value& vb = keys[second].second;
        ++pairs;
        if (!build_refusal(name, json::Object{{a_key, va}, {b_key, vb}})) continue;
        const bool declared = names_key(a, "exclusiveWith", b_key) ||
                              names_key(b, "exclusiveWith", a_key) ||
                              requires_other_than(a, b_key) || requires_other_than(b, a_key) ||
                              (va.is_number() && choice_excludes(a, va, b_key, vb)) ||
                              (vb.is_number() && choice_excludes(b, vb, a_key, va)) ||
                              names_key(a, "dependsOn", b_key) || names_key(b, "dependsOn", a_key);
        if (!declared) {
          undeclared.push_back(name + " " + a_key + "=" + json::dump(va) + " " + b_key + "=" +
                               json::dump(vb));
        }
      }
    }
  }
  CHECK(pairs > 4000);
  INFO(undeclared.size() << " undeclared, first: "
                         << (undeclared.empty() ? "" : undeclared.front()));
  CHECK(undeclared.empty());
}

TEST_CASE("a dependency relation decides the bound value itself as its name says",
          "[mastering][catalog][.][slow]") {
  std::size_t checked = 0;
  std::vector<std::string> defects;
  for (const std::string& name : insert_factory_names()) {
    const json::Array params = param_info(name);
    for (const json::Value& parameter : params) {
      if (!field(parameter, "slot").is_null()) continue;
      const std::string key = field(parameter, "name").as_string();
      for (const json::Value& dependency : field(parameter, "dependsOn").as_array()) {
        const std::string sibling_key = field(dependency, "key").as_string();
        const json::Value* sibling = find_param(params, sibling_key);
        REQUIRE(sibling != nullptr);
        if (!field(*sibling, "default").is_number()) continue;
        const double limit =
            field(dependency, "factor").as_number() * field(*sibling, "default").as_number();
        // The limit must be a value of the key's own: a whole number, a listed choice, a step.
        if (field(parameter, "integer").as_bool() && limit != std::floor(limit)) continue;
        if (field(parameter, "choices").is_array()) {
          const std::vector<double> values = choice_values(parameter);
          if (std::find(values.begin(), values.end(), limit) == values.end()) continue;
        }
        const json::Value& step = field(parameter, "step");
        if (step.is_number() && std::fmod(limit - step_base(parameter), step.as_number()) != 0.0) {
          continue;
        }
        const std::string relation = field(dependency, "relation").as_string();
        const bool inclusive = relation == "le" || relation == "ge";
        ++checked;
        // The sibling is given too: a relation binds given keys, and an absent cutoff is not one.
        json::Object body;
        body.emplace(sibling_key, field(*sibling, "default"));
        const auto why =
            build_refusal(name, with_required(params, key, json::Value(limit), std::move(body)));
        if (why.has_value() == inclusive) {
          defects.push_back(name + " " + key + " " + relation + " " + sibling_key + " at " +
                            std::to_string(limit) + (why ? ": " + *why : std::string(" builds")));
        }
      }
    }
  }
  CHECK(checked >= 10);
  INFO(defects.size() << " defects, first: " << (defects.empty() ? "" : defects.front()));
  CHECK(defects.empty());
}

TEST_CASE("a realtime insert lists no key its realtime build refuses as unsupported",
          "[mastering][catalog]") {
  namespace detail = sonare::mastering::api::detail;
  const json::Value catalog = json::parse_strict(sonare::mastering::api::processor_catalog_json());
  std::vector<std::string> unsupported;
  for (const std::string& name : insert_factory_names()) {
    detail::ParamMap declared;
    if (detail::build_insert(name, declared) == nullptr) continue;
    for (const auto& [key, kind] : declared.probed_kinds()) {
      if (kind != detail::ParamKind::Boolean || !realtime_refuses_as_unsupported(name, key)) {
        continue;
      }
      INFO(name << " " << key);
      unsupported.push_back(name + "." + key);
      CHECK(find_param(param_info(name), key) == nullptr);
      const std::vector<std::string> names = insert_param_names(name);
      CHECK(std::find(names.begin(), names.end(), key) != names.end());
      const json::Value* offline = nullptr;
      for (const json::Value& entry : catalog.as_array()) {
        if (field(entry, "id").as_string() == name) offline = entry.find("offlineParams");
      }
      REQUIRE(offline != nullptr);
      CHECK(find_param(offline->as_array(), key) != nullptr);
    }
  }
  CHECK(std::find(unsupported.begin(), unsupported.end(), "repair.dereverbClassical.wpeEnabled") !=
        unsupported.end());
}
