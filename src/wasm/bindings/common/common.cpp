/// @file common.cpp
/// @brief Shared helpers for the Embind translation units.

#ifdef __EMSCRIPTEN__

#include "common.h"

#include <emscripten/heap.h>
#include <sonare/sonare_c_project_instruments.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <limits>
#include <string>

#include "midi/live_push_args.h"
#include "util/json_schema.h"
#include "util/numeric_validation.h"
#include "util/parameter_checks.h"
#include "util/refusal_predicates.h"

// ============================================================================
// Helper functions
// ============================================================================

// ---------------------------------------------------------------------------
// Zero-copy / bulk-copy helpers for the JS ↔ C++ Float32Array boundary.
//
// The naïve embind path (`vecFromJSArray<float>` + `result.set(i, vec[i])`)
// performs one JS↔WASM boundary crossing per element, which is O(N) marshalling
// overhead — measurable at hundreds of microseconds per million samples.
//
// These helpers collapse the marshalling to a single bulk memcpy by wrapping
// the C++ buffer in a `Float32Array` view onto the WASM heap and using the
// JS-side `TypedArray.prototype.set(otherTypedArray)` fast path.
// ---------------------------------------------------------------------------

val stringVectorToVal(const std::vector<std::string>& names) {
  val out = val::array();
  for (const std::string& name : names) {
    out.call<void>("push", name);
  }
  return out;
}

val keyToVal(const sonare::Key& key) {
  val out = val::object();
  out.set("root", static_cast<int>(key.root));
  out.set("mode", static_cast<int>(key.mode));
  out.set("confidence", key.confidence);
  out.set("name", key.to_string());
  out.set("shortName", key.to_short_string());
  return out;
}

val vectorToFloat32Array(const float* data, size_t n) {
  val result = val::global("Float32Array").new_(n);
  if (n == 0) return result;
  // Wrap the caller's buffer as a Float32Array view onto the WASM heap and use
  // JS-side TypedArray.set for a single bulk memcpy across the boundary. The
  // view is non-owning; ownership stays with the caller. Because `result` is a
  // freshly-allocated, independent Float32Array, the caller owns the copy and
  // we drop the view immediately after the set() call.
  val view = val(typed_memory_view(n, data));
  result.call<void>("set", view);
  return result;
}

val vectorToFloat32Array(const std::vector<float>& vec) {
  return vectorToFloat32Array(vec.data(), vec.size());
}

val vectorToInt32Array(const int* data, size_t n) {
  val result = val::global("Int32Array").new_(n);
  if (n == 0) return result;
  val view = val(typed_memory_view(n, data));
  result.call<void>("set", view);
  return result;
}

val vectorToInt32Array(const std::vector<int>& vec) {
  return vectorToInt32Array(vec.data(), vec.size());
}

// Uint8 sibling, declared in common.h. Defined here with the other
// vectorTo*Array helpers (it used to live in stream_analyzer.cpp, leaving
// project.cpp linking against another TU's definition).
val vectorToUint8Array(const uint8_t* data, size_t n) {
  val result = val::global("Uint8Array").new_(n);
  if (n == 0) return result;
  val view = val(typed_memory_view(n, data));
  result.call<void>("set", view);
  return result;
}

val vectorToUint8Array(const std::vector<uint8_t>& vec) {
  return vectorToUint8Array(vec.data(), vec.size());
}

void wasmRefuseEmbeddedNul(const std::string& text, const char* subject) {
  if (text.find('\0') != std::string::npos) {
    throw WasmRangeError(std::string(subject) + " must not contain NUL");
  }
}

const char* wasmCString(const std::string& text, const char* subject) {
  wasmRefuseEmbeddedNul(text, subject);
  return text.c_str();
}

std::size_t wasmCountArg(double value, const char* subject) {
  constexpr double kMaxSafeInteger = 9007199254740991.0;
  if (!std::isfinite(value) || value < 0.0 || std::floor(value) != value ||
      value > kMaxSafeInteger) {
    throw WasmRangeError(std::string(subject) + " must be an integer in [0, 9007199254740991]");
  }
  return static_cast<std::size_t>(value);
}

std::size_t wasmIndexArg(double value, const char* subject) {
  // Before the cast rather than after it: the narrowing wasmCountArg performs
  // saturates on wasm32, so two requests as far apart as 2^32 and 2^40 both
  // arrive as the largest address and stop being distinguishable. A count the
  // caller bounds against a real container survives that; a position in a buffer
  // does not, and a pair of indices least of all -- saturated, any `first <=
  // last` test passes on a pair that is entirely out of range.
  if (value > static_cast<double>(std::numeric_limits<std::size_t>::max())) {
    throw WasmRangeError(std::string(subject) + " is larger than this build can address");
  }
  return wasmCountArg(value, subject);
}

static bool isPlainArray(const val& value) {
  return val::global("Array").call<bool>("isArray", value);
}

// Every typed array (an instance of %TypedArray%), and no DataView.
static bool isTypedArray(const val& value) {
  const val typed_array =
      val::global("Object").call<val>("getPrototypeOf", val::global("Int8Array"));
  return value.instanceof (typed_array);
}

std::size_t wasmHeapElementCapacity(std::size_t element_bytes) {
  return emscripten_get_heap_max() / element_bytes;
}

