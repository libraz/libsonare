# voicematch — physical-model voice tuning harness

`tools/voicematch` renders libsonare's GM/GS fallback voices and compares them with an oracle. The same harness captures reference corpora, turns them into committed measurement profiles, searches tunable source values, checks held-out conditions, and prepares listening pages.

## Setup

Run commands from the repository root through the Python environment used by the bindings:

```sh
uv run --locked --project bindings/python python tools/voicematch/<script>.py --help
```

The command above is the invocation convention for the examples in these pages; each script's `--help` output is authoritative for its current options and defaults. `shape` is a package, so invoke it as `PYTHONPATH=tools/voicematch uv run --locked --project bindings/python python -m shape --help`.

Configure and build the native library using the [Python binding instructions](../../bindings/python/README.md). The default GM oracle requires fluidsynth and a SoundFont; pass `--sf2 <path>` to use an installed SF2/SF3 file. Capture-time plugin requirements are in [Reference](docs/reference.md#sources).

## Minimal quickstart

For direct model comparisons, build the shared library after synth changes and point `SONARE_LIB_PATH` at another tuning build when needed:

```sh
cmake --build build-python-shared --target sonare_shared -j8
uv run --locked --project bindings/python python tools/voicematch/voicematch.py compare --programs 40 --pattern sustain
```

The default library is `build-python-shared/lib/libsonare.dylib`. `autofit.py` creates an isolated tuning build under `build-autofit` unless `--build-dir` selects another directory. Captured audio, audition renders, datasets, and comparison output are untracked. `SONARE_VOICEMATCH_ROOT` moves capture, audition, and dataset storage; direct comparison output remains under `tools/voicematch/out/`.

## Tune the GM bank in batches

Start with the 128 GM programs. The summary counts tasks per synth engine. Omit `--summary` for the reason behind each assignment. Preview the next four eligible fits before using `--run` to start a batch.

```sh
uv run --locked --project bindings/python python tools/voicematch/worklist.py --summary
uv run --locked --project bindings/python python tools/voicematch/worklist.py --action refit --limit 4
uv run --locked --project bindings/python python tools/voicematch/worklist.py --action refit --limit 4 --run
uv run --locked --project bindings/python python tools/voicematch/refit.py report
```

Run fits from a fixed checkout with the local captures available. Build the judge locally before the first run and again after synth changes.

```sh
cmake -S . -B build-autofit -DCMAKE_BUILD_TYPE=Release -DBUILD_SHARED=ON -DBUILD_TUNING=ON
cmake --build build-autofit --target sonare_shared --parallel 4
```

Each invocation recomputes the selection. The command printed by a preview includes `--expect` and stops if the selected voices have changed. Use `--engine piano` to narrow the selection or `--json` to inspect the plan in another tool. The worklist reads addresses and gate status from `tools/voice-status.json`, checks the fit records against the current objective and asks `refit.py plan` which patches can be fitted here. Refresh the status snapshot after bank edits. GS variations and kit notes retain their own [refit passes](docs/fitting.md).

Each run uses the same prebuilt library for search and comparison. It reserves the selected directories under the existing objective-specific scratch directory before launching the batch. Use `--action pending` to see saved decisions and unfinished work. Check that an interrupted fit has stopped before resuming it with `refit.py run --only <slug> --lib <library>`. A trade needs `refit.py resolve`. A missing or stopped verdict makes the batch exit nonzero. No batch adopts values or records listening approval.

The [audition log](../audition/README.md) contributes only current verdicts on the shipped product. A stale or unverified verdict calls for another listen. DI comparisons and candidate preferences stay separate. A negative report on a voice within its measured bounds is a reason to investigate what the measurements miss. Use the tag to locate the sound in question before changing the objective or model.

### Prioritize fits with current measurements

Use a fresh directory for the first scan. Point `lib` at the tuning build used by the worklist.

```sh
lib="$PWD/build-autofit/lib/libsonare.dylib"
grid=.cache/voicematch/current-grid
uv run --locked --project bindings/python python tools/voicematch/distance.py run --lib "$lib" --out "$grid" --jobs 4
uv run --locked --project bindings/python python tools/voicematch/worklist.py --measurements "$grid" --summary
uv run --locked --project bindings/python python tools/voicematch/worklist.py --measurements "$grid" --action refit --limit 4
```

Rerun the scan in the same directory to reuse verified results. A change to the library or measurement code requires a fresh directory. Historical tables remain readable with `distance.py table`. The worklist checks the library, measurement code, capture inputs and result files before using them.

Within each refit tier, measured targets that exceed a bound come first, then other measured targets, then unmeasured targets. Larger distances in units of the measurement floors come first within each measured group. The primary capture must match the fit timbre. Other captures constrain acceptance and appear separately. A dimension with no direct objective term may still respond to other terms. Inspect its readings before increasing the search budget.

### Recheck a saved candidate

For a completed GM fit with a `kept` decision, screen the saved search path using the current gates. Use a new output directory for each diagnostic and comparison.

```sh
uv run --locked --project bindings/python python tools/voicematch/screen_fit.py --out "$screen" "$saved_fit_dir"
uv run --locked --project bindings/python python tools/voicematch/refit.py run --only "$slug" --lib "$lib" --out "$comparison" --compare-overrides "$candidate"
```

Set `saved_fit_dir` to the directory containing `voice.json`, `fit.json` and `verdict.json`. In `$screen/results.json`, look for `gate_safe_point_found` and use that row's `slug` and `diagnostic_overrides` as `slug` and `candidate`. Bisection checks a subset of the path and can miss isolated improvements. Screening alone provides no new held-out score or tail check.

The second command evaluates the shipped settings and one fixed candidate with a shared normalization. Review the selected values, validation and tail results in `fit.json` and the decision in `verdict.json`. Listen to the selected patch before adopting it. Both commands leave the saved fit and synth sources untouched.

## Task map

| task | page |
|---|---|
| choose an oracle, define a capture, store a corpus, map notes, or classify rig and room | [Reference](docs/reference.md) |
| fit a voice, choose knobs, search, validate, diagnose, or write values back | [Fitting](docs/fitting.md) |
| understand the measured terms, coverage, and percussion measurements | [Measurements](docs/measurements.md) |
| decide numerical gates, regression status, bank status, signoff, and listening | [Acceptance](docs/acceptance.md) |
| maintain modules, run checks, test connectivity, generate datasets, or use recovery tools | [Development](docs/development.md) |

The model side loads the library named by `SONARE_LIB_PATH`; oracle routes depend on the command. A capture's tracked definition owns the method and model address, while its local overlay owns commercial product identity. Profile-based comparisons use committed reference measurements. Corpus fitting and diagnosis need the captured WAVs, while the plugin is needed only to capture or render a live AudioUnit reference.

A fit must use a reference at the same instrument boundary; an amplifier or cabinet baked into a reference remains an acceptance target. A room can be measured and applied to the model, while a rig is nonlinear and has no equivalent correction. See [Reference](docs/reference.md) for the capture contract and [Fitting](docs/fitting.md) for the refusal and diagnostic rules.

Use `make voice-status` to inspect the bank roll-up and `make spec-check` to check tracked fit specifications when a tuning build is available. The complete module and verification map is in [Development](docs/development.md).
