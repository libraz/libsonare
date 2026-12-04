import {
  chordChromaMethodValue,
  chordQualityOrdinal,
  convertAnalysisResult,
  convertChordAnalysisResult,
  convertKeyCandidate,
  genreHintValue,
  keyModeName,
  keyModeOrdinal,
  keyModeValues,
  keyProfileValue,
  pitchClassOrdinal,
} from './analysis_helpers.js';
import { ErrorCode, SonareError } from './errors.js';
import { assertDeclaredKeys, codedError, refuse, refuseType, withEntry } from './internal/entry.js';
import { requireListBudget } from './internal/list_budget.js';
import { sampleNeed, withHeapNeed, withMonoHeap } from './internal/memory_budget.js';
import { withRespelled } from './internal/respell.js';
import { isAbsent } from './internal/value_guards.js';
import { getSonareModule } from './module_state.js';
import type {
  AcousticOptions,
  AcousticResult,
  AnalysisResult,
  AnalyzeBpmOptions,
  AnalyzeDynamicsOptions,
  AnalyzeRhythmOptions,
  AnalyzeTimbreOptions,
  BeatObservations,
  BpmCandidate,
  Chord,
  ChordAnalysisResult,
  ChordDetectionOptions,
  ChordFunction,
  ChordFunctionsInput,
  ChordFunctionsKey,
  DynamicsResult,
  FunctionalChord,
  GrooveType,
  KeyCandidate,
  KeyDetection,
  KeyDetectionOptions,
  KeyMode,
  MeterEstimate,
  PitchClass,
  RhythmResult,
  RirResult,
  RoomEstimateOptions,
  RoomEstimateResult,
  RoomGeometry,
  RoomMorphOptions,
  RoomMorphResult,
  RoomMorphStereoResult,
  RoomPlacement,
  SynthesizeRirRequest,
  TimbreResult,
} from './public_types.js';
import type { ProgressCallback, WasmAcousticResult } from './sonare.js';
import type { OptionsOf } from './validation.js';
import {
  assertAudioInput,
  assertFloatFields,
  assertFloatValue,
  assertFrequencyBounds,
  assertNonNegativeSafeInteger,
  assertNumber,
  assertSampleRate,
  assertU32,
  optionalBoolean,
  requestObject,
  requestOnly,
  sampleOneShot,
} from './validation.js';

/** The tuning argument the module reads: cents, or `'auto'` (absent or `'auto'`). */
function nativeTuning(cents: number | 'auto' | undefined | null): number | 'auto' {
  if (isAbsent(cents) || cents === 'auto') {
    return 'auto';
  }
  if (typeof cents !== 'number') {
    throw refuseType("tuningCents must be a number or 'auto'");
  }
  return cents;
}

type NamedSelectors<T> = Omit<T, 'materialPreset' | 'mode'> & {
  materialPreset?: number;
  mode?: number;
};

/** Fields whose 0 the core reads as "use the library default": absent is the default, 0 is refused. */
const ZERO_IS_DEFAULT_FIELDS = [
  'mixingTimeMs',
  'maxSec',
  'aspectHintLw',
  'aspectHintLh',
  'referenceAbsorption',
  'nOctaveBands',
  'minDecayDb',
  'noiseFloorMarginDb',
] as const;

/** Room fields that are integer-valued: a wrong type is refused as "must be an integer". */
const ROOM_INTEGER_FIELDS: readonly string[] = ['nOctaveBands', 'seed'];

/** Reads the room fields of one call: `undefined` and `null` are absent, a non-number is a `TypeError`. */
function optionalRoomNumber(options: object, field: string): number | undefined {
  const value = (options as Record<string, unknown>)[field];
  if (isAbsent(value)) {
    return undefined;
  }
  if (typeof value !== 'number') {
    throw refuseType(
      `${field} must be ${ROOM_INTEGER_FIELDS.includes(field) ? 'an integer' : 'a number'}`,
    );
  }
  return value;
}

/** The coordinates of a room placement. */
const PLACEMENT_KEYS = ['x', 'y', 'z'];

/** A placement the caller gave, checked; absent (`undefined` / `null`) stays `undefined`. */
function checkedPlacement(
  name: 'source' | 'listener',
  placement: unknown,
): RoomPlacement | undefined {
  if (isAbsent(placement)) {
    return undefined;
  }
  if (typeof placement !== 'object') {
    throw refuseType(`${name} must be an object with x, y and z`);
  }
  assertDeclaredKeys(placement, PLACEMENT_KEYS, name);
  const { x, y, z } = placement as Record<string, unknown>;
  assertFloatValue(x, `${name}.x`);
  assertFloatValue(y, `${name}.y`);
  assertFloatValue(z, `${name}.z`);
  return { x, y, z } as RoomPlacement;
}

/**
 * Turns the public room options into the module's: the `materialPreset` and
 * `mode` names become their integer values (a number is refused), a `source` /
 * `listener` is checked, and an explicit 0 on a zero-means-default field is refused. The names are the core's,
 * read from the module so no second table exists here.
 */
function nativeRoomOptions<T extends object>(options: T): NamedSelectors<T> {
  const resolved: Record<string, unknown> = { ...(options as Record<string, unknown>) };
  for (const field of ZERO_IS_DEFAULT_FIELDS) {
    const value = optionalRoomNumber(options, field);
    if (value === 0) {
      throw refuse(`${field} must not be 0; omit it for the default`);
    }
  }
  const seed = optionalRoomNumber(options, 'seed');
  if (seed !== undefined) {
    assertU32(seed, 'seed');
  }
  for (const field of ['bandAbsorption', 'bandScattering'] as const) {
    const bands = (options as Record<string, unknown>)[field];
    if (!isAbsent(bands) && !(bands instanceof Float32Array) && !Array.isArray(bands)) {
      throw refuseType(`${field} must be a Float32Array or number[]`);
    }
  }
  for (const name of ['source', 'listener'] as const) {
    const placement = checkedPlacement(name, (options as Record<string, unknown>)[name]);
    delete resolved[name];
    if (placement !== undefined) {
      resolved[name] = placement;
    }
  }
  const { materialPreset, mode } = options as { materialPreset?: unknown; mode?: unknown };
  // null is absent, as it is for every option; the native reader never sees it.
  delete resolved.materialPreset;
  delete resolved.mode;
  if (!isAbsent(materialPreset) || !isAbsent(mode)) {
    const tables = getSonareModule().acousticSelectorNames();
    const resolve = (key: 'materialPreset' | 'mode', value: unknown) => {
      const names = tables[key];
      if (typeof value !== 'string') {
        throw refuseType(`${key} must be one of ${names.join(', ')}`);
      }
      const index = names.indexOf(value);
      if (index < 0) {
        throw refuse(`${key} must be one of ${names.join(', ')}`);
      }
      return index;
    };
    if (!isAbsent(materialPreset)) {
      resolved.materialPreset = resolve('materialPreset', materialPreset);
    }
    if (!isAbsent(mode)) {
      resolved.mode = resolve('mode', mode);
    }
  }
  return resolved as NamedSelectors<T>;
}

/** Runs a room call whose refusal of its arguments is a `RangeError`, whatever layer refused. */
function refusingInvalidGeometry<T>(call: () => T): T {
  try {
    return call();
  } catch (error) {
    if (error instanceof SonareError && error.code === ErrorCode.InvalidParameter) {
      throw refuse(`${error.message}`);
    }
    throw error;
  }
}

