# Bongos, standard kit keys 60 and 61

Compare the high and low strikes separately before listening to them
in alternation. The original high bongo had a sharp click with little
body. The revised membrane sustains its modes longer. The low bongo
starts with a smaller pitch drop and a quieter peak.

Use the [kit audition command](../../audition/README.md#checking-a-drum-kit-in-a-groove)
with the following take and variant options. The report treats the new
model as its baseline, so the after column describes the old settings.

```sh
--only high-bongo,low-bongo,bongo-pair,bongo-roll \
--variant previous=d060.percussion.mode_ratios0=0.770968,d060.percussion.mode_ratios1=5.25498,d060.percussion.mode_decay_s=0.00890456,d060.percussion.tone_gain=1.52618,d060.amp_env.decay_ms=47.0,d060.percussion.noise_cutoff_hz=740.0,d060.percussion.noise_decay_ms=3.29839,d060.amp_env.attack_ms=7.08724,d061.percussion.mode_ratios0=0.613928,d061.percussion.mode_ratios1=4.26889,d061.percussion.mode_ratios2=1.65349,d061.percussion.pitch_drop=2.63273,d061.percussion.tone_gain=2.23551,d061.amp_env.sustain=0.267705,d061.percussion.mode_decay_s=0.0541491,d061.gain=0.759613,d061.percussion.noise_cutoff_hz=28.2303
```

| Take | Spectral distance, previous → current | Envelope MAE in dB, previous → current |
| --- | ---: | ---: |
| high-bongo | 0.431 → 0.291 | 4.14 → 4.07 |
| low-bongo | 0.464 → 0.315 | 5.17 → 4.80 |
| bongo-pair | 0.430 → 0.313 | 4.08 → 3.86 |
| bongo-roll | 0.463 → 0.326 | 3.53 → 3.27 |

Lower values indicate a closer match to t0. The roll was held out of
tuning. It alternates high and low every 125 ms at varying velocities.

At velocity 100 the low bongo peak changes from −17.01 to −18.46 dBFS
against −18.44 dBFS in the reference. Its decay shortens from 77.3 to
75.8 ms against 77.3 ms. The high bongo decay increases from 44.4 to
46.4 ms against 44.4 ms. Listen for the remaining hard edge on the
high strike and the pitch of the low drum as it fades.
