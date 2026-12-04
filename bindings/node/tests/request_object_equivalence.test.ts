/**
 * Request-object versus positional equivalence for every exported function
 * that has both forms. Each row names the positional parameter order once and
 * the harness derives the request from it, then asserts on a non-silent input:
 *
 * - both forms return the same result for non-default values, and for the
 *   required arguments alone (so the two forms share their defaults);
 * - every optional field the row passes moves the positional result when it is
 *   omitted, and the call without it still succeeds (the control that makes a
 *   dropped field visible in the equality);
 * - a function-specific invalid value is refused with the same error name and
 *   message by both, and so is the shared invalid sample rate;
 * - a progress callback receives the same sequence of calls in both forms.
 *
 * A row marked `requestOnly` covers a function with no positional form: the same
 * checks run on the request form alone.
 *
 * The inventory is read from the sources, so an overload with no row fails.
 */

import { readdirSync, readFileSync } from 'node:fs';
import { join } from 'node:path';
import { isDeepStrictEqual } from 'node:util';
import { describe, expect, it } from 'vitest';
import type { PolyphonicAnalysis } from '../src/index.js';
import * as sonare from '../src/index.js';
import { addon } from '../src/native.js';
import { unknownKeyError } from './_helpers.js';

const SR = 22050;
/** A sample rate no function defaults to, so passing it is observable. */
const ALT_SR = 32000;

function lcg(seed: number): () => number {
  let state = seed >>> 0;
  return () => {
    state = (Math.imul(state, 1664525) + 1013904223) >>> 0;
    return state / 2 ** 32 - 0.5;
  };
}

/**
 * Beat-gated harmonic tones with a click per beat and a pitch change halfway,
 * ending in a near-silent tail, so onset, pitch, chroma, silence and loudness
 * readers all have something to measure.
 */
function signal(seconds: number, root = 220, seed = 1): Float32Array {
  const n = Math.round(SR * seconds);
  const out = new Float32Array(n);
  const noise = lcg(seed);
  const beat = Math.round(SR * 0.25);
  const voiced = Math.round(n * 0.8);
  for (let i = 0; i < n; i++) {
    const t = i / SR;
    const f = i < n / 2 ? root : root * 1.5;
    const env = Math.exp(-((i % beat) / SR) * 6);
    let v = 0;
    if (i < voiced) {
      v =
        0.18 *
        env *
        (Math.sin(2 * Math.PI * f * t) +
          0.5 * Math.sin(2 * Math.PI * f * 1.26 * t) +
          0.4 * Math.sin(2 * Math.PI * f * 1.5 * t) +
          0.2 * Math.sin(2 * Math.PI * f * 2 * t));
      if (i % beat < 40) {
        v += 0.3 * (1 - (i % beat) / 40) * noise();
      }
    }
    out[i] = v + 0.002 * noise();
  }
  return out;
}

const SIG = signal(1);
const SIG2 = signal(1, 330, 7);
/** A short excerpt for the constant-Q and inverse rows, whose cost grows fastest with length. */
const SHORT = SIG.subarray(0, Math.round(SR * 0.3));
const LONG = signal(3.5);
/** A pure tone with an exactly silent tail, for the pitch trackers' voicing. */
const TONE = Float32Array.from({ length: SR }, (_, i) =>
  i < SR * 0.8 ? 0.3 * Math.sin((2 * Math.PI * 220 * i) / SR) : 0,
);
/** The same tone over a noise tail, which YIN reads as unvoiced rather than as a period. */
const TONE_NOISY_TAIL = (() => {
  const noise = lcg(11);
  return TONE.map((v, i) => (i < SR * 0.8 ? v : 0.05 * noise()));
})();
/** Two contrasting four-second halves, for section segmentation. */
const LONG8 = (() => {
  const a = signal(4, 220, 1);
  const out = new Float32Array(a.length * 2);
  out.set(a);
  out.set(signal(4, 330, 5), a.length);
  return out;
})();
/** The voiced part of SIG between silent margins, for the trimmers. */
const PADDED = (() => {
  const out = new Float32Array(SR * 2);
  out.set(SIG.subarray(0, Math.round(SR * 0.8)), SR / 2);
  return out;
})();
const CLIPPED = SIG.map((v) => Math.max(-0.12, Math.min(0.12, v * 2)));
/** Sparse full-scale impulses over the tones, for the click and crackle repairs. */
const CLICKY = SIG.map((v, i) => (i % 1500 === 700 ? 0.9 : i % 1500 === 701 ? -0.8 : v));
const HUMMED = SIG.map((v, i) => v + 0.05 * Math.sin((2 * Math.PI * 60 * i) / SR));
/** An exponentially decaying noise burst, for the impulse-response readers. */
const IR = (() => {
  const noise = lcg(3);
  return Float32Array.from({ length: SR }, (_, i) => noise() * Math.exp(-i / (0.08 * SR)));
})();

const ST = sonare.stft(SHORT, SR, { nFft: 512, hopLength: 128 });
const MEL = sonare.melSpectrogram(SHORT, SR, { nFft: 512, hopLength: 128, nMels: 32 });
const MFCC = sonare.mfcc(SHORT, SR, { nFft: 512, hopLength: 128, nMels: 32, nMfcc: 13 });
const CQT = sonare.cqt(SHORT, SR, { hopLength: 128, fminHz: 65.4, nBins: 36, binsPerOctave: 12 });
const VQT = sonare.vqt(SHORT, SR, {
  hopLength: 128,
  fminHz: 65.4,
  nBins: 36,
  binsPerOctave: 12,
  gamma: 2,
});
const ENV = sonare.onsetStrength(SIG, SR, { nFft: 1024, hopLength: 256 });
const TG = sonare.tempogram({ onsetEnvelope: ENV, sampleRate: SR, hopLength: 256, winLength: 64 });
const CHROMA = sonare.chroma(SIG, SR, { nFft: 1024, hopLength: 256 });
const F0 = new Float32Array(Math.ceil(SIG.length / 256) + 1).fill(220);
const EMPTY = new Float32Array(0);
const SMALL = Float32Array.from({ length: 80 }, (_, i) => 0.1 + ((i * 37) % 11) / 11);
const TAGGED_WAV = sonare.encodeAudio({
  channels: [SIG],
  sampleRate: SR,
  format: 'wav',
  tags: { title: 'request-object equivalence' },
});

type Args = Record<string, unknown>;

/** A progress callback slot; each call gets a fresh recorder in its place. */
const PROGRESS = Symbol('progress');

/** The invalid sample rate every row with a sample rate is also probed with. */
const INVALID_SAMPLE_RATE: Args = { sampleRate: 0 };

interface Row {
  name: string;
  fn: (...args: never[]) => unknown;
  /**
   * The function takes a request object only. `params` then lists the request
   * fields, and the checks run the request form alone.
   */
  requestOnly?: boolean;
  /** Positional order; `?` marks an optional parameter, `...` one spread into the request. */
  params: string;
  values: Args;
  /**
   * Overrides both forms must refuse with the same error. They name a field the
   * function owns: the shared sample-rate refusal is probed separately.
   */
  invalid: Args;
  /** Request field name for a positional parameter spelled differently. */
  rename?: Record<string, string>;
  /** Fields with no per-field control, and why. */
  inert?: Record<string, string>;
  /**
   * Per-field overrides of the values the control drops the field from, for a
   * field another passed field can mask (a floor that hides a clamp) or whose
   * default another passed field refuses.
   */
  controlBase?: Record<string, Args>;
  /**
   * Optional fields of which at least one must be given; a single-member group is a required
   * field inside the options bag. The minimal call supplies the first member of each group, and
   * that call without the group's members must fail with `error` in every form.
   */
  oneOf?: { fields: string[]; error: string }[];
  /** Documented defaults: the minimal call must equal the minimal call with these values given. */
  defaults?: Args;
  /** Why the minimal call is refused today; the checks on it are expected to fail until that is fixed. */
  knownRed?: string;
}

interface Spec {
  name: string;
  optional: boolean;
  spread: boolean;
}

function specsOf(row: Row): Spec[] {
  return row.params.split(/\s+/).map((token) => ({
    name: token.replace(/^\.\.\./, '').replace(/\?$/, ''),
    optional: token.endsWith('?'),
    spread: token.startsWith('...'),
  }));
}

function positionalArgs(specs: Spec[], values: Args): unknown[] {
  const args = specs.map((spec) => values[spec.name]);
  while (args.length > 0 && args[args.length - 1] === undefined) {
    args.pop();
  }
  return args;
}

function requestOf(row: Row, specs: Spec[], values: Args): Args {
  const request: Args = {};
  for (const spec of specs) {
    const value = values[spec.name];
    if (value === undefined) {
      continue;
    }
    if (spec.spread) {
      Object.assign(request, value);
    } else {
      request[row.rename?.[spec.name] ?? spec.name] = value;
    }
  }
  return request;
}

type Outcome = { value: unknown; progress: unknown[][] } | { error: string };

/** Replace each PROGRESS slot (top level or one level into an object) with a recorder. */
function materialize(values: Args): { values: Args; progress: unknown[][] } {
  const progress: unknown[][] = [];
  const recorder = (...args: unknown[]) => {
    progress.push(args);
  };
  const swap = (value: unknown): unknown => {
    if (value === PROGRESS) {
      return recorder;
    }
    if (
      value !== null &&
      typeof value === 'object' &&
      Object.getPrototypeOf(value) === Object.prototype
    ) {
      return Object.fromEntries(Object.entries(value).map(([k, v]) => [k, swap(v)]));
    }
    return value;
  };
  const swapped = Object.fromEntries(Object.entries(values).map(([k, v]) => [k, swap(v)]));
  return { values: swapped, progress };
}

async function run(
  row: Row,
  specs: Spec[],
  values: Args,
  form: 'positional' | 'request',
): Promise<Outcome> {
  const { values: live, progress } = materialize(values);
  const call = row.fn as (...args: unknown[]) => unknown;
  try {
    const value =
      form === 'positional' && row.requestOnly !== true
        ? await call(...positionalArgs(specs, live))
        : await call(requestOf(row, specs, live));
    return { value, progress };
  } catch (error) {
    return { error: `${(error as Error).name}: ${(error as Error).message}` };
  }
}

interface Field {
  param: string;
  key?: string;
}

function fieldsOf(row: Row, specs: Spec[]): Field[] {
  const fields: Field[] = [];
  for (const spec of specs) {
    const value = row.values[spec.name];
    if (value === undefined) {
      continue;
    }
    if (spec.spread) {
      for (const key of Object.keys(value as Args)) {
        fields.push({ param: spec.name, key });
      }
    } else if (spec.optional) {
      fields.push({ param: spec.name });
    }
  }
  // A field that is the only spelling its oneOf group passes is required, and that case
  // expects its omission to be refused.
  const passed = new Set(fields.map((field) => field.key ?? field.param));
  const required = new Set(
    (row.oneOf ?? []).flatMap((group) => {
      const given = group.fields.filter((name) => passed.has(name));
      return given.length === 1 ? given : [];
    }),
  );
  return fields.filter((field) => {
    const label = field.key ?? field.param;
    return !(row.inert && label in row.inert) && !required.has(label);
  });
}

function without(values: Args, field: Field): Args {
  const next = { ...values };
  if (field.key === undefined) {
    next[field.param] = undefined;
  } else {
    const { [field.key]: _, ...rest } = values[field.param] as Args;
    next[field.param] = rest;
  }
  return next;
}

/**
 * `values` with `fields` written over it: a name a positional parameter owns
 * replaces it, any other lands inside the spread options bag.
 */
function withFields(specs: Spec[], values: Args, fields: Args): Args {
  const next: Args = { ...values };
  const spread = specs.find((spec) => spec.spread);
  for (const [key, value] of Object.entries(fields)) {
    if (specs.some((spec) => !spec.spread && spec.name === key) || spread === undefined) {
      next[key] = value;
    } else {
      next[spread.name] = { ...(next[spread.name] as Args), [key]: value };
    }
  }
  return next;
}

/** The row's values with `invalid` applied. */
function withInvalid(row: Row, specs: Spec[]): Args {
  return withFields(specs, row.values, row.invalid);
}

/** `values` without `keys`, each removed from the spread options bag when no parameter owns it. */
function withoutFields(specs: Spec[], values: Args, keys: string[]): Args {
  const next: Args = { ...values };
  const spread = specs.find((spec) => spec.spread);
  for (const key of keys) {
    if (specs.some((spec) => !spec.spread && spec.name === key) || spread === undefined) {
      delete next[key];
    } else if (next[spread.name] !== undefined) {
      const { [key]: _, ...rest } = next[spread.name] as Args;
      next[spread.name] = rest;
    }
  }
  return next;
}

/** A field's value in the row, read from the spread options bag when no parameter owns it. */
function fieldValue(specs: Spec[], values: Args, key: string): unknown {
  const spread = specs.find((spec) => spec.spread);
  if (specs.some((spec) => !spec.spread && spec.name === key) || spread === undefined) {
    return values[key];
  }
  return (values[spread.name] as Args | undefined)?.[key];
}

