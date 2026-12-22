# Timbales, standard kit keys 65 and 66

In `timbale-pair`, listen for the high drum's pitch just after the
stick lands. Ten head modes and four shell resonances carry that
sound. The shell stays at 656, 452, 978 and 1516 Hz as the head's
pitch falls. The low drum uses eight head modes and four shell
resonances. Compare its initial impact with the 130 Hz tone that
remains after it.

The default model uses the `body` settings. Both keys damp on
note-off and decay to silence if the key stays down. Very short
MIDI notes can cut the attack short. The other one-shot pieces
keep ringing through note-off.

In `timbale-length`, each drum plays 50, 150 and 450 ms notes at
velocity 100, spaced 800 ms apart. Listen for the difference between
the fourth and sixth strikes. The first three strikes use the same
high drum in `touch` and the default model. The last three use
different low-drum settings.

Use the [kit audition command](../../audition/README.md#checking-a-drum-kit-in-a-groove)
with these options. `previous` restores the preceding one-shot
settings, `dry` shortens the one-shot tails and `touch` introduces
note-off damping with less low-drum resonance.

```sh
--only high-timbale,low-timbale,timbale-pair,timbale-roll,timbale-length \
--variant previous=d065.one_shot=1.0,d065.amp_env.sustain=0.075867,d065.amp_env.decay_ms=54.323,d065.amp_env.hold_ms=28.597,d065.amp_env.release_ms=40.0,d065.percussion.plate_gain=0.065744,d065.percussion.mode_decay_s=0.9071,d066.one_shot=1.0,d066.amp_env.sustain=0.026,d066.amp_env.decay_ms=65.0,d066.amp_env.hold_ms=27.0,d066.amp_env.release_ms=40.0,d066.percussion.plate_gain=0.087625,d066.percussion.mode_decay_s=0.47516,d066.percussion.mode_decay_exp=0.83363,d066.percussion.noise_decay_ms=35.138,d066.percussion.mode_ratios4=4.27,d066.percussion.mode_ratios6=6.2307,d066.percussion.mode_ratios7=5.2,d066.percussion.strike_r=0.40098,d066.percussion.strike_theta=0.64445,d066.percussion.noise_gain=1.0753,d066.percussion.shell_mix=0.85,d066.percussion.mode_ratios3=2.58 \
--variant dry=d065.one_shot=1.0,d065.amp_env.sustain=0.012,d065.amp_env.decay_ms=46,d065.amp_env.hold_ms=28.597,d065.amp_env.release_ms=40.0,d065.percussion.plate_gain=0.065744,d065.percussion.mode_decay_s=0.76,d066.one_shot=1.0,d066.amp_env.sustain=0.012,d066.amp_env.decay_ms=65,d066.amp_env.hold_ms=27.0,d066.amp_env.release_ms=40.0,d066.percussion.plate_gain=0.087625,d066.percussion.mode_decay_s=0.47516,d066.percussion.mode_decay_exp=0.83363,d066.percussion.noise_decay_ms=35.138,d066.percussion.mode_ratios4=4.27,d066.percussion.mode_ratios6=6.2307,d066.percussion.mode_ratios7=5.2,d066.percussion.strike_r=0.40098,d066.percussion.strike_theta=0.64445,d066.percussion.noise_gain=1.0753,d066.percussion.shell_mix=0.85,d066.percussion.mode_ratios3=2.58 \
--variant touch=d065.one_shot=0,d065.amp_env.sustain=0,d065.amp_env.decay_ms=520,d065.amp_env.hold_ms=6,d065.amp_env.release_ms=68,d065.percussion.plate_gain=0.009,d065.percussion.mode_decay_s=0.79,d066.one_shot=0,d066.amp_env.sustain=0,d066.amp_env.decay_ms=840,d066.amp_env.hold_ms=6,d066.amp_env.release_ms=72,d066.percussion.plate_gain=0.005,d066.percussion.mode_decay_s=0.53,d066.percussion.mode_decay_exp=0.83363,d066.percussion.noise_decay_ms=35.138,d066.percussion.mode_ratios4=4.27,d066.percussion.mode_ratios6=6.2307,d066.percussion.mode_ratios7=5.2,d066.percussion.strike_r=0.40098,d066.percussion.strike_theta=0.64445,d066.percussion.noise_gain=1.0753,d066.percussion.shell_mix=0.85,d066.percussion.mode_ratios3=2.58
```

## Comparison with the preceding model

The reference is the local module render of the same takes. Lower
errors indicate a closer match. The comparison tool uses the default
as its baseline, so the `previous` variant's after column supplies the
first value in each pair.

| Take | Spectral distance, previous → body | Envelope MAE in dB, previous → body |
| --- | ---: | ---: |
| high-timbale | 0.198 → 0.171 | 5.33 → 4.52 |
| low-timbale | 0.165 → 0.163 | 4.12 → 5.77 |
| timbale-pair | 0.301 → 0.242 | 13.37 → 5.19 |
| timbale-length | 0.216 → 0.211 | 11.31 → 3.03 |
| timbale-roll | 0.177 → 0.175 | 3.22 → 4.19 |

The held pair and length comparison improve. The isolated low
drum and roll have larger envelope errors. The `drums_module_hit`
gate exceeds its band tilt and tilt rise bounds, and
`drums_module_mid` exceeds its band decay bounds. The same
build passes both with `previous`.

## Low drum resonance

The current model changes the strike position and lets upper
membrane modes ring longer. Compare the tone above the 130 Hz
fundamental as the stick sound fades.

| Low drum, 420–600 Hz | t0 | touch | body |
| --- | ---: | ---: | ---: |
| Stroke 4, 50–100 ms | −25 | −30 | −25 |
| Stroke 5, 105–160 ms | −22 | −32 | −23 |
| Stroke 6, 160–230 ms | −24 | −45 | −25 |

These are dB relative to the same strike's 65–6000 Hz power at
5–40 ms. Average the channels to mono, use a Hann window for each
interval, sum squared FFT magnitudes in the band and divide by the
window length in samples. Use a one-second FFT for each window.

The sixth stroke rings too long at 350–410 ms. Its full-band RMS
is −19.3 dB relative to 10–40 ms, compared with −29.0 dB for t0.
