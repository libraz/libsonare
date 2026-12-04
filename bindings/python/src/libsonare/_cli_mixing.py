"""Mixer scene and channel-strip commands for the Python command-line interface.

The scene commands hand a whole multi-track mix to the assistant and print the
scene it proposes; ``mix`` and ``mix-strip`` render one. They are a family of
their own rather than a corner of mastering because a scene describes several
tracks' relationship, where a mastering chain describes one finished stereo
program.
"""

from __future__ import annotations

import argparse
import ctypes
import json
import os
import sys
from typing import Any

import numpy as np

from ._cli_common import (
    _CLI_HOST_CHUNK_FRAMES,
    _STANDARD_STREAM_PREDICATE,
    _atomic_wav_writer,
    _atomic_write_bytes,
    _audio_array,
    _cli_key_refusal,
    _cli_key_subjects,
    _cli_token,
    _cli_unknown_key,
    _fmt_optional,
    _json_key_to_snake_case,
    _library_token,
    _load_channels_or_downmix,
    _note_output_fit,
    _OutputFit,
    _params_keys,
    _parse_kv_params,
    _PcmQuantizer,
    _read_cli_input_text,
    _resample,
    _strict_json_dumps,
    _write_channel_output,
    _write_wav_stereo_frames,
)
from ._cli_inventory import _cli_domain, _cli_scalar_type, _token_of
from ._cli_options import (
    SharedParsers,
    _c_int,
    _ContractArgumentParser,
    _finite_float,
    _library_catalog,
    _NumericTextError,
    _option_supplied,
    _read_number_text,
    _tempo_bpm,
)
from ._cli_utilities import _MAX_GENERATOR_SAMPLE_RATE, _MIN_GENERATOR_SAMPLE_RATE
from ._errors import ErrorCode
from ._result_records import _result_to_json_dict
from ._runtime import _check, _get_lib, _render_as_given, _to_c_int, _to_c_size_t
from .mixing_assistant import _MIXING_ASSISTANT_BAG


def _mix_assistant_options(params: dict[str, float]) -> dict[str, Any]:
    """Map ``suggest-mix --params`` keys onto ``mixing_assistant_suggest`` keywords.

    Boolean and integer options are converted from their numeric argv values.
    Zero tempo selects the transport fallback, represented by an absent keyword.
    """
    from .mixing_assistant import _INTEGER_PARAMS

    options: dict[str, Any] = {}
    for key, value in params.items():
        name = _json_key_to_snake_case(key)
        if name.startswith("enable_"):
            options[name] = value != 0.0
        elif name == "tempo_bpm" and value == 0.0:
            continue
        elif name in _INTEGER_PARAMS and value.is_integer():
            options[name] = int(value)
        else:
            options[name] = value
    return options


def _mix_assistant_value_refusal(key: str, value: float) -> str | None:
    """The library's refusal of one ``suggest-mix --params`` entry, or None.

    The assistant's own parameter reader decides, reached through a call with no
    tracks, so the command line restates no domain and refuses in the native
    command's words.
    """
    from ._mastering_offline import _mastering_params

    lib = _get_lib()
    params, param_count = _mastering_params({key: value})
    result = ctypes.c_char_p()
    # No tracks: the call stops after the parameter reader, at no particular rate.
    with _cli_key_subjects("--params", (key,), bag_entry=_MIXING_ASSISTANT_BAG):
        rc = lib.sonare_mixing_assistant_suggest(
            None,
            None,
            None,
            None,
            None,
            None,
            0,
            _MIN_GENERATOR_SAMPLE_RATE,
            params,
            _to_c_size_t(param_count, "param_count"),
            ctypes.byref(result),
        )
        if result.value is not None:
            lib.sonare_free_string(result)
        if rc != ErrorCode.INVALID_PARAMETER:
            return None
        rendered = _render_as_given(lib, "params", None)
    if rendered is not None:
        return rendered[0]
    return (lib.sonare_last_error_message() or b"").decode("utf-8")


