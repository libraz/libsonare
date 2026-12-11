/**
 * An audio clip's fade window: segments of one logical clip share a clip-wide fade, and a bad
 * window is refused under the caller's names.
 */

import { beforeAll, describe, expect, it } from 'vitest';
import { init, RealtimeEngine } from '../dist/index.js';
import { type ArgumentRefusalClass, expectRefusalOf } from './_helpers';

const SAMPLE_RATE = 48000;
const TOTAL = 102000;
const SPLIT = 24000;
const FADE = 96000;
const MAX_BLOCK = 128;

type Clip = Parameters<RealtimeEngine['setClips']>[0][number];

const dc = (frames: number): Float32Array[] => [
  new Float32Array(frames).fill(1),
  new Float32Array(frames).fill(1),
];

/** Renders the clips from the timeline start and returns the left plane. */
const render = (clips: Clip[], frames: number): Float32Array => {
  const engine = new RealtimeEngine({ sampleRate: SAMPLE_RATE, maxBlockSize: MAX_BLOCK });
  try {
    engine.setTempo(120);
    engine.setClips(clips);
    engine.seekSample(0);
    return engine.renderOffline({
      channels: [new Float32Array(frames), new Float32Array(frames)],
      blockSize: MAX_BLOCK,
    })[0];
  } finally {
    engine.destroy();
  }
};

/** Timeline position of `sample`, in quarter notes at 120 BPM. */
const ppq = (sample: number): number => (sample / SAMPLE_RATE) * 2;

describe('engine clip fade window', () => {
  beforeAll(async () => {
    await init();
  });

  it('segments sharing a window fade as one clip', () => {
    const plain = render([{ id: 1, channels: dc(TOTAL), startPpq: 0 }], TOTAL);
    const whole = render([{ id: 1, channels: dc(TOTAL), startPpq: 0, fadeInSamples: FADE }], TOTAL);
    const segments = render(
      [
        {
          id: 1,
          channels: dc(SPLIT),
          startPpq: 0,
          fadeInSamples: FADE,
          fadeReferenceLengthSamples: TOTAL,
          fadeReferenceOffsetSamples: 0,
        },
        {
          id: 2,
          channels: dc(TOTAL - SPLIT),
          startPpq: ppq(SPLIT),
          fadeInSamples: FADE,
          fadeReferenceLengthSamples: TOTAL,
          fadeReferenceOffsetSamples: SPLIT,
        },
      ],
      TOTAL,
    );
    const gain = (data: Float32Array, at: number): number => data[at] / plain[at];
    expect(gain(segments, 12000)).toBeCloseTo(0.125, 4);
    expect(gain(segments, 24000)).toBeCloseTo(0.25, 4);
    for (let i = 0; i < TOTAL; i += 1) {
      expect(Math.abs(segments[i] - whole[i])).toBeLessThan(1e-6);
    }
  });

  describe('refusals', () => {
    const refusal = (extra: Partial<Clip>, kind: ArgumentRefusalClass = RangeError): Error => {
      const engine = new RealtimeEngine({ sampleRate: SAMPLE_RATE, maxBlockSize: MAX_BLOCK });
      try {
        const clips = [{ id: 1, channels: dc(1000), startPpq: 0, ...extra }] as Clip[];
        return expectRefusalOf(() => engine.setClips(clips), kind);
      } finally {
        engine.destroy();
      }
    };

    it('refuses a negative offset', () => {
      const error = refusal({ fadeReferenceOffsetSamples: -1, fadeReferenceLengthSamples: 2000 });
      expect(error.message).toContain('clips[0].fadeReferenceOffsetSamples');
    });

    it('refuses a negative window', () => {
      const error = refusal({ fadeReferenceLengthSamples: -1 });
      expect(error.message).toContain('clips[0].fadeReferenceLengthSamples');
    });

    it('refuses a typed window of 0', () => {
      const error = refusal({ fadeReferenceLengthSamples: 0 });
      expect(error.message).toBe(
        'RealtimeEngine.setClips: clips[0].fadeReferenceLengthSamples must be an integer of at least 1',
      );
    });

    it('refuses an offset without a window', () => {
      const error = refusal({ fadeReferenceOffsetSamples: 5 });
      expect(error.message).toBe(
        'RealtimeEngine.setClips: clips[0].fadeReferenceOffsetSamples must be 0 unless clips[0].fadeReferenceLengthSamples is positive',
      );
    });

    it('refuses a clip running past its window', () => {
      const error = refusal({ fadeReferenceOffsetSamples: 1500, fadeReferenceLengthSamples: 2000 });
      expect(error.message).toContain("plus the clip's playback length must be at most");
    });

    it('refuses a string as a TypeError', () => {
      refusal({ fadeReferenceLengthSamples: '2000' as unknown as number }, TypeError);
    });
  });
});
