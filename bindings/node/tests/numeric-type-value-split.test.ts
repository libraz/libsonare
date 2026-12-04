/**
 * A wrong-typed number is refused by its type alone ("must be an integer" /
 * "must be a number", TypeError); a number of the right type outside the domain
 * is refused with the domain stated (RangeError).
 */

import { describe, expect, it } from 'vitest';
import * as sonare from '../src/index.js';
import {
  assertFiniteScalar,
  assertInt64,
  assertIntegerValue,
  assertPitchClass,
  assertSampleRate,
  assertU7,
} from '../src/validation.js';

function caught(call: () => unknown): Error {
  try {
    call();
  } catch (error) {
    return error as Error;
  }
  throw new Error('expected the call to throw');
}

function refusal(call: () => unknown): { errorClass: string; message: string } {
  const error = caught(call);
  return { errorClass: error.constructor.name, message: error.message };
}

describe('the shared numeric readers split the type cause from the value cause', () => {
  it('a sample rate', () => {
    expect(refusal(() => assertSampleRate('22050'))).toEqual({
      errorClass: 'TypeError',
      message: 'sampleRate must be an integer',
    });
    for (const value of [22050.5, 4000, 400000, Number.NaN]) {
      expect(refusal(() => assertSampleRate(value))).toEqual({
        errorClass: 'RangeError',
        message: 'sampleRate must be an integer in [8000, 384000]',
      });
    }
  });

  it('a bounded integer', () => {
    expect(refusal(() => assertU7('5' as never, 'data1'))).toEqual({
      errorClass: 'TypeError',
      message: 'data1 must be an integer',
    });
    expect(refusal(() => assertU7(5.5, 'data1'))).toEqual({
      errorClass: 'RangeError',
      message: 'data1 must be an integer in [0, 127]',
    });
  });

  it('an integer whose domain is the native int', () => {
    expect(refusal(() => assertIntegerValue(true, 'sourcePort'))).toEqual({
      errorClass: 'TypeError',
      message: 'sourcePort must be an integer',
    });
    expect(refusal(() => assertIntegerValue(512.5, 'sourcePort'))).toEqual({
      errorClass: 'RangeError',
      message: 'sourcePort must be an integer in [-2147483648, 2147483647]',
    });
  });

  it('a 64-bit integer and a pitch class', () => {
    expect(refusal(() => assertInt64('1' as never, 'seed'))).toEqual({
      errorClass: 'TypeError',
      message: 'seed must be an integer',
    });
    expect(refusal(() => assertInt64(2 ** 53, 'seed'))).toEqual({
      errorClass: 'RangeError',
      message: 'seed must be an integer in [-9007199254740991, 9007199254740991]',
    });
    expect(refusal(() => assertPitchClass('C', 'keyRoot'))).toEqual({
      errorClass: 'TypeError',
      message: 'keyRoot must be an integer',
    });
  });

  it('a finite scalar', () => {
    expect(refusal(() => assertFiniteScalar('1' as never, 'frameRate'))).toEqual({
      errorClass: 'TypeError',
      message: 'frameRate must be a number',
    });
    expect(refusal(() => assertFiniteScalar(Number.POSITIVE_INFINITY, 'frameRate'))).toEqual({
      errorClass: 'RangeError',
      message: 'frameRate must be finite',
    });
  });

  it('reaches a caller through the entry prefix', () => {
    const samples = new Float32Array(2048);
    expect(refusal(() => sonare.detectBpm({ samples, sampleRate: '22050' as never }))).toEqual({
      errorClass: 'TypeError',
      message: 'detectBpm: sampleRate must be an integer',
    });
    expect(refusal(() => sonare.detectBpm({ samples, sampleRate: 22050.5 }))).toEqual({
      errorClass: 'RangeError',
      message: 'detectBpm: sampleRate must be an integer in [8000, 384000]',
    });
  });
});