def _mix_assistant_config_refusal(
    sample_rate: int, entries: list[tuple[str, float | int | bool]]
) -> str | None:
    from ._mastering_offline import _mastering_param_items

    lib = _get_lib()
    params, param_count = _mastering_param_items(entries)
    with _cli_key_subjects(
        "--params",
        (key for key, _ in entries),
        extra={"sample_rate": "--sample-rate"},
        bag_entry=_MIXING_ASSISTANT_BAG,
    ):
        rc = lib.sonare_validate_mixing_assistant_config(
            _to_c_int(sample_rate, "sample_rate"), params, _to_c_size_t(param_count, "param_count")
        )
        if rc == ErrorCode.OK:
            return None
        if rc != ErrorCode.INVALID_PARAMETER:
            _check(rc, flattened="params")
        rendered = _render_as_given(lib, "params", None)
    if rendered is not None:
        return rendered[0]
    return (lib.sonare_last_error_message() or b"").decode("utf-8")


def mix_input_refusal(entries: list[str]) -> str | None:
    """The first malformed ``mix --input [ID=]WAV`` entry, or None; decided from argv alone."""
    for entry in entries:
        _, separator, path = entry.partition("=")
        if separator and entry.startswith("="):
            return f"--input strip id must not be empty: {entry}"
        if not (path if separator else entry):
            return f"--input requires a file path: {entry}"
        if (path if separator else entry) == "-":
            return f"argument --input: {_STANDARD_STREAM_PREDICATE}"
    return None


def suggest_mix_refusal(args: argparse.Namespace) -> str | None:
    """The first refusal of ``suggest-mix``'s inputs and ``--params``, or None.

    Everything here is decided from the command line alone, so it is refused before
    any track is decoded; the wording is the native command's.
    """
    from .mixing_assistant import _PARAM_KEYS

    if not args.input:
        return "suggest-mix requires at least one --input"
    for entry in args.input:
        track_id, separator, path = entry.partition("=")
        if not separator:
            path = entry
            track_id = os.path.splitext(os.path.basename(path))[0]
        if not track_id:
            return f"--input track id must not be empty: {entry}"
        if not path:
            return f"--input requires a file path: {entry}"
        if path == "-":
            return f"argument --input: {_STANDARD_STREAM_PREDICATE}"
    known = sorted(_PARAM_KEYS.values())
    # One entry per comma, as the native reader splits: a trailing comma adds none.
    items = args.params.split(",")
    if items[-1] == "":
        items.pop()
    explicit_rate = _option_supplied(args, "sample_rate")
    explicit_params: list[tuple[str, float | int | bool]] = []
    value_refusal = None
    for item in items:
        key, separator, text = item.partition("=")
        if not separator or not key or not text:
            return f"invalid parameter entry: '{item}' (expected key=value)"
        try:
            value = _read_number_text(text)
        except _NumericTextError:
            return _cli_key_refusal("--params", key, "must be a finite number")
        if key not in known:
            return _cli_unknown_key("--params", key, known)
        if explicit_rate:
            explicit_params.append((key, value))
        elif value_refusal is None:
            value_refusal = _mix_assistant_value_refusal(key, value)
    # The dedicated option and `--params tempoBpm=` reach one field, so naming both
    # is a contradiction rather than a precedence question.
    if args.tempo_bpm is not None and any(item.partition("=")[0] == "tempoBpm" for item in items):
        return "--tempo-bpm and --params tempoBpm= set the same value"
    if explicit_rate:
        return _mix_assistant_config_refusal(args.sample_rate, explicit_params)
    return value_refusal


def _mix_assistant_tracks(entries: list[str]) -> list[Any]:
    """Load each ``[ID=]WAV`` entry as one track at its own rate.

    A two-channel file is handed over as a stereo track rather than a downmix,
    because the assistant's image domain is the one thing that reads a track's
    two channels: it measures interchannel cancellation, width and mono risk, and
    on a folded copy of a stereo stem every one of those measurements describes a
    signal the caller never has. A mono file stays mono rather than being
    duplicated across both sides, which would present it to the same domain as a
    stereo track of zero width.
    """
    from .mixing_assistant import MixAssistantTrack

    tracks: list[Any] = []
    for entry in entries:
        track_id, separator, path = entry.partition("=")
        if not separator:
            # Bare path: the file's own name is the id the scene addresses it by.
            path = entry
            track_id = os.path.splitext(os.path.basename(path))[0]
        planes, track_rate = _load_channels_or_downmix(path)
        tracks.append(
            MixAssistantTrack(
                id=track_id, channels=list(planes), name=track_id, sample_rate=track_rate
            )
        )
    return tracks


