import type { ClipPageSampleRequest } from './clip_page_streamer.js';
import {
  automationCurveCode,
  panLawCode,
  panModeCode,
  resolveEnumOrdinal,
  sendTimingCode,
  sidechainCheckFromCode,
  sidechainSourceKindCode,
  trackMonitorModeCode,
} from './codes.js';
import { ErrorCode } from './errors.js';
import {
  ARTICULATIONS,
  CONTROLLER_AXES,
  CONTROLLER_INPUTS,
  MPE_DIMENSIONS,
  NOTE_TRACKINGS,
  PART_RIG_MODES,
} from './instrument_types.js';
import { capturePunchBound } from './internal/capture_punch.js';
import { CHANNEL_LAYOUT_VALUES } from './internal/channel_layout.js';
import { bindNativeClipPageProvider } from './internal/clip_page_native.js';
import {
  markerFromNative,
  meterTelemetryFromNative,
  midiClipsToNative,
  nativeClip,
  nativeMarker,
  parameterInfoFromNative,
  telemetryFromNative,
} from './internal/engine_native.js';
import {
  codedError,
  entryClass,
  invalidState,
  mergeRespelled,
  nameNativeError,
  type Respelled,
  refuse,
  refuseType,
} from './internal/entry.js';
import { eqBandJson } from './internal/eq_band_json.js';
import { externalMidiEvent } from './internal/external_midi.js';
import { assertHandleLive } from './internal/handle_guard.js';
import { requireListBudget, stringifyWithinBudget } from './internal/list_budget.js';
import { assignMarkerIds } from './internal/marker_ids.js';
import {
  MAX_OFFLINE_AUDIO_SAMPLES,
  sampleNeed,
  withChannelsHeap,
  withHeapNeedWhen,
} from './internal/memory_budget.js';
import { assertMidiCcBindingBytes } from './internal/midi_cc_binding.js';
import { midiFxConfigJson } from './internal/midi_fx_config.js';
import {
  assertMidiBankShape,
  assertMidiByteShape,
  assertMidiNumberShapes,
  assertMidiWordListShapes,
} from './internal/midi_shape.js';
import { mixSceneBusToNative, mixSceneStripToNative } from './internal/mix_scene.js';
import { optionalCount, optionalId } from './internal/optional_ints.js';
import { deinterleavePlanes } from './internal/pod_config.js';
import { withRespelled } from './internal/respell.js';
import { refuseBuiltinSynthOrdinals } from './internal/synth_tokens.js';
import { UMP_MAX_WORDS } from './internal/ump_events.js';
import { isAbsent, isNonArrayObject, UINT32_MAX } from './internal/value_guards.js';
import { getSonareModule } from './module_state.js';
import type {
  Articulation,
  BuiltinSynthConfig,
  ControllerBinding,
  MpeDimension,
  NoteTracking,
  PartRigRequest,
  ProjectMidiCcBinding,
  Sf2InstrumentConfig,
  SynthPatch,
} from './project.js';
import type { ProjectTimeline } from './project_class.js';
import {
  automationPointValue,
  normalizePartRig,
  normalizeSynthInstrument,
  projectTimelineNativeId,
} from './project_internal.js';
import type {
  EqBandInput,
  MixSceneBusInput,
  MixSceneStripInput,
  PanLaw,
  PanMode,
  SidechainCheck,
  SurroundPan,
  UmpWords,
} from './public_types.js';
import type {
  CaptureArmState,
  CaptureOptions,
  ClipPageProviderOptions,
  EngineAutomationPoint,
  EngineBounceOptions,
  EngineBounceResult,
  EngineBus,
  EngineCapabilities,
  EngineCaptureStatus,
  EngineClip,
  EngineFreezeOptions,
  EngineFreezeResult,
  EngineGraphSpec,
  EngineInputMonitor,
  EngineInputMonitorInput,
  EngineLoop,
  EngineMarker,
  EngineMarkerInput,
  EngineMeterTelemetry,
  EngineMetronomeConfig,
  EngineMidiClipSchedule,
  EngineParameterInfo,
  EngineProcessOptions,
  EngineProcessWithMonitorResult,
  EngineScopeTelemetry,
  EngineSetParameterOptions,
  EngineTelemetry,
  EngineTempoSegment,
  EngineTimeSignatureSegment,
  EngineTrackLane,
  EngineTrackMonitorMode,
  EngineTrackSend,
  EngineTransportState,
  ExternalMidiEvent,
  InsertBypassState,
  InsertParamValue,
  MidiFxConfig,
  RealtimeEngineConfig,
  RenderOfflineRequest,
  SidechainSource,
  StripRef,
  TrackSoloMuteState,
} from './public_types_engine.js';
import type { MidiBank } from './public_types_midi_messages.js';
import type {
  WasmClipPageProvider,
  WasmEngineBus,
  WasmEngineTrackSend,
  WasmRealtimeEngine,
} from './sonare.js';
import {
  assertFloatValue,
  assertString,
  optionalBoolean,
  requestObject,
  requireBoolean,
  resolveRenderFrame as resolveWireRenderFrame,
} from './validation.js';

export type {
  CaptureArmState,
  CaptureOptions,
  CapturePunch,
  ClipPageProviderOptions,
  EngineAutomationPoint,
  EngineBounceOptions,
  EngineBounceResult,
  EngineBus,
  EngineCapabilities,
  EngineCaptureSource,
  EngineCaptureStatus,
  EngineClip,
  EngineDither,
  EngineFreezeOptions,
  EngineFreezeResult,
  EngineGraphConnection,
  EngineGraphMix,
  EngineGraphNode,
  EngineGraphNodeType,
  EngineGraphParameterBinding,
  EngineGraphSpec,
  EngineInputMonitor,
  EngineInputMonitorInput,
  EngineLoop,
  EngineMarker,
  EngineMarkerInput,
  EngineMeterTelemetry,
  EngineMetronomeConfig,
  EngineMidiClipSchedule,
  EngineMidiEvent,
  EngineParameterInfo,
  EngineProcessOptions,
  EngineProcessWithMonitorResult,
  EngineScopeTelemetry,
  EngineSetParameterOptions,
  EngineTelemetry,
  EngineTelemetryError,
  EngineTelemetryType,
  EngineTempoSegment,
  EngineTimeSignatureSegment,
  EngineTrackLane,
  EngineTrackMonitorMode,
  EngineTrackSend,
  EngineTransportState,
  ExternalMidiEvent,
  InsertBypassState,
  InsertParamValue,
  MarkerKind,
  MidiFxConfig,
  RealtimeEngineConfig,
  RenderOfflineRequest,
  SidechainSource,
  StripRef,
  TrackSoloMuteState,
} from './public_types_engine.js';

/** The native layer takes an absent frame as `undefined`; the shared resolver spells it -1. */
function resolveRenderFrame(renderFrame: number | null | undefined): number | undefined {
  const frame = resolveWireRenderFrame(renderFrame);
  return frame < 0 ? undefined : frame;
}

/** Engine ABI version this wrapper was written against; an internal mirror, not part of any package entry. */
export const EXPECTED_ENGINE_ABI_VERSION = 4;

/** Most lanes {@link RealtimeEngine.setTrackLanes} accepts (`SONARE_ENGINE_MAX_TRACK_LANES`). */
export const MAX_TRACK_LANES = 32;

const UMP_WORD_MIN = -0x80000000;

// A word may be spelled `(0x4 << 28) | …`, which is a signed int once bit 31 is
// set, so the signed 32-bit range is accepted alongside the unsigned one.
function assertUmpWords(words: UmpWords, count: number): UmpWords {
  if (count < 1 || count > UMP_MAX_WORDS) {
    throw refuse(`words must hold 1 to ${UMP_MAX_WORDS} words`);
  }
  for (let i = 0; i < count; i++) {
    const word = words[i];
    if (typeof word !== 'number') {
      throw refuseType(`words[${i}] must be an integer`);
    }
    if (!Number.isInteger(word) || word < UMP_WORD_MIN || word > UINT32_MAX) {
      throw refuse(`words[${i}] must be an integer in [${UMP_WORD_MIN}, ${UINT32_MAX}]`);
    }
  }
  return words;
}

const DITHERS = { rpdf: 1, tpdf: 2, noiseShaped: 3 } as const;
/** Longest explicit metronome click, one second at the highest supported rate (`sonare_c_types_engine.h`). */
const METRONOME_CLICK_SAMPLES_MAX = 384000;
const GRAPH_NODE_TYPES = { passThrough: 0, gain: 1 } as const;
const GRAPH_MIXES = { replace: 0, add: 1 } as const;
const CAPTURE_SOURCES = { output: 0, input: 1 } as const;

/** Runs an existing token resolver after refusing an ordinal, which is never a public spelling. */
function noOrdinal(argName: string, value: unknown, tokens: readonly string[]): void {
  if (typeof value === 'number') {
    throw refuseType(`${argName} must be one of ${tokens.join(', ')}`);
  }
}

/** A graph node name: a string, and never empty. */
function graphName(path: string, value: unknown): void {
  if (typeof value !== 'string') {
    throw refuseType(`${path} must be a string`);
  }
  if (value === '') {
    throw refuse(`${path} must not be empty`);
  }
}

/** An optional id that names a bus: absent routes to the master mix, so an explicit `0` is refused. */
function optionalBusId(argName: string, value: unknown): number {
  return optionalId(argName, value, 'to route to the master mix') ?? 0;
}

function requireObject(argName: string, value: unknown): void {
  if (!isNonArrayObject(value)) {
    throw refuseType(`${argName} must be an object`);
  }
}

/** The native engine resolves omitted sizes to its defaults. */
interface ResolvedEngineConfig {
  sampleRate: number;
  maxBlockSize: number | undefined;
  commandCapacity: number | undefined;
  telemetryCapacity: number | undefined;
  maxChannels: number | undefined;
}

function normalizeEngineConfig(
  requestName: 'RealtimeEngine' | 'prepare',
  config: unknown,
): ResolvedEngineConfig {
  const request = requestObject(requestName, config as RealtimeEngineConfig, 'config', true);
  const sampleRate = request.sampleRate;
  if (typeof sampleRate !== 'number') {
    throw refuseType(`sampleRate must be an integer`);
  }
  // The engine refuses a rate outside its supported integer range in its own text.
  return {
    sampleRate,
    maxBlockSize: request.maxBlockSize,
    commandCapacity: optionalCount('commandCapacity', request.commandCapacity),
    telemetryCapacity: optionalCount('telemetryCapacity', request.telemetryCapacity),
    maxChannels: request.maxChannels,
  };
}

/** Reads the `withMonitor` flag of a `process` / `processPrepared` options bag. */
// A frozen options object cannot change once validated, so a render loop reusing one skips the key scan.
const validatedFrozenProcessOptions = new WeakSet<object>();

function engineProcessMonitor(
  requestName: 'process' | 'processPrepared',
  options: EngineProcessOptions,
): boolean {
  if (validatedFrozenProcessOptions.has(options)) {
    return options.withMonitor === true;
  }
  requestObject(requestName, options, 'options', true);
  const withMonitor = optionalBoolean(options.withMonitor, 'withMonitor', false);
  if (Object.isFrozen(options)) {
    validatedFrozenProcessOptions.add(options);
  }
  return withMonitor;
}

function normalizeRenderOfflineRequest(request: RenderOfflineRequest): {
  channels: Float32Array[];
  blockSize: number | undefined;
  finalize: boolean;
} {
  requestObject('renderOffline', request, 'request', true);
  if (Array.isArray(request.channels)) {
    requireListBudget(request.channels, 'channels');
  }
  for (const [plane, channel] of (request.channels ?? []).entries()) {
    for (let i = 0; i < (channel?.length ?? 0); i++) {
      if (!Number.isFinite(channel[i])) {
        throw refuse(`channels[${plane}] contains a non-finite sample at index ${i}`);
      }
    }
  }
  return {
    channels: request.channels,
    blockSize: request.blockSize,
    finalize: optionalBoolean(request.finalize, 'finalize', true),
  };
}

/** Engine ABI agreement and host transport support; internal to the engine and worklet node. */
export function engineCapabilities(): EngineCapabilities {
  const abiVersion = getSonareModule().engineAbiVersion();
  const sharedArrayBuffer = typeof globalThis.SharedArrayBuffer === 'function';
  const atomics = typeof globalThis.Atomics === 'object';
  const audioWorklet =
    typeof AudioWorkletNode !== 'undefined' ||
    typeof (globalThis as typeof globalThis & { AudioWorkletProcessor?: unknown })
      .AudioWorkletProcessor !== 'undefined';
  return {
    engineAbiVersion: abiVersion,
    expectedEngineAbiVersion: EXPECTED_ENGINE_ABI_VERSION,
    abiCompatible: abiVersion === EXPECTED_ENGINE_ABI_VERSION,
    sharedArrayBuffer,
    atomics,
    audioWorklet,
    mode: sharedArrayBuffer && atomics ? 'sab' : 'postMessage',
  };
}

/**
 * An optional engine count whose native `0` is a sentinel: absent stays `undefined`, and `0`, a
 * negative or a value past `max` is refused out of domain under the path the caller typed.
 */
function engineCount(path: string, value: unknown, max?: number): number | undefined {
  if (isAbsent(value)) {
    return undefined;
  }
  const name = path.slice(path.lastIndexOf('.') + 1);
  if (typeof value !== 'number') {
    throw refuseType(`${name} must be an integer`);
  }
  if (!Number.isInteger(value)) {
    throw refuse(`${name} must be an integer`);
  }
  if (value < 1 || (max !== undefined && value > max)) {
    throw refuse(
      max === undefined
        ? `${path} must be an integer of at least 1`
        : `${path} must be an integer in [1, ${max}]`,
    );
  }
  return value;
}

/** A strip address resolved against the engine: a track id or the master strip. */
type StripTarget = { master: false; trackId: number } | { master: true };

function stripTarget(ref: StripRef): StripTarget {
  if (typeof ref === 'number') {
    return { master: false, trackId: ref };
  }
  if (typeof ref !== 'string') {
    throw refuseType(`ref must be a track id or 'master'`);
  }
  if (ref === 'master') {
    return { master: true };
  }
  throw refuse(`ref must be a track id or 'master'`);
}

function trackOnly(ref: StripRef): number {
  const target = stripTarget(ref);
  if (target.master) {
    throw refuse('the master strip has no such setter');
  }
  return target.trackId;
}

function sidechainSourceArg(
  requestName:
    | 'setStripSidechain'
    | 'setBusSidechain'
    | 'canSetStripSidechain'
    | 'canSetBusSidechain',
  source: SidechainSource,
): { kind: number; id: number } {
  requestObject(requestName, source, 'source', true);
  if (typeof source.kind !== 'string') {
    throw refuseType(`source.kind must be one of track, bus`);
  }
  if (typeof source.id !== 'number') {
    throw refuseType(`source.id must be an integer`);
  }
  const kind = sidechainSourceKindCode(source.kind, 'source.kind');
  if (source.id === 0) {
    throw refuse(`source.id must not be 0 (pass null to remove the binding)`);
  }
  return { kind, id: source.id };
}

