/**
 * Note-level editing: segmenting audio and a pitch track into editable notes,
 * rendering an edited set back, and the split/merge operations over it.
 */

import {
  assertPitchTrackLengths,
  resolveEntryTimes,
  toVoicedInt32,
} from './internal/effects_common.js';
import { mergeRespelled, refuseType, withEntry } from './internal/entry.js';
import { requireListBudget } from './internal/list_budget.js';
import { requireOneOf } from './internal/one_of.js';
import { withRespelled } from './internal/respell.js';
import { isAbsent, isPlainRecord } from './internal/value_guards.js';
import { addon } from './native.js';
import type {
  AssignNoteTargetsResult,
  NoteExtractorOptions,
  NoteMoveOptions,
  NoteObject,
  NoteObjectInput,
  NoteSetEntry,
  NoteStretchOptions,
  NoteTarget,
  NoteTargetUnmatchedPolicy,
  PitchDecompositionResult,
  VoicedFlags,
} from './types.js';
import type { OptionsOf } from './validation.js';
import {
  assertAudioInput,
  assertFiniteScalar,
  assertFloatValue,
  assertIntegerValue,
  assertPositiveFloatValue,
  requestObject,
  requireSampleBound,
  resolveSampleBound,
  sampleOneShot,
} from './validation.js';

/** Note-region stretch request: the audio and rate (Hz, required) plus {@link NoteStretchOptions}. */
export interface NoteStretchRequest extends NoteStretchOptions {
  /** Mono input audio. */
  samples: Float32Array;
  /** Sample rate in Hz. Required. */
  sampleRate: number;
}

/** Note-region move request: the audio and rate (Hz, required) plus {@link NoteMoveOptions}. */
export interface NoteMoveRequest extends NoteMoveOptions {
  /** Mono input audio. */
  samples: Float32Array;
  /** Sample rate in Hz. Required. */
  sampleRate: number;
}

/**
 * Audio and the caller's own F0 track, as every note-set entry point takes them.
 * The audio and the track must be the ones a set was extracted from, or the set
 * is measured against something else.
 */
export interface ExtractNotesRequest extends NoteExtractorOptions {
  /** Mono source audio the F0 track was measured from. */
  samples: Float32Array;
  /**
   * Sample rate in Hz. Required: `minNoteMs` and the per-frame RMS windows are
   * converted to samples with this rate, so a wrong/omitted value silently
   * segments differently.
   */
  sampleRate: number;
  /**
   * Per-frame F0 in Hz. A frame carrying no pitch is spelled as zero, a
   * negative value or a non-finite one, and all three read the same: that
   * frame contributes no measurement. A {@link pitchPyin} track can be passed
   * straight through — its `fillNa` is a choice about the contour you want,
   * not a requirement of this call.
   */
  f0Hz: Float32Array;
  /** F0 frames per second. */
  frameRate: number;
  /** Per-frame voiced flags (truthy = voiced). Give exactly one of `voiced` and `voicedProb`; both or neither is a TypeError. */
  voiced?: VoicedFlags;
  /** Per-frame voicing probability in `[0, 1]`, given in place of `voiced`. */
  voicedProb?: Float32Array;
}

/** Request for {@link splitNote}: the audio, F0 track and note set plus the note and cut position. */
export interface SplitNoteRequest extends ExtractNotesRequest {
  /** The current note set, identified by its frame bounds. */
  notes: readonly NoteSetEntry[];
  /** Index of the note to split. */
  index: number;
  /** Track frame to cut at, strictly inside that note's own span. Give this or `frameSec`, not both. */
  frame?: number;
  /** The cut in seconds, rounded to the nearest track frame (`round(frameSec * frameRate)`). Give this or `frame`. */
  frameSec?: number;
}

/** Request for {@link mergeNotes}: the audio, F0 track and note set plus the inclusive note range to join. */
export interface MergeNotesRequest extends ExtractNotesRequest {
  /** The current note set, identified by its frame bounds. */
  notes: readonly NoteSetEntry[];
  /** Index of the first note to join; must be less than `last`. */
  first: number;
  /** Index of the last note to join, inclusive. */
  last: number;
}

