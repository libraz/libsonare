/**
 * Note-object extraction, rendering and reshaping on the WASM surface.
 *
 * The editing model rests on one property: a set of notes whose edits are all
 * identity renders back to the input bit for bit. Everything else here is an
 * edit applied to exactly one note's span, checked against the untouched
 * neighbour.
 *
 * The reshaping and curve fixtures are hand-built at 16 kHz with 10 ms frames
 * rather than measured with `pitchPyin`, so every expected span, median and
 * curve value is predictable.
 */

import { beforeAll, describe, expect, it } from 'vitest';
import {
  decomposeNotePitch,
  extractNotes,
  init,
  mergeNotes,
  type NoteEditInput,
  type NoteObject,
  type NoteObjectInput,
  type NoteSetEntry,
  pitchPyin,
  renderNotes,
  splitNote,
} from '../src/index';
import { getSonareModule } from '../src/module_state';
import { expectArgumentRefusal, expectRefusalOf } from './_helpers';

const sampleRate = 22050;
const hopLength = 512;
const frameCount = 43;
const splitFrame = 22;
const frameRate = sampleRate / hopLength;
const totalSamples = frameCount * hopLength;

/** The hand-built fixtures' rate: 400 Hz is 40 samples a period, a frame four of them. */
const fixtureRate = 16000;
const fixtureFrameRate = 100;
const samplesPerFrame = 160;
const fixtureFrames = 40;

/** Two sustained tones a fifth apart, switching at `splitFrame`. */
function twoNoteSignal(): Float32Array {
  const samples = new Float32Array(totalSamples);
  const splitSample = splitFrame * hopLength;
  for (let i = 0; i < samples.length; i++) {
    const hz = i < splitSample ? 220 : 330;
    samples[i] = 0.5 * Math.sin((2 * Math.PI * hz * i) / sampleRate);
  }
  return samples;
}

function twoNoteF0(): Float32Array {
  const f0Hz = new Float32Array(frameCount);
  for (let frame = 0; frame < frameCount; frame++) {
    f0Hz[frame] = frame < splitFrame ? 220 : 330;
  }
  return f0Hz;
}

function voicedFlags(value: boolean): Int32Array {
  return new Int32Array(frameCount).fill(value ? 1 : 0);
}

function expectVoicedTypeError(operation: () => unknown, fnName: string): void {
  expect(operation).toThrowError(TypeError);
  expect(operation).toThrowError(new RegExp(`^${fnName}: voiced`));
}

function sine(hz: number, amplitude: number, n: number): Float32Array {
  const out = new Float32Array(n);
  for (let i = 0; i < n; i++) {
    out[i] = amplitude * Math.sin((2 * Math.PI * hz * i) / fixtureRate);
  }
  return out;
}

/**
 * A sine whose pitch swings `depthCents` either side of `centreHz` at `rateHz`,
 * so a note taken from it carries a vibrato a curve edit can act on.
 */
function fmTone(
  centreHz: number,
  depthCents: number,
  rateHz: number,
  amplitude: number,
  n: number,
): Float32Array {
  const out = new Float32Array(n);
  let phase = 0;
  for (let i = 0; i < n; i++) {
    out[i] = amplitude * Math.sin(phase);
    const cents = depthCents * Math.sin((2 * Math.PI * rateHz * i) / fixtureRate);
    phase += (2 * Math.PI * centreHz * 2 ** (cents / 1200)) / fixtureRate;
  }
  return out;
}

/** The F0 track describing {@link fmTone} frame by frame. */
function fmTrack(
  centreHz: number,
  depthCents: number,
  rateHz: number,
  frames: number,
): Float32Array {
  const out = new Float32Array(frames);
  for (let i = 0; i < frames; i++) {
    const cents = depthCents * Math.sin((2 * Math.PI * rateHz * i) / fixtureFrameRate);
    out[i] = centreHz * 2 ** (cents / 1200);
  }
  return out;
}

/**
 * Harmonics of `f0Hz` under a fixed resonance. A bare sine carries no spectral
 * envelope, so a formant warp needs a source that has one.
 */
function vowelTone(f0Hz: number, formantHz: number, amplitude: number, n: number): Float32Array {
  const bandwidthHz = 500;
  const out = new Float32Array(n);
  for (let h = 1; h * f0Hz < fixtureRate / 2; h++) {
    const harmonicHz = h * f0Hz;
    const weight = 1 / (1 + ((harmonicHz - formantHz) / bandwidthHz) ** 2);
    const partial = sine(harmonicHz, amplitude * weight, n);
    for (let i = 0; i < n; i++) {
      out[i] += partial[i];
    }
  }
  return out;
}

/**
 * A 400 Hz tone whose amplitude steps up once per frame, so each frame's RMS is
 * distinct — which is what a per-note amplitude comparison needs to be able to
 * fail. On a flat tone a curve belonging to a neighbour reads correct.
 */
function steppedTone(frames: number): Float32Array {
  const out = new Float32Array(frames * samplesPerFrame);
  for (let frame = 0; frame < frames; frame++) {
    const amplitude = 0.1 + 0.02 * frame;
    for (let k = 0; k < samplesPerFrame; k++) {
      const i = frame * samplesPerFrame + k;
      out[i] = amplitude * Math.sin((2 * Math.PI * 400 * i) / fixtureRate);
    }
  }
  return out;
}

/** F0 values whose cents against `centreHz` are exactly the sum of `components`. */
function injectedF0(
  centreHz: number,
  frames: number,
  components: readonly { hz: number; cents: number }[],
): Float32Array {
  const out = new Float32Array(frames);
  for (let i = 0; i < frames; i++) {
    let cents = 0;
    for (const component of components) {
      cents += component.cents * Math.sin((2 * Math.PI * component.hz * i) / fixtureFrameRate);
    }
    out[i] = centreHz * 2 ** (cents / 1200);
  }
  return out;
}

function centsAbove(hz: number, centreHz: number): number {
  return 1200 * Math.log2(hz / centreHz);
}

function rms(data: Float32Array, lo: number, hi: number): number {
  let sum = 0;
  for (let i = lo; i < hi; i++) {
    sum += data[i] * data[i];
  }
  return Math.sqrt(sum / (hi - lo));
}

function peak(data: Float32Array): number {
  let highest = 0;
  for (const value of data) {
    highest = Math.max(highest, Math.abs(value));
  }
  return highest;
}

function maxDifference(a: Float32Array, b: Float32Array): number {
  let worst = 0;
  for (let i = 0; i < a.length; i++) {
    worst = Math.max(worst, Math.abs(a[i] - b[i]));
  }
  return worst;
}

type PitchSplit = {
  centerHz: number;
  driftCents: Float32Array;
  vibratoCents: Float32Array;
};

function expectPitchSplitClose(actual: PitchSplit, expected: PitchSplit): void {
  expect(Math.abs(actual.centerHz - expected.centerHz)).toBeLessThanOrEqual(1e-6);
  expect(maxDifference(actual.driftCents, expected.driftCents)).toBeLessThanOrEqual(1e-6);
  expect(maxDifference(actual.vibratoCents, expected.vibratoCents)).toBeLessThanOrEqual(1e-6);
}

/**
 * Asserts that an edit meant to change the sound did: the output moved away from
 * `source`, and it is still a signal. The amplitude band is what a bare
 * difference check misses — silence differs from the source by its own peak, so
 * it passes one, and a blow-up passes it too.
 */
function expectEdited(out: Float32Array, source: Float32Array): void {
  expect(maxDifference(source, out)).toBeGreaterThan(0.05);
  const sourcePeak = peak(source);
  expect(peak(out)).toBeGreaterThan(0.5 * sourcePeak);
  expect(peak(out)).toBeLessThan(2 * sourcePeak);
}

/** Asserts `actual` is within `rel` of `expected`, relative to `expected`. */
function expectWithinRel(actual: number, expected: number, rel: number): void {
  expect(Math.abs(actual - expected)).toBeLessThanOrEqual(Math.abs(expected) * rel);
}

/** Asserts that @p action throws a RangeError: an argument the binding refused itself. */
function expectRangeRefusal(action: () => void): void {
  expectRefusalOf(action);
}

/**
 * Asserts that @p action is refused by the core rather than by the binding, with
 * exactly @p expected as its message. Core refusals name the entry point, the field
 * and the predicate; the binding's own refusals are asserted with expectRangeRefusal.
 */
function expectCoreRefusal(action: () => void, expected: string): void {
  expect(expectRefusalOf(action).message).toBe(expected);
}

/** Asserts that @p action throws a TypeError: a wrong-typed argument. */
function expectTypeRefusal(action: () => void): void {
  expectRefusalOf(action, TypeError);
}

type RawNoteModule = Omit<
  ReturnType<typeof getSonareModule>,
  'renderNotes' | 'decomposeNotePitch'
> & {
  renderNotes: (
    samples: Float32Array,
    sampleRate: number,
    notes: readonly NoteObjectInput[],
    options: {
      fadeMs?: number;
      f0Hz?: Float32Array;
      voiced?: Float32Array;
      frameRate?: number;
      vibratoCutoffHz?: number;
    },
  ) => Float32Array;
  decomposeNotePitch: (
    f0Hz: Float32Array,
    voiced: Float32Array | undefined,
    frameRate: number,
    medianHz: number,
    vibratoCutoffHz: number,
  ) => PitchSplit;
};

/** A renderable note carrying nothing but its span, its frames and its centre. */
function handNote(
  onsetSample: number,
  offsetSample: number,
  medianHz = 440,
): NoteObjectInput & { medianHz: number } {
  return {
    onsetSample,
    offsetSample,
    frameStart: onsetSample / samplesPerFrame,
    frameEnd: offsetSample / samplesPerFrame,
    medianHz,
  };
}

/** One voiced run over the whole reshaping fixture. */
function plainSource() {
  return {
    samples: steppedTone(fixtureFrames),
    f0Hz: new Float32Array(fixtureFrames).fill(400),
    voiced: new Int32Array(fixtureFrames).fill(1),
    sampleRate: fixtureRate,
    frameRate: fixtureFrameRate,
  };
}

/**
 * Two unvoiced gaps, so the segmenter emits three notes of 10, 13 and 13 frames
 * with two frames between each pair.
 */
function gappedSource() {
  const source = plainSource();
  for (const [lo, hi] of [
    [10, 12],
    [25, 27],
  ]) {
    for (let i = lo; i < hi; i++) {
      source.f0Hz[i] = 0;
      source.voiced[i] = 0;
    }
  }
  return source;
}

let samples: Float32Array;
let f0Hz: Float32Array;
let notes: NoteObject[];

beforeAll(async () => {
  await init();
  samples = twoNoteSignal();
  f0Hz = twoNoteF0();
  notes = extractNotes({ samples, sampleRate, f0Hz, voiced: voicedFlags(true), frameRate });
});

