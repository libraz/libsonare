import type {
  Articulation,
  BuiltinSynthConfig,
  ExternalInstrument,
  PartRigEntry,
  PartRigKey,
  PartRigRequest,
  Sf2ProgramStatus,
  SynthPatch,
} from './instrument_types.js';
import { ARTICULATIONS, PART_RIG_MODES } from './instrument_types.js';
import {
  assertDeclaredKeys,
  entryClass,
  invalidState,
  nameNativeError,
  refusalOf,
  refuse,
  refuseType,
  refuseUnknownKey,
} from './internal/entry.js';
import { assertHandleLive } from './internal/handle_guard.js';
import { requireListBudget } from './internal/list_budget.js';
import { withMonoHeap } from './internal/memory_budget.js';
import { midiFxConfigJson } from './internal/midi_fx_config.js';
import { sceneArgumentJson, sceneArgumentRefusal } from './internal/mix_scene.js';
import { optionalId, optionalPositiveInt } from './internal/optional_ints.js';
import {
  checkBuiltinConfig,
  checkSf2Config,
  checkSynthPatch,
  normalizeProjectDestinationInstrument,
} from './internal/project_destination_instruments.js';
import { respellRefusal, withRespelled } from './internal/respell.js';
import { isAbsent, isNonArrayObject, UINT32_MAX } from './internal/value_guards.js';
import {
  compSegmentsToNative,
  interleaveChannels,
  type NativeProjectBounce,
  type NativeProjectBounceOptions,
  type NativeSynthBinding,
  normalizeInstrumentBindings,
  normalizePartRig,
  normalizeSynthInstrument,
  optionalName,
  partRigFromNative,
  projectAutomationLaneFromNative,
  projectAutomationLaneValue,
  projectBounceResult,
  projectChordQualityName,
  projectChordSymbolsToNative,
  projectCompileResultFromNative,
  projectFadeCurveName,
  projectFadeCurveValue,
  projectKeyModeName,
  projectKeySegmentsToNative,
  projectLoopModeName,
  projectLoopModeValue,
  projectMarkerKindName,
  projectMarkerKindValue,
  projectMidiEventsToNative,
  projectModule,
  projectOverlapPolicyName,
  projectOverlapPolicyValue,
  projectSourceFromNative,
  projectSourceKindName,
  projectStemLayoutValue,
  projectTempoCandidateFromNative,
  projectTrackKindName,
  projectTrackKindValue,
  projectWarpModeValue,
  registerProjectTimeline,
  takesToNative,
  unregisterProjectTimeline,
  type WasmProject,
  type WasmProjectTimeline,
} from './project_internal.js';
import type {
  ExternalSeparatedStemImportRequest,
  ExternalSeparatedStemImportResult,
  ProjectAnalyzeTempoRequest,
  ProjectArticulationBinding,
  ProjectAssistSidecar,
  ProjectAssistSidecarInput,
  ProjectAudioSourceMetadataInput,
  ProjectAutomationLane,
  ProjectAutomationLaneDesc,
  ProjectAutomationLaneEditDesc,
  ProjectAutoTempoOptions,
  ProjectAutoTempoRequest,
  ProjectAutoTempoResult,
  ProjectBounceOptions,
  ProjectBounceResult,
  ProjectChordSymbol,
  ProjectClip,
  ProjectClipCompSegment,
  ProjectClipDesc,
  ProjectClipFadeInput,
  ProjectClipLoopInput,
  ProjectClipTake,
  ProjectClipTakesOptions,
  ProjectCompileOptions,
  ProjectCompileResult,
  ProjectControllerProfileBinding,
  ProjectDeserializeResult,
  ProjectDestinationInstrumentBinding,
  ProjectDestinationInstrumentOptions,
  ProjectInstrument,
  ProjectKeySegment,
  ProjectLoopRecordingDesc,
  ProjectLoopRecordingResult,
  ProjectMarker,
  ProjectMarkerInput,
  ProjectMidiClipResult,
  ProjectMidiEvent,
  ProjectMidiFxBakeRequest,
  ProjectMidiFxBakeResult,
  ProjectMidiFxPreviewRequest,
  ProjectMoveClipOptions,
  ProjectNotePairValidation,
  ProjectOverlapPolicy,
  ProjectPosition,
  ProjectProgramOptions,
  ProjectSection,
  ProjectSoundFontOptions,
  ProjectSource,
  ProjectSourceAudioInput,
  ProjectTempoCandidate,
  ProjectTempoOptions,
  ProjectTempoSegment,
  ProjectTimeSignatureSegment,
  ProjectTrack,
  ProjectTrackDesc,
  ProjectTrackKind,
  ProjectTranscribeRequest,
  ProjectWarpMapDesc,
  ProjectWarpMode,
} from './project_types.js';
import type { EngineMetronomeConfig } from './public_types_engine.js';
import type { MixSceneDocument, MixSceneDocumentInput } from './public_types_mixing.js';
import type {
  ProjectVocalEditApplyRequest,
  ProjectVocalEditApplyResult,
  ProjectVocalEditDependency,
  ProjectVocalOriginalSource,
  ProjectVocalRehydrateItem,
  ProjectVocalRehydrateOptions,
} from './public_types_vocal_project.js';
import {
  assertBoundedInteger,
  assertFiniteScalar,
  assertNonNegativeFloatValue,
  assertPositiveFloatValue,
  assertSampleRate,
  assertSamples,
  assertString,
  assertU7,
  assertU32,
  C_INT_MAX,
  optionalBoolean,
  requestObject,
  requireBoolean,
  resolveOptionalNonNegative,
  sampleOneShot,
} from './validation.js';
import {
  projectApplyVocalEdit,
  projectGetVocalEditDependencies,
  projectRehydrateVocalEdits,
} from './vocal_project.js';

function validateAssistSidecarUint32(value: unknown, field: string): number {
  if (
    typeof value !== 'number' ||
    !Number.isSafeInteger(value) ||
    value < 0 ||
    value > UINT32_MAX
  ) {
    throw refuse(`${field} must be a uint32`);
  }
  return value;
}

function validateAssistSidecarPpq(value: unknown, field: string): number {
  if (typeof value !== 'number' || !Number.isFinite(value) || value < 0) {
    throw refuse(`${field} must be finite and at least 0`);
  }
  return value;
}

function validateAssistSidecarPayload(value: unknown): Uint8Array {
  if (!(value instanceof Uint8Array)) {
    throw refuseType('payload must be a Uint8Array');
  }
  return value;
}

function validateAssistSidecarModuleId(value: unknown): string {
  if (typeof value !== 'string' || value.length === 0) {
    throw refuseType('moduleId must be a non-empty string');
  }
  return value;
}

/** Reads text sent through the C UTF-8 interface without embedded NUL or replacement. */
function requireProjectText(value: unknown, argName: string): string {
  if (typeof value !== 'string') {
    throw refuseType(`${argName} must be a string`);
  }
  if (value.includes('\0')) {
    throw refuse(`${argName} must not contain NUL`);
  }
  for (let i = 0; i < value.length; i++) {
    const code = value.charCodeAt(i);
    if (code >= 0xd800 && code <= 0xdbff) {
      const next = value.charCodeAt(i + 1);
      if (!(next >= 0xdc00 && next <= 0xdfff)) {
        throw refuse(`${argName} must contain well-formed Unicode`);
      }
      i++;
    } else if (code >= 0xdc00 && code <= 0xdfff) {
      throw refuse(`${argName} must contain well-formed Unicode`);
    }
  }
  return value;
}

const PROJECT_BOUNCE_METRONOME_KEYS = [
  'enabled',
  'beatGain',
  'accentGain',
  'clickSamples',
  'clickSec',
];
const PROJECT_CONTROLLER_PROFILE_KEYS = ['destinationId', 'presetName'];
const PROJECT_ARTICULATION_KEYS = ['destinationId', 'channel', 'articulation'];
const DESTINATION_INSTRUMENT_REFUSAL_ROOTS = [
  ['instrument.synth', 'instrument.patch'],
  ['instrument.builtin', 'instrument.config'],
  ['instrument.sf2', 'instrument.config'],
] as const;

function respellDestinationInstrumentRefusal(error: unknown): unknown {
  const refusal = refusalOf(error);
  if (refusal === undefined) {
    return error;
  }
  const { subjects } = refusal;
  const respelled: Record<string, { name: string; scale: number }> = {};
  for (const subject of subjects) {
    for (const [nativeRoot, facadeRoot] of DESTINATION_INSTRUMENT_REFUSAL_ROOTS) {
      if (subject === nativeRoot || subject.startsWith(`${nativeRoot}.`)) {
        respelled[subject] = {
          name: `${facadeRoot}${subject.slice(nativeRoot.length)}`,
          scale: 1,
        };
        break;
      }
    }
  }
  return Object.keys(respelled).length === 0 ? error : respellRefusal(error, respelled);
}

