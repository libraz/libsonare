# Congas, standard kit keys 62–64

Play the muted high drum, open high drum and low drum in order.
The old low drum made a pronounced downward sweep. The new setting
holds the membrane pitch steady. The open high drum keeps a small
pitch drop. The muted high drum uses a shorter contact pulse.

Use the [kit audition command](../../audition/README.md#checking-a-drum-kit-in-a-groove)
with these options. The report uses the current model as its baseline,
so the after column contains the previous settings.

```sh
--only mute-high-conga,open-high-conga,low-conga,conga-pair,conga-roll \
--variant previous=d062.percussion.contact_ms=14.0294,d062.percussion.noise_decay_ms=22.2714,d062.amp_env.attack_ms=0.552082,d062.percussion.noise_cutoff_hz=785.897,d062.percussion.noise_gain=1.26024,d063.percussion.mode_ratios0=2.24933,d063.percussion.pitch_drop=0.184921,d063.percussion.mode_decay_s=0.166094,d063.percussion.wire_buzz=2.91312,d063.gain=1.05211,d064.percussion.pitch_drop=4.21119,d064.amp_env.attack_ms=20.1842,d064.percussion.noise_cutoff_hz=400.224,d064.amp_env.sustain=0.238968,d064.percussion.noise_gain=2.62486,d064.gain=1.47554
```

| Take | Spectral distance, previous → current | Envelope MAE in dB, previous → current |
| --- | ---: | ---: |
| mute-high-conga | 0.455 → 0.438 | 1.75 → 1.55 |
| open-high-conga | 0.896 → 0.193 | 5.89 → 5.36 |
| low-conga | 0.873 → 0.236 | 5.93 → 5.76 |
| conga-pair | 0.630 → 0.207 | 3.49 → 3.45 |
| conga-roll | 0.852 → 0.272 | 5.07 → 4.86 |

Lower values indicate a closer match to t0. The roll was held out of
tuning. It plays two cycles of eight notes with different accents at
125 ms intervals. Listen for the open tones between muted strikes.

At velocity 100 in `conga-pair`, the strongest spectral peak from 25 to
80 ms moves from 516 to 379 Hz on the open high drum and from 401 to
221 Hz on the low drum. The reference peaks are 367 and 223 Hz.
These measurements use the channel mean and a Hann window with a
1 Hz FFT grid. In the isolated module profile the open high drum still
takes 6.98 ms to arrive against 2.49 ms in the reference. The muted
drum decays in 65.4 ms against 46.9 ms.