def _tempo_bpm_arg(value: str) -> str | float:
    """``--tempo-bpm``: ``auto`` or a tempo greater than 0, refused at the flag otherwise."""
    if value.strip().lower() == "auto":
        return "auto"
    return _tempo_bpm(value)


# `auto` is not a number, so the tempo domain is published on the string option.
_cli_scalar_type(_tempo_bpm_arg, "string")
_cli_domain(_tempo_bpm_arg, minimum=0.0, exclusive_minimum=True)


def _resolve_tempo_bpm(raw: str | float, entries: list[str]) -> tuple[float | None, list[Any]]:
    """Read ``--tempo-bpm``, detecting it from the first track when asked to.

    ``auto`` measures the first ``--input`` rather than the whole set: a tempo is
    a property of the song, so every track shares one, and detecting it once on
    the track the caller listed first keeps which file was measured visible in
    the command instead of hidden in an averaging rule. It is measured on the
    track already loaded for the scene, folded to mono by the decoder's own
    stereo rule, so the file is decoded once. Returns the tempo (``None`` when
    none was found) and the tracks loaded to reach it.
    """
    import numpy as np

    from . import detect_bpm

    if raw != "auto":
        return float(raw), []
    tracks = _mix_assistant_tracks(entries[:1])
    first = tracks[0]
    if len(first.channels) == 1:
        mono = first.channels[0]
    else:
        # The decoder's stereo-to-mono fold, 0.5 * (L + R) in float32.
        left, right = first.channels
        mono = np.float32(0.5) * (
            np.asarray(left, dtype=np.float32) + np.asarray(right, dtype=np.float32)
        )
    return detect_bpm(mono, sample_rate=first.sample_rate), tracks


def cmd_suggest_mix(args: argparse.Namespace) -> int:
    from . import mixing_assistant_suggest

    tracks: list[Any] = []
    options = _mix_assistant_options(_parse_kv_params(args.params) if args.params else {})
    if args.tempo_bpm is not None:
        tempo_bpm, tracks = _resolve_tempo_bpm(args.tempo_bpm, args.input)
        # No tempo found leaves it unset, so the assistant takes its transport fallback.
        if tempo_bpm is not None:
            options["tempo_bpm"] = tempo_bpm
    tracks += _mix_assistant_tracks(args.input[len(tracks) :])
    keys = _params_keys(args.params) if args.params else ()
    with _cli_key_subjects(
        "--params",
        keys,
        extra={"sample_rate": "--sample-rate"} if _option_supplied(args, "sample-rate") else None,
        bag_entry=_MIXING_ASSISTANT_BAG,
    ):
        result = mixing_assistant_suggest(tracks, sample_rate=args.sample_rate, **options)
    if args.scene_out:
        # Written from the result already in hand rather than through a second
        # suggestion, which would re-run an STFT per track and every pairwise
        # pass to reach the same scene.
        _atomic_write_bytes(
            args.scene_out, (_strict_json_dumps(result.scene) + "\n").encode("utf-8")
        )
    # The scene keeps the scene schema's names, since `mix --scene` reads it back;
    # everything beside it is measurement output in snake_case.
    print(_strict_json_dumps(_result_to_json_dict(result)))
    return 0


def cmd_mixing_presets(args: argparse.Namespace) -> int:
    from . import mixing_scene_preset_names

    names = mixing_scene_preset_names()
    print(_strict_json_dumps({"presets": names}) if args.json else "\n".join(names))
    return 0


def cmd_mixing_preset(args: argparse.Namespace) -> int:
    from . import mixing_scene_preset

    # The declared argparse default is the only default: a second fallback here
    # would be a value the published contract does not name.
    print(_strict_json_dumps(mixing_scene_preset(args.preset), separators=(",", ":")))
    return 0


def _load_strip_pair(path: str, sample_rate: int) -> tuple[np.ndarray, np.ndarray]:
    """Load one file as the stereo pair a mixer strip processes.

    A strip is stereo, so a mono file is carried on both sides and a stereo one
    keeps its own two channels instead of being folded and duplicated, which
    threw away the image of every stereo stem fed to the mixer. A source with
    more channels than a strip has goes through the downmixing loader, which
    says so.
    """
    planes, in_sr = _load_channels_or_downmix(path)
    left = np.array(planes[0], dtype=np.float32)
    if len(planes) == 2:
        right = np.array(planes[1], dtype=np.float32)
        if in_sr != sample_rate:
            left = _resample(left, in_sr, sample_rate)
            right = _resample(right, in_sr, sample_rate)
        return left, right

    # The two sides of a mono strip must be independent mutable buffers, but
    # they share the one resampling result; stereo resamples each side independently.
    if in_sr != sample_rate:
        left = _resample(left, in_sr, sample_rate)
    return left, left.copy()


