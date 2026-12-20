"""Stdlib self-tests for the ABI bump check's declaration comparison."""

from __future__ import annotations

import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import check_abi_bumps as check

TAG = """
#define SONARE_X_ABI_VERSION 2u
#define SONARE_X_MAX 8
typedef struct SonareThing SonareThing;
/// Options.
typedef struct {
  int a;  // first
  float b;
} SonareXOptions;
typedef enum { SONARE_X_A = 0, SONARE_X_B = 1 } SonareXMode;
SonareError sonare_x_run(SonareThing* thing, const SonareXOptions* options);
"""


def _changed(tree: str, tag: str = TAG) -> list[str]:
    return check.changed([tag], [tag], [tree])


class ChangedTest(unittest.TestCase):
    def test_comments_formatting_additions_and_counter_do_not_count(self) -> None:
        tree = TAG.replace("2u", "3u").replace("int a;  // first", "int   a;") + (
            "SonareError sonare_x_new(void);\n"
        )
        self.assertEqual(_changed(tree), [])

    def test_a_struct_field_change_counts(self) -> None:
        self.assertEqual(len(_changed(TAG.replace("float b;", "float b;\n  int c;"))), 1)

    def test_a_signature_change_or_removal_counts(self) -> None:
        tree = TAG.replace("const SonareXOptions* options", "int flags")
        self.assertEqual(len(_changed(tree)), 1)
        self.assertEqual(len(_changed(TAG.replace("SonareError sonare_x_run", "// "))), 1)

    def test_an_enum_may_grow_at_its_end_only(self) -> None:
        grown = TAG.replace("SONARE_X_B = 1 }", "SONARE_X_B = 1, SONARE_X_C = 2 }")
        self.assertEqual(_changed(grown), [])
        renumbered = TAG.replace("SONARE_X_B = 1", "SONARE_X_B = 2")
        self.assertEqual(_changed(renumbered), ["enum SonareXMode"])

    def test_a_renamed_opaque_handle_is_still_a_pointer(self) -> None:
        tree = TAG.replace("SonareThing", "SonareWidget")
        self.assertEqual(_changed(tree), [])

    def test_a_define_constant_change_counts(self) -> None:
        self.assertEqual(len(_changed(TAG.replace("MAX 8", "MAX 16"))), 1)

    def test_the_release_version_macros_do_not_count(self) -> None:
        tag = TAG + '#define SONARE_VERSION_MINOR 0\n#define SONARE_VERSION_STRING "2.0.0"\n'
        tree = tag.replace("MINOR 0", "MINOR 1").replace('"2.0.0"', '"2.1.0"')
        self.assertEqual(_changed(tree, tag), [])

    def test_a_declaration_moved_to_another_header_is_found_there(self) -> None:
        moved = "SonareError sonare_x_run(SonareThing* thing, const SonareXOptions* options);"
        rest = TAG.replace(moved, "")
        self.assertEqual(check.changed([TAG], [TAG], [rest, moved]), [])

    def test_cxx_namespaces_and_inline_bodies_are_looked_through(self) -> None:
        tag = "namespace a::b {\nstruct C { int x; };\nconstexpr int f(int v) { return v; }\n}\n"
        body = tag.replace("return v;", "return v + 1;")
        self.assertEqual(check.changed([tag], [tag], [body]), [])
        field = tag.replace("int x;", "long x;")
        self.assertEqual(len(check.changed([tag], [tag], [field])), 1)

    def test_every_public_header_has_one_owner(self) -> None:
        root = Path(__file__).resolve().parents[2]
        for header in (root / "include/sonare").glob("*.h"):
            self.assertIsNotNone(check._owner(str(header.relative_to(root))))
        self.assertEqual(check._owner("include/sonare/sonare_c_project_edit.h"), "project")
        self.assertEqual(check._owner("include/sonare/sonare_c_mixing.h"), "feature")


GROW_TAG = """
typedef struct {
  uint32_t struct_size;
  int32_t a;
  double b;
} SonareGrow;
"""
# Tag layout: struct_size@0, a@4, b@8, sizeof 16.
TAG_OFFSETS = {"struct_size": 0, "a": 4, "b": 8}


def _grow(tree: str, offsets: dict[str, int], *, growable: bool = True) -> list[str]:
    layouts = {"SonareGrow": check.Growable(16, offsets)} if growable else {}
    return check.changed([GROW_TAG], [GROW_TAG], [tree], layouts)


class GrowableTailTest(unittest.TestCase):
    def test_a_tail_append_past_the_tag_sizeof_is_an_addition(self) -> None:
        tree = GROW_TAG.replace("double b;", "double b;\n  int64_t c;")
        appended: list[str] = []
        layouts = {"SonareGrow": check.Growable(16, {**TAG_OFFSETS, "c": 16})}
        self.assertEqual(check.changed([GROW_TAG], [GROW_TAG], [tree], layouts, appended), [])
        self.assertEqual(appended, ["SonareGrow"])

    def test_growth_of_a_struct_that_is_not_growable_counts(self) -> None:
        tree = GROW_TAG.replace("double b;", "double b;\n  int64_t c;")
        self.assertEqual(len(_grow(tree, {**TAG_OFFSETS, "c": 16}, growable=False)), 1)

    def test_a_mid_struct_insertion_counts(self) -> None:
        tree = GROW_TAG.replace("int32_t a;", "int32_t a;\n  int32_t c;")
        self.assertEqual(len(_grow(tree, {"struct_size": 0, "a": 4, "c": 8, "b": 16})), 1)

    def test_a_tail_member_inside_the_tag_padding_counts(self) -> None:
        tag = GROW_TAG.replace("double b;", "int32_t b;")
        tree = tag.replace("int32_t b;", "int32_t b;\n  int32_t c;")
        # Tag sizeof 16 with b@8 and four bytes of tail padding; c lands at 12, inside it.
        layouts = {"SonareGrow": check.Growable(16, {**TAG_OFFSETS, "c": 12})}
        self.assertEqual(len(check.changed([tag], [tag], [tree], layouts)), 1)

    def test_a_type_change_of_an_existing_member_counts(self) -> None:
        tree = GROW_TAG.replace("int32_t a;", "uint32_t a;").replace(
            "double b;", "double b;\n  int64_t c;"
        )
        self.assertEqual(len(_grow(tree, {**TAG_OFFSETS, "c": 16})), 1)

    def test_a_reorder_counts(self) -> None:
        tree = GROW_TAG.replace("int32_t a;\n  double b;", "double b;\n  int32_t a;")
        self.assertEqual(len(_grow(tree, {"struct_size": 0, "b": 8, "a": 16})), 1)

    def test_a_removed_tail_member_counts(self) -> None:
        tree = GROW_TAG.replace("  double b;\n", "")
        self.assertEqual(len(_grow(tree, {"struct_size": 0, "a": 4})), 1)

    def test_growable_layouts_reads_the_tag_size_and_current_offsets(self) -> None:
        data = {
            "structs": {
                "SonareGrow": {
                    "growable": True,
                    "released_sizes": [16, 24],
                    "releases": {"v1": 16},
                    "fields": {"24": [{"name": "c", "offset": 16, "size": 8}]},
                },
                "SonareFixed": {"growable": False, "released_sizes": [8], "releases": {"v1": 8}},
            }
        }
        layouts = check.growable_layouts(data, "v1")
        self.assertEqual(layouts, {"SonareGrow": check.Growable(16, {"c": 16})})
        self.assertEqual(check.growable_layouts(data, "v0"), {})


if __name__ == "__main__":
    unittest.main()