// A Proxy over an array passes the type checks and can report any `length`, so
// the count is still checked as a safe integer before the budget. A typed array
// is bounded only by what the heap could hold; a plain one by the element budget.
// The subject is a callable so a hot caller builds its name only when refusing.
template <typename Subject>
static std::size_t budgetedLengthNamedBy(const val& arr, const Subject& subject,
                                         const char* length_key) {
  const val length_value = arr[length_key];
  const double length = length_value.isNumber() ? length_value.as<double>() : -1.0;
  constexpr double kMaxSafeInteger = 9007199254740991.0;
  if (!std::isfinite(length) || length < 0.0 || std::floor(length) != length ||
      length > kMaxSafeInteger) {
    throw WasmRangeError(subject() + " length must be an integer in [0, 9007199254740991]");
  }
  if (isTypedArray(arr)) {
    const double element_bytes = arr["BYTES_PER_ELEMENT"].as<double>();
    if (length >
        static_cast<double>(wasmHeapElementCapacity(static_cast<std::size_t>(element_bytes)))) {
      throw SonareException(ErrorCode::OutOfMemory, subject() + " does not fit in the heap");
    }
  } else if (length > static_cast<double>(kMaxWasmPlainArrayElements)) {
    throw WasmRangeError(subject() + " exceeds the input length budget");
  }
  return static_cast<std::size_t>(length);
}

static std::size_t budgetedLength(const val& arr, const char* subject, const char* length_key) {
  return budgetedLengthNamedBy(arr, [subject] { return std::string(subject); }, length_key);
}

std::size_t wasmArrayLength(const val& arr, const char* subject, const char* length_key) {
  if (!isPlainArray(arr) && !isTypedArray(arr)) {
    throw WasmTypeError(std::string(subject) + " must be an array");
  }
  return budgetedLength(arr, subject, length_key);
}

std::size_t wasmPlaneListLength(const val& list, const char* subject) {
  if (!isPlainArray(list)) {
    throw WasmTypeError(std::string(subject) + " must be an array of Float32Array");
  }
  return budgetedLength(list, subject, "length");
}

std::size_t wasmFloat32OutputLength(const val& arr, const char* subject) {
  if (arr.isNull() || arr.isUndefined() || !arr.instanceof (val::global("Float32Array"))) {
    throw WasmTypeError(std::string(subject) + " must be a Float32Array");
  }
  return budgetedLength(arr, subject, "length");
}

// A typed buffer argument is its own typed array or a plain JS array; a string,
// another typed array or any other array-like is refused as the wrong type.
static void requireTypedOrPlainArray(const val& arr, const char* subject, const char* type_name,
                                     const char* article) {
  if (!arr.isNull() && !arr.isUndefined() &&
      (arr.instanceof (val::global(type_name)) || isPlainArray(arr))) {
    return;
  }
  throw WasmTypeError(std::string(subject) + " must be " + article + " " + type_name);
}

std::size_t wasmFloat32ArrayLength(const val& arr, const char* subject) {
  requireTypedOrPlainArray(arr, subject, "Float32Array", "a");
  return budgetedLength(arr, subject, "length");
}

std::size_t wasmFloat32ArrayLengthAt(const val& arr, const char* list_subject, std::size_t index) {
  const auto subject = [list_subject, index] {
    return sonare::util::check::indexed_subject(list_subject, index);
  };
  if (arr.isNull() || arr.isUndefined() ||
      !(arr.instanceof (val::global("Float32Array")) || isPlainArray(arr))) {
    throw WasmTypeError(subject() + " must be a Float32Array");
  }
  return budgetedLengthNamedBy(arr, subject, "length");
}

std::size_t accumulateWasmFloat32ArrayLength(const val& arr, const char* array_subject,
                                             std::size_t* cumulative_count) {
  if (cumulative_count == nullptr) {
    throw SonareException(ErrorCode::InvalidParameter, "input has no cumulative budget counter");
  }
  const std::size_t count = wasmFloat32ArrayLength(arr, array_subject);
  if (isTypedArray(arr)) {
    return count;
  }
  if (!sonare::numeric::checked_add(*cumulative_count, count, cumulative_count) ||
      *cumulative_count > kMaxWasmPlainArrayElements) {
    throw WasmRangeError("input exceeds the input length budget");
  }
  return count;
}

void validatePlainElementBudget(std::initializer_list<std::pair<const val*, const char*>> buffers) {
  std::size_t cumulative_count = 0;
  for (const auto& [buffer, subject] : buffers) {
    accumulateWasmFloat32ArrayLength(*buffer, subject, &cumulative_count);
  }
}

void validateWasmFloat32ArrayPair(const val& first, const char* first_subject, const val& second,
                                  const char* second_subject, bool require_matching_lengths) {
  std::size_t cumulative_count = 0;
  const std::size_t first_count =
      accumulateWasmFloat32ArrayLength(first, first_subject, &cumulative_count);
  const std::size_t second_count =
      accumulateWasmFloat32ArrayLength(second, second_subject, &cumulative_count);
  if (require_matching_lengths && first_count != second_count) {
    throw WasmRangeError(std::string(first_subject) + " and " + second_subject +
                         " must have the same length");
  }
}

// Bulk-copy a JS Float32Array (or any array-like with numeric `.length`) into
// a freshly-allocated std::vector<float>. The single boundary crossing is
// `view.set(arr)` inside JS land; the typed_memory_view wraps the destination
// vector's storage so no intermediate buffer is allocated.
std::vector<float> float32ArrayToVector(val arr, const char* subject) {
  const size_t n = wasmFloat32ArrayLength(arr, subject);
  std::vector<float> result(n);
  if (n == 0) return result;
  // Build a Float32Array view onto the destination vector's storage. The view
  // is short-lived: we only keep it long enough to invoke set() before the
  // function returns and the view is dropped.
  val view = val(typed_memory_view(n, result.data()));
  view.call<void>("set", arr);
  return result;
}

