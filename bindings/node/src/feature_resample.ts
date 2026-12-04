import { refuseType, withEntry } from './internal/entry.js';
import { addon } from './native.js';
import { assertAudioSamples, assertIntegerType, requestObject } from './validation.js';

/** Inputs for {@link resample}. */
export interface ResampleRequest {
  /** Mono audio to resample. */
  samples: Float32Array;
  /** Sample rate of `samples` in Hz. */
  sampleRate: number;
  /** Sample rate to resample to, in Hz. */
  targetSampleRate: number;
}

/**
 * Resample mono audio to another sample rate. An empty input returns an empty array.
 *
 * @throws TypeError for a wrong-typed argument, an omitted rate, or an argument
 *   after a request object; RangeError for a rate that is not an integer or lies outside the
 *   supported range.
 */
export function resample(request: ResampleRequest): Float32Array;
export function resample(
  samples: Float32Array,
  sampleRate: number,
  targetSampleRate: number,
): Float32Array;
export function resample(...args: unknown[]): Float32Array {
  return withEntry('resample', () => {
    const [first, sampleRate, targetSampleRate] = args;
    let request: ResampleRequest;
    if (first instanceof Float32Array) {
      if (args.length > 3) {
        throw refuseType('expected (samples, sampleRate, targetSampleRate)');
      }
      request = { samples: first, sampleRate, targetSampleRate } as ResampleRequest;
    } else {
      if (args.length > 1) {
        throw refuseType('unexpected argument after the request object');
      }
      request = requestObject('resample', first as ResampleRequest);
    }
    // Type only: an empty buffer converts to an empty one, and the rates' domain and non-finite
    // samples are refused natively.
    assertAudioSamples(request.samples, { scanFinite: false }, 'samples', true);
    assertIntegerType(request.sampleRate, 'sampleRate');
    assertIntegerType(request.targetSampleRate, 'targetSampleRate');
    return addon.resample(request.samples, request.sampleRate, request.targetSampleRate);
  });
}
