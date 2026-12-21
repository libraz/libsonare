"""The term weight vocabulary and the single number a fit minimises."""

from __future__ import annotations

import math
from dataclasses import dataclass

from loss_dimensions import DYN_MIN_VELOCITY_SPREAD, HARM_REACH, LOSS_TERMS, measured_terms
from toneclass import default_weights

# One perceptual unit, in each term's own raw units: 1 dB of harmonic-profile
# error, 1 cent, 1 dB of excess noise, and so on. This is the ruler every term
# is divided by, so a term's contribution says how far the model is from the
# reference in units anyone can name, and the same number means the same thing
# on every voice in the bank.
#
# `diagnose.py` has always read this table exactly that way — it divides a
# residual by the entry and calls the quotient "units" — and the objective now
# reads it the same way, which is the point: a term the diagnosis calls matched
# at one unit is a term the fit charges one unit for.
#
# **A term that sums k cells carries the k.** Half of these are per-note means
# of one number and half are sums over a ladder, a band profile or a slice
# grid, and a unit written per cell would hand every summing term an influence
# proportional to how many cells it happens to aggregate: measured across the
# bank's rendered probes, the summing terms came out 40 to 400 units where the
# averaging ones came out 1 to 15, which is the same defect as scaling by the
# start value wearing different clothes. So one unit is one step on EVERY cell
# of the aggregate, and each entry below carries the cell count it was built
# from.
TERM_UNITS = {
    # The ladder, and the same ladder extrapolated back to the onset: one dB on
    # each of `HARM_REACH` bins. `harm` weights its bins by audibility, so a
    # uniform dB of error reads under one unit there and exactly one in `init`.
    "harm": 1.0 * HARM_REACH,
    "init": 1.0 * HARM_REACH,
    "modes": 1.0,
    "cents": 1.0,
    "tnr": 1.0,
    "mod": 0.5,
    # Three parts — sustain slope, release, attack — each already divided by
    # roughly the amount of it that is audible, so one unit is one such step on
    # all three. A decibel per second over the probe's two-second hold is two
    # decibels of drift across the note.
    "env": 3.0,
    # Two decay bands over the full measured harmonic ladder, and one tail
    # band over that ladder. Each slope is divided by ten before aggregation.
    "slope": 0.1 * 2 * HARM_REACH,
    "tail": 0.1 * HARM_REACH,
    # Thirty cells for the attack's high bands, five bands over six slices, at a
    # dB each. `lf` carries no count on purpose and is the one exception to the
    # rule above: it AVERAGES its bands rather than summing them, so that its
    # harmonic and percussion branches can share one name — see `loss.py`.
    "hf": 1.0 * 30,
    # The gate's `attack_hf`: one median over the 4-8 kHz band's slices, a dB per note.
    "hfshare": 1.0,
    "lf": 1.0,
    "stiff": 1.0,
    "level": 0.5,
    "crest": 0.5,
    "dyn": 0.5,
    # A decibel of softest-to-hardest change: the attack band is read over 120 ms
    # of hammer transient, so its per-note wobble is wider than the held ladder's.
    "hfdyn": 1.0,
    # The same per-64-velocity dB as `dyn`, read off the measured modes' upper share.
    "modedyn": 0.5,
    # Two slopes per pitch, each already divided by its own unit per velocity doubling.
    "onsetvel": 2.0,
    # A mean absolute difference of the peak-level span in dB, capped like `level`.
    "velspan": 1.0,
    # A per-note gain-centered peak-level error, averaged over velocity cells.
    "velcurve": 1.0,
    # A dB of overshoot and a doubling of settle per cell.
    "onset": 2.0,
    # The third-octave profile's twenty-five bands at a dB each, and its eight
    # octave decay rates at a tenth of a doubling each.
    "mss": 0.01,
    "band": 1.0 * 25,
    # The gate's `band_shape`: one RMS over the bands, a dB per hit.
    "bandrms": 1.0,
    "bdecay": 0.1 * 8,
    # Seven octave bands, one mode and one dB per band. These two drum terms
    # are deliberately scaled independently from the 25-band profile: their
    # measurement is a compact density/promptness summary, not another copy
    # of the full spectrum.
    "density": 7.0,
    "prompt": 7.0,
    # Three windows by eight bands, reduced to one mean dB per referenced
    # finite cell.  The count remains in the report so an absent short window
    # cannot be mistaken for a zero residual.
    "evolve": 1.0,
    # Three short-window flatness values, one dB per referenced finite cell.
    "diffuse": 1.0,
    # A decibel of tilt and five per cent of centroid: both are quantities a
    # listener names before anything else about a kit piece, and both are well
    # inside what two takes of the same drum differ by.
    "tilt": 1.0,
    "bright": 5.0,
    # The median disagreement between three concert grands on envelope peak time.
    "arrival": 40.0,
    # A decibel, as `tnr` and `tilt`.
    "body": 1.0,
    # The gate's mean level of the available second through sixth partials
    # relative to the fundamental, in dB.
    "balance": 1.0,
    # A decibel of flatness, the unit the gate records `tonality` in, and a
    # decibel of tilt for `tilt_rise` and for the strike's own tilt.
    "tonal": 1.0,
    "rise": 1.0,
    "strike": 1.0,
    # The gate's own floor on `ring`: a sixth of a doubling.
    "ring": 0.17,
    # A tenth of a doubling: about a semitone and a half of pitch, 7 % of a
    # decay, or 0.6 dB of level. Below that the relation is inside the
    # reference's own strike-to-strike variation.
    "kit": 0.1,
}


