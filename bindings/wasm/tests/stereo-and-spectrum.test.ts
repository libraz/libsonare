/**
 * Tests for the offline stereo / phase-scope / spectrum WASM wrappers.
 *
 * These functions are thin embind shims over the metering/* modules. The
 * goal is to verify the marshaling: scalar returns are numbers, point series
 * come back as Float32Array pairs, and the documented defaults match.
 */

import { beforeAll, describe, expect, it } from 'vitest';
import {
  init,
  meteringPhaseScope,
  meteringSpectrum,
  meteringSpectrumFrame,
  meteringStereoCorrelation,
  meteringStereoWidth,
  meteringVectorscope,
} from '../src/index';
import { present } from './_helpers';

const SR = 22050;

function sine(freq: number, durationSec: number): Float32Array {
  const n = Math.floor(SR * durationSec);
  const out = new Float32Array(n);
  for (let i = 0; i < n; i++) {
    out[i] = 0.5 * Math.sin((2 * Math.PI * freq * i) / SR);
  }
  return out;
}

function inverted(samples: Float32Array): Float32Array {
  const out = new Float32Array(samples.length);
  for (let i = 0; i < samples.length; i++) {
    out[i] = -(samples[i] ?? 0);
  }
  return out;
}

describe('Stereo meter wrappers (WASM)', () => {
  beforeAll(async () => {
    await init();
  });

  it('correlation is +1 for in-phase and -1 for inverted', () => {
    const left = sine(440, 0.5);
    const right = left.slice();
    expect(meteringStereoCorrelation({ left, right, sampleRate: SR })).toBeCloseTo(1.0, 3);
    expect(meteringStereoCorrelation({ left, right: inverted(left), sampleRate: SR })).toBeCloseTo(
      -1.0,
      3,
    );
  });

  it('stereo_width is ~0 for mono and > 0 when polarity flips', () => {
    const left = sine(440, 0.5);
    const width_mono = present(meteringStereoWidth({ left, right: left, sampleRate: SR }), 'width');
    const width_inv = meteringStereoWidth({ left, right: inverted(left), sampleRate: SR });
    expect(Math.abs(width_mono)).toBeLessThan(1e-3);
    expect(width_inv).toBeGreaterThan(width_mono);
  });

  it('vectorscope returns one point per sample as Float32Array pair', () => {
    const left = sine(440, 0.1);
    const result = meteringVectorscope({ left, right: left, sampleRate: SR });
    expect(result.mid).toBeInstanceOf(Float32Array);
    expect(result.side).toBeInstanceOf(Float32Array);
    expect(result.mid.length).toBe(left.length);
    expect(result.side.length).toBe(left.length);
    let maxSide = 0;
    for (let i = 0; i < result.side.length; i++) {
      maxSide = Math.max(maxSide, Math.abs(result.side[i] ?? 0));
    }
    expect(maxSide).toBeLessThan(1e-3);
  });

  it('phase_scope populates summary stats', () => {
    const left = sine(440, 0.1);
    const result = meteringPhaseScope({ left, right: left, sampleRate: SR });
    expect(result.mid.length).toBe(left.length);
    expect(result.side.length).toBe(left.length);
    expect(result.radius.length).toBe(left.length);
    expect(result.angleRad.length).toBe(left.length);
    expect(result.correlation).toBeCloseTo(1.0, 3);
    expect(result.maxRadius).toBeGreaterThan(0);
  });

  it('rejects mismatched left/right lengths', () => {
    const left = sine(440, 0.1);
    const right = sine(440, 0.05);
    expect(() => meteringStereoCorrelation({ left, right, sampleRate: SR })).toThrow();
    expect(() => meteringVectorscope({ left, right, sampleRate: SR })).toThrow();
  });

  it('rejects invalid sample rates', () => {
    const left = sine(440, 0.1);
    expect(() => meteringStereoCorrelation({ left, right: left, sampleRate: 0 })).toThrow();
    expect(() => meteringPhaseScope({ left, right: left, sampleRate: -1 })).toThrow();
  });
});

