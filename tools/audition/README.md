# audition — an A/B listening page for a directory of renders

```sh
yarn --cwd tools/audition/web install && yarn --cwd tools/audition/web build   # once, and after a page change
python tools/audition/serve.py [<audition-dir> ...]
```

Opens a browser on a page that plays every version of a take from one transport, so a switch costs nothing — no second or two spent stopping one file and starting another, which is long enough for the ear to lose what it was holding.

A switch seeks back to the start, so the attack is the first thing heard. Turn `restart from the top when I switch` off and the versions stay sample-aligned instead: the switch becomes a gain change on a sound that never stopped, which is the only way to compare a sustain or a decay.

The server is standard library only and nothing in it is specific to this repository; point it at any directory of renders. The page is built once from `web/` and the server serves the build, answering with the build command where there is none.

The page is in English and Japanese and opens in whichever the browser asks for; the language list in the header moves it and is remembered. Only the page's own words move — a take's label, an engine's name and a source key are data and stay as they are.

## Which side of the comparison is sounding

**A source's `role` owns a colour, and it holds everywhere.** The library's own renders are one colour and the reference is the other; the block a version sits in, the button that selects it, the banner above the transport, every trace on the waveform and the ramp the spectrogram is painted with all take it from the same place. Flipping between the two sides recolours the page, so there is never a moment where a screenshot — or a memory of what was just heard — could be of either one.

The banner says it in words as well: the role, then the source's full label and detail. A key on a button is what the URL carries and what a report has to name, and it is four characters that describe nothing.

**One key swaps between the two sides.** `tab`, or the button beside the breadcrumbs. Stepping with the digits means knowing which digit is the reference on this take, and that number moves with every voice; the two sides do not. Whichever version of a role was last chosen is the one it comes back to, so flipping between a candidate setting and the reference does not drop you on the baseline each time.

Blind mode withholds all of this on purpose: the names, the path, the version in the address, the colours and the legend.

## What the page is about: the voice, its target, and whether it ships

The band above the version switch says what the page is *about*, as opposed to which render is sounding. Three cells, because they are three questions and a listener asks all of them before trusting anything heard.

```
THIS VOICE                    AIMED AT                                AGAINST WHAT SHIPS
Lead 2 (sawtooth)             the module's own sound                  [older than what ships]
GM 82 · program 81 · bank 0   [off target] a sample library ·         ships: lead_saw v17 (2026-10-25)
[GM] a GM Level 1 sound…        <the product> · no room in it         this page: lead_saw v12, rendered …  5 changes since
[● waveform] subtractive ·                                            tools/voicematch/make_audition.py --program 81 --banks 0
  patch lead_saw
```

**This voice** places the slot on the map and says how it is made. Both numbers, because the printed map counts from one and every MIDI file counts from zero — a reference timbre labelled `[GM 082]` and a manifest saying program 81 are the same slot. The map tag is `GM` for a bank-0 program (the GS capital tone), `GS variation` for a Bank Select MSB variation, `GM2 address` for the LSB address of the same patch — with the GS address it shares named — and `drum kit` for a rhythm part. The method is `physical model`, `FM` or `waveform` (subtractive or additive oscillators), with the engine that answers it beside it. **A kit is one part holding forty-odd instruments, so its slot has a second level**: on a kit page the note number *is* the instrument, so the cell also names what the open take strikes, from the GM drum map, and each of those notes is versioned on its own as `dNNN`.

**Aimed at** is `tools/voicematch/policy.json`'s answer for this slot, in words that say why: a recording of the real instrument, the module's own sound for one the machine invented, the module's kit, the module's variation tone, or the module because the library holds another instrument at that address. Under it, whether the captured reference is that kind of source (`on target`, `off target`, `source unclassified`), then what answered it — the module itself, a dedicated instrument, or a sample library, the product, and whether it carries a room. A slot the policy holds to have no usable reference says so with the name the map gives the address and what the recordings hold there; the policy keys that entry once per patch, so the GM2 address of the same patch reads it too. A slot knowingly answered by another voice (`approximated`) says which. Blind mode withholds everything under the first line.

**Against what ships** compares the page's unmodified render with `tools/bank-versions.json`. `this is what ships` means the render's bank is today's for every unit it is made of — the patch, or for a kit every drum note its takes strike; `older than what ships` means one of those units moved after it, so the page plays an older voice than the library does; `cannot confirm it ships` means the render embedded no registry digest and only dates were left, or a shared engine unit moved since. A render with a digest is judged by `signoff.bank_state`, the rule a sign-off is held to; one without falls back to the date rule `heard.py` dates notes by. Every bump since the render is listed in the tooltip with its note, since a bump can be a refit or a change to what the fingerprint covers with no value moved. A stale page names the command that renders it again. The server reads every committed registry once in the background so an older digest can be named; until it has, a page says `checking…` and the page asks again.

All three are resolved when the page is served rather than written into a render, so a page rendered months ago answers against today's policy and today's bank. The product name comes from the untracked half of the capture definition; a clone without it still gets the class.

