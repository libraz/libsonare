#pragma once

/// @file insert_factory.h
/// @brief Heap factory that builds streaming rt::ProcessorBase inserts from a
///        processor name plus a JSON params object.
///
/// Unlike apply_named_processor() (which is offline and returns a fully
/// processed buffer), make_insert() returns a freshly heap-allocated processor
/// that the caller drives via prepare()/process(). It is the bridge the mixer
/// uses to instantiate channel-strip inserts from a scene.

#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "mastering/api/named_processor.h"
#include "midi/part_rig.h"
#include "rt/processor_base.h"
#include "util/resource_limits.h"

namespace sonare::mastering::api {

/// @brief Construct a streaming insert processor by name.
/// @param name Processor name, e.g. "dynamics.compressor", "eq.parametric",
///             "effects.reverb.plate".
/// @param json_params A JSON object string ("{...}"). Empty or "{}" means the
///             processor's defaults. Keys mirror the camelCase param names that
///             named_processor.cpp accepts (e.g. "thresholdDb", "ratio").
/// @param out_unknown_keys When non-null and @p name is a known insert, receives
///             the supplied param keys that the processor did not read (silently
///             ignored). Sorted; empty when every key took effect. Left
///             untouched for an unknown @p name (which returns nullptr).
/// @param limits Budget @p json_params is parsed under, as a total for the whole
///             call rather than per reader. The default is the budget that
///             admitted the enclosing project document, since an insert's params
///             are a string lifted out of one. Overridable so the exact boundary
///             can be exercised without building a document of the production
///             size.
/// @param build_sample_rate Host rate the insert is built for, or 0 when the build does not
///             know one. An equalizer insert built for a rate takes that rate's Nyquist
///             frequency as its band ceiling (see prepare_for_build_rate()); a rate-less
///             build keeps the probe-rate ceiling, which a later prepare() can only lower.
/// @return A heap-allocated processor, or nullptr if @p name is not a known
///         block-processor insert.
/// @throws sonare::SonareException (InvalidParameter) when @p json_params is
///         malformed or does not fit @p limits. Unknown names return nullptr
///         rather than throwing.
std::unique_ptr<sonare::rt::ProcessorBase> make_insert(
    const std::string& name, const std::string& json_params,
    std::vector<std::string>* out_unknown_keys = nullptr,
    const resource::ProjectImportResourceLimits& limits =
        resource::kDefaultProjectImportResourceLimits,
    double build_sample_rate = 0.0);

/// @brief Tells an equalizer built for a known host rate that rate, before its bands are set.
/// @details An EQ prepared before configuration refuses a band at or above that rate's
///          Nyquist frequency and accepts one up to it; one built without a rate keeps the
///          probe-rate ceiling (kInsertProbeSampleRate / 2). A later prepare() at another rate
///          lowers a band that no longer fits, as for any prepared EQ. A @p sample_rate that is
///          not positive leaves @p processor as built.
void prepare_for_build_rate(sonare::rt::ProcessorBase& processor, double sample_rate);

/// @brief Same as make_insert() but takes an already-parsed Param list instead
///        of a JSON string. Used by the offline named-processor path so it can
///        reach the streaming inserts (e.g. the creative effects.* reverbs and
///        modulation effects) without re-serializing to JSON.
/// @param out_unknown_keys When non-null and @p name is known, receives the supplied keys the
///        processor never read (see make_insert()).
/// @return A heap-allocated processor, or nullptr if @p name is not a known
///         block-processor insert.
std::unique_ptr<sonare::rt::ProcessorBase> make_insert_from_params(
    const std::string& name, const std::vector<Param>& param_list,
    std::vector<std::string>* out_unknown_keys = nullptr);

/// @brief Construct a streaming insert that needs an impulse response.
/// @param name Processor name. For "effects.reverb.convolution" the returned
///             ConvolutionReverb is loaded with @p impulse_response so the
///             effect actually convolves. For every other name this behaves
///             exactly like make_insert() and @p impulse_response is ignored.
/// @param json_params A JSON object string (see make_insert()).
/// @param impulse_response IR samples to load (may be empty, which leaves a
///             passthrough convolver until an IR is provided).
/// @param ir_num_samples Number of samples in @p impulse_response.
/// @param limits Parse budget for @p json_params (see make_insert()).
/// @return A heap-allocated processor, or nullptr if @p name is unknown (or if
///         @p name is the convolution insert but the build lacks FX support).
/// @throws sonare::SonareException (InvalidParameter) when @p json_params is
///         malformed, does not fit @p limits, or the IR pointer/size is
///         inconsistent.
std::unique_ptr<sonare::rt::ProcessorBase> make_insert_with_ir(
    const std::string& name, const std::string& json_params, const float* impulse_response,
    int ir_num_samples,
    const resource::ProjectImportResourceLimits& limits =
        resource::kDefaultProjectImportResourceLimits);

/// @brief Names that make_insert() can build (a stable, sorted list).
std::vector<std::string> insert_factory_names();

/// @brief Refuses a name absent from the processor catalog, or the insert registry when requested.
/// @details Call before validating other arguments of a metadata query.
void require_insert_metadata_processor(const std::string& name, bool insert_only = false);

/// @brief Parameter names a given insert processor reads, for tooling/validation.
/// @param name Processor name (see make_insert()).
/// @return The camelCase param keys the processor consumes for a default
///         configuration, sorted. Band/sub-band processors additionally enumerate
///         their indexed `band{i}.<field>` keys.
/// @throws SonareException(InvalidParameter) if @p name is absent from the insert registry.
std::vector<std::string> insert_param_names(const std::string& name);

/// @brief Parameter descriptors for an insert processor.
/// @param name Processor name (see make_insert()).
/// @return A JSON array string: first each realtime-automatable parameter, in
///         descriptor order, with the integer param_id accepted by the engine's
///         realtime insert-parameter setter; then, sorted by name, every other
///         key construction reads, with a null id. Each carries its declared
///         type, measured bounds (with `minExclusive` / `maxExclusive` saying
///         whether the limit itself is rejected, and `maxRelativeTo`
///         `"nyquist"` when the effective ceiling is the lower of `max` and the
///         host's Nyquist frequency) or choices, default, unit and the slot it
///         belongs to (see insert_slot_info_json()), or null. Its unit,
///         axis scale, display range, sibling bounds and the siblings that move
///         its accepted range beyond those bounds (`coupledWith`) are declared
///         by the builder that reads the key rather than measured. See
///         insert_param_info_schema_paths() for the exact field set; every
///         entry carries every field, with `null` where a value could not be
///         measured, except the four `domain*` fields only a coupled number carries.
///         For a key with `coupledWith`, `min`/`max` are measured with every sibling at its
///         default and `domain*` is the key's own domain with the coupling set aside; a host
///         checks a change to a coupled key with insert_timing() before applying it.
///         `exclusiveWith` lists keys naming the same quantity (when both are given the insert
///         reads one and reports the other as ignored; symmetric) and `requires` the keys a caller
///         giving this one must give with it. A repair stage with no insert form is served by
///         repair_param_info_json(), so the answer is the catalog's `params` for every catalog id.
/// @throws SonareException(InvalidParameter) if @p name is absent from the processor catalog.
std::string insert_param_info_json(const std::string& name);

/// @brief Parameter descriptors for a repair stage, in the shape of insert_param_info_json().
/// @details A repair stage is offline-only, so no parameter carries an automation id or is
///          realtime-safe. Bounds are measured through the stage's own configuration
///          validation, exactly as an insert's are measured through its construction.
/// @return A JSON array string; `[]` when @p name is not a repair stage.
std::string repair_param_info_json(const std::string& name);

/// @brief Parameter descriptors of @p name's offline form where that form reads a configuration
///        of its own, in the shape of insert_param_info_json().
/// @details Covers every repair stage and each processor whose offline form reads a different
///          set from its insert (the amp sim, which has no IR channel offline). Bounds are
///          measured through that form's own configuration validation.
/// @return A JSON array string; `[]` when @p name's offline form reads what its insert reads.
std::string offline_param_info_json(const std::string& name);

/// @brief insert_param_info_json() with the Nyquist-following ceilings
///        (`maxRelativeTo` `"nyquist"`) resolved for @p sample_rate.
/// @details Such a key's `max` and `maxExclusive` are re-measured by building
///          and preparing the insert at @p sample_rate, so they are the bound
///          actually accepted there, including a cap fixed when the insert was
///          built. Every other field is the rate-less answer.
/// @throws sonare::SonareException (InvalidParameter) for a name outside the insert registry,
///         then sonare::SonareParameterRefusal at @c sample_rate for a rate outside
///         kAudioSampleRateDomain.
std::string insert_param_info_json_at_rate(const std::string& name, double sample_rate);

/// @brief insert_param_info_json_at_rate() measured key by key, uncached.
/// @details The catalog shares one probe verdict between keys that differ only in
///          their indices (`band0.q`, `band3.q`); this builds every probe for every
///          key instead. It is the reference that sharing is tested against, and as
///          slow as that implies. A @p sample_rate that is not positive gives the
///          rate-less answer.
std::string insert_param_info_json_measured_per_key(const std::string& name, double sample_rate);

/// @brief The key groups of an insert that exist only under a condition.
/// @return A JSON array string, one entry per slot in the order construction
///         declares them: `name` (the key prefix, e.g. "midBand3" or
///         "band1.dyn2"), `parent` (the enclosing slot or null), `activation`
///         ("anyKey": exists once any of its keys is supplied; "always") and
///         `minCrossoverCutoffs` (cutoffs the crossover in effect needs for the
///         slot to exist; 0 when it needs none). `[]` for an unknown @p name or
///         an insert with no slots.
std::string insert_slot_info_json(const std::string& name);

/// @brief The wire value of the enum parameter @p key named @p choice; empty when @p key is not
///        an enum parameter.
/// @param processor Processor id (an insert or a repair stage), or empty when @p key is a flat
///        mastering chain key such as `repair.denoise.noiseEstimator`. A chain key is read in
///        the spelling canonical_chain_param_key accepts: `dynamics.compressor.detector`,
///        `dynamics.multibandComp.crossover.{slope,mode}` and
///        `dynamics.multibandComp.bands.<i>.detector` for every band index.
/// @details Reads the names the key declares where its processor reads it, which are the
///          `choices` names of the parameter catalog, plus `quantile` and any other value the
///          streaming insert refuses but the offline stage takes.
/// @throws sonare::SonareException (InvalidParameter) naming @p key and every valid name when
///         @p key is an enum parameter and @p choice is none of them.
std::optional<double> mastering_enum_value(const std::string& processor, const std::string& key,
                                           const std::string& choice);

/// Resolves the scalar enum query, recording the refused argument as key or name.
std::optional<double> mastering_enum_argument_value(const std::string& processor,
                                                    const std::string& key,
                                                    const std::string& name);

/// @brief The valid names of enum parameter @p key, comma-separated in wire-value order; empty
///        when @p key is not an enum parameter. @p processor and @p key as mastering_enum_value.
std::optional<std::string> mastering_enum_names(const std::string& processor,
                                                const std::string& key);

/// @brief The capability catalog's `chain` section: how each flat mastering chain key is described.
/// @return A JSON object string with three arrays:
///   - `stages`: each chain stage in execution order, `{prefix, processor, form, enabledKey}`; the
///     keys `<prefix>.<leaf>` are `processor`'s parameters in its `form` ("offline": the catalog's
///     `offlineParams` when the entry has them, else its `params`), or chain-only when both are
///     null. The multiband stage retains its processor link, but its vocabulary comes from the
///     chain-only crossover parameters and the indexed lists below, not the standalone processor.
///   - `lists`: the multiband stage's indexed lists, `{key, processor, form, minItems, maxItems}`;
///     Append `.{i}` to a list key or substitute its embedded `{i}`. A numeric list uses the
///     chain parameter descriptor with the same name. A processor list appends `.<field>` to
///     address a processor parameter. The zero-based decimal index is below `maxItems`.
///     Editing a scalar cutoff also requires that index to exist in the current configuration.
///   - `params`: chain-only parameter descriptors in the shape of insert_param_info_json(),
///     with bounds measured through the chain's parser and validator.
std::string chain_catalog_json();

/// @brief Sorted expected flat keys for a chain parameter reader's unknown-key refusal.
/// @details Derived from the chain stages, offline readers, lists and chain-only declarations
///          that also write chain_catalog_json(), without measuring parameter bounds.
const std::string& chain_expected_keys();

/// Rate and block size an insert is prepared at when the catalog measures it.
inline constexpr double kInsertProbeSampleRate = 48000.0;
inline constexpr int kInsertProbeBlockSize = 512;

/// @brief The configuration that measures @p key of insert @p name at @p value.
/// @details `{key: value}`, which on its own makes a presence-gated slot
///          exist; plus, when @p key's slot is a crossover band past the default
///          split, as many ascending cutoffs as that band needs to exist.
std::vector<Param> insert_probe_params(const std::string& name, const std::string& key,
                                       double value);

/// Latency and tail an insert reports once prepared, in samples.
struct InsertTiming {
  int latency_samples = 0;
  int tail_samples = 0;
};

/// @brief Latency and tail of insert @p name built from @p json_params and
///        prepared at @p sample_rate with kInsertProbeBlockSize.
/// @details Both are clamped at zero. The block size does not change either.
/// @throws sonare::SonareException (InvalidParameter), in parameter order: an unknown @p name
///         ("unknown insert processor: <name>"), a key the insert does not read
///         ("unknown key params.<k> (expected <keys it reads>)", the first such key) or a value
///         its construction refuses, then a rate outside kAudioSampleRateDomain (subject
///         @c sample_rate), then a value prepare refuses; parameter subjects sit under @c params.
InsertTiming insert_timing(const std::string& name, const std::string& json_params,
                           double sample_rate);

/// @brief Refuses a part-rig chain no player can build: each stage is built with every key it
///        is given read, prepared at kInsertProbeSampleRate, and held to
///        midi::kMaxPartRigLatencySamples.
/// @details Refusals are SonareParameterRefusal (InvalidParameter) rooted at @c inserts
///          (`inserts[i].processor`, `inserts[i].params.<key>`, `inserts[i]`), for the caller to
///          relabel under where the chain sits. The stage count and empty names are the shape
///          check's (midi::validate_part_rig), not this one's.
void validate_part_rig_chain(const std::vector<midi::PartRigStage>& stages);

/// @brief Canonical field paths for one entry of the parameter info array.
/// @details The array is the root, so each path begins with the `[]` element
/// segment. Keep the JSON writer and both TypeScript result types in parity by
/// testing them against this list.
const std::vector<std::string>& insert_param_info_schema_paths();

/// @brief Canonical field paths for one entry of insert_slot_info_json().
const std::vector<std::string>& insert_slot_info_schema_paths();

}  // namespace sonare::mastering::api