def cli_weights(args) -> dict[str, float]:
    """The term weights a run resolves to: the instrument's defaults, then the CLI.

    Every `--w-*` flag defaults to None rather than to a number, so "not given"
    is distinguishable from "given as zero". What fills the gaps is
    `toneclass.default_weights`, which answers by what the instrument IS.

    It used to be one set of numbers for everything: `harm`, `cents` and `tnr`
    at one, and every other weight at zero. That scores a time-averaged
    spectrum, an intonation error and a noise floor — no envelope, no decay, no
    level, no attack — which is defensible for a bowed note, where the spectrum
    genuinely is most of the identity, and close to useless for a struck one,
    where the identity is the decay and the strike. A modal voice fared worse
    still: `harm` measures its noise floor (see `_modes_terms`), so the default
    weighting scored a bell almost entirely on a quantity it does not have.

    A spec's `weights` block sits between the two — the class supplies what
    neither names. `run` prints what it resolved, since a default that depends
    on the instrument is otherwise invisible.
    """
    percussive = getattr(args, "percussive", False)
    drum_note = getattr(args, "drum_note", None)
    weights = default_weights(
        getattr(args, "program", 0), drum_note=drum_note, percussive=percussive
    )
    if not getattr(args, "has_analysis_notes", True):
        # A probe with nothing to analyse a note at a time — `scale`,
        # `room-probe`. Only the whole-timeline term can say anything, so the
        # class defaults are dropped rather than supplied and then refused.
        weights = {t: w for t, w in weights.items() if t == "mss"}
    if not getattr(args, "has_kit_groups", True):
        # A drum probe whose capture named no families, or one narrowed below a
        # single family's worth of notes. Same treatment as above: the class
        # default is dropped rather than supplied and then refused, because a
        # one-drum fit is an ordinary thing to run. An explicit `--w-kit` gets
        # refused by the caller instead.
        weights.pop("kit", None)
    if not getattr(args, "has_tail_window", True):
        # And once more on the time axis. `tail` reads a decay band that opens
        # two seconds after the onset, so a probe whose notes are shorter than
        # that reaches it with no frames in it — every cell skipped, the term
        # scoring exactly 0.0, which is its best. Dropped rather than refused
        # because the default probe is one of those; an explicit `--w-tail` gets
        # refused by the caller instead.
        weights.pop("tail", None)
    if not getattr(args, "has_velocity_spread", True):
        # The same on the other between-note axis. `dyn` fits brightness against
        # velocity per pitch, and the default `sustain` probe sounds each pitch
        # once, so there is no curve — and an unfittable `dyn` is 0.0, which is
        # also its best score, diluting every candidate equally. Dropped rather
        # than refused because fitting a `sustain` probe is an ordinary thing to
        # run; an explicit `--w-dyn` gets refused by the caller instead.
        weights.pop("dyn", None)
        weights.pop("hfdyn", None)
        weights.pop("modedyn", None)
        weights.pop("onsetvel", None)
        weights.pop("velspan", None)
        weights.pop("velcurve", None)
    if not getattr(args, "has_level_contrasts", True):
        weights.pop("level", None)
    if not getattr(args, "has_onset_reference", True):
        weights.pop("onset", None)
    for term in ("tnr", "body", "arrival"):
        if not getattr(args, f"has_{term}_reference", True):
            weights.pop(term, None)
    if not percussive and not getattr(args, "has_balance_reference", True):
        weights.pop("balance", None)
    group = set(measured_terms(percussive))
    for term in LOSS_TERMS:
        given = getattr(args, f"w_{term}", None)
        if term == "level" and given and not getattr(args, "has_level_contrasts", True):
            raise ValueError("level weighting requires a note/velocity contrast after gain removal")
        if given is not None:
            weights[term] = given
    # A term the probe's metric set does not produce is dropped rather than
    # carried at zero: `dyn` on a percussion probe is shared and stays, but a
    # `harm` weight on a drum fit would be a weight on a term that is
    # structurally 0.0, which is that term's best score.
    return {t: w for t, w in weights.items() if t in group and w > 0.0}