function normalizeBounceMetronome(value: unknown): EngineMetronomeConfig | undefined {
  if (isAbsent(value)) {
    return undefined;
  }
  if (!isNonArrayObject(value)) {
    throw refuseType('metronome must be an EngineMetronomeConfig object');
  }
  assertDeclaredKeys(value, PROJECT_BOUNCE_METRONOME_KEYS, 'metronome');
  const record = value as Record<string, unknown>;
  const config: EngineMetronomeConfig = {
    enabled: requireBoolean(record.enabled, 'metronome.enabled'),
  };
  for (const [key, read, check] of [
    ['beatGain', record.beatGain, assertNonNegativeFloatValue],
    ['accentGain', record.accentGain, assertNonNegativeFloatValue],
  ] as const) {
    if (isAbsent(read)) {
      continue;
    }
    check(read, `metronome.${key}`);
    config[key] = read as number;
  }
  const clickSamples = record.clickSamples;
  const clickSec = record.clickSec;
  if (!isAbsent(clickSamples) && !isAbsent(clickSec)) {
    throw refuse('give metronome.clickSamples or metronome.clickSec, not both');
  }
  if (!isAbsent(clickSamples)) {
    assertBoundedInteger(clickSamples, 'metronome.clickSamples', 1, 384000);
    config.clickSamples = clickSamples;
  }
  if (!isAbsent(clickSec)) {
    assertPositiveFloatValue(clickSec, 'metronome.clickSec');
    const clickSecValue = clickSec as number;
    if (clickSecValue > 1) {
      throw refuse('metronome.clickSec must be in (0, 1]');
    }
    config.clickSec = clickSecValue;
  }
  return config;
}

function normalizeControllerProfiles(
  value: unknown,
): ProjectControllerProfileBinding[] | undefined {
  if (isAbsent(value)) {
    return undefined;
  }
  if (!Array.isArray(value)) {
    throw refuseType('controllerProfiles must be an array');
  }
  requireListBudget(value, 'controllerProfiles');
  return value.map((entry: unknown, index) => {
    const where = `controllerProfiles[${index}]`;
    if (!isNonArrayObject(entry)) {
      throw refuseType(`${where} must be a { destinationId, presetName } object`);
    }
    assertDeclaredKeys(entry, PROJECT_CONTROLLER_PROFILE_KEYS, where);
    const record = entry as Record<string, unknown>;
    assertU32(record.destinationId as number, `${where}.destinationId`);
    const presetName = requireProjectText(record.presetName, `${where}.presetName`);
    return {
      destinationId: record.destinationId as number,
      presetName,
    };
  });
}

function normalizeArticulations(value: unknown): ProjectArticulationBinding[] | undefined {
  if (isAbsent(value)) {
    return undefined;
  }
  if (!Array.isArray(value)) {
    throw refuseType('articulations must be an array');
  }
  requireListBudget(value, 'articulations');
  return value.map((entry: unknown, index) => {
    const where = `articulations[${index}]`;
    if (!isNonArrayObject(entry)) {
      throw refuseType(`${where} must be a { destinationId, channel, articulation } object`);
    }
    assertDeclaredKeys(entry, PROJECT_ARTICULATION_KEYS, where);
    const record = entry as Record<string, unknown>;
    assertU32(record.destinationId as number, `${where}.destinationId`);
    assertBoundedInteger(record.channel, `${where}.channel`, 0, 15);
    if (typeof record.articulation !== 'string') {
      throw refuseType(`${where}.articulation must be a string`);
    }
    if (!ARTICULATIONS.includes(record.articulation as Articulation)) {
      throw refuse(`${where}.articulation must be one of ${ARTICULATIONS.join(', ')}`);
    }
    return {
      destinationId: record.destinationId as number,
      channel: record.channel,
      articulation: record.articulation as Articulation,
    };
  });
}

/** The options bag of an entry point that takes an optional one: absent is `{}`, anything else must be an object. */
function optionsObject<T extends object>(
  requestName: Parameters<typeof requestObject>[0],
  options: T | undefined,
): T {
  return options === undefined ? ({} as T) : requestObject(requestName, options, 'options', true);
}

/** The fields of a part-rig key. */
const PART_RIG_KEY_KEYS = ['destinationId', 'part'];

/** A part-rig key, which is exactly a destination and a part. */
function partRigKey(key: unknown): PartRigKey {
  if (typeof key !== 'object' || key === null || Array.isArray(key)) {
    throw refuseType(`key must be an object`);
  }
  assertDeclaredKeys(key, PART_RIG_KEY_KEYS, 'key');
  return key as PartRigKey;
}

/** The instrument handed to the native reader, forwarding each callback with the instrument as `this`. */
function externalInstrumentBinding(
  instrument: ExternalInstrument,
): ExternalInstrument & { render: ExternalInstrument['render'] } {
  const wrapped: ExternalInstrument = {
    render: (outputs, frames) => instrument.render(outputs, frames),
  };
  if (typeof instrument.prepare === 'function') {
    wrapped.prepare = (sampleRate, maxBlockFrames, channels) =>
      instrument.prepare?.(sampleRate, maxBlockFrames, channels);
  }
  if (typeof instrument.onEvent === 'function') {
    wrapped.onEvent = (event) => instrument.onEvent?.(event);
  }
  if (instrument.latencySamples !== undefined) {
    wrapped.latencySamples = instrument.latencySamples;
  }
  if (instrument.tailSamples !== undefined) {
    wrapped.tailSamples = instrument.tailSamples;
  }
  return wrapped as ExternalInstrument & { render: ExternalInstrument['render'] };
}

/** Interleave planar loop-recording audio; an interleaved array passes through. */
function interleaveLoopRecording(desc: ProjectLoopRecordingDesc): ProjectLoopRecordingDesc {
  const { audio } = desc;
  if (!Array.isArray(audio)) {
    return desc;
  }
  requireListBudget(audio, 'audio');
  if ((desc as { audioChannels?: unknown }).audioChannels !== undefined) {
    throw refuseType(
      'audioChannels must be omitted for planar audio; the channel count is the number of arrays',
    );
  }
  const channels = audio.length;
  const frames = channels > 0 ? audio[0].length : 0;
  if (audio.some((plane) => plane.length !== frames)) {
    throw refuse('planar audio channels must have equal lengths');
  }
  const interleaved = new Float32Array(frames * channels);
  for (let c = 0; c < channels; c++) {
    const plane = audio[c];
    for (let i = 0; i < frames; i++) {
      interleaved[i * channels + c] = plane[i];
    }
  }
  return { ...desc, audio: interleaved, audioChannels: channels };
}

function respellSourceAudioRefusal(error: unknown, numChannels: number): unknown {
  const refusal = refusalOf(error);
  if (refusal === undefined || refusal.cEntry !== 'project_set_source_audio' || numChannels === 0) {
    return error;
  }
  const respelled: Record<string, { name: string; scale: number }> = {};
  for (const subject of refusal.subjects) {
    const match = /^channels\[(\d+)\]$/.exec(subject);
    if (match !== null) {
      const index = Number(match[1]);
      respelled[subject] = {
        name: `channels[${index % numChannels}][${Math.floor(index / numChannels)}]`,
        scale: 1,
      };
    }
  }
  return Object.keys(respelled).length === 0 ? error : respellRefusal(error, respelled);
}

/** Marks a {@link ProjectTimeline} construction as coming from this module. */
const timelineToken = Symbol('ProjectTimeline');

/**
 * Re-renders a bounce refusal the C entry names under its own binding member (`patch` /
 * `config`) at the `instrument` the caller wrote in that `{ destinationId?, instrument }` pair.
 */
function respellBounceInstrument(error: unknown): unknown {
  const refusal = refusalOf(error);
  if (refusal === undefined) {
    return error;
  }
  const respelled: Record<string, { name: string; scale: number }> = {};
  for (const subject of refusal.subjects) {
    const name = subject.replace(
      /^((?:builtin|synth|sf2)Instruments\[\d+\])\.(?:patch|config)(?=\.|$)/,
      '$1.instrument',
    );
    if (name !== subject) {
      respelled[subject] = { name, scale: 1 };
    }
  }
  return respellRefusal(error, respelled);
}

/**
 * An immutable compiled snapshot of a {@link Project}, produced by
 * {@link Project.compile} with `withTimeline` and installed into a stopped realtime engine
 * with `RealtimeEngine.applyProjectTimeline`.
 *
 * An engine keeps its own reference after an apply, so {@link destroy} may be
 * called right afterwards. The embind handle is not garbage-collected; release
 * it when no further apply needs it.
 */
@entryClass('ProjectTimeline')
export class ProjectTimeline {
  private native: WasmProjectTimeline | null;

  /**
   * Timelines are produced by {@link Project.compile} with `withTimeline`; the constructor is
   * not callable from outside this module and throws `TypeError`.
   *
   * @internal
   */
  private constructor(token: symbol, native: WasmProjectTimeline) {
    if (token !== timelineToken) {
      throw refuseType(
        'ProjectTimeline cannot be constructed; use Project.compile({ withTimeline: true })',
      );
    }
    this.native = native;
    registerProjectTimeline(this, native);
  }

  /** Release the underlying WASM object. Idempotent. */
  destroy(): void {
    if (this.native === null) {
      return;
    }
    unregisterProjectTimeline(this);
    this.native.delete();
    this.native = null;
  }

  /** Releases the timeline through {@link destroy}, so the instance works with `using`. */
  [Symbol.dispose](): void {
    this.destroy();
  }
}

/**
 * Refuse a bar index past the safe-integer range in the core's own domain terms: no such bar has a
 * representable start, and a negative one is below the domain, so neither states this surface's
 * number width.
 */
function refuseUnsafeBarIndex(barIndex: unknown): void {
  if (
    typeof barIndex === 'number' &&
    !Number.isNaN(barIndex) &&
    (Number.isInteger(barIndex) || !Number.isFinite(barIndex)) &&
    !Number.isSafeInteger(barIndex)
  ) {
    throw refuse(
      barIndex < 0
        ? 'barIndex must be an integer of at least 0'
        : 'barIndex must identify a bar with a representable PPQ start in [0, 1000000000000]',
    );
  }
}

