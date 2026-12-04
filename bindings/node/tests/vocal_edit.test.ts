import { describe, expect, expectTypeOf, it, vi } from 'vitest';
import {
  capabilities,
  createVocalEditSession,
  ErrorCode,
  restoreVocalEditSession,
  type VocalCreateRequest,
  type VocalEditSession,
  type VocalNoteEdit,
  vocalEditAbiVersion,
} from '../src/index.js';
import { copyCount } from '../src/internal/core_tokens.js';
import { addon } from '../src/native.js';

const SAMPLE_RATE = 16000;
const FRAME_LENGTH = 256;
const HOP_LENGTH = 128;
const SAMPLE_COUNT = 4096;

function sine(): Float32Array {
  const samples = new Float32Array(SAMPLE_COUNT);
  for (let i = 0; i < samples.length; ++i) {
    samples[i] = 0.25 * Math.sin((2 * Math.PI * 440 * i) / SAMPLE_RATE);
  }
  return samples;
}

function suppliedAnalysis(): { f0Hz: Float32Array; voiced: Uint8Array } {
  const count = Math.ceil(SAMPLE_COUNT / HOP_LENGTH) + 1;
  return { f0Hz: new Float32Array(count).fill(440), voiced: new Uint8Array(count).fill(1) };
}

function request(samples = sine()): VocalCreateRequest {
  const analysis = suppliedAnalysis();
  return {
    samples,
    sampleRate: SAMPLE_RATE,
    frameLengthSamples: FRAME_LENGTH,
    hopLengthSamples: HOP_LENGTH,
    analysis: {
      frameOriginSample: 0,
      samplesPerFrame: HOP_LENGTH,
      frameLengthSamples: FRAME_LENGTH,
      f0Hz: analysis.f0Hz,
      voiced: analysis.voiced,
      algorithmId: 'libsonare.pyin',
      algorithmVersion: 1,
    },
  };
}

/**
 * Where the analysis digest and the amplitude block sit in persisted state bytes: the digest
 * (32 bytes) and a u64 frame count precede the f0 plane, and the amplitude plane follows it.
 */
function analysisOffsets(state: Uint8Array): { digestAt: number; amplitudeAt: number } {
  const f0 = suppliedAnalysis().f0Hz;
  const at = Buffer.from(state).indexOf(Buffer.from(f0.buffer, f0.byteOffset, f0.byteLength));
  expect(at).toBeGreaterThan(40);
  return { digestAt: at - 8 - 32, amplitudeAt: at + f0.byteLength };
}

function identityEdit(note?: {
  sourceStartSample: number;
  sourceEndSample: number;
}): VocalNoteEdit {
  return {
    pitch: {
      target: { mode: 'none' },
      amount: 0,
      speedMs: 0,
      maxCorrectionSemitones: 12,
      transposeSemitones: 0,
      driftScale: 1,
      vibratoScale: 1,
    },
    destinationStartSample: note?.sourceStartSample ?? 0,
    destinationLengthSamples:
      note === undefined ? 0 : note.sourceEndSample - note.sourceStartSample,
    gainDb: 0,
    muted: false,
    amplitudeEnvelope: [],
    formant: { mode: 'preserve', shiftSemitones: 0 },
  };
}

function create(): VocalEditSession {
  return createVocalEditSession(request());
}

