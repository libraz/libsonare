/**
 * The host-PCM sample bank and the sample engine it feeds.
 *
 * The bank is a handle class with no readable state beyond two counts, so most
 * of what it promises is only observable through a bounce: whether a zone
 * covers a note at all is a rendered non-silence, and a rejected argument is
 * proven by the counts staying put.
 */

import { describe, expect, it } from 'vitest';
import {
  ErrorCode,
  midiNoteOff,
  midiNoteOn,
  Project,
  RealtimeEngine,
  SampleBank,
  SYNTH_ENGINE_MODES,
  synthEnumTables,
} from '../src/index.js';

const SR = 48000;
const TOTAL_FRAMES = 24000;

/** Half a second of a 440 Hz sine, the sample every keymap below plays. */
function sampleSine(frames = 24000, freq = 440): Float32Array {
  return new Float32Array(frames).map((_, i) => 0.5 * Math.sin((2 * Math.PI * freq * i) / SR));
}

/** A MIDI-only project sounding @p note for the whole render. */
function buildNoteProject(note: number): Project {
  const project = new Project();
  project.setSampleRate(SR);
  const { trackId, clipId } = project.addMidiClip(0, 4);
  project.setTrackMidiDestination(trackId, 0);
  project.setMidiEvents(clipId, [
    midiNoteOn({ ppq: 0, group: 0, channel: 0, note, velocity: 100 }),
    midiNoteOff({ ppq: 2, group: 0, channel: 0, note, velocity: 0 }),
  ]);
  return project;
}

function peak(audio: Float32Array | Float32Array[]): number {
  if (Array.isArray(audio)) {
    return Math.max(0, ...audio.map(peak));
  }
  let highest = 0;
  for (const value of audio) {
    const magnitude = Math.abs(value);
    if (magnitude > highest) {
      highest = magnitude;
    }
  }
  return highest;
}

function withBank<T>(body: (bank: SampleBank) => T): T {
  const bank = new SampleBank();
  try {
    return body(bank);
  } finally {
    bank.destroy();
  }
}

/** Renders @p note through a sample patch reading @p bank's keymap set 0. */
function renderNote(bank: SampleBank | undefined, note: number): Float32Array[] {
  const project = buildNoteProject(note);
  try {
    return project.bounce({
      totalFrames: TOTAL_FRAMES,
      synthInstruments: [{ instrument: { engineMode: 'sample', sampleBank: bank } }],
    }).channels;
  } finally {
    project.destroy();
  }
}

describe('the sample engine joins the patch enum tables', () => {
  it('lists the sample engine, in step with the native oracle', () => {
    expect(SYNTH_ENGINE_MODES).toContain('sample');
    expect(synthEnumTables().engineModes).toEqual([...SYNTH_ENGINE_MODES]);
    // Pinned at its C ordinal, which a `toContain` would not notice moving.
    expect(SYNTH_ENGINE_MODES[17]).toBe('sample');
  });
});

