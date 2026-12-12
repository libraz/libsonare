/** Call shapes a v2.0.0 caller wrote, which must keep working. */

import { describe, expect, it } from 'vitest';
import { EXPECTED_ABI_VERSION } from '../src/abi_version.js';
import {
  chordSymbolFromAnalysis,
  decomposeNotePitch,
  RealtimeEngine,
  RealtimeVoiceChanger,
  realtimeVoiceChangerPresetConfig,
  SampleBank,
  StreamAnalyzer,
  StreamingRetune,
} from '../src/index.js';
import { EXPECTED_ENGINE_ABI_VERSION } from '../src/realtime_engine.js';

describe('the ABI versions a v2.0.0 module reports', () => {
  it('mirrors the aggregate and engine counters', () => {
    expect(EXPECTED_ABI_VERSION).toBe(0x06040308);
    expect(EXPECTED_ENGINE_ABI_VERSION).toBe(4);
  });
});

describe('decomposeNotePitch', () => {
  const frames = 120;
  const f0Hz = Float32Array.from({ length: frames }, (_, i) => {
    const vibrato = 80 * Math.sin((2 * Math.PI * 6 * i) / 100);
    const cents = vibrato + 20 * Math.sin((2 * Math.PI * i) / 400);
    return 440 * 2 ** (cents / 1200);
  });
  const decomposeAt = (vibratoCutoffHz?: number) =>
    decomposeNotePitch({ f0Hz, frameRate: 100, medianHz: 440, vibratoCutoffHz });

  it('reads a vibratoCutoffHz of 0 as the default cutoff', () => {
    expect(decomposeAt(0)).toEqual(decomposeAt(3));
    expect(decomposeAt(0)).toEqual(decomposeAt());
  });
});

describe('RealtimeVoiceChanger.setConfig', () => {
  const pod = realtimeVoiceChangerPresetConfig('neutralMonitor') as unknown as Record<
    string,
    unknown
  >;

  it('reads an object as a flat config only when it carries retunePitchSemitones', () => {
    const vc = new RealtimeVoiceChanger({ sampleRate: 48000, numChannels: 1 });
    try {
      const { retunePitchSemitones: _dropped, ...withoutRetune } = pod;
      // Dispatch is by that one key: without it the object is read as a preset document.
      expect(() => vc.setConfig(withoutRetune as never)).toThrow();
      expect(() => vc.setConfig({ ...pod, retunePitchSemitones: 2 } as never)).not.toThrow();
    } finally {
      vc.destroy();
    }
  });

  it('still refuses an undeclared key on a flat config', () => {
    const vc = new RealtimeVoiceChanger({ sampleRate: 48000, numChannels: 1 });
    try {
      expect(() => vc.setConfig({ ...pod, bogus: 1 } as never)).toThrow(TypeError);
    } finally {
      vc.destroy();
    }
  });
});

describe('SampleBank', () => {
  const sine = (frames = 64) => new Float32Array(frames).map((_, i) => Math.sin(i / 3));

  it('adds a zone with no sampleIndex, naming sample 0', () => {
    const bank = new SampleBank();
    try {
      bank.addSample(sine());
      bank.addZone({ keyLo: 0, keyHi: 127 });
      bank.addZone({});
      bank.addZone();
      expect(bank.setCount).toBe(1);
    } finally {
      bank.destroy();
    }
  });

  it('reads sourceRate 0 as the sample own rate and zone gain 0 as unity', () => {
    const bank = new SampleBank();
    try {
      expect(bank.addSample(sine(), { sourceRate: 0 })).toBe(0);
      bank.addZone({ sampleIndex: 0, gain: 0 });
      expect(bank.sampleCount).toBe(1);
      expect(bank.setCount).toBe(1);
    } finally {
      bank.destroy();
    }
  });
});

describe('StreamingRetune.config', () => {
  it('leaves grainSizeSamples out when the grain is automatic', () => {
    const retune = new StreamingRetune({ pitchSemitones: 2 });
    try {
      expect('grainSizeSamples' in retune.config()).toBe(false);
      retune.prepare(48000, 512);
      expect('grainSizeSamples' in retune.config()).toBe(false);
    } finally {
      retune.destroy();
    }
  });

  it("still accepts 'auto' as an input spelling of the automatic grain", () => {
    const retune = new StreamingRetune({ grainSizeSamples: 'auto' });
    try {
      expect('grainSizeSamples' in retune.config()).toBe(false);
    } finally {
      retune.destroy();
    }
  });
});

describe('RealtimeEngine.configureCapture', () => {
  it('has no frame-count or channel-times-frames ceiling, only the channel ceiling', () => {
    const engine = new RealtimeEngine({ sampleRate: 48000, maxBlockSize: 128 });
    const native = (
      engine as unknown as { native: { checkCaptureBuffer: (...args: unknown[]) => void } }
    ).native;
    try {
      expect(native.checkCaptureBuffer(2, 250_000_001)).toBeUndefined();
      expect(() => native.checkCaptureBuffer(65, 128)).toThrow(RangeError);
    } finally {
      engine.destroy();
    }
  });
});

describe('StreamAnalyzer.sampleRate', () => {
  it('reports the configured rate after destroy()', () => {
    const analyzer = new StreamAnalyzer({ sampleRate: 44100 });
    analyzer.destroy();
    expect(analyzer.sampleRate).toBe(44100);
  });
});

describe('chordSymbolFromAnalysis pitch classes', () => {
  it('takes a root and bass given by name as well as by ordinal', () => {
    const byName = chordSymbolFromAnalysis({ root: 'D', bass: 'F#', quality: 'major' } as never);
    const byOrdinal = chordSymbolFromAnalysis({ root: 2, bass: 6, quality: 'major' } as never);
    expect(byName).toEqual(byOrdinal);
  });
});
