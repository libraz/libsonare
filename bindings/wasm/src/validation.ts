import { OMIT_FOR_POSITIVE_DEFAULT } from './internal/default_refusal.js';
import {
  assertDeclaredKeys,
  type Respelled,
  refuse,
  refuseType,
  refuseUnknownKey,
} from './internal/entry.js';
import { requireListBudget } from './internal/list_budget.js';
import { AUDIO_SAMPLE_RATE_DOMAIN } from './internal/numeric_domains.js';
import { requireOneOf } from './internal/one_of.js';
import { isAbsent, isNonArrayObject, isPlainRecord, UINT32_MAX } from './internal/value_guards.js';
import type { Matrix2D } from './public_types.js';
import { REQUEST_SHAPES, type RequestFn, type RequestShape } from './request_keys.js';

/** The options of request `R` in the positional form `(samples, sampleRate, options)`. */
export type OptionsOf<R> = Omit<R, 'samples' | 'sampleRate'>;

/**
 * Offline-analysis sample-rate bounds, mirroring the C++ core limits
 * (`sonare::kMinAudioSampleRate` / `kMaxAudioSampleRate` in `core/audio.h`).
 * Every guarded WASM entry point rejects the same out-of-range rates the C ABI,
 * Node, and Python surfaces do.
 */
export const MIN_AUDIO_SAMPLE_RATE = AUDIO_SAMPLE_RATE_DOMAIN[0];
export const MAX_AUDIO_SAMPLE_RATE = AUDIO_SAMPLE_RATE_DOMAIN[1];

function assertNonEmptySamples(samples: ArrayLike<number>, argName = 'samples'): void {
  if (samples.length === 0) {
    throw refuse(`${argName} must be a non-empty buffer`);
  }
}

function assertFiniteSamples(
  samples: ArrayLike<number>,
  validate: boolean,
  argName = 'samples',
): void {
  if (!validate) {
    return;
  }
  for (let i = 0; i < samples.length; i++) {
    const v = samples[i] as number;
    if (!Number.isFinite(v)) {
      throw refuse(`${argName} contains a non-finite sample at index ${i}`);
    }
  }
}

/** A non-audio array (a feature matrix's data): each element finite, the first offender named by index. */
export function assertFiniteValues(values: ArrayLike<number>, argName: string): void {
  for (let i = 0; i < values.length; i++) {
    if (!Number.isFinite(values[i] as number)) {
      throw refuse(`${argName} contains a non-finite sample at index ${i}`);
    }
  }
}

export function assertSamples(
  samples: ArrayLike<number>,
  validate: boolean,
  argName = 'samples',
): void {
  assertNonEmptySamples(samples, argName);
  assertFiniteSamples(samples, validate, argName);
}

/**
 * `assertSamples` restricted to the span a windowed entry point actually reads.
 *
 * The emptiness check still covers the whole buffer, and the reported index is
 * the absolute one, so the message keeps naming the sample the caller passed.
 * What narrows is the scan: a windowed call refuses a non-finite sample inside
 * its frame and is indifferent to one outside it, which is the contract the C
 * ABI states and the cost model it promises -- per call the scan is bounded by
 * the frame, not by the length of the buffer being polled.
 */
export function assertSamplesInWindow(
  samples: ArrayLike<number>,
  validate: boolean,
  windowStart: number,
  windowLength: number,
  argName = 'samples',
): void {
  assertNonEmptySamples(samples, argName);
  if (!validate) {
    return;
  }
  // Floored and ceiled before use: a fractional offset is refused by the layer
  // that owns it, but an index of 100.5 reads `undefined` out of the buffer and
  // would be reported here as a non-finite sample that is not there.
  const start = Math.min(Math.max(Math.floor(windowStart), 0), samples.length);
  const stop = Math.min(start + Math.max(Math.ceil(windowLength), 0), samples.length);
  for (let i = start; i < stop; i++) {
    const v = samples[i] as number;
    if (!Number.isFinite(v)) {
      throw refuse(`${argName} contains a non-finite sample at index ${i}`);
    }
  }
}

export function assertFiniteScalar(value: number, argName: string): void {
  if (typeof value !== 'number') {
    throw refuseType(`${argName} must be a number`);
  }
  if (!Number.isFinite(value)) {
    throw refuse(`${argName} must be finite`);
  }
}

