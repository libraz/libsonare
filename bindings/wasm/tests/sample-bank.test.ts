/**
 * Sample-bank WASM binding: handle lifetime, the argument rejections, the
 * zero-init conventions the C ABI promises, and a bounce that renders
 * host-supplied PCM through a sample patch.
 */

import { beforeAll, describe, expect, it } from 'vitest';
import type { ProjectBounceOptions, SampleZoneDesc, SynthPatch } from '../dist/index.js';
import {
  ErrorCode,
  init,
  midiNoteOff,
  midiNoteOn,
  Project,
  RealtimeEngine,
  SampleBank,
  SYNTH_ENGINE_MODES,
  synthEnumTables,
} from '../dist/index.js';
import { expectRefusalOf } from './_helpers';

const SAMPLE_RATE = 48000;

/** Bounce one instrument at its destination and interleave the planar result for sample-wise checks. */
function bounceSynth(
  project: Project,
  config: SynthPatch,
  options?: ProjectBounceOptions,
): Float32Array {
  const { destinationId, ...instrument } = config as { destinationId?: number };
  const { channels } = project.bounce({
    ...options,
    synthInstruments: [{ destinationId, instrument }] as never,
  });
  const out = new Float32Array(channels.length * (channels[0]?.length ?? 0));
  channels.forEach((channel, c) => {
    for (let i = 0; i < channel.length; i++) {
      out[i * channels.length + c] = channel[i];
    }
  });
  return out;
}

function peak(audio: Float32Array): number {
  let p = 0;
  for (let i = 0; i < audio.length; i++) {
    const a = Math.abs(audio[i]);
    if (a > p) {
      p = a;
    }
  }
  return p;
}

/** A pitched tone with content across the band, so a render is measurably not silence. */
function tone(hz: number, seconds: number): Float32Array {
  const n = Math.floor(seconds * SAMPLE_RATE);
  const out = new Float32Array(n);
  for (let i = 0; i < n; i++) {
    const t = i / SAMPLE_RATE;
    let v = 0;
    for (let h = 1; h <= 24; h++) {
      const f = hz * h;
      if (f > 0.45 * SAMPLE_RATE) {
        break;
      }
      v += Math.sin(2 * Math.PI * f * t) / h;
    }
    out[i] = v * 0.5;
  }
  return out;
}

/** Asserts that @p action throws a RangeError: an argument the binding refused itself. */
function expectRangeRefusal(action: () => void): void {
  expectRefusalOf(action);
}

/**
 * Asserts that @p action is refused by the core's zone check rather than the
 * binding's field readers: both are a RangeError, and only the core's refusal
 * carries the add-zone context from the C-ABI call.
 */
function expectCoreRefusal(action: () => void): Error {
  const error = expectRefusalOf(action);
  expect(error.message).toMatch(/^SampleBank\.addZone: /);
  return error;
}

/** Asserts that @p action throws a TypeError: a wrong-typed argument. */
function expectTypeRefusal(action: () => void): void {
  expectRefusalOf(action, TypeError);
}

