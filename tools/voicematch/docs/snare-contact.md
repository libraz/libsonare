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
