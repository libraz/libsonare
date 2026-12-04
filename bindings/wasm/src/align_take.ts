import { withEntry } from './internal/entry.js';
import { sampleNeed, withHeapNeed } from './internal/memory_budget.js';
import { isAbsent } from './internal/value_guards.js';
import { projectModule } from './project_internal.js';
import type { AlignTakeToReferenceRequest, AlignTakeToReferenceResult } from './project_types.js';
import { assertAudioInput, assertSampleRate, requestObject } from './validation.js';

/**
 * Aligns one take to a reference timeline and returns the warp anchors that place
 * the take under it.
 *
 * A chromagram is measured for each signal and the two are aligned, then the
 * alignment is reduced to anchors {@link Project.setWarpMap} accepts: at least
 * two finite, strictly increasing pairs. The reduction is needed rather than
 * decorative — an alignment path advances one axis at a time, so the raw
 * correspondence repeats a coordinate wherever one signal carries more frames
 * than the other, and those pairs are refused as a warp map.
 *
 * **The anchors are oriented for the take's own clip.** `warpSample` is a
 * position on the REFERENCE timeline and `sourceSample` the corresponding
 * position in the TAKE, which is the direction a clip whose source is that take
 * needs. This is why the entry point exists rather than the core alignment
 * primitive being exposed directly: that one names its arguments the other way
 * round, so passing the reference as its reference yields the inverse map and
 * nothing reports it.
 *
 * The reference is read at `sampleRate` and the take at `takeSampleRate`
 * (default: `sampleRate`). When they differ the take is resampled to the
 * reference rate before measuring, so both are on one chroma grid.
 *
 * **Units.** Both anchor axes are in samples at the REFERENCE rate, and
 * `hopLength` and the alignment's frame counts are at that rate too. A project
 * consumes warp anchors in samples at the project rate: multiply both
 * `warpSample` and `sourceSample` by `projectRate / referenceRate` before
 * {@link Project.setWarpMap}.
 *
 * {@link AlignTakeToReferenceResult.alignment} is descriptive only — it says how
 * far the path strayed from a constant rate, so a caller can tell a take the
 * reference genuinely fits from one it does not, and supplies its own threshold.
 *
 * @param request - The two signals, their sample rates, and the chroma
 *   resolution
 * @returns The anchors and how well the alignment was conditioned
 * @throws {RangeError} on an empty buffer, a non-finite sample, or a `sampleRate`
 *   or `takeSampleRate` outside `[8000, 384000]`
 * @throws {RangeError} on a non-positive `hopLength` or
 *   `binsPerOctave`, on a `binsPerOctave` that is not a multiple of 12, on a
 *   signal too short to measure two chroma frames, or when the two signals produce
 *   no pair of distinct anchors — which is what an unalignable pair looks like,
 *   and is reported rather than answered with a map you cannot use
 *
 * @example
 * ```ts
 * declare const guide: Float32Array; // decoded reference audio at sampleRate
 * declare const take: Float32Array; // decoded take audio at sampleRate
 * declare const sampleRate: number;
 * const { anchors } = alignTakeToReference({ reference: guide, take, sampleRate });
 * const project = new Project();
 * project.setSampleRate(sampleRate);
 * const trackId = project.addTrack({ kind: 'audio' });
 * const clipId = project.addClip({ trackId, startPpq: 0, lengthPpq: 64, channels: [take], sampleRate }); // 16 bars at 4/4, in quarter notes (PPQ)
 * project.setWarpMap({ id: 1, anchors });
 * project.setClipWarpRef(clipId, 1);
 * project.setClipWarpMode(clipId, 'timeStretch');
 * ```
 */
export function alignTakeToReference(
  request: AlignTakeToReferenceRequest,
): AlignTakeToReferenceResult {
  return withEntry('alignTakeToReference', () => {
    requestObject('alignTakeToReference', request, 'request', true);
    const takeSampleRate = request.takeSampleRate ?? request.sampleRate;
    assertAudioInput(request.reference, request.sampleRate, {}, 'reference');
    // The take's rate is refused under the key it came from.
    assertSampleRate(
      takeSampleRate,
      isAbsent(request.takeSampleRate) ? 'sampleRate' : 'takeSampleRate',
    );
    assertAudioInput(request.take, takeSampleRate, {}, 'take');
    return withHeapNeed(
      sampleNeed(
        'reference',
        request.reference.length,
        request.sampleRate,
        (n) => 4 * (n + request.take.length),
      ),
      () =>
        projectModule().alignTakeToReference(
          request.reference,
          request.take,
          request.sampleRate,
          takeSampleRate,
          request,
        ),
    );
  });
}