/** {@link assertFiniteScalar} plus a floor of zero, for a quantity that is a magnitude. */
export function assertNonNegativeScalar(value: number, argName: string): void {
  if (typeof value !== 'number') {
    throw refuseType(`${argName} must be a number`);
  }
  if (!(Number.isFinite(value) && value >= 0)) {
    throw refuse(`${argName} must be finite and at least 0`);
  }
}

/** A scalar the native layer reads as a float; only the type is checked, so NaN and infinities pass through. */
export function assertNumber(value: unknown, argName: string): void {
  if (typeof value !== 'number') {
    throw refuseType(`${argName} must be a number`);
  }
}

/** Keep the C zero sentinel for an omitted Nyquist edge from accepting a written zero. */
export function assertOptionalFmaxNotZero(value: unknown): void {
  if (isAbsent(value)) {
    return;
  }
  assertNumber(value, 'fmaxHz');
  if (typeof value === 'number' && Math.fround(value) === 0) {
    throw refuse(`fmaxHz ${OMIT_FOR_POSITIVE_DEFAULT}`);
  }
}

const FLOAT32_MAX = 3.4028234663852886e38;

/** A scalar native reads as a float: `TypeError` unless a number, `RangeError` unless finite and within the 32-bit float range. */
export function assertFloatValue(value: unknown, argName: string): void {
  if (typeof value !== 'number') {
    throw refuseType(`${argName} must be a number`);
  }
  if (!Number.isFinite(value) || Math.abs(value) > FLOAT32_MAX) {
    throw refuse(`${argName} must be finite and in [-3.4028235e38, 3.4028235e38]`);
  }
}

/** {@link assertFloatValue} plus a floor: strictly positive. */
export function assertPositiveFloatValue(value: unknown, argName: string): void {
  if (typeof value === 'number' && !(Number.isFinite(value) && value > 0)) {
    throw refuse(`${argName} must be finite and greater than 0`);
  }
  assertFloatValue(value, argName);
}

/** {@link assertFloatValue} plus a floor of zero. */
export function assertNonNegativeFloatValue(value: unknown, argName: string): void {
  if (typeof value === 'number' && !(Number.isFinite(value) && value >= 0)) {
    throw refuse(`${argName} must be finite and at least 0`);
  }
  assertFloatValue(value, argName);
}

/** {@link assertFloatValue} over every entry of `fields`, each named by its key. */
export function assertFloatFields(fields: Record<string, unknown>): void {
  for (const [name, value] of Object.entries(fields)) {
    assertFloatValue(value, name);
  }
}

/** A frequency band: each given bound is a positive float; their order is the core's to refuse. Absent (`undefined` / `null`) is skipped. */
export function assertFrequencyBounds(
  min: unknown,
  max: unknown,
  minName: string,
  maxName: string,
): void {
  const hasMin = !isAbsent(min);
  const hasMax = !isAbsent(max);
  if (hasMin) {
    assertPositiveFloatValue(min, minName);
  }
  if (hasMax) {
    assertPositiveFloatValue(max, maxName);
  }
}

/**
 * A sample rate: `TypeError` unless a number, `RangeError` unless an integer
 * inside the supported range (NaN, infinities, fractions, zero and negatives
 * included), stated as the interval either way.
 */
export function assertSampleRate(sampleRate: unknown, argName = 'sampleRate'): void {
  assertIntegerType(sampleRate, argName);
  assertSampleRateRange(sampleRate, argName);
}

function assertSampleRateRange(sampleRate: number, argName = 'sampleRate'): void {
  assertIntegerRange(sampleRate, argName, MIN_AUDIO_SAMPLE_RATE, MAX_AUDIO_SAMPLE_RATE);
}

/**
 * The preflight every one-shot taking samples and a sample rate runs before it
 * touches the native layer: a wrong-typed argument is a `TypeError` naming it,
 * and empty or non-finite audio and an out-of-range rate are a `RangeError`.
 *
 * A stereo or
 * paired entry point calls this once per buffer, naming each through `argName`.
 */
export function assertAudioInput(
  samples: unknown,
  sampleRate: unknown,
  options: object = {},
  argName = 'samples',
): void {
  assertFloat32Array(samples, argName);
  assertSampleRate(sampleRate as number);
  assertSamples(samples, (options as { scanFinite?: boolean }).scanFinite !== false, argName);
}

/**
 * The type half of {@link assertAudioInput}: a wrong-typed `samples` or `sampleRate` is a
 * `TypeError`. An entry with further top-level fields runs this and their type checks first, so
 * a shape refusal outranks the audio-domain `RangeError`.
 */
