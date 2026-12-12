import { describe, expect, it } from 'vitest';
import type { AnalysisChord, Chord } from '../src/index.js';
import { chordSymbolFromAnalysis, keyModeFromAnalysis, Project } from '../src/index.js';

/** Analysis quality names in ordinal order (the C ABI's `SONARE_CHORD_*`). */
const QUALITIES = [
  'major',
  'minor',
  'diminished',
  'augmented',
  'dominant7',
  'major7',
  'minor7',
  'sus2',
  'sus4',
  'unknown',
  'add9',
  'minorAdd9',
  'dim7',
  'halfDim7',
  'major9',
  'dominant9',
  'sus2Add4',
  'major6',
  'minor6',
  'minorMajor7',
  'dominant7Sus4',
  'dominant11',
  'dominant13',
  'dominant7Flat9',
  'dominant7Sharp9',
] as const;

const NAMES = ['C', 'C#', 'D', 'D#', 'E', 'F', 'F#', 'G', 'G#', 'A', 'A#', 'B'];

const chord = (quality: string, root: unknown = 2, bass: unknown = root): Chord =>
  ({
    root,
    bass,
    rootName: NAMES[root as number] ?? '',
    bassName: NAMES[bass as number] ?? '',
    quality,
  }) as unknown as Chord;

const byOrdinal = (quality: number, root = 2, bass = root): AnalysisChord =>
  ({ root, bass, quality, start: 0, end: 1, confidence: 1, name: '' }) as unknown as AnalysisChord;

describe('chordSymbolFromAnalysis', () => {
  it.each([
    ['minor', 'minor', [] as number[]],
    ['dominant7', 'dominant', [7]],
    ['halfDim7', 'halfDiminished', [7]],
    ['sus4', 'suspended', [4]],
    ['dominant13', 'dominant', [7, 9, 13]],
  ])('maps %s to annotation quality %s', (name, quality, extensions) => {
    expect(chordSymbolFromAnalysis(chord(name))).toEqual({
      rootPc: 2,
      quality,
      extensions,
    });
  });

  it('keeps the root of an unknown chord', () => {
    expect(chordSymbolFromAnalysis(chord('unknown', 6))).toEqual({
      rootPc: 6,
      quality: 'unknown',
      extensions: [],
    });
  });

  it('reports a slash bass only when it differs from the root', () => {
    expect(chordSymbolFromAnalysis(chord('major', 0, 4)).slashBassPc).toBe(4);
    expect(chordSymbolFromAnalysis(chord('major', 0, 0))).not.toHaveProperty('slashBassPc');
  });

  it('accepts an AnalysisChord with ordinals and agrees with the string form', () => {
    QUALITIES.forEach((name, ordinal) => {
      expect(chordSymbolFromAnalysis(byOrdinal(ordinal, 9, 4))).toEqual(
        chordSymbolFromAnalysis(chord(name, 9, 4)),
      );
    });
  });

  it('produces annotations annotateChords accepts and a round trip leaves unchanged', () => {
    const project = new Project();
    try {
      project.annotateChords(
        QUALITIES.map((name, i) => ({
          startPpq: i,
          endPpq: i + 1,
          ...chordSymbolFromAnalysis(chord(name, 7, 11)),
        })),
      );
      const json = project.toJson();
      const restored = Project.fromJson(json);
      try {
        expect(restored.toJson()).toBe(json);
      } finally {
        restored.destroy();
      }
    } finally {
      project.destroy();
    }
  });

  it('refuses a non-object with a TypeError', () => {
    for (const bad of [null, undefined, 42, 'C', [1]]) {
      expect(() => chordSymbolFromAnalysis(bad as never)).toThrow(TypeError);
    }
  });

  it('refuses an unrecognised value with a RangeError naming the field', () => {
    expect(() => chordSymbolFromAnalysis(chord('lydian'))).toThrowError(
      new RangeError("chordSymbolFromAnalysis: chord.quality is not a chord quality: 'lydian'"),
    );
    expect(() => chordSymbolFromAnalysis(byOrdinal(25))).toThrow(/chord\.quality/);
    expect(() => chordSymbolFromAnalysis(byOrdinal(-1))).toThrow(/chord\.quality/);
    expect(() => chordSymbolFromAnalysis(chord('major', 13))).toThrow(/chord\.root/);
    expect(() => chordSymbolFromAnalysis(byOrdinal(1, 12))).toThrow(/chord\.root/);
    expect(() => chordSymbolFromAnalysis(chord('major', 0, -1))).toThrow(/chord\.bass/);
    for (const bad of [
      () => chordSymbolFromAnalysis(chord('lydian')),
      () => chordSymbolFromAnalysis(byOrdinal(1, 12)),
    ]) {
      expect(bad).toThrow(RangeError);
    }
  });

  it('takes a pitch class as an integer in [0, 11] or as its name', () => {
    expect(chordSymbolFromAnalysis(chord('major', 'D', 'F#'))).toEqual(
      chordSymbolFromAnalysis(chord('major', 2, 6)),
    );
    expect(() => chordSymbolFromAnalysis(chord('major', 'H'))).toThrowError(
      new RangeError("chordSymbolFromAnalysis: chord.root is not a pitch class name: 'H'"),
    );
    for (const bad of [null, true]) {
      expect(() => chordSymbolFromAnalysis(chord('major', bad))).toThrowError(
        new TypeError('chordSymbolFromAnalysis: chord.root must be a pitch class name or number'),
      );
    }
    for (const bad of [12, -1, 0.5, Number.NaN, Number.POSITIVE_INFINITY]) {
      expect(() => chordSymbolFromAnalysis(chord('major', bad))).toThrowError(
        new RangeError('chordSymbolFromAnalysis: chord.root must be an integer in [0, 11]'),
      );
    }
    expect(() => chordSymbolFromAnalysis(chord('major', 0, false))).toThrowError(
      new TypeError('chordSymbolFromAnalysis: chord.bass must be a pitch class name or number'),
    );
  });

  it('refuses an omitted field instead of defaulting it', () => {
    expect(() => chordSymbolFromAnalysis({ root: 'C', bass: 'C' } as never)).toThrow(TypeError);
    expect(() => chordSymbolFromAnalysis({ quality: 'major', bass: 'C' } as never)).toThrow(
      TypeError,
    );
  });
});

describe('keyModeFromAnalysis', () => {
  it.each([
    ['major', 'major'],
    ['minor', 'minor'],
    ['dorian', 'dorian'],
    ['phrygian', 'phrygian'],
    ['lydian', 'lydian'],
    ['mixolydian', 'mixolydian'],
    ['locrian', 'locrian'],
  ])('maps %s to annotation mode %s', (name, mode) => {
    expect(keyModeFromAnalysis(name)).toBe(mode);
  });

  it('feeds annotateKeys', () => {
    const project = new Project();
    try {
      project.annotateKeys([
        { startPpq: 0, endPpq: 4, tonicPc: 9, mode: keyModeFromAnalysis('minor') },
      ]);
    } finally {
      project.destroy();
    }
  });

  it('refuses a non-string with a TypeError and an unknown name with a RangeError', () => {
    for (const bad of [null, undefined, 1, {}]) {
      expect(() => keyModeFromAnalysis(bad as never)).toThrow(TypeError);
    }
    expect(() => keyModeFromAnalysis('unknown')).toThrow(RangeError);
    expect(() => keyModeFromAnalysis('Major')).toThrow(
      new RangeError(
        'keyModeFromAnalysis: mode must be one of major, minor, dorian, phrygian, lydian, mixolydian, locrian',
      ),
    );
  });
});