void validateWasmAudioSamples(const val& samples, const char* subject, std::size_t length) {
  constexpr std::size_t kScanBlock = 4096;
  std::array<float, kScanBlock> block;
  const char* range_method = isTypedArray(samples) ? "subarray" : "slice";
  for (std::size_t offset = 0; offset < length;) {
    const std::size_t count = std::min(length - offset, block.size());
    val view(typed_memory_view(count, block.data()));
    view.call<void>("set", samples.call<val>(range_method, offset, offset + count));
    validate_offline_audio_samples(subject, block.data(), count, offset);
    offset += count;
  }
}

static Audio validatedAudioFromVector(const char* name, std::vector<float> data, int sample_rate) {
  validate_offline_audio_input(name, data.data(), data.size(), sample_rate);
  return Audio::from_vector(std::move(data), sample_rate);
}

Audio loadValidatedAudio(const char* name, val samples, int sample_rate) {
  return validatedAudioFromVector(name, float32ArrayToVector(samples, name), sample_rate);
}

std::vector<Audio> loadValidatedChannelSet(const char* name, const val& channels, int sample_rate) {
  return loadChannelSet(name, channels, sample_rate, ChannelSetValidation::Offline);
}

std::vector<Audio> loadChannelSet(const char* name, const val& channels, int sample_rate,
                                  ChannelSetValidation validation) {
  const std::string set_name(name);
  const std::size_t count = wasmPlaneListLength(channels, name);
  if (count == 0) {
    throw WasmRangeError(set_name + " must hold at least one channel");
  }
  std::vector<Audio> loaded;
  loaded.reserve(std::min(count, kMaxWasmObjectArrayReserve));
  std::size_t cumulative = 0;
  std::size_t length = 0;
  for (std::size_t index = 0; index < count; ++index) {
    const val channel = channels[index];
    const std::string channel_name = set_name + "[" + std::to_string(index) + "]";
    const std::size_t frames =
        accumulateWasmFloat32ArrayLength(channel, channel_name.c_str(), &cumulative);
    if (index == 0) {
      length = frames;
    } else if (frames != length) {
      throw WasmRangeError(channel_name + " must have the same length as " + set_name + "[0]");
    }
    if (validation == ChannelSetValidation::Offline) {
      loaded.push_back(loadValidatedAudio(channel_name.c_str(), channel, sample_rate));
    } else {
      loaded.push_back(
          Audio::from_vector(float32ArrayToVector(channel, channel_name.c_str()), sample_rate));
    }
  }
  return loaded;
}

std::vector<float> float32ArrayWindowToVector(val arr, const char* subject, std::size_t start,
                                              std::size_t count) {
  std::vector<float> result(count);
  if (count == 0) return result;
  // Ask the source for the span rather than for everything: a typed array's
  // subarray is a view, so the only copy is the set() below, and slice on a
  // plain array copies the span and nothing else. An array-like offering
  // neither is copied whole and then narrowed -- the same answer, and the one
  // case that still costs the buffer's length rather than the window's.
  val source = val::undefined();
  const double first = static_cast<double>(start);
  const double last = static_cast<double>(start + count);
  if (arr["subarray"].typeOf().as<std::string>() == "function") {
    source = arr.call<val>("subarray", first, last);
  } else if (arr["slice"].typeOf().as<std::string>() == "function") {
    source = arr.call<val>("slice", first, last);
  } else {
    const std::vector<float> whole = float32ArrayToVector(arr, subject);
    std::copy(whole.begin() + static_cast<std::ptrdiff_t>(start),
              whole.begin() + static_cast<std::ptrdiff_t>(start + count), result.begin());
    return result;
  }
  val view = val(typed_memory_view(count, result.data()));
  view.call<void>("set", source);
  return result;
}

Audio loadValidatedAudioWindow(const char* name, val samples, int sample_rate,
                               std::size_t scan_offset, std::size_t scan_count) {
  const std::size_t length = wasmFloat32ArrayLength(samples, name);
  // The extent rules are asked about the whole buffer, as they are on the C ABI;
  // only the finiteness scan -- and the copy that feeds it -- narrows.
  validate_offline_audio_extent(name, length, sample_rate);
  const std::size_t begin = std::min(scan_offset, length);
  const std::size_t count = std::min(scan_count, length - begin);
  std::vector<float> window = float32ArrayWindowToVector(samples, name, begin, count);
  // An offset at or past the end leaves no sample to read, which the core
  // answers with a zero-padded frame rather than a refusal.
  if (count != 0) {
    validate_offline_audio_samples(name, window.data(), count, begin);
  }
  return Audio::from_vector(std::move(window), sample_rate);
}

std::vector<float> loadValidatedInterleaved(const char* name, val samples, int channels,
                                            int sample_rate, size_t* frames) {
  if (channels <= 0) {
    throw WasmRangeError("channels must be an integer in [1, 2147483647]");
  }
  std::vector<float> data = float32ArrayToVector(samples, name);
  validate_offline_audio_input(name, data.data(), data.size(), sample_rate);
  if (data.size() % static_cast<size_t>(channels) != 0) {
    throw WasmRangeError("interleaved sample count must be a whole number of frames");
  }
  if (frames != nullptr) *frames = data.size() / static_cast<size_t>(channels);
  return data;
}