export function assertAudioInputShape(samples: unknown, sampleRate: unknown): void {
  assertFloat32Array(samples, 'samples');
  assertIntegerType(sampleRate, 'sampleRate');
}

/** {@link assertAudioInput} for an entry point that takes no sample rate. */
export function assertAudioSamples(
  samples: unknown,
  options: object = {},
  argName = 'samples',
  allowEmpty = false,
): void {
  assertFloat32Array(samples, argName);
  if (!allowEmpty) {
    assertNonEmptySamples(samples, argName);
  }
  assertFiniteSamples(samples, (options as { scanFinite?: boolean }).scanFinite !== false, argName);
}

/** A `Float32Array` argument; anything else is a `TypeError` naming the field. */
export function assertFloat32Array(value: unknown, argName: string): asserts value is Float32Array {
  if (!(value instanceof Float32Array)) {
    throw refuseType(`${argName} must be a Float32Array`);
  }
}

/** {@link assertAudioInput} over a list of equal-rate channel planes. */
export function assertAudioChannels(
  channels: unknown,
  sampleRate: unknown,
  options: object = {},
  argName = 'channels',
): void {
  if (!Array.isArray(channels)) {
    throw refuseType(`${argName} must be an array of Float32Array`);
  }
  requireListBudget(channels, argName);
  if (channels.length === 0) {
    throw refuse(`${argName} must not be empty`);
  }
  channels.forEach((channel, i) => {
    assertAudioInput(channel, sampleRate, options, `${argName}[${i}]`);
  });
}

/** A boolean argument the native layer reads positionally; anything else is a `TypeError`, never a truthy coercion. */
export function requireBoolean(value: unknown, argName: string): boolean {
  if (typeof value !== 'boolean') {
    throw refuseType(`${argName} must be a boolean`);
  }
  return value;
}

/** An optional boolean: `undefined` and `null` take the fallback, any other non-boolean is a `TypeError`. */
export function optionalBoolean(value: unknown, argName: string, fallback: boolean): boolean {
  return isAbsent(value) ? fallback : requireBoolean(value, argName);
}

/** A string argument the native layer reads through embind; anything else is a `TypeError`, never a raw `BindingError`. */
export function assertString(value: unknown, argName: string): void {
  if (typeof value !== 'string') {
    throw refuseType(`${argName} must be a string`);
  }
}

/** An optional string: `undefined` and `null` take the fallback, any other non-string is a `TypeError`. */
export function optionalString(value: unknown, argName: string, fallback: string): string {
  if (isAbsent(value)) {
    return fallback;
  }
  assertString(value, argName);
  return value as string;
}

/** Validate and retain the public Audio.fromBuffer construction contract. */
export function validateAudioBuffer(samples: Float32Array, sampleRate: number): void {
  assertSamples(samples, true);
  assertSampleRate(sampleRate);
}

/** Bounds of the native `int` every embind argument below is narrowed into. */
export const C_INT_MIN = -2147483648;
export const C_INT_MAX = 2147483647;

/**
 * Reject an argument embind's declared-`int` narrowing would wrap.
 *
 * A positional embind parameter declared `int` WRAPS rather than saturates, so
 * a kernel of `2 ** 32` arrives as 0 and `2 ** 32 + 1` as 1 — both values the
 * native guards accept, so the call succeeds having separated on a setting the
 * caller never asked for. (The options-object path narrows through
 * `checkedIntFromVal`, which refuses the same inputs in the module; this is the
 * positional path's equivalent.)
 *
 * Reported as a `RangeError`, like every refused argument: the check pre-empts a
 * native refusal the caller would have received had the narrowing not wrapped the
 * value into the accepted domain first.
 */
export function assertInt32(value: unknown, argName: string): asserts value is number {
  assertBoundedInteger(value, argName, C_INT_MIN, C_INT_MAX);
}

/**
 * Check both HPSS kernels before embind narrows them.
 *
 * Parity, positivity and the ceiling stay the core's to enforce, and it names
 * the median filter that rejected the value. What cannot be deferred is the
 * narrowing itself: a wrapped kernel arrives as a legal one and separates on it.
 *
 * These two arrive POSITIONALLY, so they never pass through the options-bag
 * reader and inherit none of its checks. That is what separates this from
 * {@link assertPercussiveSeparation}, which duplicates a reader check to improve
 * a message; here there is no reader to duplicate.
 */
export function assertHpssKernels(kernelHarmonic: number, kernelPercussive: number): void {
  assertInt32(kernelHarmonic, 'kernelHarmonic');
  assertInt32(kernelPercussive, 'kernelPercussive');
}