/**
 * Headless DAW project (control-thread-only arrangement model).
 *
 * Wraps the embind `Project` class over the C-ABI keystone
 * `sonare_c_project.{h,cpp}`. Construct an empty project with `new Project()`,
 * or deserialize one with {@link Project.fromJson}; serialize back with
 * {@link toJson}; compile to a renderable timeline with {@link compile}; render
 * offline to planar float audio with {@link bounce}. The edit and MIDI
 * methods mirror the Node/Python project bindings.
 *
 * Call {@link destroy} (or use a `try/finally`) to release the underlying WASM
 * object — the embind handle is not garbage-collected automatically.
 *
 * @example
 * ```ts
 * const project = new Project();
 * try {
 *   project.setSampleRate(48000);
 *   const json = project.toJson();
 *   const restored = Project.fromJson(json);
 *   restored.destroy();
 * } finally {
 *   project.destroy();
 * }
 * ```
 */
@entryClass('Project', ['native', 'assertNotBusy', 'bounceRequest', 'bounceResult', 'readAll'])
export class Project {
  private nativeHandle: WasmProject;

  /** The native project; refused while an instrument bounce is calling back into JavaScript. */
  private get native(): WasmProject {
    assertHandleLive(this.released, 'Project');
    this.assertNotBusy();
    return this.nativeHandle;
  }

  private assertNotBusy(): void {
    if (this.instrumentBounceActive) {
      throw invalidState(
        'Project is busy: it cannot be used from inside a bounce instrument callback',
      );
    }
  }

  private set native(handle: WasmProject) {
    this.nativeHandle = handle;
  }

  private instrumentBounceActive = false;

  /**
   * Applies a vocal edit to a clip's audio.
   *
   * @param request - The edit and the original audio it applies to
   * @returns The rendered result and the stored edit state
   */
  applyVocalEdit(request: ProjectVocalEditApplyRequest): ProjectVocalEditApplyResult {
    return projectApplyVocalEdit(this.native, request);
  }

  /** The vocal-edit dependencies of the project's clips, in clip order. */
  vocalEditDependencies(): ProjectVocalEditDependency[] {
    return projectGetVocalEditDependencies(this.native);
  }

  /**
   * Re-renders the stored vocal edits against the original audio.
   *
   * @param originals - The original audio of each edited source
   * @param options - `cancel` is polled between items; return `true` to stop
   * @returns One entry per stored edit
   */
  rehydrateVocalEdits(
    originals: readonly ProjectVocalOriginalSource[],
    options?: ProjectVocalRehydrateOptions,
  ): ProjectVocalRehydrateItem[] {
    this.activeVocalRehydrateCalls += 1;
    try {
      return projectRehydrateVocalEdits(this.native, originals, options);
    } finally {
      this.activeVocalRehydrateCalls -= 1;
      if (this.activeVocalRehydrateCalls === 0 && this.deleteRequested) {
        this.nativeHandle.delete();
      }
    }
  }

  private released = false;
  private deleteRequested = false;
  private activeVocalRehydrateCalls = 0;

  constructor() {
    this.nativeHandle = new (projectModule().Project)();
  }

  /**
   * Deserialize project JSON into a new {@link Project}. Throws if the JSON is
   * malformed, surfacing the joined diagnostic messages.
   */
  static fromJson(document: string): Project {
    assertString(document, 'document');
    const project = new Project();
    // Replace the freshly-created empty handle with the deserialized one. If
    // fromJson throws (malformed JSON) the empty handle is released first so no
    // WASM object leaks.
    const restored = (() => {
      try {
        return projectModule().Project.fromJson(document, undefined);
      } catch (error) {
        project.native.delete();
        throw error;
      }
    })();
    project.native.delete();
    project.native = restored;
    return project;
  }

  /**
   * Deserialize project JSON and return native warning diagnostics emitted on
   * successful loads, such as dangling source references preserved for repair.
   */
  static fromJsonWithDiagnostics(document: string): ProjectDeserializeResult {
    assertString(document, 'document');
    const project = new Project();
    const restored = (() => {
      try {
        return projectModule().Project.fromJson(document, true);
      } catch (error) {
        project.native.delete();
        throw error;
      }
    })();
    project.native.delete();
    project.native = restored.project;
    return { project, diagnostics: restored.diagnostics };
  }

  /** Serialize the project (+ MIDI content) to deterministic JSON. */
  toJson(): string {
    return this.native.toJson();
  }

  /**
   * Set the project sample rate in Hz. Must be an integer in `[8000, 384000]`;
   * anything else throws. Applied through the edit history, so
   * it is undoable.
   */
  setSampleRate(sampleRate: number): void {
    this.native.setSampleRate(sampleRate);
  }

  /** Add a track and return its allocated stable id. */
  addTrack(desc: ProjectTrackDesc = {}): number {
    const { name, ...rest } = desc;
    const label = optionalName('name', name, 'for no name');
    return this.native.addTrack({
      ...rest,
      kind: projectTrackKindValue(desc.kind ?? 'audio'),
      ...(label === undefined ? {} : { name: label }),
    });
  }

  /**
   * Add an audio or MIDI clip and return its allocated clip id. Audio is given
   * as planar `channels` with its `sampleRate`; a clip with neither is a MIDI
   * clip or a metadata-only audio clip named by `sourceUri`.
   */
  addClip(desc: ProjectClipDesc): number {
    const { channels, sampleRate, ...rest } = requestObject('Project.addClip', desc, 'desc', true);
    if (typeof rest.trackId !== 'number') {
      throw refuseType('trackId must be an integer');
    }
    if (rest.trackId === 0) {
      throw refuse('trackId must not be 0; a clip needs an existing track');
    }
    if (channels === undefined) {
      return this.native.addClip(rest);
    }
    const planar = interleaveChannels(channels, sampleRate);
    return this.native.addClip({
      ...rest,
      audio: planar.audio,
      audioChannels: planar.numChannels,
      audioSampleRate: sampleRate,
    });
  }

  /** Import host-separated PCM through the normal audio-track/clip path. */
  importExternalStems(
    request: ExternalSeparatedStemImportRequest,
  ): ExternalSeparatedStemImportResult {
    const { sampleRate, stems } = requestObject(
      'importExternalSeparatedStem',
      request,
      'request',
      true,
    );
    if (!Array.isArray(stems)) {
      throw refuseType('stems must be an array');
    }
    requireListBudget(stems, 'stems');
    return this.native.importExternalStems({
      sampleRate,
      stems: stems.map((stem) => {
        const { channels, layout, ...rest } = stem;
        return {
          ...rest,
          layout: projectStemLayoutValue(layout),
          planarSamples: channels,
        };
      }),
    });
  }

  /**
   * Split captured loop-recording audio into takes and add one clip. `audio` may
   * be interleaved or planar (`Float32Array[]`). The last take is made active
   * unless it is partial and an earlier complete take exists; `partialTail:
   * 'drop'` does not create the partial take. A partial take is marked
   * `"partial": true` in its `takes[]` entry of `toJson()`.
   */
  addLoopRecordingTakes(desc: ProjectLoopRecordingDesc): ProjectLoopRecordingResult {
    const framesName = Array.isArray(desc.audio)
      ? 'audio[0].length'
      : 'audio.length / audioChannels';
    return withRespelled(
      {
        audioFrames: { name: framesName, scale: 1 },
        flags: { name: 'partialTail', scale: 1 },
      },
      () => this.native.addLoopRecordingTakes(interleaveLoopRecording(desc)),
    );
  }

  /**
   * Create a MIDI track + clip; returns `{ trackId, clipId }`.
   *
   * @remarks
   * The clip window is half-open, `[0, lengthPpq)`: an event at exactly
   * `lengthPpq` is outside it. Export and validation close a note still
   * sounding at the clip end with a note-off there, so a note running the full
   * length of the clip is a matched pair.
   *
   * @param startPpq Clip start in quarter notes, in [0, 1e12].
   * @param lengthPpq Clip length in quarter notes, in (0, 1e12].
   */
  addMidiClip(startPpq: number, lengthPpq: number): ProjectMidiClipResult {
    return this.native.addMidiClip(startPpq, lengthPpq);
  }

  /** Split a clip at `splitPpq` (in [0, 1e12]) and return the new clip id. */
  splitClip(clipId: number, splitPpq: number): number {
    return this.native.splitClip(clipId, splitPpq);
  }

  /**
   * Trim a clip's start / length in PPQ.
   *
   * @param newStartPpq New clip start in quarter notes, in [0, 1e12].
   * @param newLengthPpq New clip length in quarter notes, in (0, 1e12].
   */
  trimClip(clipId: number, newStartPpq: number, newLengthPpq: number): void {
    this.native.trimClip(clipId, newStartPpq, newLengthPpq);
  }

  /** Move a clip to `newStartPpq` (in [0, 1e12]), and to another track when `options.trackId` is given. */
  moveClip(clipId: number, newStartPpq: number, options?: ProjectMoveClipOptions): void {
    const trackId = optionalId(
      'trackId',
      optionsObject('Project.moveClip', options).trackId,
      'to keep the track',
    );
    this.native.moveClip(clipId, newStartPpq, trackId ?? 0);
  }

  /** Change a track kind via an undoable edit. */
  setTrackKind(trackId: number, kind: ProjectTrackKind): void {
    this.native.setTrackKind(trackId, projectTrackKindValue(kind));
  }

  /** Set a clip's warp reference id (0 clears it). */
  setClipWarpRef(clipId: number, warpRefId: number): void {
    this.native.setClipWarpRef(clipId, warpRefId);
  }

