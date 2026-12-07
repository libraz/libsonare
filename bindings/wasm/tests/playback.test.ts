import { readFileSync } from 'node:fs';
import { beforeAll, describe, expect, it } from 'vitest';
import {
  capabilities,
  ErrorCode,
  HrtfSet,
  init,
  isSonareError,
  PlaybackLoudnessMeter,
  PlaybackRenderer,
  type PlaybackRendererConfig,
  renderPlayback,
  SonareError,
} from '../dist/index.js';
import { nativeExceptionPtr } from '../src/module_state.js';
import { expectRefusalOf, unknownKeyError } from './_helpers';

const SR = 48000;
const packageRoot = new URL('../', import.meta.url);
const defaultShrf = new URL('dist/hrtf/default.shrf', packageRoot);

const SPEAKERS_5_1: PlaybackRendererConfig = {
  input: { layout: '5.1' },
  target: { kind: 'speakers', layout: '5.1' },
};

function hrtfBytes(): Uint8Array {
  return new Uint8Array(readFileSync(defaultShrf));
}

/** Deterministic uniform noise, one plane per channel. */
function noisePlanes(channels: number, frames: number, seed = 1): Float32Array[] {
  let state = seed >>> 0;
  return Array.from({ length: channels }, () => {
    const plane = new Float32Array(frames);
    for (let i = 0; i < frames; i++) {
      state = (Math.imul(state, 1664525) + 1013904223) >>> 0;
      plane[i] = 0.1 * (state / 2 ** 31 - 1);
    }
    return plane;
  });
}

function interleave(planes: Float32Array[]): Float32Array {
  const frames = planes[0].length;
  const out = new Float32Array(frames * planes.length);
  for (let i = 0; i < frames; i++) {
    for (let ch = 0; ch < planes.length; ch++) {
      out[i * planes.length + ch] = planes[ch][i];
    }
  }
  return out;
}

/** First index whose magnitude reaches the peak's -40 dB. */
function onset(signal: Float32Array): number {
  let peak = 0;
  for (const v of signal) {
    peak = Math.max(peak, Math.abs(v));
  }
  const threshold = peak * 0.01;
  return signal.findIndex((v) => Math.abs(v) >= threshold);
}