describe('extractNotes', () => {
  it('segments the track into one note per sustained pitch', () => {
    expect(notes).toHaveLength(2);
    expect(notes[0].frameStart).toBe(0);
    expect(notes[0].frameEnd).toBe(splitFrame);
    expect(notes[1].frameStart).toBe(splitFrame);
    expect(notes[1].frameEnd).toBe(frameCount);
    expect(notes[0].onsetSample).toBe(0);
    expect(notes[0].offsetSample).toBe(splitFrame * hopLength);
    expect(notes[1].offsetSample).toBe(totalSamples);
  });

  it('measures pitch and stability over each span', () => {
    expect(notes[0].medianHz).toBeCloseTo(220, 0);
    expect(notes[1].medianHz).toBeCloseTo(330, 0);
    // 220 Hz sits a whole tone below the 440 Hz reference: -1200 cents.
    expect(notes[0].medianCents).toBeCloseTo(-1200, 0);
    for (const note of notes) {
      // A perfectly steady contour has zero deviation from its median.
      expect(note.f0Stability).toBe(1);
    }
  });

  it('surfaces exactly the nine documented note fields', () => {
    expect(Object.keys(notes[0]).sort()).toEqual([
      'amplitude',
      'edit',
      'f0Stability',
      'frameEnd',
      'frameStart',
      'medianCents',
      'medianHz',
      'offsetSample',
      'onsetSample',
    ]);
  });

  it('gives each note its own amplitude curve, one RMS per F0 frame', () => {
    for (const note of notes) {
      expect(note.amplitude).toBeInstanceOf(Float32Array);
      expect(note.amplitude.length).toBe(note.frameEnd - note.frameStart);
      for (const value of note.amplitude) {
        // A half-amplitude sine measures 0.5 / sqrt(2) per frame.
        expect(value).toBeCloseTo(0.354, 1);
      }
    }
  });

  it('returns the identity edit on every extracted note', () => {
    for (const note of notes) {
      expect(note.edit).toEqual({
        timeOffsetSamples: 0,
        pitchSemitones: 0,
        gainDb: 0,
        timeStretchRatio: 1,
        formantSemitones: 0,
        vibratoDepthChange: 0,
        driftChange: 0,
        muted: false,
        amplitudeEnvelope: new Float32Array(0),
      });
    }
  });

  it('honours the voicedThreshold only when voiced is absent', () => {
    const voicedProb = new Float32Array(frameCount).fill(0.4);
    expect(
      extractNotes({ samples, sampleRate, f0Hz, voicedProb, frameRate, voicedThreshold: 0.3 }),
    ).toHaveLength(2);
    expect(
      extractNotes({ samples, sampleRate, f0Hz, voicedProb, frameRate, voicedThreshold: 0.9 }),
    ).toHaveLength(0);
  });

  it('treats a null voiced field as omitted while using voicedProb', () => {
    const source = gappedSource();
    const voicedProb = Float32Array.from(source.voiced);
    const omitted = extractNotes({ ...source, voiced: undefined, voicedProb });
    // @ts-expect-error null is not in the type; the runtime still reads it as omitted.
    const explicitNull = extractNotes({ ...source, voiced: null, voicedProb });
    expect(explicitNull).toEqual(omitted);
  });

  it('accepts every supported voiced flag container with the same decisions', () => {
    const source = gappedSource();
    const expected = extractNotes(source);
    const flags = Array.from(source.voiced, (value) => value !== 0);
    const containers = [
      flags,
      flags.map((value) => (value ? 1 : 0)),
      Uint8Array.from(source.voiced),
      Float32Array.from(source.voiced),
    ] as const;

    for (const voiced of containers) {
      expect(extractNotes({ ...source, voiced })).toEqual(expected);
    }
  });

  it('rejects unsupported voiced containers even when their length matches f0Hz', () => {
    const source = plainSource();
    const invalid = [
      '1'.repeat(fixtureFrames),
      new Float64Array(fixtureFrames).fill(1),
      { length: fixtureFrames, 0: 1 },
      Array<string>(fixtureFrames).fill('0'),
      Array<object>(fixtureFrames).fill({}),
    ];
    for (const voiced of invalid) {
      expectVoicedTypeError(
        () => extractNotes({ ...source, voiced: voiced as never }),
        'extractNotes',
      );
    }
  });

  it('rejects unsupported voiced containers before checking their length', () => {
    const source = plainSource();
    const invalid = [
      '1'.repeat(fixtureFrames - 1),
      new Float64Array(fixtureFrames - 1).fill(1),
      {},
    ];
    for (const voiced of invalid) {
      expectVoicedTypeError(
        () => extractNotes({ ...source, voiced: voiced as never }),
        'extractNotes',
      );
    }
  });

  it('uses the shared voiced length message for both selected arrays', () => {
    const source = plainSource();
    const short = new Int32Array(fixtureFrames - 1);
    expect(() => extractNotes({ ...source, voiced: short })).toThrow(
      'extractNotes: voiced must have the same length as f0Hz',
    );
    expect(() =>
      extractNotes({
        ...source,
        voiced: undefined,
        voicedProb: new Float32Array(fixtureFrames - 1),
      }),
    ).toThrow('extractNotes: voicedProb must have the same length as f0Hz');
  });

  it('returns an empty array when the track segments to nothing', () => {
    const empty = extractNotes({
      samples,
      sampleRate,
      f0Hz,
      voiced: voicedFlags(false),
      frameRate,
    });
    expect(empty).toEqual([]);
  });

  it('rejects a malformed request', () => {
    const voiced = voicedFlags(true);
    // Neither voicing input given.
    expectTypeRefusal(() => extractNotes({ samples, sampleRate, f0Hz, frameRate }));
    expectRangeRefusal(() => extractNotes({ samples, sampleRate, f0Hz, voiced, frameRate: 0 }));
    expectRangeRefusal(() =>
      extractNotes({ samples, sampleRate, f0Hz, voiced, frameRate, minNoteMs: -1 }),
    );
    expectRangeRefusal(() =>
      extractNotes({ samples, sampleRate, f0Hz, voiced, frameRate, voicedThreshold: 1.5 }),
    );
    // A frame carrying no pitch is spelled zero, negative or non-finite, so the
    // track is read rather than refused. The refusals around it are the control.
    expect(
      extractNotes({
        samples,
        sampleRate,
        f0Hz: new Float32Array([220, -1, 220]),
        voiced: new Int32Array([1, 1, 1]),
        frameRate,
      }),
    ).toBeInstanceOf(Array);
    expect(() =>
      extractNotes({ samples, sampleRate, f0Hz, voiced: new Int32Array(3), frameRate }),
    ).toThrow(RangeError);
    expect(() => extractNotes({ samples, sampleRate: 7999, f0Hz, voiced, frameRate })).toThrow(
      RangeError,
    );
    expect(() =>
      extractNotes({ samples: new Float32Array(0), sampleRate, f0Hz, voiced, frameRate }),
    ).toThrow(RangeError);
  });
});

describe('renderNotes', () => {
  it('reproduces the input exactly when every edit is the identity', () => {
    expect(renderNotes({ samples, sampleRate, notes })).toEqual(samples);
  });

  it('reproduces the input exactly for an empty note list', () => {
    expect(renderNotes({ samples, sampleRate, notes: [] })).toEqual(samples);
  });

  it('applies a gain edit to that note span only', () => {
    const edited = notes.map((note, index) =>
      index === 1 ? { ...note, edit: { gainDb: -20 } } : note,
    );
    const rendered = renderNotes({ samples, sampleRate, notes: edited });
    expect(rendered).toHaveLength(samples.length);

    // The untouched note passes through bit for bit.
    for (let i = 0; i < notes[0].offsetSample; i++) {
      expect(rendered[i]).toBe(samples[i]);
    }
    // Past the edge cross-fade the edited span is exactly the scaled source.
    for (let i = notes[1].onsetSample + 500; i < notes[1].offsetSample - 500; i += 97) {
      expect(rendered[i]).toBeCloseTo(samples[i] * 0.1, 5);
    }
  });

  it('silences a muted note span and leaves its neighbour alone', () => {
    const edited = notes.map((note, index) =>
      index === 0 ? { ...note, edit: { muted: true } } : note,
    );
    const rendered = renderNotes({ samples, sampleRate, notes: edited });

    // Math.abs, because erasing a negative sample leaves -0 and Object.is
    // separates that from 0.
    for (let i = 500; i < notes[0].offsetSample - 500; i++) {
      expect(Math.abs(rendered[i])).toBe(0);
    }
    for (let i = notes[1].onsetSample; i < notes[1].offsetSample; i++) {
      expect(rendered[i]).toBe(samples[i]);
    }
  });

  it('reads only the span and the edit of a hand-built note', () => {
    const hand: NoteObjectInput[] = [
      { onsetSample: 4096, offsetSample: 8192, edit: { gainDb: -20 } },
    ];
    const rendered = renderNotes({ samples, sampleRate, notes: hand });
    expect(rendered[0]).toBe(samples[0]);
    expect(rendered[6144]).toBeCloseTo(samples[6144] * 0.1, 5);
  });

  it('honours fadeMs at the edited note edges', () => {
    const edited = [{ onsetSample: 4096, offsetSample: 8192, edit: { muted: true } }];
    const shortFade = renderNotes({ samples, sampleRate, notes: edited, fadeMs: 1 });
    const longFade = renderNotes({ samples, sampleRate, notes: edited, fadeMs: 20 });
    // 1 ms is 22 samples, so the 200th sample of the span is already silent;
    // a 20 ms fade is still ramping there.
    expect(Math.abs(shortFade[4296])).toBe(0);
    expect(Math.abs(longFade[4296])).toBeGreaterThan(0);
  });

  it('rejects a malformed request', () => {
    expectTypeRefusal(() =>
      renderNotes({
        samples,
        sampleRate,
        notes: [{ offsetSample: 8192 } as unknown as NoteObjectInput],
      }),
    );
    expectCoreRefusal(
      () =>
        renderNotes({ samples, sampleRate, notes: [{ onsetSample: 8192, offsetSample: 4096 }] }),
      'renderNotes: notes[0].offsetSample must be greater than notes[0].onsetSample',
    );
    expectCoreRefusal(
      () =>
        renderNotes({
          samples,
          sampleRate,
          notes: [
            { onsetSample: 0, offsetSample: 8192, edit: { gainDb: -3 } },
            { onsetSample: 4096, offsetSample: 12288 },
          ],
        }),
      'renderNotes: notes[1].onsetSample must be at or after notes[0].offsetSample',
    );
    // A given fade is read literally, so 0 is refused beside a negative one.
    for (const fadeMs of [0, -1]) {
      expect(() => renderNotes({ samples, sampleRate, notes, fadeMs })).toThrow(
        new RangeError('renderNotes: fadeMs must be finite and greater than 0'),
      );
    }
    expect(() =>
      renderNotes({
        samples,
        sampleRate,
        notes: [{ onsetSample: 0, offsetSample: 8192, edit: { timeStretchRatio: -1 } }],
      }),
    ).toThrow(
      new RangeError(
        'renderNotes: notes[0].edit.timeStretchRatio must be finite and greater than 0',
      ),
    );
    expect(() => renderNotes({ samples, sampleRate: 7999, notes })).toThrow(RangeError);
  });

  it('matches Node validation precedence before scanning audio', () => {
    const invalidVoiced = '1' as never;
    expect(() =>
      renderNotes({
        samples,
        sampleRate,
        notes: [],
        f0Hz: new Float64Array(1) as never,
        frameRate: Number.NaN,
        voiced: invalidVoiced,
      }),
    ).toThrow('renderNotes: f0Hz must be a Float32Array');
    expect(() =>
      renderNotes({
        samples,
        sampleRate,
        notes: [],
        f0Hz,
        frameRate: Number.NaN,
        voiced: invalidVoiced,
      }),
    ).toThrow('renderNotes: frameRate must be finite');
    expect(() =>
      renderNotes({
        samples,
        sampleRate,
        notes: [],
        voiced: invalidVoiced,
      }),
    ).toThrow('renderNotes: voiced must be');
  });

  // note_val.h::noteEditFromVal used to static_cast<int64_t> a raw double for
  // timeOffsetSamples: a fraction silently truncated instead of being refused,
  // and a finite-but-unrepresentable value (well past 2^63) invoked undefined
  // behavior on the cast rather than being rejected. int64Property replaces
  // that with the same fraction/range refusal onsetSample and offsetSample
  // already get.
  it('refuses a fractional or out-of-int64-range timeOffsetSamples instead of truncating it', () => {
    expectRangeRefusal(() =>
      renderNotes({
        samples,
        sampleRate,
        notes: [{ onsetSample: 0, offsetSample: 8192, edit: { timeOffsetSamples: 0.5 } }],
      }),
    );
    expectRangeRefusal(() =>
      renderNotes({
        samples,
        sampleRate,
        notes: [{ onsetSample: 0, offsetSample: 8192, edit: { timeOffsetSamples: 1e300 } }],
      }),
    );
  });
});