  /** Set a clip's warp playback mode. */
  setClipWarpMode(clipId: number, mode: ProjectWarpMode): void {
    this.native.setClipWarpMode(clipId, projectWarpModeValue(mode));
  }

  /** Add or replace a first-class warp map referenced by clip warp ids. */
  setWarpMap(map: ProjectWarpMapDesc): void {
    if (!isNonArrayObject(map)) {
      throw refuseType('map must be an object');
    }
    const { name, ...rest } = map;
    const label = optionalName('name', name, 'for no name');
    this.native.setWarpMap(label === undefined ? rest : { ...rest, name: label });
  }

  /** Remove a first-class warp map by id. */
  removeWarpMap(warpRefId: number): void {
    this.native.removeWarpMap(warpRefId);
  }

  /**
   * Route a track's MIDI to host-instrument `destinationId`. Destination `0`,
   * which every track starts on, is a real id like any other. The compiler
   * stamps every MIDI clip on the track with this id so the engine dispatches
   * its events to the instrument registered for that destination.
   * Routes through an undoable edit command. Builtin, NativeSynth, and SF2
   * instruments retain source-track provenance inside a shared destination
   * voice pool. With only zero-latency instruments bound, live lanes and
   * channel-strip bounces remain aligned. Configure one live lane per source
   * track that needs strip processing.
   */
  setTrackMidiDestination(trackId: number, destinationId?: number | null): void {
    this.native.setTrackMidiDestination(trackId, destinationId ?? 0);
  }

  /** Set or clear the instrument and optional bank/program for a MIDI destination. */
  setDestinationInstrument(
    destinationId: number,
    instrument?: ProjectInstrument | null,
    options?: ProjectDestinationInstrumentOptions,
  ): void {
    assertU32(destinationId, 'destinationId');
    const normalized = normalizeProjectDestinationInstrument(instrument, options);
    try {
      this.native.setDestinationInstrument(
        destinationId,
        normalized.instrument,
        normalized.options,
      );
    } catch (error) {
      throw respellDestinationInstrumentRefusal(error);
    }
  }

  /** Every stored instrument binding, in destination-id order. */
  destinationInstruments(): ProjectDestinationInstrumentBinding<ProjectInstrument>[] {
    return this.native.destinationInstruments();
  }

  /**
   * Set a track's linear playback gain (1.0 = unity; >= 0) via an undoable edit.
   *
   * The value reaches the track's audio and MIDI alike, but the stage it lands
   * on follows the track's channel strip. A strip bound by this track alone
   * (including one synthesized for an unbound track) carries the controls on its
   * own fader and panner. A strip several tracks share processes their sum and
   * carries none of them; each track applies its controls upstream instead — on
   * its own clip schedules for audio, on its track lane for MIDI.
   *
   * A MIDI track's gain/pan on a shared strip ride the track lane, which is fed
   * per source track only by an instrument that preserves source-track identity
   * (see {@link setTrackMidiDestination}). An opaque host-callback instrument, or
   * one reporting non-zero latency, renders one buffer per destination and has no
   * per-track stage on a shared strip, so its gain/pan do not reach the bounce
   * there; bind such an instrument to a track with an exclusive strip. Mute and
   * solo are unaffected: a silenced MIDI track schedules no events at all.
   */
  setTrackGain(trackId: number, gain: number): void {
    this.native.setTrackGain(trackId, gain);
  }

  /**
   * Set the rig of one part (0-15), or of the destination's default when `part`
   * is {@link PART_RIG_ALL_PARTS}, on MIDI destination `destinationId`, via an
   * undoable edit. `'chain'` takes 1-8 `inserts` and is the only mode that does;
   * a destination no track references is stored and read back all the same.
   * Refused: an insert of the wrong shape (`TypeError`), an out-of-range part,
   * an unknown mode or processor, or inserts on a non-chain mode (`RangeError`),
   * and an insert chain in a build without mastering (`NotSupported`).
   */
  setPartRig(request: PartRigRequest): void {
    requestObject('setPartRig', request, 'request', true);
    if (typeof request.mode === 'number') {
      throw refuseType(`mode must be one of ${PART_RIG_MODES.join(', ')}`);
    }
    const rig = normalizePartRig(request);
    this.native.setPartRig(rig.destinationId, rig.part, rig.mode as never, rig.insertsJson);
  }

  /** The stored rig for `key`, or null when none is stored. */
  partRig(key: PartRigKey): PartRigEntry | null {
    const rig = normalizePartRig(partRigKey(key));
    return partRigFromNative(this.native.getPartRig(rig.destinationId, rig.part));
  }

  /** Remove the stored rig for `key` via an undoable edit (no-op when absent). */
  clearPartRig(key: PartRigKey): void {
    const rig = normalizePartRig(partRigKey(key));
    this.native.clearPartRig(rig.destinationId, rig.part);
  }

  /** Set a track's mute flag via an undoable edit (a muted track is silent). */
  setTrackMute(trackId: number, mute: boolean): void {
    this.native.setTrackMute(trackId, requireBoolean(mute, 'mute'));
  }

  /** Set a track's solo flag via an undoable edit (when any track is soloed, only soloed tracks sound). */
  setTrackSolo(trackId: number, solo: boolean): void {
    this.native.setTrackSolo(trackId, requireBoolean(solo, 'solo'));
  }

  /**
   * Set a track's stereo balance in [-1, +1] (0 = center) via an undoable edit.
   *
   * See {@link setTrackGain} for which stage a track's controls land on. The pan
   * law that shapes the balance belongs to that stage: the strip's configured law
   * on a channel strip and on the clips of an audio track sharing a strip, and
   * the track lane's law for a MIDI track sharing a strip (the law of whatever
   * strip the host bound to that lane, or a linear balance when none is bound).
   * Every law is normalized so a centered track stays at unity and only the away
   * channel is attenuated, so the difference is a taper, not a level offset.
   *
   * @throws {RangeError} when `pan` is outside `[-1, 1]` or non-finite, or the
   *   track is unknown; the project and its undo history are left unchanged.
   */
  setTrackPan(trackId: number, pan: number): void {
    this.native.setTrackPan(trackId, pan);
  }

  /** Undo the most recent edit. */
  undo(): void {
    this.native.undo();
  }

  /** Redo the most recently undone edit. */
  redo(): void {
    this.native.redo();
  }

  /** Clear the undo/redo history without changing the current project state. */
  clearHistory(): void {
    this.native.clearHistory();
  }

  /**
   * Cap the undo history depth; evicts oldest entries beyond the cap.
   *
   * @throws {RangeError} for a `depth` outside [1, 500000000] or not an integer
   */
  setMaxUndoDepth(depth: number): void {
    this.native.setMaxUndoDepth(depth);
  }

  /** Set the combined undo/redo history byte cap. Zero disables retention. */
  setMaxHistoryBytes(bytes: number): void {
    this.native.setMaxHistoryBytes(bytes);
  }

  /**
   * Replace a MIDI clip's entire event list.
   *
   * Each event is `{ ppq, word0, word1?, sysex? }`; SysEx bytes are copied into
   * the project and can be read back with {@link midiEvents}.
   *
   * Only events inside the clip's half-open window `[0, lengthPpq)` (after the
   * source offset) are kept for export; a note still sounding at the clip end,
   * including one whose note-off sits at or past `lengthPpq`, is closed with a
   * note-off at the clip end.
   * @throws {TypeError} when the event list or any field has the wrong type
   * @throws {RangeError} when an event value is outside its domain
   */
  setMidiEvents(clipId: number, events: ReadonlyArray<ProjectMidiEvent>): void {
    const detached = projectMidiEventsToNative(events);
    const respelled: Record<string, { name: string; scale: number }> = {};
    detached.forEach((event, index) => {
      if (!isAbsent(event.sysex)) {
        const path = `events[${index}]`;
        respelled[`${path}.sysexSize`] = { name: `${path}.sysex`, scale: 1 };
      }
    });
    withRespelled(respelled, () => this.native.setMidiEvents(clipId, detached));
  }

  /**
   * Read MIDI events in stable PPQ order, including fresh bytes for each SysEx payload.
   *
   * @throws {RangeError} when `clipId` does not name a MIDI clip
   * @throws {SonareError} when stored event data cannot be represented
   */
  midiEvents(clipId: number): ProjectMidiEvent[] {
    return this.native.midiEvents(clipId);
  }

  /**
   * Import an in-memory SMF buffer; returns the first added clip id.
   * Malformed or partially truncated tracks are rejected instead of installing
   * a silently shortened clip.
   */
  importSmf(data: Uint8Array): number {
    return this.native.importSmf(data);
  }

  /**
   * Export the project's tempo map + MIDI clips to an SMF byte buffer.
   *
   * @remarks
   * The buffer owns a plain `ArrayBuffer`, which is what the `Blob` / `File`
   * constructors accept — so `new Blob([project.exportSmf()])` compiles without
   * a copy through `new Uint8Array(...)` first.
   */
  exportSmf(): Uint8Array<ArrayBuffer> {
    return this.native.exportSmf();
  }

  /**
   * Import a MIDI 2.0 Clip File (`SMF2CLIP`); returns the first added clip id.
   * Unlike {@link importSmf}, MIDI 2.0 channel-voice messages (16-bit velocity,
   * 32-bit CC, per-note / registered controllers, bank-valid Program Change)
   * survive without loss.
   */
  importClipFile(data: Uint8Array): number {
    return this.native.importClipFile(data);
  }