// Int32 sibling of float32ArrayToVector. Used where a JS Int32Array carries
// integer sample indices (e.g. remix interval boundaries) that must not be
// round-tripped through float32 — values above 2^24 lose precision as float.
// The typed_memory_view<int32_t> wraps the destination vector's storage so the
// single boundary crossing (view.set(arr)) copies the raw 32-bit integers.
std::vector<int32_t> int32ArrayToVector(val arr, const char* subject) {
  requireTypedOrPlainArray(arr, subject, "Int32Array", "an");
  const size_t n = budgetedLength(arr, subject, "length");
  std::vector<int32_t> result(n);
  if (n == 0) return result;
  val view = val(typed_memory_view(n, result.data()));
  view.call<void>("set", arr);
  return result;
}

bool isUint8ArrayView(const val& value) {
  if (!val::global("ArrayBuffer").call<bool>("isView", value)) return false;
  const val object = val::global("Object");
  const val typed_array_prototype =
      object.call<val>("getPrototypeOf", val::global("Uint8Array")["prototype"]);
  const val descriptor = object.call<val>("getOwnPropertyDescriptor", typed_array_prototype,
                                          val::global("Symbol")["toStringTag"]);
  const val tag_getter = descriptor["get"];
  // A DataView is a view with no typed-array tag, so the getter answers undefined.
  const val tag = tag_getter.call<val>("call", value);
  return tag.isString() && tag.as<std::string>() == "Uint8Array";
}

std::vector<uint8_t> uint8ArrayToVector(val arr, const char* subject) {
  if (!isUint8ArrayView(arr) && !isPlainArray(arr)) {
    throw WasmTypeError(std::string(subject) + " must be a Uint8Array");
  }
  // A plain array has no byteLength; its length is its byte count.
  const size_t n = budgetedLength(arr, subject, isPlainArray(arr) ? "length" : "byteLength");
  std::vector<uint8_t> result(n);
  if (n == 0) return result;
  val view = val(typed_memory_view(n, result.data()));
  view.call<void>("set", arr);
  return result;
}

std::vector<mastering::api::Param> masteringParamsFromObject(
    val object, const std::vector<std::string>& skip_keys) {
  std::vector<mastering::api::Param> params;
  if (object.isNull() || object.isUndefined()) {
    return params;
  }
  val keys = val::global("Object").call<val>("keys", object);
  const int length = keys["length"].as<int>();
  params.reserve(static_cast<size_t>(length));
  for (int index = 0; index < length; ++index) {
    std::string key = keys[index].as<std::string>();
    if (std::find(skip_keys.begin(), skip_keys.end(), key) != skip_keys.end()) continue;
    val value = object[key];
    if (value.typeOf().as<std::string>() == "number") {
      params.push_back({key, value.as<double>()});
    } else if (value.typeOf().as<std::string>() == "boolean") {
      params.push_back({key, value.as<bool>() ? 1.0 : 0.0});
    } else {
      throw WasmTypeError("mastering override '" + key + "' must be a number or boolean");
    }
  }
  return params;
}

bool hasProperty(val object, const char* key) {
  if (object.isNull() || object.isUndefined()) {
    return false;
  }
  const val value = object[key];
  return !value.isUndefined() && !value.isNull();
}

val requireTypedProperty(const val& object, const char* key, const char* subject,
                         const char* js_type, const char* article_type) {
  namespace schema = sonare::util::json::schema;
  val value = objectProperty(object, key);
  if (value.isUndefined() || value.typeOf().as<std::string>() != js_type) {
    throw WasmTypeError(
        schema::refusal(schema::child_path(subject, key), std::string("must be ") + article_type));
  }
  return value;
}

val objectProperty(val object, const char* key) {
  if (object.isNull() || object.isUndefined()) {
    return val::undefined();
  }
  val value = object[key];
  return value.isNull() ? val::undefined() : value;
}

namespace {

// The property readers' shared half: undefined or null reads as absent (returned
// as undefined), and any JS type other than @p type is refused by name.
val typedPropertyValue(const val& object, const char* key, const char* type,
                       const std::string& name, bool integer = false) {
  val value = objectProperty(object, key);
  if (value.isUndefined() || value.isNull()) return val::undefined();
  if (value.typeOf().as<std::string>() != type) {
    throw WasmTypeError(integer ? name + " must be an integer" : name + " must be a " + type);
  }
  return value;
}

val typedPropertyValue(const val& object, const char* key, const char* type) {
  return typedPropertyValue(object, key, type, key);
}

}  // namespace

double numberFromVal(const val& value, const char* key) {
  // isNumber() compares the JS type in place; typeOf() would build a std::string per call.
  if (!value.isNumber()) {
    throw WasmTypeError(std::string(key) + " must be a number");
  }
  return value.as<double>();
}

double integerNumberFromVal(const val& value, const char* key) {
  if (!value.isNumber()) {
    throw WasmTypeError(std::string(key) + " must be an integer");
  }
  return value.as<double>();
}

float floatProperty(val object, const char* key, float default_value, const std::string& at) {
  const std::string name = elementField(at, key);
  val value = typedPropertyValue(object, key, "number", name);
  return value.isUndefined() ? default_value : checkedFloatFromVal(value, name.c_str());
}