describe('renderNotes refuses a note that omits a sample bound', () => {
  // `NoteObjectInput` declares onsetSample and offsetSample mandatory, and the
  // reader enforces it rather than defaulting. An omitted bound used to read as
  // 0, which on a hand-built note makes onset and offset equal: a zero-length
  // span renders as nothing, so the note's edit was dropped in silence while the
  // call reported success.
  const render = (note: Record<string, unknown>): unknown => {
    try {
      renderNotes({ samples, sampleRate, notes: [note as unknown as NoteObjectInput] });
      return undefined;
    } catch (error) {
      return error;
    }
  };

  /** A malformed note, and the message the refusal has to carry. */
  const MALFORMED: ReadonlyArray<readonly [string, Record<string, unknown>, string]> = [
    [
      'onsetSample absent',
      { offsetSample: 8192, edit: { gainDb: -20 } },
      'onsetSample must be an integer',
    ],
    [
      'offsetSample absent',
      { onsetSample: 4096, edit: { gainDb: -20 } },
      'offsetSample must be an integer',
    ],
    // Present-but-undefined and present-but-null read as absent here, so the
    // three spellings of "not given" land on one answer instead of three.
    [
      'onsetSample undefined',
      { onsetSample: undefined, offsetSample: 8192 },
      'onsetSample must be an integer',
    ],
    [
      'offsetSample null',
      { onsetSample: 4096, offsetSample: null },
      'offsetSample must be an integer',
    ],
    [
      'onsetSample a string',
      { onsetSample: '4096', offsetSample: 8192 },
      'onsetSample must be an integer',
    ],
    [
      'offsetSample NaN',
      { onsetSample: 4096, offsetSample: Number.NaN },
      'offsetSample must be an integer in [-9007199254740991, 9007199254740991]',
    ],
    // renderableNoteFromVal (notes.cpp) reads these through requireInt64Property,
    // not a raw static_cast<int64_t> of a double: a fraction must be refused
    // rather than silently truncated, and 1e300 rather than cast into undefined
    // behavior. The string case above already proves the type check; these two
    // prove the fraction/range check the type check alone cannot.
    [
      'onsetSample a fraction',
      { onsetSample: 4096.5, offsetSample: 8192 },
      'onsetSample must be an integer',
    ],
    [
      'offsetSample out of int64 range',
      { onsetSample: 4096, offsetSample: 1e300 },
      'offsetSample must be an integer in [-9007199254740991, 9007199254740991]',
    ],
  ];

  for (const [name, note, fragment] of MALFORMED) {
    it(`refuses a note whose ${name}, naming the field`, () => {
      const caught = render(note);
      // A missing or wrong-typed bound is a TypeError; a bound out of its domain a RangeError.
      const kind = /absent|undefined|null|a string/.test(name) ? TypeError : RangeError;
      const error = expectArgumentRefusal(caught, kind, name);
      // The field, not merely "something threw". A refusal for an unrelated
      // reason is indistinguishable from this one without it, which is exactly
      // the case the defect produced.
      expect(error.message).toContain(`renderNotes: notes[0].${fragment}`);
    });
  }

  it('renders the very same note once its span is stated', () => {
    // The control, and it is mandatory: a reader that had started refusing every
    // note satisfies every assertion above. The gain has to be visible in the
    // output too, or a note that was silently dropped reads the same as one that
    // was applied.
    const rendered = renderNotes({
      samples,
      sampleRate,
      notes: [{ onsetSample: 4096, offsetSample: 8192, edit: { gainDb: -20 } }],
    });
    expect(rendered).toHaveLength(samples.length);
    // -20 dB is a factor of 0.1 over the span, measured clear of the edge fades,
    // and nothing outside the span moves at all.
    expect(rms(rendered, 5000, 7000)).toBeCloseTo(rms(samples, 5000, 7000) * 0.1, 4);
    expect(rms(samples, 5000, 7000)).toBeGreaterThan(0.1);
    expect(rendered[0]).toBe(samples[0]);
    expect(rendered[12288]).toBe(samples[12288]);
  });

  it('keeps the note-set entries splitNote and mergeNotes take free of the bounds', () => {
    // Intended, not an oversight: `NoteSetEntry` does not declare the sample
    // bounds at all, because both entry points re-derive every note from the
    // audio and the track. Requiring them here would be a new disagreement
    // between the surfaces rather than one fewer.
    const source = gappedSource();
    const entries: NoteSetEntry[] = extractNotes(source).map((note) => ({
      frameStart: note.frameStart,
      frameEnd: note.frameEnd,
    }));
    expect(entries).toHaveLength(3);
    expect(entries.every((entry) => !('onsetSample' in entry))).toBe(true);

    expect(splitNote({ ...source, notes: entries, index: 1, frame: 18 })).toHaveLength(
      entries.length + 1,
    );
    expect(mergeNotes({ ...source, notes: entries, first: 0, last: 1 })).toHaveLength(
      entries.length - 1,
    );
  });

  const centeredSource = () => ({
    samples: new Float32Array(5120).fill(0.25),
    sampleRate: 16000,
    f0Hz: Float32Array.from([440, 440, 440, 440, 440, 660, 660, 660, 660, 660, 880]),
    voiced: new Int32Array(11).fill(1),
    frameRate: 16000 / 512,
  });

  const centeredEntries = () => {
    const source = centeredSource();
    const extracted = extractNotes(source);
    expect(extracted).toHaveLength(3);
    expect(extracted[1].offsetSample).toBe(5119);
    expect(extracted[2].onsetSample).toBe(5119);
    const entries: NoteSetEntry[] = extracted.map((note) => ({
      frameStart: note.frameStart,
      frameEnd: note.frameEnd,
    }));
    expect(entries.every((entry) => !('onsetSample' in entry))).toBe(true);
    return { source, entries };
  };

  it('[audio_workflow] preserves the repaired terminal boundary through mergeNotes', () => {
    const { source, entries } = centeredEntries();
    const merged = mergeNotes({ ...source, notes: entries, first: 0, last: 1 });
    expect(merged).toHaveLength(2);
    expect(merged[0].offsetSample).toBe(5119);
    expect(
      renderNotes({ samples: source.samples, sampleRate: source.sampleRate, notes: merged }),
    ).toEqual(source.samples);
    for (let i = 0; i < merged.length; i++) {
      expect(merged[i].offsetSample).toBeGreaterThan(merged[i].onsetSample);
      if (i > 0) {
        expect(merged[i - 1].offsetSample).toBeLessThanOrEqual(merged[i].onsetSample);
      }
    }
  });

  it('[audio_workflow] preserves the repaired terminal boundary through splitNote', () => {
    const { source, entries } = centeredEntries();
    const split = splitNote({ ...source, notes: entries, index: 1, frame: 8 });
    expect(split).toHaveLength(4);
    expect(split[2].offsetSample).toBe(5119);
    expect(
      renderNotes({ samples: source.samples, sampleRate: source.sampleRate, notes: split }),
    ).toEqual(source.samples);
    for (let i = 0; i < split.length; i++) {
      expect(split[i].offsetSample).toBeGreaterThan(split[i].onsetSample);
      if (i > 0) {
        expect(split[i - 1].offsetSample).toBeLessThanOrEqual(split[i].onsetSample);
      }
    }
  });

  it('[audio_workflow] refuses a re-derived empty sample span', () => {
    const source = {
      samples: new Float32Array([0.25]),
      sampleRate: 16000,
      f0Hz: Float32Array.from([440, 660, 880]),
      voiced: new Int32Array(3).fill(1),
      frameRate: 16000 / 512,
    };
    const entries: NoteSetEntry[] = [
      { frameStart: 0, frameEnd: 1 },
      { frameStart: 1, frameEnd: 2 },
      { frameStart: 2, frameEnd: 3 },
    ];
    expectCoreRefusal(
      () => mergeNotes({ ...source, notes: entries, first: 0, last: 1 }),
      'mergeNotes: re-derived note has no positive sample span',
    );
  });
});

