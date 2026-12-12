"""Stdlib self-tests for the C export check's pure parts."""

from __future__ import annotations

import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import check_c_exports as check


class ExportedEntriesTest(unittest.TestCase):
    def test_only_defined_sonare_text_symbols_are_read(self) -> None:
        elf = (
            "0000000000012340 T sonare_version\n"
            "0000000000012350 T helper_not_ours\n"
            "0000000000012360 D sonare_table\n"
            "                 U sonare_imported\n"
        )
        self.assertEqual(check.exported_entries(elf, mach_o=False), {"sonare_version"})

    def test_the_mach_o_underscore_is_dropped(self) -> None:
        macho = "0000000000001000 T _sonare_version\n0000000000001010 T __Z6helperv\n"
        self.assertEqual(check.exported_entries(macho, mach_o=True), {"sonare_version"})


class CompareTest(unittest.TestCase):
    def test_agreeing_sets_report_nothing(self) -> None:
        self.assertEqual(check.compare({"sonare_a"}, {"sonare_a"}), [])

    def test_a_missing_and_an_undeclared_export_are_both_named(self) -> None:
        self.assertEqual(
            check.compare({"sonare_a", "sonare_b"}, {"sonare_a", "sonare_c"}),
            ["declared but not exported: sonare_b", "exported but not declared: sonare_c"],
        )

    def test_an_empty_side_fails_rather_than_agreeing(self) -> None:
        self.assertEqual(len(check.compare(set(), set())), 2)

    def test_the_tree_headers_are_read(self) -> None:
        declared = check.declared_entries()
        self.assertGreater(len(declared), 1000)
        self.assertIn("sonare_engine_clip_init", declared)


class BaselineTest(unittest.TestCase):
    def test_comments_and_blank_lines_are_skipped(self) -> None:
        text = "# header\nsonare_a\n\nsonare_b\n"
        self.assertEqual(check.read_baseline(text), {"sonare_a", "sonare_b"})

    def test_a_released_name_missing_from_the_library_is_named(self) -> None:
        self.assertEqual(
            check.baseline_problems({"sonare_a", "sonare_old"}, {"sonare_a", "sonare_new"}),
            ["released but not exported: sonare_old"],
        )

    def test_an_empty_baseline_fails(self) -> None:
        self.assertEqual(len(check.baseline_problems(set(), {"sonare_a"})), 1)

    def test_the_committed_baseline_is_read(self) -> None:
        path = Path(__file__).resolve().parent / "exports-v2.0.0.txt"
        names = check.read_baseline(path.read_text(encoding="utf-8"))
        self.assertGreater(len(names), 1000)
        self.assertIn("sonare_engine_clip_init", names)


class FunctionLikeMacroTest(unittest.TestCase):
    def test_a_macro_sharing_a_declared_name_is_not_a_declaration(self) -> None:
        header = (
            "#define sonare_x_init(p) sonare_x_init_sized((p), sizeof(*(p)))\n"
            "void sonare_x_init(SonareX* x);\n"
            "void sonare_x_init_sized(SonareX* x, size_t size);\n"
            "#define sonare_y(p) \\\n  void sonare_z(int v);\n"
        )
        with tempfile.TemporaryDirectory() as tmp:
            (Path(tmp) / "include/sonare").mkdir(parents=True)
            (Path(tmp) / "include/sonare/sonare_c.h").write_text(header, encoding="utf-8")
            sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "parity"))
            from extractors import c_api

            ex = c_api.extract(Path(tmp))
        names = {f.raw_name: [p.type for p in f.params] for f in ex.functions}
        self.assertEqual(
            names,
            {"sonare_x_init": ["SonareX*"], "sonare_x_init_sized": ["SonareX*", "size_t"]},
        )


if __name__ == "__main__":
    unittest.main()
