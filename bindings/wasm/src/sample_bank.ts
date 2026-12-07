import type { SampleDesc, SampleZoneDesc } from './instrument_types.js';
import { entryClass } from './internal/entry.js';
import { assertHandleLive } from './internal/handle_guard.js';
import { refuseSampleDescOrdinals } from './internal/synth_tokens.js';
import { projectModule, type WasmSampleBank } from './project_internal.js';

/**
 * Host-supplied PCM for the sample synthesis engine: a bank of float samples
 * plus key/velocity keymaps, bound alongside a {@link SynthPatch} whose
 * `engineMode` is `'sample'`.
 *
 * {@link Project.loadSoundFont} is the other door into sampled playback — it
 * parses a container and brings its own generator model. This one takes
 * waveforms a host already has, described by nothing but a keymap, so playing
 * them does not require authoring an SF2. Decoding is the caller's job, and
 * WASM has no host filesystem: the bank takes mono float frames from memory.
 *
 * A bank is built on the control thread and then read as immutable data. Add
 * every sample and zone BEFORE the bounce that binds it starts: the pool is
 * contiguous and moves as it grows, so a sample added while something sounds
 * invalidates the voices reading it.
 *
 * The embind handle is not garbage-collected, so release it with
 * {@link SampleBank.destroy} once every bounce that names it has finished.
 *
 * @example
 * ```ts
 * const bank = new SampleBank();
 * try {
 *   const index = bank.addSample(samples, { rootKey: 60, sourceRate: 44100 });
 *   bank.addZone({ sampleIndex: index });  // the whole keyboard
 *   const audio = project.bounce({
 *     totalFrames: 24000,
 *     synthInstruments: [{ instrument: { engineMode: 'sample', sampleSet: 0, sampleBank: bank } }],
 *   });
 * } finally {
 *   bank.destroy();
 * }
 * ```
 */
@entryClass('SampleBank', ['native'])
export class SampleBank {
  private readonly nativeHandle: WasmSampleBank;
  private released = false;

  private get native(): WasmSampleBank {
    assertHandleLive(this.released, 'SampleBank');
    return this.nativeHandle;
  }

  /**
   * Identity a binding names this bank by, so no raw pointer crosses into JS.
   * Hosts pass the `SampleBank` itself as `sampleBank`.
   *
   * @internal
   */
  readonly nativeId: number;

  /** Create an empty bank. */
  constructor() {
    this.nativeHandle = new (projectModule().SampleBank)();
    this.nativeId = this.native.id;
  }

  /**
   * Copy mono float frames into the bank and return the new sample's index,
   * which {@link SampleZoneDesc.sampleIndex} names. The frames are copied, so
   * the array may be reused afterwards.
   *
   * Loop points are clamped inside the sample and a loop mode whose loop
   * survives the clamp empty is dropped, so a malformed loop plays as an
   * unlooped sample rather than as a wrap over nothing. An empty array, and a
   * bank that would exceed 67,108,864 sample points, throw.
   *
   * A NaN or Inf frame or `fineTuneCents`, and a `sourceRate` that is not a positive
   * finite number of Hz (0 and negative rates included; omit it for the render's rate), throw too, and the
   * bank is left unchanged. Such a value is unattributable once stored: the
   * reader's interpolation spreads one bad frame across the whole sustain, and
   * a bad tuning offset renders the voice silent with no error raised.
   */
  addSample(data: Float32Array, desc: SampleDesc = {}): number {
    refuseSampleDescOrdinals(desc);
    return this.native.addSample(data, desc);
  }

  /**
   * Append a key/velocity rectangle to a keymap set, creating any sets below
   * it. A patch names a set; the first zone in it covering a note is the one
   * that sounds, except that two zones with staggered velocity ranges
   * (overlapping, neither containing the other) crossfade across the overlap.
   *
   * `sampleIndex` is required. Every bound defaults on its own (see {@link SampleZoneDesc}), so a
   * rectangle with no bounds is the whole keyboard at every velocity and narrowing one axis
   * leaves the other whole. A missing `sampleIndex`, one the bank does not have, an inverted
   * key or velocity range, and a `setIndex` at or above 4096 all throw.
   */
  addZone(zone: SampleZoneDesc): void {
    const { setIndex, ...rest } = zone;
    this.native.addZone(setIndex ?? 0, rest);
  }

  /** Samples added so far. */
  get sampleCount(): number {
    return this.native.sampleCount();
  }

  /** Keymap sets the bank has (one past the highest index used). */
  get setCount(): number {
    return this.native.setCount();
  }

  /** Release the underlying WASM object. Idempotent, as the Node facade is. */
  destroy(): void {
    if (this.released) {
      return;
    }
    this.released = true;
    this.nativeHandle.delete();
  }

  /** Releases the handle through {@link destroy}, so the instance works with `using`. */
  [Symbol.dispose](): void {
    this.destroy();
  }
}
