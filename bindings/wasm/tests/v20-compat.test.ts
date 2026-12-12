/**
 * Behaviours of the released 2.0.0 WASM surface that stay as they were: ABI mirrors, how a voice
 * changer config is told from a preset document, the cutoff / sample-rate / gain sentinels, the
 * StreamingRetune read-back, queue-full coding, long names and the polyphonic edit store.
 */

import { afterAll, beforeAll, describe, expect, it } from 'vitest';
import {
  analyzePolyphonic,
  decomposeNotePitch,
  ErrorCode,
  init,
  isSonareError,
  type PolyphonicAnalysis,
  RealtimeEngine,
  SampleBank,
  StreamingRetune,
} from '../dist/index.js';
import { EXPECTED_ABI_VERSION } from '../src/abi';
import { nativeVoiceConfig } from '../src/internal/pod_config';
import { EXPECTED_ENGINE_ABI_VERSION } from '../src/realtime_engine';

beforeAll(async () => {
  await init();
});

describe('ABI mirrors', () => {
  it('expects the 2.0.0 C ABI and engine ABI', () => {
    expect(EXPECTED_ABI_VERSION).toBe(0x06040308);
    expect(EXPECTED_ENGINE_ABI_VERSION).toBe(4);
  });
});

describe('voice changer config dispatch', () => {
  it('treats a config as flat only when it carries retunePitchSemitones', () => {
    const document = { wetMix: 1 };
    expect(nativeVoiceConfig(document as never)).toBe(document);
    expect(() => nativeVoiceConfig({ retunePitchSemitones: 0 } as never)).toThrow();
  });
});

describe('decomposeNotePitch vibratoCutoffHz', () => {
  it('takes the default at 0 as at absent', () => {
    const frames = 200;
    const f0Hz = new Float32Array(frames);
    for (let i = 0; i < frames; i++) {
      f0Hz[i] = 196 * 2 ** ((40 * Math.sin((2 * Math.PI * 5.5 * i) / 100)) / 1200);
    }
    const base = { f0Hz, frameRate: 100, medianHz: 196 };
    expect(decomposeNotePitch({ ...base, vibratoCutoffHz: 0 })).toEqual(decomposeNotePitch(base));
  });
});

describe('sample bank sentinels', () => {
  it('accepts a zone without sampleIndex, addZone with no argument, sourceRate 0 and gain 0', () => {
    const bank = new SampleBank();
    try {
      const data = new Float32Array(2048).fill(0.1);
      expect(bank.addSample(data, { sourceRate: 0 })).toBe(0);
      bank.addZone();
      bank.addZone({ gain: 0 });
      bank.addZone({ setIndex: 1 });
      expect(bank.setCount).toBe(2);
    } finally {
      bank.destroy();
    }
  });
});

describe('StreamingRetune config read-back', () => {
  it('omits grainSizeSamples while the grain is automatic', () => {
    const retune = new StreamingRetune({});
    try {
      expect('grainSizeSamples' in retune.config()).toBe(false);
      retune.setConfig({ grainSizeSamples: 512 });
      expect(retune.config().grainSizeSamples).toBe(512);
    } finally {
      retune.destroy();
    }
  });
});

describe('engine commands and names', () => {
  const withEngine = (body: (engine: RealtimeEngine) => void) => {
    const engine = new RealtimeEngine({ sampleRate: 48000, maxBlockSize: 128 });
    try {
      body(engine);
    } finally {
      engine.destroy();
    }
  };

  it('codes a full command queue as InvalidState', () => {
    withEngine((engine) => {
      let caught: unknown;
      try {
        for (let i = 0; i < 100_000; i += 1) {
          engine.play();
        }
      } catch (error) {
        caught = error;
      }
      expect(isSonareError(caught)).toBe(true);
      expect((caught as { code: ErrorCode }).code).toBe(ErrorCode.InvalidState);
    });
  });

  it('accepts a marker name past 63 bytes and a parameter name and unit past 63 and 15', () => {
    withEngine((engine) => {
      expect(engine.setMarkers([{ id: 1, ppq: 0, name: 'm'.repeat(80) }])).toHaveLength(1);
      engine.addParameter({ id: 1, name: 'p'.repeat(80), unit: 'u'.repeat(30) });
    });
  });

  it('has no capture frame-count or channel-times-frames ceiling, only the channel ceiling', () => {
    withEngine((engine) => {
      const native = (
        engine as unknown as { native: { checkCaptureBuffer: (...args: unknown[]) => void } }
      ).native;
      expect(native.checkCaptureBuffer(2, 250_000_001)).toBeUndefined();
      expect(() => native.checkCaptureBuffer(65, 128)).toThrow(RangeError);
    });
  });
});

describe('polyphonic setNoteEdit', () => {
  const sampleRate = 44100;
  let analysis: PolyphonicAnalysis;

  beforeAll(() => {
    const samples = new Float32Array(sampleRate / 2);
    for (let h = 1; h <= 5; h++) {
      for (let i = 0; i < samples.length; i++) {
        samples[i] += (0.3 / h) * Math.sin((2 * Math.PI * h * 329.63 * i) / sampleRate);
      }
    }
    analysis = analyzePolyphonic({ samples, sampleRate });
  });

  afterAll(() => {
    analysis.destroy();
  });

  it('stores an edit render would refuse and lets render refuse it', () => {
    expect(analysis.noteCount).toBeGreaterThan(0);
    try {
      analysis.setNoteEdit(0, { gainDb: 1000 });
      expect(analysis.notes()[0].edit.gainDb).toBe(1000);
      expect(() => analysis.render()).toThrow(RangeError);
    } finally {
      analysis.setNoteEdit(0, {});
    }
  });
});