describe('note input validation', () => {
  const loudSamples = new Float32Array(6400).fill(2);
  const loudSource = { samples: loudSamples, sampleRate: fixtureRate };

  it('rejects note bounds outside the source, including safe int64 extrema', () => {
    const outside: NoteObjectInput = {
      ...handNote(0, 6400),
      onsetSample: 6399,
      offsetSample: 6401,
    };
    expectCoreRefusal(
      () => renderNotes({ ...loudSource, notes: [outside] }),
      'renderNotes: notes[0].offsetSample must be an integer in [0, 6400]',
    );

    const positiveExtreme: NoteObjectInput = {
      ...handNote(0, 6400),
      onsetSample: Number.MAX_SAFE_INTEGER - 1,
      offsetSample: Number.MAX_SAFE_INTEGER,
    };
    expectCoreRefusal(
      () => renderNotes({ ...loudSource, notes: [positiveExtreme] }),
      'renderNotes: notes[0].offsetSample must be an integer in [0, 6400]',
    );

    const negativeExtreme: NoteObjectInput = {
      ...handNote(0, 6400),
      onsetSample: -Number.MAX_SAFE_INTEGER,
      offsetSample: -Number.MAX_SAFE_INTEGER + 1,
    };
    // A negative position is refused by name, not read as an out-of-range sample.
    expectRangeRefusal(() => renderNotes({ ...loudSource, notes: [negativeExtreme] }));

    // The parser also keeps values outside the signed 64-bit range out of the
    // core; this is distinct from a representable position past this audio.
    const outsideInt64: NoteObjectInput = {
      ...handNote(0, 6400),
      onsetSample: 0,
      offsetSample: Number.MAX_VALUE,
    };
    expectRangeRefusal(() => renderNotes({ ...loudSource, notes: [outsideInt64] }));

    // A bad pass-through row must be validated along with the selected row.
    expectCoreRefusal(
      () => renderNotes({ ...loudSource, notes: [handNote(0, 3200), outside] }),
      'renderNotes: notes[1].offsetSample must be an integer in [0, 6400]',
    );
  });

  it('rejects finite gain and envelope edits that would produce non-finite samples', () => {
    expectCoreRefusal(
      () =>
        renderNotes({
          ...loudSource,
          notes: [{ ...handNote(0, 6400), edit: { gainDb: 1000 } }],
        }),
      'renderNotes: notes[0].edit.gainDb must produce a finite linear gain',
    );
    expectCoreRefusal(
      () =>
        renderNotes({
          ...loudSource,
          notes: [
            {
              ...handNote(0, 6400),
              edit: { amplitudeEnvelope: new Float32Array([3.0e38]) },
            },
          ],
        }),
      'renderNotes: Invalid parameter',
    );

    const finiteGain = renderNotes({
      ...loudSource,
      notes: [{ ...handNote(0, 6400), edit: { gainDb: 6 } }],
    });
    expect([...finiteGain].every(Number.isFinite)).toBe(true);

    const finiteEnvelope = renderNotes({
      ...loudSource,
      notes: [{ ...handNote(0, 6400), edit: { amplitudeEnvelope: new Float32Array([1]) } }],
    });
    expect([...finiteEnvelope].every(Number.isFinite)).toBe(true);
  });

  it('validates every scalar edit field on selected and pass-through rows', () => {
    const fields = [
      'pitchSemitones',
      'gainDb',
      'timeStretchRatio',
      'formantSemitones',
      'vibratoDepthChange',
      'driftChange',
    ] as const;
    const badEdit = (field: (typeof fields)[number], value: number): NoteEditInput =>
      ({ [field]: value }) as NoteEditInput;

    for (const field of fields) {
      for (const bad of [Number.NaN, Number.POSITIVE_INFINITY, Number.NEGATIVE_INFINITY]) {
        expectRangeRefusal(() =>
          renderNotes({
            ...loudSource,
            notes: [{ ...handNote(0, 3200), edit: badEdit(field, bad) }],
          }),
        );
        expectRangeRefusal(() =>
          renderNotes({
            ...loudSource,
            notes: [handNote(0, 3200), { ...handNote(3200, 6400), edit: badEdit(field, bad) }],
          }),
        );
      }
    }
  });

  it('rejects a non-positive stretch through split and merge', () => {
    const source = gappedSource();
    const extracted = extractNotes(source);
    expect(extracted).toHaveLength(3);

    const selectedInvalid = extracted.map((note, index) =>
      index === 0 ? { ...note, edit: { timeStretchRatio: -1 } } : note,
    );
    expectRangeRefusal(() => splitNote({ ...source, notes: selectedInvalid, index: 0, frame: 5 }));
    expectRangeRefusal(() => mergeNotes({ ...source, notes: selectedInvalid, first: 0, last: 1 }));

    const passThroughInvalid = extracted.map((note, index) =>
      index === 1 ? { ...note, edit: { timeStretchRatio: -1 } } : note,
    );
    expectRangeRefusal(() =>
      splitNote({ ...source, notes: passThroughInvalid, index: 0, frame: 5 }),
    );
    expectRangeRefusal(() =>
      mergeNotes({ ...source, notes: passThroughInvalid, first: 0, last: 1 }),
    );

    const fields = [
      'pitchSemitones',
      'gainDb',
      'timeStretchRatio',
      'formantSemitones',
      'vibratoDepthChange',
      'driftChange',
    ] as const;
    const badEdit = (field: (typeof fields)[number], value: number): NoteEditInput =>
      ({ [field]: value }) as NoteEditInput;
    for (const field of fields) {
      for (const bad of [Number.NaN, Number.POSITIVE_INFINITY, Number.NEGATIVE_INFINITY]) {
        const selected = extracted.map((note, index) =>
          index === 0 ? { ...note, edit: badEdit(field, bad) } : note,
        );
        expectRangeRefusal(() => splitNote({ ...source, notes: selected, index: 0, frame: 5 }));
        expectRangeRefusal(() => mergeNotes({ ...source, notes: selected, first: 0, last: 1 }));

        const passThrough = extracted.map((note, index) =>
          index === 1 ? { ...note, edit: badEdit(field, bad) } : note,
        );
        expectRangeRefusal(() => splitNote({ ...source, notes: passThrough, index: 0, frame: 5 }));
        expectRangeRefusal(() => mergeNotes({ ...source, notes: passThrough, first: 0, last: 1 }));
      }
    }

    // A ratio of 0 is no longer read as the identity: it is refused like a negative one.
    const zeroed = extracted.map((note, index) =>
      index === 0 ? { ...note, edit: { timeStretchRatio: 0 } } : note,
    );
    expect(() => splitNote({ ...source, notes: zeroed, index: 0, frame: 5 })).toThrow(
      new RangeError('splitNote: notes[0].edit.timeStretchRatio must be finite and greater than 0'),
    );
    expect(() => mergeNotes({ ...source, notes: zeroed, first: 0, last: 1 })).toThrow(
      new RangeError(
        'mergeNotes: notes[0].edit.timeStretchRatio must be finite and greater than 0',
      ),
    );

    // Control: the unit ratio splits and merges.
    const unit = extracted.map((note, index) =>
      index === 0 ? { ...note, edit: { timeStretchRatio: 1 } } : note,
    );
    expect(splitNote({ ...source, notes: unit, index: 0, frame: 5 })).toHaveLength(4);
    expect(mergeNotes({ ...source, notes: unit, first: 0, last: 1 })).toHaveLength(2);
  });
});

describe('renderNotes amplitude envelope', () => {
  // 400 Hz at 16 kHz is 40 samples a period, so each window below holds a whole
  // number of them and the source's RMS is the same in all four.
  const source = sine(400, 0.5, 6400);

  it("applies each note's own envelope and leaves a note without one flat", () => {
    const edited: NoteObjectInput[] = [
      { ...handNote(0, 3200), edit: { amplitudeEnvelope: new Float32Array([0.25, 1]) } },
      // -6.0206 dB is exactly half, flat across the whole span.
      { ...handNote(3200, 6400), edit: { gainDb: -6.0206 } },
    ];
    const rendered = renderNotes({ samples: source, sampleRate: fixtureRate, notes: edited });
    expect(rendered).toHaveLength(source.length);

    // Inset past the 5 ms (80-sample) cross-fade at each span edge.
    const headSource = rms(source, 160, 800);
    const tailSource = rms(source, 2400, 3040);
    expect(headSource).toBeGreaterThan(0);
    expectWithinRel(tailSource, headSource, 1e-4);

    // 0.25 -> 1.0 stretched over the note leaves the envelope at 0.3625 and
    // 0.8875 at these two windows' centres; a window's RMS sits slightly above
    // its centre value because the ramp is squared into it. A one-point read, or
    // an envelope applied to the wrong note, would put the same number at both.
    expectWithinRel(rms(rendered, 160, 800) / headSource, 0.36508, 0.02);
    expectWithinRel(rms(rendered, 2400, 3040) / tailSource, 0.88856, 0.02);

    // The second note is half throughout, not a ramp, so the first note's
    // envelope did not leak into it.
    expectWithinRel(rms(rendered, 3360, 4000) / rms(source, 3360, 4000), 0.5, 0.01);
    expectWithinRel(rms(rendered, 5600, 6240) / rms(source, 5600, 6240), 0.5, 0.01);
  });

  it('reads a plain number array exactly as it reads a Float32Array', () => {
    // The points are copied into WASM memory either way, so the two spellings
    // are the same envelope rather than merely similar ones.
    const rendered = (amplitudeEnvelope: Float32Array | readonly number[]): Float32Array =>
      renderNotes({
        samples: source,
        sampleRate: fixtureRate,
        notes: [{ ...handNote(1920, 6080), edit: { amplitudeEnvelope } }],
      });
    const fromTyped = rendered(new Float32Array([0.25, 1]));
    expect(rendered([0.25, 1])).toEqual(fromTyped);
    // Non-vacuity: the envelope was read at all, so the equality above is not
    // two identical pass-throughs.
    expect(fromTyped).not.toEqual(source);
  });

  it('treats a one-entry envelope as a constant gain', () => {
    const edited: NoteObjectInput[] = [
      { ...handNote(0, 6400), edit: { amplitudeEnvelope: new Float32Array([0.5]) } },
    ];
    const rendered = renderNotes({ samples: source, sampleRate: fixtureRate, notes: edited });
    for (const [lo, hi] of [
      [160, 800],
      [3000, 3640],
      [5600, 6240],
    ]) {
      expectWithinRel(rms(rendered, lo, hi) / rms(source, lo, hi), 0.5, 0.01);
    }
  });

  it('rejects an envelope value that is not a usable linear gain', () => {
    for (const bad of [Number.NaN, Number.POSITIVE_INFINITY, Number.NEGATIVE_INFINITY, -1]) {
      expectCoreRefusal(
        () =>
          renderNotes({
            samples: source,
            sampleRate: fixtureRate,
            notes: [
              { ...handNote(1920, 6080), edit: { amplitudeEnvelope: new Float32Array([1, bad]) } },
            ],
          }),
        'renderNotes: notes[0].edit.amplitudeEnvelope must be finite and at least 0',
      );
    }
    // Positive control: the same note under a usable envelope renders.
    expect(
      renderNotes({
        samples: source,
        sampleRate: fixtureRate,
        notes: [
          { ...handNote(1920, 6080), edit: { amplitudeEnvelope: new Float32Array([1, 0.25]) } },
        ],
      }),
    ).toHaveLength(source.length);
  });
});

describe('renderNotes formant shift', () => {
  const source = vowelTone(200, 1200, 0.1, 6400);

  const renderedWith = (formantSemitones: number, gainDb: number): Float32Array =>
    renderNotes({
      samples: source,
      sampleRate: fixtureRate,
      notes: [{ ...handNote(0, 6400, 200), edit: { formantSemitones: formantSemitones, gainDb } }],
    });

  it('runs no warp at all at 0, so the edit is still the identity', () => {
    // An LPC analysis-resynthesis round at factor 1 would not come back bit for
    // bit, so this is the warp being skipped rather than being harmless.
    expect(renderedWith(0, 0)).toEqual(source);
  });

  it('warps the spectral envelope when the shift is set', () => {
    expectEdited(renderedWith(2, 0), source);
  });

  it('is read on a note the renderer was resynthesizing anyway', () => {
    // Without this the field could merely be deciding whether any work happens.
    expectEdited(renderedWith(2, -3), renderedWith(0, -3));
  });
});