function bypassState(
  requestName: 'setStripInsertBypassed' | 'setBusInsertBypassed',
  state: InsertBypassState,
): { bypassed: boolean; resetOnBypass: boolean } {
  requestObject(requestName, state, 'state', true);
  return {
    bypassed: requireBoolean(state.bypassed, 'bypassed'),
    resetOnBypass: optionalBoolean(state.resetOnBypass, 'resetOnBypass', false),
  };
}

function insertParam(
  requestName:
    | 'setStripInsertParam'
    | 'setBusInsertParam'
    | 'applyStripInsertParamNow'
    | 'applyBusInsertParamNow'
    | 'restoreStripInsertParam'
    | 'restoreBusInsertParam',
  param: InsertParamValue,
): InsertParamValue {
  requestObject(requestName, param, 'param', true);
  if (typeof param.name !== 'string') {
    throw refuseType(`param.name must be a string`);
  }
  if (typeof param.value !== 'number') {
    throw refuseType(`param.value must be a number`);
  }
  return param;
}

/** One bank-select byte, refused under the key the caller wrote rather than the native name. */
function bankByte(value: unknown, argName: string): number {
  if (typeof value !== 'number') {
    throw refuseType(`${argName} must be an integer`);
  }
  if (!Number.isInteger(value) || value < 0 || value > 127) {
    throw refuse(`${argName} must be an integer in [0, 127]`);
  }
  return value;
}

function programBank(
  requestName: 'pushMidiProgram' | 'pushMidiInputProgram',
  bank: MidiBank | undefined,
): { bankValid: boolean; bankMsb: number; bankLsb: number } {
  if (bank === undefined) {
    return { bankValid: false, bankMsb: 0, bankLsb: 0 };
  }
  if (!isNonArrayObject(bank)) {
    throw refuseType('bank must be a { msb, lsb } object');
  }
  const record = requestObject(requestName, bank, 'bank', true);
  return {
    bankValid: true,
    bankMsb: bankByte(record.msb, 'bank.msb'),
    bankLsb: bankByte(record.lsb, 'bank.lsb'),
  };
}

// The strip setters read the bare strip or bus object, the element a scene holds at strips[i] / buses[i].
function stripSettingsJson(settings: MixSceneStripInput): string {
  return stringifyWithinBudget(mixSceneStripToNative(settings, 'settings'), 'settings');
}

function busSettingsJson(settings: MixSceneBusInput): string {
  return stringifyWithinBudget(mixSceneBusToNative(settings, 'settings'), 'settings');
}

function bandJson(band: unknown): string {
  requireObject('band', band);
  return eqBandJson(band as object);
}

/** A config object that must not repeat the destination id the call already names. */
function withoutDestinationId<T extends object>(config: T): T {
  if (
    typeof config === 'object' &&
    config !== null &&
    (config as { destinationId?: unknown }).destinationId !== undefined
  ) {
    throw refuseType('destinationId is the first argument; remove it from the config');
  }
  return config;
}

/** `kEngineBounceLiveFloatCopies` / `kEngineBounceDitherLiveFloatCopies` in src/util/resource_limits.h. */
const BOUNCE_LIVE_FLOAT_COPIES = 3;
const BOUNCE_DITHER_LIVE_FLOAT_COPIES = 4;
/** `kMaxEngineOfflinePeakBytes` in src/util/resource_limits.h. */
const MAX_ENGINE_OFFLINE_PEAK_BYTES = 1024 * 1024 * 1024;

/** Whether `engine_bounce_shape_fits` admits this many frames at this width. */
function bounceShapeFits(frames: number, channels: number, dithering: boolean): boolean {
  const samples = frames * channels;
  const copies = dithering ? BOUNCE_DITHER_LIVE_FLOAT_COPIES : BOUNCE_LIVE_FLOAT_COPIES;
  return (
    frames >= 1 &&
    samples <= MAX_OFFLINE_AUDIO_SAMPLES &&
    samples * 4 * copies <= MAX_ENGINE_OFFLINE_PEAK_BYTES
  );
}

/**
 * Sample-accurate realtime engine: clips, MIDI instruments, a track mixer and
 * automation, rendered block by block or offline.
 *
 * Strips are addressed by a {@link StripRef}: a number is a track id and
 * `'master'` is the master strip; buses have their own `setBus*` family.
 *
 * Errors follow one rule across the methods:
 * - A call refused for its own argument (an out-of-range value, an unknown or
 *   wrong-kind track, bus, insert, destination or parameter id or name, a
 *   malformed patch or strip, an unknown request key or `engineParams` key)
 *   throws a `RangeError` (`TypeError` for a value of the wrong type or an
 *   unknown request key), never a `SonareError`.
 * - A call refused because of state earlier calls left (a full binding table,
 *   rack or pool, a queued SysEx the new instrument cannot prepare) throws a
 *   `SonareError` with `ErrorCode.InvalidState`; a call on a destroyed engine
 *   does too.
 * - A full command queue or payload ring, and a failed allocation, throw a
 *   `SonareError` with `ErrorCode.OutOfMemory`; a feature compiled out of the
 *   build throws `ErrorCode.NotSupported`.
 */
@entryClass('RealtimeEngine', [
  'process',
  'processPrepared',
  'native',
  'laneIndexOf',
  'normalizeSends',
])
export class RealtimeEngine {
  private nativeHandle: WasmRealtimeEngine;
  private released = false;
  /** Lowest id `setMarkers` may assign; never moves back, so an id is not reused. */
  private nextMarkerId = 1;

  private get native(): WasmRealtimeEngine {
    assertHandleLive(this.released, 'RealtimeEngine');
    return this.nativeHandle;
  }
  private sampleRate: number;
  private captureBuffer: { numChannels: number; capacityFrames: number } | undefined;
  // Track ids in lane order, as the last `setTrackLanes` declared them; unknown once a
  // project timeline installed its own lanes.
  private laneOrder: number[] | undefined = [];

  /**
   * @param config - Engine settings; `sampleRate` is required and an unknown key
   *   is a `TypeError`.
   */
  constructor(config: RealtimeEngineConfig) {
    const settings = normalizeEngineConfig('RealtimeEngine', config);
    const module = getSonareModule();
    const capabilities = engineCapabilities();
    if (!capabilities.abiCompatible) {
      throw codedError(
        ErrorCode.AbiMismatch,
        `Engine ABI mismatch: wasm=${capabilities.engineAbiVersion}, expected=${capabilities.expectedEngineAbiVersion}`,
      );
    }
    this.sampleRate = settings.sampleRate;
    this.nativeHandle = new module.RealtimeEngine(
      settings.sampleRate,
      settings.maxBlockSize,
      settings.commandCapacity,
      settings.telemetryCapacity,
      settings.maxChannels,
    );
  }

  /**
   * Size the engine's queues and scratch for a sample rate and block size. It
   * takes the same object, defaults and refusals as the constructor.
   *
   * `commandCapacity` must not exceed 65536 and `telemetryCapacity` must not
   * exceed 16384; a larger value throws and leaves the engine untouched. The
   * telemetry number is not a queue depth paid for one-for-one: the engine
   * reserves that many meter records per metered lane, so its memory cost is
   * far larger than the number given here.
   */
  prepare(config: RealtimeEngineConfig): void {
    const settings = normalizeEngineConfig('prepare', config);
    this.native.prepare(
      settings.sampleRate,
      settings.maxBlockSize,
      settings.commandCapacity,
      settings.telemetryCapacity,
      settings.maxChannels,
    );
    this.sampleRate = settings.sampleRate;
  }

  /**
   * Queue a sample-accurate parameter change.
   * A reserved mixer id (`0x4d58xxxx`) other than a master id names no strip and
   * throws a `RangeError`; resolve ids with {@link resolveStripAutomationId},
   * {@link resolveBusAutomationId} and {@link resolveStripInsertAutomationId}.
   * A non-boolean `smoothed` or an unknown key is a `TypeError`.
   *
   * @param options - `smoothed: true` ramps to the value over the engine smoothing time
   *   ({@link setParamSmoothingMs}), starting from the value the target holds, so a first set
   *   glides too; the ramp's target (not its in-flight position) becomes the base value. Default
   *   `false`.
   *
   * Without `smoothed` the change is a step; a reserved target — fader, pan, width, insert or
   * instrument parameter — de-zippers every change over its fixed 5 ms. On a reserved target a
   * smoothed ramp feeds that 5 ms glide, so the two cascade and the value settles slightly later
   * than the ramp time alone. When every engine smoother slot is busy, a smoothed change steps
   * instead and the telemetry reports a `smoothedParameterCapacity` error.
   */
  setParameter(
    paramId: number,
    value: number,
    renderFrame?: number,
    options?: EngineSetParameterOptions,
  ): void {
    let smoothed = false;
    if (options !== undefined) {
      requestObject('setParameter', options, 'options', true);
      smoothed = optionalBoolean(options.smoothed, 'smoothed', false);
    }
    this.native.setParameter(
      paramId,
      value,
      resolveRenderFrame(renderFrame),
      smoothed ? true : undefined,
    );
  }

  /**
   * Set the ramp time (ms) of `setParameter` with `smoothed: true` on every target, reserved ones
   * included; it retimes ramps already running. The default is 20 ms, and `0` makes a smoothed
   * change a step. The time is one time constant: about 63% of the way at the set time. MIDI-CC
   * mappings apply their values directly. A reserved target — fader, pan, width, insert or
   * instrument parameter — keeps its fixed 5 ms glide under the ramp whatever this is set to.
   * A track, bus or master fader ramps its linear gain while its value stays in dB, so the time
   * a fade takes does not depend on how far below audibility it starts; every other target
   * ramps in its own unit.
   */
  setParamSmoothingMs(smoothingMs: number): void {
    this.native.setParamSmoothingMs(smoothingMs);
  }

  /** Lane index of a declared track; the native setters still address lanes by position. */
  private laneIndexOf(trackId: number): number {
    if (typeof trackId !== 'number') {
      throw refuseType(`trackId must be an integer`);
    }
    if (this.laneOrder === undefined) {
      throw invalidState(
        `the lane order is unknown after a project timeline was applied; declare the lanes with setTrackLanes first`,
      );
    }
    const index = this.laneOrder.indexOf(trackId);
    if (index < 0) {
      throw refuse('trackId must be the id of a track in this engine');
    }
    return index;
  }

  /**
   * Queue a track's solo/mute state. An armed PFL/AFL cue ({@link setTrackMonitorMode}) is folded
   * into the program output by `process()` / `processPrepared()` and kept separate by the
   * `WithMonitor` variants; offline renders, bounces and freezes never include it.
   *
   * The track must be declared through {@link setTrackLanes}: an unknown id is a `RangeError`,
   * and after {@link applyProjectTimeline} the call throws `InvalidState` until the lanes are
   * declared again.
   */
  setTrackSoloMute(trackId: number, state: TrackSoloMuteState, renderFrame?: number): void {
    requestObject('setTrackSoloMute', state, 'state', true);
    this.native.setSoloMute(
      this.laneIndexOf(trackId),
      requireBoolean(state.solo, 'solo'),
      requireBoolean(state.mute, 'mute'),
      resolveRenderFrame(renderFrame),
    );
  }

  /**
   * Queue a per-track PFL/AFL monitor tap mode change. `mode` is a string; an
   * ordinal is a `TypeError`. The track must be declared through
   * {@link setTrackLanes}, as for {@link setTrackSoloMute}.
   *
   * `process()` and `processPrepared()` fold the armed cue into the program output, so the
   * tapped lane is counted twice there; the `WithMonitor` variants keep the cue separate.
   * Offline renders, bounces and freezes never include the cue.
   */
  setTrackMonitorMode(trackId: number, mode: EngineTrackMonitorMode, renderFrame?: number): void {
    this.native.setTrackMonitorMode(
      this.laneIndexOf(trackId),
      trackMonitorModeCode(mode, 'mode'),
      resolveRenderFrame(renderFrame),
    );
  }

  /**
   * Replaces the realtime MIDI clip schedule. Failure leaves the previously accepted schedule in place.
   */
  setMidiClips(clips: readonly EngineMidiClipSchedule[]): void {
    this.native.setMidiClips(midiClipsToNative(clips) as never);
  }

  /**
   * Bind the built-in synth to a MIDI destination; `config` defaults to a sine patch.
   * A binding is applied at a block boundary; for a frame-exact switch, bind both instruments ahead of time and switch with timed MIDI, or use a timed program change.
   */
  setBuiltinInstrument(
    destinationId?: number | null,
    config: Omit<BuiltinSynthConfig, 'destinationId'> = {},
  ): void {
    withoutDestinationId(config);
    refuseBuiltinSynthOrdinals(config);
    this.native.setBuiltinInstrument(destinationId ?? 0, config);
  }

  /**
   * Bind the patch-driven NativeSynth to a realtime MIDI destination. `patch`
   * is a {@link SynthPatch} (a preset is named by its `preset` field, e.g.
   * `{ preset: 'sawLead' }`; see {@link synthPresetNames}), resolving exactly
   * like {@link Project.bounce} with `synthInstruments`. Live note/CC commands and
   * scheduled MIDI clips routed to that destination render through the synth.
   * Unknown preset names throw.
   *
   * An `engineMode: 'sample'` patch also carries the {@link SampleBank} its
   * keymap names. The synth takes a share of the bank, so it may be released
   * right after this call; a sample patch bound without one renders silence.
   *
   * Replacing a bound instrument takes effect at the next render block,
   * whether or not the transport is rolling. The outgoing instrument's
   * sounding notes fade out over 10 ms. The incoming instrument starts from its
   * default channel state (program, bank, controllers); a host that needs the
   * current position's state resends it with {@link pushMidiUmp} after this call.
   * A binding is applied at a block boundary; for a frame-exact switch, bind both instruments ahead of time and switch with timed MIDI, or use a timed program change.
   */
  setSynthInstrument(destinationId?: number | null, patch: SynthPatch = {}): void {
    this.native.setSynthInstrument(
      destinationId ?? 0,
      normalizeSynthInstrument(withoutDestinationId(patch)),
    );
  }

  /**
   * Load (parse) SoundFont 2 bytes into the engine so SF2 instruments can be
   * bound with {@link setSf2Instrument}. The host fetches the `.sf2` and
   * passes the raw bytes; they are copied into linear memory for the call and
   * not referenced afterwards. Replaces any previously loaded SoundFont.
   */
  loadSoundFont(data: Uint8Array): void {
    if (data instanceof Uint8Array && data.length === 0) {
      throw refuse('data must not be empty');
    }
    this.native.loadSoundFont(data);
  }