def refused_weights(args) -> list[str]:
    """Terms asked for on the command line that this probe cannot produce.

    `cli_weights` drops them, correctly and without a word, which is how a drum
    fit spent a round under `--w-hf 1`: `percussion_terms` never computes `hf`,
    so the weight multiplied a constant 0.0 and two runs differing only in that
    flag came back byte-identical. The flag was accepted, echoed nowhere and
    changed nothing. Only what was explicitly given is reported — the class
    defaults are filtered by the same rule on purpose.
    """
    group = set(measured_terms(getattr(args, "percussive", False)))
    return [
        t for t in LOSS_TERMS if t not in group and (getattr(args, f"w_{t}", None) or 0.0) > 0.0
    ]


#: Which probe-shape flag each class default depends on, and what is missing
#: when it is false. A term here is dropped silently by `cli_weights` because a
#: probe that cannot fit it is an ordinary thing to run — and silence is how a
#: weight the instrument's class asked for goes missing with nothing to say so.
DROP_REASONS = {
    "level": ("has_level_contrasts", "the probe has no note/velocity level contrast"),
    "kit": ("has_kit_groups", "the probe covers no whole family of the capture's"),
    "dyn": ("has_velocity_spread", "the probe has no usable per-note velocity span"),
    "hfdyn": ("has_velocity_spread", "the probe has no usable per-note velocity span"),
    "modedyn": ("has_velocity_spread", "the probe has no usable per-note velocity span"),
    "onsetvel": ("has_velocity_spread", "the probe has no usable per-note velocity span"),
    "velspan": ("has_velocity_spread", "the probe has no usable per-note velocity span"),
    "velcurve": ("has_velocity_spread", "the probe has no usable per-note velocity span"),
    "onset": ("has_onset_reference", "no reference cell is onset-eligible"),
    "arrival": ("has_arrival_reference", "no reference cell has a measurable attack arrival"),
    "balance": (
        "has_balance_reference",
        "no reference cell has a measurable partial balance",
    ),
    "tnr": (
        "has_tnr_reference",
        "every reference cell is at the recording's floor or reads the loop",
    ),
    "body": (
        "has_body_reference",
        "every reference cell is at the recording's floor or reads the loop",
    ),
    "tail": ("has_tail_window", "no note is held long enough to reach the 2-6 s band"),
}


#: The terms whose loss reads a gated dimension's OWN quantity, each through the function the
#: gate reads it with (`loss.OWN_TERM_READERS`). Any other mapping is a proxy: `stiff` reads B,
#: `hf` the attack's five bands, `crest` peak over held RMS, `slope` and `tail` per-harmonic
#: skeleton slopes, `env` a sum of sustain slope, release and attack, `harm` the ladder,
#: `modedyn` modal brightness. A dimension absent here has no own term.
GATE_OWN_TERMS = {
    "stretch": ("cents",),
    "tnr": ("tnr",),
    "attack": ("arrival",),
    "vel_range": ("velspan",),
    "onset": ("onset",),
    "onset_settle": ("onset",),
    "register": ("level",),
    "attack_hf": ("hfshare",),
    "attack_hf_swing": ("hfdyn",),
    "centroid_pct": ("bright",),
    "body": ("body",),
    "balance": ("balance",),
}
#: The same for the percussion set (`loss.PERCUSSION_OWN_TERM_READERS`); `band` is a proxy for
#: `band_shape`, capping each band and skipping the reference's floored ones.
PERCUSSION_GATE_OWN_TERMS = {
    "vel_range": ("velspan",),
    "crest": ("crest",),
    "band_shape": ("bandrms",),
    "centroid_pct": ("bright",),
    "tonality": ("tonal",),
    "tilt_rise": ("rise",),
}
#: Percussion dimensions measured and found to have only a proxy: the mapped term did not move
#: the row the same way (bdecay 57 %, band -> band_tilt 47 %, env 11 %), or too few rows passed
#: their floor (ring: 2 of 12).
PERCUSSION_GATE_PROXIES = frozenset({"band_decay", "band_tilt", "attack", "ring"})

