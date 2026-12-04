/**
 * Regression tests for the Node binding's AsyncWorker-backed entry points
 * (analyzeAsync / masterAudioAsync / masterAudioStereoAsync). The async
 * versions move the DSP off the JS event loop; the contract is that they
 * return a Promise that resolves to a result shape identical to the sync
 * version on the same input.
 */

import { describe, expect, it } from 'vitest';
import {
  analyze,
  analyzeAsync,
  isSonareError,
  masterAudio,
  masterAudioAsync,
  masterAudioStereoAsync,
} from '../src/index.js';

const SR = 22050;

function generateSine(freq: number, durationSec: number): Float32Array {
  const n = Math.floor(SR * durationSec);
  const out = new Float32Array(n);
  for (let i = 0; i < n; i++) {
    out[i] = 0.25 * Math.sin((2 * Math.PI * freq * i) / SR);
  }
  return out;
}

describe('Node async API', () => {
  describe('analyzeAsync', () => {
    it('returns a Promise that resolves to the analysis result', async () => {
      const samples = generateSine(440, 2);
      const result = await analyzeAsync(samples, SR);
      expect(result).toBeDefined();
      expect(Number.isFinite(result.bpm)).toBe(true);
      expect(typeof result.key).toBe('object');
    });

    it('resolves to the same shape as the synchronous version', async () => {
      const samples = generateSine(440, 1);
      const [syncResult, asyncResult] = [analyze(samples, SR), await analyzeAsync(samples, SR)];
      expect(Object.keys(asyncResult).sort()).toEqual(Object.keys(syncResult).sort());
      expect(typeof asyncResult.key.root).toBe('number');
      expect(typeof asyncResult.key.mode).toBe('string');
      expect(typeof asyncResult.key.name).toBe('string');
      expect(typeof asyncResult.key.shortName).toBe('string');
      expect(Object.keys(asyncResult.key).sort()).toEqual(Object.keys(syncResult.key).sort());
    });

    it('rejects invalid arguments instead of throwing synchronously', async () => {
      const promise = analyzeAsync(undefined as unknown as Float32Array, SR);
      await expect(promise).rejects.toThrow('analyzeAsync: samples must be a Float32Array');
    });

    it('rejects a bad sample rate or a wrong-typed option without throwing synchronously', async () => {
      // Three distinct failure sites, all of which used to escape as a
      // synchronous throw instead of a rejection: assertSampleRate (TS,
      // unwrapped), and two C++ addon throws that unwind straight past the
      // pending-exception check the async entry point had -- ReadMusicAnalyzeOptions'
      // *Property family reports a wrong-typed OR out-of-range option by C++
      // throw, not by leaving a pending exception. Driven through analyzeAsync
      // itself (not the raw addon), so this is the contract a caller actually sees.
      const samples = generateSine(440, 0.05);
      const cases: Array<[string, () => Promise<unknown>]> = [
        ['bad sample rate', () => analyzeAsync(samples, 0)],
        ['nFft wrong type', () => analyzeAsync(samples, SR, { nFft: 'x' as unknown as number })],
        ['nFft out of range', () => analyzeAsync(samples, SR, { nFft: 2 ** 40 })],
      ];
      for (const [label, run] of cases) {
        let promise: Promise<unknown> | undefined;
        expect(() => {
          promise = run();
        }, `${label} threw synchronously`).not.toThrow();
        expect(promise, label).toBeInstanceOf(Promise);
        await expect(promise, label).rejects.toThrow();
      }
    });

    it('rejects a refused argument as RangeError', async () => {
      let caught: unknown;
      try {
        // A bad hop rather than empty audio or a wrong sample rate: the facade
        // refuses those itself as a RangeError, so they never reach the core to be coded.
        await analyzeAsync(generateSine(440, 0.1), SR, { hopLength: 0 });
      } catch (error) {
        caught = error;
      }
      expect(caught).toBeInstanceOf(RangeError);
      expect(isSonareError(caught)).toBe(false);
      expect((caught as Error).message).toBe(
        'analyzeAsync: hopLength must be an integer in [1, 2147483647]',
      );
    });

    it('forwards MusicAnalyzeOptions to the worker', async () => {
      const rejection = analyzeAsync(generateSine(440, 0.1), SR, { nFft: 1 });
      await expect(rejection).rejects.toBeInstanceOf(RangeError);
      await expect(rejection).rejects.toThrow(
        new RangeError('analyzeAsync: nFft must be an even integer in [2, 524288]'),
      );
    });

    it('does not block the JS event loop while running', async () => {
      const samples = generateSine(440, 5); // a few seconds of input
      let timerFired = false;
      const timer = setTimeout(() => {
        timerFired = true;
      }, 1);
      const result = await analyzeAsync(samples, SR);
      clearTimeout(timer);
      // The timer is set to 1 ms; if the worker thread were running on the JS
      // thread, the timer would not have fired until after the worker returned.
      expect(timerFired).toBe(true);
      expect(result.bpm).toBeGreaterThan(0);
    });
  });

  describe('masterAudioAsync', () => {
    it('mono variant resolves to a mastered MonoChainResult', async () => {
      const samples = generateSine(220, 1);
      const result = await masterAudioAsync(samples, SR, { preset: 'pop' });
      expect(result.samples.length).toBeGreaterThan(0);
      expect(Number.isFinite(result.outputLufs)).toBe(true);
      expect(Array.isArray(result.stages)).toBe(true);
      expect(result.stages.length).toBeGreaterThan(0);
    });

    it('rejects a refused preset as RangeError', async () => {
      let caught: unknown;
      try {
        await masterAudioAsync(generateSine(220, 0.1), SR, { preset: 'not-a-preset' as never });
      } catch (error) {
        caught = error;
      }
      expect(caught).toBeInstanceOf(RangeError);
      expect(isSonareError(caught)).toBe(false);
      expect((caught as Error).message).toMatch(
        /^masterAudioAsync: unknown mastering preset: not-a-preset/,
      );
    });

    it('stereo variant resolves to a mastered StereoChainResult', async () => {
      const left = generateSine(220, 1);
      const right = generateSine(330, 1);
      const result = await masterAudioStereoAsync({ left, right, sampleRate: SR, preset: 'pop' });
      expect(result.left.length).toBe(left.length);
      expect(result.right.length).toBe(right.length);
      expect(Array.isArray(result.stages)).toBe(true);
    });

    it('rejects an unusable override instead of throwing synchronously', async () => {
      // Both async entry points read their overrides document with a reader that
      // reports an unusable value (here an object where the JSON string goes) by throwing into JS. They did not check for
      // that pending exception, so the throw escaped synchronously -- past a
      // caller's `.catch()` -- AND the AsyncWorker was queued anyway, running a
      // full mastering render in the background for a deferred nobody could
      // settle. The public wrappers try/catch, so the contract is asserted
      // against the addon directly, where the defect lives.
      const { addon } = await import('../src/native.js');
      const samples = generateSine(220, 0.05);
      const calls: [string, unknown[]][] = [
        ['masterAudioAsync', ['pop', samples, SR, { 'compressor.ratio': 'loud' }]],
        ['masterAudioStereoAsync', ['pop', samples, samples, SR, { 'compressor.ratio': 'loud' }]],
      ];
      for (const [name, args] of calls) {
        let returned: unknown;
        expect(() => {
          returned = (addon as Record<string, (...a: unknown[]) => unknown>)[name](...args);
        }, `${name} threw synchronously`).not.toThrow();
        expect(returned).toBeInstanceOf(Promise);
        await expect(returned).rejects.toThrow(
          /^masterAudio(?:Stereo)?Async: overridesJson must be a string$/,
        );
      }
    });

    it('rejects with the class, code, reason and text the synchronous native call throws', async () => {
      const { addon } = await import('../src/native.js');
      const raw = addon as Record<string, (...a: unknown[]) => unknown>;
      const samples = generateSine(220, 0.05);
      const nan = samples.slice();
      nan[3] = Number.NaN;
      const view = (error: unknown) => {
        const e = error as Error & { code?: unknown; codeName?: unknown; reason?: unknown };
        return {
          ctor: e?.constructor?.name,
          name: e?.name,
          code: e?.code,
          codeName: e?.codeName,
          reason: e?.reason,
          text: String(e?.message).replace(/^\w+: /, ''),
        };
      };
      const inputs: unknown[][] = [
        ['not-a-preset', samples, SR, undefined],
        ['pop', samples, SR, '{'],
        ['pop', nan, SR, undefined],
      ];
      for (const args of inputs) {
        let thrown: unknown;
        try {
          raw.masterAudio(...args);
        } catch (error) {
          thrown = error;
        }
        expect(thrown).toBeInstanceOf(Error);
        const rejected = await (raw.masterAudioAsync(...args) as Promise<unknown>).catch(
          (error: unknown) => error,
        );
        expect(view(rejected)).toEqual(view(thrown));
      }
    });

    it('shape matches the synchronous version on the same input', async () => {
      const samples = generateSine(220, 0.5);
      const [syncResult, asyncResult] = [
        masterAudio(samples, SR, { preset: 'pop' }),
        await masterAudioAsync(samples, SR, { preset: 'pop' }),
      ];
      expect(Object.keys(asyncResult).sort()).toEqual(Object.keys(syncResult).sort());
    });
  });
});