**The version switch and the banner use the same words.** The unmodified build is `as shipped` (down the product path, rig and GS effects included) or `as shipped, instrument only` (the same voice with the rig and sends taken off — what ships puts the rig after it), and is tagged `old render` when the band says the page is older than the bank. A recorded candidate is tagged `not shipped`. The banner ends with what the sounding version stands for: the ship state for the unmodified build, `candidate, not shipped`, `the target`, or `for context`.

## Saying what you heard

The panel under the pictures asks **two things at a time, in a listener's words**, and `not sure` is always the third answer and is recorded as one. It can be sent from at any point — a narrowing that stopped early is worth more than one that guessed.

The first question is whether anything bothers you at all. The second is the verdict, and it is deliberately separate from the diagnosis: *it is recognisably the instrument and I would still change it* is the state most of the bank is in, and with only "fine" and "wrong" to choose from it had to be filed as one or the other. A voice that barely sounds gets its own answer, because that is a missing mechanism rather than a mis-set constant and nothing else on the page can say so.

Nothing asks about an attack transient or a decay envelope. A form built on the names of the parameters underneath asks the listener to translate on the harness's behalf, and a mistranslation arrives as a confident, wrong, machine-readable tag.

A note carries what was sounding when it was written — the take, the version and its role, the playhead, which strike that is, and the options in force — so it never has to be reconstructed at the other end by counting strikes against a phrase set. `attach what is sounding right now` is what puts it there, and turning it off leaves the note about the voice rather than about the moment.

Notes land in `<scratch root>/feedback/<set>.jsonl`, one JSON line per note, appended — so two tabs open on two voices cannot lose each other's. The path is printed at startup and again under the panel. `undo the last one` removes the most recent line.

```json
{"at": "2026-09-20T05:30:11+00:00",
 "grade": "acceptable", "tag": "tone/dark",
 "answers": [{"q": "off", "tag": "off", "said": "気になるところがある"}],
 "text": "A線から上が痩せて聞こえる",
 "conditions": {"set": "p040-violin", "take": "single-long", "version": "model",
                "playhead": 3.42, "hit": {"n": 1, "notes": [{"note": 67, "velocity": 96}]}}}
```

`grade` is the verdict and `tag` is the finest point the narrowing reached; they are separate because `tone/dark` is the same string whether the voice is shippable or unrecognisable. The strings in `answers` are what the listener actually saw, in the language they saw it in, so a tag can be checked against the question it came from.

**A note is `schema_version: 2` and names the recording it is about.** `evaluation` is the comparison it was taken in and what it judged; `evidence` is the recording's identity, read from the served manifest rather than from the page:

```json
{"schema_version": 2,
 "evaluation": {"comparison_id": "gm_gs_product", "scope": "product", "judged_source": "model",
                "oracle_source": "gm027", "comparison_status": "matched", "blind": false},
 "evidence": {"set_generation": "9f2c…", "take": "riff", "request_id": "…", "asset_id": "…",
              "build_id": "…", "path_digest": "…", "completeness": "complete", "rig_evidence": "inferred"}}
```

The page posts only which generation, take and source it was listening to. The server checks that claim against the set's current `manifest.json` and fills every identity from it; `scope` and `comparison_status` are the manifest's too. A claim the manifest no longer holds — the set was rendered again, or the take or version is gone — is answered `409` with `{"error": "stale", "reason": …}` and nothing is written; the page keeps the typed text and offers to re-read the set. `completeness` is `complete`, `incomplete` or `unrecorded` (no path record: an older page, or a render made without a tuning build). `path_digest` and `rig_evidence` appear only where there is one. A note sent with `attach what is sounding right now` off names no recording and is stored with `evidence: null`. A body without `schema_version` is stored as before.

The scratch root is untracked, which is the same reasoning as the renders themselves: a note is taken against renders that cannot be redistributed, and a note whose subject no longer exists is worse than no note.

## Reading the notes back

```sh
python3 tools/audition/heard.py                 # every voice with notes, newest first
python3 tools/audition/heard.py p040-violin     # one voice, in full
python3 tools/audition/heard.py --grade broken  # only the verdict that means a mechanism is missing
python3 tools/audition/heard.py --json
```

A note is dated and the voice under it moves, so each is checked against when that voice's patch last changed in `tools/bank-versions.json`: one taken before that describes a render which is no longer in the tree, and is marked. **A mark does not say the change answered it** — nothing here knows that — it says listen again before acting. The headline verdict per voice is therefore the worst one still standing rather than the worst ever recorded, and a voice whose every note predates its last move reports that instead of a finding.

**A kit is dated per drum note rather than as a kit**, because that is how it is versioned: the log records which strike the note was taken on and which notes that strike held, so a verdict on the snare is attributed to `d038` and says nothing about the hi-hat in the same kit. A strike holding several notes — a flam, a fill — is dated by the newest of them, since one drum moving under it is enough to make the description stale.

A page built without a tuning build names no patch, so its notes cannot be dated at all; those are never marked, and unmarked means *nothing known* rather than *current*.

