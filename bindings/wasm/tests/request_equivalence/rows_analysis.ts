/** Request-object equivalence rows for whole-track analysis and transcription. */

import * as sonare from '../../src/index';
import { ALT_SR, EMPTY, IR, PROGRESS, type Row, SIG, SR, TWO_NOTES } from './harness';

export const ROWS: Row[] = [
  {
    name: 'detectBpm',
    fn: sonare.detectBpm,
    form: 'sampleOptions',
    params: 'samples sampleRate ...options?',
    values: {
      samples: SIG,
      sampleRate: ALT_SR,
    },
    invalid: { samples: EMPTY },
  },
  {
    name: 'detectKey',
    fn: sonare.detectKey,
    form: 'sampleOptions',
    params: 'samples sampleRate ...options?',
    values: { samples: SIG, sampleRate: ALT_SR, options: { hopLength: 256, useHpss: true } },
    invalid: { hopLength: -1 },
  },
  {
    name: 'detectKeyCandidates',
    fn: sonare.detectKeyCandidates,
    form: 'sampleOptions',
    params: 'samples sampleRate ...options?',
    values: { samples: SIG, sampleRate: ALT_SR, options: { hopLength: 256, useHpss: true } },
    invalid: { hopLength: -1 },
  },
  {
    name: 'detectOnsets',
    fn: sonare.detectOnsets,
    form: 'sampleOptions',
    params: 'samples sampleRate ...options?',
    values: { samples: SIG, sampleRate: ALT_SR, options: { hopLength: 256, backtrack: true } },
    invalid: { hopLength: -1 },
  },
  {
    name: 'detectBeats',
    fn: sonare.detectBeats,
    form: 'sampleOptions',
    params: 'samples sampleRate ...options?',
    values: {
      samples: SIG,
      sampleRate: ALT_SR,
    },
    invalid: { samples: EMPTY },
  },
  {
    name: 'detectDownbeats',
    fn: sonare.detectDownbeats,
    form: 'sampleOptions',
    params: 'samples sampleRate ...options?',
    values: {
      samples: SIG,
      sampleRate: ALT_SR,
    },
    invalid: { samples: EMPTY },
  },
  {
    name: 'detectChords',
    fn: sonare.detectChords,
    form: 'sampleOptions',
    params: 'samples sampleRate ...options?',
    values: { samples: SIG, sampleRate: ALT_SR, options: { hopLength: 256 } },
    invalid: { hopLength: -1 },
  },
  {
    name: 'chordFunctionalAnalysis',
    fn: sonare.chordFunctionalAnalysis,
    form: 'sampleOptions',
    params: 'samples sampleRate keyRoot keyMode? ...options?',
    values: {
      samples: SIG,
      // G, where the detected chord's numeral differs between major and minor.
      keyRoot: 7,
      keyMode: 'minor',
      sampleRate: ALT_SR,
      // At the measured tuning the signal reads as one chord, which leaves minDurationSec nothing
      // to merge; at A440 it reads as two.
      options: { minDurationSec: 0.6, tuningCents: 0 },
    },
    invalid: { keyRoot: 12 },
    oneOf: [
      {
        fields: ['keyRoot'],
        error: 'TypeError: chordFunctionalAnalysis: keyRoot must be an integer',
      },
    ],
  },
  {
    name: 'analyze',
    fn: sonare.analyze,
    form: 'sampleOptions',
    params: 'samples sampleRate ...options?',
    values: {
      samples: SIG,
      sampleRate: ALT_SR,
      options: { hopLength: 256, bpmMin: 170, onProgress: PROGRESS },
    },
    invalid: { hopLength: -1 },
  },
  {
    name: 'analyzeImpulseResponse',
    fn: sonare.analyzeImpulseResponse,
    form: 'sampleOptions',
    params: 'samples sampleRate nOctaveBands? minDecayDb?',
    values: { samples: IR, sampleRate: ALT_SR, nOctaveBands: 3, minDecayDb: 15 },
    invalid: { minDecayDb: Number.NaN },
  },
  {
    name: 'detectAcoustic',
    fn: sonare.detectAcoustic,
    form: 'sampleOptions',
    params: 'samples sampleRate ...options?',
    values: { samples: IR, sampleRate: ALT_SR, options: { nOctaveBands: 3 } },
    invalid: { nOctaveBands: -1 },
  },
  {
    name: 'estimateRoom',
    fn: sonare.estimateRoom,
    form: 'sampleOptions',
    params: 'samples sampleRate ...options?',
    values: { samples: IR, sampleRate: ALT_SR, options: { referenceAbsorption: 0.5 } },
    invalid: { referenceAbsorption: Number.NaN },
  },
  {
    name: 'roomGeometryFromEstimate',
    fn: sonare.roomGeometryFromEstimate,
    form: 'requestOnly',
    params: 'estimate ...options?',
    values: {
      estimate: {
        lengthM: 6,
        widthM: 4.5,
        heightM: 3,
        bandAbsorption: new Float32Array([0.1, 0.12, 0.15, 0.2, 0.25, 0.3]),
      },
      options: { source: { x: 1, y: 1, z: 1.2 }, listener: { x: 3, y: 2, z: 1.7 } },
    },
    invalid: { estimate: 'room' },
  },
  {
    name: 'roomMorph',
    fn: sonare.roomMorph,
    params: 'samples sampleRate ...options?',
    values: {
      samples: SIG,
      sampleRate: SR,
      options: { wet: 0.3 },
    },
    invalid: { wet: Number.NaN },
  },
  {
    name: 'analyzeBpm',
    fn: sonare.analyzeBpm,
    form: 'sampleOptions',
    params: 'samples sampleRate ...options?',
    values: { samples: SIG, sampleRate: ALT_SR, options: { hopLength: 256, maxCandidates: 1 } },
    invalid: { hopLength: -1 },
  },
  {
    name: 'analyzeRhythm',
    fn: sonare.analyzeRhythm,
    form: 'sampleOptions',
    params: 'samples sampleRate ...options?',
    values: { samples: SIG, sampleRate: ALT_SR, options: { hopLength: 256 } },
    invalid: { hopLength: -1 },
  },
  {
    name: 'analyzeDynamics',
    fn: sonare.analyzeDynamics,
    form: 'sampleOptions',
    params: 'samples sampleRate ...options?',
    values: { samples: SIG, sampleRate: ALT_SR, options: { hopLength: 256, windowSec: 0.2 } },
    invalid: { windowSec: Number.NaN },
  },
  {
    name: 'analyzeTimbre',
    fn: sonare.analyzeTimbre,
    form: 'sampleOptions',
    params: 'samples sampleRate ...options?',
    values: { samples: SIG, sampleRate: ALT_SR, options: { hopLength: 256, nMfcc: 20 } },
    invalid: { nMfcc: -1 },
  },
  {
    name: 'transcribe',
    fn: sonare.transcribe,
    form: 'sampleOptions',
    params: 'samples sampleRate tempoBpm? minNoteMs? ...options?',
    values: {
      samples: TWO_NOTES,
      sampleRate: ALT_SR,
      tempoBpm: 90,
      minNoteMs: 250,
    },
    invalid: { tempoBpm: -1 },
  },
];