describe('renderNotes pitch curve edits', () => {
  const source = fmTone(220, 30, 5.5, 0.4, fixtureFrames * samplesPerFrame);
  const track = fmTrack(220, 30, 5.5, fixtureFrames);

  it('rejects a curve edit with no track and applies it with one', () => {
    for (const edit of [{ vibratoDepthChange: -1 }, { driftChange: 1 }]) {
      const note = { ...handNote(0, 6400, 220), edit };
      // The curve the edit acts on is the caller's own track, and there is none.
      expectRangeRefusal(() =>
        renderNotes({ samples: source, sampleRate: fixtureRate, notes: [note] }),
      );

      // Its companion: the same edit with the track renders and moves the audio,
      // which is what makes the rejection about the track rather than the field.
      const rendered = renderNotes({
        samples: source,
        sampleRate: fixtureRate,
        notes: [note],
        f0Hz: track,
        frameRate: fixtureFrameRate,
      });
      expect(rendered).toHaveLength(source.length);
      expectEdited(rendered, source);
    }
  });

  it('rejects a track that does not cover the notes it is given', () => {
    const note = { ...handNote(0, 6400, 220), edit: { vibratoDepthChange: -1 } };
    // A note whose frames run past the end of the track: the curve it would be
    // edited on is not there to slice.
    expectRangeRefusal(() =>
      renderNotes({
        samples: source,
        sampleRate: fixtureRate,
        notes: [{ ...note, frameEnd: fixtureFrames + 5 }],
        f0Hz: track,
        frameRate: fixtureFrameRate,
      }),
    );
    for (const badRate of [0, -100]) {
      expectRangeRefusal(() =>
        renderNotes({
          samples: source,
          sampleRate: fixtureRate,
          notes: [note],
          f0Hz: track,
          frameRate: badRate,
        }),
      );
    }
    for (const badRate of [Number.NaN, Number.POSITIVE_INFINITY]) {
      expect(() =>
        renderNotes({
          samples: source,
          sampleRate: fixtureRate,
          notes: [note],
          f0Hz: track,
          frameRate: badRate,
        }),
      ).toThrow('renderNotes: frameRate must be finite');
    }
    // Positive control: a note ending exactly at the track's last frame is
    // inside it, so none of the above passes by rejecting every curve edit.
    expect(note.frameEnd).toBe(fixtureFrames);
    expect(
      renderNotes({
        samples: source,
        sampleRate: fixtureRate,
        notes: [note],
        f0Hz: track,
        frameRate: fixtureFrameRate,
      }),
    ).toHaveLength(source.length);
  });

  it('cuts the curve where vibratoCutoffHz says, defaulting at 3 Hz', () => {
    const renderedAt = (vibratoCutoffHz?: number): Float32Array =>
      renderNotes({
        samples: source,
        sampleRate: fixtureRate,
        notes: [{ ...handNote(0, 6400, 220), edit: { vibratoDepthChange: -1 } }],
        f0Hz: track,
        frameRate: fixtureFrameRate,
        vibratoCutoffHz,
      });

    // Absent keeps the default 3 Hz.
    const fromDefault = renderedAt();
    expect(renderedAt(3)).toEqual(fromDefault);

    // 5.5 Hz sits above a 3 Hz cut and below an 8 Hz one, so flattening the
    // vibrato takes most of the swing at 3 and little of it at 8. A cutoff that
    // was never read would render these two the same.
    const fromWide = renderedAt(8);
    expectEdited(fromWide, fromDefault);

    // And in the direction the filter dictates: at a 3 Hz cut the 5.5 Hz swing
    // is vibrato and flattening takes it, at 8 Hz it is mostly drift and
    // survives, so the 3 Hz render is the one that moved further from the
    // source. Wired backwards this inverts rather than merely shrinking.
    expect(maxDifference(source, fromDefault)).toBeGreaterThan(
      1.5 * maxDifference(source, fromWide),
    );
  });

  it('rejects a cutoff that cannot be one', () => {
    for (const bad of [Number.NaN, Number.POSITIVE_INFINITY, Number.NEGATIVE_INFINITY, -1, 0]) {
      expectRangeRefusal(() =>
        renderNotes({
          samples: source,
          sampleRate: fixtureRate,
          notes: [{ ...handNote(0, 6400, 220), edit: { vibratoDepthChange: -1 } }],
          f0Hz: track,
          frameRate: fixtureFrameRate,
          vibratoCutoffHz: bad,
        }),
      );
    }
  });

  it('is still the identity once the edit carries the envelope and curve fields', () => {
    const extracted = extractNotes({
      samples: source,
      sampleRate: fixtureRate,
      f0Hz: track,
      voiced: new Int32Array(fixtureFrames).fill(1),
      frameRate: fixtureFrameRate,
    });
    expect(extracted.length).toBeGreaterThan(0);

    // The track is handed in, so the identity has to survive the path that reads
    // it rather than only the one that never looks.
    const withTrack = {
      samples: source,
      sampleRate: fixtureRate,
      f0Hz: track,
      frameRate: fixtureFrameRate,
    };
    expect(renderNotes({ ...withTrack, notes: extracted })).toEqual(source);

    // Non-vacuity, one new field at a time: each moves the output off the
    // source, so the equality above is the identity rather than an edit nobody
    // read.
    for (const edit of [
      { formantSemitones: 2 },
      { vibratoDepthChange: -1 },
      { driftChange: 1 },
      { amplitudeEnvelope: new Float32Array([0.25, 1]) },
    ]) {
      const moved = extracted.map((note, index) => (index === 0 ? { ...note, edit } : note));
      expectEdited(renderNotes({ ...withTrack, notes: moved }), source);
    }
  });
});

describe('renderNotes voiced masks', () => {
  const source = fmTone(220, 30, 5.5, 0.4, fixtureFrames * samplesPerFrame);
  const track = fmTrack(220, 30, 5.5, fixtureFrames);
  const note = { ...handNote(0, fixtureFrames * samplesPerFrame, 220), edit: { driftChange: 1 } };

  it('treats a null voiced field as omitted when no f0Hz is supplied', () => {
    const omitted = renderNotes({ samples: source, sampleRate: fixtureRate, notes: [] });
    const explicitNull = renderNotes({
      samples: source,
      sampleRate: fixtureRate,
      notes: [],
      // @ts-expect-error null is not in the type; the runtime still reads it as omitted.
      voiced: null,
    });
    expect(explicitNull).toEqual(omitted);
  });

  it('uses an explicit mask to suppress a positive frame, matching a zeroed track', () => {
    const voiced = new Int32Array(fixtureFrames).fill(1);
    voiced[13] = 0;
    const zeroed = Float32Array.from(track);
    zeroed[13] = 0;

    const masked = renderNotes({
      samples: source,
      sampleRate: fixtureRate,
      notes: [note],
      f0Hz: track,
      voiced,
      frameRate: fixtureFrameRate,
    });
    const baseline = renderNotes({
      samples: source,
      sampleRate: fixtureRate,
      notes: [note],
      f0Hz: zeroed,
      frameRate: fixtureFrameRate,
    });

    expect(maxDifference(masked, baseline)).toBeLessThanOrEqual(1e-6);
    // The unmasked positive candidate remains observable, so equality above is
    // comparing two distinct render paths rather than two pass-throughs.
    const unmasked = renderNotes({
      samples: source,
      sampleRate: fixtureRate,
      notes: [note],
      f0Hz: track,
      frameRate: fixtureFrameRate,
    });
    expect(unmasked).not.toEqual(baseline);
  });

  it('aligns a mask with the full track before slicing a note frame span', () => {
    const offsetNote = {
      ...handNote(5 * samplesPerFrame, 25 * samplesPerFrame, 220),
      edit: { driftChange: 1 },
    };
    const voiced = new Int32Array(fixtureFrames).fill(1);
    voiced[13] = 0;
    const zeroed = Float32Array.from(track);
    zeroed[13] = 0;

    const masked = renderNotes({
      samples: source,
      sampleRate: fixtureRate,
      notes: [offsetNote],
      f0Hz: track,
      voiced,
      frameRate: fixtureFrameRate,
    });
    const baseline = renderNotes({
      samples: source,
      sampleRate: fixtureRate,
      notes: [offsetNote],
      f0Hz: zeroed,
      frameRate: fixtureFrameRate,
    });
    expect(maxDifference(masked, baseline)).toBeLessThanOrEqual(1e-6);
  });

  it('rejects a mask without f0Hz and a mismatched mask', () => {
    expect(() =>
      renderNotes({
        samples: source,
        sampleRate: fixtureRate,
        notes: [],
        voiced: new Int32Array(fixtureFrames).fill(1),
      }),
    ).toThrow(new TypeError('renderNotes: f0Hz must be given when voiced is given'));
    expect(() =>
      renderNotes({
        samples: source,
        sampleRate: fixtureRate,
        notes: [note],
        f0Hz: track,
        voiced: new Int32Array(fixtureFrames - 1).fill(1),
        frameRate: fixtureFrameRate,
      }),
    ).toThrow('renderNotes: voiced must have the same length as f0Hz');
  });

  it('rejects unsupported voiced containers before the native call', () => {
    for (const voiced of ['111', new Float64Array(fixtureFrames).fill(1)]) {
      expectVoicedTypeError(
        () =>
          renderNotes({
            samples: source,
            sampleRate: fixtureRate,
            notes: [],
            f0Hz: track,
            voiced: voiced as never,
            frameRate: fixtureFrameRate,
          }),
        'renderNotes',
      );
    }
  });

  it('rejects unsupported voiced containers before checking their length', () => {
    for (const voiced of ['1', new Float64Array(fixtureFrames - 1).fill(1), {}]) {
      expectVoicedTypeError(
        () =>
          renderNotes({
            samples: source,
            sampleRate: fixtureRate,
            notes: [],
            f0Hz: track,
            voiced: voiced as never,
            frameRate: fixtureFrameRate,
          }),
        'renderNotes',
      );
    }
  });
});