/** Request for {@link decomposeNotePitch}: one note's F0 slice and median pitch. */
export interface DecomposeNotePitchRequest {
  /**
   * The note's slice of the F0 track (`f0Hz.subarray(frameStart, frameEnd)`);
   * Positive finite values carry pitch; other values carry no measurement.
   */
  f0Hz: Float32Array;
  /** Per-frame voiced flags (truthy = voiced); false suppresses F0, while true cannot revive invalid F0. */
  voiced?: VoicedFlags;
  /** F0 frames per second. */
  frameRate: number;
  /** The note's `medianHz`; non-negative, 0 spelling a note with no pitch. */
  medianHz: number;
  /**
   * Boundary between the drift and the vibrato, in Hz; finite and greater than 0.
   * Omit it for the default 3. Hand the same value to {@link renderNotes}.
   */
  vibratoCutoffHz?: number;
}

/** Request for {@link renderNotes}: the source audio and the edited notes to render over it. */
export interface RenderNotesRequest {
  /** Mono source audio the notes were extracted from. */
  samples: Float32Array;
  /**
   * Sample rate in Hz. Required: `fadeMs` is converted to samples with this
   * rate, so a wrong/omitted value changes the cross-fade length.
   */
  sampleRate: number;
  /** The notes to render, with their edits. Source spans must not overlap. */
  notes: readonly NoteObjectInput[];
  /**
   * Cross-fade at each edited note's edges, weighted to hold the level whether
   * the note is coherent with the audio under it or not. Default 5 ms; a hard cut
   * is deliberately not selectable, because the seam it leaves is a click.
   */
  fadeMs?: number;
  /**
   * The F0 track the notes were extracted from. Required by a
   * `vibratoDepthChange` / `driftChange` edit, which acts on the note's own
   * pitch curve; every other edit ignores it.
   * Positive finite F0 values are used when `voiced` is omitted. When `voiced`
   * is supplied, a false flag suppresses the corresponding F0 measurement; a
   * true flag cannot make a non-positive or non-finite F0 usable.
   */
  f0Hz?: Float32Array;
  /** F0 frames per second; required when `f0Hz` is given. */
  frameRate?: number;
  /** Per-frame voiced flags for `f0Hz`; must have the same length as `f0Hz`. */
  voiced?: VoicedFlags;
  /**
   * Boundary between the drift and the vibrato those two edits act on, in Hz.
   * Default 3. Pass whatever {@link decomposeNotePitch} was called with: a host
   * that draws the vibrato at one cutoff and edits it at another edits a curve
   * it never showed anyone.
   */
  vibratoCutoffHz?: number;
}

/** Request for {@link noteTargetsFromSmf}: the Standard MIDI File bytes and the track to read. */
export interface NoteTargetsFromSmfRequest {
  /** The Standard MIDI File's bytes. */
  data: Uint8Array;
  /**
   * Index into the tracks that carried MIDI events, NOT the file's own track
   * numbering: a track holding only meta events — a conductor track carrying the
   * tempo map is the usual one — is not counted. A file whose first track is a
   * conductor track therefore has its melody at index 0. Default 0.
   */
  trackIndex?: number;
}

/** Request for {@link assignNoteTargets}: the notes, their sample rate and the reference melody to match. */
export interface AssignNoteTargetsRequest {
  /**
   * The notes to assign to. Their sample bounds, `medianHz` and `edit` are read;
   * the array itself is not modified.
   */
  notes: readonly NoteObject[];
  /** Sample rate in Hz, which converts each note's sample span to seconds. */
  sampleRate: number;
  /** The reference melody, as {@link noteTargetsFromSmf} returns it. */
  targets: readonly NoteTarget[];
  /** What to do with a note that has a pitch and no target. Default `'leave'`. */
  unmatchedPolicy?: NoteTargetUnmatchedPolicy;
  /**
   * Fraction of the note that must overlap a target for it to count, finite in
   * [0, 1]. Default 0.5; 0 means any overlap at all.
   */
  minOverlapRatio?: number;
  /**
   * The assigned shift is capped at this finite, non-negative value. Default 12;
   * a negative or non-finite value is refused.
   */
  maxCorrectionSemitones?: number;
}

/**
 * A note set is identified by its frame bounds alone, and a missing bound reads
 * as an empty span the C ABI rejects without naming what was wrong. Name it.
 *
 * The bounds are whole frames. The addon reads them through a narrowing that
 * truncates, so a fractional bound arrives as the frame below it -- one the
 * caller could have named, which leaves nothing downstream able to tell the
 * two apart.
 */
