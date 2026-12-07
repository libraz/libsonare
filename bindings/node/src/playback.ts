import { entryClass, refuse, refuseType, withEntry } from './internal/entry.js';
import { stringifyWithinBudget } from './internal/list_budget.js';
import { isAbsent, isNonArrayObject } from './internal/value_guards.js';
import { addon } from './native.js';
import type {
  PlaybackDiagnostics,
  PlaybackLoudnessMeterOptions,
  PlaybackRendererConfig,
  PlaybackRendererOptions,
  RenderPlaybackRequest,
  RenderPlaybackResult,
} from './types_playback.js';
import {
  assertAudioInput,
  assertAudioSamples,
  assertPositiveInteger,
  assertSampleRate,
  requestObject,
  requestOnly,
} from './validation.js';

type NativeHrtfSet = InstanceType<typeof addon.HrtfSet>;
type NativePlaybackRenderer = InstanceType<typeof addon.PlaybackRenderer>;
type NativePlaybackLoudnessMeter = InstanceType<typeof addon.PlaybackLoudnessMeter>;

function configJsonText(config: PlaybackRendererConfig): string {
  if (!isNonArrayObject(config)) {
    throw refuseType(`config must be a configuration object`);
  }
  const document = stringifyWithinBudget(config, 'config');
  if (typeof document !== 'string' || !document.startsWith('{')) {
    throw refuseType('config must serialize as an object');
  }
  return document;
}

/**
 * Reads {@link HrtfSet}'s private `native`. Mirrors
 * `normalizeSynthInstrument` in value_coercion.ts: TypeScript's `private` is a
 * compile-time rule, so one reviewed read here beats widening the class with a
 * handle accessor no caller wants.
 */
function nativeHrtf(hrtf: HrtfSet | undefined): NativeHrtfSet | undefined {
  if (isAbsent(hrtf)) {
    return undefined;
  }
  if (!(hrtf instanceof HrtfSet)) {
    throw refuseType('hrtf must be an HrtfSet instance');
  }
  return (hrtf as unknown as { native: NativeHrtfSet }).native;
}

/**
 * An HRTF set (SHRF v1): the direct-sound impulse responses and inter-aural
 * time delays a headphones-target {@link PlaybackRenderer} convolves each
 * virtual speaker's signal with.
 *
 * Built through one of the two static factories, never through `new`
 * directly. A renderer built from one keeps its own copy, so destroying this
 * handle right after construction is safe.
 */
@entryClass('HrtfSet')
export class HrtfSet {
  private native: NativeHrtfSet;
  private disposed = false;

  private constructor(native: NativeHrtfSet) {
    this.native = native;
  }

  /** The built-in SADIE II-derived HRTF set. Native only; WASM has no built-in set to embed. */
  static default(): HrtfSet {
    return new HrtfSet(addon.HrtfSet.default());
  }

  /**
   * Builds an HRTF set from SHRF v1 bytes.
   *
   * @throws SonareError with code `ErrorCode.InvalidFormat` when the bytes do not
   *   encode SHRF v1.
   */
  static fromBytes(bytes: Uint8Array): HrtfSet {
    return new HrtfSet(addon.HrtfSet.fromBytes(bytes));
  }

  /** Releases the native handle now instead of waiting for GC. Idempotent. */
  destroy(): void {
    if (this.disposed) {
      return;
    }
    this.disposed = true;
    this.native.destroy();
  }

  /**

   * Releases native resources; lets `using` free them automatically (needs TypeScript 5.2+

   * or a runtime with native explicit resource management; Node 22 does not parse `using`).

   */
  [Symbol.dispose](): void {
    this.destroy();
  }
}