#: The weight a gated dimension's own term takes when the fit's profile gives it none.
PRESENCE_WEIGHT = 0.25
#: The most one presence term, and all of them together, may carry of the start's weighted loss.
PRESENCE_TERM_SHARE = 0.10
PRESENCE_TOTAL_SHARE = 0.30


def contrast_flags(cells) -> dict[str, bool]:
    """`has_velocity_spread` and `has_level_contrasts` of a probe sounding (note, velocity) `cells`."""
    velocities: dict[int, set[int]] = {}
    for note, velocity in cells:
        velocities.setdefault(note, set()).add(velocity)
    return {
        "has_velocity_spread": any(
            len(v) >= 2 and max(v) - min(v) >= DYN_MIN_VELOCITY_SPREAD for v in velocities.values()
        ),
        "has_level_contrasts": sum(len(v) for v in velocities.values()) >= 2,
    }


def skip_line(term: str, why: str) -> str:
    """The one line a term skipped for this probe's shape is reported with."""
    return f"{term} not weighted: {why}"


def unmeasurable_terms(args) -> list[tuple[str, str]]:
    """Terms this probe's shape produces no cell for, with why — weight aside.

    `dropped_weights` answers a question about the fit: which of the class's
    own defaults had to go. This answers one about the measurement, and the
    difference matters to a reader rather than to a run. A term nobody weighted
    still reports a residual, and a residual over no cells is 0.0, which is
    also the term's best possible value — so a report that trusts the number
    says the voice matches where nothing was compared.
    """
    return [(t, why) for t, (flag, why) in DROP_REASONS.items() if not getattr(args, flag, True)]


def dropped_weights(args) -> list[tuple[str, str]]:
    """Class defaults this probe cannot fit, with why — the other half of `refused_weights`.

    That one reports a weight the caller *named* and the metric set cannot
    produce. This reports one the caller never named: the instrument's class
    asked for it and the probe's shape means there is nothing to fit, so it was
    dropped rather than carried at a value that is unmeasurable and best at the
    same time. The two never overlap, since a named weight is refused instead.
    """
    if not getattr(args, "has_analysis_notes", True):
        return []  # every per-note default went at once; naming them is noise
    asked = default_weights(
        getattr(args, "program", 0),
        drum_note=getattr(args, "drum_note", None),
        percussive=getattr(args, "percussive", False),
    )
    return [
        (t, why)
        for t, (flag, why) in DROP_REASONS.items()
        if asked.get(t, 0.0) > 0.0
        and getattr(args, f"w_{t}", None) is None
        and not getattr(args, flag, True)
    ]


def _probe_measures(args, term: str) -> bool:
    """Whether this probe's metric set and shape produce `term` at all."""
    if term not in measured_terms(getattr(args, "percussive", False)):
        return False
    if not getattr(args, "has_analysis_notes", True) and term != "mss":
        return False
    return term not in dict(unmeasurable_terms(args))