  /**
   * Bind a GS-compatible SoundFont player to a realtime MIDI destination, fed
   * by the engine's loaded SoundFont ({@link loadSoundFont}). Live note/CC
   * commands and scheduled MIDI clips routed to that destination render
   * through the player (16 MIDI channels, channel 10 drums, GS NRPN part
   * edits, GS/GM SysEx resets). Without a loaded SoundFont — or for programs
   * the SoundFont does not cover — notes play through the built-in
   * synthesizer GM fallback bank (the data-free floor).
   *
   * Replacing a bound instrument takes effect at the next render block,
   * whether or not the transport is rolling. The outgoing instrument's
   * sounding notes fade out over 10 ms. The incoming instrument starts from its
   * default channel state (program, bank, controllers); a host that needs the
   * current position's state resends it with {@link pushMidiUmp} after this call.
   * A binding is applied at a block boundary; for a frame-exact switch, bind both instruments ahead of time and switch with timed MIDI, or use a timed program change.
   */
  setSf2Instrument(
    destinationId?: number | null,
    config: Omit<Sf2InstrumentConfig, 'destinationId'> = {},
  ): void {
    this.native.setSf2Instrument(destinationId ?? 0, withoutDestinationId(config));
  }

  /**
   * Clears the instrument bound to `destinationId` (default 0). Its sounding notes are released and the
   * output fades out over 10 ms. Do not call concurrently with {@link process}.
   */
  clearMidiInstrument(destinationId?: number | null): void {
    this.native.clearMidiInstrument(destinationId ?? 0);
  }

  /** Number of bound MIDI instruments. */
  get midiInstrumentCount(): number {
    return this.native.midiInstrumentCount();
  }

  /**
   * Bind a live MIDI controller (7/14-bit CC, RPN or NRPN) to an engine
   * automation parameter. The MIDI event still reaches the destination
   * instrument; when bound, its value is also mapped into
   * `[minValue, maxValue]` for `paramId`.
   */
  bindMidiCc(binding: ProjectMidiCcBinding): void {
    assertMidiCcBindingBytes(binding);
    this.native.bindMidiCc(binding);
  }

  /**
   * Removes every live MIDI CC / RPN / NRPN binding.
   * @throws SonareError with OutOfMemory if allocation fails. The existing bindings remain active.
   */
  clearMidiCcBindings(): void {
    this.native.clearMidiCcBindings();
  }

  /** Returns a detached copy of the MIDI CC, RPN and NRPN bindings. Order is unspecified. */
  midiCcBindings(): Array<ProjectMidiCcBinding & { consume: boolean }> {
    return this.native.midiCcBindings();
  }

  /**
   * Replace a destination instrument's controller profile with a named preset
   * (see {@link controllerProfileNames}). Installing a profile drops every
   * channel's accumulated axis values: the new bindings say nothing about what
   * the old ones had reached. An unknown name throws, and so does a destination
   * with no instrument or one whose instrument holds no profile.
   */
  setControllerProfile(destinationId: number, presetName: string): void {
    this.native.setControllerProfile(destinationId, presetName);
  }

  /** Add one {@link ControllerBinding} on top of the destination's current profile; `input` and `axis` are strings. */
  bindController(destinationId: number, binding: ControllerBinding): void {
    noOrdinal('binding.input', binding?.input, CONTROLLER_INPUTS);
    noOrdinal('binding.axis', binding?.axis, CONTROLLER_AXES);
    this.native.bindController(destinationId, binding);
  }

  /**
   * Drop every binding of the destination's controller profile. The instrument
   * keeps a profile; it resolves nothing until something is bound again.
   */
  clearControllerBindings(destinationId: number): void {
    this.native.clearControllerBindings(destinationId);
  }

  /**
   * Number of bindings the controller profile of the instrument at `destinationId` currently holds.
   */
  controllerBindingCount(destinationId: number): number {
    return this.native.controllerBindingCount(destinationId);
  }

  /**
   * Whether note-on velocity is expression for this instrument. No fixed
   * default is possible — a wind controller ships sending breath-derived
   * velocity on one model and a constant on the next — so each preset states it
   * and a host building its own profile sets it. When false the synth takes
   * every note at full scale and the bound axes carry the dynamics alone.
   */
  setControllerVelocityMeaningful(
    destinationId: number,
    controllerVelocityMeaningful: boolean,
  ): void {
    this.native.setControllerVelocityMeaningful(
      destinationId,
      requireBoolean(controllerVelocityMeaningful, 'controllerVelocityMeaningful'),
    );
  }

  /**
   * Reads back whether note-on velocity is expression for the instrument at `destinationId`
   * (see {@link setControllerVelocityMeaningful}).
   */
  controllerVelocityMeaningful(destinationId: number): boolean {
    return this.native.controllerVelocityMeaningful(destinationId);
  }

  /**
   * Say which note a value addressed to a whole MIDI channel belongs to when
   * several are sounding on it, for one per-note dimension
   * ({@link MPE_DIMENSIONS}, {@link NOTE_TRACKINGS}).
   *
   * Set per dimension because the useful answers differ: pressure following the
   * newest note while bend reaches every one is a real configuration, not a
   * mistake. MPE poses this question and declines to answer it, so this is a
   * choice rather than a rule — and it is read only inside an MPE zone, and
   * only while more than one note is sounding on the channel, which an MPE
   * sender avoids by giving each note its own member channel.
   *
   * Both arguments are required strings; an ordinal is a `TypeError` and an
   * unknown spelling is refused rather than resolved to a default, as are a
   * destination with no instrument and one whose instrument holds no controller
   * profile.
   */
  setControllerNoteTracking(
    destinationId: number,
    dimension: MpeDimension,
    tracking: NoteTracking,
  ): void {
    noOrdinal('dimension', dimension, MPE_DIMENSIONS);
    noOrdinal('tracking', tracking, NOTE_TRACKINGS);
    this.native.setControllerNoteTracking(destinationId, dimension, tracking);
  }

  /** Read back {@link setControllerNoteTracking} for one dimension. */
  controllerNoteTracking(destinationId: number, dimension: MpeDimension): NoteTracking {
    noOrdinal('dimension', dimension, MPE_DIMENSIONS);
    return this.native.controllerNoteTracking(destinationId, dimension);
  }

  /**
   * Set how one MIDI channel (0–15) of a destination's instrument treats a
   * note-on while another note on that channel is still held: `'poly'` takes a
   * new voice each time, `'monoRetrigger'` stops and restarts the note (what
   * GS MONO MODE and CC126 mean), `'monoLegato'` carries the sounding voice
   * and only moves its pitch — a wind player's slur, which no MIDI message can
   * reach by design.
   *
   * `'monoLegato'` is a request, not a guarantee: an engine whose exciter is
   * spent at the onset — anything struck or plucked — and a target pitch below
   * what the engine's delay line can hold both fall back to an ordinary note,
   * which {@link legatoFallbackCount} counts. A channel outside [0,15] and an
   * articulation outside the enum are refused rather than clamped, and so is a
   * destination with no instrument or one whose instrument has no articulation
   * of its own. An ordinal is a `TypeError`.
   *
   * The setting belongs to the bound instrument: binding another one to the
   * destination replaces it with that instrument's own (`'poly'` for a new one)
   * and starts {@link legatoFallbackCount} from zero.
   */
  setArticulation(destinationId: number, channel: number, articulation: Articulation): void {
    noOrdinal('articulation', articulation, ARTICULATIONS);
    this.native.setArticulation(destinationId, channel, articulation);
  }

  /**
   * Set the rig of one part (0-15), or of the destination's default with
   * {@link PART_RIG_ALL_PARTS}, on the instrument bound to `destinationId`. A direct call, not a
   * stored edit: a destination with no instrument is an invalid parameter, and
   * an instrument without part rigs (a builtin, a host-callback instrument) is
   * refused as not implemented rather than succeeding quietly. `'chain'` takes
   * 1-8 `inserts`; no other mode does.
   */
  setPartRig(request: PartRigRequest): void {
    requestObject('setPartRig', request, 'request', true);
    noOrdinal('mode', request.mode, PART_RIG_MODES);
    const rig = normalizePartRig(request);
    this.native.setPartRig(rig.destinationId, rig.part, rig.mode as never, rig.insertsJson);
  }

  /** Read back {@link setArticulation}. */
  articulation(destinationId: number, channel: number): Articulation {
    return this.native.articulation(destinationId, channel);
  }

  /**
   * How many times a legato continuation was asked for on this destination and
   * refused, so the note started a voice of its own instead. Counted rather
   * than inferred: a refusal sounds like an ordinary note, so nothing in the
   * audio separates "this engine declines legato" from "the mode was never
   * set". Saturates at 4294967295 rather than wrapping — matching the C ABI, so
   * the same phrase reports the same number on every surface — after which it
   * reads as "at least this many".
   *
   * Throws on a destination with no instrument, and on one whose instrument has
   * no articulation of its own — the same two refusals
   * {@link setArticulation} keeps apart. Reporting 0 for the second would read
   * as "every slur took", which is the reading this counter exists to prevent.
   */
  legatoFallbackCount(destinationId: number): number {
    return this.native.legatoFallbackCount(destinationId);
  }

  /**
   * Install/replace a live non-destructive MIDI-FX insert for one destination.
   *
   * @param destinationId - Destination to insert on
   * @param config - Typed MIDI-FX chain configuration
   * @throws TypeError when `config` is not an object, or a key is unknown or of the wrong type
   * @throws RangeError when the core refuses a field's value
   * @throws SonareError with `InvalidState` when the destination table is full, or `OutOfMemory` when the insert cannot be allocated
   */
  setMidiFx(destinationId: number, config: MidiFxConfig): void {
    this.native.setMidiFx(destinationId, midiFxConfigJson(config));
  }

  /** Removes the live MIDI-FX insert of `destinationId` (default 0). */
  clearMidiFx(destinationId = 0): void {
    this.native.clearMidiFx(destinationId);
  }

  /** Enable the engine-owned live MIDI input source for a destination. */
  setMidiInputSource(destinationId = 0): void {
    this.native.setMidiInputSource(destinationId);
  }

  /** Disables the engine-owned live MIDI input source. */
  clearMidiInputSource(): void {
    this.native.clearMidiInputSource();
  }

  /** Live MIDI input events queued and not yet drained. */
  get midiInputPendingCount(): number {
    return this.native.midiInputPendingCount();
  }

  /**
   * Route a destination's (track lane's) MIDI to the external output queue
   * instead of the internal instrument rack, so the track plays an external
   * device. Clearing it restores internal-synth playback. Control-thread only.
   * The change takes effect at the next processed block; switching a
   * destination's route first releases its notes and resets its controllers
   * through the old route, and drops its pending MIDI-FX events. Single writer.
   */
  setMidiDestinationExternal(destinationId: number, midiDestinationExternal: boolean): void {
    this.native.setMidiDestinationExternal(
      destinationId,
      requireBoolean(midiDestinationExternal, 'midiDestinationExternal'),
    );
  }

  /**
   * Enable/disable forwarding MIDI clock + transport (start/continue/stop) to
   * the external output queue so external gear tracks the transport tempo.
   */
  setExternalMidiClockEnabled(externalMidiClockEnabled: boolean): void {
    this.native.setExternalMidiClockEnabled(
      requireBoolean(externalMidiClockEnabled, 'externalMidiClockEnabled'),
    );
  }

  /** Count of external-MIDI events dropped because the output queue was full. A 64-bit count, exact up to `Number.MAX_SAFE_INTEGER`. */
  get externalMidiDroppedCount(): number {
    return this.native.externalMidiDroppedCount();
  }

  /** External-MIDI events queued and not yet drained. */
  get externalMidiPendingCount(): number {
    return this.native.externalMidiPendingCount();
  }

  /**
   * Drain queued external-MIDI events, already lowered to MIDI 1.0 byte
   * messages ready to write to a Web MIDI output port. Call once per audio
   * block / animation frame. `maxRecords` caps the number of output events
   * returned — the shared unit across every surface. Events past the cap stay
   * queued for the next call (lossless); call again to drain the rest.
   *
   * One queued record lowers to at most 4 MIDI 1.0 messages (a MIDI 2.0
   * registered or assignable controller becomes CC 101/100 or 99/98 plus Data
   * Entry 6/38), so a positive `maxRecords` below 4 could never consume a record
   * and is rejected with a `RangeError` instead of returning nothing forever.
   */
  drainExternalMidi(maxRecords?: number): ExternalMidiEvent[] {
    return this.native
      .drainExternalMidi(maxRecords)
      .map((event) =>
        externalMidiEvent(event.destinationId, event.renderFrame, Uint8Array.from(event.bytes)),
      );
  }

  /**
   * Push a live MIDI note-on to the engine-owned MIDI input source.
   *
   * @param offsetInBlockSamples Samples into the next block drained, clamped to its last frame;
   *   negative reads as 0. Not an absolute clock position. Defaults to 0. Exact here, because
   *   the caller drives the block.
   */
  pushMidiInputNoteOn(
    group: number,
    channel: number,
    note: number,
    velocity: number,
    offsetInBlockSamples = 0,
  ): void {
    assertMidiNumberShapes([
      ['group', group, false, true],
      ['channel', channel, false, true],
      ['note', note, false, true],
      ['velocity', velocity, false, true],
      ['offsetInBlockSamples', offsetInBlockSamples, false, true],
    ]);
    this.native.pushMidiInputNoteOn(group, channel, note, velocity, offsetInBlockSamples);
  }

  /**
   * Push a live MIDI note-off to the engine-owned MIDI input source.
   *
   * @param offsetInBlockSamples Samples into the next block drained, clamped to its last frame;
   *   negative reads as 0. Not an absolute clock position. Defaults to 0. Exact here, because
   *   the caller drives the block.
   */
  pushMidiInputNoteOff(
    group: number,
    channel: number,
    note: number,
    velocity = 0,
    offsetInBlockSamples = 0,
  ): void {
    assertMidiNumberShapes([
      ['group', group, false, true],
      ['channel', channel, false, true],
      ['note', note, false, true],
      ['velocity', velocity, false, true],
      ['offsetInBlockSamples', offsetInBlockSamples, false, true],
    ]);
    this.native.pushMidiInputNoteOff(group, channel, note, velocity, offsetInBlockSamples);
  }

  /**
   * Push a live MIDI control change to the engine-owned MIDI input source.
   *
   * @param offsetInBlockSamples Samples into the next block drained, clamped to its last frame;
   *   negative reads as 0. Not an absolute clock position. Defaults to 0. Exact here, because
   *   the caller drives the block.
   */
  pushMidiInputCc(
    group: number,
    channel: number,
    controller: number,
    value: number,
    offsetInBlockSamples = 0,
  ): void {
    assertMidiNumberShapes([
      ['group', group, false, true],
      ['channel', channel, false, true],
      ['controller', controller, false, true],
      ['value', value, false, true],
      ['offsetInBlockSamples', offsetInBlockSamples, false, true],
    ]);
    this.native.pushMidiInputCc(group, channel, controller, value, offsetInBlockSamples);
  }