def _mix_strip_channels(
    entries: list[str], strip_ids: list[str], sample_rate: int
) -> tuple[list[np.ndarray], list[np.ndarray], int]:
    """Resolve ``--input`` entries onto the scene's strips, in strip order.

    Two spellings normalize here so the rest of the command sees one shape.
    Addressed by id — either an explicit ``ID=WAV`` or a bare path whose base
    name names a strip — a scene may carry strips no input feeds, which is what
    an assistant-suggested scene always looks like: its effect returns are fed
    by sends rather than by a file, and requiring a silent WAV for each of them
    made the suggestion unrenderable without one. Addressed positionally,
    every strip takes the input at its own index; it is kept
    because a built-in preset's strip ids are fixed vocabulary that a file on
    disk has no reason to match.

    A strip no entry names is fed silence rather than dropped: it may still
    carry an insert whose tail belongs in the mix.

    Returns the per-strip left and right buffers and their shared length. Inputs
    shorter than the longest are padded rather than the set being truncated to
    the shortest, which would delete a part that only enters late in the song.
    """
    resolved: dict[int, tuple[np.ndarray, np.ndarray]] = {}
    positional: list[tuple[np.ndarray, np.ndarray]] = []
    addressed = False
    index_of = {strip_id: index for index, strip_id in enumerate(strip_ids)}

    for entry in entries:
        track_id, separator, path = entry.partition("=")
        if not separator:
            path = entry
            track_id = os.path.splitext(os.path.basename(path))[0]

        pair = _load_strip_pair(path, sample_rate)

        target = index_of.get(track_id)
        if target is None:
            if separator:
                # An explicit id is an assertion about the scene, so a miss is
                # the caller's mistake rather than a reason to fall back.
                raise ValueError(
                    f"--input names strip {track_id!r}, which the scene does not have "
                    f"(strips: {', '.join(strip_ids)})"
                )
            positional.append(pair)
            continue
        if target in resolved:
            raise ValueError(f"--input names strip {track_id!r} more than once")
        addressed = True
        resolved[target] = pair

    if addressed and positional:
        raise ValueError(
            "--input entries must either all name a strip or all be positional; "
            f"{', '.join(sorted(strip_ids))} are the scene's strips"
        )
    if positional and len(positional) != len(strip_ids):
        raise ValueError(
            f"scene has {len(strip_ids)} strips but {len(positional)} inputs were given; "
            "name them as --input ID=WAV to feed only some of them"
        )
    for index, pair in enumerate(positional):
        resolved[index] = pair

    length = max((len(pair[0]) for pair in resolved.values()), default=0)

    def _padded(side: int) -> list[np.ndarray]:
        out: list[np.ndarray] = []
        for index in range(len(strip_ids)):
            buffer = resolved[index][side] if index in resolved else _audio_array([])
            out.append(np.pad(_audio_array(buffer), (0, length - len(buffer))))
        return out

    return _padded(0), _padded(1), length


