# Wood blocks, standard kit keys 76 and 77

The high block lost too much energy just after the knock. Lengthening
the entire tail made the ringing more audible between notes. A slower
attack and a stronger, shorter resonance keep more of the energy near
the strike. The high block's plate decay setting drops from 917 to
300 ms. This is the resonator's T60, distinct from the measured decay
of the complete hit.

Use the [kit audition command](../../audition/README.md#checking-a-drum-kit-in-a-groove)
with these take and variant options. The `previous` variant restores
the first paired fit. The report uses the current model as its baseline,
so the older settings appear in the after column.

```sh
--only high-wood-block,low-wood-block,wood-block-pair,wood-block-roll \
--variant previous=d076.amp_env.attack_ms=0.503122,d076.amp_env.decay_ms=24.0,d076.amp_env.sustain=0.02,d076.percussion.noise_cutoff_hz=4000.0,d076.percussion.noise_decay_ms=29.7424,d076.percussion.plate_t60_s=0.917233,d076.percussion.plate_gain=0.04,d076.gain=0.48581,d077.amp_env.attack_ms=0.933539,d077.amp_env.sustain=0.08,d077.percussion.noise_gain=0.8,d077.percussion.plate_t60_s=0.375,d077.gain=0.53364
```

| Take | Spectral distance, previous → current | Envelope MAE in dB, previous → current |
| --- | ---: | ---: |
| high-wood-block | 0.300 → 0.268 | 6.38 → 3.03 |
| low-wood-block | 0.335 → 0.333 | 3.48 → 3.16 |
| wood-block-pair | 0.303 → 0.271 | 5.18 → 3.71 |
| wood-block-roll | 0.299 → 0.272 | 4.54 → 2.83 |

Lower values are closer to the t0 reference. The single-key takes use
50 ms notes. The pair uses 450 ms notes. Compare the shared velocities
100 and 120 and listen for a pitched tail before the next strike.
The roll was held out of tuning. It alternates 16 hits at 125 ms intervals
with varying accents to check how much resonance carries over.

In the isolated module profile at velocity 100, the strongest bands
stay at 800 and 630 Hz and the peaks stay at −18.86 and −19.25 dBFS.
The high block's measured decay moves from 20.0 to 24.4 ms against
19.5 ms in the reference. The low block stays at 27.4 ms against 26.4 ms.