  /**
   * Push a live MIDI pitch bend to the engine-owned MIDI input source.
   *
   * `bend14` is unsigned 14-bit with centre 8192 (0..16383) — the dimension is
   * not 7-bit, so a value past 16383 is refused rather than narrowed. The input
   * source must be enabled with {@link setMidiInputSource} first.
   *
   * @param offsetInBlockSamples Samples into the next block drained, clamped to its last frame;
   *   negative reads as 0. Not an absolute clock position. Defaults to 0. Exact here, because
   *   the caller drives the block.
   */
  pushMidiInputPitchBend(
    group: number,
    channel: number,
    bend14: number,
    offsetInBlockSamples = 0,
  ): void {
    assertMidiNumberShapes([
      ['group', group, false, true],
      ['channel', channel, false, true],
      ['bend14', bend14, false, true],
      ['offsetInBlockSamples', offsetInBlockSamples, false, true],
    ]);
    this.native.pushMidiInputPitchBend(group, channel, bend14, offsetInBlockSamples);
  }

  /**
   * Push a live MIDI channel pressure to the engine-owned MIDI input source.
   * `pressure` is 7-bit (0..127). Under MPE this is the member channel's
   * per-note pressure.
   *
   * @param offsetInBlockSamples Samples into the next block drained, clamped to its last frame;
   *   negative reads as 0. Not an absolute clock position. Defaults to 0. Exact here, because
   *   the caller drives the block.
   */
  pushMidiInputChannelPressure(
    group: number,
    channel: number,
    pressure: number,
    offsetInBlockSamples = 0,
  ): void {
    assertMidiNumberShapes([
      ['group', group, false, true],
      ['channel', channel, false, true],
      ['pressure', pressure, false, true],
      ['offsetInBlockSamples', offsetInBlockSamples, false, true],
    ]);
    this.native.pushMidiInputChannelPressure(group, channel, pressure, offsetInBlockSamples);
  }

  /**
   * Push a live MIDI polyphonic key pressure to the engine-owned MIDI input
   * source. `note` and `pressure` are 7-bit (0..127).
   *
   * @param offsetInBlockSamples Samples into the next block drained, clamped to its last frame;
   *   negative reads as 0. Not an absolute clock position. Defaults to 0. Exact here, because
   *   the caller drives the block.
   */
  pushMidiInputPolyPressure(
    group: number,
    channel: number,
    note: number,
    pressure: number,
    offsetInBlockSamples = 0,
  ): void {
    assertMidiNumberShapes([
      ['group', group, false, true],
      ['channel', channel, false, true],
      ['note', note, false, true],
      ['pressure', pressure, false, true],
      ['offsetInBlockSamples', offsetInBlockSamples, false, true],
    ]);
    this.native.pushMidiInputPolyPressure(group, channel, note, pressure, offsetInBlockSamples);
  }

  /**
   * Queues a live MIDI note-on for a MIDI destination.
   *
   * @param destinationId MIDI destination id.
   * @param group UMP group, 0..15.
   * @param channel MIDI channel, 0..15.
   * @param note Note number, 0..127.
   * @param velocity 7-bit velocity, 0..127.
   * @param renderFrame Render-frame time to apply. Omitted: immediate. A negative value is refused.
   */
  pushMidiNoteOn(
    destinationId: number,
    group: number,
    channel: number,
    note: number,
    velocity: number,
    renderFrame?: number,
  ): void {
    assertMidiNumberShapes([
      ['destinationId', destinationId, false, true],
      ['group', group, false, true],
      ['channel', channel, false, true],
      ['note', note, false, true],
      ['velocity', velocity, false, true],
      ['renderFrame', renderFrame, true, true],
    ]);
    this.native.pushMidiNoteOn(
      destinationId,
      group,
      channel,
      note,
      velocity,
      resolveRenderFrame(renderFrame),
    );
  }

  /**
   * Queues a live MIDI note-off for a MIDI destination.
   *
   * @param destinationId MIDI destination id.
   * @param group UMP group, 0..15.
   * @param channel MIDI channel, 0..15.
   * @param note Note number, 0..127.
   * @param velocity 7-bit release velocity, 0..127. Default 0.
   * @param renderFrame Render-frame time to apply. Omitted: immediate. A negative value is refused.
   */
  pushMidiNoteOff(
    destinationId: number,
    group: number,
    channel: number,
    note: number,
    velocity = 0,
    renderFrame?: number,
  ): void {
    assertMidiNumberShapes([
      ['destinationId', destinationId, false, true],
      ['group', group, false, true],
      ['channel', channel, false, true],
      ['note', note, false, true],
      ['velocity', velocity, false, true],
      ['renderFrame', renderFrame, true, true],
    ]);
    this.native.pushMidiNoteOff(
      destinationId,
      group,
      channel,
      note,
      velocity,
      resolveRenderFrame(renderFrame),
    );
  }

  /**
   * Queue an immediate (live) MIDI control change to a MIDI destination
   * (engine kMidiCcImmediate). `group`/`channel` are 0..15; `controller`/`value`
   * are 7-bit (0..127). `renderFrame` is the frame to fire at (omit for
   * immediate). Mirrors the Node/Python/C-ABI `pushMidiCc`.
   */
  pushMidiCc(
    destinationId: number,
    group: number,
    channel: number,
    controller: number,
    value: number,
    renderFrame?: number,
  ): void {
    assertMidiNumberShapes([
      ['destinationId', destinationId, false, true],
      ['group', group, false, true],
      ['channel', channel, false, true],
      ['controller', controller, false, true],
      ['value', value, false, true],
      ['renderFrame', renderFrame, true, true],
    ]);
    this.native.pushMidiCc(
      destinationId,
      group,
      channel,
      controller,
      value,
      resolveRenderFrame(renderFrame),
    );
  }

  /**
   * Queue an immediate (live) MIDI pitch bend to a MIDI destination. `bend14`
   * is unsigned 14-bit with centre 8192 (0..16383); `renderFrame` is the frame
   * to fire at (omit for immediate). Mirrors the Node/Python/C-ABI
   * `pushMidiPitchBend`.
   */
  pushMidiPitchBend(
    destinationId: number,
    group: number,
    channel: number,
    bend14: number,
    renderFrame?: number,
  ): void {
    assertMidiNumberShapes([
      ['destinationId', destinationId, false, true],
      ['group', group, false, true],
      ['channel', channel, false, true],
      ['bend14', bend14, false, true],
      ['renderFrame', renderFrame, true, true],
    ]);
    this.native.pushMidiPitchBend(
      destinationId,
      group,
      channel,
      bend14,
      resolveRenderFrame(renderFrame),
    );
  }

  /**
   * Queue an immediate (live) MIDI channel pressure to a MIDI destination.
   * `pressure` is 7-bit (0..127); `renderFrame` is the frame to fire at (omit
   * for immediate). Mirrors the Node/Python/C-ABI `pushMidiChannelPressure`.
   */
  pushMidiChannelPressure(
    destinationId: number,
    group: number,
    channel: number,
    pressure: number,
    renderFrame?: number,
  ): void {
    assertMidiNumberShapes([
      ['destinationId', destinationId, false, true],
      ['group', group, false, true],
      ['channel', channel, false, true],
      ['pressure', pressure, false, true],
      ['renderFrame', renderFrame, true, true],
    ]);
    this.native.pushMidiChannelPressure(
      destinationId,
      group,
      channel,
      pressure,
      resolveRenderFrame(renderFrame),
    );
  }

  /**
   * Queue an immediate (live) MIDI polyphonic key pressure to a MIDI
   * destination. `note` and `pressure` are 7-bit (0..127); `renderFrame` is the
   * frame to fire at (omit for immediate). Mirrors the Node/Python/C-ABI
   * `pushMidiPolyPressure`.
   */
  pushMidiPolyPressure(
    destinationId: number,
    group: number,
    channel: number,
    note: number,
    pressure: number,
    renderFrame?: number,
  ): void {
    assertMidiNumberShapes([
      ['destinationId', destinationId, false, true],
      ['group', group, false, true],
      ['channel', channel, false, true],
      ['note', note, false, true],
      ['pressure', pressure, false, true],
      ['renderFrame', renderFrame, true, true],
    ]);
    this.native.pushMidiPolyPressure(
      destinationId,
      group,
      channel,
      note,
      pressure,
      resolveRenderFrame(renderFrame),
    );
  }

  /**
   * Queue an immediate (live) raw UMP message to a MIDI destination. `words` is
   * 1 to 4 words, most significant first, and its length must match the message
   * type of `words[0]`. MIDI 2.0 channel-voice messages (MT 0x4) arrive at full
   * width; SysEx7 / data messages (MT 0x3 / 0x5) are refused, use
   * {@link pushMidiSysex}. Throws when the slot ring or command queue is full
   * (retry after a process block). `renderFrame` is the render-frame time to
   * apply (omit for immediate).
   */
  pushMidiUmp(destinationId: number, words: UmpWords, renderFrame?: number): void {
    assertMidiNumberShapes([['destinationId', destinationId, false, true]]);
    const wordCount = assertMidiWordListShapes(words);
    assertMidiNumberShapes([['renderFrame', renderFrame, true, true]]);
    this.native.pushMidiUmp(
      destinationId,
      assertUmpWords(words, wordCount),
      resolveRenderFrame(renderFrame),
    );
  }

  /**
   * Queue a live MIDI 2.0 Program Change, with an optional bank, to a MIDI
   * destination. `bank` carries `msb` and `lsb` (0..127); omit it to leave the
   * bank unchanged. `group`/`channel` are 0..15 and `program` 0..127. The
   * message takes the same receive path as {@link pushMidiUmp}. Which receivers
   * select programs: the SoundFont player (`setSf2Instrument`) selects bank and
   * program under its own RX PROGRAM CHANGE / RX BANK SELECT gates; a NativeSynth
   * bound with `useGmPrograms: true` (`setSynthInstrument`) resolves each
   * channel's voice from the bank and program; a NativeSynth whose patch plays
   * the GM kit (the `drumKit` preset, or a percussion patch with `gmKit` on)
   * takes the program as the GS drum-set select on every channel. Every other
   * receiver accepts the message and ignores it: the built-in synth, any other
   * NativeSynth patch, a part with RX PROGRAM CHANGE off, and an MPE member
   * channel. Throws when the slot ring or command queue is full. `renderFrame`
   * is the frame to fire at (omit for immediate).
   */
  pushMidiProgram(
    destinationId: number,
    group: number,
    channel: number,
    program: number,
    bank?: MidiBank,
    renderFrame?: number,
  ): void {
    assertMidiNumberShapes([
      ['destinationId', destinationId, false, true],
      ['group', group, false, true],
      ['channel', channel, false, true],
      ['program', program, false, true],
    ]);
    assertMidiBankShape(bank);
    assertMidiNumberShapes([['renderFrame', renderFrame, true, true]]);
    const { bankValid, bankMsb, bankLsb } = programBank('pushMidiProgram', bank);
    this.native.pushMidiProgram(
      destinationId,
      group,
      channel,
      program,
      bankValid,
      bankMsb,
      bankLsb,
      resolveRenderFrame(renderFrame),
    );
  }

  /**
   * Push a live MIDI 2.0 Program Change to the engine-owned MIDI input source.
   * The arguments and refusals match {@link pushMidiProgram}; `offsetInBlockSamples` is
   * an offset into the next block drained (clamped to its last frame, negative reads as 0), not
   * an absolute clock position.
   */
  pushMidiInputProgram(
    group: number,
    channel: number,
    program: number,
    bank?: MidiBank,
    offsetInBlockSamples = 0,
  ): void {
    assertMidiNumberShapes([
      ['group', group, false, true],
      ['channel', channel, false, true],
      ['program', program, false, true],
    ]);
    assertMidiBankShape(bank);
    assertMidiNumberShapes([['offsetInBlockSamples', offsetInBlockSamples, false, true]]);
    const { bankValid, bankMsb, bankLsb } = programBank('pushMidiInputProgram', bank);
    this.native.pushMidiInputProgram(
      group,
      channel,
      program,
      bankValid,
      bankMsb,
      bankLsb,
      offsetInBlockSamples,
    );
  }

  /**
   * Push one raw UMP message (1 to 4 words) to the engine-owned MIDI input
   * source. The message rules match {@link pushMidiUmp}. `offsetInBlockSamples` is
   * an offset into the next block drained (clamped to its last frame, negative reads as 0), not
   * an absolute clock position; exact here, because the caller drives the block.
   */
  pushMidiInputUmp(words: UmpWords, offsetInBlockSamples = 0): void {
    const wordCount = assertMidiWordListShapes(words);
    assertMidiNumberShapes([['offsetInBlockSamples', offsetInBlockSamples, false, true]]);
    this.native.pushMidiInputUmp(assertUmpWords(words, wordCount), offsetInBlockSamples);
  }

  /**
   * Queue an immediate (live) MIDI SysEx frame to a MIDI destination. `data` is
   * the full message including the leading 0xF0 and trailing 0xF7 (1..512
   * bytes). `renderFrame` is the frame to fire at (omit for immediate). Throws
   * a `RangeError` when the destination instrument cannot prepare
   * the SysEx (retrying cannot help), and `OutOfMemory` when the payload
   * slots or the command queue are full (retry after a processed block).
   * Mirrors the Node/Python/C-ABI `pushMidiSysex`.
   */
  pushMidiSysex(destinationId: number, data: Uint8Array, renderFrame?: number): void {
    assertMidiNumberShapes([['destinationId', destinationId, false, true]]);
    assertMidiByteShape(data, 'data');
    assertMidiNumberShapes([['renderFrame', renderFrame, true, true]]);
    this.native.pushMidiSysex(destinationId, data, resolveRenderFrame(renderFrame));
  }

  /**
   * Queue a MIDI panic (all-notes-off) releasing every sounding note at
   * `renderFrame` (omitted = immediate). Mirrors the C-ABI `pushMidiPanic`.
   */
  pushMidiPanic(renderFrame?: number): void {
    assertMidiNumberShapes([['renderFrame', renderFrame, true, true]]);
    this.native.pushMidiPanic(resolveRenderFrame(renderFrame));
  }

  /**
   * Remove all registered parameters. Automation lanes stay in place, as they do
   * on {@link addParameter}. Control-thread only; not realtime-safe. Mirrors the
   * C-ABI `clearParameters`.
   */
  clearParameters(): void {
    this.native.clearParameters();
  }

  /** Read back the current transport state snapshot. */
  transportState(): EngineTransportState {
    const state = this.native.getTransportState();
    return {
      playing: state.playing,
      looping: state.looping,
      renderFrame: state.renderFrame,
      samplePosition: state.samplePosition,
      ppq: state.ppq,
      bpm: state.bpm,
      loopStartPpq: state.loopStartPpq,
      loopEndPpq: state.loopEndPpq,
      sampleRate: state.sampleRate,
      barStartPpq: state.barStartPpq,
      barIndex: state.barIndex,
      timeSignature: { ...state.timeSignature },
      beat: state.beat,
      beatFraction: state.beatFraction,
    };
  }

  /** Queues an integrated-loudness reset; short-term and momentary windows are retained. */
  resetMasterLoudnessMeter(renderFrame?: number): void {
    this.native.resetMasterLoudnessMeter(resolveRenderFrame(renderFrame));
  }

  /** Reads the immutable factory value for a resolved insert parameter id. */
  insertParameterConstructedValue(paramId: number): number {
    return this.native.insertParameterConstructedValue(paramId);
  }