/**
 * Percussive-event separation fields, as the request objects carry them.
 */
export interface PercussiveSeparationFields {
  nFft?: number;
  hopLength?: number;
  hpssKernelHarmonic?: number;
  hpssKernelPercussive?: number;
}

/**
 * Check the percussive-event separation's framing and kernels for integrality.
 *
 * All four fields reach the module through one options-bag reader, which
 * refuses a fractional value itself, so this is the diagnostic rather than the
 * guarantee. Each field is checked here for its type and the 0 sentinel only: the
 * reader refuses every other value in the field's domain text, which a 32-bit
 * range check here would pre-empt.
 *
 * The fields are iterated rather than named at each call site so a new one is
 * visible here. Absence means the default, so an omitted field is not resolved.
 */
export function assertPercussiveSeparation(options: PercussiveSeparationFields): void {
  const fields = ['nFft', 'hopLength', 'hpssKernelHarmonic', 'hpssKernelPercussive'] as const;
  for (const field of fields) {
    const value = options[field];
    if (value !== undefined) {
      // 0 is the native default, so an explicit 0 would separate on it while reporting success.
      if (value === 0) {
        throw refuse(`${field} must not be 0; omit it for the library value`);
      }
      // The native reader refuses any other value in the field's own domain text.
      assertIntegerType(value, field);
    }
  }
}

/** Integer strictly greater than zero, up to the native `int` ceiling. */
export function assertPositiveInteger(value: unknown, argName: string): asserts value is number {
  assertBoundedInteger(value, argName, 1, C_INT_MAX);
}

/** The constant-Q family's largest hop, in samples; the core states the same bound. */
export const CQT_MAX_HOP_LENGTH = 65536;

/** A constant-Q hop: an integer in `[1, CQT_MAX_HOP_LENGTH]`. */
export function assertCqtHopLength(value: unknown): asserts value is number {
  assertBoundedInteger(value, 'hopLength', 1, CQT_MAX_HOP_LENGTH);
}

/**
 * Split "not an integer" into the two mistakes it can be: `TypeError` when the
 * value is not a `number` at all, `RangeError` when it is a number but not an
 * integer in `[min, max]` (the native `int` by default) -- the right-type,
 * wrong-domain half, which always states the domain.
 *
 * `Number.isInteger` alone answers both, which is why a single check reads as
 * sufficient; what it cannot do is say which one happened, and a caller can act
 * only on the mistake they made. The classes are the contract on this surface,
 * so a sibling argument in the same call must not report a fraction differently
 * from this one.
 */
export function assertIntegerValue(
  value: unknown,
  argName: string,
  min = C_INT_MIN,
  max = C_INT_MAX,
): asserts value is number {
  assertBoundedInteger(value, argName, min, max);
}

/** Even integer in `[min, max]`, for an FFT-style size where only parity matters. */
export function assertEvenIntegerAtLeast(
  value: unknown,
  argName: string,
  min: number,
  max: number,
): asserts value is number {
  // Range and parity are separate refusals: 2 ** 31 is already even, so telling
  // its caller the value must be even names a property it has.
  assertBoundedInteger(value, argName, min, max);
  if (value % 2 !== 0) {
    throw refuse(`${argName} must be an even integer in [${min}, ${max}]`);
  }
}

/**
 * An integer in `[min, max]`: `TypeError` "must be an integer" unless a number, by type alone;
 * `RangeError` stating the interval for any other number outside it (fractions and NaN included).
 */
export function assertBoundedInteger(
  value: unknown,
  argName: string,
  min: number,
  max: number,
): asserts value is number {
  assertIntegerType(value, argName);
  assertIntegerRange(value, argName, min, max);
}

/** An integer-valued argument: `TypeError` "must be an integer" unless a number; the domain is the caller's. */
export function assertIntegerType(value: unknown, argName: string): asserts value is number {
  if (typeof value !== 'number') {
    throw refuseType(`${argName} must be an integer`);
  }
}

function assertIntegerRange(value: number, argName: string, min: number, max: number): void {
  if (!Number.isInteger(value) || value < min || value > max) {
    throw refuse(`${argName} must be an integer in [${min}, ${max}]`);
  }
}

/** The core's largest retune grain, in samples. */
const MAX_RETUNE_GRAIN_SAMPLES = 8192;

/**
 * A given retune grain: `TypeError` "must be an integer" unless a number; `RangeError` for 0, since absence is the
 * automatic grain, and for anything but a multiple of 4 in `[4, 8192]` (the hop is a quarter).
 */