/**
 * Renders decoded movie audio (mono / stereo / 5.1 / 7.1 PCM) to headphones
 * (binaural, head tracking, room model) or to stereo / 5.1 / 7.1 speakers
 * (upmix, loudness alignment, night-mode DRC, dialogue level, speaker
 * calibration, bass management).
 *
 * `config` follows `schemas/playback-renderer-config.schema.json`: every key
 * is either fixed at construction ("prepare") or adopted at the next
 * processed block ("realtime") — see {@link PlaybackRendererConfig}.
 */
@entryClass('PlaybackRenderer', ['processPlanar', 'processInterleaved', 'processSilence'])
export class PlaybackRenderer {
  private native: NativePlaybackRenderer;
  private disposed = false;

  constructor(options: PlaybackRendererOptions) {
    const fnName = 'PlaybackRenderer';
    requestObject(fnName, options, 'options', true);
    assertSampleRate(options.sampleRate);
    const maxBlockSize = options.maxBlockSize;
    if (!isAbsent(maxBlockSize)) {
      if (maxBlockSize === 0) {
        throw refuse(`maxBlockSize must not be 0; omit it for the default`);
      }
      assertPositiveInteger(maxBlockSize, 'maxBlockSize');
    }
    this.native = new addon.PlaybackRenderer(
      configJsonText(options.config),
      nativeHrtf(options.hrtf),
      options.sampleRate,
      maxBlockSize ?? undefined,
    );
  }

  /** Renders one planar block; every plane must carry the same frame count. */
  processPlanar(planes: Float32Array[]): Float32Array[] {
    return this.native.processPlanar(planes);
  }

  /**
   * Renders one planar block of silence for a host with no input connected yet. Every stage
   * advances as for a block of zeros through the active input layout, and the layout is neither
   * fixed nor switched, so under `"auto"` the first block carrying input still sets it. `frames`
   * must be an integer in `[0, maxBlockSize]`; 0 is a no-op.
   */
  processSilence(frames: number): Float32Array[] {
    return this.native.processSilence(frames);
  }

  /** Interleaved variant of {@link processPlanar}. */
  processInterleaved(samples: Float32Array, inChannels: number): Float32Array {
    return this.native.processInterleaved(samples, inChannels);
  }

  /**
   * Renders a whole interleaved buffer offline. The renderer is reset first, so the result equals
   * {@link renderPlayback} for the same configuration and head pose (reset keeps the head orientation), and {@link diagnostics} afterwards
   * describes this render. The result carries {@link numOutputChannels} interleaved channels.
   * An empty or non-finite `samples` is refused with a `RangeError` naming `samples`.
   */
  renderOffline(samples: Float32Array, inChannels: number): Float32Array {
    assertAudioSamples(samples);
    return this.native.renderOffline(samples, inChannels);
  }

  /**
   * Applies a configuration. Wrong field types and unknown keys raise TypeError.
   * Out-of-domain values or changes to prepare keys raise RangeError.
   */
  setConfig(config: PlaybackRendererConfig): void {
    this.native.setConfig(configJsonText(config), true);
  }

  /** The current complete configuration document. */
  config(): PlaybackRendererConfig {
    return this.native.config() as PlaybackRendererConfig;
  }

  /**
   * Publishes the listener head orientation in degrees: right-handed,
   * positive yaw turns the head right, positive pitch looks up, positive roll
   * lowers the right ear. Ignored by a speakers target. Each argument must be
   * a finite number representable by a 32-bit float.
   */
  setHeadOrientation(yawDeg: number, pitchDeg = 0, rollDeg = 0): void {
    this.native.setHeadOrientation(yawDeg, pitchDeg, rollDeg);
  }

  /**
   * Clears DSP state (filters, FIFOs, dynamics, convolution history, pending
   * input-layout drains). Configuration and head pose are kept.
   */
  reset(): void {
    this.native.reset();
  }

  /** Renderer latency in samples (headphones: near ear). Fixed at construction. */
  get latencySamples(): number {
    return this.native.latencySamples();
  }