  /** Starts transport playback, at `renderFrame` when given. */
  play(renderFrame?: number): void {
    this.native.play(resolveRenderFrame(renderFrame));
  }

  /**
   * Stops transport playback, at `renderFrame` when given.
   *
   * A loop wrap, seek or stop sends note-offs plus CC64=0, CC121, CC123 and a
   * centred pitch bend on every channel played since the last reset. When
   * playback next rolls, the controller, program, channel pressure and pitch
   * bend values the clips set before the new position are sent again, so each
   * loop pass and each seek starts from the state continuous playback reaches.
   */
  stop(renderFrame?: number): void {
    this.native.stop(resolveRenderFrame(renderFrame));
  }

  /** Moves the transport to `timelineSample`, a position in timeline samples. */
  seekSample(timelineSample: number, renderFrame?: number): void {
    this.native.seekSample(timelineSample, resolveRenderFrame(renderFrame));
  }

  /**
   * Snaps every in-flight parameter ramp (engine-level smoothed params, mixer
   * lane fader/pan/gate, bus gains) to its target value. It is one step of
   * {@link primeOfflineParameters}; called alone it only snaps the smoothers
   * and does not touch automation or processing state. Control-thread only:
   * must not be called concurrently with {@link process}.
   */
  settleParameters(): void {
    this.native.settleParameters();
  }

  /**
   * Runs the offline pre-roll that bounce and freeze run before rendering,
   * without rendering anything: applies every queued command, resets the mixer
   * and effect processors to their prepared state, adopts the published
   * snapshots, resolves automation and lane gates at the transport position
   * and snaps every smoother. A host that drives the engine block by block
   * calls it once before the first chunk so a repeat render starts from the
   * same state. Instruments are not reset. Control-thread only: must not be
   * called concurrently with {@link process}.
   *
   * @param numChannels - Channel count of the blocks that will be rendered
   * @param blockSize - Frames per block that will be rendered (a larger block size is refused);
   *   omit it for the engine's default block, capped at the prepared maximum
   * @throws If a count is not positive, `numChannels` exceeds the prepared
   *   channel count, or the engine was never prepared
   */
  primeOfflineParameters(numChannels: number, blockSize?: number): void {
    this.native.primeOfflineParameters(numChannels, blockSize);
  }

  /**
   * Queues a reset of every mixer and effect processor to its prepared state.
   * At `renderFrame` (omitted: the next block head) the lane, bus, master,
   * monitor and graph processors drop their tails, delay lines and envelopes,
   * automation is applied at the transport position and every smoother is
   * snapped to its target, so playback queued after it starts from the state an
   * offline bounce starts from. Strips the host bound to the engine, including
   * host-owned ones, are reset too. Instruments are not reset. Called during
   * playback it cuts running insert tails and delay lines mid-sound, like a
   * seek.
   *
   * @param renderFrame - Block-relative frame to apply at; omit for the next block head (negative is refused)
   * @throws SonareError with `OutOfMemory` when the command queue is full
   */
  resetProcessorState(renderFrame?: number): void {
    this.native.resetProcessorState(resolveRenderFrame(renderFrame));
  }

  /**
   * Longest audible tail after the last input, in samples: an upper bound made
   * of the longest instrument tail plus the longest route through lane strips
   * (channel delay included), buses, sends, the graph and the master strip.
   * An instrument lane whose patch is not known yet (a drumKit lane or a General
   * MIDI program lane before any note sounds) contributes a conservative
   * worst-case bound that narrows once a patch has sounded.
   * `2147483647` means the tail is unbounded. Control-thread only: must not be
   * called concurrently with {@link process}.
   */
  get tailSamples(): number {
    return this.native.tailSamples();
  }

  /** Processing latency of the engine in samples, fractional. */
  get graphLatencySamples(): number {
    return this.native.graphLatencySamplesQ8() / 256;
  }

  /** Largest block a process call accepts, as the native side resolved it (the library default when `maxBlockSize` was omitted); 0 before the engine is prepared. */
  get maxBlockSize(): number {
    return this.native.maxBlockSize();
  }

  /** Snap only insert automation slots after structural replay. */
  settleInsertParameters(): void {
    this.native.settleInsertParameters();
  }

  /** Drains queued commands on an offline/control-only engine immediately. */
  flushControlCommands(): void {
    this.native.flushControlCommands();
  }

  /** Applies commands already due on a control-only mirror, retaining future commands. */
  applyCommandsDueNowPreservingFuture(): void {
    this.native.applyCommandsDueNowPreservingFuture();
  }

  /** Moves the transport to `ppq`, a position in quarter notes, in [0, 1e12]. */
  seekPpq(ppq: number, renderFrame?: number): void {
    this.native.seekPpq(ppq, resolveRenderFrame(renderFrame));
  }

  /** Set a finite tempo in the range [1e-6, 100000] BPM. */
  setTempo(bpm: number): void {
    this.native.setTempo(bpm);
  }

  /**
   * Installs a tempo map from ramp segments. Each segment needs a finite non-negative `startPpq`
   * and a `bpm` in [1e-6, 100000]; a non-zero `endBpm` uses the same range. An empty array clears
   * the map to the single tempo. Of two segments at one `startPpq`, the later-supplied one takes
   * effect.
   */
  setTempoSegments(segments: readonly EngineTempoSegment[]): void {
    this.native.setTempoSegments(segments as never);
  }

  /**
   * Sets the time signature. `numerator` and `denominator` are positive integers (a `RangeError` otherwise).
   */
  setTimeSignature(numerator: number, denominator: number): void {
    this.native.setTimeSignature(numerator, denominator);
  }

  /**
   * Installs a time-signature map. Each segment needs a finite non-negative `startPpq` and a positive
   * `numerator` / `denominator`. Of two segments at one `startPpq`, the later-supplied one takes effect.
   */
  setTimeSignatureSegments(segments: readonly EngineTimeSignatureSegment[]): void {
    this.native.setTimeSignatureSegments(segments as never);
  }

  /**
   * Converts a quarter-note position to a whole sample position on the engine timeline, through the tempo map.
   *
   * @param ppq Position in quarter notes (PPQ), in [0, 1e12].
   * @returns Sample index.
   * @throws SonareError with InvalidFormat if the sample index is outside the safe-integer range.
   */
  sampleAtPpq(ppq: number): number {
    return this.native.sampleAtPpq(ppq);
  }

  /** Sets the loop region between two quarter-note positions and enables or disables it. */
  setLoop(loop: EngineLoop): void {
    requestObject('setLoop', loop, 'loop', true);
    this.native.setLoop(loop.startPpq, loop.endPpq, optionalBoolean(loop.enabled, 'enabled', true));
  }

  /**
   * Registers a parameter's metadata (name, unit, range, default curve) for automation. A new `id` adds
   * a parameter; omitted optional fields take the defaults documented on {@link EngineParameterInfo}.
   * Control thread only; do not call concurrently with {@link process}.
   */
  addParameter(info: EngineParameterInfo): void {
    const { defaultCurve, ...rest } = info;
    this.native.addParameter(
      defaultCurve === undefined
        ? rest
        : { ...rest, defaultCurve: automationCurveCode(defaultCurve, 'info.defaultCurve') },
    );
  }

  /** Every registered parameter, in registration order. */
  parameters(): Required<EngineParameterInfo>[] {
    const native = this.native;
    const count = native.parameterCount();
    const out: Required<EngineParameterInfo>[] = [];
    for (let index = 0; index < count; index++) {
      out.push(parameterInfoFromNative(native.parameterInfoByIndex(index) as never));
    }
    return out;
  }

  /** One registered parameter by id; an unknown id is a `RangeError`. */
  parameterInfo(id: number): Required<EngineParameterInfo> {
    return parameterInfoFromNative(this.native.parameterInfo(id) as never);
  }

  /**
   * Replaces the automation lane driving `paramId`.
   * A reserved mixer id (`0x4d58xxxx`) other than a master id names no strip and
   * throws a `RangeError`; resolve ids with {@link resolveStripAutomationId}.
   * `curveToNext` is an {@link AutomationCurve} string; an ordinal is a `TypeError`.
   */
  setAutomationLane(paramId: number, points: EngineAutomationPoint[]): void {
    if (Array.isArray(points)) {
      requireListBudget(points, 'points');
    }
    this.native.setAutomationLane(
      paramId,
      Array.isArray(points)
        ? points.map((point, i) => automationPointValue(point, i) as never)
        : points,
    );
  }

  /** Number of automation lanes. */
  get automationLaneCount(): number {
    return this.native.automationLaneCount();
  }

  /**
   * Replaces the whole marker set. Entries without an `id` are assigned the
   * lowest id above every id this engine has stored or assigned that the list
   * does not carry; entries carrying an `id` keep it (positive, unique within
   * the list). Returns the stored markers in the order given.
   */
  setMarkers(markers: ReadonlyArray<EngineMarkerInput>): EngineMarker[] {
    if (!Array.isArray(markers)) {
      this.native.setMarkers(markers as never);
      return [];
    }
    requireListBudget(markers, 'markers');
    let floor = this.nextMarkerId;
    for (const stored of this.markers()) {
      floor = Math.max(floor, stored.id + 1);
    }
    const assigned = assignMarkerIds(markers, floor);
    this.native.setMarkers(assigned.markers.map((marker, i) => nativeMarker(marker, i)) as never);
    this.nextMarkerId = assigned.nextId;
    return assigned.markers.map((marker) => this.marker(marker.id));
  }

  /** Every stored marker, in timeline order. */
  markers(): EngineMarker[] {
    const native = this.native;
    const count = native.markerCount();
    const out: EngineMarker[] = [];
    for (let index = 0; index < count; index++) {
      out.push(markerFromNative(native.markerByIndex(index)));
    }
    return out;
  }

  /** One stored marker by id; an unknown id is a `RangeError`. */
  marker(id: number): EngineMarker {
    return markerFromNative(this.native.marker(id));
  }

  /**
   * Moves the transport to the position of marker `markerId`. An unknown marker is a `RangeError`.
   * `renderFrame` is the render-frame time to apply; omit it for immediate (a negative value is refused).
   */
  seekMarker(markerId: number, renderFrame?: number): void {
    this.native.seekMarker(markerId, resolveRenderFrame(renderFrame));
  }

  /**
   * Sets the loop region from the positions of two markers (start, end) and enables it. An unknown
   * marker id is a `RangeError`.
   */
  setLoopFromMarkers(startMarkerId: number, endMarkerId: number): void {
    this.native.setLoopFromMarkers(startMarkerId, endMarkerId);
  }

  /**
   * Set a metronome config. The click length is `clickSamples` or `clickSec`
   * (at most one second), never both; an explicit `0` is refused, so omit the
   * field for the 2 ms default.
   */
  setMetronome(config: EngineMetronomeConfig): void {
    requestObject('setMetronome', config, 'config', true);
    const { clickSamples, clickSec, ...rest } = config;
    const hasSamples = !isAbsent(clickSamples);
    const hasSec = !isAbsent(clickSec);
    engineCount('clickSamples', clickSamples, METRONOME_CLICK_SAMPLES_MAX);
    if (hasSec) {
      if (typeof clickSec !== 'number') {
        throw refuseType('clickSec must be a number');
      }
      if (!Number.isFinite(clickSec)) {
        throw refuse('clickSec must be finite');
      }
      if (!(clickSec > 0 && clickSec <= 1)) {
        throw refuse('clickSec must be finite and in (0, 1]');
      }
    }
    if (hasSamples && hasSec) {
      throw refuse('give clickSamples or clickSec, not both');
    }
    this.native.setMetronome({
      ...rest,
      ...(hasSamples ? { clickSamples } : {}),
      ...(hasSec ? { clickSeconds: clickSec } : {}),
    });
  }

  /** The metronome config, carrying only the click-length spelling that was set. */
  metronome(): EngineMetronomeConfig {
    const { clickSamples, clickSeconds, ...rest } = this.native.metronome();
    return clickSamples > 0 ? { ...rest, clickSamples } : { ...rest, clickSec: clickSeconds };
  }

  /**
   * Sets the dry input monitor: the live input passed straight to the output
   * ahead of the master, switched in one step. Independent of the input track
   * ({@link setInputTrack}); with both on, dry and wet sound together. A
   * non-finite `gain` is a `RangeError`.
   */
  setInputMonitor(monitor: EngineInputMonitorInput): void {
    requestObject('setInputMonitor', monitor, 'monitor', true);
    const enabled = requireBoolean(monitor.enabled, 'enabled');
    const gain = monitor.gain ?? 1;
    assertFloatValue(gain, 'gain');
    this.native.setInputMonitor(enabled, gain);
  }

  /** The dry input monitor, both fields as one write left them. */
  inputMonitor(): EngineInputMonitor {
    const { enabled, gain } = this.native.inputMonitor();
    return { enabled, gain };
  }

  /**
   * Sample at which a count-in of `bars` bars from `startSample` ends. Counting starts at the
   * beginning of the bar containing `startSample` (a mid-bar start gets a short first bar), and
   * every counted bar has the length of the time signature in effect at `startSample`.
   * Returns `startSample` when `bars <= 0`.
   */
  countInEndSample(startSample: number, bars: number): number {
    return this.native.countInEndSample(startSample, bars);
  }

  /**
   * Replaces the audio processing graph (nodes and connections). Invalid specs are refused with a
   * `TypeError` / `RangeError`. Control thread only; do not call concurrently with {@link process}.
   */
  setGraph(spec: EngineGraphSpec): void {
    requestObject('setGraph', spec, 'spec', true);
    graphName('inputNode', spec.inputNode);
    graphName('outputNode', spec.outputNode);
    const { numChannels: requestedChannels, ...base } = spec;
    const numChannels = optionalCount('numChannels', requestedChannels);
    this.native.setGraph({
      ...base,
      ...(numChannels === undefined ? {} : { numChannels }),
      nodes: Array.isArray(spec.nodes)
        ? spec.nodes.map((entry, i) => {
            if (typeof entry !== 'object' || entry === null) {
              return entry;
            }
            graphName(`nodes[${i}].id`, entry.id);
            const { type, ...node } = entry;
            return {
              ...node,
              ...(isAbsent(type)
                ? {}
                : { type: resolveEnumOrdinal(type, GRAPH_NODE_TYPES, `nodes[${i}].type`) }),
            };
          })
        : spec.nodes,
      connections: Array.isArray(spec.connections)
        ? spec.connections.map((entry, i) => {
            if (typeof entry !== 'object' || entry === null) {
              return entry;
            }
            graphName(`connections[${i}].sourceNode`, entry.sourceNode);
            graphName(`connections[${i}].destNode`, entry.destNode);
            const { mix, ...connection } = entry;
            return {
              ...connection,
              ...(isAbsent(mix)
                ? {}
                : { mix: resolveEnumOrdinal(mix, GRAPH_MIXES, `connections[${i}].mix`) }),
            };
          })
        : spec.connections,
    } as never);
  }

  /** Number of nodes in the installed graph. */
  get graphNodeCount(): number {
    return this.native.graphNodeCount();
  }