export function assertRetuneGrain(value: unknown, argName: string): void {
  if (typeof value !== 'number') {
    throw refuseType(`${argName} must be an integer`);
  }
  if (value === 0) {
    throw refuse(`${argName} must not be 0; omit it for the automatic grain`);
  }
  if (
    !Number.isInteger(value) ||
    value % 4 !== 0 ||
    value < 4 ||
    value > MAX_RETUNE_GRAIN_SAMPLES
  ) {
    throw refuse(`${argName} must be a multiple of 4 in [4, ${MAX_RETUNE_GRAIN_SAMPLES}]`);
  }
}

export function assertU7(value: number, argName: string): number {
  assertBoundedInteger(value, argName, 0, 127);
  return value;
}

export function assertNibble(value: number, argName: string): number {
  assertBoundedInteger(value, argName, 0, 15);
  return value;
}

/** A count that may be zero: `TypeError` unless a number, `RangeError` unless a non-negative safe integer. */
export function assertNonNegativeSafeInteger(value: number, argName: string): void {
  assertBoundedInteger(value, argName, 0, Number.MAX_SAFE_INTEGER);
}

export function assertU32(value: number, argName: string): void {
  assertBoundedInteger(value, argName, 0, UINT32_MAX);
}

/**
 * Convert a caller-supplied index array to `Int32Array`, refusing any element
 * the conversion would change rather than folding it.
 *
 * `Int32Array.from(values, Math.trunc)` turns the sample index `1000.7` into
 * `1000` and `2 ** 31` into `-2 ** 31`. The C ABI takes `const int*`, so both
 * arrive as values nothing downstream can separate from ones the caller chose.
 * An `Int32Array` is returned as-is: its elements are already exact.
 */
export function toInt32Array(values: Int32Array | ArrayLike<number>, argName: string): Int32Array {
  if (values instanceof Int32Array) {
    return values;
  }
  if (
    values === null ||
    typeof values !== 'object' ||
    !Number.isInteger((values as ArrayLike<number>).length) ||
    (values as ArrayLike<number>).length < 0
  ) {
    throw refuseType(`${argName} must be an Int32Array or an array of numbers`);
  }
  requireListBudget(values, argName);
  const out = new Int32Array(values.length);
  for (let i = 0; i < values.length; i++) {
    const element = values[i];
    // The class says whether the entry was the wrong type or the wrong domain.
    assertInt32(element as number, `${argName}[${i}]`);
    out[i] = element as number;
  }
  return out;
}

export function assertInterleavedSamples(
  samples: ArrayLike<number>,
  channels: number,
  validate: boolean,
): void {
  assertAudioSamples(samples, { scanFinite: validate });
  assertPositiveInteger(channels, 'channels');
  if (samples.length % channels !== 0) {
    throw refuse(`samples length must be a multiple of channels`);
  }
}

/**
 * Convert a time in seconds to the nearest whole sample at `sampleRate`.
 *
 * Refuses a non-finite time, and one too large for the result to stay an exact
 * JS integer.
 */
export function secondsToSampleCount(seconds: number, sampleRate: number, argName: string): number {
  if (typeof seconds !== 'number') {
    throw refuseType(`${argName} must be a number`);
  }
  assertFiniteScalar(seconds, argName);
  const samples = Math.round(seconds * sampleRate);
  if (!Number.isSafeInteger(samples)) {
    throw refuse(
      `${argName} must be at most ${Number.MAX_SAFE_INTEGER} samples in magnitude at ${sampleRate} Hz`,
    );
  }
  return samples;
}

/** How {@link resolveSampleBound} treats the sign of the value it resolves. */
export type SampleBoundSign = 'non-negative' | 'signed';

/** {@link resolveSampleBound} for a bound the call cannot do without: neither spelling is a `TypeError`. */
export function requireSampleBound(
  sampleValue: number | null | undefined,
  secValue: number | null | undefined,
  sampleRate: number,
  sampleName: string,
  secName: string,
  sign: SampleBoundSign = 'non-negative',
): SampleBound & { readonly value: number } {
  requireOneOf([sampleName, secName], [!isAbsent(sampleValue), !isAbsent(secValue)]);
  return resolveSampleBound(
    sampleValue,
    secValue,
    sampleRate,
    sampleName,
    secName,
    sign,
  ) as SampleBound & { readonly value: number };
}