float domainFloatFromVal(const val& value, const char* key) {
  return sonare::util::check::saturated_float(numberFromVal(value, key));
}

float domainFloatProperty(val object, const char* key, float default_value) {
  val value = typedPropertyValue(object, key, "number");
  if (value.isUndefined()) return default_value;
  return domainFloatFromVal(value, key);
}

float domainFloatProperty(val object, const char* key, float default_value,
                          const sonare::util::check::NumericDomain& domain, const std::string& at) {
  const std::string subject = elementField(at, key);
  const val value = typedPropertyValue(object, key, "number", subject,
                                       domain.kind == sonare::util::check::NumberKind::Integer);
  if (value.isUndefined()) return default_value;
  return domainNumberFromVal<float>(value, wasmCString(subject, key), domain);
}

float floatOption(val object, const char* key, float default_value) {
  val value = objectProperty(object, key);
  if (value.isUndefined()) return default_value;
  // Type first, and refused rather than substituted: the substitution below is
  // the field's documented "no measurement" spelling for a NON-FINITE number,
  // and a wrong-typed value is not that. Answering both with the default made a
  // numeric string read as an omitted field on one surface and as the number on
  // the other.
  if (!value.isNumber()) {
    throw WasmTypeError(std::string(key) + " must be a number");
  }
  // Read as double, because as<float>() turns a finite value the float cannot
  // hold into an infinity, which then takes the substitution below -- the field
  // beside this one refuses that same value by name.
  const double number = numberFromVal(value, key);
  if (std::isfinite(number) &&
      std::abs(number) > static_cast<double>(std::numeric_limits<float>::max())) {
    throw WasmRangeError(std::string(key) + " must be finite and in [-3.4028235e38, 3.4028235e38]");
  }
  return std::isfinite(number) ? static_cast<float>(number) : default_value;
}

// Shared by every integer narrowing below: only the range differs between them.
// Truncation is the same silent value change as saturation from the other end --
// 31.5 separates on 31, and anything in (-1, 0) lands on the 0 that most of
// these fields read as "keep the default".
void requireIntegral(double number, const char* key) {
  if (number != std::trunc(number)) {
    throw WasmRangeError(std::string(key) + " must be an integer");
  }
}

namespace {

// The unsigned narrowings share a [0, max] range on top of that, so they share
// the whole body and pass their own bound.
double checkedUnsignedNumber(const val& value, const char* key, double max) {
  const double number = integerNumberFromVal(value, key);
  if (!std::isfinite(number) || number != std::trunc(number) || number < 0.0 || number > max) {
    throw WasmRangeError(std::string(key) + " must be an integer in [0, " +
                         std::to_string(static_cast<long long>(max)) + "]");
  }
  return number;
}

}  // namespace

int checkedIntFromVal(const val& value, const char* key) {
  // val::as<int>() SATURATES out of range, so 2^31, 2^40, 3e9 and 4294967295 all
  // arrive as INT_MAX and pass every downstream guard that only asks for a
  // positive value -- four distinct caller mistakes becoming one plausible
  // number. The positional embind path escapes this by accident rather than by
  // design: a declared int parameter WRAPS, so the same inputs land non-positive
  // and the existing guards reject them. Rejecting here is what makes the two
  // agree; widening the positional path to match the saturating one would look
  // consistent and remove the only range check this surface has.
  const double number = integerNumberFromVal(value, key);
  // One text for a non-finite, fractional or out-of-range value, as the Node integer reader.
  if (!std::isfinite(number) || number != std::trunc(number) ||
      number < static_cast<double>(std::numeric_limits<int>::min()) ||
      number > static_cast<double>(std::numeric_limits<int>::max())) {
    throw WasmRangeError(std::string(key) + " must be an integer in [-2147483648, 2147483647]");
  }
  return static_cast<int>(number);
}

int wholeHertzSampleRateFromVal(const val& value) {
  const double sample_rate = integerNumberFromVal(value, "sampleRate");
  if (!sonare::is_supported_sample_rate(sample_rate)) {
    throw WasmRangeError("sampleRate " +
                         sonare::util::refusal::integer_range_predicate(
                             sonare::kMinAudioSampleRate, sonare::kMaxAudioSampleRate));
  }
  return static_cast<int>(sample_rate);
}

int sampleRateFromVal(const val& value) {
  const double sample_rate = integerNumberFromVal(value, "sampleRate");
  if (!(std::floor(sample_rate) == sample_rate &&
        sample_rate >= static_cast<double>(std::numeric_limits<int>::min()) &&
        sample_rate <= static_cast<double>(std::numeric_limits<int>::max()))) {
    throw WasmRangeError("sampleRate " +
                         sonare::util::refusal::integer_range_predicate(
                             sonare::kMinAudioSampleRate, sonare::kMaxAudioSampleRate));
  }
  return static_cast<int>(sample_rate);
}

int resynthesisHopFromVal(const val& value) {
  const int hop_length = checkedIntFromVal(value, "hopLength");
  if (hop_length < 0) throw WasmRangeError("hopLength must be an integer in [1, 2147483647]");
  return hop_length;
}

int checkedMidiNoteFromVal(const val& note) {
  if (!note.isNumber()) {
    throw WasmTypeError("note must be an integer");
  }
  const int note_number = checkedIntFromVal(note, "note");
  if (const char* error = sonare::midi::live_push_note_error(0, 0, note_number, 0)) {
    throw WasmRangeError(error);
  }
  return note_number;
}