function assertNoteSetEntries(notes: readonly NoteSetEntry[]): void {
  if (Array.isArray(notes)) {
    requireListBudget(notes, 'notes');
  }
  for (let index = 0; index < notes.length; index += 1) {
    const note: unknown = notes[index];
    if (!isPlainRecord(note)) {
      throw refuseType(`notes[${index}] must be an object`);
    }
    for (const key of ['frameStart', 'frameEnd'] as const) {
      const at = `notes[${index}].${key}`;
      if (typeof note[key] !== 'number') {
        throw refuseType(`${at} must be an integer`);
      }
      assertIntegerValue(note[key], at);
    }
  }
}

/** Shared entry check for the three entry points that re-measure a whole track. */
function assertNoteTrackRequest(request: ExtractNotesRequest): Int32Array | undefined {
  assertAudioInput(request.samples, request.sampleRate, request);
  if (!(request.f0Hz instanceof Float32Array)) {
    throw refuseType(`f0Hz must be a Float32Array`);
  }
  assertFiniteScalar(request.frameRate, 'frameRate');
  // Normalize first so an unsupported container cannot be mistaken for a
  // length error merely because it happens to expose a matching `length`.
  const nativeVoiced = request.voiced != null ? toVoicedInt32(request.voiced) : undefined;
  assertPitchTrackLengths(request.f0Hz, request.voiced, request.voicedProb);
  return nativeVoiced;
}

/**
 * Time-stretch a note region between two offsets without changing pitch.
 *
 * @param request - Mono `samples`, `sampleRate` in Hz, the region (`onsetSample`/`onsetSec`,
 *   `offsetSample`/`offsetSec`) and `stretchRatio` (0.5 = half duration, 2.0 = double duration),
 *   which is required; or pass `(samples, sampleRate, options)`.
 * @returns Audio with the note region stretched
 * @throws TypeError for a missing `sampleRate` or `stretchRatio`
 */
export function noteStretch(request: NoteStretchRequest): Float32Array;
export function noteStretch(
  samples: Float32Array,
  sampleRate: number,
  options: NoteStretchOptions,
): Float32Array;
export function noteStretch(...args: unknown[]): Float32Array {
  return withEntry('noteStretch', () => {
    const request = sampleOneShot<NoteStretchRequest>('noteStretch', args);
    const rate = request.sampleRate;
    assertAudioInput(request.samples, rate, request);
    assertFloatValue(request.stretchRatio, 'stretchRatio');
    const onset = resolveSampleBound(
      request.onsetSample,
      request.onsetSec,
      rate,
      'onsetSample',
      'onsetSec',
    );
    const offset = resolveSampleBound(
      request.offsetSample,
      request.offsetSec,
      rate,
      'offsetSample',
      'offsetSec',
    );
    return withRespelled(mergeRespelled(onset.respelled, offset.respelled), () =>
      addon.noteStretch(
        request.samples,
        rate,
        onset.value ?? 0,
        offset.value ?? request.samples.length,
        request.stretchRatio,
      ),
    );
  });
}

/**
 * Move a note region to a new onset without changing its duration.
 *
 * @param request - Mono `samples`, `sampleRate` in Hz, the region and the destination, where
 *   `targetOnsetSample` or `targetOnsetSec` is required; or pass `(samples, sampleRate, options)`.
 * @returns Audio with the note region moved
 * @throws TypeError for a missing `sampleRate` or target onset
 */
export function noteMove(request: NoteMoveRequest): Float32Array;
export function noteMove(
  samples: Float32Array,
  sampleRate: number,
  options: NoteMoveOptions,
): Float32Array;
export function noteMove(...args: unknown[]): Float32Array {
  return withEntry('noteMove', () => {
    const request = sampleOneShot<NoteMoveRequest>('noteMove', args);
    const rate = request.sampleRate;
    assertAudioInput(request.samples, rate, request);
    const target = requireSampleBound(
      request.targetOnsetSample,
      request.targetOnsetSec,
      rate,
      'targetOnsetSample',
      'targetOnsetSec',
    );
    const onset = resolveSampleBound(
      request.onsetSample,
      request.onsetSec,
      rate,
      'onsetSample',
      'onsetSec',
    );
    const offset = resolveSampleBound(
      request.offsetSample,
      request.offsetSec,
      rate,
      'offsetSample',
      'offsetSec',
    );
    return withRespelled(mergeRespelled(target.respelled, onset.respelled, offset.respelled), () =>
      addon.noteMove(
        request.samples,
        rate,
        onset.value ?? 0,
        offset.value ?? request.samples.length,
        target.value,
      ),
    );
  });
}