/** A sample bound read from its samples or seconds spelling, with the respelling its refusal needs. */
export interface SampleBound {
  /** The bound in samples, or undefined when neither spelling was given. */
  readonly value: number | undefined;
  /** `{ [sampleName]: { name: secName, scale: sampleRate } }` when seconds were given, else empty. */
  readonly respelled: Respelled;
}

/**
 * Resolve one time bound that is spelled either in samples or in seconds.
 *
 * Returns the declaration both the conversion and the refusal's respelling
 * read: the value, and the respelling that names the seconds spelling when it
 * was the one given.
 *
 * `undefined` / `null` on both spellings is absence, and the value is
 * `undefined` so the caller applies its own default (an end bound's default is
 * the end of the signal). Giving both spellings is refused by name. A position
 * is `'non-negative'`; a displacement (a time offset, which may move a note
 * earlier) is `'signed'`. A negative value is refused, never read as "absent".
 * `subject` is the name the native layer refuses the bound under, when it is not
 * `sampleName` (a request path such as `punch.endSample` over a bare `endSample`).
 */
export function resolveSampleBound(
  sampleValue: number | null | undefined,
  secValue: number | null | undefined,
  sampleRate: number,
  sampleName: string,
  secName: string,
  sign: SampleBoundSign = 'non-negative',
  subject: string = sampleName,
): SampleBound {
  const hasSample = !isAbsent(sampleValue);
  const hasSec = !isAbsent(secValue);
  if (!hasSample && !hasSec) {
    return { value: undefined, respelled: {} };
  }
  requireOneOf([sampleName, secName], [hasSample, hasSec]);
  const respelled: Respelled = hasSec
    ? { [subject]: { name: secName, scale: sampleRate } }
    : subject !== sampleName
      ? { [subject]: { name: sampleName, scale: 1 } }
      : {};
  const value = hasSec
    ? secondsToSampleCount(secValue as number, sampleRate, secName)
    : (sampleValue as number);
  const name = hasSec ? secName : sampleName;
  // A non-number or non-finite sample value is left for the native layer to refuse by name.
  if (typeof value !== 'number' || (!hasSec && !Number.isFinite(value))) {
    return { value, respelled };
  }
  if (sign === 'non-negative' && value < 0) {
    throw refuse(`${name} must be at least 0`);
  }
  return { value: value === 0 ? 0 : value, respelled };
}

/** The C ABI spelling of "absent" for the optional numeric parameters that use `-1` for it. */
const C_ABSENT = -1;

/**
 * Map an optional numeric argument onto the C value: absence (`undefined` /
 * `null`) is the C ABI's `-1` "not given", and an explicit negative or
 * non-finite value is refused rather than read as the same thing.
 */
export function resolveOptionalNonNegative(
  value: number | null | undefined,
  argName: string,
): number {
  if (isAbsent(value)) {
    return C_ABSENT;
  }
  if (typeof value !== 'number') {
    throw refuseType(`${argName} must be a number`);
  }
  if (!(Number.isFinite(value) && value >= 0)) {
    throw refuse(`${argName} must be finite and at least 0; omit it for the default`);
  }
  return value;
}

/**
 * Map an optional engine `renderFrame` onto the C value: absence is "immediate"
 * (-1), and a negative frame is refused rather than read as the same thing.
 */
export function resolveRenderFrame(renderFrame: number | null | undefined): number {
  if (isAbsent(renderFrame)) {
    return C_ABSENT;
  }
  if (typeof renderFrame !== 'number') {
    throw refuseType(`renderFrame must be an integer`);
  }
  if (!(Number.isFinite(renderFrame) && renderFrame >= 0)) {
    throw refuse(`renderFrame must be finite and at least 0; omit it to apply immediately`);
  }
  return renderFrame;
}

/**
 * Refuses a request key the entry point does not declare, and a key of a nested
 * options object it forwards to native code that the options do not declare. A
 * declared key whose value is `undefined` is absent, as everywhere else. A key
 * that belongs to a nested object is pointed at its field.
 */
export function assertKnownRequestKeys(requestName: RequestFn, request: object): void {
  const shape: RequestShape = REQUEST_SHAPES[requestName];
  for (const key of Object.keys(request)) {
    if (shape.keys.includes(key)) {
      continue;
    }
    const owner = Object.entries({ ...shape.nested, ...shape.hints }).find(([, keys]) =>
      keys.includes(key),
    );
    throw refuseUnknownKey(key, shape.keys, owner && `${owner[0]}.${key}`);
  }
  for (const [field, keys] of Object.entries(shape.nested ?? {})) {
    const value = (request as Record<string, unknown>)[field];
    // A nested field is one object, or an array whose elements each carry the declared keys.
    const list: readonly unknown[] = Array.isArray(value) ? value : [value];
    if (Array.isArray(value)) {
      requireListBudget(value, field);
    }
    for (let i = 0; i < list.length; i++) {
      const item = list[i];
      const path = Array.isArray(value) ? `${field}[${i}]` : field;
      if (!isNonArrayObject(item)) {
        continue;
      }
      assertDeclaredKeys(item, keys, path);
    }
  }
}