  /** Number of connections in the installed graph. */
  get graphConnectionCount(): number {
    return this.native.graphConnectionCount();
  }

  /**
   * Replaces the whole published clip set; every entry is validated and copied, and a refused entry
   * leaves the previous set unchanged. Control thread only.
   */
  setClips(clips: EngineClip[]): void {
    if (Array.isArray(clips)) {
      requireListBudget(clips, 'clips');
    }
    this.native.setClips(clips.map((clip, i) => nativeClip(clip, `clips[${i}]`)));
  }

  /**
   * Replaces every published clip carrying `clip.id` with `clip`, or adds it
   * when none does. Every other clip stays as published, so its audio is not
   * copied again. Validated as {@link setClips} validates each entry; a refused
   * clip leaves the published set unchanged.
   */
  upsertClip(clip: EngineClip): void {
    this.native.upsertClip(nativeClip(clip, 'clip'));
  }

  /**
   * Removes the clip carrying `clipId`.
   *
   * @throws RangeError when no clip has that id.
   */
  removeClip(clipId: number): void {
    this.native.removeClip(clipId);
  }

  /**
   * Returns the engine-owned PCM behind a clip: the audio generated for a
   * tempo-sync clip by the control-thread setter, or the audio a
   * {@link freezeOffline} produced. `null` for any other clip.
   */
  prebakedClipChannels(clipId: number): Float32Array[] | null {
    return this.native.prebakedClipChannels(clipId);
  }

  /** Number of published clips. */
  get clipCount(): number {
    return this.native.clipCount();
  }

  /**
   * Normalizes each send's pre/post tap point to the integer the native layer
   * reads; an omitted one stays absent, and embind fills in the default.
   * Shared by track lanes and buses, which carry the same send shape.
   */
  private static normalizeSends(sends: EngineTrackSend[], where: string): WasmEngineTrackSend[] {
    if (Array.isArray(sends)) {
      requireListBudget(sends, 'sends');
    }
    return sends.map((send, i) => {
      // A non-object send reaches the native reader, which refuses it by its index.
      if (typeof send !== 'object' || send === null) {
        return send;
      }
      const { sendTiming, ...rest } = send;
      return sendTiming === undefined
        ? rest
        : { ...rest, sendTiming: sendTimingCode(sendTiming, `${where}[${i}].sendTiming`) };
    });
  }

  /**
   * Declares the mixer track lanes in their order. Throws a `RangeError` when
   * the list holds more than {@link MAX_TRACK_LANES} lanes, and when a lane's
   * `outputBusId` is an explicit `0` (omit it to stay on the master mix).
   */
  setTrackLanes(lanes: readonly EngineTrackLane[]): void {
    if (Array.isArray(lanes)) {
      requireListBudget(lanes, 'lanes');
    }
    const nativeLanes = lanes.map((lane, i) => {
      if (!isNonArrayObject(lane)) {
        throw refuseType(`lanes[${i}] must be an object`);
      }
      const { sourceChannelLayout, outputBusId, ...rest } = lane;
      return {
        ...rest,
        sends: lane.sends
          ? RealtimeEngine.normalizeSends(lane.sends, `lanes[${i}].sends`)
          : undefined,
        outputBusId: optionalBusId(`lanes[${i}].outputBusId`, outputBusId),
        ...(sourceChannelLayout === undefined
          ? {}
          : {
              sourceChannelLayout: resolveEnumOrdinal(
                sourceChannelLayout,
                CHANNEL_LAYOUT_VALUES,
                `lanes[${i}].sourceChannelLayout`,
              ),
            }),
      };
    });
    this.native.setTrackLanes(nativeLanes);
    this.laneOrder = lanes.map((lane) => lane.trackId);
  }

  /**
   * Replaces the sends of one lane, leaving its output bus, layout and every
   * other lane unchanged; an empty array clears them. An unchanged send list
   * keeps its in-flight level ramps. Throws for an unknown track id, an
   * undeclared bus, a duplicate send bus or a level outside the send range.
   * Unlike the worklet engine's `setTrackSends`, the lane must already be
   * declared through {@link setTrackLanes}.
   */
  setTrackSends(trackId: number, sends: EngineTrackSend[]): void {
    this.native.setTrackSends(trackId, RealtimeEngine.normalizeSends(sends, 'sends'));
  }

  /**
   * Sets the output bus of one lane, leaving its sends, layout and every other
   * lane unchanged; `null` routes to the master mix and `0` is a `RangeError`.
   * Throws for an unknown track id or an undeclared bus; the lane must already
   * be declared through {@link setTrackLanes}.
   */
  setTrackOutputBus(trackId: number, busId: number | null): void {
    this.native.setTrackOutputBus(trackId, optionalBusId('busId', busId));
  }

  /**
   * Routes the live input into the lane of `trackId`, ahead of its strip, sends
   * and fader, ramping over 5 ms; moving it crossfades the two lanes. An id no
   * lane carries is a `RangeError` and leaves the routing as it was. The first
   * two input channels feed the lane; the dry monitor ({@link setInputMonitor})
   * is not touched. May be set before `prepare` and survives it.
   */
  setInputTrack(trackId: number): void {
    this.native.setInputTrack(trackId);
  }

  /** Stops routing the live input into a lane, ramping out over 5 ms. */
  clearInputTrack(): void {
    this.native.clearInputTrack();
  }

  /**
   * The track the live input is routed into, or `undefined`. A
   * {@link setTrackLanes} call dropping that track's lane clears it.
   */
  get inputTrack(): number | undefined {
    return this.native.inputTrack();
  }

  /**
   * Keys one insert of a strip from another source (ducking/sidechainRouter
   * inserts); `null` removes the binding. A track ref accepts only a `'track'`
   * source, the master strip a track or a bus. Lanes are processed in key order
   * and the key is delay-compensated to the destination strip input, so the
   * result depends on neither the lane order nor the block size. Throws,
   * leaving the bindings unchanged, for a lane keying itself, a binding that
   * would close a cycle over the lane bindings, a full binding table and an
   * alignment past the delay ceiling. Not callable while a block is being
   * processed.
   */
  setStripSidechain(ref: StripRef, insertIndex: number, source: SidechainSource | null): void {
    const target = stripTarget(ref);
    const key =
      source === null ? { kind: 0, id: 0 } : sidechainSourceArg('setStripSidechain', source);
    if (target.master) {
      this.native.setMasterSidechain(insertIndex, key.kind, key.id);
      return;
    }
    if (key.kind !== 0) {
      throw refuse("a track strip accepts only a source of kind 'track'");
    }
    this.native.setLaneSidechain(target.trackId, insertIndex, key.id);
  }

  /**
   * Installs a compiled project timeline into this stopped engine, all or
   * nothing: tempo and time-signature segments, markers, track lanes, track
   * automation, audio and MIDI clips, and the per-track strips of the project's
   * mixer scene are replaced in full (a later low-level setter on those domains
   * is overwritten by the next apply). Instruments, buses, the master strip,
   * metronome, loop and capture are not touched; bind instruments separately.
   *
   * Throws while the transport is playing, for a timeline the engine cannot
   * hold, and for a scene strip routed from several tracks. A validation
   * failure leaves the engine unchanged. The engine keeps its own reference, so
   * {@link ProjectTimeline.destroy} may follow immediately.
   *
   * Also throws on an unprepared engine and on a timeline whose sample rate
   * differs from the engine's. Once a timeline is applied, a later prepare at
   * another rate is refused until the timeline's clips are cleared.
   */
  applyProjectTimeline(timeline: ProjectTimeline): void {
    // Resolve through the identity registry so no raw native handle crosses the
    // facade boundary and the realtime bundle needs no value class import.
    const timelineId = projectTimelineNativeId(timeline);
    if (timelineId === undefined) {
      throw refuseType('timeline must be a ProjectTimeline instance');
    }
    this.native.applyProjectTimeline(timelineId);
    this.laneOrder = undefined;
  }

  /**
   * Replaces the bus topology. Refuses (state unchanged) an output or send naming an undeclared bus or
   * the bus itself, and any routing cycle. Control thread only; do not call concurrently with {@link process}.
   */
  setTrackBuses(buses: EngineBus[]): void {
    // Array.isArray guards a caller-fabricated array-like (e.g. `{ length }`)
    // meant to probe the native array-length read: passing it through
    // unmodified lets that guard see the real (missing) length rather than
    // failing here on a `.map` that array-likes do not implement.
    if (Array.isArray(buses)) {
      requireListBudget(buses, 'buses');
    }
    this.native.setTrackBuses(
      Array.isArray(buses)
        ? buses.map((bus, i) => {
            if (!isNonArrayObject(bus)) {
              throw refuseType(`buses[${i}] must be an object`);
            }
            const { channelLayout, outputBusId, ...rest } = bus;
            return {
              ...rest,
              sends: bus.sends
                ? RealtimeEngine.normalizeSends(bus.sends, `buses[${i}].sends`)
                : undefined,
              outputBusId: optionalBusId(`buses[${i}].outputBusId`, outputBusId),
              ...(channelLayout === undefined
                ? {}
                : {
                    channelLayout: resolveEnumOrdinal(
                      channelLayout,
                      CHANNEL_LAYOUT_VALUES,
                      `buses[${i}].channelLayout`,
                    ),
                  }),
            };
          })
        : (buses as WasmEngineBus[]),
    );
  }

  /**
   * Keys one insert of a bus strip from a track lane or another bus
   * (ducking/sidechainRouter inserts); `null` removes the binding.
   */
  setBusSidechain(busId: number, insertIndex: number, source: SidechainSource | null): void {
    const key =
      source === null ? { kind: 0, id: 0 } : sidechainSourceArg('setBusSidechain', source);
    this.native.setBusSidechain(busId, insertIndex, key.kind, key.id);
  }

  /**
   * Reports whether {@link setStripSidechain} would accept the binding, without
   * changing anything. `reason` names the first check the setter would fail.
   * Control-thread only: must not be called concurrently with {@link process}.
   */
  canSetStripSidechain(
    ref: StripRef,
    insertIndex: number,
    source: SidechainSource,
  ): SidechainCheck {
    const target = stripTarget(ref);
    const key = sidechainSourceArg('canSetStripSidechain', source);
    if (target.master) {
      return sidechainCheckFromCode(
        this.native.canSetMasterSidechain(insertIndex, key.kind, key.id),
      );
    }
    if (key.kind !== 0) {
      throw refuse("a track strip accepts only a source of kind 'track'");
    }
    return sidechainCheckFromCode(
      this.native.canSetLaneSidechain(target.trackId, insertIndex, key.id),
    );
  }

  /** Reports whether {@link setBusSidechain} would accept the binding, without changing anything. */
  canSetBusSidechain(busId: number, insertIndex: number, source: SidechainSource): SidechainCheck {
    const key = sidechainSourceArg('canSetBusSidechain', source);
    return sidechainCheckFromCode(
      this.native.canSetBusSidechain(busId, insertIndex, key.kind, key.id),
    );
  }

  /** Replaces a bus strip with `settings`, the object a scene holds at `buses[i]`. */
  setBusStrip(busId: number, settings: MixSceneBusInput): void {
    this.native.setBusStripJson(busId, busSettingsJson(settings));
  }

  /**
   * Replaces a strip (a track's, or the master) with `settings`, the object a
   * scene holds at `strips[i]`.
   */
  setStrip(ref: StripRef, settings: MixSceneStripInput): void {
    const target = stripTarget(ref);
    const json = stripSettingsJson(settings);
    if (target.master) {
      this.native.setMasterStripJson(json);
    } else {
      this.native.setTrackStripJson(target.trackId, json);
    }
  }

  /** Sets one EQ band of a strip (a track's, or the master). */
  setStripEqBand(ref: StripRef, bandIndex: number, band: EqBandInput): void {
    const target = stripTarget(ref);
    const json = bandJson(band);
    if (target.master) {
      this.native.setMasterStripEqBandJson(bandIndex, json);
    } else {
      this.native.setTrackStripEqBandJson(target.trackId, bandIndex, json);
    }
  }

  /** Sets one EQ band of a bus strip. */
  setBusEqBand(busId: number, bandIndex: number, band: EqBandInput): void {
    this.native.setBusStripEqBandJson(busId, bandIndex, bandJson(band));
  }

  /** Bypasses or re-enables one insert of a strip; `resetOnBypass` defaults to `false`. */
  setStripInsertBypassed(ref: StripRef, insertIndex: number, state: InsertBypassState): void {
    const target = stripTarget(ref);
    const { bypassed, resetOnBypass } = bypassState('setStripInsertBypassed', state);
    if (target.master) {
      this.native.setMasterStripInsertBypassed(insertIndex, bypassed, resetOnBypass);
    } else {
      this.native.setTrackStripInsertBypassed(target.trackId, insertIndex, bypassed, resetOnBypass);
    }
  }

  /** Bus-strip counterpart of {@link setStripInsertBypassed}. */
  setBusInsertBypassed(busId: number, insertIndex: number, state: InsertBypassState): void {
    const { bypassed, resetOnBypass } = bypassState('setBusInsertBypassed', state);
    this.native.setBusStripInsertBypassed(busId, insertIndex, bypassed, resetOnBypass);
  }

  /**
   * Changes one strip insert parameter in realtime, addressed by the
   * processor's JSON-key parameter name — one of the entries
   * {@link masteringInsertParamInfo} reports with an `id`; a
   * construction-only entry (no `id`) takes effect only when the insert is
   * built. Applied at the next block head via the engine command queue; safe
   * during playback. Throws if the track, insert, or name is unknown, the
   * param is not realtime-safe, or the command queue is full.
   */
  setStripInsertParam(ref: StripRef, insertIndex: number, param: InsertParamValue): void {
    const target = stripTarget(ref);
    const { name, value } = insertParam('setStripInsertParam', param);
    if (target.master) {
      this.native.setMasterStripInsertParamByName(insertIndex, name, value);
    } else {
      this.native.setTrackStripInsertParamByName(target.trackId, insertIndex, name, value);
    }
  }

  /**
   * Apply a live insert edit on this engine's owning thread without draining its
   * command queue. Returns `false` when the smoother slots are exhausted.
   */
  applyStripInsertParamNow(ref: StripRef, insertIndex: number, param: InsertParamValue): boolean {
    const target = stripTarget(ref);
    const { name, value } = insertParam('applyStripInsertParamNow', param);
    return target.master
      ? this.native.applyMasterStripInsertParamByNameNow(insertIndex, name, value)
      : this.native.applyTrackStripInsertParamByNameNow(target.trackId, insertIndex, name, value);
  }

  /** Restore a retained insert value exactly after a strip scene is replayed. */
  restoreStripInsertParam(ref: StripRef, insertIndex: number, param: InsertParamValue): void {
    const target = stripTarget(ref);
    const { name, value } = insertParam('restoreStripInsertParam', param);
    if (target.master) {
      this.native.restoreMasterStripInsertParamByName(insertIndex, name, value);
    } else {
      this.native.restoreTrackStripInsertParamByName(target.trackId, insertIndex, name, value);
    }
  }

