"""Stdlib self-tests for the CLI contract manifest/checker."""

from __future__ import annotations

import base64
import copy
import importlib.util
import io
import json
import struct
import sys
import tempfile
import unittest
import wave
from contextlib import redirect_stderr, redirect_stdout
from io import StringIO
from pathlib import Path
from typing import ClassVar
from unittest import mock

ROOT = Path(__file__).resolve().parents[2]
CHECKER_PATH = ROOT / "tools" / "conformance" / "check_cli_contract.py"
SPEC = importlib.util.spec_from_file_location("libsonare_cli_contract_checker", CHECKER_PATH)
assert SPEC is not None and SPEC.loader is not None
CHECKER = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(CHECKER)
sys.path.insert(0, str(ROOT / "tools" / "conformance"))

from comparison_gate import not_compared


class CliContractSelfTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.manifest = CHECKER.load_manifest(CHECKER.DEFAULT_MANIFEST)

    def test_manifest_active_paths_are_the_source_of_truth(self) -> None:
        active = {
            path
            for path, record in self.manifest["commands"].items()
            if record["status"] == "active"
        }
        self.assertEqual(
            {contract["path"] for contract in self.manifest["active_paths"]},
            active,
        )

        # A future batch can promote a different path without changing this
        # checker.  Renaming the existing version contract keeps this fixture
        # small while proving validation follows the manifest declarations.
        candidate = copy.deepcopy(self.manifest)
        version = next(item for item in candidate["active_paths"] if item["path"] == "version")
        version["path"] = "synthetic"
        candidate["commands"]["synthetic"] = candidate["commands"].pop("version")
        candidate["inventory"]["expected_options"]["synthetic"] = candidate["inventory"][
            "expected_options"
        ].pop("version")
        self.assertEqual(CHECKER.validate_manifest(candidate), [])

    def test_manifest_top_level_is_closed(self) -> None:
        candidate = copy.deepcopy(self.manifest)
        candidate["unexpected"] = True
        errors = CHECKER.validate_manifest(candidate)
        self.assertTrue(any("unknown keys unexpected" in error for error in errors), errors)

    def test_payload_schema_is_closed_and_typed(self) -> None:
        version = next(item for item in self.manifest["active_paths"] if item["path"] == "version")
        schema = version["payloads"]["success"]
        self.assertEqual(
            CHECKER.validate_payload(
                {"cli": "native", "cli_version": "1.0.0", "lib_version": "1.0.0"},
                schema,
                "version",
            ),
            [],
        )
        errors = CHECKER.validate_payload(
            {
                "cli": "native",
                "cli_version": "1.0.0",
                "lib_version": "1.0.0",
                "extra": 1,
            },
            schema,
            "version",
        )
        self.assertTrue(any("unknown keys extra" in error for error in errors), errors)
        invalid = copy.deepcopy(self.manifest)
        invalid_version = next(
            item for item in invalid["active_paths"] if item["path"] == "version"
        )
        invalid_version["payloads"]["success"] = {"keys": {}}
        self.assertTrue(
            any(
                "expected a non-empty object" in error
                for error in CHECKER.validate_manifest(invalid)
            ),
        )

    def test_recursive_payload_schema_supports_nested_arrays_optional_and_variants(
        self,
    ) -> None:
        schema = {
            "type": "object",
            "properties": {
                "id": "string",
                "meta": {
                    "type": "object",
                    "required": {"count": "integer"},
                    "optional": {"label": {"type": "string|null"}},
                },
                "items": {
                    "type": "array",
                    "items": {
                        "one_of": [
                            {"type": "object", "keys": {"name": "string"}},
                            {
                                "type": "object",
                                "required": {"error": "string"},
                                "optional": {"code": "integer"},
                            },
                        ],
                    },
                },
            },
            "required": ["id", "meta", "items"],
        }
        payload = {
            "id": "contract",
            "meta": {"count": 2, "label": None},
            "items": [{"name": "ok"}, {"error": "bad", "code": 3}],
        }
        self.assertEqual(CHECKER.validate_payload(payload, schema, "nested"), [])
        errors = CHECKER.validate_payload(
            {
                "id": "contract",
                "meta": {"count": "two", "extra": True},
                "items": [{"unknown": False}],
            },
            schema,
            "nested",
        )
        self.assertTrue(any("nested.meta.count" in error for error in errors), errors)
        self.assertTrue(any("unknown keys extra" in error for error in errors), errors)
        self.assertTrue(any("nested.items[0]" in error for error in errors), errors)

    def test_string_map_keeps_surrounding_records_closed(self) -> None:
        info = next(item for item in self.manifest["active_paths"] if item["path"] == "info")
        self.assertEqual(info["payloads"]["success"]["keys"]["tags"], "map:string")
        schema = {"keys": {"tags": "map:string"}}
        for tags in ({}, {"Album Artist": "Ada", "comment:1": "Morning"}):
            self.assertEqual(CHECKER.validate_payload({"tags": tags}, schema, "info"), [])
        for tags in ([], {"title": None}, {"title": 2}, {"title": {"text": "Morning"}}):
            with self.subTest(tags=tags):
                errors = CHECKER.validate_payload({"tags": tags}, schema, "info")
                self.assertTrue(any("info.tags: expected map:string" in e for e in errors))
        errors = CHECKER.validate_payload({"tags": {}, "extra": "value"}, schema, "info")
        self.assertTrue(any("unknown keys extra" in error for error in errors))

        invalid = copy.deepcopy(self.manifest)
        info = next(item for item in invalid["active_paths"] if item["path"] == "info")
        info["payloads"]["success"]["keys"]["tags"] = {
            "type": "object",
            "additionalProperties": True,
        }
        errors = CHECKER.validate_manifest(invalid)
        self.assertTrue(any("must reject additional properties" in error for error in errors))

    def test_audio_fixtures_preserve_planes_and_riff_tags(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            paths = CHECKER._write_fixtures(Path(directory), self.manifest)
            for single, pair in (
                ("audio", "audio_stereo"),
                ("audio_take_other_rate", "audio_stereo_take_other_rate"),
            ):
                with (
                    self.subTest(pair=pair),
                    wave.open(paths[single], "rb") as mono,
                    wave.open(paths[pair], "rb") as stereo,
                ):
                    self.assertEqual(stereo.getnchannels(), 2)
                    self.assertEqual(stereo.getframerate(), mono.getframerate())
                    frames = mono.getnframes()
                    self.assertEqual(stereo.getnframes(), frames)
                    samples = struct.unpack(f"<{frames}h", mono.readframes(frames))
                    self.assertTrue(any(samples))
                    planes = struct.unpack(f"<{frames * 2}h", stereo.readframes(frames))
                    self.assertEqual(planes[::2], samples)
                    self.assertEqual(planes[1::2], tuple(-value for value in samples))
            with wave.open(paths["audio_overwide"], "rb") as wide:
                self.assertGreater(wide.getnchannels(), 2)
                self.assertGreater(wide.getnframes(), 0)

            plain = Path(paths["audio"]).read_bytes()
            data = Path(paths["audio_tagged"]).read_bytes()
            self.assertEqual(struct.unpack_from("<I", data, 4)[0], len(data) - 8)
            self.assertEqual(data[8 : len(plain)], plain[8:])
            tags = self.manifest["fixtures"]["audio"]["tags"]
            info = data[len(plain) :]
            self.assertEqual(info[:4], b"LIST")
            self.assertEqual(struct.unpack_from("<I", info, 4)[0], len(info) - 8)
            self.assertEqual(info[8:16], b"INFOIART")
            artist = tags["artist"].encode() + b"\0"
            self.assertEqual(struct.unpack_from("<I", info, 16)[0], len(artist))
            self.assertEqual(info[20 : 20 + len(artist)], artist)
            title_start = 20 + len(artist)
            self.assertEqual(info[title_start : title_start + 5], b"\0INAM")
            self.assertTrue(info.endswith(tags["title"].encode() + b"\0"))

    def test_audio_case_relationships_reject_downmix_and_lost_tags(self) -> None:
        mono = {"source_lufs": -20.0, "reference_lufs": -24.0, "gain_to_match_db": -4.0}
        stereo = {"source_lufs": -16.99, "reference_lufs": -20.99, "gain_to_match_db": -4.0}
        tagged = {"tags": self.manifest["fixtures"]["audio"]["tags"]}
        payloads = {
            ("info", "success"): {"tags": {}},
            ("info", "tagged"): tagged,
            ("mastering-pair-analyze", "reference_at_another_rate"): mono,
            ("mastering-pair-analyze", "stereo_reference_loudness"): stereo,
        }
        report: list[tuple[str, str]] = []
        CHECKER._validate_audio_case_relationships("native", payloads, self.manifest, report)
        self.assertEqual(report, [])
        stereo["source_lufs"] = mono["source_lufs"]
        tagged["tags"] = {}
        CHECKER._validate_audio_case_relationships("python", payloads, self.manifest, report)
        self.assertEqual(len(report), 2)
        self.assertIn("python.info.tagged.tags", report[0][1])
        self.assertIn(
            "python.mastering-pair-analyze.stereo_reference_loudness.source_lufs", report[1][1]
        )

    def test_info_silent_levels_must_be_the_floor(self) -> None:
        for silent, failing in (
            ({"peak_db": -200.0, "rms_db": -200.0}, []),
            ({"peak_db": None, "rms_db": -200.0}, ["peak_db"]),
            ({"peak_db": -200.0}, ["rms_db"]),
            ({"peak_db": None, "rms_db": None}, ["peak_db", "rms_db"]),
        ):
            with self.subTest(silent=silent):
                report: list[tuple[str, str]] = []
                CHECKER._validate_audio_case_relationships(
                    "native", {("info", "silent"): silent}, self.manifest, report
                )
                self.assertEqual(len(report), len(failing))
                for (_, message), field in zip(report, failing):
                    self.assertIn(f"native.info.silent.{field}", message)

    def test_active_cases_reject_json_null_for_record_payload(self) -> None:
        info = next(item for item in self.manifest["active_paths"] if item["path"] == "info")
        manifest = {"active_paths": [{**info, "cases": info["cases"][:1]}]}
        report: list[tuple[str, str]] = []
        with mock.patch.object(
            CHECKER, "_run", return_value={"stdout": "null", "stderr": "", "returncode": 0}
        ):
            CHECKER._run_active_cases("native", "sonare", manifest, {}, 1.0, report)
        self.assertEqual(len(report), 1)
        self.assertIn("native.info.success: expected object", report[0][1])

    def test_a_case_writing_into_its_cwd_is_reported_and_never_reaches_the_tree(self) -> None:
        gain = next(item for item in self.manifest["active_paths"] if item["path"] == "gain")
        case = next(c for c in gain["cases"] if c["id"] == "success")
        self.assertEqual(case["artifact"], "none")
        manifest = {"active_paths": [{**gain, "cases": [case]}]}
        litter = CHECKER.REPO_ROOT / "-"
        self.assertFalse(litter.exists(), "a file named '-' already sits in the repo root")
        with tempfile.TemporaryDirectory() as tmp:
            fake = Path(tmp) / "fake-sonare-cli"
            fake.write_text("#!/bin/sh\nprintf RIFF > ./-\nexit 0\n", encoding="utf-8")
            fake.chmod(0o755)
            report: list[tuple[str, str]] = []
            CHECKER._run_active_cases(
                "native", str(fake), manifest, {"{audio}": str(Path(tmp) / "in.wav")}, 5.0, report
            )
        self.assertFalse(litter.exists())
        stray = [message for _, message in report if "into its working directory" in message]
        self.assertEqual(len(stray), 1, report)
        self.assertIn("native.gain.success: wrote '-'", stray[0])

    def test_analyze_contract_is_active_and_canonical(self) -> None:
        analyze = self.manifest["commands"]["analyze"]
        self.assertEqual(analyze["status"], "active")
        self.assertEqual(analyze["classification"], "shared")
        contract = next(item for item in self.manifest["active_paths"] if item["path"] == "analyze")
        self.assertEqual(
            [option["name"] for option in contract["options"]],
            [
                "chroma-high-pass-hz",
                "hpss",
                "json",
                "meter-candidates",
                "meter-denominator",
                "with-seventh",
            ],
        )
        # Left to the library: the CLI holds no default of its own for the high-pass corner, and
        # both front-ends state the library's.
        high_pass = next(
            option for option in contract["options"] if option["name"] == "chroma-high-pass-hz"
        )
        self.assertIsNone(high_pass["default"])
        self.assertEqual(high_pass["stated_default"], "80.0")
        payload_keys = set(contract["payloads"]["success"]["keys"])
        self.assertEqual(
            payload_keys,
            {
                "bpm",
                "bpm_confidence",
                "key",
                "time_signature",
                "beats",
                "downbeat_indices",
                "downbeat_phase",
                "chords",
                "sections",
                "timbre",
                "dynamics",
                "rhythm",
                "form",
            },
        )

        missing = copy.deepcopy(self.manifest)
        missing_contract = next(
            item for item in missing["active_paths"] if item["path"] == "analyze"
        )
        del missing_contract["payloads"]["success"]["keys"]["sections"]
        errors = CHECKER.validate_manifest(missing)
        self.assertTrue(any("canonical keys differ" in error for error in errors), errors)

        replaced = copy.deepcopy(self.manifest)
        replaced_contract = next(
            item for item in replaced["active_paths"] if item["path"] == "analyze"
        )
        replaced_contract["payloads"]["success"]["keys"]["sections_typo"] = replaced_contract[
            "payloads"
        ]["success"]["keys"].pop("sections")
        errors = CHECKER.validate_manifest(replaced)
        self.assertTrue(any("canonical keys differ" in error for error in errors), errors)

    def test_analyze_section_type_must_be_lowercase_kebab(self) -> None:
        contract = next(item for item in self.manifest["active_paths"] if item["path"] == "analyze")
        case = next(item for item in contract["cases"] if item["id"] == "default")
        payload = {
            "bpm": 120.0,
            "bpm_confidence": 0.5,
            "key": {"root": 0, "mode": 0, "confidence": 0.5, "name": "C major"},
            "time_signature": {"numerator": 4, "denominator": 4, "confidence": 0.5},
            "beats": [],
            "chords": [],
            "sections": [{"type": "Verse", "start": 0.0, "end": 1.0}],
            "timbre": {
                "brightness": 0.0,
                "warmth": 0.0,
                "density": 0.0,
                "roughness": 0.0,
                "complexity": 0.0,
            },
            "dynamics": {
                "dynamic_range_db": 0.0,
                "loudness_range_db": 0.0,
                "crest_factor": 0.0,
                "is_compressed": False,
            },
            "rhythm": {
                "syncopation": 0.0,
                "groove_type": "straight",
                "pattern_regularity": 0.0,
            },
            "form": "A",
        }
        report: list[tuple[str, str]] = []
        CHECKER._validate_case_payload(
            "analyze",
            case,
            payload,
            contract,
            "native",
            "native.analyze.default",
            report,
        )
        self.assertTrue(
            any("lowercase-kebab section type" in message for _, message in report),
            report,
        )

    def test_section_type_spelling_is_checked_for_any_path_publishing_sections(
        self,
    ) -> None:
        """The rule follows the payload, not the command that produced it.

        ``analyze`` and ``sections`` serialize the same enum, so keying the
        check on one command name lets the other publish a spelling that
        matches nothing a script written against the first looks for. A path
        that is promoted into the manifest later has to inherit the check
        without anyone remembering to add it, which is what this pins.
        """
        contract = {"payloads": {"p": {"keys": {"sections": "any"}}}}
        case = {"id": "success", "payload": "p"}
        title_case: list[tuple[str, str]] = []
        CHECKER._validate_case_payload(
            "sections",
            case,
            {"sections": [{"type": "Chorus", "start": 0.0, "end": 1.0}]},
            contract,
            "native",
            "native.sections.success",
            title_case,
        )
        self.assertTrue(
            any("expected lowercase-kebab section type" in message for _, message in title_case),
            title_case,
        )

        # Non-vacuity: the same path with a canonical spelling stays clean, so
        # the assertion above cannot be satisfied by a blanket failure.
        canonical: list[tuple[str, str]] = []
        CHECKER._validate_case_payload(
            "sections",
            case,
            {"sections": [{"type": "chorus", "start": 0.0, "end": 1.0}]},
            contract,
            "native",
            "native.sections.success",
            canonical,
        )
        self.assertEqual(canonical, [])

    def test_spectral_contract_is_closed_for_every_feature_statistic(self) -> None:
        spectral = self.manifest["commands"]["spectral"]
        self.assertEqual(spectral["status"], "active")
        contract = next(
            item for item in self.manifest["active_paths"] if item["path"] == "spectral"
        )
        payload = contract["payloads"]["success"]["keys"]
        self.assertEqual(set(payload), {"n_frames", "features"})
        self.assertEqual(
            set(payload["features"]["keys"]),
            {"centroid", "bandwidth", "rolloff", "flatness", "zcr", "rms"},
        )
        for stats in payload["features"]["keys"].values():
            self.assertEqual(set(stats["keys"]), {"mean", "std", "min", "max"})

        missing = copy.deepcopy(self.manifest)
        missing_contract = next(
            item for item in missing["active_paths"] if item["path"] == "spectral"
        )
        del missing_contract["payloads"]["success"]["keys"]["features"]["keys"]["rms"]["keys"][
            "max"
        ]
        errors = CHECKER.validate_manifest(missing)
        self.assertTrue(any("canonical keys differ" in error for error in errors), errors)

    def test_spectral_payload_rejects_missing_canonical_statistic(self) -> None:
        contract = next(
            item for item in self.manifest["active_paths"] if item["path"] == "spectral"
        )
        case = contract["cases"][0]
        payload = {
            "n_frames": 2,
            "features": {
                name: {"mean": 1.0, "std": 0.1, "min": 0.0, "max": 2.0}
                for name in (
                    "centroid",
                    "bandwidth",
                    "rolloff",
                    "flatness",
                    "zcr",
                    "rms",
                )
            },
        }
        del payload["features"]["rms"]["max"]
        report: list[tuple[str, str]] = []
        CHECKER._validate_case_payload(
            "spectral",
            case,
            payload,
            contract,
            "native",
            "native.spectral.success",
            report,
        )
        self.assertTrue(any("missing max" in message for _, message in report), report)

    def test_promoted_payload_schemas_reject_missing_extra_and_type_drift(self) -> None:
        """Each promoted path remains a closed, typed schema contract."""
        for path in ("rhythm", "pitch", "eq", "mastering-processor"):
            for mutation in ("missing", "extra", "type"):
                candidate = copy.deepcopy(self.manifest)
                contract = next(item for item in candidate["active_paths"] if item["path"] == path)
                fields = contract["payloads"]["success"]["keys"]
                field = next(iter(fields))
                if mutation == "missing":
                    del fields[field]
                elif mutation == "extra":
                    fields["unexpected"] = "string"
                else:
                    fields[field] = "number" if fields[field] == "string" else "string"

                errors = CHECKER.validate_manifest(candidate)
                self.assertTrue(
                    any(
                        "canonical keys differ" in error or "canonical type differs" in error
                        for error in errors
                    ),
                    (path, mutation, errors),
                )

    def test_analysis_output_rejection_cases_cover_every_spelling(self) -> None:
        """A stdout-only command refuses the destination however it is written.

        The three accepted spellings of a valued option -- long, short with a
        separated value, short with the value attached -- all resolve to the
        same option, so a command that publishes no file must refuse all three.
        """
        cases = {
            case["id"]: case
            for case in self.manifest["parser_cases"]
            if "reject_output" in case["id"]
        }
        self.assertEqual(
            set(cases),
            {
                "analyze_reject_output",
                "analyze_reject_output_alias",
                "analyze_reject_output_attached",
                "spectral_reject_output",
                "spectral_reject_output_alias",
            },
        )
        for case in cases.values():
            self.assertEqual(case["exit"], 2)

    def test_parser_cases_do_not_allow_surface_specific_exits(self) -> None:
        candidate = copy.deepcopy(self.manifest)
        candidate["parser_cases"][0]["surface_exit"] = {"native": 3, "python": 2}
        errors = CHECKER.validate_manifest(candidate)
        self.assertTrue(any("unknown keys surface_exit" in error for error in errors), errors)

    def test_single_json_document_and_numeric_tolerance(self) -> None:
        self.assertEqual(CHECKER.parse_single_json('{"ok":true}'), {"ok": True})
        with self.assertRaises(ValueError):
            CHECKER.parse_single_json('{"ok":true}\n{"extra":false}')
        self.assertIsNone(CHECKER._compare_values(1.0, 1.0 + 5e-7, "value", 1e-6, 1e-5))
        self.assertIsNotNone(CHECKER._compare_values(1.0, 1.1, "value", 1e-6, 1e-5))

    def test_fixture_documents_have_the_declared_shape(self) -> None:
        projects = self.manifest["fixtures"]["projects"]
        self.assertIsInstance(json.loads(projects["clean"]), dict)
        self.assertIsInstance(json.loads(projects["warning"]), dict)
        with self.assertRaises(json.JSONDecodeError):
            json.loads(projects["malformed"])

    def test_artifact_digest_rejects_arbitrary_json(self) -> None:
        """A byte count plus parseable JSON is insufficient for a canonical artifact."""
        contract = next(
            contract
            for contract in self.manifest["active_paths"]
            if contract["path"] == "project.validate"
        )
        with tempfile.TemporaryDirectory() as directory:
            artifact = Path(directory) / "canonical.json"
            artifact.write_text("{}", encoding="utf-8")
            report: list[tuple[str, str]] = []
            CHECKER._check_artifact(
                "canonical_project",
                contract,
                {"bytes": artifact.stat().st_size},
                {"project_warning_output": str(artifact)},
                "test.artifact",
                report,
            )
        self.assertTrue(any("SHA-256" in message for _, message in report), report)

    def test_path_specific_payload_invariants_are_not_shape_only(self) -> None:
        """Warning and normalized-preset cases reject plausible but empty JSON values."""
        project = next(
            contract
            for contract in self.manifest["active_paths"]
            if contract["path"] == "project.validate"
        )
        warning = next(case for case in project["cases"] if case["id"] == "warning")
        report: list[tuple[str, str]] = []
        CHECKER._validate_case_payload(
            "project.validate",
            warning,
            {"valid": True, "bytes": 1, "diagnostic_count": 0, "diagnostics": []},
            project,
            "native",
            "test.warning",
            report,
        )
        self.assertTrue(any("at least one diagnostic" in message for _, message in report), report)

        preset = next(
            contract
            for contract in self.manifest["active_paths"]
            if contract["path"] == "voice-preset-validate"
        )
        success = next(case for case in preset["cases"] if case["id"] == "success")
        report.clear()
        CHECKER._validate_case_payload(
            "voice-preset-validate",
            success,
            {"ok": True, "normalized_json": "null"},
            preset,
            "native",
            "test.preset",
            report,
        )
        self.assertTrue(any("expected an object" in message for _, message in report), report)

    def test_executable_path_resolution_preserves_path_commands(self) -> None:
        """A repo-relative runtime path survives the Python surface's cwd change."""
        relative = "bindings/python/.venv/bin/python"
        self.assertEqual(
            CHECKER._resolve_executable(relative),
            str(ROOT / relative),
        )
        self.assertEqual(CHECKER._resolve_executable("python3"), "python3")

    def test_only_a_file_the_build_reads_counts_as_a_straddling_source(self) -> None:
        """A docs edit under src/ is not artifact skew, and cannot be rebuilt away.

        `src/` carries the specification pages beside the code, so taking every
        file made a markdown edit between two link times decline the comparison
        with nothing a rebuild could clear.
        """
        self.assertTrue(CHECKER._is_core_source(ROOT / "src/midi/synth/gs_layer.h"))
        self.assertTrue(CHECKER._is_core_source(ROOT / "src/midi/synth/gs_layer.cpp"))
        self.assertTrue(CHECKER._is_core_source(ROOT / "src/CMakeLists.txt"))
        self.assertFalse(CHECKER._is_core_source(ROOT / "src/midi/synth/docs/gs.md"))
        self.assertFalse(CHECKER._is_core_source(ROOT / "src/midi/synth/docs"))

    def test_a_source_neither_artifact_links_is_not_straddling(self) -> None:
        """A suffix cannot separate a WASM binding from a core source.

        Both compared artifacts are native, and `src/wasm/` is compiled only
        into the WASM module, so an edit there can never explain a difference
        between them -- yet its files carry the same suffixes as the ones that
        can. The exclusion comes from the compilation database, so the positive
        control below moves with the build rather than with a hand-kept list.
        """
        uncompiled = CHECKER._uncompiled_source_dirs()
        if not uncompiled:
            not_compared(
                "no compilation database to derive target membership from",
                "cmake -S . -B build",
            )
        wasm = ROOT / "src/wasm/bindings/common/common.cpp"
        core = ROOT / "src/c_api/core_quick.cpp"
        self.assertIn(wasm.parent, uncompiled)
        self.assertNotIn(core.parent, uncompiled)
        # The header beside an uncompiled unit goes with it; a header-only tree
        # stays in, because nothing compiles it directly either way.
        self.assertFalse(CHECKER._is_core_source(wasm, uncompiled))
        self.assertFalse(
            CHECKER._is_core_source(ROOT / "src/wasm/bindings/common/common.h", uncompiled)
        )
        self.assertTrue(CHECKER._is_core_source(core, uncompiled))
        self.assertTrue(CHECKER._is_core_source(ROOT / "include/sonare/sonare_c.h", uncompiled))
        # Non-vacuity: without the exclusion the same file reads as a core source,
        # which is the state that refused a matched pair.
        self.assertTrue(CHECKER._is_core_source(wasm))

    def test_skew_names_what_it_measured_rather_than_link_membership(self) -> None:
        """The report may only claim the straddle it observed.

        Ordering two link times against one mtime says nothing about which
        artifact contains the file, and the earlier wording asserted that it did.
        """
        report: list[tuple[str, str]] = []
        straddler = ROOT / "src/c_api/core_quick.cpp"
        with (
            mock.patch.object(CHECKER, "_resolved_python_library", return_value="lib.dylib"),
            mock.patch.object(CHECKER.os.path, "getmtime", side_effect=[100.0, 200.0]),
            mock.patch.object(CHECKER, "_count_sources_after", return_value=0),
            mock.patch.object(CHECKER, "_straddling_source", return_value=straddler),
        ):
            CHECKER._check_artifact_skew("cli", "python", 1.0, report)
        self.assertEqual(len(report), 1)
        level, message = report[0]
        self.assertEqual(level, "not-compared")
        self.assertTrue(message.startswith("binary older than sources: "), message)
        self.assertIn("src/c_api/core_quick.cpp", message)
        self.assertIn("changed after cli was linked and before lib.dylib was", message)
        self.assertNotIn("includes", message)

    def test_skew_stops_the_comparison_rather_than_colouring_it(self) -> None:
        """A skewed pair must be reported and not compared.

        Every difference the comparison could then report belongs to the build,
        so running it emits findings indistinguishable from contract defects.
        One stale artifact produced four of them against one real cause.
        """
        report: list[tuple[str, str]] = []
        with (
            mock.patch.object(CHECKER, "_resolved_python_library", return_value="lib.dylib"),
            mock.patch.object(CHECKER.os.path, "getmtime", side_effect=[100.0, 200.0]),
            mock.patch.object(CHECKER, "_count_sources_after", return_value=0),
            mock.patch.object(
                CHECKER,
                "_straddling_source",
                return_value=ROOT / "src/c_api/core_quick.cpp",
            ),
        ):
            self.assertTrue(CHECKER._check_artifact_skew("cli", "python", 1.0, report))
        self.assertEqual(len(report), 1)
        # Non-vacuity: the same call with nothing straddling the two link times
        # must report nothing and let the comparison run, or the short-circuit
        # would refuse every pair rather than the skewed ones.
        matched: list[tuple[str, str]] = []
        with (
            mock.patch.object(CHECKER, "_resolved_python_library", return_value="lib.dylib"),
            mock.patch.object(CHECKER.os.path, "getmtime", side_effect=[100.0, 200.0]),
            mock.patch.object(CHECKER, "_count_sources_after", return_value=0),
            mock.patch.object(CHECKER, "_straddling_source", return_value=None),
        ):
            self.assertFalse(CHECKER._check_artifact_skew("cli", "python", 1.0, matched))
        self.assertEqual(matched, [])

    def _run_skewed(self, environment: dict[str, str]) -> tuple[int, str]:
        """Run ``main`` over a skewed pair under ``environment``; the comparison must not start."""
        stdout = StringIO()
        with (
            mock.patch.dict(CHECKER.os.environ, environment),
            mock.patch.object(
                CHECKER,
                "_resolved_python_library",
                return_value="build-python-shared/lib/libsonare.dylib",
            ),
            mock.patch.object(CHECKER.os.path, "getmtime", side_effect=[100.0, 200.0]),
            mock.patch.object(CHECKER, "_count_sources_after", return_value=0),
            mock.patch.object(
                CHECKER, "_straddling_source", return_value=ROOT / "src/c_api/core_quick.cpp"
            ),
            mock.patch.object(CHECKER, "_run", side_effect=AssertionError("compared")),
            redirect_stdout(stdout),
        ):
            result = CHECKER.main(
                [
                    "--manifest",
                    str(CHECKER.DEFAULT_MANIFEST),
                    "--native",
                    "build/bin/sonare-cli",
                    "--python",
                    "py",
                ]
            )
        return result, stdout.getvalue()

    def test_a_skewed_pair_is_not_compared_and_fails_with_the_rebuild(self) -> None:
        """A comparison that did not run reads as agreement unless it fails the run."""
        result, stdout = self._run_skewed({CHECKER.REPORT_ONLY_ENV: ""})
        self.assertEqual(result, 1)
        self.assertIn("cli contract v2: not compared: binary older than sources: ", stdout)
        self.assertIn("cmake --build", stdout)
        self.assertIn("build --target sonare && ", stdout)
        self.assertIn("build-python-shared --target sonare_shared", stdout)

    def test_a_skewed_pair_is_only_reported_under_report_only(self) -> None:
        result, stdout = self._run_skewed({CHECKER.REPORT_ONLY_ENV: "1"})
        self.assertEqual(result, 0)
        self.assertIn("cli contract v2: not compared: binary older than sources: ", stdout)
        self.assertNotIn("FAIL", stdout)

    def test_pending_payload_with_active_options_still_checks_inventory(self) -> None:
        """Payload promotion and option promotion are independent gates."""
        manifest = copy.deepcopy(self.manifest)
        manifest["commands"]["version"]["status"] = "pending"
        manifest["active_paths"] = [
            contract for contract in manifest["active_paths"] if contract["path"] != "version"
        ]
        self.assertEqual(CHECKER.validate_manifest(manifest), [])
        inventory = self._fake_inventory(manifest, "native")
        version = next(command for command in inventory["commands"] if command["path"] == "version")
        version["options"][0]["default"] = "drifted"
        report: list[tuple[str, str]] = []

        def fake_run(_surface, _executable, _argv, _timeout):
            return {
                "returncode": 0,
                "stdout": json.dumps(inventory),
                "stderr": "",
                "error": "",
            }

        with mock.patch.object(CHECKER, "_run", fake_run):
            CHECKER._inventory_checks("native", "unused", manifest, 1.0, report)
        self.assertTrue(
            any("version: active option schema differs" in message for _, message in report),
            report,
        )

    def test_the_shared_option_gate_is_independent_of_semantic_status(self) -> None:
        """One injected option divergence, run at both semantic statuses.

        The gate is meant to read ``option_status`` and never ``status``, so a
        shared path's option contract is compared whether or not its payload is
        semantically promoted. A single status cannot demonstrate that: the
        assertion would hold just as well on a gate that had started reading
        ``status``, as long as it read it the one way that state was run at.
        Both are run against the same divergence, so a gate that fires for only
        one of them fails naming the status it stopped covering.
        """

        def fires_at(status: str) -> bool:
            manifest = copy.deepcopy(self.manifest)
            manifest["commands"]["chords"]["status"] = status
            if status != "active":
                # An active_paths entry belongs to an active command only, so
                # the demoted state has to drop its contract to stay valid.
                manifest["active_paths"] = [
                    contract
                    for contract in manifest["active_paths"]
                    if contract["path"] != "chords"
                ]
            self.assertEqual(manifest["commands"]["chords"]["option_status"], "active")
            self.assertEqual(CHECKER.validate_manifest(manifest), [], status)
            native = self._fake_inventory(manifest, "native")
            python = self._fake_inventory(manifest, "python")
            native_chords = next(
                command for command in native["commands"] if command["path"] == "chords"
            )
            native_chords["options"][0]["default"] = True

            report: list[tuple[str, str]] = []
            CHECKER._compare_active_inventory_options(
                {command["path"]: command for command in native["commands"]},
                {command["path"]: command for command in python["commands"]},
                manifest,
                report,
            )
            return any("inventory.shared.chords" in message for _, message in report)

        self.assertEqual(
            {status: fires_at(status) for status in ("pending", "active")},
            {"pending": True, "active": True},
        )

    def _fake_inventory(self, manifest, surface):
        expected = manifest["inventory"]["expected_options"]
        commands = {
            path: {
                "path": path,
                "aliases": [],
                "options": copy.deepcopy(expected.get(path, [])),
            }
            for path in CHECKER._expected_paths(manifest["commands"], surface)
        }
        return {
            "schema_version": 4,
            "surface": surface,
            "commands": list(commands.values()),
        }

    def test_only_a_transported_document_is_exempt_from_snake_case(self) -> None:
        """The exemption covers a shared schema's names, not a whole command.

        ``doctor`` publishes a CLI-owned payload with one transported object
        inside it, so exempting the command would have let a future CLI-owned
        key arrive in camelCase unnoticed. The exemption is a pointer to the
        subtree, and everything beside it is still held to the rule.
        """
        exemptions = self.manifest["payload_property_exemptions"]
        self.assertEqual(set(exemptions), {"shared_schema_document"})
        self.assertEqual(
            exemptions["shared_schema_document"]["properties"],
            ["doctor.features", "mixing-preset", "voice-preset"],
        )
        self.assertTrue(exemptions["shared_schema_document"]["reason"].strip())

        # Outside the pointer the rule still bites, on the very same command.
        outside = copy.deepcopy(self.manifest)
        doctor = next(item for item in outside["active_paths"] if item["path"] == "doctor")
        keys = doctor["payloads"]["success"]["keys"]
        keys["hardwareConcurrency"] = keys.pop("hardware_concurrency")
        self.assertTrue(
            any(
                "doctor:hardwareConcurrency" in error and "snake_case" in error
                for error in CHECKER.validate_manifest(outside)
            ),
        )

        # Non-vacuity: without the entry the transported names are rejected, so
        # the clean baseline above cannot be passing for want of a check.
        without = copy.deepcopy(self.manifest)
        without["payload_property_exemptions"]["shared_schema_document"]["properties"] = [
            "mixing-preset",
            "voice-preset",
        ]
        self.assertTrue(
            any(
                "doctor:instrumentParamAutomation" in error
                for error in CHECKER.validate_manifest(without)
            ),
        )

    def test_an_exemption_that_suppresses_nothing_is_rejected(self) -> None:
        """An exemption expires with its divergence.

        A stale entry is not inert: it keeps asserting a reviewed decision about
        a name, so the next property to take that name inherits the blessing
        without anyone looking at it again.
        """
        stale = copy.deepcopy(self.manifest)
        stale["payload_property_exemptions"]["shared_schema_document"]["properties"].append(
            "resample"
        )
        self.assertTrue(
            any(
                "'resample' suppressed nothing" in error
                for error in CHECKER.validate_manifest(stale)
            ),
        )

        blank = copy.deepcopy(self.manifest)
        blank["payload_property_exemptions"]["shared_schema_document"]["reason"] = "   "
        self.assertTrue(
            any(
                "reason: expected a non-empty string" in error
                for error in CHECKER.validate_manifest(blank)
            ),
        )

    def test_no_shared_command_is_left_unpinned(self) -> None:
        """Every shared command's success keys are pinned, and the set is closed.

        A command classified as shared but left pending publishes whatever the
        two surfaces happen to agree on that day. The set is asserted empty
        rather than enumerated, so a command arriving unpinned fails here
        instead of being read as a known gap.
        """
        pending = {
            path
            for path, record in self.manifest["commands"].items()
            if record["classification"] == "shared" and record["status"] == "pending"
        }
        self.assertEqual(pending, set())

    def test_every_one_sided_command_states_why(self) -> None:
        """A command on one front-end only carries its own justification.

        Without it the ledger records a classification and not a decision, so
        "deliberately one-sided" and "nobody has ported it yet" are spelled the
        same and the difference has to be re-derived from commit messages.
        """
        for path, record in self.manifest["commands"].items():
            if record["classification"] == "shared":
                self.assertNotIn("reason", record, path)
                continue
            self.assertIn(record["reason_kind"], {"by_design", "unported"}, path)
            self.assertGreaterEqual(len(record["reason"].strip()), 24, path)

    def _with_one_sided_sections(self) -> dict:
        """The manifest with ``sections`` recorded as a by-design variant.

        Both front-ends ship every command alike, so the ledger holds no
        one-sided record for the reason rules to be exercised on; this copy
        stands one in, valid as written, for each test to break one way.
        """
        candidate = copy.deepcopy(self.manifest)
        candidate["commands"]["sections"] = {
            "classification": "intentional_variant",
            "status": "intentional_variant",
            "option_status": "pending",
            "reason_kind": "by_design",
            "reason": "both front-ends take the same options, but the payloads differ by design",
        }
        candidate["active_paths"] = [
            contract for contract in candidate["active_paths"] if contract["path"] != "sections"
        ]
        del candidate["inventory"]["expected_options"]["sections"]
        self.assertEqual(CHECKER.validate_manifest(copy.deepcopy(candidate)), [])
        return candidate

    def test_unported_commands_are_enumerated(self) -> None:
        """The open CLI gaps are a closed list, so closing one is a diff here.

        Asserted as a set rather than a count: a port that lands without its
        ledger row, and a row retitled by_design without the port, both fail
        naming the command.

        Both sets are currently empty, and an empty set is the one value that
        could also mean the query stopped finding anything. The injected
        variant is what separates those: the same query has to find it.
        """

        def by_kind(manifest: dict, kind: str) -> set[str]:
            return {
                path
                for path, record in manifest["commands"].items()
                if record.get("reason_kind") == kind
            }

        self.assertEqual(by_kind(self.manifest, "unported"), set())
        self.assertEqual(by_kind(self.manifest, "by_design"), set())
        self.assertEqual(by_kind(self._with_one_sided_sections(), "by_design"), {"sections"})

    def test_a_missing_reason_is_rejected(self) -> None:
        candidate = self._with_one_sided_sections()
        candidate["commands"]["sections"].pop("reason")
        errors = CHECKER.validate_manifest(candidate)
        self.assertTrue(
            any("commands.sections: missing keys reason" in error for error in errors),
            errors,
        )

    def test_a_shared_command_may_not_carry_a_reason(self) -> None:
        candidate = copy.deepcopy(self.manifest)
        candidate["commands"]["version"]["reason_kind"] = "by_design"
        candidate["commands"]["version"]["reason"] = "x" * 30
        errors = CHECKER.validate_manifest(candidate)
        self.assertTrue(
            any("commands.version: unknown keys reason, reason_kind" in error for error in errors),
            errors,
        )

    def test_an_intentional_variant_may_not_be_unported(self) -> None:
        candidate = self._with_one_sided_sections()
        candidate["commands"]["sections"]["reason_kind"] = "unported"
        errors = CHECKER.validate_manifest(candidate)
        self.assertTrue(any("not an unclosed gap" in error for error in errors), errors)

    def test_a_reason_too_short_to_say_anything_is_rejected(self) -> None:
        candidate = self._with_one_sided_sections()
        candidate["commands"]["sections"]["reason"] = "TODO"
        errors = CHECKER.validate_manifest(candidate)
        self.assertTrue(any("commands.sections.reason" in error for error in errors), errors)

    def test_a_reason_citing_a_function_the_package_does_not_export_is_rejected(self) -> None:
        """A route a reason sends the caller down must exist on the Python side."""
        candidate = self._with_one_sided_sections()
        candidate["commands"]["sections"]["reason"] = (
            "a librosa-style primitive; a Python caller reaches it as libsonare.constant_q()"
        )
        errors = CHECKER.validate_manifest(candidate)
        self.assertIn(
            "manifest.commands.sections.reason: cites libsonare.constant_q(), "
            "which the Python package does not export",
            errors,
        )

    def test_a_reason_cites_a_function_through_the_package_name(self) -> None:
        """A bare name cannot be resolved, so it cannot be checked either."""
        candidate = self._with_one_sided_sections()
        candidate["commands"]["sections"]["reason"] = (
            "a librosa-style primitive; a Python caller reaches it as cqt()"
        )
        errors = CHECKER.validate_manifest(candidate)
        self.assertIn(
            "manifest.commands.sections.reason: cites cqt(); "
            "write a library entry point as libsonare.<name>()",
            errors,
        )

    def test_every_function_a_reason_cites_is_resolved(self) -> None:
        """Each citation is resolved against the package: exported, it passes; unexported, it fails.

        No reason in the ledger cites a function today, so the citations are written into one.
        """
        schema = sys.modules["cli_contract_schema"]
        candidate = self._with_one_sided_sections()
        candidate["commands"]["sections"]["reason"] = (
            "a Python caller reaches the form through libsonare.cqt() and libsonare.vqt()"
        )
        resolved = CHECKER.validate_manifest(copy.deepcopy(candidate))
        self.assertEqual([e for e in resolved if "commands.sections.reason" in e], [])
        with mock.patch.object(schema, "_python_package_exports", return_value=frozenset()):
            errors = CHECKER.validate_manifest(candidate)
        unresolved = [e for e in errors if "which the Python package does not export" in e]
        self.assertEqual(len(unresolved), 2, errors)

    def test_a_requires_entry_names_a_build_feature_the_binary_can_report(self) -> None:
        """A gate the capability descriptor cannot name is one nothing can satisfy.

        The manifest and ``doctor --json`` share one vocabulary on purpose: a
        name only the manifest knows would gate a command on a feature no
        binary ever reports off, which reads as a gate that is always
        satisfied rather than as a mistake.
        """
        candidate = copy.deepcopy(self.manifest)
        candidate["commands"]["repair"]["requires"] = ["masteringChain"]
        errors = CHECKER.validate_manifest(candidate)
        self.assertTrue(
            any("unknown build feature 'masteringChain'" in error for error in errors),
            errors,
        )

    def test_a_requires_entry_must_be_a_sorted_unique_list(self) -> None:
        for value in (["mixing", "mastering"], ["mixing", "mixing"], [], "mixing"):
            with self.subTest(value=value):
                candidate = copy.deepcopy(self.manifest)
                candidate["commands"]["repair"]["requires"] = value
                errors = CHECKER.validate_manifest(candidate)
                self.assertTrue(
                    any("commands.repair.requires" in error for error in errors),
                    (value, errors),
                )

    def test_every_gated_command_declares_the_feature_that_gates_it(self) -> None:
        """The build options that change the native command set are a closed set.

        Asserted per feature rather than as one total, so a whole gate losing
        its rows fails naming the gate. A command added inside one of those
        gates without a ``requires`` row fails here rather than waiting for
        someone to configure a feature-off build.

        The counts are not readable off the ``#ifdef`` blocks alone. Most rows
        follow the registry gates in tools/cli/sonare_cli_registry.cpp and the
        ``#if`` in tools/cli/sonare_cli_processing.cpp, whose pitch-editor block
        holds seven commands, while ``pitchEditor`` is nine: two commands declare
        both features, in the gate's two different shapes. ``transcribe`` sits
        inside the arrangement gate and stays listed, answering NOT_SUPPORTED
        without the pitch editor; ``tune-to-midi`` is gated on both and is absent
        from the command table without either.
        """
        declared: dict[str, int] = {}
        for record in self.manifest["commands"].values():
            for feature in record.get("requires") or ():
                declared[feature] = declared.get(feature, 0) + 1
        self.assertEqual(
            declared,
            {
                "mastering": 16,
                "mixing": 3,
                "mixingAssistant": 1,
                "acousticSim": 3,
                "fx": 3,
                "arrangement": 14,
                "pitchEditor": 10,
                "voiceChanger": 4,
                "playback": 1,
            },
        )

    def test_a_disabled_feature_stops_its_commands_being_demanded(self) -> None:
        """The axis in both directions, against the real manifest.

        Without the second half this would pass on a filter that dropped every
        path, and without the third on one that dropped none: a gated command
        must leave the required set when its feature is off, stay in it when
        the feature is on, and an unrelated command must be untouched either
        way.
        """
        commands = self.manifest["commands"]
        full = CHECKER._expected_paths(commands, "native")
        reduced = CHECKER._expected_paths(commands, "native", frozenset({"pitchEditor"}))
        self.assertIn("pitch-correct", full)
        self.assertNotIn("pitch-correct", reduced)
        self.assertIn("normalize", full)
        self.assertIn("normalize", reduced)
        # The stub shape leaves the command listed, so it must be tolerated
        # rather than merely undemanded -- otherwise it reads as unclassified.
        tolerated = CHECKER._tolerated_paths(commands, "native", frozenset({"pitchEditor"}))
        self.assertIn("pitch-correct", tolerated)
        self.assertNotIn("normalize", tolerated)
        self.assertEqual(CHECKER._tolerated_paths(commands, "native"), set())

    def test_all_shared_paths_have_active_canonical_option_contracts(self) -> None:
        shared = {
            path
            for path, record in self.manifest["commands"].items()
            if record["classification"] == "shared"
        }
        self.assertEqual(len(shared), 119)
        self.assertEqual(set(self.manifest["inventory"]["expected_options"]), shared)
        for path in shared:
            self.assertEqual(self.manifest["commands"][path]["option_status"], "active", path)
            expected = self.manifest["inventory"]["expected_options"][path]
            self.assertEqual(
                [option["name"] for option in expected],
                sorted(option["name"] for option in expected),
                path,
            )
        for path, record in self.manifest["commands"].items():
            if record["classification"] != "shared":
                self.assertEqual(record["option_status"], "pending", path)

        for contract in self.manifest["active_paths"]:
            self.assertEqual(
                contract["options"],
                self.manifest["inventory"]["expected_options"][contract["path"]],
                contract["path"],
            )

    def test_shared_option_snapshot_is_deterministic_and_normalized(self) -> None:
        native = self._fake_inventory(self.manifest, "native")
        python = self._fake_inventory(self.manifest, "python")
        first = CHECKER._build_shared_option_snapshot(native, python, self.manifest)

        # Registration order and alias order are surface details; the
        # committed snapshot must not depend on either one.
        for inventory in (native, python):
            command = next(
                command for command in inventory["commands"] if command["path"] == "estimate-room"
            )
            command["options"].reverse()
            for option in command["options"]:
                option["aliases"].reverse()
        second = CHECKER._build_shared_option_snapshot(native, python, self.manifest)
        self.assertEqual(first, second)
        self.assertEqual(
            json.dumps(first, indent=2, ensure_ascii=False),
            json.dumps(second, indent=2, ensure_ascii=False),
        )
        self.assertEqual(first, self.manifest["inventory"]["expected_options"])

    def test_shared_option_snapshot_rejects_missing_malformed_and_mismatched_input(
        self,
    ) -> None:
        native = self._fake_inventory(self.manifest, "native")
        python = self._fake_inventory(self.manifest, "python")

        # Snapshot generation is intentionally usable before option
        # promotion: a semantically pending path must still reject drift.
        pre_activation = copy.deepcopy(self.manifest)
        pre_activation["commands"]["bpm"]["option_status"] = "pending"
        mismatch = copy.deepcopy(native)
        next(command for command in mismatch["commands"] if command["path"] == "bpm")["options"][0][
            "default"
        ] = True
        with self.assertRaisesRegex(ValueError, "inventory.shared.bpm"):
            CHECKER._build_shared_option_snapshot(mismatch, python, pre_activation)

        missing = copy.deepcopy(native)
        missing["commands"] = [
            command for command in missing["commands"] if command["path"] != "bpm"
        ]
        with self.assertRaisesRegex(ValueError, "missing classified path bpm"):
            CHECKER._build_shared_option_snapshot(missing, python, self.manifest)

        malformed = copy.deepcopy(native)
        del next(command for command in malformed["commands"] if command["path"] == "bpm")[
            "options"
        ][0]["required"]
        with self.assertRaisesRegex(ValueError, "malformed option metadata"):
            CHECKER._build_shared_option_snapshot(malformed, python, self.manifest)

    def test_emit_shared_option_snapshot_mode_only_runs_inventory_dumps(self) -> None:
        native = self._fake_inventory(self.manifest, "native")
        python = self._fake_inventory(self.manifest, "python")

        def fake_run(surface, _executable, argv, _timeout):
            self.assertEqual(argv, ["--dump-cli-contract"])
            return {
                "returncode": 0,
                "stdout": json.dumps(native if surface == "native" else python),
                "stderr": "",
                "error": "",
            }

        stdout = StringIO()
        stderr = StringIO()
        with (
            mock.patch.object(CHECKER, "_run", fake_run),
            redirect_stdout(stdout),
            redirect_stderr(stderr),
        ):
            result = CHECKER.main(
                [
                    "--manifest",
                    str(CHECKER.DEFAULT_MANIFEST),
                    "--native",
                    "native",
                    "--python",
                    "python",
                    "--emit-shared-option-snapshot",
                ]
            )
        self.assertEqual(result, 0)
        self.assertEqual(stderr.getvalue(), "")
        snapshot = json.loads(stdout.getvalue())
        self.assertEqual(snapshot, self.manifest["inventory"]["expected_options"])
        self.assertEqual(
            stdout.getvalue(),
            json.dumps(snapshot, indent=2, ensure_ascii=False) + "\n",
        )

    def test_inventory_keys_are_snake_case(self) -> None:
        """The inventory is CLI output, so a camelCase key fails even when expected."""
        clean = self._fake_inventory(copy.deepcopy(self.manifest), "native")
        errors, _ = CHECKER._validate_inventory(clean, "native")
        self.assertFalse([error for error in errors if "snake_case" in error])

        drifted = copy.deepcopy(clean)
        drifted["schemaVersion"] = drifted.pop("schema_version")
        option = next(
            option
            for command in drifted["commands"]
            for option in command["options"]
            if option.get("domain")
        )
        option["domain"]["exclusiveMinimum"] = option["domain"].pop("exclusive_minimum")
        errors, _ = CHECKER._validate_inventory(drifted, "native")
        snake = [error for error in errors if "snake_case" in error]
        self.assertTrue(any("inventory.native.schemaVersion" in error for error in snake))
        self.assertTrue(
            any(error.split(":")[0].endswith(".domain.exclusiveMinimum") for error in snake)
        )

    def test_active_option_inventory_rejects_shared_and_one_sided_drift(self) -> None:
        """Canonical metadata catches equal drift; cross-surface catches asymmetric drift."""
        manifest = copy.deepcopy(self.manifest)
        native = self._fake_inventory(manifest, "native")
        python = self._fake_inventory(manifest, "python")

        def run_inventory(inventory, surface):
            report: list[tuple[str, str]] = []

            def fake_run(_surface, _executable, _argv, _timeout):
                return {
                    "returncode": 0,
                    "stdout": json.dumps(inventory),
                    "stderr": "",
                    "error": "",
                }

            with mock.patch.object(CHECKER, "_run", fake_run):
                CHECKER._inventory_checks(surface, "unused", manifest, 1.0, report)
            return [message for _, message in report]

        # The same wrong default on both surfaces must fail against the
        # manifest's canonical expected_options map.
        for inventory in (native, python):
            version = next(
                command for command in inventory["commands"] if command["path"] == "version"
            )
            version["options"][0]["default"] = True
        self.assertTrue(
            any(
                "version: active option schema differs" in message
                for message in run_inventory(native, "native")
            )
        )
        self.assertTrue(
            any(
                "version: active option schema differs" in message
                for message in run_inventory(python, "python")
            )
        )

        # A one-sided metadata drift must be reported by the
        # explicit native/Python active-inventory comparison.
        for field, value in (
            ("default", True),
            ("type", "path"),
            ("aliases", ["v"]),
            ("repeatable", True),
            ("required", True),
        ):
            left = self._fake_inventory(manifest, "native")
            right = self._fake_inventory(manifest, "python")
            left_version = next(
                command for command in left["commands"] if command["path"] == "version"
            )
            left_version["options"][0][field] = value
            report: list[tuple[str, str]] = []
            CHECKER._compare_active_inventory_options(
                {command["path"]: command for command in left["commands"]},
                {command["path"]: command for command in right["commands"]},
                manifest,
                report,
            )
            self.assertTrue(
                any("inventory.shared.version" in message for _, message in report),
                (field, report),
            )

    def test_malformed_expected_active_option_is_a_schema_error(self) -> None:
        candidate = copy.deepcopy(self.manifest)
        del candidate["inventory"]["expected_options"]["version"][0]["type"]
        errors = CHECKER.validate_manifest(candidate)
        self.assertTrue(any("expected_options.version[0]" in error for error in errors), errors)

        candidate = copy.deepcopy(self.manifest)
        candidate["inventory"]["expected_options"]["version"][0] = {"name": "json"}
        report: list[tuple[str, str]] = []
        inventory = self._fake_inventory(self.manifest, "native")
        with mock.patch.object(
            CHECKER,
            "_run",
            return_value={
                "returncode": 0,
                "stdout": json.dumps(inventory),
                "stderr": "",
                "error": "",
            },
        ):
            CHECKER._inventory_checks("native", "unused", candidate, 1.0, report)
        self.assertTrue(
            any("malformed option metadata" in message for _, message in report),
            report,
        )

        inventory = self._fake_inventory(self.manifest, "native")
        version = next(command for command in inventory["commands"] if command["path"] == "version")
        del version["options"][0]["required"]
        report.clear()
        with mock.patch.object(
            CHECKER,
            "_run",
            return_value={
                "returncode": 0,
                "stdout": json.dumps(inventory),
                "stderr": "",
                "error": "",
            },
        ):
            CHECKER._inventory_checks("native", "unused", self.manifest, 1.0, report)
        self.assertTrue(
            any("missing keys required" in message for _, message in report),
            report,
        )
        self.assertTrue(
            any("malformed option metadata" in message for _, message in report),
            report,
        )

        candidate = copy.deepcopy(self.manifest)
        candidate["inventory"]["expected_options"]["version"][0]["type"] = []
        errors = CHECKER.validate_manifest(candidate)
        self.assertTrue(any("unknown type token" in error for error in errors), errors)

    def test_required_and_repeatable_defaults_are_schema_contracts(self) -> None:
        # A required path is allowed to have no default; this is exercised by
        # project.validate.in in the canonical manifest as well.
        required = {
            "name": "input",
            "type": "path",
            "value": "required",
            "default": None,
            "stated_default": None,
            "aliases": [],
            "repeatable": False,
            "required": True,
            "domain": None,
        }
        errors: list[str] = []
        CHECKER._validate_option(required, "required", errors)
        self.assertEqual(errors, [])

        required["default"] = "input.wav"
        errors.clear()
        CHECKER._validate_option(required, "required", errors)
        self.assertTrue(any("required option needs a null default" in error for error in errors))

        required["default"] = None
        required["value"] = "maybe"
        errors.clear()
        CHECKER._validate_option(required, "required", errors)
        self.assertTrue(any("required.value: expected one of" in error for error in errors), errors)
        required["value"] = "required"

        repeatable = {
            "name": "set",
            "type": "string",
            "value": "required",
            "default": [],
            "stated_default": None,
            "aliases": [],
            "repeatable": True,
            "required": False,
            "domain": None,
        }
        errors.clear()
        CHECKER._validate_option(repeatable, "repeatable", errors)
        self.assertEqual(errors, [])

        repeatable["default"] = "value"
        errors.clear()
        CHECKER._validate_option(repeatable, "repeatable", errors)
        self.assertTrue(
            any("repeatable option needs an empty array default" in error for error in errors)
        )

        optional_number = {
            "name": "semitones",
            "type": "number",
            "value": "required",
            "default": None,
            "stated_default": None,
            "aliases": [],
            "repeatable": False,
            "required": False,
            "domain": None,
        }
        errors.clear()
        CHECKER._validate_option(optional_number, "optional_number", errors)
        self.assertEqual(errors, [])

    def test_missing_required_metadata_is_reported_without_key_error(self) -> None:
        candidate = copy.deepcopy(self.manifest)
        del candidate["active_paths"][0]["options"][0]["required"]
        errors = CHECKER.validate_manifest(candidate)
        self.assertTrue(
            any("active_paths[0].options[0]: missing keys required" in error for error in errors),
            errors,
        )

    def test_active_option_inventory_normalizes_only_option_and_alias_order(
        self,
    ) -> None:
        options = [
            {
                "name": "zeta",
                "type": "string",
                "value": "required",
                "default": "",
                "stated_default": None,
                "aliases": ["z", "zz"],
                "repeatable": False,
                "required": False,
                "domain": {
                    "choices": ["one", "two"],
                    "minimum": None,
                    "exclusive_minimum": False,
                    "maximum": None,
                    "exclusive_maximum": False,
                    "names": [],
                },
            },
            {
                "name": "alpha",
                "type": "number",
                "value": "required",
                "default": [],
                "stated_default": None,
                "aliases": ["a"],
                "repeatable": True,
                "required": False,
                "domain": None,
            },
        ]
        reordered = [copy.deepcopy(options[0]), copy.deepcopy(options[1])]
        reordered[0]["aliases"].reverse()
        reordered.reverse()
        self.assertEqual(
            CHECKER._normalized_option_inventory(options),
            CHECKER._normalized_option_inventory(reordered),
        )
        # `reordered` is reversed, so index 0 is the option without a domain and
        # index 1 is the one that declares it. Drifting each in turn covers both
        # directions of the case this field exists to surface: an option one
        # surface narrows and the other does not.
        for index, field, value in (
            (0, "type", "path"),
            (0, "default", "drifted"),
            (0, "aliases", ["different"]),
            (0, "repeatable", False),
            (0, "value", "optional"),
            (
                0,
                "domain",
                {
                    "choices": ["one", "two"],
                    "minimum": None,
                    "exclusive_minimum": False,
                    "maximum": None,
                    "exclusive_maximum": False,
                    "names": [],
                },
            ),
            (1, "domain", None),
            (
                1,
                "domain",
                {
                    "choices": ["one", "two"],
                    "minimum": None,
                    "exclusive_minimum": False,
                    "maximum": None,
                    "exclusive_maximum": False,
                    "names": ["major"],
                },
            ),
            (
                1,
                "domain",
                {
                    "choices": ["one", "three"],
                    "minimum": None,
                    "exclusive_minimum": False,
                    "maximum": None,
                    "exclusive_maximum": False,
                    "names": [],
                },
            ),
        ):
            drifted = copy.deepcopy(reordered)
            drifted[index][field] = value
            self.assertNotEqual(
                CHECKER._normalized_option_inventory(options),
                CHECKER._normalized_option_inventory(drifted),
                f"{field}[{index}]",
            )


class ProjectCompileDiagnosticVariantTest(unittest.TestCase):
    """A diagnostic with no target omits ``target_id`` rather than writing 0 or null."""

    FULL: ClassVar[dict[str, str]] = {
        "code": "integer",
        "severity": "integer",
        "target_id": "integer",
        "message": "string",
    }

    @classmethod
    def setUpClass(cls) -> None:
        cls.manifest = CHECKER.load_manifest(CHECKER.DEFAULT_MANIFEST)

    def _with_items(self, items: object) -> list[str]:
        candidate = copy.deepcopy(self.manifest)
        compile_path = next(
            item for item in candidate["active_paths"] if item["path"] == "project.compile"
        )
        compile_path["payloads"]["success"]["keys"]["diagnostics"]["items"] = items
        return [e for e in CHECKER.validate_manifest(candidate) if "diagnostics.items" in e]

    def _variant(self, *dropped: str) -> dict[str, object]:
        keys = {k: v for k, v in self.FULL.items() if k not in dropped}
        return {"type": "object", "keys": keys}

    def test_targetless_variant_is_accepted(self) -> None:
        self.assertEqual(
            self._with_items({"one_of": [self._variant(), self._variant("target_id")]}), []
        )

    def test_variant_union_must_equal_the_canonical_keys(self) -> None:
        errors = self._with_items({"one_of": [self._variant("target_id")]})
        self.assertTrue(any("canonical keys differ" in e for e in errors), errors)

    def test_variant_must_be_closed(self) -> None:
        errors = self._with_items({"one_of": [self._variant(), {"type": "object"}]})
        self.assertTrue(
            any("one_of[1]" in e and "closed object schema" in e for e in errors), errors
        )

    def test_variant_may_drop_only_an_absentable_key(self) -> None:
        errors = self._with_items({"one_of": [self._variant(), self._variant("code")]})
        self.assertTrue(any("drops code" in e for e in errors), errors)

    def test_a_stand_in_for_no_target_fails_on_both_front_ends(self) -> None:
        compile_path = next(
            item for item in self.manifest["active_paths"] if item["path"] == "project.compile"
        )
        case = next(c for c in compile_path["cases"] if c["id"] == "no_timeline")

        def run(target: object, surface: str) -> list[tuple[str, str]]:
            diagnostic: dict[str, object] = {
                "code": "clipOverlap",
                "severity": "warning",
                "message": "m",
            }
            if target is not ...:
                diagnostic["target_id"] = target
            payload = {
                "has_timeline": False,
                "diagnostic_count": 1,
                "diagnostics": [diagnostic],
                "messages": "m",
            }
            report: list[tuple[str, str]] = []
            CHECKER._validate_case_payload(
                "project.compile",
                case,
                payload,
                compile_path,
                surface,
                f"{surface}.project.compile.no_timeline",
                report,
            )
            return [r for r in report if r[0] == "fail"]

        for surface in ("native", "python"):
            for stand_in in (None, 0):
                with self.subTest(surface=surface, target_id=stand_in):
                    self.assertTrue(run(stand_in, surface))
            # Non-vacuity: an omitted key and a real id both pass.
            self.assertEqual(run(..., surface), [])
            self.assertEqual(run(7, surface), [])


class PythonNullKeysTest(unittest.TestCase):
    """A case may let the Python front end carry null where native omits a key, and nothing more."""

    @classmethod
    def setUpClass(cls) -> None:
        cls.manifest = CHECKER.load_manifest(CHECKER.DEFAULT_MANIFEST)
        cls.contract = next(c for c in cls.manifest["active_paths"] if c["path"] == "meter")
        cls.case = next(c for c in cls.contract["cases"] if c["id"] == "silent")

    def _payload(self, **changes: object) -> dict[str, object]:
        payload: dict[str, object] = {
            "peak_db": -120.0,
            "rms_db": -120.0,
            "true_peak_db": -120.0,
            "clipping_ratio": 0.0,
            "silence_ratio": 1.0,
            "dc_offset": 0.0,
            "crest_factor_db": None,
        }
        payload.update(changes)
        return payload

    def _failures(self, surface: str, payload: dict[str, object]) -> list[str]:
        report: list[tuple[str, str]] = []
        CHECKER._validate_case_payload(
            "meter", self.case, payload, self.contract, surface, f"{surface}.meter.silent", report
        )
        return [message for status, message in report if status == "fail"]

    def _compare(self, native: dict[str, object], python: dict[str, object], case: object):
        return CHECKER._compare_payloads(
            "meter", native, python, self.manifest, "silent", False, case
        )

    def test_python_null_is_accepted_for_the_declared_key(self) -> None:
        self.assertEqual(self._failures("python", self._payload()), [])

    def test_native_null_is_still_refused(self) -> None:
        self.assertTrue(self._failures("native", self._payload()))

    def test_other_keys_are_not_loosened(self) -> None:
        self.assertTrue(self._failures("python", self._payload(clipping_ratio=None)))

    def test_comparison_reads_the_declared_null_as_omitted(self) -> None:
        native = self._payload()
        native.pop("crest_factor_db")
        self.assertIsNone(self._compare(native, self._payload(), self.case))
        self.assertIn("object keys differ", self._compare(native, self._payload(), {"id": "x"}))

    def test_comparison_still_sees_a_measured_value_native_lacks(self) -> None:
        native = self._payload()
        native.pop("crest_factor_db")
        python = self._payload(crest_factor_db=3.0)
        self.assertIn("object keys differ", self._compare(native, python, self.case))

    def test_declaration_needs_a_reason(self) -> None:
        candidate = copy.deepcopy(self.manifest)
        meter = next(c for c in candidate["active_paths"] if c["path"] == "meter")
        next(c for c in meter["cases"] if c["id"] == "silent")["python_null_keys"] = {"a": ""}
        self.assertTrue(any("python_null_keys" in e for e in CHECKER.validate_manifest(candidate)))


class MeasuredLevelSchemaTest(unittest.TestCase):
    """The measured tokens and the measured-pairs form: what each accepts and refuses."""

    SCHEMA: ClassVar[dict[str, object]] = {
        "keys": {
            "rms_db": "measured",
            "floor_db": "measured:-inf",
            "f0": {"type": "measured_pairs", "index": "f0_frame"},
            "rt60": {"type": "measured_pairs", "index": "rt60_band", "items": "measured:+inf"},
        }
    }
    FULL: ClassVar[dict[str, object]] = {
        "rms_db": -12.0,
        "floor_db": -60.0,
        "f0": [220.0, 221.5],
        "f0_frame": [0, 3],
        "rt60": [0.4, None],
        "rt60_band": [1, 2],
    }

    def _errors(self, **changes: object) -> list[str]:
        payload = dict(self.FULL)
        for key, value in changes.items():
            if value is ...:
                payload.pop(key)
            else:
                payload[key] = value
        return CHECKER.validate_payload(payload, self.SCHEMA, "m")

    @staticmethod
    def _schema_errors(schema: object) -> list[str]:
        errors: list[str] = []
        sys.modules["cli_contract_schema"]._validate_payload_schema(schema, "s", errors)
        return errors

    def test_the_full_record_and_its_schema_are_accepted(self) -> None:
        self.assertEqual(self._schema_errors(self.SCHEMA), [])
        self.assertEqual(self._errors(), [])

    def test_an_unmeasured_level_leaves_its_key_out(self) -> None:
        self.assertEqual(self._errors(rms_db=...), [])
        self.assertEqual(self._errors(floor_db=...), [])

    def test_a_bare_measured_level_refuses_null(self) -> None:
        errors = self._errors(rms_db=None)
        self.assertTrue(any("m.rms_db" in e for e in errors), errors)

    def test_a_suffixed_token_reads_null_as_its_named_end(self) -> None:
        self.assertEqual(self._errors(floor_db=None), [])
        errors = self._errors(floor_db="-inf")
        self.assertTrue(any("m.floor_db" in e for e in errors), errors)

    def test_a_pair_array_refuses_null_unless_its_items_name_an_end(self) -> None:
        errors = self._errors(f0=[220.0, None])
        self.assertTrue(any("m.f0[1]" in e for e in errors), errors)

    def test_a_pair_needs_one_index_per_value(self) -> None:
        errors = self._errors(f0_frame=[0])
        self.assertTrue(any("1 indices for 2 values in f0" in e for e in errors), errors)

    def test_pair_indices_strictly_ascend(self) -> None:
        for indices in ([3, 0], [2, 2]):
            with self.subTest(indices=indices):
                errors = self._errors(f0_frame=indices)
                self.assertTrue(any("strictly ascending" in e for e in errors), errors)
        errors = self._errors(f0_frame=[-1, 0])
        self.assertTrue(any("non-negative integers" in e for e in errors), errors)

    def test_a_pair_without_its_index_is_missing_a_key(self) -> None:
        errors = self._errors(f0_frame=...)
        self.assertTrue(any("missing keys f0_frame" in e for e in errors), errors)
        errors = self._errors(f0_frame=..., f0=...)
        self.assertTrue(any("missing keys f0, f0_frame" in e for e in errors), errors)

    def test_an_index_key_may_not_also_be_a_field(self) -> None:
        schema = copy.deepcopy(self.SCHEMA)
        schema["keys"]["f0_frame"] = "integer"
        errors = self._schema_errors(schema)
        self.assertTrue(any("also declared as a field" in e for e in errors), errors)

    def test_an_array_of_measured_entries_is_refused(self) -> None:
        errors = self._schema_errors({"keys": {"f0": {"type": "array", "items": "measured"}}})
        self.assertTrue(any("measured_pairs" in e for e in errors), errors)

    def test_a_measured_token_stands_alone(self) -> None:
        for token in ("measured|null", "number|measured:-inf"):
            with self.subTest(token=token):
                errors = self._schema_errors({"keys": {"level": token}})
                self.assertTrue(any("stands alone" in e for e in errors), errors)

    def test_a_pair_form_is_only_an_object_field(self) -> None:
        errors = self._schema_errors(
            {"type": "array", "items": {"type": "measured_pairs", "index": "i"}}
        )
        self.assertTrue(any("object field" in e for e in errors), errors)

    def test_a_pair_form_is_closed(self) -> None:
        for field in (
            {"type": "measured_pairs", "index": "Frame"},
            {"type": "measured_pairs", "index": "frame", "items": "measured"},
            {"type": "measured_pairs", "index": "frame", "extra": 1},
        ):
            with self.subTest(field=field):
                self.assertTrue(self._schema_errors({"keys": {"f0": field}}))


class WavToleranceArtifactTest(unittest.TestCase):
    """A tolerance artifact passes a last-bit difference and fails a changed render."""

    @classmethod
    def setUpClass(cls) -> None:
        cls.manifest = CHECKER.load_manifest(CHECKER.DEFAULT_MANIFEST)
        cls.contract = next(
            item for item in cls.manifest["active_paths"] if item["path"] == "voice-change"
        )
        artifacts = sys.modules["cli_contract_artifacts"]
        references = json.loads(artifacts.WAV_REFERENCES.read_text(encoding="utf-8"))
        cls.reference = base64.b64decode(references["voice-change.preset_wav"]["wav_base64"])
        with wave.open(io.BytesIO(cls.reference), "rb") as source:
            cls.params = source.getparams()
            frames = source.readframes(source.getnframes())
        cls.samples = list(struct.unpack(f"<{len(frames) // 2}h", frames))

    def _report(
        self, samples: list[int], rate: int | None = None, contract: object = None
    ) -> list[str]:
        buffer = io.BytesIO()
        with wave.open(buffer, "wb") as output:
            output.setnchannels(1)
            output.setsampwidth(2)
            output.setframerate(rate or self.params.framerate)
            output.writeframes(struct.pack(f"<{len(samples)}h", *samples))
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "out.wav"
            path.write_bytes(buffer.getvalue())
            report: list[tuple[str, str]] = []
            CHECKER._check_artifact(
                "preset_wav",
                contract or self.contract,
                None,
                {"voice_change_preset_output": str(path)},
                "t",
                report,
                "native-bin and python-lib",
            )
        return [message for _, message in report]

    def test_the_reference_and_a_last_bit_difference_pass(self) -> None:
        self.assertEqual(self._report(self.samples), [])
        nudged = [value + (1 if index % 7 == 0 else 0) for index, value in enumerate(self.samples)]
        self.assertEqual(self._report(nudged), [])

    def test_a_changed_render_fails_and_names_both_binaries(self) -> None:
        cases = {
            "gain": [round(value * 0.99) for value in self.samples],
            "shift": [0, *self.samples[:-1]],
        }
        for name, samples in cases.items():
            with self.subTest(change=name):
                messages = self._report(samples)
                self.assertTrue(any("past the tolerance" in m for m in messages), messages)
                self.assertTrue(any("native-bin and python-lib" in m for m in messages))

    def test_the_header_is_compared_exactly(self) -> None:
        for messages in (
            self._report(self.samples[:-1]),
            self._report(self.samples, rate=self.params.framerate + 1),
        ):
            self.assertTrue(any("does not match reference" in m for m in messages), messages)

    def test_a_reference_that_moved_is_refused(self) -> None:
        contract = copy.deepcopy(self.contract)
        contract["artifacts"]["preset_wav"]["reference_sha256"] = "0" * 64
        messages = self._report(self.samples, contract=contract)
        self.assertTrue(any("does not match its reference_sha256" in m for m in messages))

    def test_the_tolerance_is_bounded(self) -> None:
        for tolerance in (0, 0.01, "0.001"):
            with self.subTest(tolerance=tolerance):
                candidate = copy.deepcopy(self.manifest)
                contract = next(
                    item for item in candidate["active_paths"] if item["path"] == "voice-change"
                )
                contract["artifacts"]["preset_wav"]["tolerance_of_peak"] = tolerance
                errors = CHECKER.validate_manifest(candidate)
                self.assertTrue(any("tolerance_of_peak" in e for e in errors), errors)
        candidate = copy.deepcopy(self.manifest)
        contract = next(
            item for item in candidate["active_paths"] if item["path"] == "voice-change"
        )
        contract["artifacts"]["preset_wav"]["sha256"] = "0" * 64
        errors = CHECKER.validate_manifest(candidate)
        self.assertTrue(any("unknown keys sha256" in e for e in errors), errors)


class DspArtifactTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        manifest = CHECKER.load_manifest(CHECKER.DEFAULT_MANIFEST)
        cls.eq = next(item for item in manifest["active_paths"] if item["path"] == "eq")
        cls.align = next(
            item for item in manifest["active_paths"] if item["path"] == "project.align-takes"
        )
        artifacts = sys.modules["cli_contract_artifacts"]
        cls.wav_references = json.loads(artifacts.WAV_REFERENCES.read_text(encoding="utf-8"))
        cls.json_references = json.loads(artifacts.JSON_REFERENCES.read_text(encoding="utf-8"))

    def _wav(self, key: str) -> tuple[wave._wave_params, list[int]]:
        entry = self.wav_references[f"eq.{key}"]
        with wave.open(io.BytesIO(base64.b64decode(entry["wav_base64"])), "rb") as source:
            params = source.getparams()
            frames = source.readframes(params.nframes)
        width = params.sampwidth
        codes = [
            int.from_bytes(frames[i : i + width], "little", signed=True)
            for i in range(0, len(frames), width)
        ]
        return params, codes

    def _write_pcm(self, params: wave._wave_params, codes: list[int]) -> bytes:
        buffer = io.BytesIO()
        with wave.open(buffer, "wb") as out:
            out.setparams(params)
            out.writeframes(
                b"".join(code.to_bytes(params.sampwidth, "little", signed=True) for code in codes)
            )
        return buffer.getvalue()

    def _check(
        self, contract: dict, key: str, data: bytes
    ) -> tuple[bytes | None, list[tuple[str, str]]]:
        report: list[tuple[str, str]] = []
        with tempfile.TemporaryDirectory() as directory:
            out = Path(directory) / "artifact"
            out.write_bytes(data)
            placeholder = contract["artifacts"][key]["placeholder"]
            output = CHECKER._check_artifact(
                key, contract, None, {placeholder: str(out)}, "test", report
            )
        return output, report

    def test_silence_is_exact_at_both_depths(self) -> None:
        for key in ("non_finite_wav", "non_finite_wav_24bit"):
            with self.subTest(artifact=key):
                params, codes = self._wav(key)
                self.assertEqual(self._check(self.eq, key, self._write_pcm(params, codes))[1], [])
                position = codes.index(0, 1)
                # A one-code error here must fail inside the finite-sample tolerance.
                codes[position] = 1
                _, report = self._check(self.eq, key, self._write_pcm(params, codes))
                self.assertEqual(
                    report, [("fail", f"test: sample {position} PCM code 1 must equal 0")]
                )

    def test_rails_are_exact_and_in_range_samples_have_one_lsb(self) -> None:
        key = "saturating_wav"
        params, codes = self._wav(key)
        for rail, delta in ((-32768, 1), (32767, -1)):
            with self.subTest(rail=rail):
                position = codes.index(rail)
                nudged = codes.copy()
                nudged[position] += delta
                _, report = self._check(self.eq, key, self._write_pcm(params, nudged))
                self.assertEqual(
                    report,
                    [
                        (
                            "fail",
                            f"test: sample {position} PCM code {rail + delta} must equal {rail}",
                        )
                    ],
                )
        codes[1] += 1
        _, report = self._check(self.eq, key, self._write_pcm(params, codes))
        self.assertEqual(report, [])
        codes[1] += 1
        _, report = self._check(self.eq, key, self._write_pcm(params, codes))
        self.assertEqual(
            report,
            [("fail", "test: sample 1 is 2 LSB from the reference, past the tolerance (1 LSB)")],
        )

    def test_peer_bytes_are_exact_even_when_both_match_the_tolerant_reference(self) -> None:
        key = "saturating_wav"
        params, codes = self._wav(key)
        native, report = self._check(self.eq, key, self._write_pcm(params, codes))
        self.assertEqual(report, [])
        codes[1] += 1
        python, report = self._check(self.eq, key, self._write_pcm(params, codes))
        self.assertEqual(report, [])
        self.assertIsInstance(native, bytes)
        self.assertIsInstance(python, bytes)
        case = ("eq", "saturating_samples")
        CHECKER._compare_artifact_outputs({case: native}, {case: python}, report)
        self.assertEqual(
            report, [("fail", "surface comparison: eq.saturating_samples: artifact bytes differ")]
        )

    def test_aligned_document_shape_and_coordinates(self) -> None:
        key = "aligned_project_other_rate"
        doc = copy.deepcopy(self.json_references[f"project.align-takes.{key}"])
        anchors = doc["warpMaps"][0]["anchors"]
        anchors[1]["sourceSample"] += 1e-8
        self.assertEqual(self._check(self.align, key, json.dumps(doc).encode())[1], [])
        anchors[1]["sourceSample"] += 1e-6
        _, report = self._check(self.align, key, json.dumps(doc).encode())
        self.assertEqual(len(report), 1)
        self.assertIn(".warpMaps[0].anchors[1].sourceSample", report[0][1])
        anchors.pop()
        _, report = self._check(self.align, key, json.dumps(doc).encode())
        self.assertEqual(len(report), 1)
        self.assertIn("array lengths differ", report[0][1])


if __name__ == "__main__":
    unittest.main()