/** The request fields a positional `(samples, sampleRate, options?)` call passes by position. */
const POSITIONAL_KEYS = ['samples', 'sampleRate'];

/** The keys an options bag may carry: the request's, less the ones passed by position. */
function bagKeys(keys: readonly string[]): string[] {
  return keys.filter((key) => !POSITIONAL_KEYS.includes(key));
}

/**
 * The options bag of a positional overload, which becomes part of the request
 * the entry point reads: it declares the same keys as the request form, and a
 * key outside them is refused by name rather than dropped.
 */
export function optionsBag<T extends object>(requestName: RequestFn, options: T): T {
  const shape: RequestShape = REQUEST_SHAPES[requestName];
  for (const key of Object.keys(options ?? {})) {
    if (!shape.keys.includes(key)) {
      throw refuseUnknownKey(key, bagKeys(shape.keys));
    }
  }
  return options;
}

/**
 * The request-object form of a positional entry point: its first argument is
 * either the audio buffer or a request, so anything else (null, a number, an
 * array, another typed array) is a wrong-typed buffer and is reported as one,
 * naming the field, instead of failing on a property read. An entry point that
 * takes only a request (`requestOnly`) reports the request itself instead. A
 * request carrying a key the entry point does not declare is refused by name.
 */
export function requestObject<T>(
  requestName: RequestFn,
  value: T,
  argName = 'samples',
  requestOnly = false,
): T {
  if (!isPlainRecord(value)) {
    if (requestOnly) {
      throw refuseType(`request must be an object`);
    }
    assertAudioSamples(value, {}, argName);
    return value;
  }
  assertKnownRequestKeys(requestName, value);
  return value;
}

/** Builds a {@link Matrix2D} from a native flat buffer and its dimensions. */
export function toMatrix2D(data: Float32Array, rows: number, cols: number): Matrix2D {
  return { data, rows, cols };
}

/** Builds a {@link Matrix2D} whose cols are read back from the buffer native returned, given its row count. */
export function toMatrix2DByRows(data: Float32Array, rows: number): Matrix2D {
  return { data, rows, cols: rows > 0 ? data.length / rows : 0 };
}

/**
 * Checks a caller-supplied {@link Matrix2D}: `TypeError` unless an object with a
 * `Float32Array` `data` and integer `rows` / `cols`, `RangeError` for a
 * non-positive dimension, a `data` length other than `rows * cols`, or (unless
 * `validate` is `false`) a NaN or infinity. With `dimensionsInNative`, this checks
 * only the object and data shape. Native code validates the dimensions and their product.
 */
export function assertMatrix2D(
  value: unknown,
  argName: string,
  validate = true,
  dimensionsInNative = false,
): Matrix2D {
  if (!isNonArrayObject(value)) {
    throw refuseType(`${argName} must be a Matrix2D`);
  }
  const m = value as Partial<Matrix2D>;
  if (!(m.data instanceof Float32Array)) {
    throw refuseType(`${argName}.data must be a Float32Array`);
  }
  if (dimensionsInNative) {
    return m as Matrix2D;
  }
  assertPositiveInteger(m.rows as number, `${argName}.rows`);
  assertPositiveInteger(m.cols as number, `${argName}.cols`);
  const expected = (m.rows as number) * (m.cols as number);
  if (m.data.length !== expected) {
    throw refuse(`${argName}.data length must equal rows * cols`);
  }
  if (validate) {
    assertFiniteValues(m.data, `${argName}.data`);
  }
  return m as Matrix2D;
}

/**
 * A closed string set: `TypeError` unless a string, `RangeError` for a string
 * outside `tokens`. Absent (`undefined` / `null`) takes `fallback`.
 */
export function requireToken<T extends string>(
  value: unknown,
  argName: string,
  tokens: readonly T[],
  fallback: T,
): T {
  return optionalToken(value, argName, tokens) ?? fallback;
}

