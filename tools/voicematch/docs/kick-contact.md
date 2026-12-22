# Standard kick contact and head decay

For key 36, listen for two events. The beater makes a brief click and the
head carries the low note. The old patch asked a 900 Hz noise band to do
both jobs. Moving the noise up and shortening its decay to 6 ms made the
attack distinct, but left too few measurable octave bands in the body.
The middle-velocity kit check for median absolute band decay error rose
from 5.94 to 12.34 dB/s, above its 7.377 dB/s limit.

The revised patch uses the existing 0.16 ms direct contact pulse at a
strength of 0.52. Residual noise at 2400 Hz still decays with the original
54 ms time constant. Extending the membrane decay setting from 0.31 to
0.37 seconds brings up the low end after the click. These settings apply
after the alternate kicks have copied their base patch.

## Reproduce the comparison

Use the [kit audition command](../../audition/README.md#checking-a-drum-kit-in-a-groove)
with the following variant in place of `shorter` to hear key 36 version 19
alongside version 20. The baseline in that command is the current model.

```sh
--variant previous=d036.percussion.contact=0,d036.percussion.contact_ms=0.3,d036.percussion.noise_cutoff_hz=900,d036.percussion.noise_gain=0.23,d036.percussion.mode_decay_s=0.31
```

| Module hit at velocity 100 | Reference | v19 | v20 |
| --- | ---: | ---: | ---: |
| Peak (dBFS) | −9.08 | −9.08 | −9.08 |
| Decay (ms) | 76.8 | 75.3 | 76.8 |
| Onset-weighted tilt, first 15 ms (dB) | 0.64 | −36.38 | −3.77 |
| Change in tilt from strike to body (dB) | −22.46 | 5.28 | 6.21 |

The last two rows use different windows. The first weights the instant
of contact most heavily. The second tapers the edges of both windows.
The click is closer, but the rest of the attack still needs to darken
sooner. Keep both readings when fitting the next version.

| Take | Spectral distance v19 → v20 | Envelope MAE in dB v19 → v20 |
| --- | ---: | ---: |
| kick | 0.211 → 0.201 | 4.16 → 4.36 |
| kick-ring | 0.215 → 0.210 | 5.21 → 3.93 |
| backbeat | 0.267 → 0.246 | 5.31 → 5.22 |
| groove | 0.262 → 0.265 | 5.33 → 5.06 |

Lower values are closer to the reference. The 50 ms gate in `kick`
can shorten the reference while the model plays through. Use the first
three hits of `kick-ring` for a matched-velocity check of natural decay.
The fourth hit checks headroom at velocity 127.