Mode modeFromVal(const val& value, const char* what) {
  if (value.isString()) {
    const std::string name = value.as<std::string>();
    for (int ordinal = static_cast<int>(Mode::Major); ordinal <= static_cast<int>(Mode::Locrian);
         ++ordinal) {
      if (name == mode_name(static_cast<Mode>(ordinal))) return static_cast<Mode>(ordinal);
    }
    throw WasmRangeError(std::string(what) + " is not a mode name: '" + name + "'");
  }
  const int ordinal = checkedIntFromVal(value, what);
  if (ordinal < static_cast<int>(Mode::Major) || ordinal > static_cast<int>(Mode::Locrian)) {
    throw WasmRangeError(std::string(what) + " must be a mode name or an ordinal in [0, 6]");
  }
  return static_cast<Mode>(ordinal);
}

int intProperty(val object, const char* key, int default_value) {
  val value = typedPropertyValue(object, key, "number", key, true);
  return value.isUndefined() ? default_value : checkedIntFromVal(value, key);
}

int sampleRateProperty(val object, int default_value) {
  val value = typedPropertyValue(object, "sampleRate", "number", "sampleRate", true);
  return value.isUndefined() ? default_value : sampleRateFromVal(value);
}

int intInRangeOrAbsentProperty(val object, const char* key, int lo, int hi, int absent,
                               const std::string& at) {
  const std::string name = elementField(at, key);
  val value = typedPropertyValue(object, key, "number", name, true);
  if (value.isUndefined()) return absent;
  const double number = value.as<double>();
  if (!(number >= lo) || number > hi || std::floor(number) != number) {
    throw WasmRangeError(name + " must be an integer in [" + std::to_string(lo) + ", " +
                         std::to_string(hi) + "], or omitted");
  }
  return static_cast<int>(number);
}

uint32_t checkedUintFromVal(const val& value, const char* key) {
  return static_cast<uint32_t>(
      checkedUnsignedNumber(value, key, static_cast<double>(std::numeric_limits<uint32_t>::max())));
}

std::size_t checkedSizeTFromVal(const val& value, const char* key) {
  if (!value.isNumber()) {
    throw WasmTypeError(std::string(key) + " must be an integer");
  }
  return sizeTFromNumber(value.as<double>(), key);
}

std::size_t sizeTFromNumber(double number, const char* key) {
  constexpr double kMaxSafeInteger = 9007199254740991.0;
  const double max_size_t = static_cast<double>(std::numeric_limits<std::size_t>::max());
  if (!std::isfinite(number) || std::trunc(number) != number || number < 0.0 ||
      number > kMaxSafeInteger || number > max_size_t) {
    throw WasmRangeError(std::string(key) +
                         " must be a finite non-negative integer no greater than "
                         "Number.MAX_SAFE_INTEGER or the native size_t maximum");
  }
  return static_cast<std::size_t>(number);
}

uint32_t uintProperty(val object, const char* key, uint32_t default_value, const std::string& at) {
  const std::string name = elementField(at, key);
  val value = typedPropertyValue(object, key, "number", name, true);
  return value.isUndefined() ? default_value : checkedUintFromVal(value, name.c_str());
}

uint32_t checkedWordFromVal(const val& value, const char* key) {
  static constexpr double kSignedMin = -2147483648.0;   // -2^31
  static constexpr double kUnsignedMax = 4294967295.0;  // 2^32 - 1
  const double number = integerNumberFromVal(value, key);
  if (!std::isfinite(number) || number < kSignedMin || number > kUnsignedMax ||
      std::floor(number) != number) {
    throw WasmRangeError(std::string(key) + " must be an integer in [-2147483648, 4294967295]");
  }
  return number < 0.0 ? static_cast<uint32_t>(static_cast<int64_t>(number))
                      : static_cast<uint32_t>(number);
}

uint32_t wordProperty(val object, const char* key, uint32_t default_value) {
  val value = typedPropertyValue(object, key, "number", key, true);
  return value.isUndefined() ? default_value : checkedWordFromVal(value, key);
}

uint8_t checkedByteFromVal(const val& value, const char* key) {
  return static_cast<uint8_t>(
      checkedUnsignedNumber(value, key, static_cast<double>(std::numeric_limits<uint8_t>::max())));
}

uint16_t checkedUint16FromVal(const val& value, const char* key) {
  return static_cast<uint16_t>(
      checkedUnsignedNumber(value, key, static_cast<double>(std::numeric_limits<uint16_t>::max())));
}

uint8_t byteProperty(val object, const char* key, uint8_t default_value, const std::string& at) {
  const std::string name = elementField(at, key);
  val value = typedPropertyValue(object, key, "number", name, true);
  return value.isUndefined() ? default_value : checkedByteFromVal(value, name.c_str());
}

int64_t checkedInt64FromVal(const val& value, const char* key) {
  // The safe-integer range: past it a JS number no longer names one integer.
  constexpr double kMaxSafeInteger = 9007199254740991.0;
  const double number = integerNumberFromVal(value, key);
  if (!std::isfinite(number) || number != std::trunc(number) || number < -kMaxSafeInteger ||
      number > kMaxSafeInteger) {
    throw WasmRangeError(std::string(key) +
                         " must be an integer in [-9007199254740991, 9007199254740991]");
  }
  return static_cast<int64_t>(number);
}