describe('Spectrum meter wrapper (WASM)', () => {
  beforeAll(async () => {
    await init();
  });

  it('returns nFft/2+1 bins and a peak near the tone frequency', () => {
    const samples = sine(1000, 0.5);
    const result = meteringSpectrum(samples, SR, { nFft: 2048 });
    const expectedBins = 2048 / 2 + 1;
    expect(result.frequencies.length).toBe(expectedBins);
    expect(result.magnitude.length).toBe(expectedBins);
    expect(result.power.length).toBe(expectedBins);
    expect(result.db.length).toBe(expectedBins);
    expect(result.nFft).toBe(2048);
    expect(result.sampleRate).toBe(SR);
    let peakBin = 0;
    let peakMag = -1;
    for (let i = 0; i < result.magnitude.length; i++) {
      const mag = result.magnitude[i] ?? 0;
      if (mag > peakMag) {
        peakMag = mag;
        peakBin = i;
      }
    }
    expect(result.frequencies[peakBin]).toBeCloseTo(1000, -1);
    const expectedPower = (result.magnitude[peakBin] ?? 0) ** 2;
    expect(Math.abs((result.power[peakBin] ?? 0) - expectedPower) / expectedPower).toBeLessThan(
      1e-5,
    );
  });

  it('uses defaults when options are omitted', () => {
    const samples = sine(440, 0.5);
    const result = meteringSpectrum(samples, SR);
    expect(result.nFft).toBe(2048);
    expect(result.frequencies.length).toBe(2048 / 2 + 1);
  });

  it('rejects non-power-of-two nFft', () => {
    const samples = sine(440, 0.1);
    expect(() => meteringSpectrum(samples, SR, { nFft: 1500 })).toThrow();
  });

  it('rejects negative values instead of silently selecting defaults', () => {
    const samples = sine(440, 0.1);
    for (const options of [{ nFft: -1 }, { octaveFraction: -1 }, { dbRef: -1 }, { dbAmin: -1 }]) {
      expect(() => meteringSpectrum(samples, SR, options)).toThrow();
      expect(() => meteringSpectrumFrame(samples, SR, { startSample: 0, ...options })).toThrow();
    }
  });

  // `nFft` reads through the shared range-checked reader rather than a raw
  // narrowing. The two entry points hold their own copy of the read, so each is
  // driven separately.
  const entryPoints: ReadonlyArray<[string, (options: object) => { nFft: number }]> = [
    ['meteringSpectrum', (options) => meteringSpectrum(sine(440, 0.1), SR, options)],
    [
      'meteringSpectrumFrame',
      (options) => meteringSpectrumFrame(sine(440, 0.1), SR, { startSample: 0, ...options }),
    ],
  ];

  for (const [name, run] of entryPoints) {
    it(`${name} refuses a non-finite nFft rather than taking the default`, () => {
      // The discriminating case. A raw narrowing turns NaN into 0, and 0 is this
      // option's spelling of "keep the default", so the call SUCCEEDS on 2048 and
      // reports it as the nFft the caller asked for. Asserting the refusal alone
      // would not separate that from a refusal, so the default run is built here
      // and the accepted outcome is named.
      const byDefault = run({});
      expect(byDefault.nFft).toBe(2048);
      let outcome: number | string;
      try {
        outcome = run({ nFft: Number.NaN }).nFft;
      } catch {
        outcome = 'refused';
      }
      expect(outcome).toBe('refused');
      expect(outcome).not.toBe(byDefault.nFft);
    });

    for (const nFft of [2 ** 31, 2 ** 40, 3e9, 4294967295]) {
      it(`${name} refuses nFft ${nFft} in the option's own domain text`, () => {
        // Out of range, these once reached the framing checks as INT_MAX; the reader now
        // states the member's domain, power of two and range, before any narrowing.
        let message = '';
        try {
          run({ nFft });
        } catch (error) {
          message = (error as Error).message;
        }
        expect(message).toBe(`${name}: nFft must be a power of two in [2, 4194304]`);
      });
    }
    for (const nFft of [1024.5, -2]) {
      it(`${name} refuses nFft ${nFft} in the option's own domain text`, () => {
        expect(() => run({ nFft })).toThrow(
          new RangeError(`${name}: nFft must be a power of two in [2, 4194304]`),
        );
      });
    }
  }
});