## Addressing one render

Every set, take and version has an address, and the page rewrites it as it is navigated:

```
http://127.0.0.1:8730/#piano-body/single-c4/E_strike?c=gm_gs_product
http://127.0.0.1:8730/?set=piano-body&take=single-c4&v=E_strike&c=gm_gs_product
```

`c` is the selected comparison, written on a page that defines comparisons, so a link opens on the same one.

Either form opens on exactly that render, and an address arriving at a page already open on the bank switches it to the listening surface — it names a render and is therefore a request to listen to it. The fragment is what the page writes back. `serve.py` prints the per-set form for each set it finds. `copy what I hear` puts the whole set of conditions, and a link that reproduces them, on the clipboard.

The version is left out of the address in blind mode, along with the path and the label: an address bar is visible, and hiding the name is the whole point of that mode.

## The listening run

`run` in the header walks the bank one voice at a time and leaves only the ear to supply. Every choice the listening surface offers is made for you:

- **which voice** — the bank in `tools/voicematch/policy.json`'s working order: tier, then the `groups` inside a tier (acoustic piano, pipe organ, electric guitar, drums, electric bass, …), then number, every capital and kit before any variation. A voice leaves the run once it carries a verdict on the recording that ships now, by `heard.py`'s own freshness rule, and comes back by itself when it moves.
- **which take** — the musical one (`music`, or `groove` on a kit), since "is this the instrument" is answered by hearing it played. A page without one opens on its first take.
- **what it is set against** — the page's best-standing comparison, the same one the listening surface would select. The library side sounds first, looping; `tab` brings in the other side, and the pair above the transport shows which is sounding.
- **what is asked** — the same two-at-a-time questions as everywhere else, on the digit keys.

Three keys carry a whole session: `tab` to compare, `1` `2` `3` to answer, `enter` to send, which moves the run on. `N` skips a voice for this tab without a note.

**A page that trails the bank is rendered again before it is played.** Most pages on disk were rendered under an older bank, and a verdict on one describes a voice that no longer ships. So the server renders the voice in front of the run and the two behind it, one `make_audition.py` at a time at `nice 10`, with the tuning library under `build-tuning/` (`--lib` moves it) so the page records its bank and its notes can be dated. Each program is attempted once per server: a render that still does not come out current is played and the page says so, rather than being rendered again. Stopping the server stops the render in flight. Job logs land in `<scratch root>/wizard/`.

## Choosing what to listen to

`V`, or the control in the header. A native select over a hundred and eighty entries shows one at a time and says nothing but the name, so choosing what to open next meant already knowing the answer. Every row here carries the three facts that decide whether a voice is worth opening, and they are rendered by the same functions the bank view uses rather than a second set that can drift from them:

- **how far the calibration has got** — the stage bar and its number, the same rung the bank sorts by
- **whether anybody has listened** — a count of the notes in that voice's log, and its colour is the worst verdict among them. **Blank means nobody has**, which is most of the bank, and is the point: a list whose every row claims a status says nothing, while the handful carrying a number is where a session starts
- **the two claims the top of the ladder is gated on** — `res` that the structural residual was diagnosed, `ear` that somebody listened and said it is the instrument. Green is current, amber unverified because a shared unit moved, red stale because the voice itself moved under it. **No voice in this bank carries `ear`**, so an empty column there is the bank's own answer rather than a missing readout.

Typing filters over the name, the program number, the engine and the patch at once — a voice is looked for by number at least as often as by name. `↓` drops from the box into the rows, `enter` opens, `esc` closes. Both columns are on the bank's rows too.

## The bank view

`listen` in the header is one of two views. `bank` is the other: every GM program and GS variation the library voices, whatever has been rendered — the engine answering it, how far its calibration has got, and whether a reference has been captured for it at all.

Three bands, because one list of a hundred and eighty-eight rows only ever answers the question you were already on:

- **The masthead is the overview.** The totals, and the distribution across the six stages as a proportional bar with a countable chip per step. Every figure and every chip is also a filter, so "which ones have something unadopted" is one click rather than a search.
- **The toolbar narrows** by synthesis method, by whether a reference exists, by whether anything is unwritten, and by name, engine or patch. Sorting by stage puts the worked-on voices at the top; the GM family headings belong to address order and come off under any other sort.
- **The table lists, beside an inspector.** A row carries what fits on a line. The inspector carries what does not: the coverage denominator and which dimensions are excused or missing, which dimensions sit outside the references' own spread and by how much, every unadopted setting, and the rung this voice is on with the one move that would raise it. It is always on screen — it holds the ladder and the method legend when nothing is selected — so selecting a row never resizes the table beside it.

Absence is kept quiet and presence is not: most voices have no reference, and a hundred and eighty-four copies of the same word in a warning colour would bury the four that say something.

It reads `tools/voice-status.json`, which is committed and generated by `tools/voicematch/status.py`; the page drops the view rather than erroring when there is none, since this server is also usable against any directory of renders outside this repository. What the stages mean is [`tools/voicematch/docs/acceptance.md`](../voicematch/docs/acceptance.md); the stage names are translated for display and the generated prose beside them is not.