/** The audio and its sample rate, which every one-shot over samples takes. */
interface SampleInput {
  /** Mono audio samples. */
  samples: Float32Array;
  /** Sample rate in Hz, an integer in `[8000, 384000]`; there is no default. */
  sampleRate: number;
}

/** Tempo search range shared by {@link detectBpm} and {@link detectBeats}. */
export interface TempoRangeOptions {
  /** Lowest tempo searched, in BPM; default 60. Finite and positive, below `bpmMax`; a `RangeError` otherwise. */
  bpmMin?: number;
  /**
   * Highest tempo searched, in BPM; default 200. Finite and positive, above `bpmMin`; a
   * `RangeError` otherwise. A range other than the default is searched as given, and the
   * unconstrained estimate is preferred when it lies inside it.
   */
  bpmMax?: number;
}

/** The search range as given, checked as one pair; an omitted bound is left for the module to fill with the library default. */
function tempoRange(request: TempoRangeOptions): [number | undefined, number | undefined] {
  assertFrequencyBounds(request.bpmMin, request.bpmMax, 'bpmMin', 'bpmMax');
  return [request.bpmMin, request.bpmMax];
}

/** Canonical request form for {@link detectBpm}. */
export interface DetectBpmRequest extends SampleInput, TempoRangeOptions {}

/** Canonical request form for {@link detectBeats}. */
export interface DetectBeatsRequest extends SampleInput, TempoRangeOptions {}

/** Canonical request form for {@link detectDownbeats}. */
export interface DetectDownbeatsRequest extends SampleInput {}

/** Peak-picking configuration for {@link detectOnsets}. */
export interface OnsetDetectOptions {
  /** FFT window in samples. Default `2048`. */
  nFft?: number;
  /** Hop length in samples. Default `512`. */
  hopLength?: number;
  /** Positive peak-picking threshold on the onset envelope. Omit for adaptive detection. */
  threshold?: number;
  /** Frames before a peak over which it must be the maximum. Default `1`. */
  preMax?: number;
  /** Frames after a peak over which it must be the maximum. Default `1`. */
  postMax?: number;
  /** Frames before a peak averaged for the local mean. Default `3`. */
  preAvg?: number;
  /** Frames after a peak averaged for the local mean. Default `4`. */
  postAvg?: number;
  /** Offset added to the local mean, in onset-envelope units. Default `0.06`. */
  delta?: number;
  /** Minimum frames between consecutive onsets. Default `1`. */
  wait?: number;
  /** Move each onset back to the preceding envelope minimum. Default `false`. */
  backtrack?: boolean;
  /** Frames searched backwards when `backtrack` is set. Default `10`. */
  backtrackRange?: number;
}
/** Request for {@link detectOnsets}. */
export interface DetectOnsetsRequest extends SampleInput, OnsetDetectOptions {}

/** Canonical request form for key detection functions. */
export interface DetectKeyRequest extends SampleInput, KeyDetectionOptions {}
/** Request for {@link detectKeyCandidates}. */
export interface DetectKeyCandidatesRequest extends SampleInput, KeyDetectionOptions {}

/** Canonical request form for chord detection. */
export interface DetectChordsRequest extends SampleInput, ChordDetectionOptions {}

/** Canonical request form for functional chord analysis. */
export interface ChordFunctionalAnalysisRequest extends DetectChordsRequest {
  /** Pitch class 0-11, e.g. {@link detectKey}'s `root`. */
  keyRoot: PitchClass;
  /** Mode name (`'major'`, `'minor'`, ...); defaults to `'major'`. */
  keyMode?: KeyMode;
}

/** Canonical request form for labelling known chords with their function in a key. */
export interface ChordFunctionsRequest<T extends ChordFunctionsInput = Chord> {
  /** `detectChords`' timed result or its `chords` array, or the same shape built by hand. */
  chords:
    | readonly T[]
    | {
        /** The chords, in time order. */
        chords: readonly T[];
      };
  /** Key the chords are labelled against. */
  key: ChordFunctionsKey;
}

/** Canonical request form for impulse-response analysis. */
export interface AnalyzeImpulseResponseRequest extends SampleInput {
  /** Octave bands; default 6. */
  nOctaveBands?: number;
  /** Minimum decay range in dB for a valid RT60 fit; default 30. */
  minDecayDb?: number;
}

/** Canonical request form for acoustic analysis. */
export interface DetectAcousticRequest extends SampleInput, AcousticOptions {}

/** Canonical request form for equivalent-room estimation. */
export interface EstimateRoomRequest extends SampleInput, RoomEstimateOptions {}

/** The room fields of an estimate that {@link roomGeometryFromEstimate} reads. */
export type RoomGeometryEstimate = Pick<RoomEstimateResult, 'lengthM' | 'widthM' | 'heightM'> & {
  /** Per-band absorption coefficients of the estimated room. */
  bandAbsorption?: Float32Array | number[];
};

/** Canonical request form for {@link roomGeometryFromEstimate}. */
export interface RoomGeometryFromEstimateRequest {
  /** The room estimate to read the geometry from. */
  estimate: RoomGeometryEstimate;
  /** Replaces the source placement scaled into the estimated room. */
  source?: RoomPlacement;
  /** Replaces the listener placement scaled into the estimated room. */
  listener?: RoomPlacement;
}

/** Canonical request form for room-reverb morphing. */
export interface RoomMorphRequest extends SampleInput, RoomMorphOptions {}

/** Canonical request form for stereo room-reverb morphing. */
export interface RoomMorphStereoRequest extends RoomMorphOptions {
  /** Left channel samples. */
  left: Float32Array;
  /** Right channel samples; same length as `left`. */
  right: Float32Array;
  /** Sample rate in Hz, an integer in `[8000, 384000]`; there is no default. */
  sampleRate: number;
  /** Receiver spacing in metres, in (0, 4]; omitted = 0.5. */
  receiverSpacingM?: number;
}

/** Canonical request forms for detailed music-analysis APIs. */
export interface AnalyzeBpmRequest extends SampleInput, AnalyzeBpmOptions {}
/** Request for {@link analyzeRhythm}. */
export interface AnalyzeRhythmRequest extends SampleInput, AnalyzeRhythmOptions {}
/** Request for {@link analyzeDynamics}. */
export interface AnalyzeDynamicsRequest extends SampleInput, AnalyzeDynamicsOptions {}
/** Request for {@link analyzeTimbre}. */
export interface AnalyzeTimbreRequest extends SampleInput, AnalyzeTimbreOptions {}

// ============================================================================
// Quick API (High-level Analysis)
// ============================================================================

/**
 * Detect BPM from audio samples.
 *
 * @param request - Mono `samples`, `sampleRate` in Hz, an integer in `[8000, 384000]`, and the
 *   optional BPM search range; or pass `(samples, sampleRate, options?)`.
 * @returns Detected BPM, or `undefined` when no tempo is found (silence)
 * @throws {TypeError} when `sampleRate` is missing or not a number
 * @throws {RangeError} on empty or non-finite audio, or an out-of-range rate
 */
