# Tom contact and decay

Physical tom models commonly feed strike force into a few filtered noise
bands with independent decays alongside a modal body, keep the mallet and
noise excitation apart from the resonators, or solve the membrane on a grid
while treating the shell modally. That separation suggests a useful
experiment before changing the solver. Fit the stick transient while
holding the membrane, shell and pitch trajectory fixed.

In libsonare the contact pulse bypasses the amplitude envelope. On key 50
we lengthened the pulse from 0.230 to 0.280 ms and increased its amplitude
while shortening the body attack from 17.67 to 12 ms. The filtered noise
still decays over 30 ms. Adjust gain last, since the contact can set the
peak. At the module's assumed velocity of 100, the measured attack moved
from 11.47 ms to the 1 ms measurement floor, where the reference also
lands. The crest factor rose from 15.17 to 18.34 dB against 17.88 dB.
The decay moved from 251 to 262 ms against 281 ms.

Tension modulation, where a harder strike raises the membrane tension
and so the pitch, suggests testing pitch against strike strength. The six recorded velocity
layers give no consistent monotonic pitch drop across these toms. Leave
the existing glide alone until there is stronger evidence.

## Repeat the comparison

Use the module hit capture for the peak and transient, and the recorded
kit for the velocity range. Compare the same note lengths on both sides.
A 50 ms note-off cuts the reference short. The audition take `tom-fill`
holds each key for 750 ms while starting a new strike every 220 ms.
Check isolated strikes as well, since the overlapping tails can hide
a mismatch. Regenerate older takes before comparing phrase scores.

Generation 252 uses a velocity exponent of 0.65 on keys 45, 47, 48 and
50. Of 0.35, 0.45, 0.65 and 0.85, this preserved the most roll contrast
while meeting the recorded kit's velocity-range bound. The 90th percentile
of the range error across the kit fell from 9.68 to 6.96 dB. The module
hit peak error (median absolute) fell from 1.125 to 0.705 dB. Its 90th
percentile stayed at 6.949 dB, above the 5.599 dB bound.

There is a trade-off between references. The module envelope error fell
from 2.17 to 1.55 dB for the descending fill. For isolated four-velocity
sequences (48, 80, 100 and 120) it rose by 0.77–1.28 dB on the changed
keys. We used recorded strikes to set the dynamic range and the module
to set the level at velocity 100. Keep both comparisons when revisiting
the velocity response.