**A fresh clone opens on it.** There are no renders to listen to and the bank still says which voices exist and which need a reference, neither of which requires anything to have been rendered. Otherwise the view is whichever one the last session was left on — except behind an address.

The listening surface keeps a line of the same information in its header: the engine, the stage, and anything unadopted for the voice being heard. A page otherwise says what a voice sounds like and nothing about why it is open.

**Each row also says where the voice sits and what it is aimed at, in the listening band's words.** The map column is `GM`, `GS`, `GM2` or `kit`; the method column is `physical`, `FM` or `wave` beside the engine; the target column is `instrument` or `module` followed by the capture in the reference colour, in the warning colour where it is off target, or why there is none; the page column says whether the rendered page plays what ships (`current`, `old`, `unconfirmed`). The masthead counts each of these and every count is a filter, and the map is a segmented control beside the method. The inspector opens with the same five facts in full — map, method, target, the version that ships, and this page's ship state.

## Several sets, one server

Name more than one directory and the page gets a control to move between them. Each is a separate instrument or a separate experiment — a piano set and a harpsichord set have different takes and different references — so they stay separate sets rather than one long list, and one server serves them all.

A directory with a `manifest.json` is a set whatever it contains; one without is a set only if it holds no other set. That distinction matters because the default output directory is the parent of every named one, so the take directories of the set written there sit beside the other sets and match the same glob.

Name none and they are discovered under the scratch root the rest of the harness renders into — `.cache/voicematch/` here, or wherever `SONARE_VOICEMATCH_ROOT` points. None of it is committed. **A fresh clone has nothing there, and that is a supported state:** the reference side of a comparison is captured from a commercial plugin and cannot be redistributed, so anyone can render the model side and nobody can render the reference side without owning the plugin. A set holding one version of each take is therefore expected rather than broken — the page drops the comparison controls for it, plays instead, and asks how the sound is rather than how it compares. With no renders at all the page opens and says where to put some. Nothing here requires a reference to exist.

## What it shows

- **All versions overlaid** on the waveform, each in its role's colour, the active one solid and the rest dimmed, so a level or envelope difference is visible before it is audible.
- **A log-frequency spectrogram** of the active version, which is where an inharmonicity or a decay-rate difference shows itself as a shape rather than as a number. Its ramp is built from the sounding version's own role colour.
- **The path the sounding render took**, under the banner: the voice, the rig stages, the GS insertion unit with its type and realisation (a switched-off stage reads `bypassed`), and where the sends are taken. A pre-rig send is drawn as a branch off the voice. It is read from the version's `evidence.path` at the playhead — the first interval while stopped — and says when the path changes during the take. Where nothing was recorded it says why; the raw record is the tooltip. Blind mode shows only the comparison and whether it is matched.
- **Levels as captured.** Versions of a take are expected to be written at one shared gain so their level difference survives; `match the loudness of the versions` equalises them when that difference is in the way, and says how much gain it applied.

Everything that is set once and then left alone is behind `options`. What stays on the listening surface is what is being listened to, and what is being said about it.

## The transport

**Choosing a version sounds it.** A version button, `1`…`9`, the arrows, `tab` and the swap button all start the render they name if nothing is playing — the page exists to compare two sounds, and with the transport stopped every one of those controls changed a label and produced silence, so hearing the two sides cost three presses with a hunt for the play button in the middle. The one case that stays silent is restoring an address: a link opens a page, it does not start a sound in a tab nobody has looked at yet.

**A marked passage is what plays.** Drag across either picture to mark one and playback stays inside it, `loop` repeats it, `home` goes to its top, and the chip beside the clock says what it is and takes it off again. The rest of the take is dimmed rather than the passage being tinted, so what plays is what is lit. A click seeks; a click outside the passage is how you leave it, and one inside keeps it — dropping it on every click made a passage nobody could move around in. Dragging the playhead itself scrubs, silently, and playback resumes where it is let go.

**A pass ends at the top, not at the end.** Reaching the end of the passage rewinds to its start and releases the play button, so the next press means play rather than "rewind, then play". Turning loop on or off mid-pass does not interrupt the sound: the sources carry the loop and only the anchor the playhead is measured from has to move.

## Keys

`?` shows them on either view.

| key | |
|---|---|
| `space` | play / pause |
| `tab` | swap between the two sides of the comparison |
| `1`…`9`, `←` `→` | pick a version |
| `↑` `↓` | previous / next take |
| `home` | back to the top of the passage |
| `L` | loop |
| `M` | match loudness |
| `S` | restart on switch |
| `B` | blind |
| `R` | reveal this take, or reshuffle if already revealed |

In the listening run the digits answer the question on screen instead of picking a version:

| key | |
|---|---|
| `tab` | hear the other side |
| `1` `2` `3` | answer, `3` being "not sure" |
| `enter` | send, and go on to the next voice |
| `N` | skip this voice for now |

On the bank the rows are what is navigated, since nothing is sounding there:

| key | |
|---|---|
| `↑` `↓`, `J` `K` | move down the rows |
| `home` `end` | first, last |
| `enter` | listen to this voice, where a page has been rendered |
| `/` | find; `esc` leaves the box |

The digits count in the order the versions are shown, which is by role, not the order the manifest happens to list them in.

## Blind mode

**Blind mode** hides which version is which and shuffles them per take, so a judgement is a judgement rather than an expectation.

**Choosing is a separate act from switching, and not choosing is a result.** `this one` records the version sounding as the take's answer; `could not tell` records that the take could not be separated. Moving between versions decides nothing. The earlier behaviour — the pick following the selection — made A/B-ing into voting and left whichever version you happened to stop on standing as the answer, so a take nobody could separate still produced a pick. That matters because `heard.py` files a blind tally as *what the ear actually separated*, kept deliberately apart from a sighted preference: indifference counted as discrimination is the one thing that reading cannot survive.

**A blind run is one question, so it is run on the path that ships.** A candidate rendered again with the rig cleared is the same candidate, and a tally taken across both paths counts a vote for a setting as a vote for a path. Those renders stay on the page and are not in the draw.

Picks live in this browser's local storage, keyed by the set, its `set_generation` and the comparison. Picks held under another generation, or under a key written before generations or comparisons, are counted under *earlier generation* and never enter the current tally. Each answer records its take, the versions in the draw, `picked` or abstained, the comparison, the generation and when it was given, and the run is sent as `blind_answers` exactly as recorded, without the conditions in force when it is sent. `record this result` writes the tally, the per-take answers and the takes that could not be separated into the same log as every other note — a run is a result, not an impression, and it used to leave the page only through a download nobody remembered to make.

## The manifest

`manifest.json` in the served directory:

```json
{
  "title": "libsonare piano vs the sampled reference",
  "notes": "shown under the title",
  "sources": {
    "model":     { "label": "libsonare NativeSynth", "role": "model" },
    "grand-227": { "label": "227 cm concert grand, close", "role": "reference",
                   "detail": "the plugin it was captured from" }
  },
  "items": [
    {
      "id": "single-c4",
      "label": "Single note — C4, mf",
      "sub": "attack, free decay, damper",
      "group": "one note at a time",
      "tracks": { "model": "single-c4/model.wav", "grand-227": "single-c4/grand-227.wav" }
    }
  ]
}
```

`tracks` maps a source key to a path relative to the served directory; every key of every take gets its own switch button. Takes with the same `group` are listed under one heading. Nothing but `id` and `tracks` is required.

A source may also carry `title` and `desc`, a line per language, which is what the button says and what the banner explains it with — a key is an identifier and a row of nine identifiers is nine guesses. In this repository they are registered in `calibrations.json` and resolved when the page is served, so a page rendered before the fields existed carries today's words; see [`docs/acceptance.md`](../voicematch/docs/acceptance.md).

`group` at the top level, beside `title`, is the heading the set picker files this set under. It is optional, and a set that declares none stays in an ungrouped run at the top of the list — which is right for a handful of hand-assembled directories and no use at all once a whole instrument bank is being served.

**`role` is what the colours, the swap key and the take list's markers are built on**, so a manifest that declares it gets all of them and one that does not gets a single unlabelled row of buttons in a neutral colour. `model` is shown first and `reference` second. A source's `label` and `detail` are shown for whichever version is selected, in full — so they can say as much as they need to without a segmented button ellipsising the part that distinguishes them.

**A model source's `scope` says which boundary it stops at, and it is an axis rather than a choice.** `instrument` is a render taken with the bank's rig cleared and the GS sends at zero; `product` is the path that ships. References carry none. The switch gives each `(role, scope)` its own block, because the same setting heard at two boundaries is not two candidates: interleaved in one strip, three unrelated questions — which recording is the target, which boundary, which calibration candidate — became one list of eighteen that a pick could not be attributed to any of. A manifest written before `scope` marked the rig-cleared render `path: "direct"` or only by its `-di` key; `serve.py` reads that as `instrument` and every other model source as `product`.

**`comparisons` splits a page into the questions it can answer, and the selector in the switch row moves between them.** Each entry names its `scope`, the `model_sources` and `oracle_sources` it sets against each other, and a `status` (`matched`, `context_only`, `unverified` or `unavailable`) with its `reasons`. `instrument_di` sets the rig-cleared render against a direct-input recording; `gm_gs_product` sets the default playback against the slot's GM/GS reference. Which capture answers each is `references_by_scope` in `tools/voicematch/policy.json`, and a comparison with none is shown as `unavailable` rather than borrowing the other one's reference. The status is a display copy written by `boundary.assess` when the page is rendered; anything that needs a verdict derives it again. Blind mode runs only on a `matched` comparison and draws that comparison's two sides alone; picks are held, and feedback carries `comparison_id`, per comparison. A manifest without `comparisons` keeps one comparison, draws the product scope only, and refuses blind mode for a direct-input reference.