def cmd_mix(args: argparse.Namespace) -> int:
    from . import Mixer, mixing_scene_preset

    # Resolve the scene JSON from either a file or a built-in preset.
    # The validator has settled that exactly one of the two is given.
    if args.scene is not None:
        scene_json = _read_cli_input_text(args.scene)
    else:
        scene_json = json.dumps(mixing_scene_preset(args.preset))

    mixer = Mixer.from_json(
        scene_json, sample_rate=args.sample_rate, max_block_size=_CLI_HOST_CHUNK_FRAMES
    )
    try:
        for warning in mixer.scene_warnings():
            print(f"warning: {warning}", file=sys.stderr)
        strip_count = mixer.strip_count

        rendered_samples = 0
        fit = _OutputFit()
        if args.input:
            # Each input WAV feeds one strip (mono inputs are duplicated to both
            # channels). Inputs that were captured at a different sample rate are
            # resampled to the mixer rate so a 44.1 kHz stem is not played back
            # fast at the 48 kHz default.
            strip_ids = [
                str(strip.get("id", "")) for strip in json.loads(scene_json).get("strips", [])
            ]
            # The ids are read from the scene text while the buffers are handed
            # to the compiled mixer, so a disagreement between the two would
            # misalign every strip silently rather than fail.
            if len(strip_ids) != strip_count:
                raise ValueError(
                    f"scene text declares {len(strip_ids)} strips but the mixer compiled "
                    f"{strip_count}"
                )
            left_channels, right_channels, length = _mix_strip_channels(
                args.input, strip_ids, args.sample_rate
            )
            mixer.compile()
            # The mixer reports its graph latency separately. Output begins at
            # sample zero without trimming so routing alignment is preserved.
            # tail_samples() is a property of the compiled graph, not of render
            # progress, so it is safe to read here to size the write up front.
            total_frames = (length or 0) + mixer.tail_samples
            with _atomic_wav_writer(args.output, 2, args.sample_rate, frames=total_frames) as wav:
                # Whether the stream is dithered depends on every sample of it, so
                # the blocks are held (as float32) until the render has finished.
                blocks: list[tuple[np.ndarray, np.ndarray]] = []
                for offset in range(0, length or 0, _CLI_HOST_CHUNK_FRAMES):
                    end = min(offset + _CLI_HOST_CHUNK_FRAMES, length or 0)
                    result = mixer.process_stereo(
                        [channel[offset:end] for channel in left_channels],
                        [channel[offset:end] for channel in right_channels],
                    )
                    blocks.append(
                        (np.asarray(result.left, np.float32), np.asarray(result.right, np.float32))
                    )
                    rendered_samples += len(result.left)

                tail_remaining = mixer.tail_samples
                while tail_remaining > 0:
                    count = min(tail_remaining, _CLI_HOST_CHUNK_FRAMES)
                    result = mixer.drain_tail_stereo(count)
                    blocks.append(
                        (np.asarray(result.left, np.float32), np.asarray(result.right, np.float32))
                    )
                    rendered_samples += len(result.left)
                    tail_remaining -= count

                # One gain over the whole render, taken before any block is quantized
                # so the dither decision sees the samples as they are written.
                for left_block, right_block in blocks:
                    fit.include(left_block).include(right_block)
                blocks = [(fit.apply(left), fit.apply(right)) for left, right in blocks]
                quantizer = _PcmQuantizer.for_stream(
                    16, 2, (plane for block in blocks for plane in block)
                )
                first_frame = 0
                for left_block, right_block in blocks:
                    _write_wav_stereo_frames(wav, left_block, right_block, quantizer, first_frame)
                    first_frame += min(len(left_block), len(right_block))
            _note_output_fit(fit)

        if args.json:
            payload: dict[str, object] = {
                "strip_count": strip_count,
                "sample_rate": args.sample_rate,
            }
            if args.input:
                payload["rendered_samples"] = rendered_samples
                payload["output"] = args.output
                payload["output_gain_db"] = fit.gain_db
            print(_strict_json_dumps(payload))
        else:
            print("  Mixer:")
            print(f"    Strips:      {strip_count}")
            print(f"    Sample rate: {args.sample_rate} Hz")
            if args.input:
                print(f"    Rendered:    {rendered_samples} samples (stereo)")
                print(f"    Wrote: {args.output}")
    finally:
        mixer.close()
    return 0


# The scene JSON's pan mode tokens; --pan-mode spells each in kebab-case.
_MIX_STRIP_PAN_MODES = ("balance", "stereoPan", "dualPan")


def _mix_strip_scene_json(pan_mode: str) -> str:
    """Build the one-strip-to-master scene this command renders through.

    The native front-end applies a bare channel strip to the buffer, which this
    surface has no facade for; a single strip routed straight to master with no
    inserts and no sends is the same signal path. Every field the strip carries
    is spelled out so the scene defaults cannot drift away from the bare strip's;
    the four level controls are neutral here and set through the mixer afterwards.
    """
    return json.dumps(
        {
            "version": 2,
            "buses": [{"id": "master", "role": "master", "inserts": []}],
            "connections": [{"source": "s", "destination": "master"}],
            "strips": [
                {
                    "id": "s",
                    "inputTrimDb": 0.0,
                    "faderDb": 0.0,
                    "pan": 0.0,
                    "panMode": pan_mode,
                    "panLaw": "const3Db",
                    "width": 1.0,
                    "channelDelaySamples": 0,
                    "dualPanLeft": -1,
                    "dualPanRight": 1,
                    "inserts": [],
                    "muted": False,
                    "polarityInvertLeft": False,
                    "polarityInvertRight": False,
                    "sends": [],
                    "soloSafe": False,
                    "soloed": False,
                    "vcaOffsetDb": 0,
                }
            ],
            "vcaGroups": [],
        }
    )


