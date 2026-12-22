# Snare contact and wire decay

[Bilbao's snare simulation](https://www.research.ed.ac.uk/en/publications/time-domain-simulation-and-sound-synthesis-for-the-snare-drum/)
treats the heads, wires, cavity and surrounding air as interacting parts.
We used that separation to test the existing reduced model. Key 38 has
two modes for the coupled heads. Their summed motion opens a gate that
drives filtered noise with its own release. The direct stick pulse bypasses
the amplitude envelope. This approximation does not solve the motion of
individual wires.

## What changed in generation 253

Reducing only the stick pulse left the low resonance prominent between
hits. Moving the lower mode from 160 to 176 Hz keeps the upper mode at
250 Hz and brings the lower one near a measured 175.89 Hz partial.
The 160 Hz base remains the reference for all the ratios. A shorter
membrane decay and smaller pitch excursion leave room for the wires.
Their high-pass cutoff moved to 1850 Hz and their release to 115 ms.

Compare the standard kit with generation 252 using the
[kit audition procedure](../../audition/README.md#checking-a-drum-kit-in-a-groove).
The old patch is available as a tuning override on generation 253.

```sh
--variant previous=d038.percussion.contact=6.49836,d038.percussion.mode_ratios1=1,d038.percussion.mode_decay_s=0.7,d038.percussion.pitch_drop=0.25,d038.percussion.wire_cutoff_hz=1288.87,d038.percussion.wire_decay_ms=107.948
```

| Probe | Generation 252 | Generation 253 |
| --- | ---: | ---: |
| Peak at velocity 127, recorded kit grid (dBFS) | +0.67 | −0.74 |
| Crest at velocity 100, module hit grid (dB) | 24.28 | 23.28 |
| Spectral distance, snare-flam | 0.509 | 0.459 |
| Spectral distance, snare | 0.476 | 0.445 |
| Spectral distance, snare-ring | 0.420 | 0.442 |
| Spectral distance, break | 0.276 | 0.268 |
| Spectral distance, groove | 0.265 | 0.262 |

Lower spectral distance is closer. The longer gate exposes a residual
that the short-note takes hide. The module reference damps early on
note-off and the model plays a one-shot. The longer take also ends at
velocity 127 instead of 120. Compare the first three hits to isolate gate
length. At velocity 100 the module peak is −4.04 dBFS. Leaving room for
the strongest strike moved the model from −3.66 to −5.05 dBFS.

The tail level and its spectral shape tell different stories. At velocity
100, compare the RMS from 80 to 160 ms against the first 40 ms, starting
at the first sample above 2% of the hit peak. The long-gate reference
reads −10.35 dB. The model moves from −9.04 to −9.82 dB. The same
reference with a 50 ms gate reads −27.88 dB. Fitting the release to
that short take alone would cut off the natural ring.

## Acoustic snare version 26

The module hit has a partial at 186 Hz alongside the 176 Hz head mode.
Moving one shell resonance from 205 to 186 Hz adds weight to the first
stroke. Increasing its coupling also made quiet hits ring too long.
Keeping the coupling unchanged and shortening the head decay setting
from 0.62 to 0.50 seconds left more room for the wires between strokes.
The wire release increased from 115 to 145 ms and the noise filter moved
from 761 to 530 Hz.

Use the [kit audition command](../../audition/README.md#checking-a-drum-kit-in-a-groove)
with this variant in place of `shorter` to compare standard kit versions
25 and 26 of key 38 with the same kick.

```sh
--variant previous=d038.percussion.shell_freq_hz1=205,d038.percussion.mode_decay_s=0.62,d038.percussion.wire_decay_ms=115,d038.percussion.noise_cutoff_hz=761.232
```

| Take | Spectral distance v25 → v26 | Envelope MAE in dB v25 → v26 |
| --- | ---: | ---: |
| snare | 0.445 → 0.334 | 10.73 → 10.63 |
| snare-ring | 0.442 → 0.407 | 3.87 → 3.88 |
| snare-flam | 0.459 → 0.344 | 6.58 → 6.18 |
| backbeat | 0.246 → 0.234 | 5.22 → 5.10 |

Lower values are closer to the reference. At velocity 100 the long-gate
tail level measured as above moved from −9.82 to −10.40 dB against
−10.35 dB. The whole envelope still differs, especially on short notes.
The single-hit centroid also moved slightly farther from the reference
(3912 to 3960 Hz against 3836 Hz).

### Power kit headroom

The Power kit (program 16) applies its own gain after selecting the
standard drum. Its 1.2 multiplier drove the acoustic snare above full
scale at velocity 127 even before the shell change. Only key 38 now
uses 1.05. The standard-kit override above leaves this separate kit
multiplier in place.

Check the dry stereo peak before audition normalization. Across 22.05,
32, 44.1, 48 and 96 kHz, the highest sample peak in the Power kit
`snare-ring` take moved from +0.91 to −0.25 dBFS. This measures a
single drum, not the peak of a whole performance.