export function detectBpm(request: DetectBpmRequest): number | undefined;
export function detectBpm(
  samples: Float32Array,
  sampleRate: number,
  options?: OptionsOf<DetectBpmRequest>,
): number | undefined;
export function detectBpm(...args: unknown[]): number | undefined {
  return withEntry('detectBpm', () => {
    const request = sampleOneShot<DetectBpmRequest>('detectBpm', args);
    assertAudioInput(request.samples, request.sampleRate, request);
    const [bpmMin, bpmMax] = tempoRange(request);
    return withMonoHeap(request.samples, request.sampleRate, 1, () =>
      getSonareModule().detectBpm(request.samples, request.sampleRate, bpmMin, bpmMax),
    );
  });
}

/**
 * Detect musical key from audio samples.
 *
 * The tuning is measured from the audio unless `tuningCents` says otherwise: a
 * value in cents in `[-50, 50)` (0 reads concert A440), or `'auto'`. The result
 * reports the tuning used.
 *
 * @param request - Mono `samples`, `sampleRate` in Hz, an integer in `[8000, 384000]`,
 *   `tuningCents` and the other optional key-detection settings; or pass
 *   `(samples, sampleRate, options?)`.
 * @returns Detected key and the tuning its chroma was built with
 * @throws {TypeError} on a wrong-typed field or a missing `sampleRate`
 * @throws {RangeError} on an unknown `profile`, `modes` or `genreHint` token, or audio out of domain
 */
export function detectKey(request: DetectKeyRequest): KeyDetection;
export function detectKey(
  samples: Float32Array,
  sampleRate: number,
  options?: OptionsOf<DetectKeyRequest>,
): KeyDetection;
export function detectKey(...args: unknown[]): KeyDetection {
  return withEntry('detectKey', () => {
    const request = sampleOneShot<DetectKeyRequest>('detectKey', args);
    assertAudioInput(request.samples, request.sampleRate, request);
    const chromaHighPassHz = request.chromaHighPassHz ?? 80;
    assertFloatValue(chromaHighPassHz, 'chromaHighPassHz');
    const nFft = request.nFft ?? 2048;
    const hopLength = request.hopLength ?? 512;
    const useHpss = optionalBoolean(request.useHpss, 'useHpss', false);
    const loudnessWeighted = optionalBoolean(request.loudnessWeighted, 'loudnessWeighted', false);
    const modes = keyModeValues(request.modes);
    const profile = keyProfileValue(request.profile);
    const genreHint = genreHintValue(request.genreHint);
    const tuning = nativeTuning(request.tuningCents);
    const result = withMonoHeap(request.samples, request.sampleRate, 1, () =>
      getSonareModule()._detectKeyWithOptions(
        request.samples,
        request.sampleRate,
        nFft,
        hopLength,
        useHpss,
        loudnessWeighted,
        chromaHighPassHz,
        modes,
        profile,
        genreHint,
        tuning,
      ),
    );
    return {
      root: result.root as PitchClass,
      mode: keyModeName(result.mode),
      confidence: result.confidence,
      name: result.name,
      shortName: result.shortName,
      tuningCents: result.tuningCents,
    };
  });
}

/**
 * Detect the ranked key candidates of an audio buffer.
 *
 * @throws {TypeError} on a wrong-typed field or a missing `sampleRate`
 * @throws {RangeError} on an unknown `profile`, `modes` or `genreHint` token, or audio out of domain
 */
export function detectKeyCandidates(request: DetectKeyCandidatesRequest): KeyCandidate[];
export function detectKeyCandidates(
  samples: Float32Array,
  sampleRate: number,
  options?: OptionsOf<DetectKeyCandidatesRequest>,
): KeyCandidate[];
export function detectKeyCandidates(...args: unknown[]): KeyCandidate[] {
  return withEntry('detectKeyCandidates', () => {
    const request = sampleOneShot<DetectKeyCandidatesRequest>('detectKeyCandidates', args);
    assertAudioInput(request.samples, request.sampleRate, request);
    const chromaHighPassHz = request.chromaHighPassHz ?? 80;
    assertFloatValue(chromaHighPassHz, 'chromaHighPassHz');
    // The embind value marshalling returns an array whose constructor is not this
    // realm's Array; chaining .map() onto it propagates that constructor via
    // Symbol.species, leaving a result that structuredClone (and so postMessage to
    // a Worker) rejects with "could not be cloned". Array.from() re-roots it as a
    // plain Array before mapping.
    const nFft = request.nFft ?? 2048;
    const hopLength = request.hopLength ?? 512;
    const useHpss = optionalBoolean(request.useHpss, 'useHpss', false);
    const loudnessWeighted = optionalBoolean(request.loudnessWeighted, 'loudnessWeighted', false);
    const modes = keyModeValues(request.modes);
    const profile = keyProfileValue(request.profile);
    const genreHint = genreHintValue(request.genreHint);
    const tuning = nativeTuning(request.tuningCents);
    const candidates = withMonoHeap(request.samples, request.sampleRate, 1, () =>
      getSonareModule()._detectKeyCandidates(
        request.samples,
        request.sampleRate,
        nFft,
        hopLength,
        useHpss,
        loudnessWeighted,
        chromaHighPassHz,
        modes,
        profile,
        genreHint,
        tuning,
      ),
    );
    return Array.from(candidates, convertKeyCandidate);
  });
}

/**
 * Detect onset times from audio samples.
 *
 * @param request - Mono `samples`, `sampleRate` in Hz, an integer in `[8000, 384000]`, and the
 *   optional detection settings; or pass `(samples, sampleRate, options?)`.
 * @returns Array of onset times in seconds
 */
export function detectOnsets(request: DetectOnsetsRequest): Float32Array;
export function detectOnsets(
  samples: Float32Array,
  sampleRate: number,
  options?: OptionsOf<DetectOnsetsRequest>,
): Float32Array;
export function detectOnsets(...args: unknown[]): Float32Array {
  return withEntry('detectOnsets', () => {
    const request = sampleOneShot<DetectOnsetsRequest>('detectOnsets', args);
    assertAudioInput(request.samples, request.sampleRate, request);
    return withMonoHeap(request.samples, request.sampleRate, 1, () =>
      getSonareModule().detectOnsets(request.samples, request.sampleRate, request),
    );
  });
}

/**
 * Detect beat times from audio samples.
 *
 * @param request - Mono `samples`, `sampleRate` in Hz, an integer in `[8000, 384000]`, and the
 *   optional detection settings; or pass `(samples, sampleRate, options?)`.
 * @returns Array of beat times in seconds
 */
export function detectBeats(request: DetectBeatsRequest): Float32Array;
export function detectBeats(
  samples: Float32Array,
  sampleRate: number,
  options?: OptionsOf<DetectBeatsRequest>,
): Float32Array;
export function detectBeats(...args: unknown[]): Float32Array {
  return withEntry('detectBeats', () => {
    const request = sampleOneShot<DetectBeatsRequest>('detectBeats', args);
    assertAudioInput(request.samples, request.sampleRate, request);
    const [bpmMin, bpmMax] = tempoRange(request);
    return withMonoHeap(request.samples, request.sampleRate, 1, () =>
      getSonareModule().detectBeats(request.samples, request.sampleRate, bpmMin, bpmMax),
    );
  });
}