uint64_t checkedDecimalUint64FromVal(const val& value, const char* key) {
  const std::string message = std::string(key) + " must be a decimal uint64 string";
  if (value.typeOf().as<std::string>() != "string") {
    throw WasmTypeError(message);
  }
  const std::string text = value.as<std::string>();
  uint64_t result = 0;
  if (text.size() > 1 && text.front() == '0') {
    throw WasmRangeError(message);
  }
  const auto parsed = std::from_chars(text.data(), text.data() + text.size(), result, 10);
  if (text.empty() || parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size()) {
    throw WasmRangeError(message);
  }
  return result;
}

uint64_t decimalUint64Property(val object, const char* key, uint64_t default_value) {
  val value = typedPropertyValue(object, key, "string");
  return value.isUndefined() ? default_value : checkedDecimalUint64FromVal(value, key);
}

int64_t renderFrameFromVal(const val& value) {
  if (value.isUndefined()) return -1;
  const int64_t frame = checkedInt64FromVal(value, "renderFrame");
  if (frame < 0) {
    throw WasmRangeError(
        "renderFrame must be an integer of at least 0 (omit it to apply immediately)");
  }
  return frame;
}

int64_t int64Property(val object, const char* key, int64_t default_value) {
  val value = typedPropertyValue(object, key, "number", key, true);
  return value.isUndefined() ? default_value : checkedInt64FromVal(value, key);
}

float checkedFloatFromVal(const val& value, const char* key) {
  const double number = numberFromVal(value, key);
  if (!std::isfinite(number) ||
      std::abs(number) > static_cast<double>(std::numeric_limits<float>::max())) {
    throw WasmRangeError(std::string(key) + " must be finite and in [-3.4028235e38, 3.4028235e38]");
  }
  return static_cast<float>(number);
}

double checkedDoubleFromVal(const val& value, const char* key) {
  // No narrowing to do -- double is what a JS number already is -- so finiteness
  // is the whole check. Every field reading through this today is also checked
  // by the site that reads it; the check is here so a field added to one of
  // those bags is covered without someone having to repeat it.
  const double number = numberFromVal(value, key);
  if (!std::isfinite(number)) {
    throw WasmRangeError(std::string(key) + " must be finite");
  }
  return number;
}

val requiredElementObject(const val& list, std::size_t index, const char* list_name) {
  val element = list[index];
  if (element.isNull() || element.typeOf().as<std::string>() != "object") {
    throw WasmTypeError(elementAt(list_name, index) + " must be an object");
  }
  return element;
}

double requiredDomainDoubleProperty(const val& object, const char* key, const std::string& at) {
  const val value = objectProperty(object, key);
  if (!value.isNumber()) throw WasmTypeError(elementField(at, key) + " must be a number");
  return value.as<double>();
}

val requiredNumberElementProperty(const val& object, const char* key, const std::string& at) {
  const val value = objectProperty(object, key);
  if (!value.isNumber()) throw WasmTypeError(elementField(at, key) + " must be a number");
  return value;
}

val requiredDomainIntProperty(const val& object, const char* key, const std::string& at) {
  const val value = objectProperty(object, key);
  if (!value.isNumber()) throw WasmTypeError(elementField(at, key) + " must be an integer");
  return value;
}

std::string requiredStringElementProperty(const val& object, const char* key,
                                          const std::string& at) {
  const val value = objectProperty(object, key);
  if (!value.isString()) throw WasmTypeError(elementField(at, key) + " must be a string");
  return stringFromVal(value, elementField(at, key).c_str());
}

double optionalDomainDoubleProperty(const val& object, const char* key, double fallback,
                                    const std::string& at) {
  return objectProperty(object, key).isUndefined() ? fallback
                                                   : requiredDomainDoubleProperty(object, key, at);
}

double doubleProperty(val object, const char* key, double default_value) {
  val value = typedPropertyValue(object, key, "number");
  return value.isUndefined() ? default_value : checkedDoubleFromVal(value, key);
}

int builtinWaveformFromVal(const val& value) {
  // One rejection for both spellings, matching the C ABI. The first invalid
  // ordinal is 4 -- what an off-by-one or a 1-based mirror emits -- so the
  // numeric path has to be checked at the edge of the range, not out at some
  // implausible number.
  static const char* kExpected = "' (expected sine, saw, sawtooth, square, or triangle)";
  const std::string type = value.typeOf().as<std::string>();
  if (type == "string") {
    const std::string name = value.as<std::string>();
    const int mapped = sonare_synth_builtin_waveform_from_name(wasmCString(name, "waveform"));
    if (mapped < 0) {
      throw WasmRangeError("Unknown synth waveform: '" + name + kExpected);
    }
    return mapped;
  }
  // A wrong TYPE is out of domain too, and letting it through would put the two
  // surfaces back out of step: the addon's typed read rejects a boolean, while
  // val::as<double>() would coerce true to 1 and render a saw.
  if (type != "number") {
    throw WasmTypeError("Unknown synth waveform: '" + type + kExpected);
  }
  const int ordinal = checkedIntFromVal(value, "waveform");
  if (ordinal < SONARE_SYNTH_WAVEFORM_SINE || ordinal > SONARE_SYNTH_WAVEFORM_TRIANGLE) {
    throw WasmRangeError("Unknown synth waveform: '" + std::to_string(ordinal) + kExpected);
  }
  return ordinal;
}

