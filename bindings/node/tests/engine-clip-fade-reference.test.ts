/**
 * Clips sharing one fade window play as one clip-wide fade: segments carrying
 * the same fades and window length and their own offset inside it render as the
 * single clip they were cut from.
 */

import { describe, expect, it } from 'vitest';
import { type EngineClip, RealtimeEngine } from '../src/index.js';

const SAMPLE_RATE = 48000;
const BEAT = 24000;
const TOTAL = 102000;
const FADE_IN = 96000;

function source(frames: number): Float32Array {
  return new Float32Array(frames).fill(1);
}

function segment(id: number, extra: Partial<EngineClip>): EngineClip {
  return {
    id,
    channels: [source(TOTAL), source(TOTAL)],
    startPpq: 0,
    ...extra,
  };
}

function render(clips: EngineClip[]): Float32Array {
  const engine = new RealtimeEngine({ sampleRate: SAMPLE_RATE, maxBlockSize: 128 });
  try {
    engine.setTempo(120);
    engine.setClips(clips);
    engine.play();
    return engine.renderOffline({
      channels: [new Float32Array(TOTAL), new Float32Array(TOTAL)],
      blockSize: 128,
    })[0];
  } finally {
    engine.destroy();
  }
}

const UNFADED = render([segment(1, { lengthSamples: TOTAL })]);

function gains(out: Float32Array): Float32Array {
  return out.map((v, i) => v / UNFADED[i]);
}

function segments(): EngineClip[] {
  return [
    segment(1, {
      startPpq: 0,
      lengthSamples: BEAT,
      fadeInSamples: FADE_IN,
      fadeReferenceOffsetSamples: 0,
      fadeReferenceLengthSamples: TOTAL,
    }),
    segment(2, {
      startPpq: 1,
      clipOffsetSamples: BEAT,
      lengthSamples: TOTAL - BEAT,
      fadeInSamples: FADE_IN,
      fadeReferenceOffsetSamples: BEAT,
      fadeReferenceLengthSamples: TOTAL,
    }),
  ];
}

function refusal(call: () => void): unknown {
  try {
    call();
  } catch (thrown) {
    return thrown;
  }
  return undefined;
}

function engineCall(call: (engine: RealtimeEngine) => void): unknown {
  const engine = new RealtimeEngine({ sampleRate: SAMPLE_RATE, maxBlockSize: 128 });
  try {
    return refusal(() => call(engine));
  } finally {
    engine.destroy();
  }
}

const base = (extra: Record<string, unknown>): EngineClip =>
  segment(1, { lengthSamples: BEAT, ...extra } as Partial<EngineClip>);

describe('clip-wide fade window', () => {
  it('fades two segments as the one clip they were cut from', () => {
    const split = gains(render(segments()));
    expect(split[12000]).toBeCloseTo(0.125, 3);
    expect(Math.abs(split[12000] / 0.125 - 1)).toBeLessThan(1e-4);
    expect(Math.abs(split[24000] / 0.25 - 1)).toBeLessThan(1e-4);
    const whole = gains(render([segment(1, { lengthSamples: TOTAL, fadeInSamples: FADE_IN })]));
    for (let i = 0; i < TOTAL; i++) {
      expect(Math.abs(split[i] - whole[i]), `frame ${i}`).toBeLessThan(1e-6);
    }
  });

  it('refuses a bad offset or window on setClips as RangeError', () => {
    const cases: Array<[Record<string, unknown>, string | undefined]> = [
      [{ fadeReferenceOffsetSamples: -1, fadeReferenceLengthSamples: TOTAL }, undefined],
      [{ fadeReferenceLengthSamples: -1 }, undefined],
      [
        { fadeReferenceLengthSamples: 0 },
        'clips[0].fadeReferenceLengthSamples must be an integer of at least 1',
      ],
      [
        { fadeReferenceOffsetSamples: 5 },
        'clips[0].fadeReferenceOffsetSamples must be 0 unless clips[0].fadeReferenceLengthSamples is positive',
      ],
      [
        { fadeReferenceOffsetSamples: TOTAL, fadeReferenceLengthSamples: TOTAL },
        "plus the clip's playback length must be at most",
      ],
      [{ fadeReferenceLengthSamples: 1.5 }, undefined],
    ];
    for (const [extra, text] of cases) {
      const error = engineCall((engine) => engine.setClips([base(extra)]));
      expect(error, JSON.stringify(extra)).toBeInstanceOf(RangeError);
      if (text !== undefined) {
        expect((error as Error).message).toContain(text);
      }
    }
  });

  it('refuses a bad offset or window on upsertClip as RangeError', () => {
    const error = engineCall((engine) =>
      engine.upsertClip(base({ fadeReferenceLengthSamples: 0 })),
    );
    expect(error).toBeInstanceOf(RangeError);
    expect((error as Error).message).toContain(
      'clip.fadeReferenceLengthSamples must be an integer of at least 1',
    );
    const negative = engineCall((engine) =>
      engine.upsertClip(
        base({ fadeReferenceOffsetSamples: -1, fadeReferenceLengthSamples: TOTAL }),
      ),
    );
    expect(negative).toBeInstanceOf(RangeError);
  });

  it('refuses a wrong-typed window as TypeError', () => {
    const error = engineCall((engine) =>
      engine.setClips([base({ fadeReferenceLengthSamples: 'long' })]),
    );
    expect(error).toBeInstanceOf(TypeError);
  });
});