describe('decomposeNotePitch', () => {
  const centreHz = 196;
  const curveFrames = 400;
  const components = [
    { hz: 0.5, cents: 60 },
    { hz: 5.5, cents: 40 },
  ];
  const curve = injectedF0(centreHz, curveFrames, components);

  it('treats a null voiced field as omitted', () => {
    const base = { f0Hz: curve, frameRate: fixtureFrameRate, medianHz: centreHz };
    // @ts-expect-error null is not in the type; the runtime still reads it as omitted.
    expect(decomposeNotePitch({ ...base, voiced: null })).toEqual(decomposeNotePitch(base));
  });

  it('splits a curve into two parts that add back up to it', () => {
    const split = decomposeNotePitch({
      f0Hz: curve,
      frameRate: fixtureFrameRate,
      medianHz: centreHz,
      vibratoCutoffHz: 3,
    });
    expect(split.centerHz).toBe(centreHz);
    expect(split.driftCents).toHaveLength(curveFrames);
    expect(split.vibratoCents).toHaveLength(curveFrames);

    let worst = 0;
    let driftPeak = 0;
    let vibratoPeak = 0;
    for (let i = 0; i < curveFrames; i++) {
      const cents = centsAbove(curve[i], centreHz);
      worst = Math.max(worst, Math.abs(split.driftCents[i] + split.vibratoCents[i] - cents));
      driftPeak = Math.max(driftPeak, Math.abs(split.driftCents[i]));
      vibratoPeak = Math.max(vibratoPeak, Math.abs(split.vibratoCents[i]));
    }
    expect(worst).toBeLessThan(1e-3);

    // Two zero curves satisfy the sum as well, so both have to carry something.
    // 0.5 Hz and 5.5 Hz sit either side of the 3 Hz cut, so each does.
    expect(driftPeak).toBeGreaterThan(10);
    expect(vibratoPeak).toBeGreaterThan(10);
  });

  it('takes the cutoff default only when it is absent', () => {
    const at = (vibratoCutoffHz?: number) =>
      decomposeNotePitch({
        f0Hz: curve,
        frameRate: fixtureFrameRate,
        medianHz: centreHz,
        vibratoCutoffHz,
      });
    const explicitDefault = at(3);
    expect(at()).toEqual(explicitDefault);
    // Non-vacuity: the cutoff does decide the split, so the equality above is
    // the default being applied rather than an argument nobody reads.
    expect(at(8)).not.toEqual(explicitDefault);
  });

  it('uses voiced flags to suppress candidates and reports an all-false mask as empty', () => {
    const voiced = new Int32Array(curveFrames).fill(1);
    voiced[37] = 0;
    const zeroed = Float32Array.from(curve);
    zeroed[37] = 0;
    const masked = decomposeNotePitch({
      f0Hz: curve,
      voiced,
      frameRate: fixtureFrameRate,
      medianHz: centreHz,
      vibratoCutoffHz: 3,
    });
    const baseline = decomposeNotePitch({
      f0Hz: zeroed,
      frameRate: fixtureFrameRate,
      medianHz: centreHz,
      vibratoCutoffHz: 3,
    });
    expectPitchSplitClose(masked, baseline);
    expect(
      decomposeNotePitch({
        f0Hz: curve,
        frameRate: fixtureFrameRate,
        medianHz: centreHz,
        vibratoCutoffHz: 3,
      }),
    ).not.toEqual(baseline);

    const empty = decomposeNotePitch({
      f0Hz: curve,
      voiced: new Int32Array(curveFrames),
      frameRate: fixtureFrameRate,
      medianHz: centreHz,
      vibratoCutoffHz: 3,
    });
    expect(empty.centerHz).toBe(0);
    expect(empty.driftCents).toHaveLength(0);
    expect(empty.vibratoCents).toHaveLength(0);
  });

  it('does not let a true flag resurrect an unusable F0 value', () => {
    const invalid = Float32Array.from(curve);
    invalid[11] = Number.NaN;
    invalid[29] = -1;
    const withMask = decomposeNotePitch({
      f0Hz: invalid,
      voiced: new Int32Array(curveFrames).fill(1),
      frameRate: fixtureFrameRate,
      medianHz: centreHz,
    });
    const withoutMask = decomposeNotePitch({
      f0Hz: invalid,
      frameRate: fixtureFrameRate,
      medianHz: centreHz,
    });
    expectPitchSplitClose(withMask, withoutMask);
  });

  it('rejects unsupported voiced containers before the native call', () => {
    const base = { f0Hz: curve, frameRate: fixtureFrameRate, medianHz: centreHz };
    for (const voiced of ['111', new Float64Array(curveFrames).fill(1)]) {
      expectVoicedTypeError(
        () => decomposeNotePitch({ ...base, voiced: voiced as never }),
        'decomposeNotePitch',
      );
    }
  });

  it('rejects unsupported voiced containers before checking their length', () => {
    const base = { f0Hz: curve, frameRate: fixtureFrameRate, medianHz: centreHz };
    for (const voiced of ['1', new Float64Array(curveFrames - 1).fill(1), {}]) {
      expectVoicedTypeError(
        () => decomposeNotePitch({ ...base, voiced: voiced as never }),
        'decomposeNotePitch',
      );
    }
  });

  it('reports a note with no usable pitch as an empty result', () => {
    // A measurement that came up empty is not a bad argument, so it is reported
    // rather than rejected.
    const expectEmpty = (f0: Float32Array, medianHz: number): void => {
      const split = decomposeNotePitch({ f0Hz: f0, frameRate: fixtureFrameRate, medianHz });
      expect(split.centerHz).toBe(0);
      expect(split.driftCents).toHaveLength(0);
      expect(split.vibratoCents).toHaveLength(0);
    };
    // Not one usable frame to hold anything from.
    expectEmpty(new Float32Array(curveFrames), centreHz);
    // A curve, but no centre to measure it against.
    expectEmpty(curve, 0);

    // The same curve with a centre is not an empty measurement, so neither of
    // the two above passes by emptying every call.
    const usable = decomposeNotePitch({
      f0Hz: curve,
      frameRate: fixtureFrameRate,
      medianHz: centreHz,
    });
    expect(usable.centerHz).toBe(centreHz);
    expect(usable.driftCents).toHaveLength(curveFrames);
  });

  it('rejects malformed arguments', () => {
    const base = { f0Hz: curve, frameRate: fixtureFrameRate, medianHz: centreHz };
    expectRangeRefusal(() => decomposeNotePitch({ ...base, f0Hz: new Float32Array(0) }));
    expect(() => decomposeNotePitch({ ...base, voiced: new Int32Array(curveFrames - 1) })).toThrow(
      'decomposeNotePitch: voiced must have the same length as f0Hz',
    );
    expect(() =>
      decomposeNotePitch({
        f0Hz: undefined as never,
        frameRate: Number.NaN,
        medianHz: centreHz,
        voiced: '1' as never,
      }),
    ).toThrow('decomposeNotePitch: f0Hz must be a Float32Array');
    // A frame carrying no pitch is spelled zero, negative or non-finite, and
    // all three are read rather than refused. The frame rate and the centre
    // below are still rejected, so this is not a blanket acceptance.
    for (const noPitch of [Number.NaN, Number.POSITIVE_INFINITY, Number.NEGATIVE_INFINITY, -1]) {
      const track = Float32Array.from(curve);
      track[7] = noPitch;
      expect(decomposeNotePitch({ ...base, f0Hz: track }).centerHz).toBeGreaterThan(0);
    }
    for (const badRate of [0, -100]) {
      expectRangeRefusal(() => decomposeNotePitch({ ...base, frameRate: badRate }));
    }
    for (const badRate of [Number.NaN, Number.POSITIVE_INFINITY]) {
      expect(() => decomposeNotePitch({ ...base, frameRate: badRate })).toThrow(
        'decomposeNotePitch: frameRate must be finite',
      );
    }
    // 0 is the no-pitch spelling, so only a centre that cannot be one is rejected.
    for (const bad of [-1, Number.NaN, Number.POSITIVE_INFINITY, Number.NEGATIVE_INFINITY]) {
      expectRangeRefusal(() => decomposeNotePitch({ ...base, medianHz: bad }));
    }
    // The cutoff's default is selected by omission; a given 0 is refused as renderNotes refuses it.
    for (const bad of [0, -1, Number.NaN, Number.POSITIVE_INFINITY, Number.NEGATIVE_INFINITY]) {
      expect(() => decomposeNotePitch({ ...base, vibratoCutoffHz: bad })).toThrow(
        new RangeError('decomposeNotePitch: vibratoCutoffHz must be finite and greater than 0'),
      );
    }
    // Positive control: the same call with nothing poisoned succeeds.
    expect(decomposeNotePitch(base).driftCents).toHaveLength(curveFrames);
  });
});

describe('raw note pitch entry points', () => {
  const source = fmTone(220, 30, 5.5, 0.4, fixtureFrames * samplesPerFrame);
  const track = fmTrack(220, 30, 5.5, fixtureFrames);
  const note = { ...handNote(0, fixtureFrames * samplesPerFrame, 220), edit: { driftChange: 1 } };

  it('applies the voiced mask through raw renderNotes and decomposeNotePitch calls', () => {
    const module = getSonareModule() as unknown as RawNoteModule;
    const voiced = new Float32Array(fixtureFrames).fill(1);
    voiced[13] = 0;
    const zeroed = Float32Array.from(track);
    zeroed[13] = 0;

    const maskedRender = module.renderNotes(source, fixtureRate, [note], {
      f0Hz: track,
      voiced,
      frameRate: fixtureFrameRate,
    });
    const baselineRender = module.renderNotes(source, fixtureRate, [note], {
      f0Hz: zeroed,
      frameRate: fixtureFrameRate,
    });
    expect(maxDifference(maskedRender, baselineRender)).toBeLessThanOrEqual(1e-6);

    const maskedSplit = module.decomposeNotePitch(track, voiced, fixtureFrameRate, 220, 3);
    const baselineSplit = module.decomposeNotePitch(zeroed, undefined, fixtureFrameRate, 220, 3);
    expectPitchSplitClose(maskedSplit, baselineSplit);
  });

  it('enforces voiced shape requirements through raw calls', () => {
    const module = getSonareModule() as unknown as RawNoteModule;
    expect(() =>
      module.renderNotes(source, fixtureRate, [], {
        voiced: new Float32Array(fixtureFrames).fill(1),
      }),
    ).toThrow();
    expect(() =>
      module.renderNotes(source, fixtureRate, [note], {
        f0Hz: track,
        voiced: new Float32Array(fixtureFrames - 1).fill(1),
        frameRate: fixtureFrameRate,
      }),
    ).toThrow();
    expect(() =>
      module.decomposeNotePitch(
        track,
        new Float32Array(fixtureFrames - 1).fill(1),
        fixtureFrameRate,
        220,
        3,
      ),
    ).toThrow();
  });
});