**The override string is deliberately not on the page.** A question put in the parameter's own vocabulary gets the parameter's own answer back, so `detail` carries why a setting exists and the knob names stay in the registry. Pages rendered before that have theirs taken off when they are served.

With no `manifest.json`, one is inferred from the layout: each subdirectory is a take and the audio files inside it are its versions.

Any format the browser decodes will play. 16-bit PCM WAV is the safe choice — a 32-bit float `WAVE_FORMAT_EXTENSIBLE` file, which is what most offline render tools write by default, is decoded by some browsers and not others.

## The page's own files

`serve.py`, `heard.py` and `wizard.py` (the listening run's queue and renderer) stay at the top, beside their tests. The page is `web/`, a React + TypeScript package built by Vite into `web/dist/`, which is what the server serves: `index.html` and the hashed bundles under `assets/`, by pattern, and nothing else.

- `src/api/` holds the zod schema of every shape that crosses from the server and of every note sent to it; a reply is parsed where it arrives, and a note is checked against its strict schema before it leaves, since the log keeps it.
- `src/state/` is the one store every region reads and the pure questions asked of it; `src/player/` is the transport, whose clock and audio graph stay outside the store because they move every frame.
- `src/listen/` is the listening surface (takes, the version switch, the banner, blind mode, the address, the conditions a note carries); `src/scope/` and `src/path/` draw the two pictures and the signal-path line; `src/feedback/` is the panel that takes a note and the question tree; `src/bank/` and `src/voice/` are the bank, the palette and the band saying which voice the page is about; `src/run/` is the listening run; `src/app/` wires the views, the keys and boot.
- `src/i18n/` is i18next over one table per language (`en.json`, `ja.json`, plus one file per region under `extra/`), found by file name: a language is listed, offered in the header and checked by the tests once its files exist, with no code naming it. Nothing outside the tables chooses by language: detection, persistence, fallback and plural forms are the library's (a counted string is `key_one` / `key_other`, spelled in whatever forms its language has), and text arriving in data per language is resolved in its order.
- `src/styles/` holds one stylesheet per region; the Japanese layout keys on `:lang(ja)`.

`yarn dev` serves the page with hot reload and forwards the server's routes to a `serve.py` on port 8730 (`AUDITION_SERVER` moves it). `yarn test` is the unit suite (Vitest, jsdom): the schemas, the store's questions, the transport against a recording stand-in for Web Audio, every component, the tables agreeing key for key, plural form for plural form and placeholder for placeholder, no source line branching on a language code, and every class a component writes having a rule. `yarn test:e2e` (`make test-audition-e2e`) runs the built page in Chrome against a real `serve.py` over synthetic sets, with the scratch root moved to a temp directory so no listener's log is touched.

## In this repository

`tools/voicematch/make_audition.py` writes a manifest of this shape: the same phrases rendered through libsonare and through a reference plugin, with one shared gain per take. What it renders is named as a GM program, a variation bank or a drum kit, and the library's own voice list is the index:

```sh
uv run --locked --project bindings/python python \
    tools/voicematch/make_audition.py --program 6
```

One subdirectory per voice is written under `.cache/voicematch/audition/`, which is the scratch root, which is what lets `serve.py` find them with no argument.

Reference audio depends on the local capture and the take. Use `--model-only` to listen without a reference plugin. See `make_audition.py --help` for the available sources and variants.

## Comparing a phrase before and after a change

Render the two settings and their reference together in one audition set. For example, if the model is the new setting and the old setting was rendered with `--variant previous=...`, run this from the repository root.

```sh
uv run --locked --project bindings/python python tools/audition/phrase_distance.py \
    "$audition_dir" --before previous --after model --json
```

Pass several directories or their parent to compare sets in one run. Omit `--json` for a summary with skip reasons. Each set is scored separately. With more than one set, the JSON groups results under `sets` and reports incompatible sets under `skipped_sets`. The command exits with status 2 if no take can be scored.

Choose both model sources from the same comparison in the manifest. For a direct-input recording, use the direct renders (for example, `--before previous-di --after model-di`). When the same dry renders serve both comparisons, select `--comparison instrument_di` to compare them with the direct recording. Use `--reference` to choose among recordings listed for that comparison. Check the reported comparison status and reasons before interpreting the score. A contextual or unverified reference can still yield a number.

The comparison measures the distribution of energy across third-octave bands in each frame. It normalizes each frame to remove overall gain, then takes the median Hellinger distance to the reference over frames where the reference is active. Zero means the band proportions match. A negative change means the second setting is closer. Review the skipped takes alongside the scores.

When a reference continues ringing after a model has stopped, the median distance can reach 1 even when the two attacks sound alike. Check `common_spectrum` alongside the full score. Its `frames` count includes only reference-active frames where the baseline and **every** selected candidate are above −40 dB relative to their own peak frame in the take. The report pools these frames across takes for the set median. With no overlap the count is zero and the distances are null.

Keep the same candidates when comparing these medians. Adding a short-lived candidate can change which frames count for everyone. Ranking still uses the full score, so a shorter release cannot hide behind a good match at the onset.

The separate `envelope_mae_db` result measures how closely the volume rises and falls. Over the full reference-active interval, it sets each track's peak in that take to 0 dB and averages the absolute level differences from the reference. A render that dies early still contributes to the error. The report counts frames floored at −60 dB. The set mean gives each active frame equal weight, so longer takes contribute more.

Listen to the attacks and releases and compare the original levels on the page. Both scores remove overall gain, and the reference activity threshold can omit a lingering tail. This diagnostic does not update a gate, fit, or listening verdict.

### Comparing several candidates on the same takes

The two slap bass programs have experimental settings in `tools/voicematch/calibrations.json`. Render both with a tuning build and the local reference captures. Use a fresh directory for the comparison.

```sh
audition_dir=$(mktemp -d)
uv run --locked --project bindings/python python tools/voicematch/make_audition.py \
    --lib "$tuning_library" --programs 36,37 --banks 0 --calibrations --out "$audition_dir"
uv run --locked --project bindings/python python tools/audition/phrase_distance.py \
    "$audition_dir" --before model --after contact --after round --rank-by envelope
```

Repeat `--after` for each candidate in the same manifest comparison. If any selected track is missing, unreadable or on a different sample grid, every candidate skips that take. The baseline and reference spectra are computed once per take. Each set's JSON contains a `variants` array ordered by spectral distance, with envelope error breaking ties. Use `--rank-by envelope` to reverse the priority. The final tie-breaker is the source key. A single `--after` retains the original pair report.

In the text report, each ranked candidate lists the take with the largest increase in spectral distance and the take with the largest increase in envelope error. These can be different takes. An increase that rounds to zero is omitted. Use the take names to replay passages that got worse even when the overall score improved. The JSON report gives the individual changes in each variant's `scored_takes`.

Both candidates inherit each program's stock gain. Listen at matched levels for the string tone and at original levels for mix balance. Check the note-off measurements separately before considering a bank change.

### Screening a family of instruments

Use `--take-set plucked` to play strums, repeated notes and arpeggios across the five guitars. Omitting the option keeps each voice's usual takes. Choose a fresh output directory so the original pages stay available. A drum take set requires a kit, and a melodic set requires a melodic voice.

```sh
audition_dir=$(mktemp -d)
uv run --locked --project bindings/python python tools/voicematch/make_audition.py \
    --lib "$tuning_library" --programs 24-28 --banks 0 --take-set plucked \
    --calibrations --out "$audition_dir"
uv run --locked --project bindings/python python tools/audition/phrase_distance.py \
    "$audition_dir" --all-variants --json > "$audition_dir/scores.json"
```

`--all-variants` reads each v2 manifest's comparisons. Within each comparison it scores the candidate model tracks against the listed baseline (`model` or `model-di`) and reports each reference separately. The JSON always includes `sets`, with a `variants` array per result, and `skipped_sets`. A guitar can have a usable direct recording and no reference for its amplified output. Check both arrays.

For a shorter listening session, add `--only single-mid,strum,repeated-note,muted-stroke` to the render command. The clean reference switches articulations at extreme velocities, so inspect the dynamics take separately when judging ordinary plucks.

### Checking a drum kit in a groove

The `kick`, `snare`, `electric-snare` and `closed-hat` takes each play four strikes at velocities 48, 80, 100 and 120. Compare the kick, acoustic snare and hats in `groove` and `break`. The latter adds offbeat kicks, quiet snare notes and an open hat followed by a closed one. Keep `hh-choke`, `hh-sixteenths` and `snare-flam` in the comparison to catch changes between closely spaced hits.

Use `crash-ring` to compare keys 49 and 57 at velocity 100 with a three-second gate. The 50 ms notes in `cymbal-wash` can damp a reference early, so use that take for the initial attack and the longer take for the balance of the tails. In `ride-pattern`, listen for a low pitched ring building up beneath the eighth notes. Each ride plays two groups of four strokes with the accent on the first beat. Compare the short hits in `cymbal-ride` with the three-second notes in `ride-ring`.

Compare `kick` with `kick-ring` at velocities 48, 80 and 100. The longer gate lets the low end decay without an early note-off. The final strikes differ in velocity (120 and 127). Use `backbeat` to hear the same kick and snare pattern as `ride-groove` without cymbals. The [standard kick comparison](../voicematch/docs/kick-contact.md) includes an override for the previous voicing.

In `ride-groove` the kick and snare repeat the same bar at 120 bpm. The closed hat switches to ride 51 at 2.3 seconds, keeping the same accents. Listen for the snare backbeat under the ride. Compare the bars at a shared gain so a louder ride cannot hide a weaker backbeat.

Use `hh-held` to compare three identical open strikes. The first rings alone. After 500 ms the second meets a closed stick strike and the third meets the pedal. The open note stays held across each closure so its own note-off cannot hide a failed choke. Listen to the pedal alone in `hh-pedal` before judging the combined sound.

Check the reference itself on `hh-held`. Some renders let the open hat ring through both closures. When that happens, use this take to check that the model actually cuts the ring. Matching the reference envelope on this take would reward a missing choke. Use `hh-pedal` to compare the pedal envelope.

Compare `side-stick` and `hand-clap` with `side-stick-ring` and `hand-clap-ring`. The first three hits share velocities 48, 80 and 100. The gate changes from 50 to 700 ms. Listen for a reference that cuts the clap short on note-off. The model plays the whole one-shot for either gate. The last hits use velocities 120 and 127 respectively. In `side-stick-groove` and `hand-clap-groove`, the same kick and closed hat play under keys 37 and 39. Listen for the short stick click and the spread of the clap across the beat. The [side stick and clap comparison](../voicematch/docs/side-stick-clap.md) includes the previous settings and the timing of both backbeats.

For paired percussion, replace the example's take list with `--only bongo-pair,conga-pair,timbale-pair,agogo-pair,wood-block-pair` and omit the kick and snare variant. Each take plays all its keys at velocity 64, then 100, then 120. Keep the gain shared within a take to hear the balance between keys. The congas play muted high, open high and low. The other takes alternate high and low.

For the timbales, compare `high-timbale` and `low-timbale` at four velocities. Listen for the pitch of the low drum in `timbale-pair`, then check how much of each strike carries into the next in `timbale-roll`. The [timbale comparison](../voicematch/docs/timbales.md) includes the previous settings.

For the congas, play `mute-high-conga`, `open-high-conga` and `low-conga` separately. Check their relative pitch in `conga-pair`, then play `conga-roll` to hear the open tones between muted strikes. The [conga comparison](../voicematch/docs/congas.md) includes the previous settings.

For the bongos, compare `high-bongo` and `low-bongo` at four velocities, then play `bongo-pair` and `bongo-roll`. The roll uses the same accents and 125 ms spacing as `wood-block-roll`. Listen for the pitch of the low drum after the strike. The [bongo comparison](../voicematch/docs/bongos.md) includes the previous settings.

On the agogos, listen for the lower bell ringing into the next high strike. Use `high-wood-block` and `low-wood-block` to isolate each knock, then `wood-block-pair` to check whether the tail masks the other block. Repeat the check with `wood-block-roll` for alternating sixteenths at 120 BPM. The [wood block comparison](../voicematch/docs/wood-blocks.md) includes the previous settings.

Compare `electric-groove` with `groove` at the same gain. Only the snare key changes, from 40 to 38. Listen for the crack under the closed hat, then use `electric-snare` and `electric-snare-ring` to isolate the attack and decay. The [electric snare comparison](../voicematch/docs/electric-snare.md) includes the previous settings.

Compare `snare` and `snare-ring` at the first three velocities. The first sends note-off after 50 ms, which can damp the reference. The second holds each note for 700 ms so you can hear the wires decay, then ends with a maximum-velocity strike.

```sh
kit_dir=$(mktemp -d)
uv run --locked --project bindings/python python tools/voicematch/make_audition.py \
    --lib "$tuning_library" --kits 0 --timbres t0 \
    --only kick,kick-ring,side-stick,hand-clap,side-stick-ring,hand-clap-ring,side-stick-groove,hand-clap-groove,snare,electric-snare,electric-snare-ring,electric-groove,snare-ring,closed-hat,backbeat,ride-groove,break,groove,hh-choke,hh-held,hh-pedal,hh-sixteenths,snare-flam \
    --variant shorter=d036.percussion.mode_decay_s=0.22,d038.percussion.mode_decay_s=0.45,d042.percussion.noise_decay_ms=18 \
    --out "$kit_dir"
uv run --locked --project bindings/python python tools/audition/phrase_distance.py \
    "$kit_dir" --all-variants
```

### Does the change hold across references?

The clean guitar can play the same pitch on different strings. Render two shorter damping times against the stock setting on both fingerings. Explicit string settings give this comparison direct audio even when all registered candidates change only the amp.

```sh
clean_dir=$(mktemp -d)
uv run --locked --project bindings/python python tools/voicematch/make_audition.py \
    --lib "$tuning_library" --programs 27 --banks 0 --take-set plucked \
    --variant short=clean_guitar.ks.release_damp_s=0.08 \
    --variant middle=clean_guitar.ks.release_damp_s=0.2 --out "$clean_dir"
uv run --locked --project bindings/python python tools/audition/phrase_distance.py \
    "$clean_dir/p027-electric-guitar-clean" --all-variants \
    --comparison instrument_di --across-references --json
```

Read `reference_summaries` alongside the individual reports in `sets`. Each comparison keeps its own baseline and list of references. The ranking uses the largest spectral change across those references, then the largest envelope change. With `--rank-by envelope` the order of the two criteria reverses. A negative worst change means every reference improved on that measure. The first candidate can still be worse than the baseline.

Check coverage first. A missing recording, an unmatched comparison, a skipped take or an empty common interval can leave the summary incomplete. Use the individual reports to find the gap. To isolate the low-string recording, replace `--across-references` with `--reference low_string`.