  /**
   * Export the project's tempo map + MIDI clips to a MIDI 2.0 Clip File
   * (`SMF2CLIP`) byte buffer. MIDI 2.0-only events are written without loss —
   * prefer this over {@link exportSmf} when MIDI 2.0 fidelity matters.
   *
   * @remarks
   * As with {@link exportSmf}, the buffer owns a plain `ArrayBuffer` and goes
   * straight into a `Blob`.
   */
  exportClipFile(): Uint8Array<ArrayBuffer> {
    return this.native.exportClipFile();
  }

  /**
   * Set a MIDI clip's program at source PPQ 0 on one UMP group and channel
   * (both default to 0). Pass `options.bank` to emit a Bank Select; omit it for none.
   */
  setProgram(clipId: number, program: number, options?: ProjectProgramOptions): void {
    const { group, channel, bank } =
      options === undefined
        ? ({} as ProjectProgramOptions)
        : requestObject('Project.setProgram', options, 'options', true);
    if (bank !== undefined && (typeof bank !== 'object' || bank === null)) {
      throw refuseType('bank must be an object { msb, lsb }');
    }
    // The native call takes one 14-bit bank (MSB << 7 | LSB); a negative omits Bank Select.
    const packed =
      bank === undefined
        ? undefined
        : (assertU7(bank.msb, 'bank.msb') << 7) | assertU7(bank.lsb, 'bank.lsb');
    this.native.setProgram(
      clipId,
      program,
      resolveOptionalNonNegative(packed, 'bank'),
      group,
      channel,
    );
  }

  /**
   * Destructively bake a MIDI-FX chain into all stored events. Large clips are
   * drained without truncation; failure leaves the original clip unchanged.
   * Setting `withSourceIndex` also returns per-event provenance, so a selection
   * or an editorial annotation can be carried across the bake.
   */
  bakeMidiFx(request: ProjectMidiFxBakeRequest): ProjectMidiFxBakeResult {
    const { clipId, config, withSourceIndex } = requestObject(
      'bakeMidiFx',
      request,
      'request',
      true,
    );
    const configJson = midiFxConfigJson(config);
    if (!optionalBoolean(withSourceIndex, 'withSourceIndex', false)) {
      this.native.bakeMidiFx(clipId, configJson, undefined);
      return {};
    }
    return { sourceIndex: this.native.bakeMidiFx(clipId, configJson, true) };
  }

  /**
   * Count the events {@link bakeMidiFx} would produce for this clip and
   * configuration, without mutating the project. The transform is
   * deterministic, so the count matches what the bake goes on to produce.
   */
  previewMidiFxCount(request: ProjectMidiFxPreviewRequest): number {
    const { clipId, config } = requestObject('previewMidiFx', request, 'request', true);
    const configJson = midiFxConfigJson(config);
    return this.native.previewMidiFxCount(clipId, configJson);
  }

  /**
   * Pre-flight check for hanging / unmatched notes in a MIDI clip: reports
   * whether every note-on in the exported half-open playback window
   * `[0, lengthPpq)` has a matching note-off (FIFO per group+channel+note). A
   * note still sounding at the clip end is closed there by export, so it
   * validates as paired. Useful before bouncing to catch a stuck note. Throws if `clipId` is unknown or not a MIDI clip.
   */
  validateMidiNotes(clipId: number): ProjectNotePairValidation {
    return this.native.validateMidiNotes(clipId);
  }

  /**
   * Transcribe mono audio straight into a MIDI clip's event list, **replacing**
   * whatever it held — exactly as {@link setMidiEvents} does.
   *
   * The PPQ grid is this project's own tempo map, which is why there is no
   * `tempoBpm` field: a project whose tempo was installed by {@link autoTempo}
   * transcribes onto that map rather than onto a second, separately detected
   * tempo. Use the standalone `transcribe` when you want events without a
   * project.
   *
   * Quantizing, tempo detection and key/chord annotation are not done here —
   * see `transcribe` for what each belongs to.
   *
   * @returns the number of notes written (half the events)
   * @throws {RangeError} on empty `samples`, a non-finite sample, or a
   *   `sampleRate` outside `[8000, 384000]`
   * @throws {RangeError} on an option outside its domain
   * @throws {TypeError} on a request key it does not declare
   * @throws {RangeError} when `clipId` is unknown or not a MIDI clip
   * @throws {SonareError} `NotSupported` when the library was built without the pitch
   *   editor
   */
  transcribeToClip(request: ProjectTranscribeRequest): number {
    const checked = requestObject('transcribeToClip', request, 'request', true);
    assertSamples(checked.samples, true);
    assertSampleRate(checked.sampleRate);
    const { clipId, samples, sampleRate, ...options } = checked;
    return withMonoHeap(samples, sampleRate, 1, () =>
      this.native.transcribeToClip(clipId, samples, sampleRate, options),
    );
  }

  /**
   * Return ranked tempo-octave and detected-meter candidates without editing.
   * Takes `(samples, sampleRate, options?)` or one request object.
   */
  analyzeTempo(
    samples: Float32Array,
    sampleRate: number,
    options?: ProjectTempoOptions,
  ): ProjectTempoCandidate[];
  analyzeTempo(request: ProjectAnalyzeTempoRequest): ProjectTempoCandidate[];
  analyzeTempo(...args: unknown[]): ProjectTempoCandidate[] {
    const { samples, sampleRate, ...options } = sampleOneShot<ProjectAnalyzeTempoRequest>(
      'Project.analyzeTempo',
      args,
    );
    const call = () => this.native.analyzeTempo(samples, sampleRate, options);
    // The native reader refuses any other input; only a typed array is sized here.
    const candidates =
      samples instanceof Float32Array ? withMonoHeap(samples, sampleRate, 1, call) : call();
    return candidates.map(projectTempoCandidateFromNative);
  }

  /**
   * Detect and install a ranked tempo candidate; optionally apply the detected
   * meter. Takes `(samples, sampleRate, options?)` or one request object.
   *
   * @remarks
   * `candidateIndex` indexes the ranking {@link analyzeTempo} produced, so pair
   * the two on the same scoring options. Read the installed map back with
   * {@link tempoSegments}.
   */
  autoTempo(
    samples: Float32Array,
    sampleRate: number,
    options?: ProjectAutoTempoOptions,
  ): ProjectAutoTempoResult;
  autoTempo(request: ProjectAutoTempoRequest): ProjectAutoTempoResult;
  autoTempo(...args: unknown[]): ProjectAutoTempoResult {
    const { samples, sampleRate, candidateIndex, applyTimeSignatures, ...options } =
      sampleOneShot<ProjectAutoTempoRequest>('Project.autoTempo', args, (request) => {
        for (const key of [
          'candidateIndex',
          'tempoUpdateIntervalBeats',
          'rampThreshold',
        ] as const) {
          const value = request[key];
          if (!isAbsent(value) && typeof value !== 'number') {
            throw refuseType(
              `${key} must be ${key === 'rampThreshold' ? 'a number' : 'an integer'}`,
            );
          }
        }
        for (const key of [
          'applyTimeSignatures',
          'adaptiveTempo',
          'includeOctaveCandidates',
        ] as const) {
          const value = request[key];
          if (!isAbsent(value) && typeof value !== 'boolean') {
            throw refuseType(`${key} must be a boolean`);
          }
        }
      });
    const applyMeter = optionalBoolean(applyTimeSignatures, 'applyTimeSignatures', false);
    const call = () =>
      this.native.autoTempo(samples, sampleRate, candidateIndex ?? 0, applyMeter, options);
    // The native reader refuses any other input; only a typed array is sized here.
    return samples instanceof Float32Array ? withMonoHeap(samples, sampleRate, 1, call) : call();
  }

  /** Snap `ppq` (in [0, 1e12]) to a bar (`division=0`), beat (`1`), or beat subdivision (`2+`). */
  snapToGrid(ppq: number, strength = 1.0, division = 1): number {
    return this.native.snapToGrid(ppq, strength, division);
  }

  /**
   * Compile the project, surfacing diagnostics. With `{ withTimeline: true }`
   * the result also carries `timeline`: a {@link ProjectTimeline} to install
   * with `RealtimeEngine.applyProjectTimeline`, absent when an error diagnostic
   * means nothing compiled.
   */
  compile(options?: ProjectCompileOptions): ProjectCompileResult {
    const withTimeline = optionalBoolean(
      optionsObject('Project.compile', options).withTimeline,
      'withTimeline',
      false,
    );
    if (!withTimeline) {
      return projectCompileResultFromNative(this.native.compile(undefined));
    }
    const { timeline, ...result } = this.native.compile(true);
    const compiled = projectCompileResultFromNative(result);
    if (timeline === null) {
      return compiled;
    }
    return {
      ...compiled,
      timeline: new (
        ProjectTimeline as unknown as new (
          token: symbol,
          native: WasmProjectTimeline,
        ) => ProjectTimeline
      )(timelineToken, timeline),
    };
  }

  /** The native options of one bounce, after the sentinel refusals. */
  private bounceRequest(request: ProjectBounceOptions): NativeProjectBounceOptions {
    const native: NativeProjectBounceOptions = {};
    const totalFrames = optionalPositiveInt(
      'totalFrames',
      request.totalFrames,
      Number.MAX_SAFE_INTEGER,
    );
    const blockSize = optionalPositiveInt('blockSize', request.blockSize, C_INT_MAX);
    const numChannels = optionalPositiveInt('numChannels', request.numChannels, C_INT_MAX);
    if (totalFrames !== undefined) {
      native.totalFrames = totalFrames;
    }
    if (blockSize !== undefined) {
      native.blockSize = blockSize;
    }
    if (numChannels !== undefined) {
      native.numChannels = numChannels;
    }
    if (!isAbsent(request.instrumentLatencySamples)) {
      const latency = request.instrumentLatencySamples;
      if (typeof latency !== 'number') {
        throw refuseType('instrumentLatencySamples must be an integer');
      }
      native.instrumentLatencySamples = latency;
    }
    if (!isAbsent(request.countInBars)) {
      native.countInBars = request.countInBars;
    }
    const metronome = normalizeBounceMetronome(request.metronome);
    if (metronome !== undefined) {
      native.metronome = metronome;
    }
    const controllerProfiles = normalizeControllerProfiles(request.controllerProfiles);
    if (controllerProfiles !== undefined) {
      native.controllerProfiles = controllerProfiles;
    }
    const articulations = normalizeArticulations(request.articulations);
    if (articulations !== undefined) {
      native.articulations = articulations;
    }
    return native;
  }