def presence_plan(args, gated: dict[str, frozenset[str]], weights: dict[str, float]) -> dict:
    """Which own terms the gate's dimensions add to a fit, and which dimensions none can weigh.

    `gated` maps each gated dimension to the statistics its bound holds. Every one gets its own
    term (`GATE_OWN_TERMS`, or the percussion map on a percussive probe) at `PRESENCE_WEIGHT`
    where `weights`, the resolved profile, gives it none; the term records the statistics of
    its dimensions. An own term the profile already weighs is listed in `weighted` the same
    way. An explicit weight of 0 in `args` wins and is listed in `user_zero`. A dimension with
    no own term, or whose own terms this probe cannot measure, is `unscorable`; an own term the
    probe's shape refuses (`DROP_REASONS`) is in `skipped` with why.
    """
    own = PERCUSSION_GATE_OWN_TERMS if getattr(args, "percussive", False) else GATE_OWN_TERMS
    refused = dict(unmeasurable_terms(args))
    terms: dict[str, dict] = {}
    weighted: dict[str, dict] = {}
    user_zero: dict[str, list[str]] = {}
    unscorable: list[str] = []
    skipped: dict[str, str] = {}
    for dim in sorted(gated):
        skipped.update({t: refused[t] for t in own.get(dim, ()) if t in refused})
        measurable = [t for t in own.get(dim, ()) if _probe_measures(args, t)]
        if not measurable:
            unscorable.append(dim)
        for t in measurable:
            if getattr(args, f"w_{t}", None) == 0.0:
                user_zero.setdefault(t, []).append(dim)
            else:
                fresh = weights.get(t, 0.0) <= 0.0
                entry = (terms if fresh else weighted).setdefault(
                    t,
                    {
                        "dimensions": [],
                        "weight": PRESENCE_WEIGHT if fresh else weights[t],
                        "statistics": [],
                    },
                )
                entry["dimensions"].append(dim)
                entry["statistics"] = sorted({*entry["statistics"], *gated[dim]})
    return {
        "terms": terms,
        "weighted": weighted,
        "unscorable": unscorable,
        "user_zero": user_zero,
        "skipped": skipped,
        "capped": False,
    }


def _floor4(value: float) -> float:
    """Rounded down to four decimals, so a recorded cap never exceeds its bound."""
    return math.floor(value * 1.0e4) / 1.0e4


def cap_presence(
    starts: list[tuple[LossWeights, dict[str, float]]],
    presence: dict[str, float],
    *,
    fixed_units: bool = True,
) -> dict[str, dict]:
    """Presence weights capped against each start point's weighted loss.

    `starts` pairs each capture's anchored weights (presence terms included) with its start
    terms. Per term the contribution is held to `PRESENCE_TERM_SHARE` of the total, then all
    presence terms together to `PRESENCE_TOTAL_SHARE` by one common factor; across captures the
    smallest weight is taken. Returns each term's `weight`, and `capped_from`/`cap` (`term` or
    `total`) where a cap bound.
    """
    term_k = PRESENCE_TERM_SHARE / (1.0 - PRESENCE_TERM_SHARE)
    total_k = PRESENCE_TOTAL_SHARE / (1.0 - PRESENCE_TOTAL_SHARE)
    out = {t: {"weight": w} for t, w in presence.items()}
    for loss, terms in starts:
        contrib = loss.term_contributions(terms, fixed_units=fixed_units)
        main = sum(c for t, c in contrib.items() if t not in presence)
        unit = {t: contrib.get(t, 0.0) / w for t, w in presence.items() if w > 0.0}
        got: dict[str, tuple[float, str | None]] = {}
        for t, w in presence.items():
            u = unit.get(t, 0.0)
            # Held against the main terms alone; the other presence terms only lower its share.
            got[t] = (main * term_k / u, "term") if u * w > main * term_k else (w, None)
        spent = sum(unit.get(t, 0.0) * w for t, (w, _) in got.items())
        if spent > main * total_k:
            factor = main * total_k / spent
            got = {t: (w * factor, "total") for t, (w, _) in got.items()}
        for t, (w, why) in got.items():
            if why is not None and w < out[t]["weight"]:
                out[t] = {"weight": w, "cap": why}
    for t, entry in out.items():
        if "cap" in entry:
            entry["weight"] = _floor4(entry["weight"])
            entry["capped_from"] = presence[t]
    return out