describe('SampleBank', () => {
  it('reads the counts as getters', () => {
    for (const name of ['sampleCount', 'setCount']) {
      expect(typeof Object.getOwnPropertyDescriptor(SampleBank.prototype, name)?.get).toBe(
        'function',
      );
    }
  });

  it('counts samples and keymap sets as they are added', () => {
    withBank((bank) => {
      expect(bank.sampleCount).toBe(0);
      expect(bank.setCount).toBe(0);

      const index = bank.addSample(sampleSine(), { rootKey: 69, sourceRate: SR });
      expect(index).toBe(0);
      expect(bank.addSample(sampleSine(1024))).toBe(1);
      expect(bank.sampleCount).toBe(2);

      bank.addZone({ sampleIndex: 0 });
      expect(bank.setCount).toBe(1);
      // A set is created along with every set below it.
      bank.addZone({ setIndex: 3, sampleIndex: 1 });
      expect(bank.setCount).toBe(4);
    });
  });

  it('takes the loop mode by name and refuses the raw SoundFont number', () => {
    withBank((bank) => {
      const pcm = sampleSine(1024);
      for (const name of ['none', 'continuous', 'keyDown'] as const) {
        expect(bank.addSample(pcm, { loopMode: name, loopStart: 0, loopEnd: 512 })).toBeTypeOf(
          'number',
        );
      }
      for (const sf2Mode of [0, 1, 3]) {
        expect(() =>
          bank.addSample(pcm, { loopMode: sf2Mode as never, loopStart: 0, loopEnd: 512 }),
        ).toThrow(new TypeError('SampleBank.addSample: loopMode must be a name'));
      }
      expect(bank.sampleCount).toBe(3);
    });
  });

  it('rejects a sample that is not a Float32Array, adding nothing', () => {
    withBank((bank) => {
      // @ts-expect-error the frames argument is deliberately the wrong type.
      expect(() => bank.addSample([0, 1, 2])).toThrow(TypeError);
      expect(() => bank.addSample(new Float32Array(0))).toThrow();
      expect(bank.sampleCount).toBe(0);
    });
  });

  it('rejects a descriptor that is not an object', () => {
    withBank((bank) => {
      // @ts-expect-error the descriptor is deliberately the wrong type.
      expect(() => bank.addSample(sampleSine(64), 'rootKey=60')).toThrow(TypeError);
      expect(bank.sampleCount).toBe(0);
    });
  });

  it('refuses a rootKey above the MIDI domain and accepts its upper bound', () => {
    withBank((bank) => {
      expect(() => bank.addSample(sampleSine(64), { rootKey: 128 })).toThrow(
        new RangeError('SampleBank.addSample: rootKey must be an integer in [1, 127]'),
      );
      expect(bank.sampleCount).toBe(0);
      expect(bank.addSample(sampleSine(64), { rootKey: 127 })).toBe(0);
      expect(bank.sampleCount).toBe(1);
    });
  });

  it('omits defaulted MIDI bytes and refuses explicit zero', () => {
    const bank = new SampleBank();
    try {
      const samples = sampleSine(64);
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

  it('rejects a rootKey the narrowing cast would wrap', () => {
    withBank((bank) => {
      expect(() => bank.addSample(sampleSine(64), { rootKey: 256 })).toThrow(RangeError);
      expect(bank.sampleCount).toBe(0);
    });
  });

  it('rejects an unknown loop-mode name', () => {
    withBank((bank) => {
      // @ts-expect-error deliberately unknown loop mode name.
      expect(() => bank.addSample(sampleSine(64), { loopMode: 'ping-pong' })).toThrow(
        new RangeError(
          "SampleBank.addSample: Unknown sample loop mode name: 'ping-pong' (expected none, continuous or keyDown)",
        ),
      );
      expect(() => bank.addSample(sampleSine(64), { loopMode: true as never })).toThrow(TypeError);
      expect(bank.sampleCount).toBe(0);
    });
  });

  it('rejects a value it could not attribute later, adding nothing', () => {
    withBank((bank) => {
      for (const bad of [Number.NaN, Number.POSITIVE_INFINITY, Number.NEGATIVE_INFINITY]) {
        const poisoned = sampleSine(1024);
        poisoned[500] = bad;
        expect(() => bank.addSample(poisoned, { rootKey: 69, sourceRate: SR })).toThrow();
        expect(() => bank.addSample(sampleSine(1024), { sourceRate: bad })).toThrow();
        expect(() => bank.addSample(sampleSine(1024), { fineTuneCents: bad })).toThrow();
      }
      // Checking the count rather than the throw is what separates refusing
      // from appending and then reporting failure.
      expect(bank.sampleCount).toBe(0);

      // The bank still takes the clean sample, so the refusals are the values
      // being read and not the bank having been left unusable.
      expect(bank.addSample(sampleSine(1024), { rootKey: 69, sourceRate: SR })).toBe(0);
      expect(bank.sampleCount).toBe(1);
    });
  });

  it('a sample that survives the bank renders without a non-finite frame', () => {
    withBank((bank) => {
      bank.addSample(sampleSine(), { rootKey: 69, sourceRate: SR });
      bank.addZone({ sampleIndex: 0 });
      const audio = renderNote(bank, 69);
      expect(peak(audio)).toBeGreaterThan(0);
      expect(audio.every((plane) => plane.every((v) => Number.isFinite(v)))).toBe(true);
    });
  });

  it('refuses a zero or negative sourceRate, a zero gain and a missing sampleIndex by name', () => {
    withBank((bank) => {
      expect(() => bank.addSample(sampleSine(64), { sourceRate: 0 })).toThrow(/sourceRate/);
      expect(() => bank.addSample(sampleSine(64), { sourceRate: -44100 })).toThrow(/sourceRate/);
      expect(bank.sampleCount).toBe(0);
      expect(bank.addSample(sampleSine(64), { sourceRate: SR })).toBe(0);

      expect(() => bank.addZone({ sampleIndex: 0, gain: 0 })).toThrow(/zone\.gain must not be 0/);
      expect(() => bank.addZone({} as never)).toThrow(/zone\.sampleIndex/);
      expect(() => bank.addZone({ keyLo: 0 } as never)).toThrow(/zone\.sampleIndex/);
      expect(bank.setCount).toBe(0);
      bank.addZone({ sampleIndex: 0, gain: 0.5 });
      expect(bank.setCount).toBe(1);
    });
  });

  it('rejects a zone the bank cannot honour, adding nothing', () => {
    withBank((bank) => {
      // No sample yet, so index 0 does not exist.
      expect(() => bank.addZone({ sampleIndex: 0 })).toThrow();
      bank.addSample(sampleSine(64));

      expect(() => bank.addZone({ sampleIndex: 0, keyLo: 128 })).toThrow(
        new RangeError('SampleBank.addZone: zone.keyLo must be an integer in [0, 127]'),
      );
      expect(() => bank.addZone({ sampleIndex: 0, keyHi: 128 })).toThrow(
        new RangeError('SampleBank.addZone: zone.keyHi must be an integer in [1, 127]'),
      );
      expect(() => bank.addZone({ sampleIndex: 0, velLo: 128 })).toThrow(
        new RangeError('SampleBank.addZone: zone.velLo must be an integer in [1, 127]'),
      );
      expect(() => bank.addZone({ sampleIndex: 0, velHi: 128 })).toThrow(
        new RangeError('SampleBank.addZone: zone.velHi must be an integer in [1, 127]'),
      );
      expect(bank.setCount).toBe(0);

      expect(() => bank.addZone({ sampleIndex: 7 })).toThrow();
      expect(() => bank.addZone({ sampleIndex: 0, keyLo: 90, keyHi: 30 })).toThrow();
      expect(() => bank.addZone({ sampleIndex: 0, velLo: 100, velHi: 20 })).toThrow();
      expect(() => bank.addZone({ setIndex: 4096, sampleIndex: 0 })).toThrow();
      expect(bank.setCount).toBe(0);

      expect(() => bank.addZone({ sampleIndex: 0, keyLo: 127 })).not.toThrow();
      expect(() => bank.addZone({ sampleIndex: 0, keyHi: 127 })).not.toThrow();
      expect(() => bank.addZone({ sampleIndex: 0, velLo: 127 })).not.toThrow();
      expect(() => bank.addZone({ sampleIndex: 0, velHi: 127 })).not.toThrow();
      expect(bank.setCount).toBe(1);
    });
  });

  it('rejects a setIndex that is not a number', () => {
    withBank((bank) => {
      bank.addSample(sampleSine(64));
      // @ts-expect-error the set index is deliberately the wrong type.
      expect(() => bank.addZone({ setIndex: '0', sampleIndex: 0 })).toThrow(TypeError);
      expect(bank.setCount).toBe(0);
    });
  });

  it('releases the native bank once, and refuses to be used afterwards', () => {
    const bank = new SampleBank();
    bank.addSample(sampleSine(64));
    bank.destroy();
    expect(() => bank.destroy()).not.toThrow();
    expect(() => bank.destroy()).not.toThrow();
    expect(() => bank.sampleCount).toThrow(/destroyed/);
    expect(() => bank.addSample(sampleSine(64))).toThrow(/destroyed/);
  });

  it('frees its native bank through `using`', () => {
    let captured: SampleBank | undefined;
    {
      using bank = new SampleBank();
      captured = bank;
      expect(bank.addSample(sampleSine(64))).toBe(0);
    }
    expect(() => captured?.sampleCount).toThrow(/destroyed/);
  });
});

describe('bouncing a project through a sample patch', () => {
  it('renders host PCM to non-silence', () => {
    withBank((bank) => {
      bank.addSample(sampleSine(), { rootKey: 60, sourceRate: SR });
      bank.addZone({ sampleIndex: 0 });

      const audio = renderNote(bank, 60);
      expect(audio.map((plane) => plane.length)).toEqual([TOTAL_FRAMES, TOTAL_FRAMES]);
      expect(peak(audio)).toBeGreaterThan(0);
    });
  });

  it('covers the whole keyboard with an all-zero zone', () => {
    withBank((bank) => {
      bank.addSample(sampleSine(), { rootKey: 60, sourceRate: SR });
      // No bounds at all: the C ABI reads the empty rectangle as every key at
      // every velocity, which is what makes a single-zone keymap this short.
      bank.addZone({ sampleIndex: 0 });

      for (const note of [24, 60, 96]) {
        expect(peak(renderNote(bank, note)), `note ${note} should sound`).toBeGreaterThan(0);
      }
    });
  });

  it('honours a key range narrowed on its own, and sounds nowhere else', () => {
    withBank((bank) => {
      bank.addSample(sampleSine(), { rootKey: 60, sourceRate: SR });
      // Only the key axis is given; the velocity bounds default on their own
      // and still cover 1..127.
      bank.addZone({ sampleIndex: 0, keyLo: 48, keyHi: 72 });

      expect(peak(renderNote(bank, 60))).toBeGreaterThan(0);
      expect(peak(renderNote(bank, 96))).toBe(0);
    });
  });

  it('reads a single bound as an open range, on either axis', () => {
    withBank((bank) => {
      bank.addSample(sampleSine(), { rootKey: 60, sourceRate: SR });
      // keyLo alone is 48..127: the upper bound defaults rather than staying at
      // 0 and inverting the range.
      bank.addZone({ sampleIndex: 0, keyLo: 48 });

      expect(peak(renderNote(bank, 96))).toBeGreaterThan(0);
      expect(peak(renderNote(bank, 24))).toBe(0);
    });

    withBank((bank) => {
      bank.addSample(sampleSine(), { rootKey: 60, sourceRate: SR });
      // The mirror: velLo alone is 64..127 across the whole keyboard, and the
      // rendered note's velocity is 100.
      bank.addZone({ sampleIndex: 0, velLo: 64 });

      expect(peak(renderNote(bank, 96))).toBeGreaterThan(0);
    });
  });

  it('renders silence for a sample patch bound without a bank', () => {
    // The C ABI treats a missing bank as an empty keymap rather than an error,
    // so the failure mode is a quiet track, not a thrown bounce.
    expect(peak(renderNote(undefined, 60))).toBe(0);
  });

  it('rejects a sampleBank that is not a bank', () => {
    const project = buildNoteProject(60);
    try {
      expect(() =>
        project.bounce({
          totalFrames: 128,
          synthInstruments: // @ts-expect-error the bank is deliberately the wrong type.
            [{ instrument: { engineMode: 'sample', sampleBank: { addSample: () => 0 } } }],
        }),
      ).toThrow(TypeError);
    } finally {
      project.destroy();
    }
  });

  it('rejects a destroyed sampleBank instead of reading freed memory', () => {
    const bank = new SampleBank();
    bank.addSample(sampleSine(64));
    bank.addZone({ sampleIndex: 0 });
    bank.destroy();
    expect(() => renderNote(bank, 60)).toThrow(
      expect.objectContaining({ code: ErrorCode.InvalidState }),
    );
  });

  it('binds the same bank to a realtime destination', () => {
    const bank = new SampleBank();
    bank.addSample(sampleSine(), { rootKey: 60, sourceRate: SR });
    bank.addZone({ sampleIndex: 0 });
    const engine = new RealtimeEngine({ sampleRate: 48000 });
    try {
      engine.prepare({
        sampleRate: SR,
        maxBlockSize: 128,
        commandCapacity: 16,
        telemetryCapacity: 16,
      });
      engine.setSynthInstrument(7, { engineMode: 'sample', sampleBank: bank });
      // The engine took a share of the bank, so the caller's handle can go now
      // and the voice still has its pool.
      bank.destroy();
      engine.pushMidiNoteOn(7, 0, 0, 60, 100);
      const out = engine.process([new Float32Array(128), new Float32Array(128)]);
      expect(Math.max(...out.map(peak))).toBeGreaterThan(0);
    } finally {
      engine.destroy();
    }
  });

  it('takes the patch sample fields', () => {
    withBank((bank) => {
      bank.addSample(sampleSine(), { rootKey: 60, sourceRate: SR });
      bank.addZone({ sampleIndex: 0 });
      const project = buildNoteProject(60);
      try {
        const plain = project.bounce({
          totalFrames: TOTAL_FRAMES,
          synthInstruments: [{ instrument: { engineMode: 'sample', sampleBank: bank } }],
        }).channels;
        const quiet = project.bounce({
          totalFrames: TOTAL_FRAMES,
          synthInstruments: [
            { instrument: { engineMode: 'sample', sampleBank: bank, sampleLevel: 0.1 } },
          ],
        }).channels;
        expect(peak(plain)).toBeGreaterThan(0);
        expect(peak(quiet)).toBeLessThan(peak(plain));

        // A keymap set the bank does not have is silent, not an error.
        const missingSet = project.bounce({
          totalFrames: TOTAL_FRAMES,
          synthInstruments: [
            { instrument: { engineMode: 'sample', sampleBank: bank, sampleSet: 5 } },
          ],
        }).channels;
        expect(peak(missingSet)).toBe(0);

        // The three enum spellings resolve; a bad one is rejected by name.
        for (const sampleLoop of ['default', 'none', 'continuous', 'keyDown'] as const) {
          const audio = project.bounce({
            totalFrames: TOTAL_FRAMES,
            synthInstruments: [
              {
                instrument: {
                  engineMode: 'sample',
                  sampleBank: bank,
                  sampleLoop,
                  sampleKeyTrack: 'off',
                },
              },
            ],
          }).channels;
          expect(peak(audio)).toBeGreaterThan(0);
        }
        expect(() =>
          project.bounce({
            totalFrames: 128,
            synthInstruments: // @ts-expect-error deliberately unknown loop mode name.
              [{ instrument: { engineMode: 'sample', sampleBank: bank, sampleLoop: 'ping-pong' } }],
          }),
        ).toThrow(/synthInstruments\[0\]\.instrument\.sampleLoop must be one of /);
      } finally {
        project.destroy();
      }
    });
  });
});