describe('splitNote', () => {
  it('raw note entry points refuse voicedProb beside voiced flags', () => {
    const source = gappedSource();
    const module = getSonareModule();
    const voiced = Float32Array.from(source.voiced);
    const prob = new Float32Array(fixtureFrames).fill(1);
    const options = {};
    const notes = module.extractNotes(
      source.samples,
      source.sampleRate,
      source.f0Hz,
      undefined,
      voiced,
      source.frameRate,
      options,
    );
    const calls = [
      () =>
        module.extractNotes(
          source.samples,
          source.sampleRate,
          source.f0Hz,
          prob,
          voiced,
          source.frameRate,
          options,
        ),
      () =>
        module.splitNote(
          source.samples,
          source.sampleRate,
          source.f0Hz,
          prob,
          voiced,
          source.frameRate,
          notes,
          1,
          18,
          options,
        ),
      () =>
        module.mergeNotes(
          source.samples,
          source.sampleRate,
          source.f0Hz,
          prob,
          voiced,
          source.frameRate,
          notes,
          0,
          1,
          options,
        ),
    ];
    for (const call of calls) {
      expect(call).toThrow(/voiced must be omitted when voicedProb is given$/);
    }
  });

  it('refuses any voicedProb beside explicit voiced flags, before reading it', () => {
    const source = gappedSource();
    const notes = extractNotes(source);
    const probabilities = [
      new Float32Array(fixtureFrames).fill(1),
      new Float32Array(fixtureFrames - 1),
      new Float32Array(fixtureFrames).fill(Number.NaN),
      new Float32Array(fixtureFrames).fill(1.5),
    ];

    for (const voicedProb of probabilities) {
      for (const call of [
        () => extractNotes({ ...source, voicedProb }),
        () => splitNote({ ...source, voicedProb, notes, index: 1, frame: 18 }),
        () => mergeNotes({ ...source, voicedProb, notes, first: 0, last: 1 }),
      ]) {
        expect(call).toThrow(TypeError);
        expect(call).toThrow(/: voiced must be omitted when voicedProb is given$/);
      }
    }

    expect(() =>
      extractNotes({
        ...source,
        voiced: undefined,
        voicedProb: probabilities[1],
      }),
    ).toThrow(RangeError);
    for (const voicedProb of probabilities.slice(2)) {
      expectRangeRefusal(() => extractNotes({ ...source, voiced: undefined, voicedProb }));
    }
  });

  it('keeps supported voiced containers meaningful across split and merge', () => {
    const source = gappedSource();
    const expected = extractNotes(source);
    const flags = Array.from(source.voiced, (value) => value !== 0);
    const containers = [
      flags,
      flags.map((value) => (value ? 1 : 0)),
      Uint8Array.from(source.voiced),
      Float32Array.from(source.voiced),
    ] as const;
    const expectedSplit = splitNote({ ...source, notes: expected, index: 1, frame: 18 });
    const expectedMerge = mergeNotes({ ...source, notes: expected, first: 0, last: 1 });

    for (const voiced of containers) {
      expect(splitNote({ ...source, voiced, notes: expected, index: 1, frame: 18 })).toEqual(
        expectedSplit,
      );
      expect(mergeNotes({ ...source, voiced, notes: expected, first: 0, last: 1 })).toEqual(
        expectedMerge,
      );
    }
  });

  it('treats a null voiced field as omitted while using voicedProb', () => {
    const source = gappedSource();
    const expected = extractNotes(source);
    const voicedProb = Float32Array.from(source.voiced);
    const omitted = {
      ...source,
      voiced: undefined,
      voicedProb,
      notes: expected,
    };
    const explicitNull: typeof omitted = {
      ...omitted,
      // @ts-expect-error null is not in the type; the runtime still reads it as omitted.
      voiced: null,
    };
    expect(splitNote({ ...omitted, index: 1, frame: 18 })).toEqual(
      splitNote({ ...explicitNull, index: 1, frame: 18 }),
    );
    expect(mergeNotes({ ...omitted, first: 0, last: 1 })).toEqual(
      mergeNotes({ ...explicitNull, first: 0, last: 1 }),
    );
  });

  it('uses the shared voiced length message for split and merge', () => {
    const source = gappedSource();
    const notes = extractNotes(source);
    const short = new Int32Array(fixtureFrames - 1);
    expect(() => splitNote({ ...source, voiced: short, notes, index: 1, frame: 18 })).toThrow(
      'splitNote: voiced must have the same length as f0Hz',
    );
    expect(() => mergeNotes({ ...source, voiced: short, notes, first: 0, last: 1 })).toThrow(
      'mergeNotes: voiced must have the same length as f0Hz',
    );
    expect(() =>
      splitNote({
        ...source,
        voiced: undefined,
        voicedProb: new Float32Array(fixtureFrames - 1),
        notes,
        index: 1,
        frame: 18,
      }),
    ).toThrow('splitNote: voicedProb must have the same length as f0Hz');
    expect(() =>
      mergeNotes({
        ...source,
        voiced: undefined,
        voicedProb: new Float32Array(fixtureFrames - 1),
        notes,
        first: 0,
        last: 1,
      }),
    ).toThrow('mergeNotes: voicedProb must have the same length as f0Hz');
  });

  it('rejects unsupported voiced containers through split and merge', () => {
    const source = gappedSource();
    const notes = extractNotes(source);
    const invalid = [
      '1'.repeat(fixtureFrames),
      new Float64Array(fixtureFrames).fill(1),
      { length: fixtureFrames, 0: 1 },
      Array<string>(fixtureFrames).fill('0'),
      Array<object>(fixtureFrames).fill({}),
    ];
    for (const voiced of invalid) {
      expectVoicedTypeError(
        () => splitNote({ ...source, voiced: voiced as never, notes, index: 1, frame: 18 }),
        'splitNote',
      );
      expectVoicedTypeError(
        () => mergeNotes({ ...source, voiced: voiced as never, notes, first: 0, last: 1 }),
        'mergeNotes',
      );
    }
  });

  it('rejects unsupported voiced containers before checking their length', () => {
    const source = gappedSource();
    const notes = extractNotes(source);
    const invalid = ['1', new Float64Array(fixtureFrames - 1).fill(1), {}];
    for (const voiced of invalid) {
      expectVoicedTypeError(
        () => splitNote({ ...source, voiced: voiced as never, notes, index: 1, frame: 18 }),
        'splitNote',
      );
      expectVoicedTypeError(
        () => mergeNotes({ ...source, voiced: voiced as never, notes, first: 0, last: 1 }),
        'mergeNotes',
      );
    }
  });

  it('keeps every note pointing at its own frames', () => {
    const source = gappedSource();
    const before = extractNotes(source);
    expect(before).toHaveLength(3);
    expect(before.map((note) => [note.frameStart, note.frameEnd])).toEqual([
      [0, 10],
      [12, 25],
      [27, 40],
    ]);
    // No two amplitude values agree, so comparing a curve against the wrong one
    // cannot pass.
    const everyValue = before.flatMap((note) => [...note.amplitude]).sort((a, b) => a - b);
    for (let i = 1; i < everyValue.length; i++) {
      expect(everyValue[i] - everyValue[i - 1]).toBeGreaterThan(1e-4);
    }

    const split = splitNote({ ...source, notes: before, index: 1, frame: 18 });
    expect(split).toHaveLength(4);

    // The cut lands where it was asked for and the spans stay contiguous.
    expect(split[1].frameStart).toBe(12);
    expect(split[1].frameEnd).toBe(18);
    expect(split[2].frameStart).toBe(18);
    expect(split[2].frameEnd).toBe(25);
    expect(split[1].offsetSample).toBe(split[2].onsetSample);
    expect(split[1].onsetSample).toBe(before[1].onsetSample);
    expect(split[2].offsetSample).toBe(before[1].offsetSample);

    // Every note, the untouched ones included, holds its own values — a wrapper
    // that cannot supply a pass-through note's curve produces spans that look
    // right over a neighbour's data, which only the values catch.
    expect(split[0].amplitude).toEqual(before[0].amplitude);
    expect(split[3].amplitude).toEqual(before[2].amplitude);
    expect(Float32Array.from([...split[1].amplitude, ...split[2].amplitude])).toEqual(
      before[1].amplitude,
    );

    // The untouched notes are re-derived rather than copied, and come back equal.
    for (const [after, original] of [
      [split[0], before[0]],
      [split[3], before[2]],
    ] as const) {
      expect(after.onsetSample).toBe(original.onsetSample);
      expect(after.offsetSample).toBe(original.offsetSample);
      expect(after.medianHz).toBe(original.medianHz);
      expect(after.medianCents).toBe(original.medianCents);
      expect(after.f0Stability).toBe(original.f0Stability);
    }

    // No note carried an envelope in, so none comes back with one.
    for (const note of split) {
      expect(note.edit.amplitudeEnvelope).toHaveLength(0);
    }
  });

  it('refuses a timeStretchRatio of 0 rather than reading it as 1', () => {
    const source = plainSource();
    const before = extractNotes(source);
    expect(before).toHaveLength(1);

    const zeroed = [{ ...before[0], edit: { timeStretchRatio: 0 } }];
    expect(() => splitNote({ ...source, notes: zeroed, index: 0, frame: 20 })).toThrow(
      new RangeError('splitNote: notes[0].edit.timeStretchRatio must be finite and greater than 0'),
    );
    // Control: the extracted note, whose ratio is already 1, splits in two.
    const split = splitNote({ ...source, notes: before, index: 0, frame: 20 });
    expect(split).toHaveLength(2);
    for (const half of split) {
      expect(half.edit.timeStretchRatio).toBe(1);
    }
  });

  it("cuts the source note's envelope at the same proportion as the span", () => {
    const source = plainSource();
    const before = extractNotes(source);
    expect(before[0].frameStart).toBe(0);
    expect(before[0].frameEnd).toBe(40);

    const withEnvelope = [
      { ...before[0], edit: { amplitudeEnvelope: new Float32Array([0.25, 1]) } },
    ];
    const split = splitNote({ ...source, notes: withEnvelope, index: 0, frame: 20 });
    expect(split).toHaveLength(2);
    const first = split[0].edit.amplitudeEnvelope;
    const second = split[1].edit.amplitudeEnvelope;
    expect(first.length).toBeGreaterThan(0);
    expect(second.length).toBeGreaterThan(0);

    // The cut is at the note's midpoint, so a 0.25 -> 1.0 ramp parts at 0.625.
    expect(first[0]).toBeCloseTo(0.25, 4);
    expect(first[first.length - 1]).toBeCloseTo(0.625, 1);
    expect(second[0]).toBeCloseTo(first[first.length - 1], 4);
    expect(second[second.length - 1]).toBeCloseTo(1, 4);
    // Nothing outside the source note's own two points reached either half.
    for (const value of [...first, ...second]) {
      expect(value).toBeGreaterThanOrEqual(0.25 - 1e-5);
      expect(value).toBeLessThanOrEqual(1 + 1e-5);
    }
  });

  it('gives both halves a one-entry envelope unchanged, because it is a constant', () => {
    const source = plainSource();
    const before = extractNotes(source);
    const withEnvelope = [{ ...before[0], edit: { amplitudeEnvelope: new Float32Array([0.5]) } }];
    const split = splitNote({ ...source, notes: withEnvelope, index: 0, frame: 20 });
    for (const half of split) {
      expect(half.edit.amplitudeEnvelope).toEqual(new Float32Array([0.5]));
    }
  });

  it('rejects an out-of-range index and a frame outside the note', () => {
    const source = gappedSource();
    const before = extractNotes(source);
    expect(before).toHaveLength(3);

    for (const index of [before.length, before.length + 4]) {
      expectRangeRefusal(() => splitNote({ ...source, notes: before, index, frame: 18 }));
    }
    expectRangeRefusal(() => splitNote({ ...source, notes: [], index: 0, frame: 18 }));

    // Strictly inside the note's own span, so neither of its boundaries is a
    // legal cut and neither is a frame belonging to another note.
    for (const frame of [12, 25, 5, 30, -1, 100]) {
      expectCoreRefusal(
        () => splitNote({ ...source, notes: before, index: 1, frame }),
        'splitNote: frame must be greater than notes[1].frameStart and less than notes[1].frameEnd',
      );
    }

    // A note the set cannot describe: an empty span, and one running past the
    // track the whole set is re-derived against.
    const emptySpan = before.map((note, index) =>
      index === 1 ? { ...note, frameEnd: note.frameStart } : note,
    );
    expectCoreRefusal(
      () => splitNote({ ...source, notes: emptySpan, index: 0, frame: 5 }),
      'splitNote: frameStart must be less than frameEnd',
    );
    const beyond = before.map((note, index) =>
      index === 2 ? { ...note, frameEnd: fixtureFrames + 1 } : note,
    );
    expectCoreRefusal(
      () => splitNote({ ...source, notes: beyond, index: 0, frame: 5 }),
      'splitNote: frameEnd must be an integer in [-2147483648, 40]',
    );

    // The track arguments extraction itself rejects.
    expectTypeRefusal(() =>
      splitNote({ ...source, voiced: undefined, notes: before, index: 1, frame: 18 }),
    );
    expectRangeRefusal(() =>
      splitNote({ ...source, frameRate: 0, notes: before, index: 1, frame: 18 }),
    );
    expectRangeRefusal(() =>
      splitNote({
        ...source,
        notes: before.map((note) => ({
          ...note,
          edit: { amplitudeEnvelope: new Float32Array([1, -1]) },
        })),
        index: 1,
        frame: 18,
      }),
    );

    // Positive controls: one frame in from either end of the note is legal, and
    // both halves keep a span.
    for (const frame of [13, 24]) {
      const split = splitNote({ ...source, notes: before, index: 1, frame });
      expect(split).toHaveLength(4);
      expect(split[1].frameEnd).toBe(frame);
      expect(split[2].frameStart).toBe(frame);
    }
  });
});