describe('playback renderer (WASM)', () => {
  beforeAll(async () => {
    await init();
  });

  it('reports the playback feature', () => {
    expect(capabilities().features.playback).toBe(true);
  });

  it('ships the default HRTF set and the config schema as package exports', () => {
    const pkg = JSON.parse(readFileSync(new URL('package.json', packageRoot), 'utf8'));
    expect(pkg.exports['./hrtf/default.shrf']).toBe('./dist/hrtf/default.shrf');
    expect(pkg.exports['./schemas/playback-renderer-config.schema.json']).toBe(
      './dist/schemas/playback-renderer-config.schema.json',
    );
    const source = readFileSync(new URL('../../src/playback/default.shrf', packageRoot));
    expect(Buffer.compare(readFileSync(defaultShrf), source)).toBe(0);
    const schema = new URL('dist/schemas/playback-renderer-config.schema.json', packageRoot);
    expect(JSON.parse(readFileSync(schema, 'utf8'))).toBeTypeOf('object');
  });

  it('builds an HRTF set from bytes and refuses malformed data', () => {
    const hrtf = HrtfSet.fromBytes(hrtfBytes());
    hrtf.destroy();
    let caught: unknown;
    try {
      HrtfSet.fromBytes(new Uint8Array([1, 2, 3, 4]));
    } catch (error) {
      caught = error;
    }
    // A malformed set is a content defect of the bytes: InvalidFormat, not a refused argument.
    expect(isSonareError(caught)).toBe(true);
    expect((caught as { code: number }).code).toBe(ErrorCode.InvalidFormat);
    expect((caught as Error).message).toContain('SHRF data is smaller than the 36-byte header');
  });

  it('refuses an earlier key, an earlier role token or an unknown key at any depth as InvalidFormat', () => {
    const earlier = [
      { night_mode: { amount: 0.5 } },
      { nope: true },
      { target: { kind: 'speakers', layout: 'stereo', bass_management: { enabled: false } } },
      { target: { kind: 'speakers', layout: 'stereo', speakers: { L: { trimDb: 0 } } } },
    ];
    for (const config of earlier) {
      expect(() => new PlaybackRenderer({ sampleRate: 48000, config: config as never })).toThrow(
        expect.objectContaining({ code: ErrorCode.InvalidFormat }),
      );
    }
  });

  it('refuses a headphones target without an HRTF set by name', () => {
    expect(() => new PlaybackRenderer({ sampleRate: 48000, config: {} })).toThrow(/hrtf required/);
    expect(() =>
      renderPlayback({
        samples: new Float32Array(256),
        numChannels: 2,
        sampleRate: SR,
        config: {},
      }),
    ).toThrow(/hrtf required/);
  });

  it('refuses a serialized JSON string as the configuration', () => {
    expect(() =>
      renderPlayback({
        samples: new Float32Array(8),
        numChannels: 2,
        sampleRate: SR,
        config: '{}' as never,
      }),
    ).toThrow(new TypeError('renderPlayback: config must be a configuration object'));
  });

  it('scans the samples for NaN and refuses a validate key', () => {
    const samples = new Float32Array(8);
    samples[3] = Number.NaN;
    const request = {
      samples,
      numChannels: 2,
      sampleRate: SR,
      config: { target: { kind: 'speakers' as const, layout: 'stereo' as const } },
    };
    expect(() => renderPlayback(request)).toThrow(
      new RangeError('renderPlayback: samples contains a non-finite sample at index 3'),
    );
    expect(() => renderPlayback({ ...request, validate: false } as never)).toThrow(
      unknownKeyError('renderPlayback: unknown key validate'),
    );
  });

  it('requires sampleRate, reports the default block size when maxBlockSize is omitted and refuses 0', () => {
    const config = { target: { kind: 'speakers', layout: 'stereo' } } as const;
    expect(() => new PlaybackRenderer({ config } as never)).toThrow(TypeError);
    expect(() => new PlaybackRenderer({ sampleRate: SR, config, maxBlockSize: 0 })).toThrow(
      RangeError,
    );
    const renderer = new PlaybackRenderer({ sampleRate: SR, config });
    try {
      const max = renderer.maxBlockSize;
      expect(max).toBeGreaterThan(0);
      const block = new Float32Array(max);
      expect(renderer.processPlanar([block, block])).toHaveLength(2);
      const over = new Float32Array(max + 1);
      expect(() => renderer.processPlanar([over, over])).toThrow(RangeError);
    } finally {
      renderer.destroy();
    }
  });

  // RED WHEN: a non-buffer samples argument reaches the size check and is reported as an
  // allocation of "undefined samples" instead of as the wrong type.
  it('refuses a renderOffline samples argument that is not a Float32Array by type', () => {
    const config = { target: { kind: 'speakers', layout: 'stereo' } } as const;
    const renderer = new PlaybackRenderer({ sampleRate: SR, config });
    try {
      for (const samples of [0, -1, Number.NaN, 1e30]) {
        expect(() => renderer.renderOffline(samples as never, 2)).toThrow(
          new TypeError('PlaybackRenderer.renderOffline: samples must be a Float32Array'),
        );
      }
    } finally {
      renderer.destroy();
    }
  });

  it('reports the given block size', () => {
    const config = { target: { kind: 'speakers', layout: 'stereo' } } as const;
    const renderer = new PlaybackRenderer({ sampleRate: SR, config, maxBlockSize: 256 });
    try {
      expect(renderer.maxBlockSize).toBe(256);
    } finally {
      renderer.destroy();
    }
  });

  it('reads cheap scalar state as getters', () => {
    const renderer = new PlaybackRenderer({ config: SPEAKERS_5_1, sampleRate: SR });
    const meter = new PlaybackLoudnessMeter({ numChannels: 2, sampleRate: SR });
    try {
      const getter = (target: object, name: string) =>
        Object.getOwnPropertyDescriptor(Object.getPrototypeOf(target), name)?.get;
      const reads = renderer as unknown as Record<string, unknown>;
      for (const name of [
        'latencySamples',
        'numInputChannels',
        'numOutputChannels',
        'nonFiniteDiscardCount',
      ]) {
        expect(typeof getter(renderer, name), name).toBe('function');
        expect(typeof reads[name], name).toBe('number');
      }
      expect(typeof getter(meter, 'integratedLufs')).toBe('function');
      // Nothing pushed yet: no gating block, so the reading is undefined.
      expect(meter.integratedLufs).toBeUndefined();
      const tone = new Float32Array(SR * 2 * 2);
      for (let i = 0; i < SR * 2; i++) {
        const v = 0.25 * Math.sin((2 * Math.PI * 1000 * i) / SR);
        tone[2 * i] = v;
        tone[2 * i + 1] = v;
      }
      meter.pushInterleaved(tone);
      expect(typeof meter.integratedLufs).toBe('number');
      expect(Number.isFinite(meter.integratedLufs)).toBe(true);
    } finally {
      renderer.destroy();
      meter.destroy();
    }
  });

  it('takes a room preset as a lowerCamel token and refuses the snake_case spelling', () => {
    const render = (preset: string): number[] => {
      const hrtf = HrtfSet.fromBytes(hrtfBytes());
      const renderer = new PlaybackRenderer({
        sampleRate: SR,
        hrtf,
        config: { room: { preset } } as PlaybackRendererConfig,
      });
      hrtf.destroy();
      try {
        let state = 1;
        const out: number[] = [];
        for (let block = 0; block < 4; block++) {
          const planes = [new Float32Array(1024), new Float32Array(1024)];
          for (const plane of planes) {
            for (let i = 0; i < plane.length; i++) {
              state = (Math.imul(state, 1664525) + 1013904223) >>> 0;
              plane[i] = 0.1 * (state / 2 ** 31 - 1);
            }
          }
          out.push(...renderer.processPlanar(planes)[0]);
        }
        return out;
      } finally {
        renderer.destroy();
      }
    };
    const renders = ['none', 'livingRoom', 'homeTheater', 'screeningRoom'].map(render);
    for (let a = 0; a < renders.length; a++) {
      for (let b = a + 1; b < renders.length; b++) {
        expect(renders[a]).not.toEqual(renders[b]);
      }
    }
    // The earlier snake_case spelling is a document content defect.
    expect(() => render('living_room')).toThrow(
      expect.objectContaining({ code: ErrorCode.InvalidFormat }),
    );
  });

  it('reports the target latency and channel counts', () => {
    const hrtf = HrtfSet.fromBytes(hrtfBytes());
    const headphones = new PlaybackRenderer({ config: {}, hrtf, sampleRate: SR });
    hrtf.destroy();
    try {
      expect(headphones.latencySamples).toBe(1312);
      expect(headphones.numOutputChannels).toBe(2);
      expect(headphones.numInputChannels).toBe(2);
    } finally {
      headphones.destroy();
    }
    const cases: Array<['stereo' | '5.1' | '7.1', number, number]> = [
      ['stereo', 2, 288],
      ['5.1', 6, 1312],
      ['7.1', 8, 1312],
    ];
    for (const [layout, channels, latency] of cases) {
      const renderer = new PlaybackRenderer({
        config: { target: { kind: 'speakers', layout } },
        sampleRate: SR,
      });
      try {
        expect(renderer.numOutputChannels).toBe(channels);
        expect(renderer.latencySamples).toBe(latency);
      } finally {
        renderer.destroy();
      }
    }
  });

  it('delays an impulse by exactly the reported latency', () => {
    const renderer = new PlaybackRenderer({
      config: SPEAKERS_5_1,
      sampleRate: SR,
      maxBlockSize: 1024,
    });
    try {
      const at = 100;
      const center: number[] = [];
      for (let block = 0; block < 3; block++) {
        const planes = Array.from({ length: 6 }, () => new Float32Array(1024));
        if (block === 0) {
          planes[2][at] = 0.5;
        }
        const out = renderer.processPlanar(planes);
        expect(out).toHaveLength(6);
        center.push(...out[2]);
      }
      expect(
        Math.abs(onset(Float32Array.from(center)) - (at + renderer.latencySamples)),
      ).toBeLessThanOrEqual(1);
    } finally {
      renderer.destroy();
    }
  });

  it('renders interleaved and planar blocks identically', () => {
    const hrtf = HrtfSet.fromBytes(hrtfBytes());
    const planar = new PlaybackRenderer({ config: {}, hrtf, sampleRate: SR, maxBlockSize: 256 });
    const interleaved = new PlaybackRenderer({
      config: {},
      hrtf,
      sampleRate: SR,
      maxBlockSize: 256,
    });
    hrtf.destroy();
    try {
      for (let block = 0; block < 12; block++) {
        const planes = noisePlanes(2, 256, block + 1);
        const a = planar.processPlanar(planes);
        const b = interleaved.processInterleaved(interleave(planes), 2);
        expect(b).toEqual(interleave(a));
        expect(a.every((plane) => plane.every(Number.isFinite))).toBe(true);
      }
    } finally {
      planar.destroy();
      interleaved.destroy();
    }
  });

  it('rejects a structurally invalid block while still counting non-finite samples it accepts', () => {
    const renderer = new PlaybackRenderer({
      config: SPEAKERS_5_1,
      sampleRate: SR,
      maxBlockSize: 128,
    });
    try {
      // A non-finite sample is the renderer's own content policy (replace and
      // count via the C ABI), not a structural error the WASM binding should
      // front-run: it must be accepted on both the planar and interleaved
      // paths, exactly like the C ABI, Node and Python.
      const bad = noisePlanes(6, 128);
      bad[1][5] = Number.NaN;
      const planarOut = renderer.processPlanar(bad);
      expect(planarOut.every((plane) => plane.every(Number.isFinite))).toBe(true);
      const afterPlanar = renderer.nonFiniteDiscardCount;
      expect(afterPlanar).toBeGreaterThan(0);

      expect(() => renderer.processPlanar(noisePlanes(2, 128))).toThrow(/planes/);
      expect(() => renderer.processPlanar(noisePlanes(6, 129))).toThrow(/planes.*maxBlockSize/);
      expect(() => renderer.processInterleaved(interleave(noisePlanes(6, 129)), 6)).toThrow(
        /samples\.length.*maxBlockSize/,
      );

      const samples = interleave(noisePlanes(6, 128));
      samples[7] = Number.POSITIVE_INFINITY;
      renderer.processInterleaved(samples, 6);
      expect(renderer.nonFiniteDiscardCount).toBeGreaterThan(afterPlanar);
    } finally {
      renderer.destroy();
    }
  });

  it('treats a 0-frame planar block as a no-op and refuses a 0-frame offline render', () => {
    const renderer = new PlaybackRenderer({
      config: SPEAKERS_5_1,
      sampleRate: SR,
      maxBlockSize: 128,
    });
    try {
      const empty = Array.from({ length: 6 }, () => new Float32Array(0));
      const out = renderer.processPlanar(empty);
      expect(out).toHaveLength(6);
      expect(out.every((plane) => plane.length === 0)).toBe(true);
    } finally {
      renderer.destroy();
    }
    expect(() =>
      renderPlayback({
        samples: new Float32Array(0),
        numChannels: 6,
        sampleRate: SR,
        config: SPEAKERS_5_1,
      }),
    ).toThrow(/must be a non-empty buffer/);
  });

  it('refuses non-finite samples in an offline render, unlike the block path', () => {
    const planes = noisePlanes(6, 512);
    planes[3][100] = Number.NaN;
    let caught: unknown;
    try {
      renderPlayback({
        samples: interleave(planes),
        numChannels: 6,
        sampleRate: SR,
        config: SPEAKERS_5_1,
      });
    } catch (error) {
      caught = error;
    }
    expect(caught).toBeInstanceOf(RangeError);
  });

  it('renders silence without fixing the automatic input layout', () => {
    const renderer = new PlaybackRenderer({
      config: { target: { kind: 'speakers', layout: '5.1' } },
      sampleRate: SR,
      maxBlockSize: 128,
    });
    try {
      for (let block = 0; block < 3; block++) {
        const silent = renderer.processSilence(128);
        expect(silent).toHaveLength(renderer.numOutputChannels);
        for (const plane of silent) {
          expect(plane).toHaveLength(128);
        }
      }
      expect(renderer.processSilence(0).every((plane) => plane.length === 0)).toBe(true);
      renderer.processPlanar(noisePlanes(6, 128));
      expect(renderer.numInputChannels).toBe(6);
      expect(renderer.diagnostics().layoutSwitches).toBe(0);
      expect(() => renderer.processSilence(129)).toThrow(
        new RangeError('PlaybackRenderer.processSilence: frames must be an integer in [0, 128]'),
      );
      expect(() => renderer.processSilence(-1)).toThrow(RangeError);
    } finally {
      renderer.destroy();
    }
  });

  it('follows the input channel count under "auto" and reports it as plain data', () => {
    const renderer = new PlaybackRenderer({
      config: { target: { kind: 'speakers', layout: '5.1' } },
      sampleRate: SR,
      maxBlockSize: 128,
    });
    try {
      renderer.processPlanar(noisePlanes(2, 128));
      renderer.processPlanar(noisePlanes(6, 128));
      expect(renderer.numInputChannels).toBe(6);
      renderer.processPlanar(noisePlanes(8, 128));
      expect(renderer.numInputChannels).toBe(8);
      expect(() => renderer.processPlanar(noisePlanes(3, 128))).toThrow(RangeError);
      const diagnostics = renderer.diagnostics();
      expect(Object.getPrototypeOf(diagnostics)).toBe(Object.prototype);
      expect(diagnostics.layoutSwitches).toBe(2);
      expect(diagnostics.activeInputLayout).toBe('7.1');
      expect(diagnostics.latency.samples).toBe(renderer.latencySamples);
      expect(structuredClone(diagnostics)).toEqual(diagnostics);
    } finally {
      renderer.destroy();
    }
  });

  it('applies realtime keys and refuses a changed prepare key', () => {
    const renderer = new PlaybackRenderer({ config: SPEAKERS_5_1, sampleRate: SR });
    try {
      const config = renderer.config();
      expect(config.target?.kind).toBe('speakers');
      expect(config.target?.layout).toBe('5.1');
      renderer.setConfig({ ...config, nightMode: { amount: 1 } });
      expect(renderer.config().nightMode?.amount).toBe(1);
      expect(() =>
        renderer.setConfig(JSON.stringify({ ...config, dialogueLevelDb: 3 }) as never),
      ).toThrow(new TypeError('PlaybackRenderer.setConfig: config must be a configuration object'));
      renderer.setConfig({ ...config, dialogueLevelDb: 3 });
      expect(() =>
        renderer.setConfig({ ...config, target: { ...config.target, layout: '7.1' } }),
      ).toThrow(/requires a new renderer/);
    } finally {
      renderer.destroy();
    }
  });

  it('turns the binaural image and preserves state after rejected orientation updates', () => {
    const hrtf = HrtfSet.fromBytes(hrtfBytes());
    const still = new PlaybackRenderer({ config: {}, hrtf, sampleRate: SR, maxBlockSize: 512 });
    const expected = new PlaybackRenderer({
      config: {},
      hrtf,
      sampleRate: SR,
      maxBlockSize: 512,
    });
    const rejected = new PlaybackRenderer({
      config: {},
      hrtf,
      sampleRate: SR,
      maxBlockSize: 512,
    });
    hrtf.destroy();
    try {
      expected.setHeadOrientation(90, -20, 10);
      rejected.setHeadOrientation(90, -20, 10);
      let differs = false;
      for (let block = 0; block < 2; block++) {
        const planes = noisePlanes(2, 512, block + 7);
        const a = still.processPlanar(planes);
        const b = expected.processPlanar(planes);
        const c = rejected.processPlanar(planes);
        expect(c).toEqual(b);
        differs ||= a[0].some((v, i) => v !== b[0][i]);
      }

      // Validation completes before the native call, so a failed pitch does
      // not leave a partially applied yaw or alter the next full block.
      expect(() => rejected.setHeadOrientation(0, Number.POSITIVE_INFINITY, 0)).toThrow(/pitchDeg/);
      for (let block = 2; block < 6; block++) {
        const planes = noisePlanes(2, 512, block + 7);
        const expectedOutput = expected.processPlanar(planes);
        const rejectedOutput = rejected.processPlanar(planes);
        expect(rejectedOutput).toEqual(expectedOutput);
        const stillOutput = still.processPlanar(planes);
        differs ||= stillOutput[0].some((v, i) => v !== expectedOutput[0][i]);
      }
      expect(differs).toBe(true);
    } finally {
      still.destroy();
      expected.destroy();
      rejected.destroy();
    }
  });

  it('validates every orientation axis before calling the native renderer', () => {
    const renderer = new PlaybackRenderer({ config: SPEAKERS_5_1, sampleRate: SR });
    const float32Max = 3.4028234663852886e38;
    const float32Overflow = float32Max * 2;
    try {
      const wrongValues = [null, 'wrong', true, {}] as const;
      for (const value of wrongValues) {
        expect(() => renderer.setHeadOrientation(value as unknown as number, 0, 0)).toThrow(
          TypeError,
        );
        expect(() => renderer.setHeadOrientation(value as unknown as number, 0, 0)).toThrow(
          /yawDeg/,
        );
        expect(() => renderer.setHeadOrientation(0, value as unknown as number, 0)).toThrow(
          TypeError,
        );
        expect(() => renderer.setHeadOrientation(0, value as unknown as number, 0)).toThrow(
          /pitchDeg/,
        );
        expect(() => renderer.setHeadOrientation(0, 0, value as unknown as number)).toThrow(
          TypeError,
        );
        expect(() => renderer.setHeadOrientation(0, 0, value as unknown as number)).toThrow(
          /rollDeg/,
        );
      }

      const invalidValues = [
        Number.NaN,
        Number.POSITIVE_INFINITY,
        Number.NEGATIVE_INFINITY,
        float32Overflow,
        -float32Overflow,
      ];
      for (const value of invalidValues) {
        expect(() => renderer.setHeadOrientation(value, 0, 0)).toThrow(RangeError);
        expect(() => renderer.setHeadOrientation(0, value, 0)).toThrow(RangeError);
        expect(() => renderer.setHeadOrientation(0, 0, value)).toThrow(RangeError);
        expect(() => renderer.setHeadOrientation(value, 0, 0)).toThrow(/yawDeg/);
        expect(() => renderer.setHeadOrientation(0, value, 0)).toThrow(/pitchDeg/);
        expect(() => renderer.setHeadOrientation(0, 0, value)).toThrow(/rollDeg/);
      }

      for (const value of [float32Max, -float32Max, 0, -0, 720, -1080, 360]) {
        expect(() => renderer.setHeadOrientation(value, 0, 0)).not.toThrow();
        expect(() => renderer.setHeadOrientation(0, value, 0)).not.toThrow();
        expect(() => renderer.setHeadOrientation(0, 0, value)).not.toThrow();
      }
      expect(() => renderer.setHeadOrientation(Number.NaN, Number.POSITIVE_INFINITY, 1)).toThrow(
        /yawDeg/,
      );
      expect(() => renderer.setHeadOrientation(0, Number.NaN, Number.POSITIVE_INFINITY)).toThrow(
        /pitchDeg/,
      );
    } finally {
      renderer.destroy();
    }
  });

  it('renders a whole buffer aligned with its input', () => {
    const frames = 4000;
    const planes = Array.from({ length: 6 }, () => new Float32Array(frames));
    const at = 1234;
    planes[2][at] = 0.5;
    const result = renderPlayback({
      samples: interleave(planes),
      numChannels: 6,
      sampleRate: SR,
      config: SPEAKERS_5_1,
    });
    expect(result.numChannels).toBe(6);
    expect(result.samples).toHaveLength(frames * 6);
    const center = new Float32Array(frames);
    for (let i = 0; i < frames; i++) {
      center[i] = result.samples[i * 6 + 2];
    }
    expect(Math.abs(onset(center) - at)).toBeLessThanOrEqual(1);

    const hrtf = HrtfSet.fromBytes(hrtfBytes());
    try {
      const binaural = renderPlayback({
        samples: interleave(noisePlanes(2, 2048)),
        numChannels: 2,
        sampleRate: SR,
        config: {},
        hrtf,
      });
      expect(binaural.numChannels).toBe(2);
      expect(binaural.samples).toHaveLength(2048 * 2);
      expect(binaural.samples.every(Number.isFinite)).toBe(true);
    } finally {
      hrtf.destroy();
    }
  });

  it.each([4000, 400000])(
    'refuses a playback loudness meter sample rate outside the audio domain: %i',
    (sampleRate) => {
      const refusal = expectRefusalOf(() => {
        new PlaybackLoudnessMeter({ numChannels: 2, sampleRate }).destroy();
      }, RangeError);
      expect(refusal.message).toBe(
        'PlaybackLoudnessMeter: sampleRate must be an integer in [8000, 384000]',
      );
    },
  );

  it('keeps the playback loudness meter sample rate shape refusals', () => {
    expect(
      expectRefusalOf(
        () => new PlaybackLoudnessMeter({ numChannels: 2, sampleRate: 48000.5 }),
        RangeError,
      ).message,
    ).toContain('sampleRate');
    expect(
      expectRefusalOf(
        () => new PlaybackLoudnessMeter({ numChannels: 2, sampleRate: '48000' as never }),
        TypeError,
      ).message,
    ).toContain('sampleRate');
  });

  it('measures integrated program loudness', () => {
    const meter = new PlaybackLoudnessMeter({ numChannels: 2, sampleRate: SR });
    try {
      const planes = Array.from({ length: 2 }, () => {
        const plane = new Float32Array(SR);
        for (let i = 0; i < plane.length; i++) {
          plane[i] = 0.1 * Math.sin((2 * Math.PI * 1000 * i) / SR);
        }
        return plane;
      });
      meter.pushInterleaved(interleave(planes));
      const lufs = meter.integratedLufs;
      expect(Number.isFinite(lufs)).toBe(true);
      expect(lufs).toBeLessThan(0);
      expect(() => meter.pushInterleaved(new Float32Array(3))).toThrow(/whole number of frames/);
    } finally {
      meter.destroy();
    }
    expect(() => new PlaybackLoudnessMeter({ numChannels: 3, sampleRate: SR })).toThrow(RangeError);
    expect(() => new PlaybackLoudnessMeter({ numChannels: 3, sampleRate: SR })).toThrow(
      /numChannels must be one of 1, 2, 6, 8/,
    );
  });

  it('renders a whole buffer offline through an existing renderer like renderPlayback', () => {
    const config: PlaybackRendererConfig = {
      input: { layout: 'stereo' },
      target: {
        kind: 'speakers',
        layout: 'stereo',
        speakers: { left: { distanceM: 1 }, right: { distanceM: 5 } },
      },
      outputLimiter: { enabled: false },
    };
    const input = interleave(noisePlanes(2, 3000, 11));
    const expected = renderPlayback({ samples: input, numChannels: 2, sampleRate: SR, config });
    const renderer = new PlaybackRenderer({ config, sampleRate: SR, maxBlockSize: 512 });
    try {
      renderer.processInterleaved(input.subarray(0, 512 * 2), 2);
      const out = renderer.renderOffline(input, 2);
      expect(out.length).toBe(expected.samples.length);
      expect(out.length).toBe((input.length / 2) * renderer.numOutputChannels);
      expect(Array.from(out)).toEqual(Array.from(expected.samples));
    } finally {
      renderer.destroy();
    }
  });

  it('refuses a wrong channel count and non-finite input in renderOffline', () => {
    const renderer = new PlaybackRenderer({
      config: { input: { layout: 'stereo' }, target: { kind: 'speakers', layout: 'stereo' } },
      sampleRate: SR,
    });
    try {
      expect(() => renderer.renderOffline(new Float32Array(600), 6)).toThrow(RangeError);
      expect(() => renderer.renderOffline(new Float32Array(7), 2)).toThrow(RangeError);
      const bad = new Float32Array(512);
      bad[100] = Number.NaN;
      expect(() => renderer.renderOffline(bad, 2)).toThrow(RangeError);
      expect(() => renderer.renderOffline(new Float32Array(0), 2)).toThrow(RangeError);
    } finally {
      renderer.destroy();
    }
  });

  it('throws InvalidState from renderOffline on a released renderer', () => {
    const renderer = new PlaybackRenderer({ config: SPEAKERS_5_1, sampleRate: SR });
    renderer.destroy();
    let caught: unknown;
    try {
      renderer.renderOffline(new Float32Array(12), 6);
    } catch (error) {
      caught = error;
    }
    expect(caught).toBeInstanceOf(SonareError);
    expect((caught as SonareError).codeName).toBe('InvalidState');
  });

  it('releases every handle through destroy()', () => {
    const handles = [
      new PlaybackRenderer({ config: SPEAKERS_5_1, sampleRate: SR }),
      new PlaybackLoudnessMeter({ numChannels: 6, sampleRate: SR }),
      HrtfSet.fromBytes(hrtfBytes()),
    ];
    for (const handle of handles) {
      expect('dispose' in handle).toBe(false);
      expect('delete' in handle).toBe(false);
      handle.destroy();
    }
  });
});

