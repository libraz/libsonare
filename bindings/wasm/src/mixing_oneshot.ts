import { assertDeclaredKeys, refuse, refuseType, withEntry } from './internal/entry.js';
import { requireListBudget } from './internal/list_budget.js';
import { sampleNeed, withHeapNeed } from './internal/memory_budget.js';
import { mixMeterSnapshotFromNative } from './internal/mix_meter_snapshot.js';
import { panModeToNative } from './internal/mix_scene.js';
import { isAbsent, isNonArrayObject } from './internal/value_guards.js';
import { getSonareModule } from './module_state.js';
import type { MixResult, MixSceneDocument, MixScenePreset, PanMode } from './public_types.js';
import {
  assertAudioInput,
  assertFloatValue,
  assertSampleRate,
  requestOnly,
  requireBoolean,
} from './validation.js';

/** Names of the built-in mixing scene presets accepted by {@link mixingScenePreset}. */
export function mixingScenePresetNames(): MixScenePreset[] {
  return withEntry('mixingScenePresetNames', () => {
    return Array.from(getSonareModule().mixingScenePresetNames()) as MixScenePreset[];
  });
}

/**
 * Get a built-in mixing scene preset. The returned document loads directly into a {@link Mixer}
 * via {@link Mixer.fromJson}.
 *
 * @param name - Preset name (see {@link mixingScenePresetNames})
 * @returns The scene document
 * @throws TypeError when `name` is not a string; RangeError for an unknown preset name
 */
export function mixingScenePreset(name: MixScenePreset): MixSceneDocument {
  return withEntry('mixingScenePreset', () => {
    const names = withEntry('mixingScenePreset', () => mixingScenePresetNames());
    if (typeof name !== 'string') {
      throw refuseType(`name must be one of ${names.join(', ')}`);
    }
    if (!names.includes(name)) {
      throw refuse(`name must be one of ${names.join(', ')}`);
    }
    return JSON.parse(getSonareModule().mixingScenePresetJson(name)) as MixSceneDocument;
  });
}

/** One strip of {@link mixStereo}: a stereo pair and its mixer settings. */
export interface MixStereoStrip {
  /** Left input; every strip has the same length. */
  left: Float32Array;
  /** Right input; same length as `left`. */
  right: Float32Array;
  /** Input trim in dB. Default 0. */
  inputTrimDb?: number;
  /** Fader in dB. Default 0. */
  faderDb?: number;
  /** Pan position in `[-1, 1]`. Default 0 (centre). */
  pan?: number;
  /** Pan mode; absent keeps the strip's own (`'balance'`). Unknown token: `RangeError`. */
  panMode?: PanMode;
  /** Stereo width in `[0, 2]`. Default 1. */
  width?: number;
  /** Mute the strip. Default false. */
  muted?: boolean;
}

/** Inputs for the one-shot {@link mixStereo} facade. */
export interface MixStereoRequest {
  /** Strips to mix, in order; must not be empty. */
  strips: MixStereoStrip[];
  /** Sample rate in Hz, `[8000, 384000]`. Required. */
  sampleRate: number;
}

const STRIP_KEYS = [
  'left',
  'right',
  'inputTrimDb',
  'faderDb',
  'pan',
  'panMode',
  'width',
  'muted',
] as const;
const STRIP_NUMBER_KEYS = ['inputTrimDb', 'faderDb', 'pan', 'width'] as const;

/**
 * One-shot stereo mix of multiple strips through the routing graph + master bus.
 *
 * Each returned per-strip meter reflects only this single one-shot block. The
 * LUFS fields (`momentaryLufs`, `shortTermLufs`, `integratedLufs`) are
 * integrators whose windows that block does not fill, so they are absent; drive
 * a streaming {@link Mixer} block-by-block if you need meaningful loudness.
 *
 * The true-peak fields are not integrators and need no streaming: each is a
 * max-hold over the block just processed and is valid from the first one,
 * `-Infinity` only for silence. This facade mixes the whole input as a single block
 * and flushes the meters after it, so the reading matches `meteringTruePeakDbtp`
 * over the same signal exactly.
 *
 * @param request - Strips (each a stereo pair and its settings) and the sample rate
 * @throws TypeError for a wrong-typed or missing field or an unknown key; RangeError for no
 *   strips, unequal lengths, out-of-domain audio or rate, or an unknown pan mode
 */
export function mixStereo(request: MixStereoRequest): MixResult;
export function mixStereo(...args: unknown[]): MixResult {
  return withEntry('mixStereo', () => {
    const fnName = 'mixStereo';
    const req = requestOnly<MixStereoRequest>(fnName, args);
    if (!Array.isArray(req.strips)) {
      throw refuseType(`strips must be an array`);
    }
    assertSampleRate(req.sampleRate);
    requireListBudget(req.strips, 'strips');
    if (req.strips.length === 0) {
      throw refuse(`strips must not be empty`);
    }
    const left: Float32Array[] = [];
    const right: Float32Array[] = [];
    const options: Record<string, unknown[]> = {};
    req.strips.forEach((strip, index) => {
      const path = `strips[${index}]`;
      if (!isNonArrayObject(strip)) {
        throw refuseType(`${path} must be an object`);
      }
      assertDeclaredKeys(strip, STRIP_KEYS, path);
      const muted = isAbsent(strip.muted)
        ? undefined
        : requireBoolean(strip.muted, `${path}.muted`);
      const given: Record<string, unknown> = {};
      for (const key of STRIP_NUMBER_KEYS) {
        if (!isAbsent(strip[key])) {
          assertFloatValue(strip[key], `${path}.${key}`);
          given[key] = strip[key];
        }
      }
      assertAudioInput(strip.left, req.sampleRate, req, `${path}.left`);
      assertAudioInput(strip.right, req.sampleRate, req, `${path}.right`);
      if (strip.left.length !== strip.right.length) {
        throw refuse(`${path}.left and ${path}.right must have equal lengths`);
      }
      left.push(strip.left);
      right.push(strip.right);
      if (!isAbsent(strip.panMode)) {
        given.panMode = panModeToNative(strip.panMode, `${path}.panMode`);
      }
      if (muted !== undefined) {
        given.muted = muted;
      }
      for (const [key, value] of Object.entries(given)) {
        // A strip that leaves a field out stays at its default: the native array holds a hole.
        const column = options[key] ?? new Array(req.strips.length).fill(undefined);
        column[index] = value;
        options[key] = column;
      }
    });
    const call = () => getSonareModule().mixStereo(left, right, req.sampleRate, options);
    // Strips of unequal length are refused by the native reader, so only equal ones are sized.
    const length = left[0].length;
    const native = left.every((channel) => channel.length === length)
      ? withHeapNeed(
          sampleNeed('strips', length, req.sampleRate, (n) => 8 * n * (left.length + 1)),
          call,
        )
      : call();
    return {
      left: native.left,
      right: native.right,
      sampleRate: native.sampleRate,
      meters: native.meters.map(mixMeterSnapshotFromNative),
    };
  });
}