# Which key carries the count of data points each count-tracked term was
# measured over. Some terms average only the surviving observations, while the
# fixed-denominator aggregates divide their totals by the original row count.
# Both need the count so a candidate cannot go blind and look better; the
# denominator distinction is recorded below rather than inferred from names.
#
# A term absent from this table is measured over a fixed set (`mss` compares
# four fixed transform sizes) and has no count to go to zero. `level` is listed
# below because its finite oracle denominator and candidate overlap are both
# needed to distinguish a gain offset from a missing render.
#
# `lf` is two different measurements under one name and only the percussion one
# is listed here: for a drum it is the low end of the band profile and skips the
# bands the reference floored, and for a pitched voice it is the attack's low
# bands over a fixed set, with an absent value already priced by `_absent_or`.
# The pitched set never emits `lf_notes`, so the guard reads a zero baseline
# there and correctly stays out of the way.
TERM_COUNT_KEYS = {
    "harm": "harm_bins",
    "modes": "modes_notes",
    "mod": "mod_notes",
    "init": "init_cells",
    "slope": "slope_cells",
    "tail": "tail_cells",
    "hf": "hf_cells",
    "stiff": "stiff_notes",
    "dyn": "dyn_groups",
    "hfdyn": "hfdyn_groups",
    "hfshare": "hfshare_notes",
    "modedyn": "modedyn_groups",
    "onsetvel": "onsetvel_groups",
    "velspan": "velspan_groups",
    "velcurve": "velcurve_cells",
    "onset": "onset_compared",
    "band": "band_bins",
    "bandrms": "bandrms_hits",
    "bdecay": "bdecay_bins",
    "density": "density_bins",
    "prompt": "prompt_bins",
    "evolve": "evolution_cells",
    "diffuse": "window_flatness_cells",
    "tilt": "tilt_hits",
    "bright": "bright_hits",
    "arrival": "arrival_hits",
    "body": "body_hits",
    "balance": "balance_hits",
    "tonal": "tonal_hits",
    "rise": "rise_hits",
    "strike": "strike_hits",
    "ring": "ring_hits",
    "level": "level_notes",
    "lf": "lf_notes",
    # The one most likely to go blind of any of them: a relation is dropped
    # whenever the reference stops holding it or a member stops supplying a
    # value, so a render whose toms lost their pitch takes every tom relation
    # with it and the term would otherwise report the best score it has.
    "kit": "kit_notes",
}

# A term may have a measured count and a different fixed denominator. Level is
# the shared example: `level_notes` is the finite model/reference overlap while
# `level_expected` is every finite oracle cell. `lf` has two metric-set shapes:
# pitched voices expose fixed attack-band cells and percussion exposes the
# existing hit-level `lf_notes` count. The objective resolves these aliases from
# the term mapping rather than making either producer emit a misleading field.
TERM_EXPECTED_KEYS = {"level": "level_expected"}

# These reducers divide by the observations that survived their per-term
# validity checks. Their raw value is a survivor mean, so a partial candidate
# must first be weighted by its measured fraction before the missing portion is
# charged. The other count-tracked terms are fixed-denominator aggregates:
# their raw values already include the observed fraction and must not be
# multiplied by it a second time.
SURVIVOR_MEAN_TERMS = frozenset(
    (
        "mod",
        "modes",
        "stiff",
        "dyn",
        "hfdyn",
        "modedyn",
        "onsetvel",
        "velspan",
        "onset",
        "lf",
        "kit",
    )
)

# Terms whose raw value already charges each missing reference cell at the cap
# inside a fixed reference denominator, so the unmeasurable penalty would charge
# the same absence twice. Their coverage stays reported.
ABSENCE_CAPPED_TERMS = frozenset(("level", "evolve", "diffuse", "velcurve"))

# What a term costs once it can no longer be measured, in multiples of its own
# start value. Above 1.0 on purpose: equal to the start would make going blind
# exactly as good as changing nothing, which leaves a flat direction for a
# search to drift along, and there is no upper bound on how wrong an
# unmeasurable term might be. Not infinite either — the point is to make the
# trade unattractive, not to reject a candidate that is better everywhere else.
UNMEASURABLE_PENALTY = 2.0
#: The smallest start value the penalty is taken against, in perceptual units.
#: A term that starts already matched has a start contribution near zero, and
#: twice nothing is nothing — so going blind on it would be free.
UNMEASURABLE_MIN_UNITS = 1.0