describe('playback constructors take one options object', () => {
  it('refuse an undeclared key by name', () => {
    expect(
      () => new PlaybackLoudnessMeter({ numChannels: 2, sampleRate: 48000, bogus: 1 } as never),
    ).toThrow(unknownKeyError('PlaybackLoudnessMeter: unknown key bogus'));
    expect(
      () => new PlaybackRenderer({ sampleRate: 48000, config: {}, bogus: 1 } as never),
    ).toThrow(unknownKeyError('PlaybackRenderer: unknown key bogus'));
  });

  it('refuse an undeclared key inside an object config as InvalidFormat, and a JSON string config', () => {
    expect(
      () => new PlaybackRenderer({ sampleRate: 48000, config: { bogus: 1 } as never }),
    ).toThrow(expect.objectContaining({ code: ErrorCode.InvalidFormat }));
    expect(
      () => new PlaybackRenderer({ sampleRate: 48000, config: '{"bogus":1}' as never }),
    ).toThrow(/config must be a configuration object/);
  });

  it('refuse a positional call', () => {
    const positional = PlaybackLoudnessMeter as unknown as new (
      numChannels: number,
      sampleRate: number,
    ) => PlaybackLoudnessMeter;
    expect(() => new positional(2, 48000)).toThrow(TypeError);
  });
});