def cmd_mix_strip(args: argparse.Namespace) -> int:
    """Run one channel strip over a file and write the stereo result."""
    from . import Mixer

    width = float(getattr(args, "width", 1.0))
    input_trim_db = float(getattr(args, "input_trim_db", 0.0))
    fader_db = float(getattr(args, "fader_db", 0.0))
    pan = float(getattr(args, "pan", 0.0))
    planes, sample_rate = _load_channels_or_downmix(args.file)
    left = np.array(planes[0], dtype=np.float32)
    right = np.array(planes[1], dtype=np.float32) if len(planes) == 2 else left.copy()
    if len(planes) != 2 and width != 1.0:
        raise ValueError("--width requires a stereo input")

    pan_mode = _library_token(
        "--pan-mode", getattr(args, "pan_mode", "balance"), _MIX_STRIP_PAN_MODES
    )
    scene_json = _mix_strip_scene_json(pan_mode)

    # One block covering the whole file, as the native front-end does: the strip
    # is prepared for that block size and processed once.
    frames = len(left)
    mixer = Mixer.from_json(scene_json, sample_rate=sample_rate, max_block_size=max(frames, 1))
    try:
        # Setters refuse an out-of-domain option as InvalidParameter (exit 3), as the native does.
        mixer.set_input_trim_db("s", input_trim_db)
        mixer.set_fader_db("s", fader_db)
        mixer.set_pan("s", pan)
        mixer.set_width("s", width)
        mixer.compile()
        # The native sets every value before prepare(), which snaps the
        # smoothers. A scene applies them after, so without this the first
        # block glides up to them instead of opening at them.
        mixer.settle(0)
        result = mixer.process_stereo([left], [right])
        meter = mixer.strip_meter(0)
    finally:
        mixer.close()

    fit = _OutputFit().include(result.left).include(result.right)
    if args.output:
        _write_channel_output(args.output, [result.left, result.right], sample_rate, fit=fit)
        _note_output_fit(fit)

    if args.json:
        print(
            _strict_json_dumps(
                {
                    "sample_rate": sample_rate,
                    "length": frames,
                    **({"output_gain_db": fit.gain_db} if args.output else {}),
                    "meter": {
                        "peak_db_l": meter.peak_db[0] if meter.num_channels > 0 else None,
                        "peak_db_r": meter.peak_db[1] if meter.num_channels > 1 else None,
                        "rms_db_l": meter.rms_db[0] if meter.num_channels > 0 else None,
                        "rms_db_r": meter.rms_db[1] if meter.num_channels > 1 else None,
                        "correlation": meter.correlation,
                        "mono_compat_width": meter.mono_compat_width,
                        "likely_mono_compatible": meter.likely_mono_compatible,
                        "max_true_peak_db": meter.max_true_peak_dbtp,
                    },
                }
            )
        )
    else:
        print("  Channel strip:")
        print(f"    Samples:     {frames}")
        print(f"    Sample rate: {sample_rate} Hz")
        print(f"    Correlation: {_fmt_optional(meter.correlation, '.6f')}")
        print(f"    Mono-compatible: {'yes' if meter.likely_mono_compatible else 'no'}")
        if args.output:
            print(f"    Wrote: {args.output}")
    return 0


