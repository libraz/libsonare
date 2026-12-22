# Side stick and hand clap, standard kit keys 37 and 39

The side stick had a dull click under the closed hat. Version 18 raises
the noise cutoff from 496 to 620 Hz and reduces the buzz. The hand clap
had a single sharp onset and a wash of noise behind it. Version 19 adds
three bursts at 12 ms intervals over the continuous noise. Each burst
decays in 5 ms. Listen for the separate contacts at the front of the clap.

Side stick version 19 lets the wooden mode ring a little longer and
shortens the noise decay. Hand clap version 20 softens the initial
attack and keeps the burst spacing. Shortening the whole clap helped
the 50 ms gate but cut too much of the held sound.

Use the [kit audition command](../../audition/README.md#checking-a-drum-kit-in-a-groove)
with these options. `previous` restores versions 18 and 19 respectively.
`original` restores versions 17 and 18. Listen at a shared gain within
each take. The report uses the current model as its baseline, so the
older settings appear in the after column.

```sh
--only side-stick,hand-clap,side-stick-ring,hand-clap-ring,side-stick-groove,hand-clap-groove \
--variant previous=d037.amp_env.attack_ms=4.4977,d037.percussion.noise_cutoff_hz=620.0,d037.percussion.noise_decay_ms=19.5,d037.percussion.mode_decay_s=0.00586481,d037.gain=4.71042,d039.amp_env.attack_ms=1.00015,d039.gain=1.50747 \
--variant original=d037.amp_env.attack_ms=4.4977,d037.percussion.mode_decay_s=0.00586481,d039.amp_env.attack_ms=1.00015,d037.gain=3.92247,d037.percussion.noise_cutoff_hz=495.595,d037.percussion.noise_decay_ms=19.5866,d037.percussion.velocity_exponent=1.1,d037.percussion.wire_buzz=1.40983,d039.amp_env.decay_ms=137.029,d039.amp_env.sustain=0.119835,d039.gain=6.32047,d039.percussion.noise_air_hz=1551.8,d039.percussion.noise_burst_count=0.0,d039.percussion.noise_burst_decay_ms=6.0,d039.percussion.noise_burst_interval_ms=10.0,d039.percussion.noise_cutoff_hz=4548.77,d039.percussion.noise_q=0.694219,d039.percussion.velocity_exponent=1.1,d039.resonance_q=18.7809
```

| Take | Spectral distance, previous → current | Envelope MAE in dB, previous → current |
| --- | ---: | ---: |
| side-stick | 0.352 → 0.348 | 3.11 → 2.97 |
| side-stick-ring | 0.360 → 0.348 | 3.60 → 3.41 |
| side-stick-groove | 0.253 → 0.253 | 2.87 → 2.83 |
| hand-clap | 0.224 → 0.227 | 5.68 → 5.45 |
| hand-clap-ring | 0.246 → 0.247 | 2.49 → 2.46 |
| hand-clap-groove | 0.218 → 0.216 | 4.24 → 4.14 |

Lower values are closer to the t0 reference. Both isolated clap takes
lose a little spectral agreement. At velocity 100 the measured side
stick decay is now 35 ms against a 26 ms reference.

Compare the first three strikes at each gate. For the velocity 100 clap,
measure the RMS level at 90–150 ms relative to the first 15 ms, starting
at the first sample above 2% of the strike peak. The reference changes
from −29.7 dB to −12.0 dB when the gate increases from 50 to 700 ms.
The model plays a one-shot and measures −16.6 dB at both gates.

The whole-bar median can miss a change on two beats. At 48 kHz,
average the six frame distances from `phrase_distance.py` starting at
0.90, 0.92, 0.94, 2.10, 2.12 and 2.14 seconds. Each frame spans 4096
samples. The side stick moves from 0.292 to 0.289 with the closed hat
sounding on both beats. The clap stays near 0.169.
