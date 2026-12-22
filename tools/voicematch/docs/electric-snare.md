# Electric snare, standard kit key 40

The old voicing matched the module's spectral centroid within 10 Hz
but sounded more like a clap. Its strongest body mode was at 219 Hz.
The adjacent band around 180 Hz was 28.5 dB below the strongest band
in the model and only 1.8 dB below it in the module.

Version 22 keeps the 219 Hz mode and retunes one of the two upper modes
to 180 Hz. The remaining upper mode sits near 434 Hz. A shorter attack
and a noise band centered near 4.5 kHz bring out the crack under a closed
hat. Raising the noise low-pass cutoff also lets more wire noise through,
so the wire and noise gains came down together.

Use the [kit audition command](../../audition/README.md#checking-a-drum-kit-in-a-groove)
with the following options in place of its take and variant options. Keep
the gain shared across sources. The previous variant restores key 40
version 21 on a version 22 bank.

```sh
--only electric-snare,electric-snare-ring,electric-groove,groove \
--variant previous=d040.percussion.mode_ratios1=1.90919,d040.percussion.mode_alpha1=3.8317,d040.amp_env.attack_ms=5.84517,d040.percussion.noise_air_hz=859.303,d040.percussion.noise_cutoff_hz=13687.9,d040.percussion.noise_gain=3.92101,d040.percussion.wire_buzz=0.652476,d040.resonance_q=2.52748,d040.percussion.noise_decay_ms=88.3376,d040.percussion.contact=0.376666,d040.percussion.mode_decay_s=0.330746,d040.gain=7.07757
```

| Take | Spectral distance v21 → v22 | Envelope MAE in dB v21 → v22 |
| --- | ---: | ---: |
| electric-snare | 0.620 → 0.269 | 6.01 → 6.00 |
| electric-snare-ring | 0.546 → 0.329 | 4.60 → 4.88 |
| electric-groove | 0.265 → 0.240 | 3.25 → 3.49 |

Lower values are closer. Compare the first three hits when checking
gate length. The short take ends at velocity 120 and the long one at
127. The last two rows show the remaining envelope error. The isolated
hit also lost some brightness in the first 15 ms. Check that window
alongside the whole phrase in the next fit.