def register_mixing_parsers(
    sub: argparse._SubParsersAction[_ContractArgumentParser], shared: SharedParsers
) -> None:
    """Register the mixer scene and channel-strip commands."""
    common = shared.common
    stdout_options = shared.stdout_options

    # Mixing commands
    sub.add_parser(
        "mixing-presets", parents=[stdout_options], help="List built-in mixer scene presets"
    )
    mixing_preset_p = sub.add_parser(
        "mixing-preset", parents=[stdout_options], help="Print a built-in mixer scene preset"
    )
    mixing_preset_p.add_argument(
        "--preset",
        type=_token_of(_library_catalog("mixing_scene_preset_names")),
        default="vocalReverbSend",
        help="Built-in scene preset name",
    )

    suggest_mix_p = sub.add_parser(
        "suggest-mix",
        parents=[stdout_options],
        help="Suggest a mixer scene from several tracks as JSON",
    )
    # One assignment per occurrence, as --set and --edit do: an id written with
    # the path keeps the pairing in one token, so no second repeatable option has
    # to be kept in step with this one.
    suggest_mix_p.add_argument(
        "--input",
        action="append",
        default=[],
        metavar="[ID=]WAV",
        help=(
            "Per-track input WAV (repeat once per track); a stereo file keeps both "
            "channels and more than two are downmixed, then resampled to "
            "--sample-rate; ID defaults to the file's base name"
        ),
    )
    suggest_mix_p.add_argument(
        "--sample-rate",
        type=_c_int,
        default=48000,
        help="Shared analysis sample rate",
    )
    suggest_mix_p.add_argument(
        "--params",
        default="",
        help="Assistant params as k=v,k=v; a key left out keeps the library's value",
    )
    suggest_mix_p.add_argument(
        "--tempo-bpm",
        type=_tempo_bpm_arg,
        default=None,
        metavar="BPM|auto",
        help=(
            "Tempo the suggested delay times are voiced against; 'auto' detects it "
            "from the first --input (omitted: the transport's fallback tempo)"
        ),
    )
    suggest_mix_p.add_argument(
        "--scene-out",
        default="",
        metavar="FILE",
        help="Also write just the suggested scene, in the form 'mix --scene' reads",
    )

    mix_p = sub.add_parser(
        "mix",
        parents=[common],
        help="Load a mixer scene (JSON file or preset) and optionally render inputs",
        description=(
            "A stereo input keeps its own two channels and a mono one is carried "
            "on both; an input with more channels than a strip has is downmixed, "
            "with a warning. Inputs at a different sample rate are resampled to "
            "--sample-rate before mixing."
        ),
    )
    mix_p.add_argument("--scene", help="Path to a scene JSON file")
    mix_p.add_argument(
        "--preset",
        type=_token_of(_library_catalog("mixing_scene_preset_names")),
        help="Built-in scene preset name",
    )
    mix_p.add_argument(
        "--input",
        action="append",
        default=[],
        metavar="[ID=]WAV",
        help=(
            "Input WAV for one strip (repeat once per fed strip); resampled to "
            "--sample-rate; requires --output to render. ID names the strip and "
            "defaults to the file's base name, and a strip no entry names is fed "
            "silence. Entries that name no strip at all are taken positionally "
            "instead, one per strip in scene order"
        ),
    )
    _cli_domain(
        mix_p.add_argument("--sample-rate", type=_c_int, default=48000, help="Mixer sample rate"),
        minimum=_MIN_GENERATOR_SAMPLE_RATE,
        maximum=_MAX_GENERATOR_SAMPLE_RATE,
    )

    mix_strip_p = sub.add_parser(
        "mix-strip",
        parents=[common],
        help="Run one channel strip over a file and write the stereo result",
        description=(
            "A stereo input keeps its own two channels and a mono one is carried "
            "on both. The output is always stereo, and --width requires a stereo "
            "input because a duplicated mono pair carries no side signal to widen."
        ),
    )
    mix_strip_p.add_argument(
        "--input-trim-db", type=_finite_float, default=0.0, help="Input trim in dB"
    )
    mix_strip_p.add_argument("--fader-db", type=_finite_float, default=0.0, help="Fader in dB")
    _cli_domain(
        mix_strip_p.add_argument(
            "--pan", type=_finite_float, default=0.0, help="Pan position, -1 to 1"
        ),
        minimum=-1.0,
        maximum=1.0,
    )
    _cli_domain(
        mix_strip_p.add_argument(
            "--pan-mode",
            default="balance",
            help="Pan mode: balance, stereo-pan or dual-pan",
        ),
        choices=tuple(_cli_token(mode) for mode in _MIX_STRIP_PAN_MODES),
    )
    _cli_domain(
        mix_strip_p.add_argument(
            "--width", type=_finite_float, default=1.0, help="Stereo width, 0 to 2"
        ),
        minimum=0.0,
        maximum=2.0,
    )