describe('Node vocal edit facade', () => {
  it('keeps the exported session state shape as a byte array', () => {
    // @ts-expect-error The state wrapper type is not part of the public API.
    expectTypeOf<import('../src/index.js').VocalStateBytes>().toBeNever();
    expectTypeOf<ReturnType<VocalEditSession['exportState']>>().toEqualTypeOf<Uint8Array>();
  });

  it('reports the linked vocal-edit surface and its ABI version', () => {
    expect(capabilities().features.vocalEdit).toBe(true);
    expect(Number.isInteger(vocalEditAbiVersion())).toBe(true);
    expect(vocalEditAbiVersion() ?? 0).toBeGreaterThan(0);
  });

  it('keeps the vocal-edit feature flag at module scope only', () => {
    const session = createVocalEditSession(request());
    try {
      const features = capabilities().features;
      expect(Object.hasOwn(features, 'vocalEdit')).toBe(true);
      expect(features.vocalEdit).toBe(true);
      const result = session.capabilities();
      expect(Object.hasOwn(result, 'vocalEdit')).toBe(false);
      expect(Object.hasOwn(result, 'abiVersion')).toBe(true);
      expect(typeof result.abiVersion).toBe('number');
    } finally {
      session.destroy();
    }
  });

  it('decodes native note and render counts and preserves the Node envelope array', () => {
    const input = request();
    const native = addon.createVocalEditSession(input);
    const session = createVocalEditSession(input);
    const range = { startSample: 64, endSample: 320 };
    const snapshot = session.captureRenderSnapshot();
    const nativeSnapshot = native.captureRenderSnapshot();
    try {
      const note = session.notes().notes[0];
      const nativeNotes = native.notes();
      const nativeNote = nativeNotes.notes[0];
      expect(nativeNote).toBeDefined();
      expect(note).toBeDefined();
      for (const key of ['analysisFrameStart', 'analysisFrameEnd'] as const) {
        expect(Object.hasOwn(nativeNote, key)).toBe(true);
        expect(typeof nativeNote[key]).toBe('string');
        expect(Object.hasOwn(note, key)).toBe(true);
        expect(typeof note[key]).toBe('number');
        expect(Number.isSafeInteger(note[key])).toBe(true);
        expect(String(note[key])).toBe(nativeNote[key]);
      }
      expect(note.analysisFrameEnd).toBeGreaterThan(note.analysisFrameStart);
      expect(Object.hasOwn(nativeNote.edit, 'amplitudeEnvelope')).toBe(true);
      expect(nativeNote.edit.amplitudeEnvelope).toBeInstanceOf(Array);
      expect(note.edit.amplitudeEnvelope).toEqual(nativeNote.edit.amplitudeEnvelope);

      const result = snapshot.render({ range });
      const nativeResult = nativeSnapshot.render(range);
      expect(result.samples).toBeInstanceOf(Float32Array);
      for (const key of ['cacheHitUnits', 'dryPassedFrames', 'limitedCorrectionFrames'] as const) {
        expect(Object.hasOwn(nativeResult, key)).toBe(true);
        expect(typeof nativeResult[key]).toBe('string');
        expect(Object.hasOwn(result, key)).toBe(true);
        expect(typeof result[key]).toBe('number');
        expect(Number.isSafeInteger(result[key])).toBe(true);
        expect(String(result[key])).toBe(nativeResult[key]);
      }

      const badNotes = vi.spyOn(Object.getPrototypeOf(native), 'notes').mockReturnValue({
        ...nativeNotes,
        notes: [{ ...nativeNote, analysisFrameStart: '1e2' }, ...nativeNotes.notes.slice(1)],
      });
      const badRender = vi
        .spyOn(Object.getPrototypeOf(nativeSnapshot), 'render')
        .mockReturnValue({ ...nativeResult, cacheHitUnits: '9007199254740992' });
      try {
        expect(() => session.notes()).toThrow(
          expect.objectContaining({
            code: ErrorCode.InvalidFormat,
            message: expect.stringContaining('analysisFrameStart'),
          }),
        );
        expect(() => snapshot.render({ range })).toThrow(
          expect.objectContaining({
            code: ErrorCode.InvalidFormat,
            message: expect.stringContaining('cacheHitUnits'),
          }),
        );
      } finally {
        badRender.mockRestore();
        badNotes.mockRestore();
      }
    } finally {
      nativeSnapshot.destroy();
      snapshot.destroy();
      session.destroy();
      native.destroy();
    }
  });

  it('refuses unreadable native count values as InvalidFormat', () => {
    expect(copyCount('0', 'cacheHitUnits')).toBe(0);
    expect(copyCount('9007199254740991', 'cacheHitUnits')).toBe(Number.MAX_SAFE_INTEGER);
    for (const value of [undefined, 1, '', '-1', '01', '1e2', '1.5', '9007199254740992']) {
      expect(() => copyCount(value, 'cacheHitUnits')).toThrow(
        expect.objectContaining({ code: ErrorCode.InvalidFormat }),
      );
    }
  });

  it('copies source and supplied analysis before returning the session', () => {
    const source = sine();
    const original = source[0];
    const input = request(source);
    const firstF0 = input.analysis?.f0Hz[0] ?? 0;
    const session = createVocalEditSession(input);
    source[0] = 0.9;
    input.analysis?.f0Hz.fill(220);
    try {
      expect(session.analysis().f0Hz[0]).toBe(firstF0);
      expect(source[0]).not.toBe(original);
      expect(session.analysis().sourceLengthSamples).toBe(SAMPLE_COUNT);
    } finally {
      session.destroy();
    }
  });

  it('returns copies of note and analysis arrays and decimal uint64 tokens', () => {
    const session = create();
    try {
      const first = session.notes();
      const second = session.notes();
      expect(first).not.toBe(second);
      expect(session.token.revision).toMatch(/^\d+$/);
      const analysis = session.analysis();
      analysis.f0Hz[0] = 220;
      expect(session.analysis().f0Hz[0]).toBe(440);
      if (first.notes.length !== 0) {
        first.notes[0].amplitude[0] = 0;
        expect(session.notes().notes[0].amplitude[0]).not.toBe(0);
      }
    } finally {
      session.destroy();
    }
  });

  it('keeps authoritative analysis settings ahead of create defaults', () => {
    const input = request();
    const analysis = input.analysis;
    if (analysis === undefined) {
      throw new Error('test request must include analysis');
    }
    Object.assign(input, {
      fminHz: 80,
      fmaxHz: 2000,
      yinThreshold: 0.15,
      voicedThreshold: 0.35,
      centered: true,
      segmentationThresholdCents: 90,
      minNoteMs: 45,
      referenceHz: 440,
    });
    input.analysis = {
      ...analysis,
      fminHz: 120,
      fmaxHz: 1800,
      yinThreshold: 0.23,
      voicedThreshold: 0.7,
      centered: false,
      segmentationThresholdCents: 37,
      minNoteMs: 21,
      referenceHz: 442,
    };
    const session = createVocalEditSession(input);
    try {
      expect(session.analysis()).toMatchObject({
        fminHz: 120,
        fmaxHz: 1800,
        yinThreshold: 0.23,
        voicedThreshold: 0.7,
        centered: false,
        segmentationThresholdCents: 37,
        minNoteMs: 21,
        referenceHz: 442,
      });
    } finally {
      session.destroy();
    }
  });

  it('rejects NUL bytes in a supplied analysis algorithm id', () => {
    const input = request();
    if (input.analysis === undefined) {
      throw new Error('test request must include analysis');
    }
    input.analysis = { ...input.analysis, algorithmId: 'host\0suffix' };
    expect(() => createVocalEditSession(input)).toThrow(RangeError);
  });

  it('returns amplitude envelopes as ordinary arrays after a committed edit', () => {
    const session = create();
    try {
      const note = session.notes().notes[0];
      expect(note).toBeDefined();
      const draft = session.beginEdit();
      const envelope = [0.25, 0.5, 0.75];
      draft.apply({
        expectedGeneration: draft.token.generation,
        operations: [
          {
            kind: 'setEdit',
            noteId: note.id,
            edit: { ...identityEdit(note), amplitudeEnvelope: envelope },
          },
        ],
      });
      draft.commit();
      // A later call names the act that ended the draft, not a destroy().
      expect(() => draft.notes()).toThrow(
        /^VocalEditDraft\.notes: VocalEditDraft has been committed$/,
      );
      const result = session.notes().notes.find((candidate) => candidate.id === note.id);
      expect(result).toBeDefined();
      expect(Array.isArray(result?.edit.amplitudeEnvelope)).toBe(true);
      expect(result?.edit.amplitudeEnvelope).toEqual(envelope);
      expect(result?.edit.amplitudeEnvelope.concat([1])).toEqual([...envelope, 1]);
    } finally {
      session.destroy();
    }
  });

  it('reads the output length as a getter', () => {
    const session = create();
    const snapshot = session.captureRenderSnapshot();
    try {
      for (const owner of [session, snapshot]) {
        const descriptor = Object.getOwnPropertyDescriptor(
          Object.getPrototypeOf(Object.getPrototypeOf(owner)),
          'outputLengthSamples',
        );
        expect(typeof descriptor?.get).toBe('function');
      }
    } finally {
      snapshot.destroy();
      session.destroy();
    }
  });

  it('exposes destination length and history state and defaults a snapshot to the full output', () => {
    const session = create();
    const snapshot = session.captureRenderSnapshot();
    try {
      expect(session.outputLengthSamples).toBe(SAMPLE_COUNT);
      expect(session.history()).toEqual({ canUndo: false, canRedo: false });
      expect(snapshot.outputLengthSamples).toBe(SAMPLE_COUNT);
      expect(snapshot.render({}).samples.length).toBe(SAMPLE_COUNT);
    } finally {
      snapshot.destroy();
      session.destroy();
    }
  });

  it('applies a piano-roll center target through one draft transaction', () => {
    const session = create();
    try {
      const note = session.notes().notes[0];
      expect(note).toBeDefined();
      const draft = session.beginEdit({ expectedRevision: session.revision });
      const edit = identityEdit(note);
      edit.pitch = { ...edit.pitch, target: { mode: 'center', midi: 69 }, amount: 1 };
      const generation = draft.token.generation;
      const result = draft.apply({
        expectedGeneration: generation,
        operations: [{ kind: 'setEdit', noteId: note.id, edit }],
      });
      expect(result.token.generation).not.toBe(generation);
      const evaluation = draft.evaluatePitch(note.id);
      expect(evaluation.hasTarget.some((value) => value === 1)).toBe(true);
      draft.cancel();
    } finally {
      session.destroy();
    }
  });

  it('applies an adjacent-note transition through the tagged operation parser', () => {
    const input = request();
    const f0Hz = new Float32Array(input.analysis?.f0Hz ?? []);
    for (let frame = Math.floor(f0Hz.length / 2); frame < f0Hz.length; ++frame) {
      f0Hz[frame] = 523.2511;
    }
    const analysis = input.analysis;
    if (analysis === undefined) {
      throw new Error('test request must include analysis');
    }
    input.analysis = { ...analysis, f0Hz };
    const session = createVocalEditSession(input);
    try {
      const notes = session.notes().notes;
      expect(notes).toHaveLength(2);
      const draft = session.beginEdit();
      const omittedCurve = () =>
        draft.apply({
          expectedGeneration: draft.token.generation,
          operations: [
            {
              kind: 'setTransition',
              transition: {
                leftNoteId: notes[0].id,
                rightNoteId: notes[1].id,
                leftWindowSamples: 0,
                rightWindowSamples: 0,
                strength: 0,
              },
            } as never,
          ],
        });
      expect(omittedCurve).toThrow(TypeError);
      expect(omittedCurve).toThrow('transition.curve must be a string');
      const result = draft.apply({
        expectedGeneration: draft.token.generation,
        operations: [
          {
            kind: 'setTransition',
            transition: {
              leftNoteId: notes[0].id,
              rightNoteId: notes[1].id,
              leftWindowSamples: 128,
              rightWindowSamples: 128,
              strength: 0.5,
              curve: 'smoothstep',
            },
          },
        ],
      });
      expect(result.dirtyRanges.length).toBeGreaterThan(0);
      expect(draft.notes().transitions).toHaveLength(1);
      draft.cancel();
    } finally {
      session.destroy();
    }
  });

  it('rejects a stale draft generation without changing committed state', () => {
    const session = create();
    try {
      const note = session.notes().notes[0];
      const draft = session.beginEdit();
      let error: unknown;
      try {
        draft.apply({
          expectedGeneration: '999999999999999999',
          operations: [{ kind: 'reset', noteIds: [note.id] }],
        });
      } catch (caught) {
        error = caught;
      }
      expect(error).toMatchObject({
        detail: {
          reason: 'revisionConflict',
          field: 'expectedGeneration',
          expectedText: '999999999999999999',
          actualText: '1',
        },
      });
      expect(session.token.revision).toBe('0');
      draft.cancel();
    } finally {
      session.destroy();
    }
  });

  it('renders an exact requested range and retains the snapshot after session disposal', async () => {
    const session = create();
    const snapshot = session.captureRenderSnapshot();
    session.destroy();
    try {
      const range = { startSample: 64, endSample: 320 };
      const sync = snapshot.render({ range, requestId: '184467440737095516' });
      const asyncResult = await snapshot.renderAsync({ range, requestId: '184467440737095516' });
      expect(sync.samples.length).toBe(range.endSample - range.startSample);
      expect(asyncResult.samples).toEqual(sync.samples);
      expect(asyncResult.token.profileId).toBe(1);
      expect(asyncResult.token.requestId).toBe('184467440737095516');
    } finally {
      snapshot.destroy();
    }
  });

  it('cancels an asynchronous render on the worker and rejects with vocal detail', async () => {
    const session = createVocalEditSession({ ...request(), outputLengthSamples: 2_000_000 });
    const snapshot = session.captureRenderSnapshot();
    const controller = new AbortController();
    try {
      const render = snapshot.renderAsync({ signal: controller.signal });
      controller.abort();
      await expect(render).rejects.toMatchObject({
        code: ErrorCode.Cancelled,
        detail: { reason: 'cancelled', field: 'render' },
      });
    } finally {
      snapshot.destroy();
      session.destroy();
    }
  });

  it('rejects renderAsync failures instead of throwing, and queues no worker for them', async () => {
    const session = createVocalEditSession(request());
    const snapshot = session.captureRenderSnapshot();
    try {
      let promise: Promise<unknown> | undefined;
      expect(() => {
        promise = snapshot.renderAsync({ range: { startSample: -1 } });
      }).not.toThrow();
      await expect(promise).rejects.toBeInstanceOf(RangeError);
    } finally {
      snapshot.destroy();
      session.destroy();
    }
    let lifecycle: Promise<unknown> | undefined;
    expect(() => {
      lifecycle = snapshot.renderAsync({});
    }).not.toThrow();
    await expect(lifecycle).rejects.toMatchObject({ code: ErrorCode.InvalidState });
  });

  it('refuses an already-aborted signal on renderAsync as Cancelled', async () => {
    const session = createVocalEditSession(request());
    const snapshot = session.captureRenderSnapshot();
    try {
      await expect(snapshot.renderAsync({ signal: AbortSignal.abort() })).rejects.toMatchObject({
        code: ErrorCode.Cancelled,
      });
    } finally {
      snapshot.destroy();
      session.destroy();
    }
  });

  it('polls a synchronous cancel hook on render', () => {
    const session = createVocalEditSession(request());
    const snapshot = session.captureRenderSnapshot();
    try {
      const range = { startSample: 0, endSample: 256 };
      let polls = 0;
      const hooked = snapshot.render({
        range,
        cancel: () => {
          polls += 1;
          return false;
        },
      });
      expect(polls).toBeGreaterThan(0);
      expect(hooked.samples).toEqual(snapshot.render({ range }).samples);
      expect(() => snapshot.render({ range, cancel: () => true })).toThrow(
        expect.objectContaining({ code: ErrorCode.Cancelled }),
      );
      expect(() => snapshot.render({ range, cancel: true as unknown as () => boolean })).toThrow(
        TypeError,
      );
    } finally {
      snapshot.destroy();
      session.destroy();
    }
  });

  it('keeps a successful render settled when abort-listener cleanup throws', async () => {
    const session = createVocalEditSession({ ...request(), limits: { maxRenderJobs: 1 } });
    const snapshot = session.captureRenderSnapshot();
    const signal = {
      aborted: false,
      addEventListener: () => undefined,
      removeEventListener: () => {
        throw new Error('removeEventListener failed');
      },
    } as unknown as AbortSignal;
    try {
      await expect(
        snapshot.renderAsync({
          range: { startSample: 0, endSample: 256 },
          signal,
        }),
      ).resolves.toMatchObject({ samples: expect.any(Float32Array) });
      await expect(
        snapshot.renderAsync({ range: { startSample: 0, endSample: 256 } }),
      ).resolves.toMatchObject({ samples: expect.any(Float32Array) });
    } finally {
      snapshot.destroy();
      session.destroy();
    }
  });

  it('refuses an undeclared request or range key on every render entry', async () => {
    const session = createVocalEditSession(request());
    const snapshot = session.captureRenderSnapshot();
    type Loose = Parameters<typeof snapshot.render>[0];
    const misspelledRange = { range: { start: 100, end: 200 } } as unknown as Loose;
    const unknownTop = { rang: { startSample: 0 } } as unknown as Loose;
    try {
      for (const [entry, call] of [
        ['render', (r: Loose) => snapshot.render(r)],
        ['beginRenderJob', (r: Loose) => snapshot.beginRenderJob(r)],
      ] as const) {
        expect(() => call(misspelledRange)).toThrow(
          new TypeError(
            `VocalRenderSnapshot.${entry}: unknown key range.start (expected endSample, endSec, startSample, startSec)`,
          ),
        );
        expect(() => call(unknownTop)).toThrow(TypeError);
        expect(() => call(unknownTop)).toThrow(/unknown key rang /);
        expect(() => call(undefined as unknown as Loose)).toThrow(
          new TypeError(`VocalRenderSnapshot.${entry}: request must be an object`),
        );
        expect(() => call({ range: 5 } as unknown as Loose)).toThrow(
          new TypeError(`VocalRenderSnapshot.${entry}: range must be an object`),
        );
      }
      expect(() => snapshot.beginRenderJob({ cancel: () => false } as unknown as Loose)).toThrow(
        /unknown key cancel \(expected range, requestId\)/,
      );
      expect(() =>
        snapshot.render({ signal: new AbortController().signal } as unknown as Loose),
      ).toThrow(/unknown key signal \(expected cancel, range, requestId\)/);
      await expect(snapshot.renderAsync(misspelledRange)).rejects.toThrow(
        new TypeError(
          'VocalRenderSnapshot.renderAsync: unknown key range.start (expected endSample, endSec, startSample, startSec)',
        ),
      );
      await expect(snapshot.renderAsync(unknownTop)).rejects.toBeInstanceOf(TypeError);
      await expect(
        snapshot.renderAsync({ cancel: () => false } as unknown as Loose),
      ).rejects.toThrow(/unknown key cancel \(expected range, requestId, signal\)/);
      await expect(snapshot.renderAsync(undefined as unknown as Loose)).rejects.toThrow(
        new TypeError('VocalRenderSnapshot.renderAsync: request must be an object'),
      );
      const range = { startSample: 0, endSample: 128 };
      expect(snapshot.render({ range, requestId: '1' }).samples.length).toBe(128);
      await expect(snapshot.renderAsync({ range })).resolves.toMatchObject({
        samples: expect.any(Float32Array),
      });
    } finally {
      snapshot.destroy();
      session.destroy();
    }
  });

  it('advances and finalizes the incremental render job with copied output', () => {
    const session = create();
    const snapshot = session.captureRenderSnapshot();
    try {
      const job = snapshot.beginRenderJob({ range: { startSample: 0, endSample: 256 } });
      let complete = false;
      for (let i = 0; i < 100 && !complete; ++i) {
        complete = job.next().complete;
      }
      expect(complete).toBe(true);
      const result = job.finalize();
      expect(() => job.next()).toThrow(/^VocalRenderJob\.next: VocalRenderJob has been finalized$/);
      expect(result.samples).toBeInstanceOf(Float32Array);
      expect(result.samples.length).toBe(256);
    } finally {
      snapshot.destroy();
      session.destroy();
    }
  });

  it('rejects an analysis mask whose length does not match its F0 track', () => {
    const invalid = request();
    const analysis = invalid.analysis;
    if (analysis === undefined) {
      throw new Error('test request must include analysis');
    }
    invalid.analysis = {
      ...analysis,
      voiced: new Uint8Array(1),
    };
    expect(() => createVocalEditSession(invalid)).toThrow();
  });

  it('honours restore limits and refuses a zero render-job limit', () => {
    const source = sine();
    const original = create();
    const state = original.exportState();
    expectTypeOf(state).toEqualTypeOf<Uint8Array>();
    original.destroy();
    expect(() =>
      restoreVocalEditSession({
        samples: source,
        sampleRate: SAMPLE_RATE,
        state,
        limits: { maxRenderJobs: 0 },
      }),
    ).toThrow();
    const restored = restoreVocalEditSession({
      samples: source,
      sampleRate: SAMPLE_RATE,
      state,
      limits: { maxRenderJobs: 1 },
    });
    const snapshot = restored.captureRenderSnapshot();
    try {
      const range = { startSample: 0, endSample: 256 };
      const first = snapshot.beginRenderJob({ range });
      expect(() => snapshot.beginRenderJob({ range })).toThrow();
      first.destroy();
    } finally {
      snapshot.destroy();
      restored.destroy();
    }
  });

  it('refuses a sample rate outside the supported range on create and restore', () => {
    for (const sampleRate of [7999, 384001]) {
      expect(() => createVocalEditSession({ ...request(), sampleRate })).toThrow(RangeError);
      expect(() =>
        restoreVocalEditSession({
          samples: sine(),
          sampleRate,
          state: new Uint8Array(8),
        }),
      ).toThrow(RangeError);
    }
  });

  it('disposes live drafts when their session is disposed', () => {
    const session = create();
    const note = session.notes().notes[0];
    const draft = session.beginEdit();
    session.destroy();
    expect(() => draft.notes()).toThrow(
      /^VocalEditDraft\.notes: VocalEditDraft has been destroyed$/,
    );
    expect(() =>
      draft.apply({
        expectedGeneration: '1',
        operations: [{ kind: 'reset', noteIds: [note.id] }],
      }),
    ).toThrow(/^VocalEditDraft\.apply: VocalEditDraft has been destroyed$/);
    draft.cancel();
    draft.destroy();
  });

  it('reads an omitted expectedGeneration as the draft current one and refuses a non-string', () => {
    const session = create();
    try {
      const note = session.notes().notes[0];
      const draft = session.beginEdit();
      expect(() =>
        draft.apply({ operations: [{ kind: 'reset', noteIds: [note.id] }] }),
      ).not.toThrow();
      expect(() =>
        draft.apply({
          expectedGeneration: 1 as unknown as string,
          operations: [{ kind: 'reset', noteIds: [note.id] }],
        }),
      ).toThrow(TypeError);
      draft.cancel();
    } finally {
      session.destroy();
    }
  });

  it('refuses a note id the session does not hold as an argument, not as a state', () => {
    const session = create();
    try {
      const ids = session.notes().notes.map((note) => note.id);
      const unknown = Math.max(...ids) + 1000;
      expect(() => session.evaluatePitch(unknown)).toThrow(RangeError);
      const draft = session.beginEdit();
      expect(() => draft.apply({ operations: [{ kind: 'reset', noteIds: [unknown] }] })).toThrow(
        RangeError,
      );
      draft.cancel();
    } finally {
      session.destroy();
    }
  });

  describe('an omitted operation position is refused by name, never read as 0', () => {
    const refuse = (build: (note: { id: number }) => unknown, pattern: RegExp): void => {
      const session = create();
      try {
        const note = session.notes().notes[0];
        const draft = session.beginEdit();
        const error = (() => {
          try {
            draft.apply({
              expectedGeneration: draft.token.generation,
              operations: [build(note)],
            } as unknown as Parameters<typeof draft.apply>[0]);
          } catch (caught) {
            return caught as Error;
          }
          return undefined;
        })();
        expect(error).toBeInstanceOf(TypeError);
        expect(error?.message).toMatch(pattern);
        draft.cancel();
      } finally {
        session.destroy();
      }
    };

    it('setSourceSpan without a destination position or length', () => {
      refuse(
        (note) => ({
          kind: 'setSourceSpan',
          noteId: note.id,
          sourceStartSample: 0,
          sourceEndSample: 100,
          destinationLengthSamples: 100,
        }),
        /destinationStartSample/,
      );
      refuse(
        (note) => ({
          kind: 'setSourceSpan',
          noteId: note.id,
          sourceStartSample: 0,
          sourceEndSample: 100,
          destinationStartSample: 0,
        }),
        /destinationLengthSamples/,
      );
    });

    it('split without a cut position', () => {
      refuse((note) => ({ kind: 'split', noteId: note.id }), /sourceSample/);
    });

    it('setEdit without its destination placement', () => {
      refuse((note) => {
        const { destinationStartSample: _start, ...edit } = identityEdit();
        return { kind: 'setEdit', noteId: note.id, edit };
      }, /destinationStartSample/);
    });
  });

  it('reads the session and draft token and revision as properties', () => {
    const session = create();
    try {
      expect(typeof session.token).toBe('object');
      expect(session.token.revision).toMatch(/^\d+$/);
      expect(typeof session.revision).toBe('string');
      expect(session.revision).toBe(session.token.revision);
      const draft = session.beginEdit({ expectedRevision: session.revision });
      expect(typeof draft.token).toBe('object');
      expect(draft.token.generation).toMatch(/^\d+$/);
      draft.cancel();
    } finally {
      session.destroy();
    }
  });

  it('refuses a malformed or empty vocal state as an invalid format', () => {
    const session = createVocalEditSession(request());
    const state = session.exportState();
    session.destroy();
    const malformed = state.slice();
    malformed[0] = 0x58;
    for (const bad of [malformed, new Uint8Array(0)]) {
      expect(() =>
        restoreVocalEditSession({ samples: sine(), sampleRate: SAMPLE_RATE, state: bad }),
      ).toThrow(expect.objectContaining({ code: ErrorCode.InvalidFormat }));
    }
  });

  it('refuses a persisted amplitude block of the wrong length as InvalidFormat', () => {
    const session = create();
    const state = session.exportState();
    session.destroy();
    const { amplitudeAt } = analysisOffsets(state);
    const shortened = new Uint8Array([
      ...state.slice(0, amplitudeAt),
      ...state.slice(amplitudeAt + 4),
    ]);
    expect(() =>
      restoreVocalEditSession({ samples: sine(), sampleRate: SAMPLE_RATE, state: shortened }),
    ).toThrow(expect.objectContaining({ code: ErrorCode.InvalidFormat }));
  });

  it('refuses a persisted state with an altered analysis digest as InvalidFormat', () => {
    const session = create();
    const state = session.exportState();
    session.destroy();
    const { digestAt } = analysisOffsets(state);
    const tampered = state.slice();
    tampered[digestAt] = (tampered[digestAt] ?? 0) ^ 0xff;
    let caught: unknown;
    try {
      restoreVocalEditSession({ samples: sine(), sampleRate: SAMPLE_RATE, state: tampered });
    } catch (error) {
      caught = error;
    }
    expect(caught).toEqual(expect.objectContaining({ code: ErrorCode.InvalidFormat }));
    expect(caught).not.toBeInstanceOf(RangeError);
  });

  it('always scans create and restore input and refuses a validate key', () => {
    const bad = sine();
    bad[10] = Number.NaN;
    expect(() => createVocalEditSession({ ...request(bad) })).toThrow(
      /non-finite sample at index 10/,
    );
    expect(() =>
      restoreVocalEditSession({
        samples: bad,
        sampleRate: SAMPLE_RATE,
        state: new Uint8Array(8),
      }),
    ).toThrow(/non-finite sample at index 10/);
    expect(() => createVocalEditSession({ ...request(), validate: false } as never)).toThrow(
      /createVocalEditSession: unknown key validate \(expected /,
    );
    expect(() =>
      restoreVocalEditSession({
        samples: sine(),
        sampleRate: SAMPLE_RATE,
        state: new Uint8Array(8),
        validate: false,
      } as never),
    ).toThrow(/unknown key validate \(expected /);
  });

  it('reads the limits byte fields as numbers and refuses a decimal string', () => {
    const limits = { maxHistoryBytes: 1 << 20, maxCacheBytes: 1 << 22 };
    const session = createVocalEditSession({ ...request(), limits });
    session.destroy();
    for (const key of ['maxHistoryBytes', 'maxCacheBytes'] as const) {
      expect(() =>
        createVocalEditSession({ ...request(), limits: { [key]: '1048576' as never } }),
      ).toThrow(TypeError);
      expect(() => createVocalEditSession({ ...request(), limits: { [key]: -1 } })).toThrow(
        RangeError,
      );
    }
  });

  it('returns the analysisFrameStart and analysisFrameEnd of a note as numbers', () => {
    const session = create();
    try {
      const { notes } = session.notes();
      expect(notes.length).toBeGreaterThan(0);
      for (const note of notes) {
        expect(typeof note.analysisFrameStart).toBe('number');
        expect(typeof note.analysisFrameEnd).toBe('number');
        expect(Number.isInteger(note.analysisFrameStart)).toBe(true);
        expect(note.analysisFrameEnd).toBeGreaterThan(note.analysisFrameStart);
      }
    } finally {
      session.destroy();
    }
  });

  it('returns the cacheHitUnits, dryPassedFrames and limitedCorrectionFrames as numbers', () => {
    const session = create();
    const snapshot = session.captureRenderSnapshot();
    try {
      const result = snapshot.render({ range: { startSample: 0, endSample: 512 } });
      for (const value of [
        result.cacheHitUnits,
        result.dryPassedFrames,
        result.limitedCorrectionFrames,
      ]) {
        expect(typeof value).toBe('number');
        expect(Number.isSafeInteger(value)).toBe(true);
        expect(value).toBeGreaterThanOrEqual(0);
      }
    } finally {
      snapshot.destroy();
      session.destroy();
    }
  });
});

describe('Node vocal edit revision options', () => {
  it('refuses a bare revision string or an undeclared key by naming the options shape', () => {
    const session = create();
    try {
      const draft = session.beginEdit();
      for (const call of [
        () => session.beginEdit('0' as never),
        () => session.undo('0' as never),
        () => session.redo('0' as never),
        () => draft.commit('0' as never),
        () => session.undo(null as never),
      ]) {
        expect(call).toThrow(TypeError);
        expect(call).toThrow('options must be a { expectedRevision } object');
      }
      expect(() => draft.commit({ revision: '0' } as never)).toThrow(
        /unknown key options\.revision/,
      );
      expect(() => draft.commit({ expectedRevision: '0' })).not.toThrow();
    } finally {
      session.destroy();
    }
  });
});