/**
 * Segment audio and a caller-supplied F0 track into editable note objects.
 *
 * Each note carries its sample span, its frame span into the caller's own
 * `f0Hz`, its median pitch, two measured quality figures, its own amplitude
 * (RMS-per-frame) curve, and the identity {@link NoteEdit}. Change the edits and
 * hand the notes to {@link renderNotes} to hear them; nothing is applied here.
 *
 * The per-note F0 curve is deliberately not returned — it is already the
 * caller's, as `f0Hz.subarray(note.frameStart, note.frameEnd)`.
 *
 * Voicing comes from exactly one of `voiced` and `voicedProb`, the latter
 * thresholded at `voicedThreshold`. Prefer
 * `voiced`: `voicedProb` rises with F0 for a fixed frame length, so a fixed
 * threshold silently drops low-register notes.
 *
 * @param request - Audio, its sample rate, the F0 track and its frame rate,
 *   plus the optional segmentation tuning.
 * @returns One {@link NoteObject} per segmented note, in time order. A pitch
 *   track that segments into nothing returns an empty array.
 * @throws {TypeError} Both or neither of `voiced` and `voicedProb` were given.
 * @throws {RangeError} `frameRate` is not a finite number, `sampleRate` is out
 *   of the supported range, or the given voicing array differs from
 *   `f0Hz` in length.
 *
 * @example
 * ```ts
 * // pitchPyin's default leaves unvoiced frames NaN, which reads here as a
 * // frame carrying no pitch, so fillNa is a choice rather than a requirement.
 * const pitch = pitchPyin({ samples, sampleRate });
 * const notes = extractNotes({
 *   samples,
 *   sampleRate,
 *   f0Hz: pitch.f0,
 *   voiced: pitch.voicedFlag,
 *   frameRate: sampleRate / 512,
 *   minNoteMs: 40,
 * });
 *
 * // Lift the second note by a semitone and drop it 3 dB.
 * const edited = renderNotes({
 *   samples,
 *   sampleRate,
 *   notes: notes.map((note, i) =>
 *     i === 1 ? { ...note, edit: { ...note.edit, pitchSemitones: 1, gainDb: -3 } } : note,
 *   ),
 * });
 * ```
 */
export function extractNotes(request: ExtractNotesRequest): NoteObject[];
export function extractNotes(
  samples: Float32Array,
  sampleRate: number,
  options: OptionsOf<ExtractNotesRequest>,
): NoteObject[];
export function extractNotes(...args: unknown[]): NoteObject[] {
  return withEntry('extractNotes', () => {
    const request = sampleOneShot<ExtractNotesRequest>('extractNotes', args);
    const { samples, sampleRate, f0Hz, frameRate, voicedProb, ...options } = request;
    const nativeVoiced = assertNoteTrackRequest(request);
    const extracted: NoteObject[] = addon.extractNotes(samples, sampleRate, f0Hz, frameRate, {
      ...options,
      voiced: nativeVoiced,
      voicedProb: voicedProb ?? undefined,
    });
    return extracted;
  });
}

/**
 * Render edited note objects over their source audio.
 *
 * Each note's `onsetSample`, `offsetSample` and `edit` are read, plus its frame
 * bounds and `medianHz` when a curve edit needs them, so the notes
 * {@link extractNotes} returned can be handed straight back. A note whose edit
 * is the identity is not resynthesized, so a set whose edits are all identity
 * reproduces the input bit for bit. The result has the input's length.
 *
 * Per note the order is: pitch curve, time stretch, pitch shift, formant warp,
 * amplitude envelope, then gain.
 *
 * Overlap is checked on the source spans only. Where `timeOffsetSamples` lands a
 * note is not, and a note lengthened past its own span writes into its
 * neighbours' samples, so two moved or stretched notes may overwrite each other.
 *
 * @param request - Audio, its sample rate, the notes to render, the optional
 *   edge cross-fade, and the F0 track plus voiced mask a curve edit needs.
 * @returns The rendered audio, the same length as `samples`.
 * @throws {TypeError} `notes` is not an array, `f0Hz` is not a `Float32Array`,
 *   `voiced` is not a supported flag array, or a note is missing `onsetSample`
 *   or `offsetSample`.
 * @throws {RangeError} `sampleRate` is out of the supported range, `f0Hz` was
 *   given without a finite `frameRate`, `voiced` was supplied without `f0Hz`,
 *   `voiced` differs in length from `f0Hz`, a note carries `vibratoDepthChange`
 *   or `driftChange` without an `f0Hz` covering its frame span, or an
 *   `amplitudeEnvelope` value is not a finite non-negative gain.
 *
 * @example
 * ```ts
 * const notes = extractNotes({ samples, sampleRate, f0Hz, voiced, frameRate });
 *
 * // Silence the third note and leave the rest untouched.
 * const muted = notes.map((note, index) =>
 *   index === 2 ? { ...note, edit: { ...note.edit, muted: true } } : note,
 * );
 * const output = renderNotes({ samples, sampleRate, notes: muted, fadeMs: 10 });
 *
 * // Flatten the first note's vibrato and fade it out, which needs the track.
 * const flattened = notes.map((note, i) =>
 *   i === 0
 *     ? {
 *         ...note,
 *         edit: { ...note.edit, vibratoDepthChange: -1, amplitudeEnvelope: Float32Array.from([1, 0]) },
 *       }
 *     : note,
 * );
 * const tamed = renderNotes({ samples, sampleRate, notes: flattened, f0Hz, frameRate });
 * ```
 */