/**
 * Detect downbeat times from audio samples.
 *
 * @param request - Mono `samples`, `sampleRate` in Hz, an integer in `[8000, 384000]`, and the
 *   optional detection settings; or pass `(samples, sampleRate, options?)`.
 * @returns Array of downbeat times in seconds
 */
export function detectDownbeats(request: DetectDownbeatsRequest): Float32Array;
export function detectDownbeats(
  samples: Float32Array,
  sampleRate: number,
  options?: OptionsOf<DetectDownbeatsRequest>,
): Float32Array;
export function detectDownbeats(...args: unknown[]): Float32Array {
  return withEntry('detectDownbeats', () => {
    const request = sampleOneShot<DetectDownbeatsRequest>('detectDownbeats', args);
    assertAudioInput(request.samples, request.sampleRate, request);
    return withMonoHeap(request.samples, request.sampleRate, 1, () =>
      getSonareModule().detectDownbeats(request.samples, request.sampleRate),
    );
  });
}

/**
 * Detect chords from audio samples.
 *
 * @param request - Mono `samples`, `sampleRate` in Hz, an integer in `[8000, 384000]`, and the
 *   optional chord detection settings; or pass `(samples, sampleRate, options?)`.
 * @returns Detected chord segments
 * @throws {TypeError} on a wrong-typed field (`keyRoot` is a number, `keyMode` a name)
 * @throws {RangeError} on an out-of-domain `keyRoot`, `keyMode` or `chromaMethod`
 */
export function detectChords(request: DetectChordsRequest): ChordAnalysisResult;
export function detectChords(
  samples: Float32Array,
  sampleRate: number,
  options?: OptionsOf<DetectChordsRequest>,
): ChordAnalysisResult;
export function detectChords(...args: unknown[]): ChordAnalysisResult {
  return withEntry('detectChords', () => {
    const request = sampleOneShot<DetectChordsRequest>('detectChords', args);
    assertAudioInput(request.samples, request.sampleRate, request);
    const minDurationSec = request.minDurationSec ?? 0.3;
    const smoothingWindowSec = request.smoothingWindowSec ?? 2.0;
    assertFloatFields({ minDurationSec, smoothingWindowSec });
    const useTriadsOnly = optionalBoolean(request.useTriadsOnly, 'useTriadsOnly', true);
    const useBeatSync = optionalBoolean(request.useBeatSync, 'useBeatSync', true);
    const useHmm = optionalBoolean(request.useHmm, 'useHmm', true);
    const useKeyContext = optionalBoolean(request.useKeyContext, 'useKeyContext', false);
    const keyRoot = pitchClassOrdinal(request.keyRoot ?? 0, 'keyRoot');
    const keyMode = keyModeOrdinal(request.keyMode ?? 'major', 'keyMode');
    const detectInversions = optionalBoolean(request.detectInversions, 'detectInversions', false);
    const chromaMethod = chordChromaMethodValue(request.chromaMethod ?? 'cqt');
    const tuning = nativeTuning(request.tuningCents);
    const result = withMonoHeap(request.samples, request.sampleRate, 1, () =>
      getSonareModule().detectChords(
        request.samples,
        request.sampleRate,
        minDurationSec,
        smoothingWindowSec,
        request.threshold ?? 0.5,
        useTriadsOnly,
        request.nFft ?? 2048,
        request.hopLength ?? 512,
        useBeatSync,
        useHmm,
        request.hmmBeamWidth ?? 24,
        useKeyContext,
        keyRoot,
        keyMode,
        detectInversions,
        chromaMethod,
        tuning,
      ),
    );
    return convertChordAnalysisResult(result);
  });
}

/**
 * Label chords that are already known with their Roman numeral and harmonic
 * function in a key. Nothing is re-detected.
 *
 * `chords` is {@link detectChords}' result or its `chords` array, or the same
 * shape built by hand (only `root` and `quality` are read). `key` is
 * `{ root, mode }`, e.g. {@link detectKey}'s result. Returns the same timed
 * entries with `romanNumeral` (`'I'`, `'V7'`, `'vi'`; `'N.C.'` for an unknown chord)
 * and `function` (`'tonic'`, `'subdominant'`, `'dominant'`, `'chromatic'` for a
 * root outside the key's scale, `'none'` for an unknown chord) added. Every mode
 * other than minor reads the major scale.
 */
export function chordFunctions<T extends ChordFunctionsInput>(
  request: ChordFunctionsRequest<T>,
): FunctionalChord<T>[] {
  return withEntry('chordFunctions', () => {
    requestObject('chordFunctions', request, 'request', true);
    const { chords, key } = request;
    if (typeof key !== 'object' || key === null) {
      throw refuseType('key must be an object');
    }
    if (typeof chords !== 'object' || chords === null) {
      throw refuseType('chords must be an array or a chord analysis result');
    }
    const entries = 'chords' in chords ? chords.chords : chords;
    if (!Array.isArray(entries)) {
      throw refuseType('chords must be an array');
    }
    requireListBudget(entries, 'chords');
    // The module reads each chord's quality as its native ordinal.
    const nativeEntries = entries.map((chord, i) => {
      if (typeof chord !== 'object' || chord === null) {
        throw refuseType(`chords[${i}] must be an object`);
      }
      return {
        root: pitchClassOrdinal(chord.root, `chords[${i}].root`),
        quality: chordQualityOrdinal(chord.quality, `chords[${i}].quality`),
      };
    });
    const labels = getSonareModule().chordFunctions(
      nativeEntries,
      pitchClassOrdinal(request.key.root, 'key.root'),
      keyModeOrdinal(request.key.mode, 'key.mode'),
    );
    return entries.map((chord, i) => ({
      ...chord,
      romanNumeral: labels.roman[i],
      function: labels.functions[i] as ChordFunction,
    }));
  });
}

/**
 * Functional (Roman-numeral) harmonic analysis of the detected chord
 * progression, relative to the given key. Mirrors the C-ABI
 * `sonare_chord_functional_analysis` and the Node/Python `chordFunctionalAnalysis`.
 *
 * Runs {@link detectChords} followed by {@link chordFunctions} in the given key.
 * `options` carries the required `keyRoot` in the positional form.
 *
 * @returns The timed chord entries with `romanNumeral` (e.g. "I", "IV", "V", "vi")
 *   and `function` added
 */