/** An F0 track with a one-semitone step, a short voiced run and a gap, for the note-set rows. */
const NOTE_FRAME_RATE = SR / 512;
const NOTE_TRACK = (() => {
  const frames = 44;
  const f0Hz = new Float32Array(frames).fill(220);
  const voicedProb = new Float32Array(frames).fill(0.9);
  for (let i = 24; i < 34; i++) {
    f0Hz[i] = 233.08;
  }
  for (let i = 4; i < 8; i++) {
    f0Hz[i] = 0;
    voicedProb[i] = 0;
  }
  // Voiced at the default threshold, unvoiced at a raised one.
  voicedProb.fill(0.6, 40);
  return { f0Hz, voicedProb, frameRate: NOTE_FRAME_RATE };
})();
const NOTE_SET = sonare.extractNotes({ samples: TONE, sampleRate: SR, ...NOTE_TRACK });
const PERCUSSIVE_EVENTS = sonare.extractPercussiveEvents({ samples: SIG, sampleRate: SR });

const ROWS: Row[] = [
  // analysis.ts
  {
    name: 'analyze',
    fn: sonare.analyze,
    params: 'samples sampleRate ...options?',
    values: {
      samples: SIG,
      sampleRate: ALT_SR,
      options: { hopLength: 256, bpmMin: 170, onProgress: PROGRESS },
    },
    invalid: { hopLength: -1 },
  },
  {
    name: 'analyzeAsync',
    fn: sonare.analyzeAsync,
    params: 'samples sampleRate ...options?',
    values: { samples: SIG, sampleRate: ALT_SR, options: { hopLength: 256, bpmMin: 170 } },
    invalid: { hopLength: -1 },
  },
  {
    name: 'analyzeBpm',
    fn: sonare.analyzeBpm,
    params: 'samples sampleRate ...options?',
    values: { samples: SIG, sampleRate: ALT_SR, options: { hopLength: 256, maxCandidates: 1 } },
    invalid: { hopLength: -1 },
  },
  {
    name: 'analyzeDynamics',
    fn: sonare.analyzeDynamics,
    params: 'samples sampleRate ...options?',
    values: { samples: SIG, sampleRate: ALT_SR, options: { hopLength: 256, windowSec: 0.2 } },
    invalid: { windowSec: Number.NaN },
  },
  {
    name: 'analyzeImpulseResponse',
    fn: sonare.analyzeImpulseResponse,
    params: 'samples sampleRate ...options?',
    values: { samples: IR, sampleRate: ALT_SR, options: { nOctaveBands: 3, minDecayDb: 15 } },
    invalid: { minDecayDb: Number.NaN },
  },
  {
    name: 'analyzeMelody',
    fn: sonare.analyzeMelody,
    params: 'samples sampleRate ...options?',
    values: { samples: SIG, sampleRate: ALT_SR, options: { hopLength: 128, f0MinHz: 150 } },
    invalid: { f0MinHz: Number.NaN },
  },
  {
    name: 'analyzeRhythm',
    fn: sonare.analyzeRhythm,
    params: 'samples sampleRate ...options?',
    values: { samples: SIG, sampleRate: ALT_SR, options: { hopLength: 256 } },
    invalid: { hopLength: -1 },
  },
  {
    name: 'analyzeSections',
    fn: sonare.analyzeSections,
    params: 'samples sampleRate ...options?',
    values: {
      samples: LONG8,
      sampleRate: ALT_SR,
      options: { hopLength: 1024, minSectionSec: 1, threshold: 1 },
    },
    invalid: { hopLength: -1 },
    // A threshold high enough to move the result leaves one section, which no hop or minimum length moves.
    controlBase: {
      hopLength: { options: { hopLength: 1024, minSectionSec: 1 } },
      minSectionSec: { options: { hopLength: 1024, minSectionSec: 1 } },
    },
  },
  {
    name: 'analyzeTimbre',
    fn: sonare.analyzeTimbre,
    params: 'samples sampleRate ...options?',
    values: { samples: SIG, sampleRate: ALT_SR, options: { hopLength: 256, nMfcc: 20 } },
    invalid: { nMfcc: -1 },
  },
  {
    name: 'transcribe',
    fn: sonare.transcribe,
    params: 'samples sampleRate ...options?',
    values: {
      samples: SIG,
      sampleRate: ALT_SR,
      options: {
        f0MinHz: 100,
        f0MaxHz: 600,
        minNoteMs: 120,
        referenceHz: 435,
      },
    },
    invalid: { f0MinHz: Number.NaN },
  },
  {
    name: 'analyzePolyphonic',
    // The analysis owns a native handle, so the rows compare what it reads back.
    fn: ((...args: never[]) => {
      const analysis = (sonare.analyzePolyphonic as (...a: unknown[]) => PolyphonicAnalysis)(
        ...args,
      );
      try {
        return [analysis.noteCount, analysis.frameCount, Array.from(analysis.render())];
      } finally {
        analysis.destroy();
      }
    }) as never,
    params: 'samples sampleRate ...options?',
    values: {
      samples: SIG,
      sampleRate: ALT_SR,
      options: { nFft: 1024, hopLength: 256, f0MinHz: 200, maxPolyphony: 1 },
    },
    invalid: { f0MinHz: Number.NaN },
  },
  {
    name: 'detectBoundaries',
    fn: sonare.detectBoundaries,
    params: 'samples sampleRate ...options?',
    values: {
      samples: LONG8,
      sampleRate: ALT_SR,
      options: { hopLength: 1024, kernelSize: 16, nMfcc: 8, threshold: 0.9 },
    },
    invalid: { hopLength: -1 },
  },
  {
    name: 'chordFunctionalAnalysis',
    fn: sonare.chordFunctionalAnalysis,
    params: 'samples sampleRate ...options?',
    values: {
      samples: SIG,
      sampleRate: ALT_SR,
      options: {
        // G, where the detected chord's numeral differs between major and minor.
        keyRoot: 7,
        keyMode: 'minor',
        // At the measured tuning the signal reads as one chord, which leaves minDurationSec
        // nothing to merge; at A440 it reads as two.
        minDurationSec: 0.6,
        tuningCents: 0,
      },
    },
    invalid: { keyRoot: 12 },
    oneOf: [
      {
        fields: ['keyRoot'],
        error: 'TypeError: chordFunctionalAnalysis: keyRoot must be an integer',
      },
    ],
  },
  {
    name: 'detectAcoustic',
    fn: sonare.detectAcoustic,
    params: 'samples sampleRate ...options?',
    values: { samples: IR, sampleRate: ALT_SR, options: { nOctaveBands: 3 } },
    invalid: { nOctaveBands: -1 },
  },
  {
    name: 'detectBeats',
    fn: sonare.detectBeats,
    params: 'samples sampleRate',
    values: { samples: SIG, sampleRate: ALT_SR },
    invalid: { samples: EMPTY },
  },
  {
    name: 'detectBpm',
    fn: sonare.detectBpm,
    params: 'samples sampleRate',
    values: { samples: SIG, sampleRate: ALT_SR },
    invalid: { samples: EMPTY },
  },
  {
    name: 'detectChords',
    fn: sonare.detectChords,
    params: 'samples sampleRate ...options?',
    values: { samples: SIG, sampleRate: ALT_SR, options: { hopLength: 256 } },
    invalid: { hopLength: -1 },
  },
  {
    name: 'detectDownbeats',
    fn: sonare.detectDownbeats,
    params: 'samples sampleRate',
    values: { samples: SIG, sampleRate: ALT_SR },
    invalid: { samples: EMPTY },
  },
  {
    name: 'detectKey',
    fn: sonare.detectKey,
    params: 'samples sampleRate ...options?',
    values: { samples: SIG, sampleRate: ALT_SR, options: { hopLength: 256, useHpss: true } },
    invalid: { hopLength: -1 },
  },
  {
    name: 'detectKeyCandidates',
    fn: sonare.detectKeyCandidates,
    params: 'samples sampleRate ...options?',
    values: { samples: SIG, sampleRate: ALT_SR, options: { hopLength: 256, useHpss: true } },
    invalid: { hopLength: -1 },
  },
  {
    name: 'detectOnsets',
    fn: sonare.detectOnsets,
    params: 'samples sampleRate ...options?',
    values: { samples: SIG, sampleRate: ALT_SR, options: { hopLength: 256, backtrack: true } },
    invalid: { hopLength: -1 },
  },
  {
    name: 'estimateRoom',
    fn: sonare.estimateRoom,
    params: 'samples sampleRate ...options?',
    values: { samples: IR, sampleRate: ALT_SR, options: { referenceAbsorption: 0.5 } },
    invalid: { referenceAbsorption: Number.NaN },
  },
  {
    name: 'roomGeometryFromEstimate',
    fn: sonare.roomGeometryFromEstimate,
    requestOnly: true,
    params: 'estimate source? listener?',
    values: {
      estimate: {
        lengthM: 6,
        widthM: 4.5,
        heightM: 3,
        bandAbsorption: new Float32Array([0.1, 0.12, 0.15, 0.2, 0.25, 0.3]),
      },
      source: { x: 1, y: 1, z: 1.2 },
      listener: { x: 3, y: 2, z: 1.7 },
    },
    invalid: { estimate: 'room' },
  },
  {
    name: 'roomMorph',
    fn: sonare.roomMorph,
    params: 'samples sampleRate ...options?',
    values: {
      samples: SIG,
      sampleRate: SR,
      options: { wet: 0.3 },
    },
    invalid: { wet: Number.NaN },
  },
  // effects_note_ops.ts
  {
    name: 'noteMove',
    fn: sonare.noteMove,
    params: 'samples sampleRate ...options?',
    values: {
      samples: SIG,
      sampleRate: ALT_SR,
      options: { onsetSample: 2000, offsetSample: 8000, targetOnsetSample: 4000 },
    },
    invalid: { onsetSample: 0.5 },
    oneOf: [
      {
        fields: ['targetOnsetSample', 'targetOnsetSec'],
        error: 'TypeError: noteMove: give targetOnsetSample or targetOnsetSec',
      },
    ],
  },
  {
    name: 'noteStretch',
    fn: sonare.noteStretch,
    params: 'samples sampleRate ...options?',
    values: {
      samples: SIG,
      sampleRate: ALT_SR,
      options: { onsetSample: 2000, offsetSample: 8000, stretchRatio: 1.5 },
    },
    invalid: { stretchRatio: Number.NaN },
    oneOf: [
      { fields: ['stretchRatio'], error: 'TypeError: noteStretch: stretchRatio must be a number' },
    ],
  },
  // effects_separation.ts / feature_decompose.ts
  {
    name: 'harmonic',
    fn: sonare.harmonic,
    params: 'samples sampleRate',
    values: { samples: SIG, sampleRate: ALT_SR },
    invalid: { samples: EMPTY },
    inert: { sampleRate: 'median filtering in bins and frames reads no rate' },
  },
  {
    name: 'percussive',
    fn: sonare.percussive,
    params: 'samples sampleRate',
    values: { samples: SIG, sampleRate: ALT_SR },
    invalid: { samples: EMPTY },
    inert: { sampleRate: 'median filtering in bins and frames reads no rate' },
  },
  {
    name: 'hpss',
    fn: sonare.hpss,
    params: 'samples sampleRate ...options?',
    values: {
      samples: SIG,
      sampleRate: ALT_SR,
      options: {
        kernelHarmonic: 17,
        kernelPercussive: 17,
        nFft: 1024,
        hopLength: 128,
        hardMask: true,
      },
    },
    invalid: { nFft: 0 },
  },
  {
    name: 'decompose',
    fn: sonare.decompose,
    requestOnly: true,
    params: 's nComponents nIter? beta? init?',
    values: {
      s: { data: SMALL, rows: 8, cols: 10 },
      nComponents: 2,
      nIter: 20,
      beta: 1,
      init: 'nndsvd',
    },
    invalid: { nComponents: -1 },
    defaults: { init: 'random' },
  },
  {
    name: 'nnFilter',
    fn: sonare.nnFilter,
    requestOnly: true,
    params: 's aggregate? k? width?',
    values: { s: { data: SMALL, rows: 8, cols: 10 }, aggregate: 'median', k: 3, width: 2 },
    invalid: { s: { data: SMALL, rows: 1000, cols: 1000 } },
    defaults: { aggregate: 'mean' },
  },
  {
    name: 'remix',
    fn: sonare.remix,
    params: 'samples sampleRate ...options?',
    values: {
      samples: SIG,
      sampleRate: ALT_SR,
      options: { intervals: [10000, 15001, 0, 5001], alignZeros: false },
    },
    invalid: { intervals: [0] },
    oneOf: [
      {
        fields: ['intervals'],
        error: 'TypeError: remix: intervals must be an Int32Array or an array of numbers',
      },
    ],
    inert: { sampleRate: 'intervals are in samples' },
  },
  {
    name: 'remixAlignedIntervals',
    fn: sonare.remixAlignedIntervals,
    params: 'samples sampleRate ...options?',
    values: {
      samples: SIG,
      sampleRate: ALT_SR,
      options: { intervals: [10000, 15001, 0, 5001], alignZeros: false },
    },
    invalid: { intervals: [0] },
    oneOf: [
      {
        fields: ['intervals'],
        error:
          'TypeError: remixAlignedIntervals: intervals must be an Int32Array or an array of numbers',
      },
    ],
    inert: { sampleRate: 'intervals are in samples' },
  },
  // effects_spectral.ts / effects_timepitch.ts
  {
    name: 'spectralEdit',
    fn: sonare.spectralEdit,
    params: 'samples sampleRate ...options?',
    values: {
      samples: SIG,
      sampleRate: SR,
      options: {
        ops: [{ startSample: 0, endSample: 12000, lowHz: 150, highHz: 2000, gainDb: -12 }],
        nFft: 1024,
      },
    },
    invalid: { nFft: 1000 },
    oneOf: [{ fields: ['ops'], error: 'TypeError: spectralEdit: ops must be an array' }],
  },
  {
    name: 'timeStretch',
    fn: sonare.timeStretch,
    params: 'samples sampleRate ...options?',
    values: {
      samples: SIG,
      sampleRate: SR,
      options: { speedRatio: 1.25, nFft: 1024, hopLength: 128 },
    },
    invalid: { speedRatio: 0 },
    oneOf: [
      { fields: ['speedRatio'], error: 'TypeError: timeStretch: speedRatio must be a number' },
    ],
  },
  {
    name: 'pitchShift',
    fn: sonare.pitchShift,
    params: 'samples sampleRate ...options?',
    values: {
      samples: SIG,
      sampleRate: SR,
      options: { pitchSemitones: 2, nFft: 1024, hopLength: 128 },
    },
    invalid: { pitchSemitones: Number.NaN },
    oneOf: [
      {
        fields: ['pitchSemitones'],
        error: 'TypeError: pitchShift: pitchSemitones must be a number',
      },
    ],
  },
  {
    name: 'pitchCorrectToMidi',
    fn: sonare.pitchCorrectToMidi,
    params: 'samples sampleRate ...options?',
    values: { samples: SIG, sampleRate: ALT_SR, options: { currentMidi: 57, targetMidi: 59 } },
    invalid: { targetMidi: Number.NaN },
    oneOf: [
      {
        fields: ['currentMidi'],
        error: 'TypeError: pitchCorrectToMidi: currentMidi must be a number',
      },
      {
        fields: ['targetMidi'],
        error: 'TypeError: pitchCorrectToMidi: targetMidi must be a number',
      },
    ],
  },
  {
    name: 'pitchCorrectTimevarying',
    fn: sonare.pitchCorrectTimevarying,
    params: 'samples sampleRate ...options?',
    values: {
      samples: SIG,
      sampleRate: ALT_SR,
      options: { f0Hz: F0, hopLength: 256, targetMidi: 59, retuneAmount: 0.5 },
    },
    invalid: { hopLength: -1 },
    oneOf: [
      {
        fields: ['f0Hz'],
        error: 'TypeError: pitchCorrectTimevarying: f0Hz must be a Float32Array',
      },
    ],
  },
  // feature_framing.ts / feature_units.ts
  {
    name: 'preemphasis',
    fn: sonare.preemphasis,
    params: 'samples sampleRate ...options?',
    values: { samples: SIG, sampleRate: ALT_SR, options: { coef: 0.9, zi: 0.5 } },
    invalid: { samples: [0.5] },
  },
  {
    name: 'deemphasis',
    fn: sonare.deemphasis,
    params: 'samples sampleRate ...options?',
    values: { samples: SIG, sampleRate: ALT_SR, options: { coef: 0.9, zi: 0.5 } },
    invalid: { samples: [0.5] },
  },
  {
    name: 'trimSilence',
    fn: sonare.trimSilence,
    params: 'samples sampleRate ...options?',
    values: {
      samples: SIG,
      sampleRate: SR,
      options: { topDb: 30, frameLength: 1024, hopLength: 256 },
    },
    invalid: { hopLength: 0 },
  },
  {
    name: 'splitSilence',
    fn: sonare.splitSilence,
    params: 'samples sampleRate ...options?',
    values: {
      samples: SIG,
      sampleRate: SR,
      options: { topDb: 30, frameLength: 1024, hopLength: 256 },
    },
    invalid: { hopLength: 0 },
  },
  {
    name: 'trim',
    fn: sonare.trim,
    params: 'samples sampleRate ...options?',
    values: {
      samples: PADDED,
      sampleRate: ALT_SR,
      options: { thresholdDb: -20, frameLength: 512, hopLength: 64 },
    },
    invalid: { hopLength: 0 },
    inert: { sampleRate: 'frames are counted in samples' },
    controlBase: { hopLength: { options: { frameLength: 512, hopLength: 64 } } },
  },
  {
    name: 'frameSignal',
    fn: sonare.frameSignal,
    params: 'samples sampleRate ...options?',
    values: { samples: SIG, sampleRate: SR, options: { frameLength: 1024, hopLength: 256 } },
    invalid: { hopLength: 0 },
    oneOf: [
      { fields: ['frameLength'], error: 'TypeError: frameSignal: frameLength must be an integer' },
      { fields: ['hopLength'], error: 'TypeError: frameSignal: hopLength must be an integer' },
    ],
  },
  {
    name: 'fixLength',
    fn: sonare.fixLength,
    requestOnly: true,
    params: 'values targetSize padValue?',
    values: { values: SMALL, targetSize: 100, padValue: 0.5 },
    invalid: { targetSize: -1 },
    oneOf: [
      { fields: ['targetSize'], error: 'TypeError: fixLength: targetSize must be an integer' },
      { fields: ['values'], error: 'TypeError: fixLength: values must be a Float32Array' },
    ],
  },
  {
    name: 'padCenter',
    fn: sonare.padCenter,
    requestOnly: true,
    params: 'values targetSize padValue?',
    values: { values: SMALL, targetSize: 100, padValue: 0.5 },
    invalid: { targetSize: -1 },
    oneOf: [
      { fields: ['targetSize'], error: 'TypeError: padCenter: targetSize must be an integer' },
      { fields: ['values'], error: 'TypeError: padCenter: values must be a Float32Array' },
    ],
  },
  {
    name: 'vectorNormalize',
    fn: sonare.vectorNormalize,
    requestOnly: true,
    params: 'values norm? threshold?',
    values: { values: SMALL, norm: 'l1', threshold: 50 },
    invalid: { norm: 'l9' },
    controlBase: { norm: { threshold: undefined } },
    oneOf: [
      { fields: ['values'], error: 'TypeError: vectorNormalize: values must be a Float32Array' },
    ],
  },
  {
    name: 'amplitudeToDb',
    fn: sonare.amplitudeToDb,
    requestOnly: true,
    params: 'values ref? amin? topDb?',
    values: { values: SMALL, ref: 0.5, amin: 0.2, topDb: 10 },
    invalid: { amin: -1 },
    controlBase: { amin: { topDb: undefined } },
    oneOf: [
      {
        fields: ['values'],
        error: 'TypeError: amplitudeToDb: values must be a Float32Array or a Matrix2D',
      },
    ],
  },
  {
    name: 'powerToDb',
    fn: sonare.powerToDb,
    requestOnly: true,
    params: 'values ref? amin? topDb?',
    values: { values: SMALL, ref: 0.5, amin: 0.2, topDb: 5 },
    invalid: { amin: -1 },
    controlBase: { amin: { topDb: undefined } },
    oneOf: [
      {
        fields: ['values'],
        error: 'TypeError: powerToDb: values must be a Float32Array or a Matrix2D',
      },
    ],
  },
  // feature_inverse.ts
  {
    name: 'clicks',
    fn: sonare.clicks,
    requestOnly: true,
    params: 'times sampleRate? length? frequencyHz? clickDurationSec?',
    values: {
      times: new Float32Array([0.1, 0.5]),
      sampleRate: ALT_SR,
      length: 30000,
      frequencyHz: 2000,
      clickDurationSec: 0.05,
    },
    invalid: { frequencyHz: Number.NaN },
    defaults: { sampleRate: 22050 },
    oneOf: [{ fields: ['times'], error: 'TypeError: clicks: times must be a Float32Array' }],
  },
  {
    name: 'chirp',
    fn: sonare.chirp,
    requestOnly: true,
    params: 'fminHz? fmaxHz? sampleRate? durationSec? linear?',
    values: { fminHz: 200, fmaxHz: 2000, sampleRate: ALT_SR, durationSec: 0.2, linear: true },
    invalid: { durationSec: Number.NaN },
    defaults: { sampleRate: 22050 },
  },
  {
    name: 'tone',
    fn: sonare.tone,
    requestOnly: true,
    params: 'frequencyHz? sampleRate? durationSec? phase? amplitude?',
    values: { frequencyHz: 330, sampleRate: ALT_SR, durationSec: 0.2, phase: 0.5, amplitude: 0.3 },
    invalid: { durationSec: Number.NaN },
    defaults: { sampleRate: 22050 },
  },
  {
    name: 'cqtToAudio',
    fn: sonare.cqtToAudio,
    requestOnly: true,
    params: 'magnitude sampleRate hopLength? fminHz? binsPerOctave? nIter?',
    values: {
      magnitude: CQT.magnitude,
      sampleRate: ALT_SR,
      hopLength: 128,
      fminHz: 65.4,
      binsPerOctave: 24,
      nIter: 4,
    },
    invalid: { hopLength: 0 },
    oneOf: [
      { fields: ['sampleRate'], error: 'TypeError: cqtToAudio: sampleRate must be an integer' },
    ],
  },
  {
    name: 'vqtToAudio',
    fn: sonare.vqtToAudio,
    requestOnly: true,
    params: 'magnitude sampleRate hopLength? fminHz? binsPerOctave? gamma? nIter?',
    values: {
      magnitude: VQT.magnitude,
      sampleRate: ALT_SR,
      hopLength: 128,
      fminHz: 65.4,
      binsPerOctave: 24,
      gamma: 2,
      nIter: 4,
    },
    invalid: { hopLength: 0 },
    oneOf: [
      { fields: ['sampleRate'], error: 'TypeError: vqtToAudio: sampleRate must be an integer' },
    ],
  },
  {
    name: 'griffinLim',
    fn: sonare.griffinLim,
    requestOnly: true,
    params: 'magnitude nFft? hopLength? sampleRate nIter? momentum?',
    values: {
      magnitude: ST.magnitude,
      sampleRate: ALT_SR,
      nFft: 512,
      hopLength: 64,
      nIter: 4,
      momentum: 0.5,
    },
    invalid: { hopLength: 0 },
    defaults: { nFft: 512, hopLength: 128 },
    oneOf: [
      { fields: ['sampleRate'], error: 'TypeError: griffinLim: sampleRate must be an integer' },
    ],
    inert: {
      sampleRate: 'reconstruction runs in bins and frames',
      nFft: 'an omitted size is inferred from the bin count, which is the value given',
    },
  },
  {
    name: 'melToStft',
    fn: sonare.melToStft,
    requestOnly: true,
    params: 'power sampleRate? nFft? fminHz? fmaxHz? htk?',
    values: {
      power: MEL.power,
      sampleRate: ALT_SR,
      nFft: 512,
      fminHz: 50,
      fmaxHz: 8000,
      htk: true,
    },
    invalid: { nFft: 0 },
    defaults: { sampleRate: 22050 },
  },
  {
    name: 'melToAudio',
    fn: sonare.melToAudio,
    requestOnly: true,
    params: 'power sampleRate? nFft? hopLength? fminHz? fmaxHz? nIter? htk?',
    values: {
      power: MEL.power,
      sampleRate: ALT_SR,
      nFft: 512,
      hopLength: 64,
      fminHz: 50,
      fmaxHz: 8000,
      nIter: 4,
      htk: true,
    },
    invalid: { hopLength: 0 },
    defaults: { sampleRate: 22050, nFft: 2048, hopLength: 512 },
  },
  {
    name: 'mfccToMel',
    fn: sonare.mfccToMel,
    requestOnly: true,
    params: 'coefficients nMels? lifter?',
    values: { coefficients: MFCC.coefficients, nMels: 32, lifter: 22 },
    invalid: { lifter: -1 },
  },
  {
    name: 'mfccToAudio',
    fn: sonare.mfccToAudio,
    requestOnly: true,
    params: 'coefficients nMels? sampleRate? nFft? hopLength? fminHz? fmaxHz? nIter? htk? lifter?',
    values: {
      coefficients: MFCC.coefficients,
      nMels: 32,
      sampleRate: ALT_SR,
      nFft: 512,
      hopLength: 64,
      fminHz: 50,
      fmaxHz: 8000,
      nIter: 4,
      htk: true,
      lifter: 22,
    },
    invalid: { hopLength: 0 },
    defaults: { sampleRate: 22050, nFft: 2048, hopLength: 512 },
  },
  {
    name: 'phaseVocoder',
    fn: sonare.phaseVocoder,
    params: 'samples sampleRate ...options?',
    values: {
      samples: SIG,
      sampleRate: SR,
      options: { speedRatio: 1.25, nFft: 1024, hopLength: 128 },
    },
    invalid: { speedRatio: 0 },
    oneOf: [
      { fields: ['speedRatio'], error: 'TypeError: phaseVocoder: speedRatio must be a number' },
    ],
  },
  // feature_loudness.ts
  {
    name: 'ebur128LoudnessRangeLu',
    fn: sonare.ebur128LoudnessRangeLu,
    params: 'samples sampleRate ...options?',
    values: { samples: LONG, sampleRate: ALT_SR },
    invalid: { samples: EMPTY },
  },
  {
    name: 'lufs',
    fn: sonare.lufs,
    params: 'samples sampleRate ...options?',
    values: { samples: SIG, sampleRate: ALT_SR },
    invalid: { samples: EMPTY },
  },
  {
    name: 'momentaryLufs',
    fn: sonare.momentaryLufs,
    params: 'samples sampleRate ...options?',
    values: { samples: SIG, sampleRate: ALT_SR },
    invalid: { samples: EMPTY },
  },
  {
    name: 'shortTermLufs',
    fn: sonare.shortTermLufs,
    params: 'samples sampleRate ...options?',
    values: { samples: LONG, sampleRate: ALT_SR },
    invalid: { samples: EMPTY },
  },
  {
    name: 'lufsMultichannel',
    fn: sonare.lufsMultichannel,
    requestOnly: true,
    params: 'channels sampleRate',
    values: { channels: [SIG, SIG2], sampleRate: ALT_SR },
    invalid: { channels: [EMPTY, EMPTY] },
  },
  {
    name: 'lufsSeriesMultichannel',
    fn: sonare.lufsSeriesMultichannel,
    requestOnly: true,
    params: 'channels sampleRate',
    values: { channels: [SIG, SIG2], sampleRate: ALT_SR },
    invalid: { channels: [EMPTY, EMPTY] },
  },
  // feature_pitch.ts
  {
    name: 'chroma',
    fn: sonare.chroma,
    params: 'samples sampleRate ...options?',
    values: { samples: SIG, sampleRate: ALT_SR, options: { nFft: 1024, hopLength: 256 } },
    invalid: { hopLength: 0 },
  },
  {
    name: 'chromaCens',
    fn: sonare.chromaCens,
    params: 'samples sampleRate ...options?',
    values: { samples: SHORT, sampleRate: ALT_SR, options: { hopLength: 1024, binsPerOctave: 24 } },
    invalid: { hopLength: 0 },
  },
  {
    name: 'chromaCqt',
    fn: sonare.chromaCqt,
    params: 'samples sampleRate ...options?',
    values: { samples: SHORT, sampleRate: ALT_SR, options: { hopLength: 1024, binsPerOctave: 24 } },
    invalid: { hopLength: 0 },
  },
  {
    name: 'bassChroma',
    fn: sonare.bassChroma,
    params: 'samples sampleRate ...options?',
    values: { samples: SHORT, sampleRate: ALT_SR, options: { hopLength: 1024 } },
    invalid: { hopLength: 0 },
  },
  {
    name: 'cqt',
    fn: sonare.cqt,
    params: 'samples sampleRate ...options?',
    values: {
      samples: SHORT,
      sampleRate: ALT_SR,
      options: { hopLength: 256, fminHz: 65.4, nBins: 48, binsPerOctave: 24 },
    },
    invalid: { hopLength: 0 },
  },
  {
    name: 'pseudoCqt',
    fn: sonare.pseudoCqt,
    params: 'samples sampleRate ...options?',
    values: {
      samples: SHORT,
      sampleRate: ALT_SR,
      options: { hopLength: 256, fminHz: 65.4, nBins: 48, binsPerOctave: 24 },
    },
    invalid: { hopLength: 0 },
  },
  {
    name: 'hybridCqt',
    fn: sonare.hybridCqt,
    params: 'samples sampleRate ...options?',
    values: {
      samples: SHORT,
      sampleRate: ALT_SR,
      options: { hopLength: 256, fminHz: 65.4, nBins: 48, binsPerOctave: 24 },
    },
    invalid: { hopLength: 0 },
  },
  {
    name: 'vqt',
    fn: sonare.vqt,
    params: 'samples sampleRate ...options?',
    values: {
      samples: SHORT,
      sampleRate: ALT_SR,
      options: { hopLength: 256, fminHz: 65.4, nBins: 48, binsPerOctave: 24, gamma: 5 },
    },
    invalid: { hopLength: 0 },
  },
  {
    name: 'estimateTuning',
    fn: sonare.estimateTuning,
    params: 'samples sampleRate ...options?',
    values: {
      samples: SIG,
      sampleRate: ALT_SR,
      options: { nFft: 1024, hopLength: 64, resolution: 0.001, binsPerOctave: 24 },
    },
    invalid: { hopLength: 0 },
  },
  {
    name: 'piptrack',
    fn: sonare.piptrack,
    params: 'samples sampleRate ...options?',
    values: {
      samples: SIG,
      sampleRate: ALT_SR,
      options: { nFft: 1024, hopLength: 256, fminHz: 200, fmaxHz: 1000, threshold: 0.3 },
    },
    invalid: { hopLength: 0 },
  },
  {
    name: 'pitchYin',
    fn: sonare.pitchYin,
    params: 'samples sampleRate ...options?',
    values: {
      samples: TONE_NOISY_TAIL,
      sampleRate: ALT_SR,
      options: {
        frameLength: 1024,
        hopLength: 256,
        f0MinHz: 250,
        f0MaxHz: 500,
        threshold: 0.5,
      },
    },
    invalid: { hopLength: 0 },
  },
  {
    name: 'pitchPyin',
    fn: sonare.pitchPyin,
    params: 'samples sampleRate ...options?',
    values: {
      samples: TONE,
      sampleRate: ALT_SR,
      options: {
        frameLength: 1024,
        hopLength: 256,
        f0MinHz: 150,
        f0MaxHz: 400,
        threshold: 0.2,
        fillNa: true,
      },
    },
    invalid: { hopLength: 0 },
  },
  {
    name: 'pitchTuning',
    fn: sonare.pitchTuning,
    requestOnly: true,
    params: 'frequencies resolution? binsPerOctave?',
    values: { frequencies: new Float32Array([224, 448, 672]), resolution: 0.05, binsPerOctave: 24 },
    invalid: { resolution: 0 },
    oneOf: [
      {
        fields: ['frequencies'],
        error: 'TypeError: pitchTuning: frequencies must be a Float32Array',
      },
    ],
  },
  {
    name: 'nnlsChroma',
    fn: sonare.nnlsChroma,
    params: 'samples sampleRate ...options?',
    values: {
      samples: SIG,
      sampleRate: ALT_SR,
      options: { hopLength: 1024, enableStftBlend: false },
    },
    invalid: { hopLength: -1 },
  },
  // feature_rhythm.ts
  {
    name: 'onsetStrength',
    fn: sonare.onsetStrength,
    params: 'samples sampleRate ...options?',
    values: {
      samples: SIG,
      sampleRate: ALT_SR,
      options: { nFft: 1024, hopLength: 256, nMels: 64 },
    },
    invalid: { hopLength: -1 },
  },
  {
    name: 'onsetStrengthMulti',
    fn: sonare.onsetStrengthMulti,
    params: 'samples sampleRate ...options?',
    values: {
      samples: SIG,
      sampleRate: ALT_SR,
      options: { nFft: 1024, hopLength: 256, nMels: 64, nBands: 6 },
    },
    invalid: { hopLength: 0 },
  },
  {
    name: 'onsetBacktrack',
    fn: sonare.onsetBacktrack,
    requestOnly: true,
    params: 'events energy',
    values: { events: [5, 20, 40], energy: ENV },
    invalid: { events: [1.5] },
    oneOf: [
      { fields: ['energy'], error: 'TypeError: onsetBacktrack: energy must be a Float32Array' },
    ],
  },
  {
    name: 'peakPick',
    fn: sonare.peakPick,
    requestOnly: true,
    params: 'values preMax postMax preAvg postAvg delta wait',
    values: { values: ENV, preMax: 2, postMax: 2, preAvg: 4, postAvg: 4, delta: 0.05, wait: 3 },
    invalid: { wait: -1 },
    oneOf: [
      { fields: ['wait'], error: 'TypeError: peakPick: wait must be an integer' },
      { fields: ['delta'], error: 'TypeError: peakPick: delta must be a number' },
      { fields: ['postAvg'], error: 'TypeError: peakPick: postAvg must be an integer' },
      { fields: ['preAvg'], error: 'TypeError: peakPick: preAvg must be an integer' },
      { fields: ['postMax'], error: 'TypeError: peakPick: postMax must be an integer' },
      { fields: ['preMax'], error: 'TypeError: peakPick: preMax must be an integer' },
      { fields: ['values'], error: 'TypeError: peakPick: values must be a Float32Array' },
    ],
  },
  {
    name: 'tempogram',
    fn: sonare.tempogram,
    requestOnly: true,
    params: 'onsetEnvelope sampleRate? hopLength? winLength? mode? center? norm?',
    values: {
      onsetEnvelope: ENV,
      sampleRate: ALT_SR,
      hopLength: 256,
      winLength: 64,
      mode: 'cosine',
      center: false,
      norm: false,
    },
    invalid: { winLength: 0 },
    defaults: { sampleRate: 22050 },
    controlBase: { norm: { mode: undefined }, winLength: { center: undefined } },
    inert: {
      sampleRate: 'the lag axis is in frames',
      hopLength: 'the lag axis is in frames',
    },
    oneOf: [
      {
        fields: ['onsetEnvelope'],
        error: 'TypeError: tempogram: onsetEnvelope must be a Float32Array',
      },
    ],
  },
  {
    name: 'cyclicTempogram',
    fn: sonare.cyclicTempogram,
    requestOnly: true,
    params: 'onsetEnvelope sampleRate hopLength? winLength? bpmMin? nBins?',
    values: {
      onsetEnvelope: ENV,
      sampleRate: ALT_SR,
      hopLength: 384,
      winLength: 128,

      bpmMin: 40,
      nBins: 24,
    },
    invalid: { winLength: 0 },
    oneOf: [
      {
        fields: ['onsetEnvelope'],
        error: 'TypeError: cyclicTempogram: onsetEnvelope must be a Float32Array',
      },
      {
        fields: ['sampleRate'],
        error: 'TypeError: cyclicTempogram: sampleRate must be an integer',
      },
    ],
  },
  {
    name: 'fourierTempogram',
    fn: sonare.fourierTempogram,
    requestOnly: true,
    params: 'onsetEnvelope sampleRate? hopLength? winLength? center?',
    values: {
      onsetEnvelope: ENV,
      sampleRate: ALT_SR,
      hopLength: 256,
      winLength: 64,
      center: false,
    },
    invalid: { winLength: 0 },
    defaults: { sampleRate: 22050 },
    controlBase: { winLength: { center: undefined } },
    inert: {
      sampleRate: 'the frequency axis is in frames',
      hopLength: 'the frequency axis is in frames',
    },
    oneOf: [
      {
        fields: ['onsetEnvelope'],
        error: 'TypeError: fourierTempogram: onsetEnvelope must be a Float32Array',
      },
    ],
  },
  {
    name: 'plp',
    fn: sonare.plp,
    requestOnly: true,
    params: 'onsetEnvelope sampleRate? hopLength? bpmMin? bpmMax? winLength?',
    values: {
      onsetEnvelope: ENV,
      sampleRate: ALT_SR,
      hopLength: 256,
      bpmMin: 130,
      bpmMax: 250,
      winLength: 128,
    },
    invalid: { winLength: 0 },
    defaults: { sampleRate: 22050 },
    oneOf: [
      { fields: ['onsetEnvelope'], error: 'TypeError: plp: onsetEnvelope must be a Float32Array' },
    ],
  },
  {
    name: 'tempogramRatio',
    fn: sonare.tempogramRatio,
    requestOnly: true,
    params: 'tempogram sampleRate? hopLength? factors?',
    values: {
      tempogram: TG,
      sampleRate: ALT_SR,
      hopLength: 256,
      factors: new Float32Array([0.5, 1, 2]),
    },
    invalid: { hopLength: 0 },
    defaults: { sampleRate: 22050 },
    inert: {
      sampleRate: 'the ratio is taken between lag bins',
      hopLength: 'the ratio is taken between lag bins',
    },
  },
  // feature_spectral.ts
  {
    name: 'stft',
    fn: sonare.stft,
    params: 'samples sampleRate ...options?',
    values: { samples: SIG, sampleRate: ALT_SR, options: { nFft: 1024, hopLength: 256 } },
    invalid: { hopLength: 0 },
  },
  {
    name: 'reassignedSpectrogram',
    fn: sonare.reassignedSpectrogram,
    params: 'samples sampleRate ...options?',
    values: {
      samples: SIG,
      sampleRate: ALT_SR,
      options: { nFft: 1024, hopLength: 256, refPower: 0.5, fillNan: true },
    },
    invalid: { hopLength: 0 },
  },
  {
    name: 'melSpectrogram',
    fn: sonare.melSpectrogram,
    params: 'samples sampleRate ...options?',
    values: {
      samples: SIG,
      sampleRate: ALT_SR,
      options: { nFft: 1024, hopLength: 256, nMels: 64, fminHz: 50, fmaxHz: 8000, htk: true },
    },
    invalid: { hopLength: 0 },
  },
  {
    name: 'mfcc',
    fn: sonare.mfcc,
    params: 'samples sampleRate ...options?',
    values: {
      samples: SIG,
      sampleRate: ALT_SR,
      options: {
        nFft: 1024,
        hopLength: 256,
        nMels: 64,
        nMfcc: 13,
        fminHz: 50,
        fmaxHz: 8000,
        htk: true,
        lifter: 22,
      },
    },
    invalid: { hopLength: 0 },
  },
  {
    name: 'melDelta',
    fn: sonare.melDelta,
    requestOnly: true,
    params: 'features width?',
    values: { features: MFCC.coefficients, width: 5 },
    invalid: { width: 4 },
  },
  {
    name: 'pcen',
    fn: sonare.pcen,
    requestOnly: true,
    params: 'values gain? timeConstant?',
    values: { values: MEL.power, gain: 0.5, timeConstant: 0.2 },
    invalid: { gain: Number.NaN },
  },
  {
    name: 'polyFeatures',
    fn: sonare.polyFeatures,
    params: 'samples sampleRate ...options?',
    values: { samples: SIG, sampleRate: ALT_SR, options: { nFft: 1024, hopLength: 256, order: 2 } },
    invalid: { hopLength: 0 },
  },
  {
    name: 'spectralBandwidth',
    fn: sonare.spectralBandwidth,
    params: 'samples sampleRate ...options?',
    values: { samples: SIG, sampleRate: ALT_SR, options: { nFft: 1024, hopLength: 256, p: 3 } },
    invalid: { hopLength: 0 },
  },
  {
    name: 'spectralCentroid',
    fn: sonare.spectralCentroid,
    params: 'samples sampleRate ...options?',
    values: { samples: SIG, sampleRate: ALT_SR, options: { nFft: 1024, hopLength: 256 } },
    invalid: { hopLength: 0 },
  },
  {
    name: 'spectralContrast',
    fn: sonare.spectralContrast,
    params: 'samples sampleRate ...options?',
    values: {
      samples: SIG,
      sampleRate: ALT_SR,
      options: { nFft: 1024, hopLength: 256, nBands: 4, fminHz: 100, quantile: 0.1 },
    },
    invalid: { hopLength: 0 },
  },
  {
    name: 'spectralFlatness',
    fn: sonare.spectralFlatness,
    params: 'samples sampleRate ...options?',
    values: { samples: SIG, sampleRate: ALT_SR, options: { nFft: 1024, hopLength: 256 } },
    invalid: { hopLength: 0 },
  },
  {
    name: 'spectralFlux',
    fn: sonare.spectralFlux,
    params: 'samples sampleRate ...options?',
    values: { samples: SIG, sampleRate: ALT_SR, options: { nFft: 1024, hopLength: 256, lag: 2 } },
    invalid: { hopLength: 0 },
  },
  {
    name: 'spectralRolloff',
    fn: sonare.spectralRolloff,
    params: 'samples sampleRate ...options?',
    values: {
      samples: SIG,
      sampleRate: ALT_SR,
      options: { nFft: 1024, hopLength: 256, rollPercent: 0.5 },
    },
    invalid: { hopLength: 0 },
  },
  {
    name: 'rmsEnergy',
    fn: sonare.rmsEnergy,
    params: 'samples sampleRate ...options?',
    values: { samples: SIG, sampleRate: ALT_SR, options: { frameLength: 1024, hopLength: 256 } },
    invalid: { hopLength: 0 },
  },
  {
    name: 'zeroCrossingRate',
    fn: sonare.zeroCrossingRate,
    params: 'samples sampleRate ...options?',
    values: { samples: SIG, sampleRate: ALT_SR, options: { frameLength: 1024, hopLength: 256 } },
    invalid: { hopLength: 0 },
  },
  {
    name: 'zeroCrossings',
    fn: sonare.zeroCrossings,
    params: 'samples sampleRate ...options?',
    values: {
      samples: SIG,
      sampleRate: ALT_SR,
      options: { threshold: 0.01, refMagnitude: true, pad: false, zeroPos: false },
    },
    invalid: { threshold: Number.NaN },
  },
  {
    name: 'fixFrames',
    fn: sonare.fixFrames,
    requestOnly: true,
    params: 'frames xMin? xMax? pad?',
    values: { frames: [3, 9, 40, 70], xMin: 5, xMax: 60, pad: false },
    invalid: { xMin: 1.5 },
  },
  {
    name: 'tonnetz',
    fn: sonare.tonnetz,
    requestOnly: true,
    params: 'chromagram',
    values: { chromagram: CHROMA.features },
    invalid: { chromagram: { data: new Float32Array(0), rows: 12, cols: 0 } },
  },
  // mastering
  {
    name: 'masteringNormalizeLoudness',
    fn: sonare.masteringNormalizeLoudness,
    params: 'samples sampleRate ...options?',
    values: { samples: SIG, sampleRate: ALT_SR, options: { targetLufs: -18, ceilingDbtp: -3 } },
    invalid: { targetLufs: Number.NaN },
    defaults: { truePeakOversample: 4 },
  },
  {
    name: 'masterAudio',
    fn: sonare.masterAudio,
    params: 'samples sampleRate ...options?',
    values: {
      samples: SIG,
      sampleRate: ALT_SR,
      options: {
        preset: 'speech',
        overrides: { loudness: { targetLufs: -20 } },
        onProgress: PROGRESS,
      },
    },
    invalid: { preset: 'no-such-preset' },
    oneOf: [
      {
        fields: ['preset', 'overrides'],
        error: 'TypeError: masterAudio: give preset or overrides',
      },
    ],
  },
  {
    name: 'masterAudioAsync',
    fn: sonare.masterAudioAsync,
    params: 'samples sampleRate ...options?',
    values: {
      samples: SIG,
      sampleRate: ALT_SR,
      options: { preset: 'speech', overrides: { loudness: { targetLufs: -20 } } },
    },
    invalid: { preset: 'no-such-preset' },
    oneOf: [
      {
        fields: ['preset', 'overrides'],
        error: 'TypeError: masterAudioAsync: give preset or overrides',
      },
    ],
  },
  {
    name: 'masterAudioStereo',
    fn: sonare.masterAudioStereo,
    requestOnly: true,
    params: 'left right sampleRate preset? overrides? onProgress?',
    values: {
      left: SIG,
      right: SIG2,
      sampleRate: ALT_SR,
      preset: 'speech',
      overrides: { loudness: { targetLufs: -20 } },
      onProgress: PROGRESS,
    },
    invalid: { preset: 'no-such-preset' },
    oneOf: [
      {
        fields: ['preset', 'overrides'],
        error: 'TypeError: masterAudioStereo: give preset or overrides',
      },
    ],
  },
  {
    name: 'masterAudioStereoAsync',
    fn: sonare.masterAudioStereoAsync,
    requestOnly: true,
    params: 'left right sampleRate preset? overrides?',
    values: {
      left: SIG,
      right: SIG2,
      sampleRate: ALT_SR,
      preset: 'speech',
      overrides: { loudness: { targetLufs: -20 } },
    },
    invalid: { preset: 'no-such-preset' },
    oneOf: [
      {
        fields: ['preset', 'overrides'],
        error: 'TypeError: masterAudioStereoAsync: give preset or overrides',
      },
    ],
  },
  {
    name: 'masteringApplyProcessor',
    fn: sonare.masteringApplyProcessor,
    params: 'samples sampleRate ...options?',
    values: {
      samples: SIG,
      sampleRate: ALT_SR,
      options: { processor: 'dynamics.compressor', params: { ratio: 4, thresholdDb: -30 } },
    },
    invalid: { processor: 'no.such' },
    oneOf: [
      {
        fields: ['processor'],
        error: 'TypeError: masteringApplyProcessor: processor must be a string',
      },
    ],
  },
  {
    name: 'masteringApplyProcessorStereo',
    fn: sonare.masteringApplyProcessorStereo,
    requestOnly: true,
    params: 'processor left right sampleRate params?',
    values: {
      processor: 'stereo.imager',
      left: SIG,
      right: SIG2,
      sampleRate: ALT_SR,
      params: { width: 1.6 },
    },
    invalid: { processor: 'no.such' },
    oneOf: [
      {
        fields: ['processor'],
        error: 'TypeError: masteringApplyProcessorStereo: processor must be a string',
      },
    ],
  },
  {
    name: 'masteringApplyPairProcessor',
    fn: sonare.masteringApplyPairProcessor,
    requestOnly: true,
    params: 'processor source reference sampleRate params?',
    values: {
      processor: 'match.abCrossfade',
      source: SIG,
      reference: SIG2,
      sampleRate: ALT_SR,
      params: { mix: 0.3 },
    },
    invalid: { processor: 'no.such' },
    oneOf: [
      {
        fields: ['processor'],
        error: 'TypeError: masteringApplyPairProcessor: processor must be a string',
      },
    ],
  },
  {
    name: 'masteringApplyPairProcessorStereo',
    fn: sonare.masteringApplyPairProcessorStereo,
    requestOnly: true,
    params: 'processor sourceLeft sourceRight referenceLeft referenceRight sampleRate params?',
    values: {
      processor: 'match.abCrossfade',
      sourceLeft: SIG,
      sourceRight: SIG2,
      referenceLeft: SIG2,
      referenceRight: SIG,
      sampleRate: ALT_SR,
      params: { mix: 0.3 },
    },
    invalid: { processor: 'no.such' },
    oneOf: [
      {
        fields: ['processor'],
        error: 'TypeError: masteringApplyPairProcessorStereo: processor must be a string',
      },
    ],
  },
  {
    name: 'masteringAnalyzePair',
    fn: sonare.masteringAnalyzePair,
    requestOnly: true,
    params: 'analysis source reference sampleRate params?',
    values: {
      analysis: 'match.tonalBalanceLogBands',
      source: SIG,
      reference: SIG2,
      sampleRate: ALT_SR,
      params: { bandsPerOctave: 2, highHz: 8000 },
    },
    invalid: { analysis: 'no.such' },
    oneOf: [
      { fields: ['analysis'], error: 'TypeError: masteringAnalyzePair: analysis must be a string' },
    ],
  },
  {
    name: 'masteringAnalyzeStereo',
    fn: sonare.masteringAnalyzeStereo,
    requestOnly: true,
    params: 'analysis left right sampleRate params?',
    values: {
      analysis: 'stereo.monoCompatCheckLogBands',
      left: SIG,
      right: SIG2,
      sampleRate: ALT_SR,
      params: { bandsPerOctave: 2, highHz: 8000 },
    },
    invalid: { analysis: 'no.such' },
    oneOf: [
      {
        fields: ['analysis'],
        error: 'TypeError: masteringAnalyzeStereo: analysis must be a string',
      },
    ],
  },
  {
    name: 'masteringAssistantSuggest',
    fn: sonare.masteringAssistantSuggest,
    params: 'samples sampleRate ...options?',
    values: { samples: SIG, sampleRate: ALT_SR, options: { targetLufs: -13 } },
    invalid: { targetLufs: Number.NaN },
  },
  {
    name: 'masteringAudioProfile',
    fn: sonare.masteringAudioProfile,
    params: 'samples sampleRate ...options?',
    values: { samples: SIG, sampleRate: ALT_SR, options: { nFft: 1024, hopLength: 256 } },
    invalid: { hopLength: -1 },
  },
  {
    name: 'masteringStreamingPreview',
    fn: sonare.masteringStreamingPreview,
    params: 'samples sampleRate ...options?',
    values: {
      samples: SIG,
      sampleRate: ALT_SR,
      options: { platforms: [{ name: 'quiet', targetLufs: -24, ceilingDbtp: -3 }] },
    },
    invalid: { platforms: [{ name: 'quiet', targetLufs: Number.NaN, ceilingDbtp: -3 }] },
  },
  {
    name: 'streamingLoudnessGain',
    fn: sonare.streamingLoudnessGain,
    params: 'samples sampleRate ...options?',
    values: {
      samples: SIG,
      sampleRate: ALT_SR,
      options: { config: { loudness: { targetLufs: -18 } } },
    },
    invalid: { config: { loudness: { targetLufs: Number.NaN } } },
  },
  {
    name: 'masteringDynamicsCompressor',
    fn: sonare.masteringDynamicsCompressor,
    params: 'samples sampleRate ...options?',
    values: { samples: SIG, sampleRate: ALT_SR, options: { thresholdDb: -30, ratio: 6 } },
    invalid: { ratio: Number.NaN },
  },
  {
    name: 'masteringDynamicsGate',
    fn: sonare.masteringDynamicsGate,
    params: 'samples sampleRate ...options?',
    values: { samples: SIG, sampleRate: ALT_SR, options: { thresholdDb: -20, rangeDb: -30 } },
    invalid: { thresholdDb: Number.NaN },
  },
  {
    name: 'masteringDynamicsTransientShaper',
    fn: sonare.masteringDynamicsTransientShaper,
    params: 'samples sampleRate ...options?',
    values: { samples: SIG, sampleRate: ALT_SR, options: { attackGainDb: 6, sustainGainDb: -3 } },
    invalid: { attackGainDb: Number.NaN },
  },
  {
    name: 'normalize',
    fn: sonare.normalize,
    params: 'samples sampleRate ...options?',
    values: { samples: SIG, sampleRate: ALT_SR, options: { targetDb: -6, mode: 'rms' } },
    invalid: { mode: 'loud' },
    inert: { sampleRate: 'peak and RMS gain read no rate' },
  },
  // effects_note_ops.ts / effects_percussive.ts / effects_timepitch.ts / feature_decompose.ts
  {
    name: 'autoTune',
    fn: sonare.autoTune,
    params: 'samples sampleRate ...options?',
    values: {
      samples: TONE,
      sampleRate: ALT_SR,
      options: { key: { root: 9, mode: 'minor' }, retuneAmount: 0.5 },
    },
    invalid: { key: { root: 12, mode: 'minor' } },
  },
  {
    name: 'decomposeStems',
    fn: sonare.decomposeStems,
    params: 'samples sampleRate ...options?',
    values: {
      samples: SHORT,
      sampleRate: SR,
      options: { nComponents: 2, nFft: 512, hopLength: 64, nIter: 8, beta: 1, maskPower: 2 },
    },
    invalid: { nComponents: -1 },
  },
  {
    name: 'extractNotes',
    fn: sonare.extractNotes,
    params: 'samples sampleRate ...options?',
    values: {
      samples: TONE,
      sampleRate: SR,
      options: {
        ...NOTE_TRACK,
        segmentationThresholdCents: 150,
        minNoteMs: 100,
        referenceHz: 432,
        voicedThreshold: 0.7,
      },
    },
    invalid: { frameRate: -1 },
    oneOf: [
      { fields: ['f0Hz'], error: 'TypeError: extractNotes: f0Hz must be a Float32Array' },
      {
        fields: ['frameRate'],
        error: 'TypeError: extractNotes: frameRate must be a number',
      },
      {
        fields: ['voicedProb', 'voiced'],
        error: 'TypeError: extractNotes: voicedProb and voiced must not both be omitted',
      },
    ],
  },
  {
    name: 'splitNote',
    fn: sonare.splitNote,
    params: 'samples sampleRate ...options?',
    values: {
      samples: TONE,
      sampleRate: SR,
      options: { ...NOTE_TRACK, notes: NOTE_SET, index: 3, frame: 40, referenceHz: 432 },
    },
    invalid: { index: -1 },
    oneOf: [
      { fields: ['f0Hz'], error: 'TypeError: splitNote: f0Hz must be a Float32Array' },
      { fields: ['frameRate'], error: 'TypeError: splitNote: frameRate must be a number' },
      {
        fields: ['voicedProb', 'voiced'],
        error: 'TypeError: splitNote: voicedProb and voiced must not both be omitted',
      },
      { fields: ['notes'], error: 'TypeError: splitNote: notes must be an array' },
      { fields: ['index'], error: 'TypeError: splitNote: index must be an integer' },
      {
        fields: ['frame', 'frameSec'],
        error: 'TypeError: splitNote: give frame or frameSec',
      },
    ],
  },
  {
    name: 'mergeNotes',
    fn: sonare.mergeNotes,
    params: 'samples sampleRate ...options?',
    values: {
      samples: TONE,
      sampleRate: SR,
      options: { ...NOTE_TRACK, notes: NOTE_SET, first: 0, last: 1, referenceHz: 432 },
    },
    invalid: { first: 1 },
    oneOf: [
      { fields: ['f0Hz'], error: 'TypeError: mergeNotes: f0Hz must be a Float32Array' },
      { fields: ['frameRate'], error: 'TypeError: mergeNotes: frameRate must be a number' },
      {
        fields: ['voicedProb', 'voiced'],
        error: 'TypeError: mergeNotes: voicedProb and voiced must not both be omitted',
      },
      { fields: ['notes'], error: 'TypeError: mergeNotes: notes must be an array' },
      { fields: ['first'], error: 'TypeError: mergeNotes: first must be an integer' },
      { fields: ['last'], error: 'TypeError: mergeNotes: last must be an integer' },
    ],
  },
  {
    name: 'renderNotes',
    fn: sonare.renderNotes,
    params: 'samples sampleRate ...options?',
    values: {
      samples: TONE,
      sampleRate: SR,
      options: {
        notes: NOTE_SET.map((note) => ({ ...note, edit: { ...note.edit, gainDb: -6 } })),
        fadeMs: 40,
      },
    },
    invalid: { notes: 'none' },
    oneOf: [{ fields: ['notes'], error: 'TypeError: renderNotes: notes must be an array' }],
  },
  {
    name: 'extractPercussiveEvents',
    fn: sonare.extractPercussiveEvents,
    params: 'samples sampleRate ...options?',
    values: {
      samples: SIG,
      sampleRate: SR,
      options: { onsetWait: 20, maxEventMs: 120 },
    },
    invalid: { minPercussiveRatio: 2 },
  },
  {
    name: 'renderPercussiveEvents',
    fn: sonare.renderPercussiveEvents,
    params: 'samples sampleRate ...options?',
    values: {
      samples: SIG,
      sampleRate: SR,
      options: {
        events: PERCUSSIVE_EVENTS.map((event) => ({
          ...event,
          edit: { ...event.edit, gainDb: -6 },
        })),
        fadeMs: 30,
      },
    },
    invalid: { events: 'none' },
    oneOf: [
      { fields: ['events'], error: 'TypeError: renderPercussiveEvents: events must be an array' },
    ],
  },
  // repair
  {
    name: 'masteringRepairDetectClicks',
    fn: sonare.masteringRepairDetectClicks,
    params: 'samples sampleRate ...options?',
    values: { samples: CLICKY, sampleRate: ALT_SR, options: { neighborRatio: 8 } },
    invalid: { neighborRatio: Number.NaN },
  },
  {
    name: 'masteringRepairDetectClipping',
    fn: sonare.masteringRepairDetectClipping,
    params: 'samples sampleRate ...options?',
    values: { samples: CLIPPED, sampleRate: ALT_SR, options: { clipThresholdDb: -20 } },
    invalid: { clipThresholdDb: 1 },
  },
  {
    name: 'masteringRepairDetectCrackle',
    fn: sonare.masteringRepairDetectCrackle,
    params: 'samples sampleRate ...options?',
    values: { samples: CLICKY, sampleRate: ALT_SR, options: { threshold: 5 } },
    invalid: { threshold: Number.NaN },
  },
  {
    name: 'masteringRepairDetectHum',
    fn: sonare.masteringRepairDetectHum,
    params: 'samples sampleRate ...options?',
    values: {
      samples: HUMMED,
      sampleRate: ALT_SR,
      options: { fundamentalHz: 60, searchRangeHz: 5 },
    },
    invalid: { fundamentalHz: Number.NaN },
  },
  {
    name: 'masteringRepairDetectNoiseFloor',
    fn: sonare.masteringRepairDetectNoiseFloor,
    params: 'samples sampleRate ...options?',
    values: { samples: SIG, sampleRate: ALT_SR, options: { nFft: 512 } },
    invalid: { nFft: -1 },
  },
  {
    name: 'masteringRepairDetectReverb',
    fn: sonare.masteringRepairDetectReverb,
    params: 'samples sampleRate ...options?',
    values: { samples: SIG, sampleRate: ALT_SR, options: { nFft: 512 } },
    invalid: { nFft: -1 },
  },
  {
    name: 'masteringRepairDetectTrimRange',
    fn: sonare.masteringRepairDetectTrimRange,
    params: 'samples sampleRate ...options?',
    values: { samples: PADDED, sampleRate: ALT_SR, options: { thresholdDb: -20 } },
    invalid: { thresholdDb: Number.NaN },
  },
  {
    name: 'masteringRepairDeclick',
    fn: sonare.masteringRepairDeclick,
    params: 'samples sampleRate ...options?',
    values: { samples: CLICKY, sampleRate: ALT_SR, options: { lpcOrder: 4, maxClickSamples: 1 } },
    invalid: { lpcOrder: -1 },
    inert: { sampleRate: 'clicks are found and refilled in samples' },
    controlBase: { lpcOrder: { options: { lpcOrder: 4 } } },
  },
  {
    name: 'masteringRepairDeclip',
    fn: sonare.masteringRepairDeclip,
    params: 'samples sampleRate ...options?',
    values: {
      samples: CLIPPED,
      sampleRate: ALT_SR,
      options: { clipThresholdDb: -20, lpcOrder: 8 },
    },
    invalid: { clipThresholdDb: 1 },
    inert: { sampleRate: 'clipped runs are found and refilled in samples' },
  },
  {
    name: 'masteringRepairDecrackle',
    fn: sonare.masteringRepairDecrackle,
    params: 'samples sampleRate ...options?',
    values: { samples: CLICKY, sampleRate: ALT_SR, options: { threshold: 5 } },
    invalid: { threshold: Number.NaN },
    inert: { sampleRate: 'crackle is found in samples' },
  },
  {
    name: 'masteringRepairDehum',
    fn: sonare.masteringRepairDehum,
    params: 'samples sampleRate ...options?',
    values: { samples: HUMMED, sampleRate: ALT_SR, options: { fundamentalHz: 60, harmonics: 2 } },
    invalid: { fundamentalHz: Number.NaN },
  },
  {
    name: 'masteringRepairDenoiseClassical',
    fn: sonare.masteringRepairDenoiseClassical,
    params: 'samples sampleRate ...options?',
    values: { samples: SIG, sampleRate: ALT_SR, options: { reductionDb: 20, nFft: 512 } },
    invalid: { reductionDb: Number.NaN },
    inert: { sampleRate: 'the STFT runs in bins and frames' },
  },
  {
    name: 'masteringRepairDereverbClassical',
    fn: sonare.masteringRepairDereverbClassical,
    params: 'samples sampleRate ...options?',
    values: { samples: SIG, sampleRate: ALT_SR, options: { t60Sec: 1.2, nFft: 512 } },
    invalid: { t60Sec: Number.NaN },
  },
  {
    name: 'masteringRepairDereverbConfigForRoom',
    fn: sonare.masteringRepairDereverbConfigForRoom,
    requestOnly: true,
    params: 'estimate ...config?',
    values: {
      estimate: {
        volume: 2500,
        lengthM: 0,
        widthM: 0,
        heightM: 0,
        drrDb: 0,
        confidence: 0,
        bandAbsorption: new Float32Array(0),
        rt60Bands: new Float32Array([0.9, 0.9, 1, 1.2, 0.9, 0.9]),
      },
      config: { nFft: 512, attenuation: 0.3 },
    },
    invalid: { estimate: 'room' },
  },
  {
    name: 'masteringRepairTrimSilence',
    fn: sonare.masteringRepairTrimSilence,
    params: 'samples sampleRate ...options?',
    values: { samples: SIG, sampleRate: ALT_SR, options: { paddingSamples: 300 } },
    invalid: { paddingSamples: 0.5 },
    inert: { sampleRate: 'the threshold mode counts samples, not seconds' },
  },
  // metering
  {
    name: 'meteringPeakDb',
    fn: sonare.meteringPeakDb,
    params: 'samples sampleRate ...options?',
    values: { samples: SIG, sampleRate: ALT_SR },
    invalid: { samples: EMPTY },
    inert: { sampleRate: 'a sample peak reads no rate' },
  },
  {
    name: 'meteringRmsDb',
    fn: sonare.meteringRmsDb,
    params: 'samples sampleRate ...options?',
    values: { samples: SIG, sampleRate: ALT_SR },
    invalid: { samples: EMPTY },
    inert: { sampleRate: 'a whole-buffer RMS reads no rate' },
  },
  {
    name: 'meteringCrestFactorDb',
    fn: sonare.meteringCrestFactorDb,
    params: 'samples sampleRate ...options?',
    values: { samples: SIG, sampleRate: ALT_SR },
    invalid: { samples: EMPTY },
    inert: { sampleRate: 'a peak-to-RMS ratio reads no rate' },
  },
  {
    name: 'meteringDcOffset',
    fn: sonare.meteringDcOffset,
    params: 'samples sampleRate ...options?',
    values: { samples: SIG, sampleRate: ALT_SR },
    invalid: { samples: EMPTY },
    inert: { sampleRate: 'a mean reads no rate' },
  },
  {
    name: 'meteringSilenceRatio',
    fn: sonare.meteringSilenceRatio,
    params: 'samples sampleRate ...options?',
    values: {
      samples: SIG,
      sampleRate: ALT_SR,
      options: { thresholdDb: -20, frameLength: 256, hopLength: 64 },
    },
    invalid: { hopLength: 0 },
    inert: { sampleRate: 'frames are counted in samples' },
  },
  {
    name: 'meteringTruePeakDbtp',
    fn: sonare.meteringTruePeakDbtp,
    params: 'samples sampleRate ...options?',
    values: {
      samples: SIG,
      sampleRate: ALT_SR,
      options: { oversampleFactor: 2 },
    },
    invalid: { oversampleFactor: 3 },
    inert: { sampleRate: 'oversampling is rate-relative' },
    defaults: { oversampleFactor: 4 },
  },
  {
    name: 'meteringDetectClipping',
    fn: sonare.meteringDetectClipping,
    params: 'samples sampleRate ...options?',
    values: {
      samples: SIG,
      sampleRate: ALT_SR,
      options: { thresholdDb: -20, minRegionSamples: 2 },
    },
    invalid: { thresholdDb: Number.NaN },
    inert: { sampleRate: 'clipped regions are counted in samples' },
    defaults: { thresholdDb: 20 * Math.log10(0.999), minRegionSamples: 1 },
  },
  {
    name: 'meteringDynamicRange',
    fn: sonare.meteringDynamicRange,
    params: 'samples sampleRate ...options?',
    values: { samples: SIG, sampleRate: ALT_SR, options: { windowSec: 0.1, hopSec: 0.05 } },
    invalid: { windowSec: Number.NaN },
  },
  {
    name: 'meteringStereoCorrelation',
    fn: sonare.meteringStereoCorrelation,
    requestOnly: true,
    params: 'left right sampleRate ...options?',
    values: { left: SIG, right: SIG2, sampleRate: ALT_SR },
    invalid: { left: EMPTY },
  },
  {
    name: 'meteringStereoWidth',
    fn: sonare.meteringStereoWidth,
    requestOnly: true,
    params: 'left right sampleRate ...options?',
    values: { left: SIG, right: SIG2, sampleRate: ALT_SR },
    invalid: { left: EMPTY },
  },
  {
    name: 'meteringVectorscope',
    fn: sonare.meteringVectorscope,
    requestOnly: true,
    params: 'left right sampleRate ...options?',
    values: { left: SIG, right: SIG2, sampleRate: ALT_SR, options: { maxPoints: 64 } },
    invalid: { maxPoints: 0.5 },
  },
  {
    name: 'meteringPhaseScope',
    fn: sonare.meteringPhaseScope,
    requestOnly: true,
    params: 'left right sampleRate ...options?',
    values: { left: SIG, right: SIG2, sampleRate: ALT_SR, options: { maxPoints: 64 } },
    invalid: { maxPoints: 0.5 },
  },
  {
    name: 'meteringSpectrum',
    fn: sonare.meteringSpectrum,
    params: 'samples sampleRate ...options?',
    values: {
      samples: SIG,
      sampleRate: ALT_SR,
      options: { nFft: 1024, applyOctaveSmoothing: true },
    },
    invalid: { nFft: -1 },
  },
  {
    name: 'meteringSpectrumFrame',
    fn: sonare.meteringSpectrumFrame,
    params: 'samples sampleRate ...options?',
    values: { samples: SIG, sampleRate: ALT_SR, options: { startSample: 4096, nFft: 1024 } },
    invalid: { startSample: 0.5 },
  },
  {
    name: 'waveformPeaks',
    fn: sonare.waveformPeaks,
    requestOnly: true,
    params: 'channels ...options?',
    values: { channels: [SIG, SIG2], options: { samplesPerBucket: 256 } },
    invalid: { channels: [] },
  },
  {
    name: 'waveformPeakPyramid',
    fn: sonare.waveformPeakPyramid,
    requestOnly: true,
    params: 'channels ...options?',
    values: { channels: [SIG, SIG2], options: { samplesPerBucketLevels: [128, 1024] } },
    invalid: { channels: [] },
  },
  // mixing_oneshot.ts
  {
    name: 'mixStereo',
    fn: sonare.mixStereo,
    requestOnly: true,
    params: 'strips sampleRate',
    values: {
      strips: [
        { left: SIG, right: SIG2, faderDb: -6, pan: 0.4 },
        { left: SIG2, right: SIG, faderDb: 0, pan: -0.4 },
      ],
      sampleRate: ALT_SR,
    },
    invalid: { strips: [{ left: SIG, right: SIG2, pan: 2 }] },
  },
  {
    name: 'resample',
    fn: sonare.resample,
    params: 'samples srcSr targetSr',
    rename: { srcSr: 'sampleRate', targetSr: 'targetSampleRate' },
    values: { samples: SIG, srcSr: SR, targetSr: 16000 },
    invalid: { targetSr: 0 },
  },
  // audio_codec.ts
  {
    name: 'encodeAudio',
    fn: sonare.encodeAudio,
    params: 'channels sampleRate ...options?',
    values: {
      channels: [SIG, SIG2],
      sampleRate: ALT_SR,
      options: {
        format: 'wav',
        bitDepth: 24,
        tags: { title: 'request-object equivalence' },
      },
    },
    invalid: { bitDepth: 0 },
    oneOf: [{ fields: ['format'], error: 'TypeError: encodeAudio: format is required' }],
  },
  {
    name: 'readAudioTags',
    fn: sonare.readAudioTags,
    params: 'data',
    values: { data: TAGGED_WAV },
    invalid: { data: new Uint8Array([0]) },
  },
  // voice_changer.ts
  {
    name: 'voiceChange',
    fn: sonare.voiceChange,
    params: 'samples sampleRate ...options?',
    values: {
      samples: SIG,
      sampleRate: ALT_SR,
      options: { pitchSemitones: 3, formantFactor: 1.2 },
    },
    invalid: { formantFactor: Number.NaN },
  },
  {
    name: 'realtimeVoiceChangerRender',
    fn: sonare.realtimeVoiceChangerRender,
    requestOnly: true,
    params: 'channels sampleRate config?',
    values: { channels: [SIG, SIG2], sampleRate: ALT_SR, config: 'choirHarmony' },
    invalid: { config: 'noSuchPreset' },
  },
];

