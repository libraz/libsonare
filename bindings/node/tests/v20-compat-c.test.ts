/**
 * Behaviours of the released 2.0.0 C library that a Node caller still observes: a sample bank that
 * keeps growing after it is bound, zones whose velocity ranges overlap, a negative source rate,
 * documents that load with warnings, a scene whose routing closes a cycle, and the one-shot
 * effects and features that took inputs a later revision refused.
 */

import { mkdtempSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { describe, expect, it } from 'vitest';
import {
  Audio,
  analyzePolyphonic,
  capabilities,
  createVocalEditSession,
  ErrorCode,
  encodeAudio,
  isSonareError,
  Mixer,
  masteringInsertParamInfo,
  Project,
  phaseVocoder,
  polyFeatures,
  RealtimeEngine,
  readAudioTags,
  restoreVocalEditSession,
  SampleBank,
  segmentPathEnhance,
} from '../src/index.js';
import { expectRefusal } from './_helpers.js';

const RATE = 48000;
const BLOCK = 128;
const DESTINATION = 7;

function tone(amplitude: number, frames = 4800, freq = 440): Float32Array {
  const out = new Float32Array(frames);
  for (let i = 0; i < frames; i++) {
    out[i] = amplitude * Math.sin((2 * Math.PI * freq * i) / RATE);
  }
  return out;
}

function peak(planes: Float32Array[]): number {
  let max = 0;
  for (const plane of planes) {
    for (const value of plane) {
      max = Math.max(max, Math.abs(value));
    }
  }
  return max;
}

function engineWith(bank: SampleBank): RealtimeEngine {
  const engine = new RealtimeEngine({ sampleRate: RATE });
  engine.prepare({
    sampleRate: RATE,
    maxBlockSize: BLOCK,
    commandCapacity: 16,
    telemetryCapacity: 16,
  });
  engine.setSynthInstrument(DESTINATION, { engineMode: 'sample', sampleBank: bank });
  return engine;
}

function play(engine: RealtimeEngine, key: number, velocity = 100, blocks = 6): Float32Array[] {
  engine.pushMidiNoteOn(DESTINATION, 0, 0, key, velocity);
  const rendered: Float32Array[] = [[], []].map(() => new Float32Array(blocks * BLOCK));
  for (let b = 0; b < blocks; b++) {
    const out = engine.process([new Float32Array(BLOCK), new Float32Array(BLOCK)]);
    out.forEach((plane, c) => {
      rendered[c].set(plane, b * BLOCK);
    });
  }
  engine.pushMidiNoteOff(DESTINATION, 0, 0, key, 0);
  for (let b = 0; b < blocks; b++) {
    engine.process([new Float32Array(BLOCK), new Float32Array(BLOCK)]);
  }
  return rendered;
}

describe('sample bank', () => {
  it('sounds a sample added after binding from the next block', () => {
    const bank = new SampleBank();
    bank.addSample(tone(0.5), { rootKey: 60 });
    bank.addZone({ sampleIndex: 0, keyLo: 60, keyHi: 60 });
    const engine = engineWith(bank);
    try {
      // Key 72 is not in the bank the engine was bound with.
      expect(peak(play(engine, 72))).toBeLessThan(1e-6);
      const index = bank.addSample(tone(0.5), { rootKey: 72 });
      bank.addZone({ sampleIndex: index, keyLo: 72, keyHi: 72 });
      expect(peak(play(engine, 72))).toBeGreaterThan(0.01);
      // The engine's share outlives the caller's handle.
      bank.destroy();
      expect(peak(play(engine, 72))).toBeGreaterThan(0.01);
    } finally {
      engine.destroy();
    }
  });

  it('crossfades zones with nested velocity ranges', () => {
    const peakWith = (zones: Array<[number, { velLo?: number; velHi?: number }]>) => {
      const bank = new SampleBank();
      const engine = (() => {
        for (const [amplitude, bounds] of zones) {
          const index = bank.addSample(tone(amplitude), { rootKey: 60 });
          bank.addZone({ sampleIndex: index, ...bounds });
        }
        return engineWith(bank);
      })();
      try {
        return peak(play(engine, 60, 70));
      } finally {
        engine.destroy();
        bank.destroy();
      }
    };
    const quiet = peakWith([[0.2, {}]]);
    const loud = peakWith([[0.6, {}]]);
    const both = peakWith([
      [0.2, {}],
      [0.6, { velLo: 40, velHi: 100 }],
    ]);
    // At velocity 70 the nested zone weighs half, so the output is the mean of the two.
    expect(loud).toBeCloseTo(3 * quiet, 1);
    expect(Math.abs(both - (quiet + loud) / 2)).toBeLessThan(0.05 * ((quiet + loud) / 2));
  });

  it('reads a negative sourceRate as the render rate', () => {
    const render = (sourceRate?: number) => {
      const bank = new SampleBank();
      try {
        const index = bank.addSample(tone(0.5), { rootKey: 60, sourceRate });
        expect(index).toBe(0);
        bank.addZone({ sampleIndex: index });
        const engine = engineWith(bank);
        try {
          return play(engine, 60);
        } finally {
          engine.destroy();
        }
      } finally {
        bank.destroy();
      }
    };
    const reference = render(undefined);
    expect(peak(reference)).toBeGreaterThan(0.01);
    const negative = render(-22050);
    expect(negative.map((plane) => Array.from(plane))).toEqual(
      reference.map((plane) => Array.from(plane)),
    );
  });
});

const cyclicScene = {
  version: 2,
  strips: [{ id: 'a' }, { id: 'b' }],
  connections: [
    { source: 'a', destination: 'b' },
    { source: 'b', destination: 'a' },
  ],
};

describe('documents', () => {
  it('loads a scene whose routing closes a cycle and reads it back', () => {
    const project = new Project();
    try {
      project.setMixerScene(cyclicScene as never);
      const scene = project.mixerScene() as unknown as {
        connections: Array<{ source: string; destination: string }>;
      };
      expect(scene.connections.map((c) => `${c.source}>${c.destination}`).sort()).toEqual([
        'a>b',
        'b>a',
      ]);
    } finally {
      project.destroy();
    }
  });

  it('fails to compile a mixer built from a cyclic scene as an invalid state', () => {
    expectRefusal(
      () => Mixer.fromJson(JSON.stringify(cyclicScene), { sampleRate: RATE }),
      ErrorCode.InvalidState,
    );
  });

  it.each(['mono', '5.1', '7.1'])('keeps a %s strip source layout', (layout) => {
    const project = new Project();
    try {
      project.setMixerScene({
        version: 2,
        strips: [{ id: 'a', sourceLayout: layout }],
      } as never);
      const scene = project.mixerScene() as unknown as {
        strips: Array<{ sourceLayout?: string }>;
      };
      expect(scene.strips[0].sourceLayout).toBe(layout);
    } finally {
      project.destroy();
    }
  });

  it('loads a position beyond 1e12 ppq with a warning', () => {
    const result = Project.fromJsonWithDiagnostics(
      '{"version":7,"sources":[{"id":1,"kind":"audio"}],"tracks":[{"id":1}],' +
        '"clips":[{"id":1,"trackId":1,"sourceId":1,"startPpq":2e12,"lengthPpq":3e12}]}',
    );
    try {
      expect(result.diagnostics).toContain('ppq_beyond_public_range');
      const clips = result.project.clips();
      expect(clips).toHaveLength(1);
      expect(clips[0].startPpq).toBe(2e12);
      expect(clips[0].lengthPpq).toBe(3e12);
    } finally {
      result.project.destroy();
    }
  });

  it('clamps a MIDI event word outside the uint32 range with a warning', () => {
    const word0 = 0x20903c64;
    const result = Project.fromJsonWithDiagnostics(
      '{"version":7,"sources":[{"id":1,"kind":"midi","name":""}],' +
        '"tracks":[{"id":1,"kind":"midi"}],' +
        '"clips":[{"id":3,"trackId":1,"sourceId":1,"lengthPpq":1}],' +
        `"midiContent":{"3":[{"ppq":0.0,"word0":${word0}.0,"word1":5000000000.0}]}}`,
    );
    try {
      expect(result.diagnostics).toContain('midi_word_out_of_range');
    } finally {
      result.project.destroy();
    }
  });

  it('loads a synth patch the bounce would refuse, with a warning', () => {
    const result = Project.fromJsonWithDiagnostics(
      '{"version":7,"instruments":[{"destinationId":3,"kind":"synth","synth":' +
        '{"preset":"nope","fields":{},"engineParams":{},"modRoutings":[],' +
        '"useGmPrograms":false}}]}',
    );
    try {
      expect(result.diagnostics).toContain('invalid_synth_patch: instruments[0].synth');
    } finally {
      result.project.destroy();
    }
  });

  it('stores a clip whose source kind its track does not hold', () => {
    const project = new Project();
    try {
      const trackId = project.addTrack({ kind: 'audio' });
      const clipId = project.addClip({ trackId, isMidi: true, startPpq: 0, lengthPpq: 1 });
      expect(clipId).not.toBe(0);
      expect(project.clips().map((c) => c.id)).toEqual([clipId]);
      project.removeClip(clipId);
      expect(project.clips()).toEqual([]);
    } finally {
      project.destroy();
    }
  });
});

describe('insert settings with two spellings', () => {
  const plateScene = {
    version: 2,
    strips: [
      {
        id: 's',
        inserts: [{ processor: 'effects.reverb.plate', params: { decaySec: 2, decay: 0.5 } }],
      },
    ],
  };

  it('reads the preferred spelling and warns on a mixer', () => {
    const mixer = Mixer.fromJson(JSON.stringify(plateScene), { sampleRate: RATE });
    try {
      expect(mixer.sceneWarnings()).toEqual([
        'strips[0].inserts[0].params.decay is ignored because ' +
          'strips[0].inserts[0].params.decaySec is given',
      ]);
    } finally {
      mixer.destroy();
    }
  });

  it('reports insert_param_ignored when a project document carrying it loads', () => {
    const source = new Project();
    let document: string;
    try {
      source.setMixerScene(plateScene as never);
      document = source.toJson();
    } finally {
      source.destroy();
    }
    const result = Project.fromJsonWithDiagnostics(document);
    try {
      expect(result.diagnostics).toBe(
        'insert_param_ignored: scene.strips[0].inserts[0].params.decay is ignored because ' +
          'scene.strips[0].inserts[0].params.decaySec is given',
      );
    } finally {
      result.project.destroy();
    }
  });

  it('lists wpeEnabled on the realtime dereverb insert', () => {
    const names = masteringInsertParamInfo({ insert: 'repair.dereverbClassical' }).map(
      (info) => info.name,
    );
    expect(names).toContain('wpeEnabled');
  });
});

describe('one-shot effects and features', () => {
  it('sizes the phase vocoder output from the float quotient', () => {
    // 1001 / 0.7f is 1430.00002 exactly; the float division rounds it to 1430.
    const samples = new Float32Array(1001);
    for (let i = 0; i < samples.length; i++) {
      samples[i] = 0.2 * Math.sin((2 * Math.PI * 440 * i) / 22050);
    }
    const out = phaseVocoder({
      samples,
      sampleRate: 22050,
      speedRatio: 0.7,
      nFft: 256,
      hopLength: 64,
    });
    expect(out.length).toBe(1430);
  });

  it('takes a path-enhance window longer than the matrix', () => {
    const n = 4;
    const data = new Float32Array(n * n);
    for (let i = 0; i < n; i++) {
      data[i * n + i] = 1;
    }
    const out = segmentPathEnhance({
      recurrence: { data, rows: n, cols: n },
      win: 100,
      maxRatio: 2,
      nFilters: 3,
    });
    expect([out.rows, out.cols]).toEqual([n, n]);
    expect(Array.from(out.data).every(Number.isFinite)).toBe(true);
  });

  it('fits a poly_features order beyond the bin count', () => {
    const samples = new Float32Array(22050);
    for (let i = 0; i < samples.length; i++) {
      samples[i] = 0.5 * Math.sin((2 * Math.PI * 440 * i) / 22050);
    }
    const out = polyFeatures({ samples, sampleRate: 22050, nFft: 16, hopLength: 8, order: 12 });
    expect(out.rows).toBe(13);
    expect(out.cols).toBeGreaterThan(0);
    expect(Array.from(out.data).every(Number.isFinite)).toBe(true);
  });

  it.skipIf(capabilities().features.ffmpeg)(
    'reads the channel count of a format without a decoder as an invalid format',
    () => {
      const dir = mkdtempSync(join(tmpdir(), 'sonare-v20-'));
      try {
        const path = join(dir, 'no_decoder.flac');
        writeFileSync(path, new Uint8Array([0x66, 0x4c, 0x61, 0x43, ...new Array(12).fill(0)]));
        expectRefusal(() => Audio.fileNumChannels(path), ErrorCode.InvalidFormat);
      } finally {
        rmSync(dir, { recursive: true, force: true });
      }
    },
  );

  it('reads an empty tag buffer as an invalid format', () => {
    expectRefusal(() => readAudioTags(new Uint8Array(0)), ErrorCode.InvalidFormat);
  });

  it.each(['opus', 'm4a'] as const)(
    'takes %s at three, four, five and seven channels to the encoder',
    (format) => {
      for (const count of [3, 4, 5, 7]) {
        const channels = Array.from({ length: count }, () => new Float32Array(4800).fill(0.1));
        try {
          expect(encodeAudio({ channels, sampleRate: 48000, format }).length).toBeGreaterThan(0);
        } catch (error) {
          if (isSonareError(error) && error.code === ErrorCode.NotSupported) {
            return;
          }
          // v2.0.0 hands these counts to the encoder; an Opus encoder that cannot map one fails there.
          if (format === 'opus' && isSonareError(error) && error.code === ErrorCode.EncodeFailed) {
            continue;
          }
          throw error;
        }
      }
    },
  );
});

describe('polyphony, vocal state and engine clips', () => {
  it('stores a note edit render would refuse, and render refuses it', () => {
    const rate = 44100;
    const samples = new Float32Array(rate / 2);
    for (let h = 1; h <= 10; h++) {
      for (let i = 0; i < samples.length; i++) {
        samples[i] += (0.25 / h) * Math.sin((2 * Math.PI * 329.6276 * h * i) / rate);
      }
    }
    const analysis = analyzePolyphonic({ samples, sampleRate: rate });
    try {
      expect(analysis.noteCount).toBeGreaterThan(0);
      analysis.setNoteEdit(0, { gainDb: 1000 });
      expect(analysis.notes()[0].edit.gainDb).toBe(1000);
      expect(() => analysis.render()).toThrow(RangeError);
    } finally {
      analysis.destroy();
    }
  });

  it('reports an invalid state when a vocal state meets other audio', () => {
    const rate = 16000;
    const source = new Float32Array(4096);
    for (let i = 0; i < source.length; i++) {
      source[i] = 0.25 * Math.sin((2 * Math.PI * 440 * i) / rate);
    }
    const frames = Math.ceil(source.length / 128) + 1;
    const session = createVocalEditSession({
      samples: source,
      sampleRate: rate,
      frameLengthSamples: 256,
      hopLengthSamples: 128,
      analysis: {
        frameOriginSample: 0,
        samplesPerFrame: 128,
        frameLengthSamples: 256,
        f0Hz: new Float32Array(frames).fill(440),
        voiced: new Uint8Array(frames).fill(1),
        algorithmId: 'host',
        algorithmVersion: 1,
      },
    });
    let state: Uint8Array;
    try {
      state = session.exportState();
    } finally {
      session.destroy();
    }
    const other = Float32Array.from(source);
    other[0] += 0.5;
    expectRefusal(
      () => restoreVocalEditSession({ samples: other, sampleRate: rate, state }),
      ErrorCode.InvalidState,
    );
  });

  it('accepts every explicit MIDI clip word count and zero', () => {
    const engine = new RealtimeEngine({ sampleRate: RATE });
    try {
      engine.prepare({
        sampleRate: RATE,
        maxBlockSize: BLOCK,
        commandCapacity: 16,
        telemetryCapacity: 16,
      });
      for (const wordCount of [0, 1, 2, 3, 4]) {
        expect(() =>
          engine.setMidiClips([
            {
              id: 1,
              trackId: 1,
              destinationId: DESTINATION,
              lengthSamples: BLOCK,
              events: [{ renderFrame: 0, word0: 0x40903c00, wordCount }],
            },
          ]),
        ).not.toThrow();
      }
    } finally {
      engine.destroy();
    }
  });
});

describe('rows a Node caller cannot reach', () => {
  it.skip('ignores request keys an assist module does not read: assist requests are not exposed', () => {});
  it.skip('zeroes a loop whose end does not follow its start: the facade refuses it first', () => {});
  it.skip('bounds a segment matrix at the int range: crossing it needs a multi-gigabyte input', () => {});
});