export function chordFunctionalAnalysis(request: ChordFunctionalAnalysisRequest): FunctionalChord[];
export function chordFunctionalAnalysis(
  samples: Float32Array,
  sampleRate: number,
  options: OptionsOf<ChordFunctionalAnalysisRequest>,
): FunctionalChord[];
export function chordFunctionalAnalysis(...args: unknown[]): FunctionalChord[] {
  return withEntry('chordFunctionalAnalysis', () => {
    const request = sampleOneShot<ChordFunctionalAnalysisRequest>('chordFunctionalAnalysis', args);
    assertAudioInput(request.samples, request.sampleRate, request);
    const keyRoot = pitchClassOrdinal(request.keyRoot, 'keyRoot');
    const minDurationSec = request.minDurationSec ?? 0.3;
    const smoothingWindowSec = request.smoothingWindowSec ?? 2.0;
    assertFloatFields({ minDurationSec, smoothingWindowSec });
    const keyMode = keyModeOrdinal(request.keyMode ?? 'major', 'keyMode');
    const useTriadsOnly = optionalBoolean(request.useTriadsOnly, 'useTriadsOnly', true);
    const useBeatSync = optionalBoolean(request.useBeatSync, 'useBeatSync', true);
    const useHmm = optionalBoolean(request.useHmm, 'useHmm', true);
    const useKeyContext = optionalBoolean(request.useKeyContext, 'useKeyContext', false);
    const detectInversions = optionalBoolean(request.detectInversions, 'detectInversions', false);
    const chromaMethod = chordChromaMethodValue(request.chromaMethod ?? 'cqt');
    const tuning = nativeTuning(request.tuningCents);
    const analysed = withMonoHeap(request.samples, request.sampleRate, 1, () =>
      getSonareModule().chordFunctionalAnalysis(
        request.samples,
        keyRoot,
        keyMode,
        request.sampleRate,
        minDurationSec,
        smoothingWindowSec,
        request.threshold ?? 0.5,
        useTriadsOnly,
        request.nFft ?? 2048,
        request.hopLength ?? 512,
        useBeatSync,
        useHmm,
        request.hmmBeamWidth ?? 24,
        useKeyContext,
        detectInversions,
        chromaMethod,
        tuning,
      ),
    );
    return convertChordAnalysisResult(analysed).chords.map((chord, i) => ({
      ...chord,
      romanNumeral: analysed.roman[i],
      function: analysed.functions[i] as ChordFunction,
    }));
  });
}

/**
 * Options for {@link analyze}. Every field is optional and falls back to the
 * core default when omitted.
 */
export interface MusicAnalyzeOptions {
  /** FFT window in samples at 22050 Hz, rescaled to the input rate. Default `2048`. */
  nFft?: number;
  /** Hop length in samples. Default `512`. */
  hopLength?: number;
  /** Lowest tempo searched in BPM; default 60. */
  bpmMin?: number;
  /**
   * Highest tempo searched in BPM; default 200. A range other than the default is searched as
   * given, and the unconstrained estimate is preferred when it lies inside it.
   */
  bpmMax?: number;
  /** Finite, positive BPM prior that seeds beat tracking if tempo search finds none. `bpm` is
   * absent when no tempo is measured. Default `120`. */
  startBpm?: number;
  /** Detect triads only, with no seventh chords. Default `true`. */
  useTriadsOnly?: boolean;
  /** Apply harmonic-percussive separation before the chord chroma. Default `false`. */
  useHpss?: boolean;
  /** Chroma high-pass cutoff in Hz; absent = 80, 0 = no filter. */
  chromaHighPassHz?: number;
  /** Combine the chroma with a bass weighting. Default `true`. */
  useBassWeighted?: boolean;
  /** Chroma hop as a multiple of `hopLength`; larger is faster. Default `4`. */
  chromaHopMultiplier?: number;
  /** Smooth the chord sequence with a Viterbi HMM. Default `true`. */
  useChordHmm?: boolean;
  /** Bias the chord HMM transitions with the detected key. Default `false`. */
  useChordKeyContext?: boolean;
  /** Candidate beam width of the chord HMM. Default `24`. */
  chordHmmBeamWidth?: number;
  /** Estimate slash-chord bass notes. Default `false`. */
  detectChordInversions?: boolean;
  /**
   * Track a locally updated tempo prior during beat tracking (default: false).
   */
  adaptiveTempo?: boolean;
  /**
   * Length of the local tempo context in beats (default: 8). Must be positive.
   */
  tempoUpdateIntervalBeats?: number;
  /**
   * Decode a per-beat local tempo curve into
   * {@link AnalysisResult.beatLocalBpm} (default: false).
   *
   * @remarks
   * Off by default because it is an extra output rather than a better analysis:
   * nothing else in the result changes, and a caller that does not read the
   * curve would pay a decode over the beat grid for nothing.
   *
   * The curve describes the beat grid it was decoded from, and beat tracking
   * holds a fixed tempo prior unless {@link MusicAnalyzeOptions.adaptiveTempo}
   * is also set, so measuring a tempo that moves needs both.
   */
  computeTempoCurve?: boolean;
  /**
   * Meter numerators the estimator scores (default: `[3, 4, 6]`).
   *
   * @remarks
   * Adding a numerator widens the search; it does not force the result. The
   * list must hold between 1 and 16 entries, each in `[2, 32]`.
   */
  meterCandidateNumerators?: number[];
  /**
   * Beat unit reported for the detected meter (default: 4). Must be a power of
   * two in `[1, 32]`. The estimator still reports 8 on its own when it resolves
   * a compound meter, so this is the unit for everything else.
   */
  meterDenominator?: number;
  /**
   * Tuning offset of the recording in cents; must be in `[-50, 50)`. Every
   * chroma the analysis builds (key, chords, sections) is shifted by it, so a
   * recording that is not at A440 reads its key and chords on its own pitch
   * grid. Omitted or `'auto'` measures it from the audio; pass 0 for concert
   * A440. The value used, given or measured, is the result's `tuningCents`;
   * {@link referenceHzToTuning} converts a reference pitch to this unit.
   */
  tuningCents?: number | 'auto';
}

/**
 * Canonical request form for {@link analyze}.
 *
 * `onProgress` and `cancel` are polled synchronously while the analysis runs.
 */
export interface AnalyzeRequest extends SampleInput, MusicAnalyzeOptions {
  /** Progress callback: `progress` in `[0, 1]` and the name of the running stage. */
  onProgress?: ProgressCallback;
  /** Polled between stages; return `true` to stop the analysis. */
  cancel?: () => boolean;
}

/**
 * Perform complete music analysis.
 *
 * @param request - Mono `samples`, `sampleRate` in Hz, an integer in `[8000, 384000]`, the
 *   optional analysis settings, `onProgress` and `cancel`; or pass
 *   `(samples, sampleRate, options?)`.
 * @returns Complete analysis result
 * @throws {TypeError} when `onProgress` or `cancel` is not a function
 *
 * @remarks
 * This call is synchronous and blocks until analysis completes. Unlike the
 * Node binding (which offers `analyzeAsync` on a libuv worker thread), the
 * WASM build runs on a single thread, so there is no non-blocking variant —
 * the DSP pipeline always runs to completion on the calling thread. To keep
 * the UI responsive for long inputs, drive this from a Web Worker and pass
 * `onProgress` to report progress.
 */
export function analyze(request: AnalyzeRequest): AnalysisResult;
export function analyze(
  samples: Float32Array,
  sampleRate: number,
  options?: OptionsOf<AnalyzeRequest>,
): AnalysisResult;
export function analyze(...args: unknown[]): AnalysisResult {
  return withEntry('analyze', () => {
    const request = sampleOneShot<AnalyzeRequest>('analyze', args);
    assertAudioInput(request.samples, request.sampleRate, request);
    const { onProgress, cancel, tuningCents, ...rest } = request;
    for (const [name, callback] of [
      ['onProgress', onProgress],
      ['cancel', cancel],
    ] as const) {
      if (!isAbsent(callback) && typeof callback !== 'function') {
        throw refuseType(`${name} must be a function`);
      }
    }
    if (!isAbsent(rest.chromaHighPassHz)) {
      assertFloatValue(rest.chromaHighPassHz, 'chromaHighPassHz');
    }
    const nativeOptions: Record<string, unknown> = { ...rest };
    if (tuningCents !== undefined) {
      nativeOptions.tuningCents = nativeTuning(tuningCents);
    }
    const module = getSonareModule();
    const result = withMonoHeap(request.samples, request.sampleRate, 1, () =>
      module.analyze(
        request.samples,
        request.sampleRate,
        nativeOptions,
        onProgress ?? undefined,
        cancel ?? undefined,
      ),
    );
    return convertAnalysisResult(result);
  });
}