/**
 * Every exported function that declares a request overload next to a
 * positional one, read from the sources the way the parity tool reads them.
 */
function overloadedFunctions(): string[] {
  const dir = join(import.meta.dirname, '../src');
  const names = new Set<string>();
  for (const file of readdirSync(dir).filter((f) => f.endsWith('.ts'))) {
    const source = readFileSync(join(dir, file), 'utf8');
    const heads = [
      ...source.matchAll(/^export (?:async )?function (\w+)(?:<[^(]*>)?\(\s*([\w]+)\??:/gm),
    ];
    const byName = new Map<string, string[]>();
    for (const [, name, first] of heads) {
      byName.set(name, [...(byName.get(name) ?? []), first]);
    }
    for (const [name, firsts] of byName) {
      // A request overload plus at least one positional overload.
      if (firsts[0] === 'request' && firsts.length >= 2) {
        names.add(name);
      }
    }
  }
  return [...names].sort();
}

type DynamicCall = (...args: unknown[]) => unknown;

interface SampleOneShotEntry {
  name: string;
  prefix: string;
  call: DynamicCall;
}

function dynamicCall(fn: unknown): DynamicCall {
  return fn as DynamicCall;
}

const SAMPLE_ONE_SHOT_ENTRIES: SampleOneShotEntry[] = [
  { name: 'stft', prefix: 'stft', call: dynamicCall(sonare.stft) },
  { name: 'detectBpm', prefix: 'detectBpm', call: dynamicCall(sonare.detectBpm) },
  { name: 'analyzeAsync', prefix: 'analyzeAsync', call: dynamicCall(sonare.analyzeAsync) },
  { name: 'meteringRmsDb', prefix: 'meteringRmsDb', call: dynamicCall(sonare.meteringRmsDb) },
  { name: 'cqt', prefix: 'cqt', call: dynamicCall(sonare.cqt) },
  { name: 'pitchYin', prefix: 'pitchYin', call: dynamicCall(sonare.pitchYin) },
  {
    name: 'extractPercussiveEvents',
    prefix: 'extractPercussiveEvents',
    call: dynamicCall(sonare.extractPercussiveEvents),
  },
  {
    name: 'analyzePolyphonic',
    prefix: 'analyzePolyphonic',
    call: dynamicCall(sonare.analyzePolyphonic),
  },
  {
    name: 'Project.analyzeTempo',
    prefix: 'Project.analyzeTempo',
    call: (...args: unknown[]) => {
      const project = new sonare.Project();
      try {
        return dynamicCall(project.analyzeTempo).apply(project, args);
      } finally {
        project.destroy();
      }
    },
  },
];

const SAMPLE_ONE_SHOT_ORDER_PROBES = [
  {
    name: 'unknown option before out-of-range sampleRate',
    request: [{ samples: SIG, ...INVALID_SAMPLE_RATE, bogus: true }],
    positional: [SIG, 0, { bogus: true }],
    expected: 'unknown-key',
  },
  {
    name: 'wrong samples type before out-of-range sampleRate',
    request: [{ samples: 'not samples', ...INVALID_SAMPLE_RATE }],
    positional: ['not samples', 0],
    expected: 'samples-type',
  },
  {
    name: 'wrong samples type before wrong sampleRate type',
    request: [{ samples: 'not samples', sampleRate: 'not a rate' }],
    positional: ['not samples', 'not a rate'],
    expected: 'samples-type',
  },
] as const;

const SAMPLE_ONE_SHOT_ORDER_CASES = SAMPLE_ONE_SHOT_ENTRIES.flatMap((entry) =>
  SAMPLE_ONE_SHOT_ORDER_PROBES.map((probe) => ({ entry, probe })),
);

async function captureRefusal(call: () => unknown): Promise<Error> {
  try {
    await call();
  } catch (error) {
    if (error instanceof Error) {
      return error;
    }
    throw error;
  }
  throw new Error('expected the call to refuse');
}

function expectSampleOneShotOrderError(
  error: Error,
  prefix: string,
  kind: (typeof SAMPLE_ONE_SHOT_ORDER_PROBES)[number]['expected'],
): void {
  expect(error).toBeInstanceOf(TypeError);
  if (kind === 'unknown-key') {
    expect(error).toEqual(unknownKeyError(`${prefix}: unknown key bogus`));
    return;
  }
  expect(error.message).toBe(`${prefix}: samples must be a Float32Array`);
}

describe('request-object equivalence', () => {
  it('has one row per exported request-object overload', () => {
    expect(
      ROWS.filter((row) => row.requestOnly !== true)
        .map((row) => row.name)
        .sort(),
    ).toEqual(overloadedFunctions());
  });

  it('names an exported function in every request-only row', () => {
    for (const row of ROWS.filter((r) => r.requestOnly === true)) {
      expect(row.fn, row.name).toBe((sonare as unknown as Record<string, unknown>)[row.name]);
      expect(typeof row.fn, row.name).toBe('function');
    }
  });

  describe.each(ROWS)('$name', (row) => {
    const specs = specsOf(row);
    const groups = row.oneOf ?? [];
    const required = Object.fromEntries(
      specs.filter((spec) => !spec.optional).map((spec) => [spec.name, row.values[spec.name]]),
    );
    const requiredOnly = withFields(
      specs,
      required,
      Object.fromEntries(
        groups.map((group) => [group.fields[0], fieldValue(specs, row.values, group.fields[0])]),
      ),
    );

    for (const group of groups) {
      it(`refuses the minimal call without ${group.fields.join(' | ')}`, async () => {
        const forms =
          row.requestOnly === true ? (['request'] as const) : (['request', 'positional'] as const);
        for (const form of forms) {
          expect(
            await run(row, specs, withoutFields(specs, requiredOnly, group.fields), form),
          ).toEqual({
            error: group.error,
          });
        }
      });
    }

    if (row.defaults !== undefined) {
      const defaults = row.defaults;
      it('equals its documented defaults given explicitly', async () => {
        const omitted = await run(row, specs, requiredOnly, 'request');
        expect(omitted).not.toHaveProperty('error');
        const given = await run(row, specs, withFields(specs, requiredOnly, defaults), 'request');
        expect(given).toEqual(omitted);
      });
    }

    it('returns the positional result for non-default values', async () => {
      const positional = await run(row, specs, row.values, 'positional');
      expect(positional).not.toHaveProperty('error');
      if (row.requestOnly !== true) {
        expect(await run(row, specs, row.values, 'request')).toEqual(positional);
      }
    });

    (row.knownRed === undefined ? it : it.fails)('shares the positional defaults', async () => {
      const request = await run(row, specs, requiredOnly, 'request');
      // Two identical refusals would compare equal and share nothing.
      expect(request).not.toHaveProperty('error');
      if (row.requestOnly === true) {
        return;
      }
      expect(request).toEqual(await run(row, specs, requiredOnly, 'positional'));
    });

    // One call per field; a row that measures its tuning rebuilds the constant-Q kernels once.
    it('moves the result for every field it passes', async () => {
      const full = await run(row, specs, row.values, 'positional');
      expect(full).not.toHaveProperty('error');
      const unmoved: string[] = [];
      const refusedWhenOmitted: string[] = [];
      for (const field of fieldsOf(row, specs)) {
        const label = field.key ?? field.param;
        const base = { ...row.values, ...row.controlBase?.[label] };
        const reference = row.controlBase?.[label]
          ? await run(row, specs, base, 'positional')
          : full;
        // A refused reference or omission would compare unequal without carrying the field.
        expect(reference, `${label} control base`).not.toHaveProperty('error');
        const omitted = await run(row, specs, without(base, field), 'positional');
        if ('error' in omitted) {
          refusedWhenOmitted.push(label);
        } else if (isDeepStrictEqual(omitted, reference)) {
          unmoved.push(label);
        }
      }
      expect(refusedWhenOmitted.join(', ')).toBe('');
      expect(unmoved.join(', ')).toBe('');
    }, 20_000);

    it('refuses an invalid value identically in both forms', async () => {
      expect(Object.keys(row.invalid)).not.toEqual(Object.keys(INVALID_SAMPLE_RATE));
      const bad = withInvalid(row, specs);
      const positional = await run(row, specs, bad, 'positional');
      expect(positional).toHaveProperty('error');
      expect(await run(row, specs, bad, 'request')).toEqual(positional);
    });

    if (specs.some((spec) => !spec.spread && spec.name === 'sampleRate')) {
      it('treats the shared invalid sample rate identically in both forms', async () => {
        const bad = withFields(specs, row.values, INVALID_SAMPLE_RATE);
        expect(await run(row, specs, bad, 'request')).toEqual(
          await run(row, specs, bad, 'positional'),
        );
      });
    }
  });

  it.each(SAMPLE_ONE_SHOT_ORDER_CASES)(
    '$entry.name: $probe.name wins in request and positional forms',
    async ({ entry, probe }) => {
      const requestError = await captureRefusal(() => entry.call(...probe.request));
      const positionalError = await captureRefusal(() => entry.call(...probe.positional));
      expectSampleOneShotOrderError(requestError, entry.prefix, probe.expected);
      expectSampleOneShotOrderError(positionalError, entry.prefix, probe.expected);
    },
  );

  it('checks positional options shape before the sample-rate domain', async () => {
    const error = await captureRefusal(() => dynamicCall(sonare.stft)(SIG, 0, 42));
    expect(error).toBeInstanceOf(TypeError);
    expect(error.message).toBe('stft: options must be an object');
  });

  it('checks surplus request arguments before the sample-rate domain', async () => {
    const error = await captureRefusal(() => dynamicCall(sonare.stft)({ samples: SIG }, 0));
    expect(error).toBeInstanceOf(TypeError);
    expect(error.message).toBe('stft: unexpected argument after the request object');
  });

  it('refuses a missing mastering selector before a fractional rate in mono and stereo', async () => {
    const rawError = await captureRefusal(() => addon.masterAudio(undefined, SIG, SR, undefined));
    expect(rawError).toBeInstanceOf(TypeError);
    expect(rawError.message).toBe('masterAudio: give preset or overrides');

    const sampleRate = 22050.5;
    const mono = { samples: SIG, sampleRate };
    const stereo = { left: SIG, right: SIG2, sampleRate };
    for (const [name, call] of [
      ['masterAudio', () => sonare.masterAudio(mono)],
      ['masterAudio', () => sonare.masterAudio(SIG, sampleRate)],
      ['masterAudioStereo', () => sonare.masterAudioStereo(stereo)],
      ['masterAudioAsync', () => sonare.masterAudioAsync(mono)],
      ['masterAudioAsync', () => sonare.masterAudioAsync(SIG, sampleRate, {})],
      ['masterAudioStereoAsync', () => sonare.masterAudioStereoAsync(stereo)],
    ] as const) {
      const error = await captureRefusal(call);
      expect(error).toBeInstanceOf(TypeError);
      expect(error.message).toBe(`${name}: give preset or overrides`);
    }
  });

  it.each([
    {
      name: 'mixStereo muted type',
      call: dynamicCall(sonare.mixStereo),
      request: {
        strips: [{ left: new Float32Array(0), right: SIG2, muted: 'yes' }],
        sampleRate: SR,
      },
      message: 'mixStereo: strips[0].muted must be a boolean',
    },
    {
      name: 'mixStereo strips shape',
      call: dynamicCall(sonare.mixStereo),
      request: { strips: 'not strips', ...INVALID_SAMPLE_RATE },
      message: 'mixStereo: strips must be an array',
    },
    {
      name: 'biquadFilter zeroPhase type',
      call: dynamicCall(sonare.biquadFilter),
      request: { samples: SIG, sampleRate: SR, type: 'lowPass', cutoffHz: 1000, zeroPhase: 'yes' },
      message: 'biquadFilter: zeroPhase must be a boolean',
    },
    {
      name: 'masterAudioStereo required selector',
      call: dynamicCall(sonare.masterAudioStereo),
      request: { left: SIG, right: SIG2, ...INVALID_SAMPLE_RATE },
      message: 'masterAudioStereo: give preset or overrides',
    },
    {
      name: 'masterAudioStereoAsync required selector',
      call: dynamicCall(sonare.masterAudioStereoAsync),
      request: { left: SIG, right: SIG2, ...INVALID_SAMPLE_RATE },
      message: 'masterAudioStereoAsync: give preset or overrides',
    },
    {
      name: 'masteringRepairApply stages shape',
      call: dynamicCall(sonare.masteringRepairApply),
      request: { channels: [SIG], ...INVALID_SAMPLE_RATE, stages: 'not stages' },
      message: 'masteringRepairApply: stages must be an array',
    },
    {
      name: 'roomMorphStereo receiverSpacingM type',
      call: dynamicCall(sonare.roomMorphStereo),
      request: { left: SIG, right: SIG2, ...INVALID_SAMPLE_RATE, receiverSpacingM: 'not a number' },
      message: 'roomMorphStereo: receiverSpacingM must be a number',
    },
    {
      name: 'fourierTempogram center type',
      call: dynamicCall(sonare.fourierTempogram),
      request: { onsetEnvelope: SIG, ...INVALID_SAMPLE_RATE, center: 'yes' },
      message: 'fourierTempogram: center must be a boolean',
    },
    {
      name: 'masterAudio required selector',
      call: dynamicCall(sonare.masterAudio),
      request: { samples: new Float32Array(0), sampleRate: SR },
      positional: [new Float32Array(0), SR],
      message: 'masterAudio: give preset or overrides',
    },
    {
      name: 'masterAudioAsync required selector',
      call: dynamicCall(sonare.masterAudioAsync),
      request: { samples: new Float32Array(0), sampleRate: SR },
      positional: [new Float32Array(0), SR, {}],
      message: 'masterAudioAsync: give preset or overrides',
    },
    {
      name: 'renderPercussiveEvents events type',
      call: dynamicCall(sonare.renderPercussiveEvents),
      request: { samples: new Float32Array(0), sampleRate: SR, events: 'bad' },
      positional: [new Float32Array(0), SR, { events: 'bad' }],
      message: 'renderPercussiveEvents: events must be an array',
    },
    {
      name: 'estimateMeter attack stream type',
      call: dynamicCall(sonare.estimateMeter),
      request: {
        observations: { accent: new Array(64 * 1024 * 1024 + 1), hasAttack: 'bad' },
      },
      message: 'estimateMeter: observations.hasAttack must be an array of booleans',
    },
    {
      name: 'chordFunctions chord container type',
      call: dynamicCall(sonare.chordFunctions),
      request: { chords: { chords: 'bad' }, key: { root: 12, mode: 'major' } },
      message: 'chordFunctions: chords must be an array',
    },
    {
      name: 'realtimeVoiceChangerRender harmonySteps type',
      call: dynamicCall(sonare.realtimeVoiceChangerRender),
      get request() {
        return {
          channels: [SIG],
          sampleRate: SR,
          config: {
            ...sonare.realtimeVoiceChangerPresetConfig('neutralMonitor'),
            retuneGrainSizeSamples: 1,
            harmonySteps: 'bad',
          },
        };
      },
      message: 'realtimeVoiceChangerRender: harmonySteps must be an array of three numbers',
    },
    {
      name: 'estimateMeter surplus argument',
      call: dynamicCall(sonare.estimateMeter),
      request: { observations: null },
      extra: [true],
      message: 'estimateMeter: unexpected argument after the request object',
    },
    {
      name: 'alignTakeToReference surplus argument',
      call: dynamicCall(sonare.alignTakeToReference),
      request: { reference: SIG, take: SIG2, ...INVALID_SAMPLE_RATE },
      extra: [true],
      message: 'alignTakeToReference: unexpected argument after the request object',
    },
    {
      name: 'renderPlayback surplus argument',
      call: dynamicCall(sonare.renderPlayback),
      request: { samples: SIG, ...INVALID_SAMPLE_RATE },
      extra: [true],
      message: 'renderPlayback: unexpected argument after the request object',
    },
    {
      name: 'roomMorphStereo surplus argument',
      call: dynamicCall(sonare.roomMorphStereo),
      request: { left: SIG, right: SIG2, ...INVALID_SAMPLE_RATE },
      extra: [true],
      message: 'roomMorphStereo: unexpected argument after the request object',
    },
  ])('$name is refused first', async ({ call, request, message, extra = [], positional }) => {
    for (const args of [[request, ...extra], ...(positional ? [positional] : [])]) {
      const error = await captureRefusal(() => call(...args));
      expect(error).toBeInstanceOf(TypeError);
      expect(error.message).toBe(message);
    }
  });

  it('checks percussive options keys before the plain-array input budget in both forms', async () => {
    const call = dynamicCall(sonare.extractPercussiveEvents);
    const samples = new Array(64 * 1024 * 1024 + 1);
    const expected = unknownKeyError('extractPercussiveEvents: unknown key bogus');
    expect(await captureRefusal(() => call({ samples, sampleRate: SR, bogus: true }))).toEqual(
      expected,
    );
    expect(await captureRefusal(() => call(samples, SR, { bogus: true }))).toEqual(expected);
  });
});

it('stft returns the same phase plane through the request and positional forms', () => {
  const options = { nFft: 1024, hopLength: 256, phase: true };
  const positional = sonare.stft(SIG, ALT_SR, options);
  const request = sonare.stft({ samples: SIG, sampleRate: ALT_SR, ...options });
  expect(request).toEqual(positional);
  expect(request.phase?.data).toBeInstanceOf(Float32Array);
  expect(request.phase?.rows).toBeGreaterThan(0);
});

describe('the async entries carry no progress callback, in either form', () => {
  const callback = () => undefined;
  const refusal = async (run: () => Promise<unknown>): Promise<string> => {
    try {
      await run();
    } catch (error) {
      return `${(error as Error).name}: ${(error as Error).message}`;
    }
    return 'resolved';
  };

  it('analyzeAsync refuses onProgress as an unknown key through both forms', async () => {
    const positional = await refusal(() =>
      sonare.analyzeAsync(SIG, ALT_SR, { onProgress: callback } as never),
    );
    const request = await refusal(() =>
      sonare.analyzeAsync({ samples: SIG, sampleRate: ALT_SR, onProgress: callback } as never),
    );
    // Each form lists its own declared keys; the request form also declares samples and sampleRate.
    expect(positional).toMatch(/^TypeError: analyzeAsync: unknown key onProgress \(expected /);
    expect(request).toMatch(/^TypeError: analyzeAsync: unknown key onProgress \(expected /);
  });

  it('masterAudioAsync refuses onProgress as an unknown key through both forms', async () => {
    const options = { preset: 'speech', onProgress: callback } as never;
    const positional = await refusal(() => sonare.masterAudioAsync(SIG, ALT_SR, options));
    const request = await refusal(() =>
      sonare.masterAudioAsync({
        samples: SIG,
        sampleRate: ALT_SR,
        preset: 'speech',
        onProgress: callback,
      } as never),
    );
    // Each form lists its own declared keys; the request form also declares samples and sampleRate.
    expect(positional).toMatch(/^TypeError: masterAudioAsync: unknown key onProgress \(expected /);
    expect(request).toMatch(/^TypeError: masterAudioAsync: unknown key onProgress \(expected /);
  });

  it('masterAudioStereoAsync refuses onProgress', async () => {
    expect(
      await refusal(() =>
        sonare.masterAudioStereoAsync({
          left: SIG,
          right: SIG,
          sampleRate: ALT_SR,
          preset: 'speech',
          onProgress: callback,
        } as never),
      ),
    ).toMatch(/^TypeError: /);
  });
});
