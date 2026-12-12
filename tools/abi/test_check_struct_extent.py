"""Stdlib self-tests for the growable-struct entry scan, on small synthetic sources."""

from __future__ import annotations

import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import check_struct_extent as check

GROWABLE = {"SonareClip"}
CONTAINERS = {"SonareSpec"}
ENTRIES = {"sonare_set_clip", "sonare_set_clips", "sonare_set_spec", "sonare_clip_init"}


def _scan(text: str, *, output_tree: bool = False) -> list[str]:
    found = check.scan_text("x.cpp", text, GROWABLE, CONTAINERS, ENTRIES, output_tree=output_tree)
    return [f"{f.line}: {f.message}" for f in found]


class EntryTest(unittest.TestCase):
    def test_an_entry_reading_through_a_helper_passes(self) -> None:
        src = (
            "SonareError sonare_set_clip(SonareEngine* e, const SonareClip* clip) {\n"
            '  const SonareClip c = read_struct(clip, "clip");\n'
            "  return apply(e, c);\n"
            "}\n"
        )
        self.assertEqual(_scan(src), [])

    def test_an_entry_reading_an_array_through_a_helper_passes(self) -> None:
        src = (
            "SonareError sonare_set_clips(const SonareClip* clips, size_t n) {\n"
            '  auto all = read_struct_array<SonareClip>(clips, n, "clips");\n'
            "  return SONARE_OK;\n"
            "}\n"
        )
        self.assertEqual(_scan(src), [])

    def test_an_entry_forwarding_the_raw_pointer_is_reported(self) -> None:
        src = (
            "SonareError sonare_set_clip(SonareEngine* e, const SonareClip* clip) {\n"
            "  return apply_raw(e, clip);\n"
            "}\n"
            "SonareError apply_raw(SonareEngine* e, const SonareClip* clip) { return use(clip); }\n"
        )
        self.assertEqual(
            _scan(src),
            [
                "1: sonare_set_clip: parameter clip is not read through a helper",
                "4: SonareClip* outside a helper",
            ],
        )

    def test_a_stub_handing_the_pointer_to_the_unread_sink_passes(self) -> None:
        src = (
            "SonareError sonare_set_clip(SonareEngine* e, const SonareClip* clip) {\n"
            "  return refuse_not_compiled_in_handle<SonareEngine>(Feature::kEngine, e, clip);\n"
            "}\n"
        )
        self.assertEqual(_scan(src), [])

    def test_an_entry_forwarding_to_another_entry_passes(self) -> None:
        src = (
            "SonareError sonare_set_clips(const SonareClip* clip, size_t n) {\n"
            "  return sonare_set_clip(nullptr, clip);\n"
            "}\n"
            "SonareError sonare_set_clip(SonareEngine* e, const SonareClip* clip) {\n"
            '  auto c = read_struct(clip, "clip");\n'
            "  return SONARE_OK;\n"
            "}\n"
        )
        self.assertEqual(_scan(src), [])

    def test_a_forward_beside_a_raw_read_is_reported(self) -> None:
        src = (
            "SonareError sonare_set_clips(const SonareClip* clip, size_t n) {\n"
            "  if (clip->struct_size == 0) return SONARE_OK;\n"
            "  return sonare_set_clip(nullptr, clip);\n"
            "}\n"
            "SonareError sonare_set_clip(SonareEngine* e, const SonareClip* clip) {\n"
            '  auto c = read_struct(clip, "clip");\n'
            "  return SONARE_OK;\n"
            "}\n"
        )
        self.assertIn(
            "1: sonare_set_clips: parameter clip is not read through a helper", _scan(src)
        )

    def test_a_helper_on_another_argument_does_not_cover_the_parameter(self) -> None:
        src = (
            "SonareError sonare_set_clip(const SonareClip* clip) {\n"
            '  auto other = read_struct(&g_default, "x");\n'
            "  return use(*clip);\n"
            "}\n"
        )
        self.assertEqual(
            _scan(src), ["1: sonare_set_clip: parameter clip is not read through a helper"]
        )

    def test_a_reference_or_pointer_in_an_internal_function_is_reported(self) -> None:
        src = (
            "void check_clip(const SonareClip& clip) {}\n"
            "void walk(SonareClip c) { const SonareClip* p = &c; }\n"
            "void by_value(SonareClip clip) {}\n"
        )
        self.assertEqual(
            _scan(src), ["1: SonareClip& outside a helper", "2: SonareClip* outside a helper"]
        )

    def test_init_definitions_are_excluded(self) -> None:
        src = (
            "void (sonare_clip_init)(SonareClip* clip) { init_prefix(clip, 120); }\n"
            "void sonare_clip_init_sized(SonareClip* clip, size_t n) { init_prefix(clip, n); }\n"
            "void StructTraits<SonareClip>::init_defaults(SonareClip* p) noexcept {}\n"
        )
        self.assertEqual(_scan(src), [])

    def test_a_container_entry_needs_a_helper_call(self) -> None:
        bare = "SonareError sonare_set_spec(const SonareSpec* spec) { return use(spec); }\n"
        self.assertEqual(
            _scan(bare),
            ["1: sonare_set_spec: SonareSpec spec reaches a growable struct; no helper reads it"],
        )
        read = (
            "SonareError sonare_set_spec(const SonareSpec* spec) {\n"
            '  auto nodes = read_struct_array(spec->nodes, spec->node_count, "spec.nodes");\n'
            "  return SONARE_OK;\n"
            "}\n"
        )
        self.assertEqual(_scan(read), [])

    def test_comments_strings_and_lambdas_are_read_correctly(self) -> None:
        src = (
            "// const SonareClip* in a comment\n"
            'const char* s = "SonareClip* in a string";\n'
            "void f() { auto g = [](const SonareClip& c) { return c.id; }; }\n"
        )
        self.assertEqual(_scan(src), ["3: SonareClip& outside a helper"])

    def test_a_macro_body_with_unbalanced_braces_does_not_derail_the_scan(self) -> None:
        src = (
            "#define TRY \\\n  try {\n"
            "#define CATCH \\\n  } catch (...) {}\n"
            "SonareError sonare_set_clip(const SonareClip* clip) {\n"
            '  TRY auto c = read_struct(clip, "clip"); CATCH\n'
            "}\n"
        )
        self.assertEqual(_scan(src), [])