/**
 * Canonical request form for {@link estimateMeter}.
 *
 * @remarks
 * Every scoring field is optional and falls back to the core default when
 * omitted; the core validates them and rejects a value it cannot answer rather
 * than substituting one.
 */
export interface EstimateMeterRequest {
  /** Beat-level observations from an analysis result or assembled by the caller. */
  observations: BeatObservations;
  /**
   * Meter numerators to score (default: `[3, 4, 6]`).
   *
   * @remarks
   * Adding a numerator widens the search; it does not force the result. The
   * list must hold between 1 and 16 entries, each in `[2, 32]`.
   */
  candidateNumerators?: number[];
  /**
   * Beat unit reported for the detected meter (default: 4). Must be a power of
   * two in `[1, 32]`.
   *
   * @remarks
   * Reported as requested when subdivision accents are unavailable. Measured
   * subdivision accents can resolve compound meter to denominator 8.
   */
  denominator?: number;
  /** Weight of the downbeat accent term (default: 1). */
  downbeatWeight?: number;
  /** Weight of the measure-periodicity term (default: 0.5). */
  measureWeight?: number;
  /** Weight of the subdivision term (default: 0.15). */
  subdivisionWeight?: number;
  /**
   * Mean subdivision accent relative to beat accent at which a six is read as
   * compound (default: 0.5).
   */
  compoundSubdivisionThreshold?: number;
}

const METER_RESPELLED = {
  accent: { name: 'observations.accent', scale: 1 },
  hasAttack: { name: 'observations.hasAttack', scale: 1 },
  lowFrequencyEnergy: { name: 'observations.lowFrequencyEnergy', scale: 1 },
  subdivisionAccent: { name: 'observations.subdivisionAccent', scale: 1 },
};

const METER_OBSERVATION_KEYS = [
  'accent',
  'hasAttack',
  'lowFrequencyEnergy',
  'subdivisionAccent',
  'chordChange',
] as const satisfies readonly (keyof BeatObservations)[];

function meterNumberStream(value: unknown, path: string): number[] {
  if (!Array.isArray(value)) {
    throw refuseType(`${path} must be an array`);
  }
  requireListBudget(value, path);
  for (let index = 0; index < value.length; index += 1) {
    assertNumber(value[index], `${path}[${index}]`);
  }
  return value as number[];
}

function meterAttackStream(value: unknown, path: string): boolean[] {
  if (!Array.isArray(value)) {
    throw refuseType(`${path} must be an array of booleans`);
  }
  requireListBudget(value, path);
  for (let index = 0; index < value.length; index += 1) {
    const entry = value[index];
    if (typeof entry !== 'boolean') {
      throw refuseType(`${path}[${index}] must be a boolean`);
    }
  }
  return value as boolean[];
}

/**
 * Estimate meter from beat-level observations.
 *
 * @param request - Beat observations plus optional scoring configuration
 * @returns The selected signature, its downbeat phase and grouping, and the
 *   scored candidates
 * @throws {TypeError} when `observations` or one of its streams has the wrong type
 * @throws {RangeError} when a required stream is empty or stream values or lengths are invalid
 *
 * @remarks
 * Scores the same accent, attack, low-frequency and subdivision evidence used
 * by full analysis. Chord-change observations are ignored.
 *
 * The result carries `grouping` alongside the numerator: how the bar divides
 * into accent groups of two and three beats, so a seven comes back as `[3, 2,
 * 2]` or `[2, 2, 3]` rather than as a bare seven.
 *
 * Check `searched` before reading anything as a detection: a series too short
 * to score any candidate reports a fixed fallback instead, and `candidateScores`
 * grows with the square root of how many beats were scored, so scores from
 * spans of different lengths are not directly comparable.
 */
export function estimateMeter(request: EstimateMeterRequest): MeterEstimate {
  return withEntry('estimateMeter', () => {
    requestObject('estimateMeter', request, 'request', true);
    const { observations, ...options } = request;
    if (observations === null || typeof observations !== 'object' || Array.isArray(observations)) {
      throw refuseType('observations must be an object');
    }
    assertDeclaredKeys(observations, METER_OBSERVATION_KEYS, 'observations');
    const accent = meterNumberStream(observations.accent, 'observations.accent');
    const hasAttack = meterAttackStream(observations.hasAttack, 'observations.hasAttack');
    const lowFrequencyEnergy = meterNumberStream(
      observations.lowFrequencyEnergy,
      'observations.lowFrequencyEnergy',
    );
    const subdivisionAccent = meterNumberStream(
      observations.subdivisionAccent,
      'observations.subdivisionAccent',
    );
    const totalLength =
      accent.length + hasAttack.length + lowFrequencyEnergy.length + subdivisionAccent.length;
    return withHeapNeed(
      {
        subject: 'observations',
        size: totalLength,
        bytes: (n) => 4 * n,
      },
      () =>
        withRespelled(METER_RESPELLED, () =>
          getSonareModule().estimateMeter(
            accent,
            hasAttack.length === 0 ? undefined : hasAttack,
            lowFrequencyEnergy.length === 0 ? undefined : lowFrequencyEnergy,
            subdivisionAccent.length === 0 ? undefined : subdivisionAccent,
            options,
          ),
        ),
    );
  });
}

/**
 * Measure room acoustics from an impulse response.
 *
 * @throws {TypeError} when `sampleRate` is missing or `minDecayDb` is not a number
 * @throws {RangeError} on audio out of domain or an out-of-range `sampleRate`
 */
export function analyzeImpulseResponse(request: AnalyzeImpulseResponseRequest): AcousticResult;
export function analyzeImpulseResponse(
  samples: Float32Array,
  sampleRate: number,
  options?: OptionsOf<AnalyzeImpulseResponseRequest>,
): AcousticResult;
export function analyzeImpulseResponse(...args: unknown[]): AcousticResult {
  return withEntry('analyzeImpulseResponse', () => {
    const request = sampleOneShot<AnalyzeImpulseResponseRequest>('analyzeImpulseResponse', args);
    // Only `undefined` takes the default; the module's reader refuses `null` by name.
    const resolvedMinDecayDb = request.minDecayDb === undefined ? 30.0 : request.minDecayDb;
    assertAudioInput(request.samples, request.sampleRate, request);
    const result: WasmAcousticResult = withMonoHeap(request.samples, request.sampleRate, 1, () =>
      getSonareModule().analyzeImpulseResponse(
        request.samples,
        request.sampleRate,
        request.nOctaveBands ?? 6,
        resolvedMinDecayDb,
      ),
    );
    return result;
  });
}

/**
 * Detect room acoustic parameters from a recording.
 *
 * @throws {TypeError} when `sampleRate` is missing
 * @throws {RangeError} on audio out of domain or an out-of-range `sampleRate`
 */