  /**
   * Channel count of the active input layout. With `input.layout: "auto"`
   * this follows the channel count of the most recent non-empty
   * {@link processPlanar} / {@link processInterleaved} call (2 before the
   * first call).
   */
  get numInputChannels(): number {
    return this.native.inputChannels();
  }

  /** Channel count of the output target. */
  get numOutputChannels(): number {
    return this.native.outputChannels();
  }

  /** Largest block a process call accepts, as the native side resolved it (the library default when `maxBlockSize` was omitted). */
  get maxBlockSize(): number {
    return this.native.maxBlockSize();
  }

  /**
   * Inactive stages, per-stage latency, clamps, the active input layout, and
   * the layout-switch / truncated-drain counters.
   */
  diagnostics(): PlaybackDiagnostics {
    return this.native.diagnostics() as PlaybackDiagnostics;
  }

  /** Non-finite input samples replaced with 0 since construction. */
  get nonFiniteDiscardCount(): number {
    return this.native.nonFiniteDiscardCount();
  }

  /** Releases the native handle now instead of waiting for GC. Idempotent. */
  destroy(): void {
    if (this.disposed) {
      return;
    }
    this.disposed = true;
    this.native.destroy();
  }

  /**

   * Releases native resources; lets `using` free them automatically (needs TypeScript 5.2+

   * or a runtime with native explicit resource management; Node 22 does not parse `using`).

   */
  [Symbol.dispose](): void {
    this.destroy();
  }
}

/**
 * Integrated-loudness meter for multichannel program material (BS.1770
 * channel weights by channel count: 1, 2, 6 or 8), for measuring
 * `loudness.programLufs` ahead of a {@link PlaybackRenderer}.
 */
@entryClass('PlaybackLoudnessMeter', ['pushInterleaved'])
export class PlaybackLoudnessMeter {
  private native: NativePlaybackLoudnessMeter;
  private disposed = false;

  constructor(options: PlaybackLoudnessMeterOptions) {
    requestObject('PlaybackLoudnessMeter', options, 'options', true);
    this.native = new addon.PlaybackLoudnessMeter(options.numChannels, options.sampleRate);
  }

  /**
   * Feeds interleaved frames.
   *
   * @throws RangeError when the sample count is not a whole number of frames or a
   *   sample is non-finite.
   */
  pushInterleaved(samples: Float32Array): void {
    this.native.pushInterleaved(samples);
  }

  /**
   * Integrated loudness of everything pushed so far, in LUFS. `undefined` before
   * the first gating block; `-Infinity` while nothing passes the gate.
   */
  get integratedLufs(): number | undefined {
    return this.native.integratedLufs();
  }

  /** Releases the native handle now instead of waiting for GC. Idempotent. */
  destroy(): void {
    if (this.disposed) {
      return;
    }
    this.disposed = true;
    this.native.destroy();
  }

  /**

   * Releases native resources; lets `using` free them automatically (needs TypeScript 5.2+

   * or a runtime with native explicit resource management; Node 22 does not parse `using`).

   */
  [Symbol.dispose](): void {
    this.destroy();
  }
}

/**
 * Offline one-shot playback render: builds a renderer internally, feeds the
 * whole signal through it, and removes the renderer's own latency from the
 * front of the result so the output aligns with the input.
 * An empty or non-finite `samples` is refused with a `RangeError` naming `samples`.
 */
export function renderPlayback(request: RenderPlaybackRequest): RenderPlaybackResult;
export function renderPlayback(...args: unknown[]): RenderPlaybackResult {
  return withEntry('renderPlayback', () => {
    const request = requestOnly<RenderPlaybackRequest>('renderPlayback', args);
    assertAudioInput(request.samples, request.sampleRate, request);
    const { samples, channels } = addon.renderPlayback(
      request.samples,
      request.numChannels,
      request.sampleRate,
      configJsonText(request.config),
      nativeHrtf(request.hrtf),
      true,
    ) as { samples: Float32Array; channels: number };
    return { samples, numChannels: channels };
  });
}