/** A member of a closed string set: `TypeError` unless a string, `RangeError` for an unknown token. */
export function assertClosedToken<T extends string>(
  value: unknown,
  allowed: readonly T[],
  argName: string,
): asserts value is T {
  if (typeof value !== 'string') {
    throw refuseType(`${argName} must be one of ${allowed.join(', ')}`);
  }
  if (!(allowed as readonly string[]).includes(value)) {
    throw refuse(`${argName} must be one of ${allowed.join(', ')}`);
  }
}

/** {@link requireToken} for a field whose default the library owns: absent stays `undefined`. */
export function optionalToken<T extends string>(
  value: unknown,
  argName: string,
  tokens: readonly T[],
): T | undefined {
  if (isAbsent(value)) {
    return undefined;
  }
  assertClosedToken(value, tokens, argName);
  return value;
}

/** `estimateTuning` / `pitchTuning` report a semitone fraction (librosa mirrors); the JS surface speaks cents. */
export function tuningCentsFromNative(semitoneFraction: number): number {
  return semitoneFraction * 100;
}

/** A request carrying audio plus the rate it was recorded at. */
interface SampleRequest {
  samples: Float32Array;
  sampleRate: number;
}

function assertNoExtraArguments(args: readonly unknown[], from: number): void {
  for (let i = from; i < args.length; i++) {
    if (args[i] !== undefined) {
      throw refuseType(`unexpected argument after the request object`);
    }
  }
}

/**
 * Normalises the two accepted call forms of a one-shot over audio into one
 * request: `(request)` and `(samples, sampleRate, options?)`.
 *
 * Throws `TypeError` for a wrong-typed argument, a missing `sampleRate`, an
 * extra argument after a request object, an unknown key, or `samples` /
 * `sampleRate` repeated inside `options`; `RangeError` for an out-of-domain
 * sample rate or audio. The caller states the request type it expects.
 */
export function sampleOneShot<R extends SampleRequest>(
  requestName: RequestFn,
  args: readonly unknown[],
  checkShape?: (request: R) => void,
): R {
  const first = args[0];
  let request: Record<string, unknown>;
  if (first instanceof Float32Array || !isPlainRecord(first)) {
    if (args.length > 3) {
      throw refuseType(`expected (samples, sampleRate, options?)`);
    }
    const options = args[2] ?? {};
    if (!isPlainRecord(options)) {
      throw refuseType(`options must be an object`);
    }
    for (const key of POSITIONAL_KEYS) {
      if (Object.keys(options).includes(key)) {
        throw refuseUnknownKey(key, bagKeys(REQUEST_SHAPES[requestName].keys));
      }
    }
    optionsBag(requestName, options);
    request = { ...options, samples: first, sampleRate: args[1] };
  } else {
    assertNoExtraArguments(args, 1);
    assertKnownRequestKeys(requestName, first);
    request = first;
  }
  // Percussive entries also accept plain arrays and convert them after normalization.
  const samples = request.samples;
  const acceptsSampleArray =
    requestName === 'extractPercussiveEvents' || requestName === 'renderPercussiveEvents';
  if (!acceptsSampleArray || !Array.isArray(samples)) {
    assertFloat32Array(samples, 'samples');
  }
  const sampleRate = request.sampleRate;
  assertIntegerType(sampleRate, 'sampleRate');
  const normalized = request as unknown as R;
  checkShape?.(normalized);
  assertSampleRateRange(sampleRate);
  return normalized;
}

/**
 * Normalises a one-shot that takes no audio: exactly one request object. Throws
 * `TypeError` for any other first argument, an extra argument, or an unknown key.
 */
export function requestOnly<R extends object>(requestName: RequestFn, args: readonly unknown[]): R {
  const request = args[0];
  if (!isPlainRecord(request)) {
    throw refuseType(`request must be an object`);
  }
  assertNoExtraArguments(args, 1);
  assertKnownRequestKeys(requestName, request);
  return request as R;
}

/** Refuse a surround pan field outside its range; the engine and mixer never clamp it. */
export function assertSurroundPan(pan: {
  azimuth?: number;
  divergence?: number;
  lfe?: number;
}): void {
  const check = (name: 'azimuth' | 'divergence' | 'lfe', min: number, max: number): void => {
    const value = pan[name];
    if (isAbsent(value)) {
      return;
    }
    if (typeof value !== 'number') {
      throw refuseType(`${name} must be a number`);
    }
    if (!(value >= min && value <= max)) {
      throw refuse(`${name} must be finite and in [${min}, ${max}]`);
    }
  };
  check('azimuth', -180, 180);
  check('divergence', 0, 1);
  check('lfe', 0, 1);
}