  private bounceResult(raw: NativeProjectBounce): ProjectBounceResult {
    return projectBounceResult(raw, this.native.getSampleRate());
  }

  /**
   * Compile + render the project offline to planar float audio. MIDI tracks
   * render silently unless an instrument kind is bound through the options:
   * `builtinInstruments`, `synthInstruments`, `sf2Instruments` and
   * `instruments`. Each is an array of `{ destinationId?, instrument }` pairs
   * (`destinationId` omitted is destination `0`); an empty array binds nothing.
   * A destination bound twice, within one kind or across kinds, is refused
   * with a `RangeError`.
   *
   * - `builtinInstruments`: {@link BuiltinSynthConfig} oscillator synth. A bare
   *   config without an `instrument` key is refused by name.
   * - `synthInstruments`: patch-driven NativeSynth ({@link SynthPatch}; name a
   *   catalog preset through its `preset` field, see {@link synthPresetNames}).
   *   With `useGmPrograms` enabled, MIDI program changes select the matching
   *   General MIDI voice while the patch remains the fallback. An
   *   `engineMode: 'sample'` patch reads its PCM from the {@link SampleBank}
   *   passed as `sampleBank`; the bank must still be alive when the bounce runs.
   * - `sf2Instruments`: GS-compatible SoundFont player
   *   fed by the project's default SoundFont or by the binding's `soundFontUri`.
   *   Programs the SoundFont does not cover play through the built-in GM fallback bank.
   * - `instruments`: {@link ExternalInstrument}s you implement in JavaScript.
   *   Every callback runs synchronously while this method is blocked, so a
   *   callback returning a Promise is refused with a `TypeError`. A callback
   *   that throws stops all further callbacks, and the bounce rethrows that
   *   first error once it returns (a native failure is reported ahead of it).
   *   While the bounce runs, using this project from inside a callback throws
   *   `InvalidState`. One instrument shared by tracks that feed different
   *   channel strips throws a `SonareError` with `NOT_SUPPORTED`.
   *
   * When `totalFrames` is omitted the render length is derived from the
   * arrangement (plus the instruments' release tail), so a project with content
   * renders without computing a frame count; an empty project yields no frames.
   * `countInBars` prepends silent pre-roll at the initial tempo and meter. A click
   * is mixed after the master only when `metronome.enabled` is `true`.
   * The result is at the project sample rate; a bounce is never resampled.
   *
   * @example
   * ```ts
   * const { channels, sampleRate } = project.bounce({
   *   numChannels: 2,
   *   builtinInstruments: [{ instrument: { waveform: 'saw' } }],
   * });
   * ```
   */
  bounce(options?: ProjectBounceOptions): ProjectBounceResult {
    const request = optionsObject('Project.bounce', options ?? undefined);
    const { builtinInstruments, instruments, synthInstruments, sf2Instruments } = request;
    const builtinBindings =
      builtinInstruments === undefined
        ? undefined
        : normalizeInstrumentBindings(
            builtinInstruments,
            (instrument, _binding, label) => {
              checkBuiltinConfig(instrument as Record<string, unknown>, `${label}.instrument`);
              return instrument;
            },
            'builtinInstruments',
          );
    if (!isAbsent(instruments)) {
      const pairs = Array.isArray(instruments) ? instruments : [instruments];
      requireListBudget(pairs, 'instruments');
      pairs.forEach((pair, index) => {
        const instrument = (pair as { instrument?: ExternalInstrument } | null)?.instrument;
        for (const key of ['prepare', 'onEvent', 'render'] as const) {
          const callback = instrument?.[key];
          if (
            instrument !== undefined &&
            typeof callback !== 'function' &&
            (key === 'render' || (callback ?? null) !== null)
          ) {
            throw refuseType(`instruments[${index}].instrument.${key} must be a function`);
          }
        }
      });
    }
    const externalBindings =
      instruments === undefined
        ? undefined
        : normalizeInstrumentBindings(instruments, externalInstrumentBinding, 'instruments');
    const synthBindings =
      synthInstruments === undefined
        ? undefined
        : normalizeInstrumentBindings(
            synthInstruments,
            (instrument, _binding, label) => {
              checkSynthPatch(instrument as Record<string, unknown>, `${label}.instrument`);
              return normalizeSynthInstrument(instrument) as NativeSynthBinding;
            },
            'synthInstruments',
          );
    const sf2Bindings =
      sf2Instruments === undefined
        ? undefined
        : normalizeInstrumentBindings(
            sf2Instruments,
            (instrument, binding, label) => {
              const subject = `${label}.soundFontUri`;
              if ('soundFontUri' in instrument) {
                throw refuseUnknownKey(`${label}.instrument.soundFontUri`, [subject]);
              }
              checkSf2Config(instrument as Record<string, unknown>, `${label}.instrument`);
              if (binding.soundFontUri === undefined) {
                return instrument;
              }
              const soundFontUri = requireProjectText(binding.soundFontUri, subject);
              if (soundFontUri.length === 0) {
                throw refuse(`${subject} must not be empty`);
              }
              return { ...instrument, soundFontUri };
            },
            'sf2Instruments',
            ['destinationId', 'instrument', 'soundFontUri'],
          );
    const native = this.bounceRequest(request);
    const nativeProject = this.native;
    const refusalNames: Record<string, { name: string; scale: number }> = {
      'options.count_in_bars': { name: 'countInBars', scale: 1 },
    };
    for (let index = 0; index < (native.controllerProfiles?.length ?? 0); index++) {
      refusalNames[`options.controller_profiles[${index}].destination_id`] = {
        name: `controllerProfiles[${index}].destinationId`,
        scale: 1,
      };
      refusalNames[`options.controller_profiles[${index}].preset_name`] = {
        name: `controllerProfiles[${index}].presetName`,
        scale: 1,
      };
    }
    for (let index = 0; index < (native.articulations?.length ?? 0); index++) {
      refusalNames[`options.articulations[${index}].destination_id`] = {
        name: `articulations[${index}].destinationId`,
        scale: 1,
      };
      refusalNames[`options.articulations[${index}].channel`] = {
        name: `articulations[${index}].channel`,
        scale: 1,
      };
      refusalNames[`options.articulations[${index}].articulation`] = {
        name: `articulations[${index}].articulation`,
        scale: 1,
      };
    }
    this.instrumentBounceActive = externalBindings !== undefined;
    let result: ReturnType<WasmProject['bounce']>;
    try {
      result = withRespelled(refusalNames, () => {
        try {
          return nativeProject.bounce(
            native,
            builtinBindings,
            externalBindings,
            synthBindings,
            sf2Bindings,
          );
        } catch (error) {
          throw respellBounceInstrument(error);
        }
      });
    } finally {
      this.instrumentBounceActive = false;
    }
    // The adapter reports a throwing callback as data instead of throwing
    // through C++ frames, whose destructors a JS exception would skip.
    // A caller's own throw is marked foreign and passes unnamed; the adapter's refusal is named.
    if ('instrumentFailure' in result) {
      throw nameNativeError(result.instrumentFailure, 'Project.bounce');
    }
    return this.bounceResult(result);
  }

  /**
   * Load SoundFont 2 bytes, replacing the SoundFont at the selected URI.
   * Omit `uri` to select the default. Malformed input leaves the previous font in place.
   */
  loadSoundFont(data: Uint8Array, options?: ProjectSoundFontOptions): void {
    if (data instanceof Uint8Array && data.length === 0) {
      throw refuse('data must not be empty');
    }
    this.native.loadSoundFont(data, soundFontUri('Project.loadSoundFont', options));
  }

  /** Release the selected SoundFont. Omit `uri` to clear the default SoundFont. */
  clearSoundFont(options?: ProjectSoundFontOptions): void {
    this.native.clearSoundFont(soundFontUri('Project.clearSoundFont', options));
  }

  /** Number of presets in the selected SoundFont, or zero if it is unloaded. */
  soundFontPresetCount(options?: ProjectSoundFontOptions): number {
    return this.native.soundFontPresetCount(soundFontUri('Project.soundFontPresetCount', options));
  }

  /** Report the SoundFont or synth fallback selected for each played MIDI program. */
  soundFontManifest(options?: ProjectSoundFontOptions): Sf2ProgramStatus[] {
    return this.native.soundFontManifest(soundFontUri('Project.soundFontManifest', options));
  }

  /** Remove a clip (undoable). */
  removeClip(clipId: number): void {
    this.native.removeClip(clipId);
  }

  /** Set a clip's linear playback gain (>= 0; undoable). */
  setClipGain(clipId: number, gain: number): void {
    this.native.setClipGain(clipId, gain);
  }