bool boolProperty(val object, const char* key, bool default_value, const std::string& at) {
  val value = typedPropertyValue(object, key, "boolean", elementField(at, key));
  return value.isUndefined() ? default_value : value.as<bool>();
}

int gsEfxRealizationProperty(val object, const char* key) {
  val value = typedPropertyValue(object, key, "string");
  if (value.isUndefined()) return 0;
  const std::string name = value.as<std::string>();
  if (name == "modern") return 0;
  if (name == "classic") return 1;
  throw WasmRangeError(std::string(key) + " must be 'modern' or 'classic', got '" + name + "'");
}

std::string stringFromVal(const val& value, const char* key) {
  if (!value.isString()) throw WasmTypeError(std::string(key) + " must be a string");
  std::string text = value.as<std::string>();
  wasmRefuseEmbeddedNul(text, key);
  return text;
}

std::string stringProperty(val object, const char* key, const std::string& default_value) {
  val value = typedPropertyValue(object, key, "string");
  if (value.isUndefined()) return default_value;
  std::string text = value.as<std::string>();
  wasmRefuseEmbeddedNul(text, key);
  return text;
}

std::optional<float> optionalNumber(const val& v, const char* key) {
  if (v.isUndefined() || v.isNull()) return std::nullopt;
  if (!v.isNumber()) {
    throw WasmTypeError(std::string(key) + " must be a number");
  }
  return checkedFloatFromVal(v, key);
}

double domainCheckedNumber(const val& value, const char* key,
                           const sonare::util::check::NumericDomain& domain, bool float_target) {
  if (!value.isNumber()) {
    throw WasmTypeError(std::string(key) + (domain.kind == sonare::util::check::NumberKind::Integer
                                                ? " must be an integer"
                                                : " must be a number"));
  }
  const double number = value.as<double>();
  try {
    // A written value never means "not given", so the domain's sentinel is refused here.
    sonare::util::check::within(number, sonare::util::check::given_domain(domain), key);
    if (float_target) sonare::util::check::within(number, sonare::util::check::float_domain(), key);
  } catch (const sonare::SonareParameterRefusal& refusal) {
    throw refusal.as_caller_spelled();
  }
  return number;
}

int formedIntFromVal(const val& value, const char* key,
                     const sonare::util::check::NumericDomain& domain, IntegerForm form) {
  if (!value.isNumber()) {
    throw WasmTypeError(std::string(key) + " must be an integer");
  }
  const double number = value.as<double>();
  const auto lo = static_cast<long long>(*domain.lo);
  const auto hi = static_cast<long long>(*domain.hi);
  try {
    // Outside the bounds (a fraction or a NaN included) the refusal states the form's own text.
    if (!sonare::util::check::in_domain(number, domain)) {
      throw sonare::SonareParameterRefusal::predicate(
          ErrorCode::InvalidParameter, key,
          form == IntegerForm::Even ? sonare::util::refusal::even_integer_predicate(lo, hi)
                                    : sonare::util::refusal::power_of_two_predicate(lo, hi));
    }
    if (form == IntegerForm::Even) {
      sonare::util::check::even_within(static_cast<long long>(number), domain, key);
    } else {
      sonare::util::check::power_of_two_within(static_cast<long long>(number), domain, key);
    }
  } catch (const sonare::SonareParameterRefusal& refusal) {
    throw refusal.as_caller_spelled();
  }
  return static_cast<int>(number);
}

std::optional<float> optionalDomainNumber(const val& v, const char* key) {
  if (v.isUndefined() || v.isNull()) return std::nullopt;
  return domainFloatFromVal(v, key);
}

std::optional<bool> optionalBool(const val& v, const char* key) {
  if (v.isUndefined() || v.isNull()) return std::nullopt;
  if (!v.isTrue() && !v.isFalse()) {
    throw WasmTypeError(std::string(key) + " must be a boolean");
  }
  return v.as<bool>();
}

bool callbackGiven(const val& callback, const char* key) {
  if (callback.isUndefined() || callback.isNull()) return false;
  if (callback.typeOf().as<std::string>() != "function") {
    throw WasmTypeError(std::string(key) + " must be a function");
  }
  return true;
}

bool cancelCallbackRequested(const val& callback) {
  if (callback.isNull() || callback.isUndefined()) return false;
  const val outcome = callback();
  return outcome.isTrue();
}

int requireMatchedLength(const val& first, const char* first_subject, const val& second,
                         const char* second_subject, WasmLengthReader read_length,
                         bool require_non_zero) {
  const std::size_t first_length = read_length(first, first_subject);
  const std::size_t second_length = read_length(second, second_subject);
  const std::string pair = std::string(first_subject) + " and " + second_subject;
  if (first_length != second_length) {
    throw WasmRangeError(pair + " must have the same length");
  }
  if (require_non_zero && first_length == 0) {
    throw WasmRangeError(pair + " must not be empty");
  }
  return static_cast<int>(first_length);
}

void requireEnumOrdinal(int value, int count, const char* subject) {
  if (value < 0 || value >= count) {
    throw WasmRangeError(std::string(subject) + " must be a name or an ordinal in [0, " +
                         std::to_string(count) + ")");
  }
}

void requireIntegerInRange(int value, int lo, int hi, const char* subject) {
  if (value < lo || value > hi) {
    throw WasmRangeError(std::string(subject) + " must be an integer in [" + std::to_string(lo) +
                         ", " + std::to_string(hi) + "]");
  }
}

#endif  // __EMSCRIPTEN__