describe.each(['PlaybackRenderer.setConfig', 'renderPlayback'] as const)(
  '%s config arguments',
  (entry) => {
    beforeAll(async () => {
      await init();
    });

    it.each([
      [
        { target: { kind: 'speakers', layout: 9 } },
        TypeError,
        'config.target.layout must be a string',
      ],
      [
        { target: { kind: 'speakers', layout: '9.9' } },
        RangeError,
        'config.target.layout must be one of stereo, 5.1, 7.1',
      ],
      [{ target: { bad_key: 1 } }, TypeError, 'unknown key config.target.bad_key'],
    ])('names the supplied config path and preserves the refusal kind', (config, error, cause) => {
      const sampleRate = 48000;
      if (entry === 'PlaybackRenderer.setConfig') {
        const renderer = new PlaybackRenderer({
          sampleRate,
          config: { target: { kind: 'speakers', layout: 'stereo' } },
        });
        try {
          const call = () => renderer.setConfig(config as never);
          expect(call).toThrow(error);
          expect(call).toThrow(`${entry}: ${cause}`);
        } finally {
          renderer.destroy();
        }
        return;
      }
      const call = () =>
        renderPlayback({
          samples: new Float32Array(256),
          numChannels: 2,
          sampleRate,
          config: config as never,
        });
      expect(call).toThrow(error);
      expect(call).toThrow(`${entry}: ${cause}`);
    });
  },
);