export function detectAcoustic(request: DetectAcousticRequest): AcousticResult;
export function detectAcoustic(
  samples: Float32Array,
  sampleRate: number,
  options?: OptionsOf<DetectAcousticRequest>,
): AcousticResult;
export function detectAcoustic(...args: unknown[]): AcousticResult {
  return withEntry('detectAcoustic', () => {
    const request = sampleOneShot<DetectAcousticRequest>('detectAcoustic', args);
    assertAudioInput(request.samples, request.sampleRate, request);
    const result: WasmAcousticResult = withMonoHeap(request.samples, request.sampleRate, 1, () =>
      getSonareModule().detectAcoustic(
        request.samples,
        request.sampleRate,
        request.nOctaveBands ?? 6,
        request.nThirdOctaveSubbands ?? 24,
        request.minDecayDb ?? 30.0,
        request.noiseFloorMarginDb ?? 10.0,
      ),
    );
    return result;
  });
}

/**
 * Synthesize a room impulse response from shoebox geometry.
 *
 * @throws {TypeError} when `sampleRate` is missing
 * @throws {RangeError} when the geometry, placement or timing is unusable (for
 *   example a source outside the room: the message names the refused value and
 *   the range it must lie in), on an out-of-range `sampleRate`, or
 *   on an explicit 0 where omission selects the default
 */
export function synthesizeRir(request: SynthesizeRirRequest): RirResult;
export function synthesizeRir(...args: unknown[]): RirResult {
  return withEntry('synthesizeRir', () => {
    const r = requestOnly<SynthesizeRirRequest>('synthesizeRir', args);
    assertSampleRate(r.sampleRate);
    const module = getSonareModule();
    if (typeof module.synthesizeRir !== 'function') {
      throw codedError(
        ErrorCode.NotSupported,
        'libsonare was built without acoustic-simulation support',
      );
    }
    const native = withEntry('synthesizeRir', () => nativeRoomOptions(r));
    const synthesize = module.synthesizeRir;
    return refusingInvalidGeometry(() => synthesize.call(module, native));
  });
}

/**
 * Estimate an equivalent room (volume/dimensions/absorption/DRR) from a
 * recording or impulse response.
 *
 * @throws {TypeError} when `sampleRate` is missing
 * @throws {RangeError} on audio out of domain, an out-of-range `sampleRate`, an
 *   unknown `mode`, or an explicit 0 where omission selects the default
 */
export function estimateRoom(request: EstimateRoomRequest): RoomEstimateResult;
export function estimateRoom(
  samples: Float32Array,
  sampleRate: number,
  options?: RoomEstimateOptions,
): RoomEstimateResult;
export function estimateRoom(...args: unknown[]): RoomEstimateResult {
  return withEntry('estimateRoom', () => {
    const module = getSonareModule();
    if (typeof module.estimateRoom !== 'function') {
      throw codedError(
        ErrorCode.NotSupported,
        'libsonare was built without acoustic-simulation support',
      );
    }
    const r = sampleOneShot<EstimateRoomRequest>('estimateRoom', args);
    assertAudioInput(r.samples, r.sampleRate, r);
    const native = withEntry('estimateRoom', () => nativeRoomOptions(r));
    const estimate = module.estimateRoom;
    return withMonoHeap(r.samples, r.sampleRate, 1, () =>
      estimate.call(module, r.samples, r.sampleRate, native),
    );
  });
}

/**
 * Turn a room estimate into the geometry {@link synthesizeRir} takes.
 *
 * The pair to {@link estimateRoom}: the estimate's `lengthM`, `widthM`,
 * `heightM` and `bandAbsorption` are already `synthesizeRir`'s names. The
 * result also carries a placement, the default `source` and `listener`
 * positions scaled per axis into the estimated room (the default 7 x 5 x 3 room
 * maps to the default placement exactly), and `absorption` as the mean of the
 * finite bands. `source` and `listener` of the request override the scaled
 * placement when given. Absorption bands that did not converge are left out of
 * `bandAbsorption`.
 *
 * @throws SonareError when the estimate has no measurable dimensions (NaN).
 */
export function roomGeometryFromEstimate(request: RoomGeometryFromEstimateRequest): RoomGeometry;
export function roomGeometryFromEstimate(...args: unknown[]): RoomGeometry {
  return withEntry('roomGeometryFromEstimate', () => {
    const request = requestOnly<RoomGeometryFromEstimateRequest>('roomGeometryFromEstimate', args);
    const module = getSonareModule();
    if (typeof module.roomGeometryFromEstimate !== 'function') {
      throw codedError(
        ErrorCode.NotSupported,
        'libsonare was built without acoustic-simulation support',
      );
    }
    if (typeof request.estimate !== 'object' || request.estimate === null) {
      throw refuseType('estimate must be an object');
    }
    const { bandAbsorption, lengthM, widthM, heightM } = request.estimate;
    if (bandAbsorption !== undefined) {
      requireListBudget(bandAbsorption, 'estimate.bandAbsorption');
    }
    const fromEstimate = module.roomGeometryFromEstimate;
    const geometry = withHeapNeed(
      {
        subject: 'estimate.bandAbsorption',
        size: bandAbsorption?.length ?? 0,
        bytes: (n) => 4 * n,
        monotone: true,
      },
      () =>
        fromEstimate.call(module, {
          lengthM,
          widthM,
          heightM,
          ...(bandAbsorption === undefined
            ? {}
            : { bandAbsorption: Float32Array.from(bandAbsorption) }),
        }),
    ) as RoomGeometry;
    for (const name of ['source', 'listener'] as const) {
      const placement = checkedPlacement(name, request[name]);
      if (placement !== undefined) {
        geometry[name] = placement;
      }
    }
    return geometry;
  });
}

/**
 * Morph a recording's reverberation toward a target room (creative FX, not
 * dereverberation).
 *
 * Returns the morphed samples in `audio` (input length plus the target room's
 * reverb tail) alongside the target-room synthesis's own `diagnostics`, which
 * report a room other than the one requested — see {@link RoomMorphResult}.
 *
 * @throws {TypeError} when `sampleRate` is missing
 * @throws {RangeError} on audio out of domain, an out-of-range `sampleRate`, an
 *   unusable room geometry, or an explicit 0 where omission selects the default
 */
export function roomMorph(request: RoomMorphRequest): RoomMorphResult;
export function roomMorph(
  samples: Float32Array,
  sampleRate: number,
  options?: RoomMorphOptions,
): RoomMorphResult;
export function roomMorph(...args: unknown[]): RoomMorphResult {
  return withEntry('roomMorph', () => {
    const module = getSonareModule();
    if (typeof module.roomMorph !== 'function') {
      throw codedError(
        ErrorCode.NotSupported,
        'libsonare was built without acoustic-simulation support',
      );
    }
    const r = sampleOneShot<RoomMorphRequest>('roomMorph', args);
    assertAudioInput(r.samples, r.sampleRate, r);
    const native = withEntry('roomMorph', () => nativeRoomOptions(r));
    const morph = module.roomMorph;
    // The input copy, the zero-padded working buffer and the output, each at least the input length.
    return withMonoHeap(r.samples, r.sampleRate, 3, () =>
      refusingInvalidGeometry(() => morph.call(module, r.samples, r.sampleRate, native)),
    );
  });
}