  /** Bus-strip counterpart of {@link setStripInsertParam}. */
  setBusInsertParam(busId: number, insertIndex: number, param: InsertParamValue): void {
    const { name, value } = insertParam('setBusInsertParam', param);
    this.native.setBusStripInsertParamByName(busId, insertIndex, name, value);
  }

  /** Bus-strip counterpart of {@link applyStripInsertParamNow}. */
  applyBusInsertParamNow(busId: number, insertIndex: number, param: InsertParamValue): boolean {
    const { name, value } = insertParam('applyBusInsertParamNow', param);
    return this.native.applyBusStripInsertParamByNameNow(busId, insertIndex, name, value);
  }

  /** Bus-strip counterpart of {@link restoreStripInsertParam}. */
  restoreBusInsertParam(busId: number, insertIndex: number, param: InsertParamValue): void {
    const { name, value } = insertParam('restoreBusInsertParam', param);
    this.native.restoreBusStripInsertParamByName(busId, insertIndex, name, value);
  }

  /**
   * Forgets the remembered manual insert-parameter values of one strip and
   * discards its queued insert edits. Call before {@link setStrip} replaces the
   * strip when its old values must not carry over; the setter never does this
   * itself, since a queued edit may already target the new chain.
   */
  clearStripInsertParameterBases(ref: StripRef): void {
    const target = stripTarget(ref);
    if (target.master) {
      this.native.clearMasterInsertParameterBases();
    } else {
      this.native.clearTrackInsertParameterBases(target.trackId);
    }
  }

  /**
   * Clears the stored base values of the inserts of bus `busId` that automation offsets are applied to.
   * Not safe concurrently with {@link process}.
   */
  clearBusInsertParameterBases(busId: number): void {
    this.native.clearBusInsertParameterBases(busId);
  }

  /**
   * Resolves a strip insert parameter (by its JSON-key name) to the reserved
   * automation id usable with `setAutomationLane` / `setParameter`. Throws
   * `RangeError` when the track, insert, or name is unknown, as Node does and as
   * Python raises `SonareValueError`; no surface returns a `-1` sentinel.
   *
   * This is how a mastering processor gets time-varying automation: the
   * `eq.*`, `dynamics.*`, `saturation.*`, `spectral.*`, `stereo.*`,
   * `maximizer.*` and `multiband.*` processors are all available as strip
   * inserts, so placing one on a strip and resolving its parameter here drives
   * it at audio-block precision, live and offline alike. The whole-signal stages of the offline
   * mastering chain that have no insert form (`repair.declick`, `repair.declip`,
   * `repair.trimSilence`, `loudness`, and the match stages) have no automation id: they buffer the
   * entire signal by construction and do not run on the realtime path. The four realtime repair
   * inserts (`repair.decrackle`, `repair.dehum`, `repair.denoiseClassical`,
   * `repair.dereverbClassical`) load into a strip, but every one of their parameters is
   * construction-only, so no automation id resolves (RangeError) and an edit needs a strip
   * replacement.
   *
   * Track, bus and master insert ids share one lifetime rule: an id names its
   * strip by identity and the kind of processor in its slot (for
   * `effects.gsEfx`, its EFX type too), so it survives lane and bus reorders
   * and the removal of other strips, and stays valid until its track or bus is
   * removed or its slot comes to hold another kind of processor. After that it
   * applies nothing, its queued edits are dropped, and it is never reissued;
   * resolve again for the new processor. A change that would take the engine
   * past its 8192 insert-id entries is refused.
   */
  resolveStripInsertAutomationId(ref: StripRef, insertIndex: number, paramName: string): number {
    const target = stripTarget(ref);
    return target.master
      ? this.native.resolveMasterInsertAutomationId(insertIndex, paramName)
      : this.native.resolveTrackInsertAutomationId(target.trackId, insertIndex, paramName);
  }

  /** Bus-strip counterpart of {@link resolveStripInsertAutomationId}. */
  resolveBusInsertAutomationId(busId: number, insertIndex: number, paramName: string): number {
    return this.native.resolveBusInsertAutomationId(busId, insertIndex, paramName);
  }

  /**
   * Resolve a strip's fader (`'faderDb'`), pan (`'pan'`) or width (`'width'`) to
   * its reserved automation id, usable with `setAutomationLane` / `setParameter`.
   * A track ref has no width, so `'width'` on one is a `RangeError`. The id
   * names the track, not its lane position, so it keeps driving that track
   * across {@link setTrackLanes} reorders and applies nothing once the track is
   * removed; the master strip always exists, so its id never goes stale. Throws
   * `RangeError` when the track has no lane or the name is none of the three.
   */
  resolveStripAutomationId(ref: StripRef, kind: 'faderDb' | 'pan' | 'width'): number {
    const target = stripTarget(ref);
    assertString(kind, 'kind');
    if (target.master) {
      return this.native.resolveMasterAutomationId(kind);
    }
    return this.native.resolveTrackLaneAutomationId(target.trackId, kind);
  }

  /**
   * Resolve a bus's fader (`'faderDb'`) to its reserved automation id. Same
   * lifetime rule as {@link resolveStripInsertAutomationId}: the id names the
   * bus, not its position in the bus list, so it keeps driving that bus across
   * {@link setTrackBuses} reorders and the removal of other buses, and applies
   * nothing once the bus is removed. Throws `RangeError` when the bus is not
   * configured or the name is not `'faderDb'`.
   */
  resolveBusAutomationId(busId: number, paramName: 'faderDb'): number {
    return this.native.resolveBusAutomationId(busId, paramName);
  }

  /**
   * Queue a strip fader change in dB: the strip's `'faderDb'` automation id plus
   * {@link setParameter}.
   */
  setStripFaderDb(ref: StripRef, faderDb: number, renderFrame?: number): void {
    this.setParameter(this.resolveStripAutomationId(ref, 'faderDb'), faderDb, renderFrame);
  }

  /** Queue a bus gain change in dB: the bus's `'faderDb'` automation id plus {@link setParameter}. */
  setBusGainDb(busId: number, gainDb: number, renderFrame?: number): void {
    this.setParameter(this.resolveBusAutomationId(busId, 'faderDb'), gainDb, renderFrame);
  }

  /**
   * Resolves a hosted instrument's continuous parameter (by its JSON-key name)
   * to the reserved automation id usable with `setAutomationLane` /
   * `setParameter`, so an instrument parameter is driven at audio-block
   * precision exactly like a strip insert. Throws `RangeError` when the destination
   * has no bound instrument, the instrument exposes no automatable parameters,
   * or the name is unknown.
   *
   * For the NativeSynth ({@link setSynthInstrument}) the names are the
   * continuous {@link SynthPatch} fields: `gain`, `busDrive`, `cutoffHz`,
   * `resonanceQ`, `drive`, `keyTrack`, `envToCutoffCents`, `velToCutoffCents`,
   * `ampAttackMs`, `ampDecayMs`, `ampSustain`, `ampReleaseMs`,
   * `filterAttackMs`, `filterDecayMs`, `filterSustain`, `filterReleaseMs`,
   * `lfoRateHz`, `lfoToPitchCents`, `lfo2RateHz`, `glideMs`, `bodyMix`,
   * `stereoSpread`, `detuneCents`, `driftCents`, `pitchOffsetCents`,
   * `hpCutoffHz`, `sampleHoldHz`, `bitDepth`, `driftRateHz`, `ampDelayMs`,
   * `ampHoldMs`, `filterDelayMs`, `filterHoldMs`.
   *
   * Structural fields (`preset`, `engineMode`, `waveform`, `filterModel`,
   * `unison`, `polyphony`, `body`, `modRoutings`) are not automatable and
   * throw `RangeError`: they resize voice pools or swap DSP topology, which is not
   * audio-thread safe. Rebind the instrument with a new patch instead.
   *
   * All automatable parameters of a NativeSynth reach already-sounding voices
   * from the next processed block. Voices using GM program patches are
   * unaffected; parameters apply to NativeSynth's own patch only.
   *
   * The id survives an unbind/rebind of the same destination and applies
   * nothing while that destination is unbound.
   */
  resolveInstrumentAutomationId(destinationId: number, paramName: string): number {
    return this.native.resolveInstrumentAutomationId(destinationId, paramName);
  }

  /** Sets a track strip's pan position in realtime (glitch-free). The master strip has no setter: drive `resolveStripAutomationId('master', 'pan')`. */
  setStripPan(ref: StripRef, pan: number): void {
    this.native.setTrackStripPan(trackOnly(ref), pan);
  }

  /** Sets a track strip's pan law in realtime; an ordinal is a `TypeError`. */
  setStripPanLaw(ref: StripRef, panLaw: PanLaw): void {
    const trackId = trackOnly(ref);
    this.native.setTrackStripPanLaw(trackId, panLawCode(panLaw, 'panLaw'));
  }

  /** Sets a track strip's pan mode in realtime; an ordinal is a `TypeError`. */
  setStripPanMode(ref: StripRef, panMode: PanMode): void {
    const trackId = trackOnly(ref);
    this.native.setTrackStripPanMode(trackId, panModeCode(panMode, 'panMode'));
  }

  /** Sets a track strip's dual-pan left/right positions in realtime. */
  setStripDualPan(ref: StripRef, leftPan: number, rightPan: number): void {
    this.native.setTrackStripDualPan(trackOnly(ref), leftPan, rightPan);
  }

  /**
   * Sets a track strip's surround placement in realtime (glitch-free; a
   * constant-power 5 ms one-pole glide). Used when the destination has more than
   * two channels. Omitted fields default to a centered point source. Throws a
   * RangeError for `azimuth` outside [-180, 180] or `divergence`/`lfe` outside [0, 1],
   * and for an unknown track, a track without a lane strip, or a non-finite field;
   * a TypeError for a key outside those three.
   */
  setStripSurroundPan(ref: StripRef, pan: SurroundPan): void {
    const trackId = trackOnly(ref);
    requestObject('setStripSurroundPan', pan, 'pan', true);
    this.native.setTrackStripSurroundPan(trackId, pan);
  }

  /**
   * Sets a track strip's alignment delay (whole samples), moving this lane
   * later relative to every other lane. It is not latency: PDC does not
   * compensate it and the reported graph latency is unchanged.
   */
  setStripChannelDelaySamples(ref: StripRef, delaySamples: number): void {
    this.native.setTrackStripChannelDelaySamples(trackOnly(ref), delaySamples);
  }

  /**
   * Sets a bus strip's output pan position in realtime (glitch-free). Throws
   * for an unknown bus or one wider than stereo.
   */
  setBusPan(busId: number, pan: number): void {
    this.native.setBusStripPan(busId, pan);
  }

  /** Sets a bus strip's pan law in realtime; an ordinal is a `TypeError`. */
  setBusPanLaw(busId: number, panLaw: PanLaw): void {
    this.native.setBusStripPanLaw(busId, panLawCode(panLaw, 'panLaw'));
  }

  /** Sets a bus strip's pan mode in realtime; an ordinal is a `TypeError`. */
  setBusPanMode(busId: number, panMode: PanMode): void {
    this.native.setBusStripPanMode(busId, panModeCode(panMode, 'panMode'));
  }

  /** Sets a bus strip's dual-pan left/right positions in realtime. */
  setBusDualPan(busId: number, leftPan: number, rightPan: number): void {
    this.native.setBusStripDualPan(busId, leftPan, rightPan);
  }

  /** Pops the oldest clip-page request, or `undefined` when none is queued. */
  popClipPageRequest(): ClipPageSampleRequest | undefined {
    return this.native.popClipPageRequest() ?? undefined;
  }

  /** Cumulative page misses dropped because the native bounded request queue was full. A 64-bit count, exact up to `Number.MAX_SAFE_INTEGER`. */
  get clipPageRequestOverflowCount(): number {
    return this.native.clipPageRequestOverflowCount();
  }

  /** Cumulative warp-stretch requests dropped because the native queue was full. A 64-bit count, exact up to `Number.MAX_SAFE_INTEGER`. */
  get warpStretchOverflowCount(): number {
    return this.native.warpStretchOverflowCount();
  }

  /**
   * Sets the number of concurrent time-stretch voices. `voices` must be an
   * integer in `[0, 64]`; a non-integer, negative, or larger value throws and
   * leaves the capacity unchanged. Default is 8. Capacity 0 disables
   * time-stretch, so every warped clip plays resampled instead and none of
   * that counts toward {@link warpStretchOverflowCount}. A change applied
   * while the engine is running restarts the splice state of any clip
   * stretching through a voice at that moment. Control-thread only.
   */
  setWarpVoiceCapacity(voices: number): void {
    this.native.setWarpVoiceCapacity(voices);
  }

  /** The current time-stretch voice capacity (default 8). */
  get warpVoiceCapacity(): number {
    return this.native.warpVoiceCapacity();
  }

  /**
   * Sets the clip-page look-ahead window in timeline frames.
   *
   * The player reports the pages it is *about to* read that are not resident
   * yet, so a streaming host can service them before the audio thread reaches
   * them. Without look-ahead a page miss is only reported after the read
   * already produced silence, which costs one block of silence at every page
   * boundary the host has not primed — the reason a sliding-window streamer
   * cannot keep a live playhead fed from miss reports alone.
   *
   * Look-ahead requests drain through the same `popClipPageRequest` queue and
   * are queued *after* the block's genuine misses, so a host that keeps only
   * the newest request per clip (as {@link ClipPageStreamer} does) tracks the
   * look-ahead frontier.
   *
   * `prepare` defaults this to half a second at the engine's sample rate. `0`
   * disables the look-ahead. A clip whose pages are all resident produces no
   * requests at all, with or without look-ahead. Safe to call during playback.
   */
  setClipPagePrefetchFrames(frames: number): void {
    this.native.setClipPagePrefetchFrames(frames);
  }

  /** Current clip-page look-ahead window in timeline frames. */
  get clipPagePrefetchFrames(): number {
    return this.native.clipPagePrefetchFrames();
  }

