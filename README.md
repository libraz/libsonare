# libsonare

[![CI](https://img.shields.io/github/actions/workflow/status/libraz/libsonare/ci.yml?branch=main&label=CI)](https://github.com/libraz/libsonare/actions)
[![npm](https://img.shields.io/npm/v/@libraz/libsonare)](https://www.npmjs.com/package/@libraz/libsonare)
[![PyPI](https://img.shields.io/pypi/v/libsonare)](https://pypi.org/project/libsonare/)
[![codecov](https://codecov.io/gh/libraz/libsonare/branch/main/graph/badge.svg)](https://codecov.io/gh/libraz/libsonare)
[![License](https://img.shields.io/badge/license-Apache--2.0-blue)](https://github.com/libraz/libsonare/blob/main/LICENSE)
[![C++17](https://img.shields.io/badge/C%2B%2B-17-blue?logo=c%2B%2B)](https://en.cppreference.com/w/cpp/17)
[![Platform](https://img.shields.io/badge/platform-Linux%20%7C%20macOS%20%7C%20WebAssembly-lightgrey)](https://github.com/libraz/libsonare)
[![Docs](https://img.shields.io/badge/docs-libsonare.libraz.net-2563eb)](https://libsonare.libraz.net)

**libsonare turns audio into data and data back into audio.** Load a song to get its BPM, key, chords, and structure. Master and mix it to broadcast loudness, turn MIDI into sound with built-in instruments, or build a DAW. C++, Python, Node.js, and the browser share the same engine. Optional codec support can add runtime dependencies to the C++ core. The Python package depends on NumPy. There is no GPL/AGPL code or model weights.

📖 **[Documentation](https://libsonare.libraz.net)** &nbsp;·&nbsp; 🎧 **[Browser-local demos](https://libsonare.libraz.net/demos)** &nbsp;·&nbsp; **[Getting started](https://libsonare.libraz.net/docs/getting-started)**

## sonare studio

**[sonare studio](https://sonare-studio.libraz.net)** is a browser-based DAW whose audio runs on the libsonare WASM engine: multi-track playback, instruments, mixer, mastering, and audio export, all client-side. Its music theory and composition features come from [`@libraz/libcantus`](https://github.com/libraz/libcantus), and score rendering from a separate library. It is a hosted live demo that exercises the engine end to end, not a production product. Source: [libraz/sonare-studio](https://github.com/libraz/sonare-studio).

## What's inside

- **Analysis** — BPM, key, chords, beats, sections and which of them repeat, pitch, tuning, loudness (EBU R128), and room acoustics; defaults match librosa where they overlap, and CI checks them against librosa reference values. [Analysis](https://libsonare.libraz.net/docs/analysis)
- **Stems and transcription** — split a mix into stems with `decomposeStems`, and transcribe audio to MIDI with `transcribe`, which has a `singing` model that keeps vibrato and intonation drift inside one note. [Source separation](https://libsonare.libraz.net/docs/analysis#source-separation) · [Audio to notes](https://libsonare.libraz.net/docs/audio-to-notes) · [CLI `transcribe`](https://libsonare.libraz.net/docs/cli-examples)
- **Mastering** — Named DSP processors (EQ, dynamics, multiband, stereo, saturation, repair, maximizer, reference matching), restoration presets (vinyl, tape hiss, field recording, voice memo, shellac 78), and repair that works on audio of any channel count. [Mastering processors](https://libsonare.libraz.net/docs/mastering-processors) · [Mastering assistant](https://libsonare.libraz.net/docs/mastering-assistant) · [Audio repair](https://libsonare.libraz.net/docs/audio-repair)
- **Mixing and routing** — channel strips, buses, sends, bus-to-bus routing, track- or bus-keyed sidechains, scene presets, and an optional assistant that suggests a mixer scene. [Mixing](https://libsonare.libraz.net/docs/mixing) · [Realtime engine](https://libsonare.libraz.net/docs/realtime-engine) · [Mixing assistant](https://libsonare.libraz.net/docs/mixing-assistant)
- **Editing and creative FX** — time stretch, pitch shift, pitch correction (including auto-tune to a detected key), voice change, reverbs, modulation, delay, and amp sim. [Editing DSP](https://libsonare.libraz.net/docs/editing-dsp) · [Spectral editing](https://libsonare.libraz.net/docs/spectral-editing)
- **Note editing and takes** — edit notes of monophonic and polyphonic takes, align a take to a reference (`alignTakeToReference`), tune it to a MIDI melody (`tune-to-midi`), and edit vocal takes offline with undo/redo (`createVocalEditSession`). [MIDI editing](https://libsonare.libraz.net/docs/project-editing-midi) · [Takes](https://libsonare.libraz.net/docs/recording-and-takes)
- **Room acoustics** — synthesize, estimate, and morph room impulse responses, in stereo too. [Acoustic analysis](https://libsonare.libraz.net/docs/acoustic-analysis)
- **Built-in instruments** — a NativeSynth with 18 synthesis engines, one of them a singing voice, and a GM/GS fallback covering all 128 programs, with a selectable rig per part (`setPartRig`). The acoustic piano is calibrated; the other physical-model voices are still being tuned and will change in 2.0.x patch releases. [NativeSynth](https://libsonare.libraz.net/docs/native-synth) · [Physical models](https://libsonare.libraz.net/docs/physical-models)
- **GS and SoundFont** — GS SysEx reception, two realisations of the GS insertion effects (modern and classic), and a GS-compatible 16-part SF2 player for host-supplied SoundFonts. The `effects.gsEfx` insert applies either realisation to audio tracks and buses. [GM/GS](https://libsonare.libraz.net/docs/gm-gs) · [SoundFont player](https://libsonare.libraz.net/docs/soundfont-player)
- **Headless DAW runtime** — projects with audio and MIDI tracks, takes, warp, MIDI 1.0/2.0 sequencing, SMF I/O, offline bounce, and compilation into a timeline the realtime engine plays (`compile({ withTimeline: true })`). [Project editing](https://libsonare.libraz.net/docs/project-editing)
- **Realtime engine** — allocation-free playback, streaming, live MIDI 1.0/2.0 input, lock-free automation, recording, and a voice changer (low-latency pitch shifting, auto pitch and robot, scale harmony, MIDI note input, a channel vocoder with an internal or external carrier, megaphone, radio, chorus and strobe character, echo and tempo delay) that also runs as an insert, in the browser through an AudioWorklet too. [Realtime engine](https://libsonare.libraz.net/docs/realtime-engine) · [MIDI input](https://libsonare.libraz.net/docs/midi-input)
- **Playback renderer** — channel conversion, loudness matching, bass management, and HRTF binaural rendering for headphones and speakers. [Playback](https://libsonare.libraz.net/docs/playback)
- **Parameter descriptors** — `capabilityCatalog()`, `synthEngineParamInfo` and `synthPatchParamInfo` provide defaults and applicable ranges, units, display scales and conditions. Patch enum descriptors list accepted tokens and their default. [Build controls from descriptors](https://libsonare.libraz.net/docs/use-cases/parameter-controls)
- **C++ package** — the C++ library installs as a CMake package (`find_package(sonare)`). The compatibility guarantee covers the C ABI, Node.js, WASM, Python and both command-line tools; the C++ API can change source compatibility with each release. [C++ API](https://libsonare.libraz.net/docs/cpp-api)

## Installation

```bash
npm install @libraz/libsonare   # JavaScript / TypeScript (WASM, takes Float32Array)
pip install libsonare            # Python (built-in WAV and MP3 decoding, and WAV encoding)
```

[`@libraz/libsonare-native`](bindings/node/) is not published to npm; clone this repository and use it as a local dependency. See [Installation](https://libsonare.libraz.net/docs/installation) for formats, FFmpeg, and the runtime choice. Each binding checks the native module's ABI version on load and refuses a mismatch (`AbiMismatch`).

## Quick start

### JavaScript / TypeScript (WASM)

```typescript
import { Audio, init } from '@libraz/libsonare';

await init();

const bytes = new Uint8Array(await file.arrayBuffer());
const audio = await Audio.fromMemoryWithBrowserFallback(bytes);
const result = audio.analyze(); // BPM, key, chords, sections, ...
console.log(result.key.name);
```

→ [JavaScript API](https://libsonare.libraz.net/docs/js-api) · [Browser / WASM](https://libsonare.libraz.net/docs/wasm)

### Python

```python
import libsonare

audio = libsonare.Audio.from_file("song.mp3")
print(f"BPM: {audio.detect_bpm()}, Key: {audio.detect_key()}")

result = audio.mastering_normalize_loudness(target_lufs=-14.0, ceiling_dbtp=-1.0)
print(f"{result.input_lufs:.1f} LUFS → {result.output_lufs:.1f} LUFS")
```

The `sonare` command-line tool ships with the Python package; the native CLI is `sonare-cli`. → [Python API](https://libsonare.libraz.net/docs/python-api) · [CLI](https://libsonare.libraz.net/docs/cli)

### C++

```cmake
find_package(sonare REQUIRED)
target_link_libraries(app PRIVATE sonare::sonare)
```

```cpp
#include <iostream>

#include "sonare.h"

int main() {
  auto audio = sonare::Audio::from_file("music.mp3");
  auto result = sonare::MusicAnalyzer(audio).analyze();
  std::cout << "BPM: " << result.bpm
            << ", Key: " << result.key.to_string() << '\n';
}
```

→ [C++ API](https://libsonare.libraz.net/docs/cpp-api)

## Build from source

```bash
make build && make test   # native
make wasm                  # WebAssembly
make release               # optimized native build
```

Build options (`BUILD_MASTERING`, `BUILD_MIXING`, `BUILD_MIXING_ASSISTANT`, FFmpeg) are covered in [Architecture](https://libsonare.libraz.net/docs/architecture).

## Documentation

Full docs and browser-local demos live at **[libsonare.libraz.net](https://libsonare.libraz.net)**.

- **Learn** — [Introduction](https://libsonare.libraz.net/docs/introduction) · [Getting started](https://libsonare.libraz.net/docs/getting-started) · [Installation](https://libsonare.libraz.net/docs/installation) · [Examples](https://libsonare.libraz.net/docs/examples)
- **API by runtime** — [Browser / WASM](https://libsonare.libraz.net/docs/wasm) · [JavaScript](https://libsonare.libraz.net/docs/js-api) · [Python](https://libsonare.libraz.net/docs/python-api) · [Node.js native](https://libsonare.libraz.net/docs/native-bindings) · [C++](https://libsonare.libraz.net/docs/cpp-api) · [CLI](https://libsonare.libraz.net/docs/cli)
- **Details** — [Architecture](https://libsonare.libraz.net/docs/architecture) · [librosa compatibility](https://libsonare.libraz.net/docs/librosa-compatibility) · [Benchmarks](https://libsonare.libraz.net/docs/benchmarks) · [Glossary](https://libsonare.libraz.net/docs/glossary)

Every runtime calls the same C++17 DSP core, but each API surface is hand-written and not identical; see [Binding parity](https://libsonare.libraz.net/docs/binding-parity) and the generated [runtime capability matrix](tools/parity/surface-coverage.md).

## Non-goals

libsonare is the headless engine, not an application. It does not include a UI or DAW workflow, VST/CLAP plugin hosting, a cross-platform real-time I/O abstraction, bundled sample data, or deep-learning models. Windows is not supported; use Linux, macOS, WebAssembly, or WSL2. Note-level composition belongs to the separate [`@libraz/libcantus`](https://github.com/libraz/libcantus). See [Architecture](https://libsonare.libraz.net/docs/architecture#non-goals) for the rationale.

## License

[Apache-2.0](LICENSE)