/**
 * Morph a stereo recording's reverberation toward a target room, as heard by two
 * omnidirectional receivers `receiverSpacingM` apart (receiver spacing in
 * metres, in (0, 4]; omitted = 0.5).
 *
 * Returns both channels (input length plus the reverb tail) and the target-room
 * synthesis `diagnostics`, with the same codes as {@link RoomMorphResult}.
 *
 * @throws {TypeError} when `sampleRate` is missing or `receiverSpacingM` is not a number
 * @throws {RangeError} if the channel lengths differ, `receiverSpacingM` is
 *   non-finite or outside (0, 4], or the room geometry is unusable.
 */
export function roomMorphStereo(request: RoomMorphStereoRequest): RoomMorphStereoResult;
export function roomMorphStereo(...args: unknown[]): RoomMorphStereoResult {
  return withEntry('roomMorphStereo', () => {
    const module = getSonareModule();
    if (typeof module.roomMorphStereo !== 'function') {
      throw codedError(
        ErrorCode.NotSupported,
        'libsonare was built without acoustic-simulation support',
      );
    }
    const request = requestOnly<RoomMorphStereoRequest>('roomMorphStereo', args);
    const spacing = request.receiverSpacingM;
    if (spacing !== undefined && typeof spacing !== 'number') {
      throw refuseType('receiverSpacingM must be a number');
    }
    assertAudioInput(request.left, request.sampleRate, request, 'left');
    assertAudioInput(request.right, request.sampleRate, request, 'right');
    if (request.left.length !== request.right.length) {
      throw refuse('left and right must have the same length');
    }
    const native = withEntry('roomMorphStereo', () => nativeRoomOptions(request));
    const morphStereo = module.roomMorphStereo;
    // Both input copies, both working buffers and one output channel, each at least the input length.
    return withHeapNeed(
      sampleNeed('left', request.left.length, request.sampleRate, (n) => 20 * n),
      () =>
        refusingInvalidGeometry(() =>
          morphStereo.call(module, request.left, request.right, request.sampleRate, native),
        ),
    );
  });
}

/** Result of {@link analyzeBpm}: the chosen tempo with its alternatives and tempo curves. */
export interface BpmAnalysisResult {
  /** Detected tempo in BPM. Absent when no tempo is found (silence). */
  bpm?: number;
  /**
   * Winning tempo cluster's vote share within `bpmMin`–`bpmMax` (60–200 by default), searched at
   * the input rate. `analyze()` searches 60–200 BPM at 22050 Hz, so its `bpmConfidence` can differ.
   */
  confidence: number;
  /**
   * Chosen tempo first (`candidates[0].bpm === bpm`), then the other histogram
   * bins by descending vote share.
   */
  candidates: BpmCandidate[];
  /** Autocorrelation of the onset envelope over tempo lags. */
  autocorrelation: Float32Array;
  /** Tempogram of the onset envelope. */
  tempogram: Float32Array;
}

/**
 * Detailed BPM analysis (BPM, confidence, alternate candidates, autocorrelation,
 * tempogram). Matches the Node `analyzeBpm` / Python `analyze_bpm` surface.
 * Searches 60–200 BPM unless `bpmMin` / `bpmMax` say otherwise.
 */
export function analyzeBpm(request: AnalyzeBpmRequest): BpmAnalysisResult;
export function analyzeBpm(
  samples: Float32Array,
  sampleRate: number,
  options?: OptionsOf<AnalyzeBpmRequest>,
): BpmAnalysisResult;
export function analyzeBpm(...args: unknown[]): BpmAnalysisResult {
  return withEntry('analyzeBpm', () => {
    const request = sampleOneShot<AnalyzeBpmRequest>('analyzeBpm', args);
    assertAudioInput(request.samples, request.sampleRate, request);
    assertNonNegativeSafeInteger(request.maxCandidates ?? 5, 'maxCandidates');
    return withMonoHeap(request.samples, request.sampleRate, 1, () =>
      getSonareModule().analyzeBpm(
        request.samples,
        request.sampleRate,
        request.bpmMin,
        request.bpmMax,
        request.nFft ?? 2048,
        request.hopLength ?? 512,
        request.maxCandidates ?? 5,
      ),
    );
  });
}

/**
 * Detailed rhythm analysis (time signature, groove, syncopation, beat intervals).
 */
export function analyzeRhythm(request: AnalyzeRhythmRequest): RhythmResult;
export function analyzeRhythm(
  samples: Float32Array,
  sampleRate: number,
  options?: OptionsOf<AnalyzeRhythmRequest>,
): RhythmResult;
export function analyzeRhythm(...args: unknown[]): RhythmResult {
  return withEntry('analyzeRhythm', () => {
    const request = sampleOneShot<AnalyzeRhythmRequest>('analyzeRhythm', args);
    assertAudioInput(request.samples, request.sampleRate, request);
    const result = withMonoHeap(request.samples, request.sampleRate, 1, () =>
      getSonareModule().analyzeRhythm(
        request.samples,
        request.sampleRate,
        request.bpmMin,
        request.bpmMax,
        request.startBpm,
        request.nFft ?? 2048,
        request.hopLength ?? 512,
      ),
    );
    return { ...result, grooveType: result.grooveType as GrooveType };
  });
}

/**
 * Dynamics analysis (RMS, peak, crest factor, LRA, loudness curve).
 */
export function analyzeDynamics(request: AnalyzeDynamicsRequest): DynamicsResult;
export function analyzeDynamics(
  samples: Float32Array,
  sampleRate: number,
  options?: OptionsOf<AnalyzeDynamicsRequest>,
): DynamicsResult;
export function analyzeDynamics(...args: unknown[]): DynamicsResult {
  return withEntry('analyzeDynamics', () => {
    const request = sampleOneShot<AnalyzeDynamicsRequest>('analyzeDynamics', args);
    assertAudioInput(request.samples, request.sampleRate, request);
    const result = withMonoHeap(request.samples, request.sampleRate, 1, () =>
      getSonareModule().analyzeDynamics(
        request.samples,
        request.sampleRate,
        request.windowSec ?? 0.4,
        request.hopLength ?? 512,
        request.compressionThresholdDb ?? 6.0,
      ),
    );
    return { ...result };
  });
}

/**
 * Timbre analysis (brightness/warmth/density/roughness/complexity plus spectral
 * features and per-window timbre frames).
 */
export function analyzeTimbre(request: AnalyzeTimbreRequest): TimbreResult;
export function analyzeTimbre(
  samples: Float32Array,
  sampleRate: number,
  options?: OptionsOf<AnalyzeTimbreRequest>,
): TimbreResult;
export function analyzeTimbre(...args: unknown[]): TimbreResult {
  return withEntry('analyzeTimbre', () => {
    const request = sampleOneShot<AnalyzeTimbreRequest>('analyzeTimbre', args);
    assertAudioInput(request.samples, request.sampleRate, request);
    return withMonoHeap(request.samples, request.sampleRate, 1, () =>
      getSonareModule().analyzeTimbre(
        request.samples,
        request.sampleRate,
        request.nFft ?? 2048,
        request.hopLength ?? 512,
        request.nMels ?? 128,
        request.nMfcc ?? 13,
        request.windowSec ?? 0.5,
      ),
    );
  });
}