  /** Set a clip's fade-in / fade-out regions from one object whose lengths carry their unit (undoable). */
  setClipFade(clipId: number, input: ProjectClipFadeInput): void {
    const { fadeInPpq, fadeInCurve, fadeOutPpq, fadeOutCurve } = requestObject(
      'Project.setClipFade',
      input,
      'input',
      true,
    );
    const fadeIn = {
      lengthPpq: fadeInPpq ?? 0,
      curve: projectFadeCurveValue('fadeInCurve', fadeInCurve),
    };
    const fadeOut = {
      lengthPpq: fadeOutPpq ?? 0,
      curve: projectFadeCurveValue('fadeOutCurve', fadeOutCurve),
    };
    withRespelled(
      {
        'fadeIn.lengthPpq': { name: 'fadeInPpq', scale: 1 },
        'fadeOut.lengthPpq': { name: 'fadeOutPpq', scale: 1 },
      },
      () => this.native.setClipFade(clipId, fadeIn, fadeOut),
    );
  }

  /** Audio source ids that need decoded PCM after deserialization. */
  unresolvedAudioSourceIds(): number[] {
    return this.native.unresolvedAudioSourceIds();
  }

  /** Add an unresolved audio source and return its new stable id. */
  addAudioSource(uri: string): number {
    return this.native.addAudioSource(requireProjectText(uri, 'uri'));
  }

  /** Replace an audio source's URI while retaining and returning its stable id. */
  relinkSource(sourceId: number, uri: string): number {
    assertU32(sourceId, 'sourceId');
    return withRespelled({ 'source.id': { name: 'sourceId', scale: 1 } }, () =>
      this.native.relinkSource(sourceId, requireProjectText(uri, 'uri')),
    );
  }

  /** Unresolved audio source descriptors, in the order of {@link unresolvedAudioSourceIds}; `nameOrUri` is the full URI. */
  unresolvedAudioSources(): ProjectSource[] {
    return this.native.unresolvedAudioSources().map(projectSourceFromNative);
  }

  /** Register decoded planar PCM for an existing audio source (undoable). */
  setSourceAudio(input: ProjectSourceAudioInput): void {
    const { sourceId, channels, sampleRate } = requestObject(
      'Project.setSourceAudio',
      input,
      'input',
      true,
    );
    if (typeof sourceId !== 'number') {
      throw refuseType('sourceId must be an integer');
    }
    const planar = interleaveChannels(channels, sampleRate, { scanFinite: false });
    try {
      this.native.setSourceAudio(sourceId, planar.audio, planar.numChannels, sampleRate);
    } catch (error) {
      throw respellSourceAudioRefusal(error, planar.numChannels);
    }
  }

  /** Replace an audio source's metadata strings as one undoable edit; an omitted string is cleared. */
  setAudioSourceMetadata(input: ProjectAudioSourceMetadataInput): void {
    const { sourceId, contentHash, externalStemRole } = requestObject(
      'Project.setAudioSourceMetadata',
      input,
      'input',
      true,
    );
    if (typeof sourceId !== 'number') {
      throw refuseType('sourceId must be an integer');
    }
    this.native.setAudioSourceMetadata(
      sourceId,
      optionalName('contentHash', contentHash, 'to clear it') ?? '',
      optionalName('externalStemRole', externalStemRole, 'to clear it') ?? '',
    );
  }

  /**
   * Replace a clip's take list (undoable). `options.activeTakeId` names the take
   * that plays; omit it for the clip's base source.
   */
  setClipTakes(
    clipId: number,
    takes: ReadonlyArray<ProjectClipTake>,
    options?: ProjectClipTakesOptions,
  ): void {
    const nativeTakes = takesToNative(takes);
    const activeTakeId = optionalId(
      'activeTakeId',
      optionsObject('Project.setClipTakes', options).activeTakeId,
    );
    this.native.setClipTakes(clipId, nativeTakes as never, activeTakeId ?? 0);
  }

  /** Replace a clip's comp segments (undoable). */
  setClipCompSegments(clipId: number, segments: ReadonlyArray<ProjectClipCompSegment>): void {
    this.native.setClipCompSegments(clipId, compSegmentsToNative(segments) as never);
  }

  /**
   * Set a clip's loop mode and loop length in PPQ (undoable). `loopCrossfadePpq`
   * is an equal-power crossfade at the loop seam (PPQ, finite and >= 0); omit it
   * for a hard loop. The engine clamps it to the clip's pre-roll and half the loop.
   */
  setClipLoop(clipId: number, input: ProjectClipLoopInput): void {
    const { loopMode, loopLengthPpq, loopCrossfadePpq } = requestObject(
      'Project.setClipLoop',
      input,
      'input',
      true,
    );
    if (loopLengthPpq === 0) {
      throw refuse('loopLengthPpq must not be 0; omit it to loop the whole clip');
    }
    this.native.setClipLoop(
      clipId,
      projectLoopModeValue(loopMode),
      loopLengthPpq ?? 0,
      loopCrossfadePpq ?? 0,
    );
  }

  /** Rebind a clip to a different (already-registered) source (undoable). */
  setClipSource(clipId: number, sourceId: number): void {
    if (typeof sourceId !== 'number') {
      throw refuseType('sourceId must be an integer');
    }
    this.native.setClipSource(clipId, sourceId);
  }

  /** Duplicate a clip at `newStartPpq` (in [0, 1e12]; same track); returns the new clip id. */
  duplicateClip(clipId: number, newStartPpq: number): number {
    return this.native.duplicateClip(clipId, newStartPpq);
  }

  /** Remove a track and its clips (undoable). */
  removeTrack(trackId: number): void {
    this.native.removeTrack(trackId);
  }

  /** Rename a track (undoable). */
  renameTrack(trackId: number, name: string): void {
    if (typeof name !== 'string') {
      throw refuseType('name must be a string');
    }
    this.native.renameTrack(trackId, name);
  }

  /** Set a track's mixer-strip binding and output target. Omit either field to clear it. */
  setTrackRoute(trackId: number, channelStripRef?: string, outputTarget?: string): void {
    this.native.setTrackRoute(trackId, channelStripRef ?? null, outputTarget ?? null);
  }

  /** Append an automation lane; returns its stable lane id (undoable). */
  addAutomationLane(trackId: number, desc: ProjectAutomationLaneDesc): number {
    const targetKinds = projectModule().automationTargetKindNames();
    return this.native.addAutomationLane(trackId, projectAutomationLaneValue(desc, targetKinds));
  }

  /** Replace the lane identified by its stable lane id (undoable). */
  editAutomationLane(trackId: number, laneId: number, desc: ProjectAutomationLaneEditDesc): void {
    const targetKinds = projectModule().automationTargetKindNames();
    this.native.editAutomationLane(
      trackId,
      laneId,
      projectAutomationLaneValue(desc, targetKinds, true),
    );
  }

  /** Remove the lane identified by its stable lane id (undoable). */
  removeAutomationLane(trackId: number, laneId: number): void {
    this.native.removeAutomationLane(trackId, laneId);
  }

  /** Stored automation lanes sorted by track and target identity. */
  automationLanes(): ProjectAutomationLane[] {
    const targetKinds = projectModule().automationTargetKindNames();
    return this.native
      .automationLanes()
      .map((lane) => projectAutomationLaneFromNative(lane, targetKinds));
  }

  /** Replace the project's key annotation stream (undoable). */
  annotateKeys(keys: ReadonlyArray<ProjectKeySegment>): void {
    this.native.annotateKeys(projectKeySegmentsToNative(keys));
  }

  /** Read stored key annotations in project order. */
  keyAnnotations(): ProjectKeySegment[] {
    return this.native.keyAnnotations().map((key) => ({
      startPpq: key.startPpq,
      endPpq: key.endPpq,
      ...(key.tonicPc === undefined ? {} : { tonicPc: key.tonicPc }),
      mode: projectKeyModeName(key.mode ?? 0),
    }));
  }

  /** Replace the project's chord-symbol annotation stream (undoable). */
  annotateChords(chords: ReadonlyArray<ProjectChordSymbol>): void {
    this.native.annotateChords(projectChordSymbolsToNative(chords));
  }

  /** Read stored chord annotations in project order. */
  chordAnnotations(): ProjectChordSymbol[] {
    return this.native.chordAnnotations().map((chord) => ({
      startPpq: chord.startPpq,
      endPpq: chord.endPpq,
      ...(chord.rootPc === undefined ? {} : { rootPc: chord.rootPc }),
      quality: projectChordQualityName(chord.quality ?? 0),
      ...(chord.extensions === undefined ? {} : { extensions: chord.extensions }),
      ...(chord.slashBassPc === undefined ? {} : { slashBassPc: chord.slashBassPc }),
      ...(chord.romanNumeral === undefined ? {} : { romanNumeral: chord.romanNumeral }),
      modulationBoundary: chord.modulationBoundary ?? false,
    }));
  }

  /** Replace the project's labeled section annotations (undoable). Sections may overlap. */
  annotateSections(sections: ReadonlyArray<ProjectSection>): void {
    if (!Array.isArray(sections)) {
      throw refuseType('sections must be an array');
    }
    requireListBudget(sections, 'sections');
    const detached = sections.map((section: unknown, index) => {
      const where = `sections[${index}]`;
      if (!isNonArrayObject(section)) {
        throw refuseType(`${where} must be a { startPpq, endPpq, label } object`);
      }
      assertDeclaredKeys(section, ['startPpq', 'endPpq', 'label'], where);
      const record = section as Record<string, unknown>;
      assertFiniteScalar(record.startPpq as number, `${where}.startPpq`);
      assertFiniteScalar(record.endPpq as number, `${where}.endPpq`);
      const label = requireProjectText(record.label, `${where}.label`);
      return {
        startPpq: record.startPpq as number,
        endPpq: record.endPpq as number,
        label,
      };
    });
    this.native.annotateSections(detached);
  }