export function renderNotes(request: RenderNotesRequest): Float32Array;
export function renderNotes(
  samples: Float32Array,
  sampleRate: number,
  options: OptionsOf<RenderNotesRequest>,
): Float32Array;
export function renderNotes(...args: unknown[]): Float32Array {
  return withEntry('renderNotes', () => {
    const request = sampleOneShot<RenderNotesRequest>('renderNotes', args);
    const { samples, sampleRate, notes, voiced, ...options } = request;
    assertAudioInput(samples, sampleRate);
    if (!Array.isArray(notes)) {
      throw refuseType('notes must be an array');
    }
    // The addon reads the track as a Float32Array and ignores any other type, so
    // a plain array would silently render as though no track had been given.
    if (options.f0Hz !== undefined && !(options.f0Hz instanceof Float32Array)) {
      throw refuseType('f0Hz must be a Float32Array');
    }
    // Only a track edit reads the frame rate, so it is required exactly when f0Hz is.
    if (options.f0Hz !== undefined) {
      assertFiniteScalar(options.frameRate as number, 'frameRate');
    }
    const nativeVoiced = voiced != null ? toVoicedInt32(voiced) : undefined;
    if (nativeVoiced !== undefined && options.f0Hz !== undefined) {
      assertPitchTrackLengths(options.f0Hz, voiced);
    }
    const { entries: nativeNotes, respelled } = resolveEntryTimes(notes, 'notes', sampleRate, true);
    const nativeOptions =
      nativeVoiced === undefined ? options : { ...options, voiced: nativeVoiced };
    return withRespelled(respelled, () =>
      addon.renderNotes(samples, sampleRate, nativeNotes, nativeOptions),
    );
  });
}

/**
 * Split one note's pitch curve into a centre, a slow drift and a vibrato.
 *
 * `driftCents[i] + vibratoCents[i]` is the note's own pitch at frame `i`, in
 * cents above `centerHz`, to within float rounding, so the three parts
 * reconstruct the curve. The drift filter is zero phase, so neither curve is
 * shifted in time against the audio.
 *
 * Frames whose F0 is unusable, or whose explicit voiced flag is false, carry no
 * measurement, so the curve is held at the nearest usable neighbour across
 * them. A true flag cannot make an unusable F0 measurable. Both curves
 * therefore have an entry everywhere; a host marking the held ones can use
 * the same positive-finite-F0 and voiced-flag predicate.
 *
 * A note with no usable pitch comes back as a zero centre and two empty curves
 * rather than as an error.
 *
 * @param request - The note's slice of the F0 track, its optional voiced mask,
 *   frame rate, median pitch, and cutoff between the two curves.
 * @returns The centre and the two curves, one entry per frame of `f0Hz`.
 * @throws {TypeError} `f0Hz` is not a `Float32Array` or `voiced` is not a
 *   supported flag array.
 * @throws {RangeError} `frameRate` is not a finite number, `voiced` differs
 *   in length from `f0Hz`, `f0Hz` is empty, `medianHz` is negative or
 *   non-finite, or `vibratoCutoffHz` is not finite and greater than 0.
 *
 * @example
 * ```ts
 * const note = extractNotes({ samples, sampleRate, f0Hz, voiced, frameRate })[0];
 * const curve = decomposeNotePitch({
 *   f0Hz: f0Hz.subarray(note.frameStart, note.frameEnd),
 *   frameRate,
 *   medianHz: note.medianHz,
 * });
 * // Draw curve.vibratoCents, then edit it at the same cutoff.
 * ```
 */