  /**
   * Sets up capture in one call: buffer, source, record offset and punch
   * window. It leaves the input monitor ({@link setInputMonitor}) alone. The call states the whole setup, so an omitted field
   * returns to its default and an omitted `punch` clears the punch window. The
   * buffer is reallocated only when `numChannels` or `capacityFrames` changes,
   * and doing that while capture is armed is a `SonareError` with
   * `ErrorCode.InvalidState`.
   */
  configureCapture(options: CaptureOptions): void {
    requestObject('configureCapture', options, 'options', true);
    if (typeof options.capacityFrames !== 'number') {
      throw refuseType('capacityFrames must be an integer');
    }
    const numChannels = options.numChannels ?? 2;
    const source = resolveEnumOrdinal(options.source ?? 'output', CAPTURE_SOURCES, 'source');
    const offset = options.recordOffsetSamples ?? 0;
    if (typeof offset !== 'number') {
      throw refuseType('recordOffsetSamples must be an integer');
    }
    let punch: { start: number; end: number; respelled: Respelled } | undefined;
    if (!isAbsent(options.punch)) {
      requireObject('punch', options.punch);
      const start = capturePunchBound(
        options.punch.startPpq,
        options.punch.startSample,
        options.punch.startSec,
        ['startPpq', 'startSample', 'startSec'],
        this.sampleRate,
        (ppq) => this.sampleAtPpq(ppq),
      );
      const end = capturePunchBound(
        options.punch.endPpq,
        options.punch.endSample,
        options.punch.endSec,
        ['endPpq', 'endSample', 'endSec'],
        this.sampleRate,
        (ppq) => this.sampleAtPpq(ppq),
      );
      punch = {
        start: start.value,
        end: end.value,
        respelled: mergeRespelled(start.respelled, end.respelled),
      };
    }
    const native = this.native;
    const current = this.captureBuffer;
    const resize =
      current === undefined ||
      current.numChannels !== numChannels ||
      current.capacityFrames !== options.capacityFrames;
    if (resize && current !== undefined && native.captureStatus().armed) {
      throw invalidState('the capture buffer cannot be resized while armed');
    }
    // Every refusal comes before the first write, so a refused setup leaves the engine as it was.
    if (resize) {
      native.checkCaptureBuffer(numChannels, options.capacityFrames);
    }
    withRespelled(punch?.respelled ?? {}, () =>
      native.setCaptureTiming(offset, punch?.start ?? 0, punch?.end ?? 0, punch !== undefined),
    );
    if (resize) {
      native.setCaptureBuffer(numChannels, options.capacityFrames);
      this.captureBuffer = { numChannels, capacityFrames: options.capacityFrames };
    }
    native.setCaptureSource(source === CAPTURE_SOURCES.input ? 'input' : 'output');
  }

  /** Arms or disarms capture. */
  armCapture(state: CaptureArmState): void {
    requestObject('armCapture', state, 'state', true);
    this.native.armCapture(requireBoolean(state.armed, 'armed'));
  }

  /** Clears the capture frame counter. Call while capture is not running. */
  resetCapture(): void {
    this.native.resetCapture();
  }

  /**
   * Reads the capture state: recorded frames, overflow count, armed and punch flags, source and record offset.
   */
  captureStatus(): EngineCaptureStatus {
    return this.native.captureStatus();
  }

  /**
   * Reads the recorded samples: one `Float32Array` per capture channel, sliced to the frames recorded so far.
   */
  capturedAudio(): Float32Array[] {
    return this.native.capturedAudio();
  }

  /**
   * Renders in place, adding engine output to `channels`. Zero each plane first
   * when it contains no upstream input.
   *
   * With `{ withMonitor: true }` the monitor (cue/listen) bus is returned apart
   * from the program mix instead of being folded into it: `output` is the
   * program mix and `monitor` the monitor bus, one buffer per plane. Audio
   * thread only; each plane must not exceed the prepared block size.
   */
  process(channels: Float32Array[], options?: { withMonitor?: false }): Float32Array[];
  process(channels: Float32Array[], options: { withMonitor: true }): EngineProcessWithMonitorResult;
  process(
    channels: Float32Array[],
    options?: EngineProcessOptions,
  ): Float32Array[] | EngineProcessWithMonitorResult {
    if (options === undefined) {
      return this.native.process(channels, undefined) as Float32Array[];
    }
    let withMonitor: boolean;
    try {
      withMonitor = engineProcessMonitor('process', options);
    } catch (error) {
      throw nameNativeError(error, 'RealtimeEngine.process');
    }
    if (withMonitor) {
      return this.native.process(channels, true) as EngineProcessWithMonitorResult;
    }
    return this.native.process(channels, undefined) as Float32Array[];
  }

  /**
   * Allocates persistent per-channel WASM-heap scratch for the zero-copy
   * `channelBuffer` / `processPrepared` realtime path. Call once (off the
   * audio thread) before driving `processPrepared` from an AudioWorklet so the
   * render callback never allocates on the C++/JS heap.
   */
  prepareChannels(numChannels: number, maxFrames: number): void {
    this.native.prepareChannels(numChannels, maxFrames);
  }

  /**
   * Returns a Float32Array view onto the persistent WASM-heap scratch for one
   * channel (valid for up to `numFrames`). Fill it, call `processPrepared`, then
   * read the same view back. Re-acquire after WASM memory growth.
   */
  channelBuffer(channel: number, numFrames: number): Float32Array {
    return this.native.getChannelBuffer(channel, numFrames);
  }

  /**
   * Runs the engine in place over the prepared per-channel scratch buffers.
   * Zero each active span first when it contains no upstream input.
   * Allocation-free: safe to call on the AudioWorklet render thread after
   * `prepareChannels`.
   *
   * With `{ withMonitor: true }` the cue bus is written to the monitor scratch
   * ({@link monitorChannelBuffer}) instead of being folded into the program
   * output; that needs `prepareMonitorChannels` first.
   */
  processPrepared(numFrames: number, options?: EngineProcessOptions): void {
    if (options === undefined) {
      this.native.processPrepared(numFrames, undefined);
      return;
    }
    let withMonitor: boolean;
    try {
      withMonitor = engineProcessMonitor('processPrepared', options);
    } catch (error) {
      throw nameNativeError(error, 'RealtimeEngine.processPrepared');
    }
    this.native.processPrepared(numFrames, withMonitor ? true : undefined);
  }

  /**
   * Allocates the cue-bus counterpart of {@link prepareChannels}. Needed only
   * when PFL/AFL monitoring must reach a separate output: `processPrepared`
   * folds the cue bus into the program output, while
   * `processPrepared(frames, { withMonitor: true })` keeps the two apart. Call once, off the
   * audio thread, with at least as many channels as `prepareChannels` got.
   */
  prepareMonitorChannels(numChannels: number, maxFrames: number): void {
    this.native.prepareMonitorChannels(numChannels, maxFrames);
  }

  /**
   * Returns a Float32Array view onto the persistent cue-bus scratch for one
   * channel (valid for up to `numFrames`). Read it after
   * `processPrepared(frames, { withMonitor: true })`. Re-acquire after WASM memory growth.
   */
  monitorChannelBuffer(channel: number, numFrames: number): Float32Array {
    return this.native.getMonitorChannelBuffer(channel, numFrames);
  }

  /**
   * Render `request.channels` offline from the current transport position.
   * Requesting more planes than `prepare` reserved throws a `RangeError` rather
   * than returning silence that reads as a finished render.
   *
   * Set `finalize: false` to render one chunk of a longer timeline; see
   * {@link RenderOfflineRequest.finalize} and {@link finishOfflineRender}.
   */
  renderOffline(request: RenderOfflineRequest): Float32Array[] {
    const normalized = normalizeRenderOfflineRequest(request);
    const channels = normalized.channels;
    const call = () =>
      this.native.renderOffline(channels, normalized.blockSize, normalized.finalize);
    // The planes are copied onto the heap and rendered in place; a malformed list is the native refusal.
    return Array.isArray(channels) && channels.every((plane) => plane instanceof Float32Array)
      ? withChannelsHeap(channels, undefined, 1, call)
      : call();
  }

  /**
   * End a chunked offline render: release every note the sequencer still holds
   * and flush the PDC / alignment delay lines. Required after
   * `renderOffline({ finalize: false })`; the finalizing form does it itself.
   *
   * Skipping it leaves every note still sounding at the last chunk held. On an
   * engine-internal instrument the tail simply never releases; on a destination
   * marked external ({@link RealtimeEngine.setMidiDestinationExternal}) the
   * note-ons already left through the external MIDI queue, so the note-offs
   * emitted here are the only ones the receiving device will get and the notes
   * otherwise hang outside the engine.
   */
  finishOfflineRender(): void {
    this.native.finishOfflineRender();
  }

  /**
   * Bounce the timeline to planar channels. `numChannels` above the
   * prepared channel count throws a `RangeError`. `blockSize`, `targetSampleRate`
   * and `sourceSampleRate` are omitted for their defaults (the engine block, the
   * source rate, the engine rate); an explicit `0` is a `RangeError`. An omitted
   * `targetLufs` is -14 LUFS and any finite value is literal.
   * If the bounce throws after pre-roll or rendering begins, the engine retains changes already
   * made to its processor and transport state. The failed call returns no bounce result.
   */
  bounceOffline(options: EngineBounceOptions): EngineBounceResult {
    requestObject('bounceOffline', options, 'options', true);
    noOrdinal('dither', options.dither, Object.keys(DITHERS));
    if (typeof options.targetLufs === 'number') {
      assertFloatValue(options.targetLufs, 'targetLufs');
    }
    const { dither, ...rest } = options;
    const ditherCode =
      dither === undefined
        ? undefined
        : (resolveEnumOrdinal(dither, DITHERS, 'dither') as 1 | 2 | 3);
    const bits = options.ditherBits;
    if (ditherCode !== undefined && typeof bits === 'number') {
      if (!Number.isInteger(bits)) {
        throw refuse('ditherBits must be an integer');
      }
    }
    const call = () =>
      this.native.bounceOffline({
        ...rest,
        ...(ditherCode === undefined ? {} : { dither: ditherCode }),
      });
    const { totalFrames, numChannels, sourceSampleRate, targetSampleRate } = options;
    // The rendered planes and their interleaved copy are held together. The length is known from
    // the arguments only when it is not resampled (no target rate) or both rates are given.
    const outputRatio =
      targetSampleRate === undefined
        ? 1
        : typeof targetSampleRate === 'number' && typeof sourceSampleRate === 'number'
          ? targetSampleRate / sourceSampleRate
          : undefined;
    // A shape the native resource check refuses is that check's refusal, not a memory one.
    const result = withHeapNeedWhen(
      outputRatio !== undefined &&
        outputRatio > 0 &&
        Number.isInteger(totalFrames) &&
        totalFrames >= 1 &&
        [1, 2, 6, 8].includes(numChannels) &&
        bounceShapeFits(totalFrames, numChannels, (ditherCode ?? 0) !== 0) &&
        bounceShapeFits(
          Math.round(totalFrames * outputRatio),
          numChannels,
          (ditherCode ?? 0) !== 0,
        ),
      sampleNeed(
        'totalFrames',
        totalFrames,
        typeof sourceSampleRate === 'number' ? sourceSampleRate : undefined,
        (n) => 8 * numChannels * Math.floor(n * (outputRatio as number)),
      ),
      call,
    );
    return {
      channels: deinterleavePlanes(result.interleaved, result.numChannels),
      sampleRate: result.sampleRate,
      integratedLufs: result.integratedLufs,
      ...(result.quantizeClippedSamples === undefined
        ? {}
        : { quantizeClippedSamples: result.quantizeClippedSamples }),
    };
  }

  /**
   * Render the source layer over the span and install it as the only clip.
   * Bakes every audio clip and hosted MIDI instrument through the lane strips,
   * lane inserts and group buses; the master strip, monitor bus, engine graph,
   * capture and metronome stay live and process the frozen clip once on
   * playback. The frozen clip replaces the whole clip set and every MIDI clip is
   * withdrawn in the same call, so nothing plays twice; live MIDI input still
   * reaches the instruments. `numChannels` above the prepared channel count
   * throws a `RangeError`.
   */
  freezeOffline(options: EngineFreezeOptions): EngineFreezeResult {
    requestObject('freezeOffline', options, 'options', true);
    const { clipId, ...rest } = options;
    const clip = optionalId('clipId', clipId);
    return this.native.freezeOffline({
      ...rest,
      ...(clip === undefined ? {} : { clipId: clip }),
    });
  }

  /**
   * Drains pending process and error telemetry records, oldest first.
   *
   * @param maxRecords Most records to return (non-negative integer). Omitted: 1024. 0 returns an empty array.
   */
  drainTelemetry(maxRecords?: number): EngineTelemetry[] {
    return this.native.drainTelemetry(maxRecords).map(telemetryFromNative);
  }

  /**
   * Drains pending meter telemetry as per-plane records, oldest first. A stereo target's left
   * and right are planes 0 and 1; a surround target carries every plane.
   *
   * @param maxRecords Most records to return (non-negative integer). Omitted: 1024. 0 returns an empty array.
   */
  drainMeterTelemetry(maxRecords?: number): EngineMeterTelemetry[] {
    return this.native.drainMeterTelemetry(maxRecords).map(meterTelemetryFromNative);
  }

  /**
   * Per-insert gain reduction in dB (each <= 0) of a meter target's strip from the
   * last rendered block, in combined pre-to-post insert order. `targetId` uses the
   * meter-record encoding (0 master, 1..32 lanes, 33..40 buses; 0xFFFF monitor
   * yields an empty array). Throws for an id outside that range.
   */
  meterTargetInsertGainReduction(targetId: number): number[] {
    return this.native.meterTargetInsertGainReduction(targetId);
  }

  /**
   * Enables per-target spectrum + vectorscope capture. @param intervalFrames is
   * the minimum render-frame gap between snapshots, in [0, 2147483647] (0 disables).
   * @param bandCount is the FFT band resolution (1..64); changing it re-prepares
   * the tap. Returns the band count actually applied. A range refusal leaves the active tap
   * unchanged. If allocating memory during tap preparation fails, the new interval and band count
   * are already stored and the tap may be partially prepared.
   */
  configureScopeTelemetry(intervalFrames: number, bandCount: number): number {
    return this.native.configureScopeTelemetry(intervalFrames, bandCount);
  }

  /** Drains pending spectrum + vectorscope snapshots (per mix target). */
  drainScopeTelemetry(maxRecords?: number): EngineScopeTelemetry[] {
    return this.native.drainScopeTelemetry(maxRecords);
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

/** A paged clip source, independent of any engine; pages are supplied on demand. */
@entryClass('ClipPageProvider', ['native'])
export class ClipPageProvider {
  private nativeHandle: WasmClipPageProvider;
  private disposed = false;

  /**
   * @param options - Channel count, length and page size, all positive.
   * @throws RangeError when a dimension is not positive.
   */
  constructor(options: ClipPageProviderOptions) {
    requestObject('ClipPageProvider', options, 'options', true);
    const native = new (getSonareModule().ClipPageProvider)(
      options.numChannels,
      options.numSamples,
      options.pageFrames,
    );
    this.nativeHandle = native;
    bindNativeClipPageProvider(this, native);
  }

  private get native(): WasmClipPageProvider {
    assertHandleLive(this.disposed, 'ClipPageProvider');
    return this.nativeHandle;
  }

  /** Hand the engine one page of planar channels. Throws `InvalidState` after `destroy()`. */
  supply(pageIndex: number, channels: Float32Array[]): void {
    this.native.supply(pageIndex, channels);
  }

  /** Evict one resident page. Throws `InvalidState` after `destroy()`. */
  clear(pageIndex: number): void {
    this.native.clear(pageIndex);
  }

  /** Release the provider; a clip already scheduled keeps playing. Idempotent. */
  destroy(): void {
    if (this.disposed) {
      return;
    }
    this.disposed = true;
    this.nativeHandle.delete();
  }

  /** Releases the provider through {@link destroy}, so the instance works with `using`. */
  [Symbol.dispose](): void {
    this.destroy();
  }
}