it('keeps caller-supplied playback JSON strings documents at the native entries', async () => {
  const module = await (await import('../dist/sonare.js')).default();
  const document = '{"target":{"kind":"speakers","layout":9}}';
  const config = '{"target":{"kind":"speakers","layout":"stereo"}}';
  const renderer = module.createPlaybackRenderer(config, null, 48000, 128);
  try {
    for (const call of [
      () => module.renderPlayback(new Float32Array(256), 2, 48000, document, null),
      () => renderer.setConfig(document),
    ]) {
      let caught: unknown;
      try {
        call();
      } catch (error) {
        caught = error;
      }
      const ptr = nativeExceptionPtr(module, caught);
      expect(ptr).not.toBeNull();
      if (ptr === null) {
        throw caught;
      }
      try {
        expect(module.sonareExceptionInfo(ptr)).toMatchObject({
          code: ErrorCode.InvalidFormat,
          message: 'target.layout must be a string',
        });
      } finally {
        module.sonareReleaseException(ptr);
      }
    }
  } finally {
    renderer.delete();
  }
});

it('sizes the raw embind heap planes from the resolved maximum block size', async () => {
  const module = await (await import('../dist/sonare.js')).default();
  const config = '{"target":{"kind":"speakers","layout":"stereo"}}';
  const renderer = module.createPlaybackRenderer(config, null, 48000, 0);
  try {
    const resolved = renderer.maxBlockSize();
    expect(resolved).toBeGreaterThan(0);
    expect(renderer.outputPlane(0).length).toBe(resolved);
    expect(renderer.processPrepared(2, 128)).toBe(0);
  } finally {
    renderer.delete();
  }
});