export function decomposeNotePitch(request: DecomposeNotePitchRequest): PitchDecompositionResult {
  return withEntry('decomposeNotePitch', () => {
    requestObject('decomposeNotePitch', request, 'request', true);
    const { f0Hz, frameRate, medianHz, vibratoCutoffHz = 0, voiced } = request;
    if (!(f0Hz instanceof Float32Array)) {
      throw refuseType('f0Hz must be a Float32Array');
    }
    assertFiniteScalar(frameRate, 'frameRate');
    // Absence selects the default; a given 0 is refused, as renderNotes refuses it.
    if (!isAbsent(request.vibratoCutoffHz)) {
      assertPositiveFloatValue(request.vibratoCutoffHz, 'vibratoCutoffHz');
    }
    let nativeVoiced: Int32Array | undefined;
    if (voiced != null) {
      nativeVoiced = toVoicedInt32(voiced);
      assertPitchTrackLengths(f0Hz, voiced);
    }
    return addon.decomposeNotePitch(f0Hz, frameRate, medianHz, vibratoCutoffHz, nativeVoiced);
  });
}

/**
 * Split one note of a set in two at a track frame.
 *
 * Both halves are re-derived from the audio and the track the way
 * {@link extractNotes} derives its own, rather than by patching the fields of
 * the note they replace. Both inherit the source note's edit, and the tail's
 * `timeOffsetSamples` absorbs the duration change of the stretched head, so the
 * halves occupy the destination timeline the unsplit note did. A half with no
 * sample span at that boundary is omitted and the other keeps the edit
 * unchanged, so the result then has as many notes as `notes`. A one-entry
 * envelope is a constant over the span, so both halves get that same entry; a
 * longer one is resampled onto a grid that preserves the rendered gain at every
 * integer source sample.
 *
 * Every note in the set — not just the two halves — has its spans, curves,
 * medians and stability re-derived, because a note carries no curves for this
 * call to copy through. A note is therefore identified by its frame bounds, and
 * the audio and track must be the ones the set was extracted from. A set whose
 * re-derived notes would include one with no sample span is rejected rather than
 * shortened.
 *
 * @param request - Audio, its sample rate, the F0 track, the current note set,
 *   the note to split and the frame to cut at.
 * @returns The whole new note set, in time order.
 * @throws {TypeError} Both or neither of `voiced` and `voicedProb` were given, `notes` is
 *   not an array, or one of its entries is missing a finite `frameStart` and
 *   `frameEnd`.
 * @throws {RangeError} `frameRate` is not a finite number, `sampleRate` is out
 *   of the supported range, or the given voicing array differs from
 *   `f0Hz` in length, `index` is out of range, or `frame` is not strictly
 *   inside that note's own span.
 *
 * @example
 * ```ts
 * const notes = extractNotes({ samples, sampleRate, f0Hz, voiced, frameRate });
 * const split = splitNote({
 *   samples,
 *   sampleRate,
 *   f0Hz,
 *   voiced,
 *   frameRate,
 *   notes,
 *   index: 0,
 *   frame: notes[0].frameStart + 5,
 * });
 * ```
 */
export function splitNote(request: SplitNoteRequest): NoteObject[];
export function splitNote(
  samples: Float32Array,
  sampleRate: number,
  options: OptionsOf<SplitNoteRequest>,
): NoteObject[];
export function splitNote(...args: unknown[]): NoteObject[] {
  return withEntry('splitNote', () => {
    const request = sampleOneShot<SplitNoteRequest>('splitNote', args);
    const {
      samples,
      sampleRate,
      f0Hz,
      frameRate,
      voiced,
      voicedProb,
      notes,
      index,
      frame: requestFrame,
      frameSec,
      ...options
    } = request;
    const nativeVoiced = assertNoteTrackRequest(request);
    const hasFrame = !isAbsent(requestFrame);
    const hasFrameSec = !isAbsent(frameSec);
    requireOneOf(['frame', 'frameSec'], [hasFrame, hasFrameSec]);
    if (hasFrame && typeof requestFrame !== 'number') {
      throw refuseType('frame must be an integer');
    }
    assertFloatValue(hasFrame ? requestFrame : frameSec, hasFrame ? 'frame' : 'frameSec');
    const frame = hasFrame ? requestFrame : Math.round((frameSec as number) * frameRate);
    if (!Array.isArray(notes)) {
      throw refuseType('notes must be an array');
    }
    if (typeof index !== 'number') {
      throw refuseType('index must be an integer');
    }
    assertFloatValue(index, 'index');
    assertNoteSetEntries(notes);
    const { entries: nativeNotes, respelled } = resolveEntryTimes(
      notes,
      'notes',
      sampleRate,
      false,
    );
    const split: NoteObject[] = withRespelled(respelled, () =>
      addon.splitNote(samples, sampleRate, f0Hz, frameRate, nativeNotes, index, frame, {
        ...options,
        voiced: nativeVoiced,
        voicedProb: voicedProb ?? undefined,
      }),
    );
    return split;
  });
}