describe('Sonare WASM sample bank', () => {
  it('omits defaulted MIDI bytes and refuses explicit zero', () => {
    const bank = new SampleBank();
    try {
      const samples = tone(261.6256, 0.2);
      const invalid = [0, 128, 1.5, 1e100];
      for (const rootKey of invalid) {
        expect(() => bank.addSample(samples, { rootKey })).toThrow(
          new RangeError('SampleBank.addSample: rootKey must be an integer in [1, 127]'),
        );
      }
      expect(bank.sampleCount).toBe(0);
      const sampleIndex = bank.addSample(samples);
      for (const field of ['keyHi', 'velLo', 'velHi'] as const) {
        for (const value of invalid) {
          expect(() => bank.addZone({ sampleIndex, [field]: value })).toThrow(
            new RangeError(`SampleBank.addZone: zone.${field} must be an integer in [1, 127]`),
          );
        }
      }
      expect(bank.setCount).toBe(0);
      bank.addZone({ sampleIndex, keyLo: 0 });
      expect(bank.setCount).toBe(1);
    } finally {
      bank.destroy();
    }
  });

  it('refuses a zero or negative sourceRate, a zero gain and a missing sampleIndex by name', () => {
    const bank = new SampleBank();
    try {
      const samples = tone(261.6256, 0.2);
      expect(() => bank.addSample(samples, { sourceRate: 0 })).toThrow(/sourceRate/);
      expect(() => bank.addSample(samples, { sourceRate: -44100 })).toThrow(/sourceRate/);
      expect(bank.sampleCount).toBe(0);
      expect(bank.addSample(samples, { sourceRate: 44100 })).toBe(0);

      expect(() => bank.addZone({ sampleIndex: 0, gain: 0 })).toThrow(/zone\.gain must not be 0/);
      expect(() => bank.addZone({} as never)).toThrow(/zone\.sampleIndex/);
      expect(bank.setCount).toBe(0);
      bank.addZone({ sampleIndex: 0, gain: 0.5 });
      expect(bank.setCount).toBe(1);
    } finally {
      bank.destroy();
    }
  });

  it('reads the counts as getters', () => {
    for (const name of ['sampleCount', 'setCount']) {
      expect(typeof Object.getOwnPropertyDescriptor(SampleBank.prototype, name)?.get).toBe(
        'function',
      );
    }
  });

  beforeAll(async () => {
    await init();
  });

  /** A one-track project with a single sounding note on destination 0. */
  function oneNoteProject(note: number): Project {
    const project = new Project();
    project.setSampleRate(SAMPLE_RATE);
    const { trackId, clipId } = project.addMidiClip(0, 4);
    project.setTrackMidiDestination(trackId, 0);
    project.setMidiEvents(clipId, [
      midiNoteOn({ ppq: 0, group: 0, channel: 0, note, velocity: 100 }),
      midiNoteOff({ ppq: 2, group: 0, channel: 0, note, velocity: 0 }),
    ]);
    return project;
  }

  it('counts what it holds and rejects what it cannot', () => {
    const bank = new SampleBank();
    try {
      const pcm = tone(261.6256, 0.2);

      expectRangeRefusal(() => bank.addSample(new Float32Array(0)));
      expect(bank.sampleCount).toBe(0);
      expect(bank.setCount).toBe(0);

      expect(bank.addSample(pcm)).toBe(0);
      expect(bank.sampleCount).toBe(1);

      // Descriptor fields are range- and type-checked before they are narrowed:
      // a bare cast would wrap 200 into a valid-looking MIDI key.
      expect(expectRefusalOf(() => bank.addSample(pcm, { rootKey: 200 })).message).toMatch(
        /rootKey must be an integer in \[1, 127\]/,
      );
      expectRangeRefusal(() => bank.addSample(pcm, { rootKey: 60.5 }));
      expectRangeRefusal(() => bank.addSample(pcm, { rootKey: -1 }));
      expectTypeRefusal(() => bank.addSample(pcm, { fineTuneCents: 'flat' as unknown as number }));
      expectRangeRefusal(() => bank.addSample(pcm, { sourceRate: Number.NaN }));
      // loopMode is one of the SoundFont sampleModes names — not the patch's
      // SonareSampleLoopMode, which has a 'default' the recording cannot have —
      // and a number is refused, including the raw sampleModes value.
      expectRangeRefusal(() => bank.addSample(pcm, { loopMode: 'sometimes' as never }));
      expectRangeRefusal(() => bank.addSample(pcm, { loopMode: 'default' as never }));
      expectTypeRefusal(() => bank.addSample(pcm, { loopMode: 3 as never }));
      expect(bank.addSample(pcm, { loopMode: 'continuous' })).toBe(1);
      expect(bank.addSample(pcm, { loopMode: 'keyDown' })).toBe(2);
      expect(bank.sampleCount).toBe(3);

      expectCoreRefusal(() => bank.addZone({ sampleIndex: 9 }));
      expectCoreRefusal(() => bank.addZone({ setIndex: 4096, sampleIndex: 0 }));
      // Genuinely inverted, both edges given: a rejection the per-bound
      // defaults cannot explain away.
      expectCoreRefusal(() => bank.addZone({ sampleIndex: 0, keyLo: 80, keyHi: 20 }));
      expectCoreRefusal(() => bank.addZone({ sampleIndex: 0, velLo: 100, velHi: 10 }));
      expectRangeRefusal(() => bank.addZone({ sampleIndex: 0, setIndex: -1 }));
      expect(expectCoreRefusal(() => bank.addZone({ sampleIndex: 0, keyLo: 200 })).message).toMatch(
        /keyLo must be an integer in \[0, 127\]/,
      );
      expect(bank.setCount).toBe(0);

      bank.addZone({ sampleIndex: 0 });
      expect(bank.setCount).toBe(1);

      // A set index creates the sets below it, so the count follows the highest.
      bank.addZone({ setIndex: 3, sampleIndex: 0 });
      expect(bank.setCount).toBe(4);
    } finally {
      bank.destroy();
    }
  });

  it('lets the core refuse MIDI key bounds after preserving their byte representation', () => {
    const bank = new SampleBank();
    try {
      const index = bank.addSample(tone(261.6256, 0.2), { rootKey: 127 });
      expect(index).toBe(0);
      expect(() => bank.addSample(tone(261.6256, 0.2), { rootKey: 128 })).toThrow(
        expect.objectContaining({
          message: expect.stringMatching(/rootKey must be an integer in \[1, 127\]/),
        }),
      );
      for (const [field, value] of [
        ['keyLo', 128],
        ['keyHi', 128],
        ['velLo', 128],
        ['velHi', 128],
      ] as const) {
        const error = expectCoreRefusal(() => bank.addZone({ sampleIndex: index, [field]: value }));
        expect(error.message).toContain(
          `${field} must be an integer in [${field === 'keyLo' ? 0 : 1}, 127]`,
        );
      }
      expect(() =>
        bank.addZone({ sampleIndex: index, keyLo: 0, keyHi: 127, velHi: 127 }),
      ).not.toThrow();
    } finally {
      bank.destroy();
    }
  });

  it('defaults each zone bound on its own, so narrowing one axis keeps the other whole', () => {
    // A bound the caller left out must not collapse the axis beside it: an
    // omitted upper edge is 127, an omitted velLo is 1, and an omitted keyLo is
    // the lowest key. Note 72 at velocity 100 sits inside every sounding
    // rectangle below and outside both silent ones.
    const cases: ReadonlyArray<[string, Omit<SampleZoneDesc, 'sampleIndex'>, boolean]> = [
      ['no bounds at all', {}, true],
      ['only the key range', { keyLo: 48, keyHi: 96 }, true],
      ['only a lower key bound', { keyLo: 48 }, true],
      ['only the velocity range', { velLo: 64, velHi: 127 }, true],
      ['only a lower velocity bound', { velLo: 64 }, true],
      // The two silent rows are the control: without them every row above would
      // pass just as well on a binding that ignored the rectangle altogether.
      ['a key range the note sits below', { keyLo: 90 }, false],
      ['a velocity range the note sits below', { velLo: 110 }, false],
    ];
    for (const [label, bounds, sounds] of cases) {
      const bank = new SampleBank();
      const project = oneNoteProject(72);
      try {
        const index = bank.addSample(tone(261.6256, 0.2));
        bank.addZone({ ...bounds, sampleIndex: index });

        const audio = bounceSynth(
          project,
          { engineMode: 'sample', sampleBank: bank },
          { totalFrames: 12000 },
        );
        expect(peak(audio) > 0, label).toBe(sounds);
      } finally {
        project.destroy();
        bank.destroy();
      }
    }
  });

  it('renders host PCM through a sample patch, deterministically', () => {
    const bank = new SampleBank();
    const project = oneNoteProject(60);
    try {
      const pcm = tone(261.6256, 0.25);
      const index = bank.addSample(pcm, {
        rootKey: 60,
        fineTuneCents: 5,
        sourceRate: 44100,
        loopStart: 1000,
        loopEnd: pcm.length - 1,
        loopMode: 'continuous',
      });
      bank.addZone({
        setIndex: 1,
        sampleIndex: index,
        keyLo: 0,
        keyHi: 127,
        velLo: 1,
        velHi: 127,
        tuneCents: -3,
        gain: 0.8,
        panUnits: 120,
      });

      const patch: SynthPatch = {
        engineMode: 'sample',
        sampleSet: 1,
        sampleLevel: 0.75,
        sampleLoop: 'continuous',
        sampleStartOffset: 0.1,
        sampleKeyTrack: 'on',
        sampleBank: bank,
      };
      const first = bounceSynth(project, patch, { totalFrames: SAMPLE_RATE });
      const second = bounceSynth(project, patch, { totalFrames: SAMPLE_RATE });
      expect(peak(first)).toBeGreaterThan(0);
      expect(Array.from(second)).toEqual(Array.from(first));
    } finally {
      project.destroy();
      bank.destroy();
    }
  });

  it('renders silence, not an error, for a sample patch with no bank', () => {
    const project = oneNoteProject(60);
    try {
      const audio = bounceSynth(project, { engineMode: 'sample' }, { totalFrames: 24000 });
      expect(peak(audio)).toBe(0);
    } finally {
      project.destroy();
    }
  });

  it('refuses a released bank and anything that is not a SampleBank', () => {
    const project = oneNoteProject(60);
    const released = new SampleBank();
    try {
      released.addSample(tone(261.6256, 0.1));
      released.destroy();

      // The id outlives the handle, so a released bank has to be refused
      // rather than left to a pointer that still looks plausible.
      expect(() =>
        bounceSynth(project, { engineMode: 'sample', sampleBank: released }, { totalFrames: 4800 }),
      ).toThrow(/SampleBank has been destroyed$/);
      expect(() =>
        bounceSynth(
          project,
          { engineMode: 'sample', sampleBank: {} as unknown as SampleBank },
          { totalFrames: 4800 },
        ),
      ).toThrow(TypeError);
    } finally {
      project.destroy();
    }
  });

  it('tells a released bank id from one never issued at the native layer', () => {
    // The facade swaps the handle for its id, so only the native layer ever sees
    // a bare id; a released one is the bank's state, an unissued one the argument.
    const engine = new RealtimeEngine({ sampleRate: SAMPLE_RATE, maxBlockSize: 128 });
    const bank = new SampleBank();
    try {
      const releasedId = bank.nativeId;
      bank.destroy();
      const native = (
        engine as unknown as {
          native: { setSynthInstrument(destination: number, patch: object): void };
        }
      ).native;
      expect(() =>
        native.setSynthInstrument(7, { engineMode: 'sample', sampleBankId: releasedId }),
      ).toThrow(expect.objectContaining({ code: ErrorCode.InvalidState }));
      expect(() =>
        native.setSynthInstrument(7, { engineMode: 'sample', sampleBankId: 0x7fffffff }),
      ).toThrow(RangeError);
    } finally {
      engine.destroy();
    }
  });

  it('binds the same bank on the realtime engine', () => {
    // The realtime path resolves `sampleBank` through the same normalizer as
    // the bounce, so a patch that sounds offline sounds live. The synth takes a
    // share of the bank, which is why releasing the handle first still renders.
    const engine = new RealtimeEngine({ sampleRate: SAMPLE_RATE, maxBlockSize: 128 });
    const bank = new SampleBank();
    try {
      const index = bank.addSample(tone(261.6256, 0.2));
      bank.addZone({ sampleIndex: index });
      engine.setSynthInstrument(7, { engineMode: 'sample', sampleBank: bank });
      bank.destroy();

      engine.pushMidiNoteOn(7, 0, 0, 60, 100);
      let p = 0;
      for (let block = 0; block < 8; block++) {
        for (const channel of engine.process([new Float32Array(128), new Float32Array(128)])) {
          for (const sample of channel) {
            p = Math.max(p, Math.abs(sample));
          }
        }
      }
      expect(p).toBeGreaterThan(0);

      expect(() =>
        engine.setSynthInstrument(7, {
          engineMode: 'sample',
          sampleBank: {} as unknown as SampleBank,
        }),
      ).toThrow(TypeError);
    } finally {
      engine.destroy();
    }
  });

  it('lists the sample engine among the engine modes', () => {
    expect(SYNTH_ENGINE_MODES).toContain('sample');
    expect(SYNTH_ENGINE_MODES[17]).toBe('sample');
    expect(synthEnumTables().engineModes).toEqual([...SYNTH_ENGINE_MODES]);
  });
});