  /** Read the stored labeled section annotations in project order. */
  sectionAnnotations(): ProjectSection[] {
    return this.native.sectionAnnotations();
  }

  /** Add or update an opaque assist sidecar via an undoable edit. */
  setAssistSidecar(sidecar: ProjectAssistSidecarInput): void {
    requestObject('Project.setAssistSidecar', sidecar, 'sidecar', true);
    const moduleId = validateAssistSidecarModuleId(sidecar.moduleId);
    this.native.setAssistSidecar(
      moduleId,
      validateAssistSidecarUint32(sidecar.schemaVersion ?? 0, 'schemaVersion'),
      validateAssistSidecarUint32(sidecar.targetTrackId ?? 0, 'targetTrackId'),
      validateAssistSidecarPpq(sidecar.regionStartPpq ?? 0, 'regionStartPpq'),
      validateAssistSidecarPpq(sidecar.regionEndPpq ?? 0, 'regionEndPpq'),
      validateAssistSidecarPayload(sidecar.payload ?? new Uint8Array()),
    );
  }

  /** Every stored assist sidecar, in stable project order. */
  assistSidecars(): ProjectAssistSidecar[] {
    const count = this.native.assistSidecarCount();
    return Array.from({ length: count }, (_, index) => this.native.getAssistSidecar(index));
  }

  /** Set the project's clip-overlap policy. */
  setOverlapPolicy(policy: ProjectOverlapPolicy): void {
    this.native.setOverlapPolicy(projectOverlapPolicyValue(policy));
  }

  /** The project's clip-overlap policy. */
  get overlapPolicy(): ProjectOverlapPolicy {
    return projectOverlapPolicyName(this.native.getOverlapPolicy());
  }

  /** The project sample rate in Hz. */
  get sampleRate(): number {
    return this.native.getSampleRate();
  }

  /** Count pre-roll frames at the initial tempo and meter using the project rate. */
  countInFrames(countInBars: number): number {
    return this.native.countInFrames(countInBars);
  }

  /** Replace the project's mixer scene, or clear it by omitting the scene. */
  setMixerScene(scene?: MixSceneDocumentInput): void {
    const document = scene === undefined ? null : sceneArgumentJson(scene);
    try {
      this.native.setMixerScene(document);
    } catch (error) {
      throw sceneArgumentRefusal(error);
    }
  }

  /** The typed mixer scene stored on the project, or `undefined` when none is set. */
  mixerScene(): MixSceneDocument | undefined {
    const document = this.native.mixerScene();
    return document === null ? undefined : (JSON.parse(document) as MixSceneDocument);
  }

  /** Unresolved SoundFont URIs, copied from the project reader. */
  unresolvedSoundFontUris(): string[] {
    return this.native.unresolvedSoundFontUris();
  }

  /**
   * Add or replace a marker. Omit `id` to allocate a new marker; an explicit `0`
   * is refused. Returns the stable marker id.
   */
  setMarker(input: ProjectMarkerInput): number {
    const { id, ppq, name, kind, keyFifths, keyMinor } = requestObject(
      'Project.setMarker',
      input,
      'input',
      true,
    );
    if (!isAbsent(name) && typeof name !== 'string') {
      throw refuseType('name must be a string');
    }
    if (name === '') {
      throw refuse('marker name must not be empty; omit it for an unnamed marker');
    }
    return this.native.setMarker({
      id: optionalId('id', id) ?? 0,
      ppq,
      ...(isAbsent(name) ? {} : { name }),
      kind: projectMarkerKindValue(kind),
      ...(isAbsent(keyFifths) ? {} : { keyFifths }),
      keyMinor: optionalBoolean(keyMinor, 'keyMinor', false),
    });
  }

  /** Every marker, in stored order. */
  markers(): ProjectMarker[] {
    return this.readAll(this.native.markerCount(), (index) => {
      const { name, ...marker } = this.native.markerByIndex(index);
      return {
        ...marker,
        ...(name === '' ? {} : { name }),
        kind: projectMarkerKindName(marker.kind),
      };
    });
  }

  /** Every track, in stored order. */
  tracks(): ProjectTrack[] {
    return this.readAll(this.native.trackCount(), (index) => {
      const track = this.native.trackByIndex(index);
      return { ...track, kind: projectTrackKindName(track.kind) };
    });
  }

  /** Every clip, in stored order. */
  clips(): ProjectClip[] {
    return this.readAll(this.native.clipCount(), (index) => {
      const { loopLengthPpq, ...clip } = this.native.clipByIndex(index);
      // A whole-clip loop, or no loop, reads back without a loop length.
      return {
        ...clip,
        ...(loopLengthPpq === 0 ? {} : { loopLengthPpq }),
        sourceKind: projectSourceKindName(clip.sourceKind),
        loopMode: projectLoopModeName(clip.loopMode),
        fadeInCurve: projectFadeCurveName(clip.fadeInCurve),
        fadeOutCurve: projectFadeCurveName(clip.fadeOutCurve),
      };
    });
  }

  /** Every audio and MIDI source, in stored order. */
  sources(): ProjectSource[] {
    return this.readAll(this.native.sourceCount(), (index) =>
      projectSourceFromNative(this.native.sourceByIndex(index)),
    );
  }

  /** The tempo map, in the shape {@link setTempoSegments} accepts. */
  tempoSegments(): ProjectTempoSegment[] {
    return this.native.tempoSegments();
  }

  /** The time-signature map, in the shape {@link setTimeSignatures} accepts. */
  timeSignatures(): ProjectTimeSignatureSegment[] {
    return this.native.timeSignatures();
  }

  /**
   * Convert a PPQ position in [0, 1e12] to seconds from PPQ zero.
   * @throws {TypeError} when `ppq` is not a number
   * @throws {RangeError} when `ppq` is not finite or outside [0, 1e12]
   */
  ppqToSec(ppq: number): number {
    return this.native.ppqToSec(ppq);
  }

  /**
   * Convert seconds from PPQ zero to PPQ in [0, 1e12].
   * @throws {TypeError} when `sec` is not a number
   * @throws {RangeError} when `sec` is outside the project's supported time range
   */
  secToPpq(sec: number): number {
    return this.native.secToPpq(sec);
  }

  /**
   * Read the effective tempo, meter, bar and beat at a PPQ position in [0, 1e12].
   *
   * @throws {TypeError} when `ppq` is not a number
   * @throws {RangeError} when `ppq` is not finite or outside [0, 1e12]
   * @throws {SonareError} when the native bar index cannot be represented exactly
   */
  positionAtPpq(ppq: number): ProjectPosition {
    return this.native.positionAtPpq(ppq);
  }

  /**
   * Read the PPQ start of a zero-based bar whose index is a safe integer.
   * @throws {TypeError} when `barIndex` is not a number or is fractional
   * @throws {RangeError} when `barIndex` is unsafe or does not name a supported bar
   */
  barStartPpq(barIndex: number): number {
    refuseUnsafeBarIndex(barIndex);
    return this.native.barStartPpq(barIndex);
  }

  /**
   * Read the end in PPQ of the last clip with a valid source and range on an audible track.
   * A track is audible when unmuted and, if any track is soloed, soloed itself.
   * Returns zero when no clip qualifies. Render tails are excluded.
   */
  endPpq(): number {
    return this.native.endPpq();
  }

  private readAll<T>(count: number, read: (index: number) => T): T[] {
    return Array.from({ length: count }, (_, index) => read(index));
  }

  /** Replace the project's tempo map with the given segments. */
  setTempoSegments(segments: ReadonlyArray<ProjectTempoSegment>): void {
    this.native.setTempoSegments(segments);
  }

  /** Replace the project's time-signature map with the given segments. */
  setTimeSignatures(segments: ReadonlyArray<ProjectTimeSignatureSegment>): void {
    this.native.setTimeSignatures(segments);
  }

  /**
   * Compile diagnostics produced by the most recent successful bounce on this
   * project (e.g. MIDI clips rendering silently without a bound instrument).
   *
   * `undefined` before any bounce succeeds. A clean bounce returns a result
   * with empty diagnostics; a compile failure leaves the last successful result.
   */
  lastBounceCompileResult(): ProjectCompileResult | undefined {
    const raw = this.native.lastBounceCompileResult();
    if (!raw.hasTimeline && raw.diagnostics.length === 0) {
      return undefined;
    }
    return projectCompileResultFromNative(raw);
  }

  /**
   * Release the underlying WASM object. Idempotent, as the Node facade is.
   * Called from a rehydrate cancel callback, the release happens when the
   * outermost {@link rehydrateVocalEdits} call returns.
   */
  destroy(): void {
    if (this.released) {
      return;
    }
    this.assertNotBusy();
    this.released = true;
    if (this.activeVocalRehydrateCalls !== 0) {
      this.deleteRequested = true;
      return;
    }
    this.nativeHandle.delete();
  }

  /** Releases the handle through {@link destroy}, so the instance works with `using`. */
  [Symbol.dispose](): void {
    this.destroy();
  }
}

/** The URI a SoundFont option bag selects, or null for the default SoundFont. */
function soundFontUri(
  entry:
    | 'Project.loadSoundFont'
    | 'Project.clearSoundFont'
    | 'Project.soundFontPresetCount'
    | 'Project.soundFontManifest',
  options?: ProjectSoundFontOptions,
): string | null {
  const { uri } = optionsObject(entry, options ?? undefined);
  return uri === undefined ? null : requireProjectText(uri, 'uri');
}