@dataclass
class LossWeights:
    """Turns the per-term mismatch into the single number the optimiser minimises.

    `scales` is what makes the weights mean what they say. The raw terms are in
    incomparable units — the harmonic term is an L1 sum over the ladder in dB
    and runs to tens, the intonation term is a handful of cents, the multi-scale
    term is a fraction — so weighting them directly gives whichever term happens
    to be numerically largest an influence nobody chose. Each is divided by
    `TERM_UNITS`, one perceptual unit of that term, so a term's contribution is
    how far from the reference the model is in units anyone can name.

    **The scale is fixed and never the start point's own value.** Dividing a
    term by what it happened to measure at the start makes the pull of one raw
    unit `w / start`, so the dimension that starts furthest out is the one the
    objective is flattest along and the dimension already nearly right is the
    one it is steepest along — the ear reacts to the largest error and the
    objective polishes the smallest. It also leaves the reported number with no
    absolute meaning, since two voices scoring 0.85 can be arbitrarily different
    distances from their references.

    `reference` is a separate layer and a display one: the whole weighted sum is
    divided by what the start point scored, so the start reads exactly 1.0 and
    0.85 is 15 % better than the compiled-in values. It is one positive constant
    over every term, so it cannot move a term's pull relative to another's —
    which is what makes it safe to keep now that the per-term scale is fixed.

    `scales` is None until the baseline has been measured (and stays None under
    `--raw-loss`), in which case the raw weighted sum is used instead.
    """

    weights: dict[str, float]
    scales: dict[str, float] | None = None
    reference: float = 1.0
    #: How many data points each averaged term was measured over at the start
    #: point. See `_weighted` — this is what lets a term that has stopped being
    #: measurable be told from one that has become perfect.
    baseline_counts: dict[str, float] | None = None
    #: What each term scored at the start point, in perceptual units. Read only
    #: by the unmeasurable penalty, which is defined as a multiple of the start.
    baseline_units: dict[str, float] | None = None
    #: The raw baseline mapping, retained for report coverage denominators and
    #: for metric-set aliases such as pitched `lf_cells`.
    baseline_terms: dict[str, float] | None = None

    def __post_init__(self) -> None:
        for name, weight in self.weights.items():
            self._finite(weight, f"weight {name}")

    def active(self) -> tuple[str, ...]:
        return tuple(t for t in LOSS_TERMS if self.weights.get(t, 0.0) > 0.0)

    @staticmethod
    def _finite(value, label: str) -> float:
        """Read one loss value and refuse NaN/inf before it reaches a score."""
        try:
            value = float(value)
        except (TypeError, ValueError):
            raise ValueError(f"{label} must be finite, got {value!r}") from None
        if not math.isfinite(value):
            raise ValueError(f"{label} must be finite, got {value!r}")
        return value

    def anchor(self, terms: dict[str, float]) -> None:
        """Remember the start point's counts and term units without scaling it.

        Raw-loss runs still need a fixed reference for detecting a candidate
        that made a measurement disappear. Keeping that anchor separate from
        ``calibrate`` lets callers use the same dropout guard without turning
        raw values into a start-relative score.
        """
        if terms is None:
            raise ValueError("loss terms are required to anchor a baseline")
        self.baseline_terms = dict(terms)
        self.baseline_counts = {}
        for name in TERM_COUNT_KEYS:
            count_key = self._count_key(name, terms)
            expected_key = TERM_EXPECTED_KEYS.get(name)
            count = self._finite(
                terms.get(expected_key, terms.get(count_key, 0.0))
                if expected_key
                else terms.get(count_key, 0.0),
                expected_key or count_key,
            )
            if count < 0.0:
                raise ValueError(f"{expected_key or count_key} must be non-negative, got {count!r}")
            self.baseline_counts[name] = count
        self.baseline_units = {
            name: self._finite(terms.get(name, 0.0), name) / TERM_UNITS[name] for name in LOSS_TERMS
        }

    def coverage(self, name: str, terms: dict[str, float]) -> float:
        """Return the candidate's measured fraction for a count-tracked term.

        A missing count is treated as zero once the baseline established that
        the term had observations. Counts at or above the baseline are full
        coverage, preserving the old objective for an unchanged or expanded
        probe. This method never mutates the anchor, which lets reports inspect
        a candidate without changing subsequent scoring.
        """
        if terms is None:
            raise ValueError("loss terms are required to calculate coverage")
        key = self._count_key(name, terms)
        expected = (self.baseline_counts or {}).get(name, 0.0)
        if key is None:
            return 1.0
        observed = self._finite(terms.get(key, 0.0), key)
        if observed < 0.0:
            raise ValueError(f"{key} must be non-negative, got {observed!r}")
        if expected <= 0.0:
            return 1.0
        return min(1.0, max(0.0, observed / expected))

    def _count_key(self, name: str, terms: dict[str, float] | None = None) -> str | None:
        """Resolve a term's count field across pitched/percussion aliases."""
        if name == "lf":
            baseline = self.baseline_terms or {}
            if "lf_cells" in baseline or (
                terms is not None and "lf_cells" in terms and "lf_notes" not in terms
            ):
                return "lf_cells"
        return TERM_COUNT_KEYS.get(name)

    def term_contributions(
        self, terms: dict[str, float], *, fixed_units: bool = True
    ) -> dict[str, float]:
        """Return each active term's weighted contribution.

        ``fixed_units=True`` reports the perceptual-unit space used by a
        calibrated objective. ``False`` reports raw term units, which is what a
        ``--raw-loss`` objective uses. Partial measurement loss is blended in
        fixed units before that conversion, so reports and optimisation share
        exactly the same dropout accounting.
        """
        if terms is None:
            raise ValueError("loss terms are required to calculate contributions")
        out: dict[str, float] = {}
        for name in self.active():
            weight = self._finite(self.weights[name], f"weight {name}")
            value = self._finite(terms.get(name, 0.0), name)
            observed = value / TERM_UNITS[name]
            fraction = self.coverage(name, terms)
            expected = (self.baseline_counts or {}).get(name, 0.0)
            if expected > 0.0 and fraction < 1.0 and name not in ABSENCE_CAPPED_TERMS:
                baseline = (self.baseline_units or {}).get(name, 0.0)
                penalty = UNMEASURABLE_PENALTY * max(baseline, UNMEASURABLE_MIN_UNITS)
                survivor_mean = name in SURVIVOR_MEAN_TERMS and not (
                    name == "lf"
                    and ("lf_cells" in terms or "lf_cells" in (self.baseline_terms or {}))
                )
                if survivor_mean:
                    observed = fraction * observed + (1.0 - fraction) * penalty
                else:
                    # Fixed-denominator reducers already divided by all rows; never discount twice.
                    observed += (1.0 - fraction) * penalty
            if not fixed_units:
                observed *= TERM_UNITS[name]
            contribution = weight * observed
            if not math.isfinite(contribution):
                raise ValueError(f"contribution for {name} must be finite")
            out[name] = contribution
        return out

    def unreached(self, terms: dict[str, float]) -> list[tuple[str, float, float]]:
        """Weighted terms whose cells held no comparison, worst share first.

        Both ends of the range are in here and they look nothing alike in the
        numbers. A term whose cells were all skipped reads exactly 0.0 — its
        best score — because the reference had nothing to compare against: a
        two-second probe never reaches the `tail` band, so `tail` scores a
        perfect nothing on a voice whose class weights it. A term whose cells
        all hit the cap reads its WORST, which no empty-set guard looks for,
        and its size is the cap rather than the distance.

        Neither is a measurement, and the objective charges both as though it
        were. Reported rather than reweighted, for the same reason the coverage
        guard exists: dropping a cell nothing could compare is how an empty set
        comes to score as a match. Each entry is the term, how much of the loss it
        carries, and how many cells it had — zero meaning the reference offered
        nothing, and any other number meaning that many caps and no comparison.
        """
        contributions = self.term_contributions(terms, fixed_units=True)
        out: list[tuple[str, float, float]] = []
        for name in self.active():
            cells = terms.get(f"{name}_cells")
            if cells is None or cells > terms.get(f"{name}_capped", 0.0):
                continue
            share = contributions.get(name, 0.0) / (self.reference or 1.0)
            out.append((name, share, cells))
        return sorted(out, key=lambda e: -e[1])

    def calibrate(self, terms: dict[str, float]) -> None:
        """Adopt `terms` as the reference point every term is measured against."""
        self.anchor(terms)
        self.scales = dict(TERM_UNITS)
        # Divide by the reference point's own score rather than by the sum of
        # the weights: the terms no longer start at one unit each, so the weight
        # sum is not what the start actually scores, and a loss whose start is
        # 37.2 rather than 1.00 is a number nobody can read a percentage off.
        self.reference = 1.0
        scored = self._weighted(terms)
        self.reference = scored if scored > 0.0 else 1.0

    def _weighted(self, terms: dict[str, float]) -> float:
        fixed_units = self.scales is not None
        return sum(self.term_contributions(terms, fixed_units=fixed_units).values())

    def combine(self, terms: dict[str, float] | None) -> float:
        if terms is None:
            return math.inf
        total = self._weighted(terms)
        if self.scales:
            total /= self.reference
        return total if math.isfinite(total) else math.inf