/**
 * Join a run of notes into one.
 *
 * The result spans from the first note's onset to the last note's offset,
 * including whatever the segmenter cut out between them, and its measured fields
 * are derived over that whole span — the pitch and amplitude of an unvoiced gap
 * live in the track and the audio, not in either neighbour.
 *
 * It takes `notes[first]`'s edit, envelope included. Notes carrying different
 * edits have no single correct answer here, so the rule is stated rather than
 * guessed at; a host that cares sets the edit afterwards. Every note in the set
 * is re-derived exactly as {@link splitNote} describes.
 *
 * @param request - Audio, its sample rate, the F0 track, the current note set,
 *   and the inclusive run to join.
 * @returns The whole new note set, in time order, one note shorter per note
 *   joined away.
 * @throws {TypeError} Both or neither of `voiced` and `voicedProb` were given, `notes` is
 *   not an array, or one of its entries is missing a finite `frameStart` and
 *   `frameEnd`.
 * @throws {RangeError} `frameRate` is not a finite number, `sampleRate` is out
 *   of the supported range, or the given voicing array differs from
 *   `f0Hz` in length, `first` is not less than `last`, or `last` is out of
 *   range.
 *
 * @example
 * ```ts
 * const notes = extractNotes({ samples, sampleRate, f0Hz, voiced, frameRate });
 * const joined = mergeNotes({
 *   samples,
 *   sampleRate,
 *   f0Hz,
 *   voiced,
 *   frameRate,
 *   notes,
 *   first: 0,
 *   last: 1,
 * });
 * ```
 */
export function mergeNotes(request: MergeNotesRequest): NoteObject[];
export function mergeNotes(
  samples: Float32Array,
  sampleRate: number,
  options: OptionsOf<MergeNotesRequest>,
): NoteObject[];
export function mergeNotes(...args: unknown[]): NoteObject[] {
  return withEntry('mergeNotes', () => {
    const request = sampleOneShot<MergeNotesRequest>('mergeNotes', args);
    const {
      samples,
      sampleRate,
      f0Hz,
      frameRate,
      voiced,
      voicedProb,
      notes,
      first,
      last,
      ...options
    } = request;
    const nativeVoiced = assertNoteTrackRequest(request);
    if (!Array.isArray(notes)) {
      throw refuseType('notes must be an array');
    }
    for (const [value, name] of [
      [first, 'first'],
      [last, 'last'],
    ] as const) {
      if (typeof value !== 'number') {
        throw refuseType(`${name} must be an integer`);
      }
    }
    assertFloatValue(first, 'first');
    assertFloatValue(last, 'last');
    assertNoteSetEntries(notes);
    const { entries: nativeNotes, respelled } = resolveEntryTimes(
      notes,
      'notes',
      sampleRate,
      false,
    );
    const merged: NoteObject[] = withRespelled(respelled, () =>
      addon.mergeNotes(samples, sampleRate, f0Hz, frameRate, nativeNotes, first, last, {
        ...options,
        voiced: nativeVoiced,
        voicedProb: voicedProb ?? undefined,
      }),
    );
    return merged;
  });
}

/**
 * Read one track of an in-memory Standard MIDI File as a reference melody.
 *
 * Each note-on is paired with the next note-off of the same note number on the
 * same channel, and the pair becomes one target at the note's own pitch. Times
 * follow the file's tempo map, so a tempo change or a ramp inside it is honoured
 * rather than the initial tempo being scaled over the whole file.
 *
 * A note-on the track never closes is dropped — it has no end, and the track's
 * end is not a substitute for one. Zero-length notes are skipped: they overlap
 * nothing, so they could never be assigned.
 *
 * @param request - The file's bytes and which of its MIDI-carrying tracks to read.
 * @returns One {@link NoteTarget} per closed note, sorted by `startSec`. A track
 *   with no closed note comes back as an empty array rather than as an error.
 * @throws {TypeError} `data` is neither a `Buffer` nor a `Uint8Array`.
 * @throws {RangeError} `trackIndex` is not a whole number or is out of range.
 * @throws {SonareError} coded `InvalidFormat` when the bytes are not a readable
 *   Standard MIDI File.
 *
 * @example
 * ```ts
 * import { readFile } from 'node:fs/promises';
 *
 * const targets = noteTargetsFromSmf({ data: await readFile('melody.mid') });
 * const notes = extractNotes({ samples, sampleRate, f0Hz, voiced, frameRate });
 * const { notes: tuned } = assignNoteTargets({ notes, sampleRate, targets });
 * const output = renderNotes({ samples, sampleRate, notes: tuned });
 * ```
 */