describe('mergeNotes', () => {
  it('spans the gap it joins over and keeps every note aligned', () => {
    const source = gappedSource();
    const before = extractNotes(source);
    expect(before).toHaveLength(3);

    const merged = mergeNotes({ ...source, notes: before, first: 0, last: 1 });
    // last - first notes go away, so the count drops by exactly one here.
    expect(merged).toHaveLength(2);
    expect(merged[0].frameStart).toBe(0);
    expect(merged[0].frameEnd).toBe(25);
    expect(merged[0].onsetSample).toBe(before[0].onsetSample);
    expect(merged[0].offsetSample).toBe(before[1].offsetSample);
    expect(merged[1].amplitude).toEqual(before[2].amplitude);

    // The merged note's curve covers the gap the segmenter cut at, so it holds
    // the two frames neither neighbour carried.
    const joined = merged[0].amplitude;
    expect(joined).toHaveLength(25);
    expect(Float32Array.from(joined.subarray(0, 10))).toEqual(before[0].amplitude);
    expect(Float32Array.from(joined.subarray(12))).toEqual(before[1].amplitude);
    // The gap's own amplitude lives in the audio, not in either neighbour.
    expect(joined[10]).toBeGreaterThan(0);
    expect(joined[11]).toBeGreaterThan(0);
  });

  it("takes the first note's edit", () => {
    const source = gappedSource();
    const before = extractNotes(source);
    const edits = [{ gainDb: -3, pitchSemitones: 2 }, { gainDb: 9, muted: true }, undefined];
    const edited = before.map((note, index) =>
      edits[index] ? { ...note, edit: edits[index] } : note,
    );

    const merged = mergeNotes({ ...source, notes: edited, first: 0, last: 1 });
    expect(merged).toHaveLength(2);
    expect(merged[0].edit.gainDb).toBe(-3);
    expect(merged[0].edit.pitchSemitones).toBe(2);
    // The second note's edit does not survive: the rule is the first note's
    // edit, not a merge of the two.
    expect(merged[0].edit.muted).toBe(false);
  });

  it('undoes a split, returning the spans and the curves it started from', () => {
    const source = gappedSource();
    const before = extractNotes(source);
    const split = splitNote({ ...source, notes: before, index: 1, frame: 18 });
    expect(split).toHaveLength(4);

    const rejoined = mergeNotes({ ...source, notes: split, first: 1, last: 2 });
    expect(rejoined).toHaveLength(before.length);
    for (let i = 0; i < rejoined.length; i++) {
      expect(rejoined[i].onsetSample).toBe(before[i].onsetSample);
      expect(rejoined[i].offsetSample).toBe(before[i].offsetSample);
      expect(rejoined[i].frameStart).toBe(before[i].frameStart);
      expect(rejoined[i].frameEnd).toBe(before[i].frameEnd);
      expect(rejoined[i].medianHz).toBe(before[i].medianHz);
      expect(rejoined[i].amplitude).toEqual(before[i].amplitude);
    }
  });

  it('rejects a first/last pair that is not an ascending in-range run', () => {
    const source = gappedSource();
    const before = extractNotes(source);
    expect(before).toHaveLength(3);

    // A run of one is not a merge, and a run cannot run backwards.
    for (const [first, last] of [
      [1, 1],
      [2, 1],
      [0, before.length],
      [before.length, before.length + 1],
    ]) {
      expectRangeRefusal(() => mergeNotes({ ...source, notes: before, first, last }));
    }
    expectRangeRefusal(() => mergeNotes({ ...source, notes: [], first: 0, last: 1 }));

    // A note the set cannot describe, the same two ways a split rejects.
    const emptySpan = before.map((note, index) =>
      index === 2 ? { ...note, frameEnd: note.frameStart } : note,
    );
    expectCoreRefusal(
      () => mergeNotes({ ...source, notes: emptySpan, first: 0, last: 1 }),
      'mergeNotes: frameStart must be less than frameEnd',
    );
    const beyond = before.map((note, index) =>
      index === 2 ? { ...note, frameEnd: fixtureFrames + 1 } : note,
    );
    expectCoreRefusal(
      () => mergeNotes({ ...source, notes: beyond, first: 0, last: 1 }),
      'mergeNotes: frameEnd must be an integer in [-2147483648, 40]',
    );

    // The track arguments extraction itself rejects.
    expectTypeRefusal(() =>
      mergeNotes({ ...source, voiced: undefined, notes: before, first: 0, last: 1 }),
    );
    expectRangeRefusal(() =>
      mergeNotes({ ...source, frameRate: 0, notes: before, first: 0, last: 1 }),
    );

    // Positive control: merging the whole run collapses the list to one note
    // over the whole span, so none of the above passes by rejecting every merge.
    const all = mergeNotes({ ...source, notes: before, first: 0, last: 2 });
    expect(all).toHaveLength(1);
    expect(all[0].frameStart).toBe(before[0].frameStart);
    expect(all[0].frameEnd).toBe(before[2].frameEnd);
  });
});

/**
 * The one fixture here measured rather than hand-built: whether the shipped
 * pitchPyin-to-extractNotes example runs is a question about what pitchPyin
 * actually returns, so a hand-written track cannot answer it.
 */
describe('the documented pitchPyin to extractNotes pipeline', () => {
  const pipelineLength = sampleRate;

  // A tone with its middle third silenced, so pYIN has genuinely unvoiced
  // frames to report. A continuous tone has none, and the first case below
  // would then pass on an input too clean to tell.
  const gappedTone = (() => {
    const out = new Float32Array(pipelineLength);
    for (let i = 0; i < pipelineLength; i++) {
      out[i] = 0.4 * Math.sin((2 * Math.PI * 220 * i) / sampleRate);
    }
    out.fill(0, Math.floor(pipelineLength / 3), Math.floor((2 * pipelineLength) / 3));
    return out;
  })();

  it('segments the default track, whose unvoiced frames are NaN', () => {
    const pitch = pitchPyin({ samples: gappedTone, sampleRate });

    // Both halves of the track are real: the silence is NaN and the tone is
    // not, so the success below is the NaN frames being read as carrying no
    // pitch rather than an artefact of a degenerate fixture.
    const nanFrames = [...pitch.f0].filter((hz) => Number.isNaN(hz)).length;
    expect(nanFrames).toBeGreaterThan(0);
    expect(nanFrames).toBeLessThan(pitch.f0.length);
    expect(pitch.voicedFlag.filter(Boolean).length).toBeGreaterThan(0);

    const notes = extractNotes({
      samples: gappedTone,
      sampleRate,
      f0Hz: pitch.f0,
      voiced: pitch.voicedFlag,
      frameRate,
      minNoteMs: 40,
    });
    expect(notes.length).toBeGreaterThan(0);
    for (const note of notes) {
      expect(note.medianHz).toBeCloseTo(220, 0);
    }
  });

  it('segments the track fillNa produces', () => {
    const pitch = pitchPyin({ samples: gappedTone, sampleRate, fillNa: true });
    // The track lives on `f0`; `f0Hz` is the name extractNotes reads it under.
    expect(pitch.f0).toBeInstanceOf(Float32Array);
    expect([...pitch.f0].every((hz) => Number.isFinite(hz))).toBe(true);

    const notes = extractNotes({
      samples: gappedTone,
      sampleRate,
      f0Hz: pitch.f0,
      voiced: pitch.voicedFlag,
      frameRate,
      minNoteMs: 40,
    });
    expect(notes.length).toBeGreaterThan(0);
    for (const note of notes) {
      expect(note.offsetSample).toBeGreaterThan(note.onsetSample);
      expectWithinRel(note.medianHz, 220, 0.02);
    }

    // The notes go back where they came from: the whole point of extracting
    // them is to edit and render them.
    const edited = [
      { ...notes[0], edit: { ...notes[0].edit, pitchSemitones: 1 } },
      ...notes.slice(1),
    ];
    expect(renderNotes({ samples: gappedTone, sampleRate, notes: edited })).toHaveLength(
      pipelineLength,
    );
  });
});

describe('an index into a note set is refused above the addressable range', () => {
  // The shared count reader accepts the whole JS safe-integer range, and its
  // narrowing saturates on wasm32, so 2**32 and 2**40 both arrive as the last
  // address. For a position in a buffer that is not a clamp, it is a different
  // note -- and for a PAIR it is worse, because two saturated indices compare
  // equal and any ordering test they have to satisfy passes on two notes that
  // do not exist.
  //
  // ASSERTING A REFUSAL WOULD BE VACUOUS HERE, which is why these read the
  // message. A saturated index is out of the note set's range too, so the old
  // behaviour also threw -- from the set's bound check, about a note that was
  // never asked for. Only the sender of the refusal tells the two apart.
  const BEYOND = 2 ** 32;
  const ADDRESS_REFUSAL = /is larger than this build can address/;

  function expectAddressRefusal(action: () => void): string {
    let caught: unknown;
    try {
      action();
    } catch (error) {
      caught = error;
    }
    expect(caught, 'expected a refusal, got none').toBeDefined();
    expectArgumentRefusal(caught);
    const message = String((caught as Error).message);
    expect(message).toMatch(ADDRESS_REFUSAL);
    return message;
  }

  it('refuses a splitNote index past the address space, as an index', () => {
    const source = gappedSource();
    const before = extractNotes(source);
    expect(before).toHaveLength(3);
    // The control, first: a real index is accepted and does split.
    expect(splitNote({ ...source, notes: before, index: 1, frame: 18 })).toHaveLength(4);
    for (const bad of [BEYOND, BEYOND + 100, 2 ** 40]) {
      const message = expectAddressRefusal(() =>
        splitNote({ ...source, notes: before, index: bad, frame: 18 }),
      );
      expect(message).toContain('splitNote: index');
    }
    // And an index merely past the end of the set is still the set's own
    // refusal, not this one -- the two failures stay distinguishable.
    expectRangeRefusal(() => splitNote({ ...source, notes: before, index: 99, frame: 18 }));
    let pastEnd: unknown;
    try {
      splitNote({ ...source, notes: before, index: 99, frame: 18 });
    } catch (error) {
      pastEnd = error;
    }
    expect(String((pastEnd as Error).message)).not.toMatch(ADDRESS_REFUSAL);
  });

  it('refuses a mergeNotes pair that is entirely out of range', () => {
    // The case no single-argument test can reach: saturated, BEYOND + 1 and
    // BEYOND + 2 are one number, so the ordering the pair must satisfy holds
    // and the pair reaches the set as a single in-range-looking index.
    const source = gappedSource();
    const before = extractNotes(source);
    expect(before).toHaveLength(3);
    // The control: a real pair merges and the set shrinks.
    expect(mergeNotes({ ...source, notes: before, first: 0, last: 1 })).toHaveLength(2);

    const pair = expectAddressRefusal(() =>
      mergeNotes({ ...source, notes: before, first: BEYOND + 1, last: BEYOND + 2 }),
    );
    expect(pair).toContain('mergeNotes: first');
    const single = expectAddressRefusal(() =>
      mergeNotes({ ...source, notes: before, first: 0, last: BEYOND }),
    );
    expect(single).toContain('mergeNotes: last');
  });
});