class CompareTest(unittest.TestCase):
    def test_a_struct_size_comparison_is_reported(self) -> None:
        src = (
            "void f(SonareX x, const SonareY* y) {\n"
            "  if (x.struct_size < sizeof(SonareX)) return;\n"
            "  if (sizeof(SonareY) != y->inner[0].struct_size) return;\n"
            "}\n"
        )
        self.assertEqual(
            _scan(src),
            [
                "2: struct_size compared outside the helpers",
                "3: struct_size compared outside the helpers",
            ],
        )

    def test_an_assignment_or_cast_is_not_a_comparison(self) -> None:
        src = (
            "void f(SonareX* x) {\n"
            "  x->struct_size = static_cast<uint32_t>(sizeof(SonareX));\n"
            "  uint32_t n = static_cast<uint32_t>(x->struct_size);\n"
            "}\n"
        )
        self.assertEqual(_scan(src), [])

    def test_a_retired_size_check_is_reported(self) -> None:
        src = 'void f(SonareX x) { require_struct_size(x.struct_size, 8, "x", "init"); }\n'
        self.assertEqual(_scan(src), ["1: retired size check require_struct_size"])

    def test_output_trees_may_compare_a_library_written_struct(self) -> None:
        written = "bool ok(const SonareOut& o) { return o.struct_size != sizeof(SonareOut); }\n"
        self.assertEqual(_scan(written, output_tree=True), [])
        self.assertEqual(len(_scan(written)), 1)
        grown = "bool ok(SonareClip o) { return o.struct_size != sizeof(SonareClip); }\n"
        self.assertEqual(len(_scan(grown, output_tree=True)), 1)

    def test_output_trees_do_not_report_caller_side_pointers(self) -> None:
        src = "void fill(const Napi::Object& o, SonareClip* out) { out->id = 1; }\n"
        self.assertEqual(_scan(src, output_tree=True), [])


class InitPointerTest(unittest.TestCase):
    def test_an_init_taken_as_a_function_pointer_is_reported_in_output_trees(self) -> None:
        src = (
            "void f() { make(&sonare_clip_init); make(&sonare_clip_init_sized); }\n"
            "void g(SonareClip c) { sonare_clip_init(&c); }\n"
        )
        self.assertEqual(
            _scan(src, output_tree=True), ["1: sonare_clip_init taken as a function pointer"]
        )


class TreeTest(unittest.TestCase):
    def test_the_graph_spec_is_a_container_of_its_growable_nodes(self) -> None:
        sys.path.insert(0, str(check.ROOT / "tools/parity"))
        from extractors import c_api

        records = c_api.extract(check.ROOT).records
        containers = check.containers_of(records, {"SonareEngineGraphNode"})
        self.assertIn("SonareEngineGraphSpec", containers)


if __name__ == "__main__":
    unittest.main()