export function noteTargetsFromSmf(request: NoteTargetsFromSmfRequest): NoteTarget[] {
  return withEntry('noteTargetsFromSmf', () => {
    requestObject('noteTargetsFromSmf', request, 'request', true);
    return addon.noteTargetsFromSmf(request.data, request.trackIndex ?? 0);
  });
}

/**
 * Write each note's `edit.pitchSemitones` from the target it overlaps.
 *
 * A note is matched to the target it overlaps longest, provided that overlap is
 * at least `minOverlapRatio` of the note's own span; ties go to the target that
 * starts first. The shift is `targetMidi` minus the note's own `medianHz` as a
 * MIDI number, saturated at `maxCorrectionSemitones`.
 *
 * A note whose `medianHz` is not finite and positive is never assigned and never
 * edited, whatever `unmatchedPolicy` says: such a note has no measured pitch to
 * correct from, which is a different thing from having a pitch and no target.
 *
 * The returned notes are a new array — the C ABI edits in place, and a caller
 * handing in its own notes does not expect them rewritten. Every field but the
 * two the assignment writes keeps its value. Curves are copied so editing the
 * result leaves the source notes unchanged.
 *
 * @param request - The notes, their sample rate, the reference melody, and the
 *   optional matching tuning.
 * @returns The new notes and how many of them got a target.
 * @throws {TypeError} `notes` or `targets` is not an array, an entry of either is
 *   not a plain object, a note is missing `onsetSample` / `offsetSample`, a
 *   target is missing one of its three fields, or `unmatchedPolicy` is not a
 *   string.
 * @throws {RangeError} `sampleRate` is out of the supported range, or
 *   `unmatchedPolicy` is not one of the three spellings.
 * @throws {RangeError} `minOverlapRatio` is outside `[0, 1]`,
 *   `maxCorrectionSemitones` is negative or non-finite, a note has invalid sample bounds,
 *   or a target carries a non-finite value.
 *
 * @example
 * ```ts
 * import { readFile } from 'node:fs/promises';
 *
 * const notes = extractNotes({ samples, sampleRate, f0Hz, voiced, frameRate });
 * const targets = noteTargetsFromSmf({ data: await readFile('melody.mid') });
 * // Mute whatever the reference does not cover, and cap corrections at a fifth.
 * const { notes: tuned, assignedCount } = assignNoteTargets({
 *   notes,
 *   sampleRate,
 *   targets,
 *   unmatchedPolicy: 'mute',
 *   maxCorrectionSemitones: 7,
 * });
 * if (assignedCount === 0) console.warn('the reference does not line up with the take');
 * ```
 */
export function assignNoteTargets(request: AssignNoteTargetsRequest): AssignNoteTargetsResult {
  return withEntry('assignNoteTargets', () => {
    requestObject('assignNoteTargets', request, 'request', true);
    const { notes, sampleRate, targets, ...options } = request;
    if (!Array.isArray(notes)) {
      throw refuseType('notes must be an array');
    }
    if (!Array.isArray(targets)) {
      throw refuseType('targets must be an array');
    }
    requireListBudget(notes, 'notes');
    requireListBudget(targets, 'targets');
    const assigned = addon.assignNoteTargets(notes, sampleRate, targets, options) as {
      edits: ReadonlyArray<{ pitchSemitones: number; muted: boolean }>;
      assignedCount: number;
    };
    return {
      // The addon answers only the two fields the assignment writes, so the rest of
      // each note travels through here rather than through the C ABI.
      notes: notes.map((note, index) => ({
        ...note,
        ...(note.amplitude ? { amplitude: note.amplitude.slice() } : {}),
        edit: {
          ...note.edit,
          pitchSemitones: assigned.edits[index].pitchSemitones,
          muted: assigned.edits[index].muted,
          ...(note.edit?.amplitudeEnvelope
            ? { amplitudeEnvelope: note.edit.amplitudeEnvelope.slice() }
            : {}),
        },
      })),
      assignedCount: assigned.assignedCount,
    };
  });
}
