#!/usr/bin/env python3
"""Unit tests for Zeno.toml-driven scripts/classify_changes.py."""

from __future__ import annotations

import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from classify_changes import classify_paths, discover_workspace_packages


class ClassifyChangesTest(unittest.TestCase):
    def test_discovers_workspace_packages_from_manifests(self) -> None:
        pkgs = discover_workspace_packages()
        self.assertIn("core", pkgs)
        self.assertIn("runtime", pkgs)
        self.assertIn("alloc", pkgs)
        self.assertIn("std", pkgs)
        self.assertIn("cli", pkgs)
        self.assertNotIn("bench", pkgs)
        self.assertTrue(pkgs["std"].has_benchmark_dir)
        self.assertTrue(pkgs["alloc"].has_benchmark_dir)

    def test_docs_only_skips_platforms_and_seed(self) -> None:
        plan = classify_paths(["docs/reference/TESTING.md", "README.md", "compiler/AGENTS.md", ".gitignore"])
        self.assertEqual(plan.mode, "docs-only")
        self.assertFalse(plan.run_ci_platforms)
        self.assertFalse(plan.build_toolchain)
        self.assertFalse(plan.publish_seed)

    def test_std_src_change_derives_closure_from_manifests(self) -> None:
        plan = classify_paths(["lib/zeno/std/src/net.zn"])
        self.assertEqual(plan.mode, "pkg-scoped")
        self.assertTrue(plan.build_toolchain)
        self.assertFalse(plan.build_runtime)
        self.assertTrue(plan.publish_seed)
        self.assertEqual(plan.run_runtime_smokes, "none")
        self.assertEqual(plan.check_benchmarks, "lib/zeno/std")
        self.assertFalse(plan.run_ffi_smoke)
        self.assertFalse(plan.run_pipeline)
        self.assertEqual(plan.run_cross_os_check, "std")
        self.assertIn("std", plan.affected_packages)
        self.assertIn("cli", plan.affected_packages)
        self.assertNotIn("alloc", plan.affected_packages)
        self.assertNotIn("runtime", plan.affected_packages)

    def test_std_benchmark_only_reuses_seed_without_rebuild(self) -> None:
        plan = classify_paths(["lib/zeno/std/benchmark/net.zn"])
        self.assertEqual(plan.mode, "tests-only")
        self.assertTrue(plan.run_ci_platforms)
        self.assertFalse(plan.build_toolchain)
        self.assertFalse(plan.publish_seed)
        self.assertEqual(plan.check_benchmarks, "lib/zeno/std")
        self.assertEqual(plan.spec_mode, "none")

    def test_std_tests_only_reuses_seed_and_runs_only_std_pkg_tests(self) -> None:
        plan = classify_paths(["lib/zeno/std/tests/net.zn"])
        self.assertEqual(plan.mode, "tests-only")
        self.assertFalse(plan.build_toolchain)
        self.assertFalse(plan.publish_seed)
        self.assertEqual(plan.spec_mode, "filtered")
        self.assertEqual(plan.spec_categories, "package-tests")
        self.assertEqual(plan.package_test_targets, "std")

    def test_runtime_src_change_enables_runtime_smokes_ffi_and_cross_os(self) -> None:
        plan = classify_paths(["lib/zeno/runtime/src/reactor.zn"])
        self.assertEqual(plan.mode, "pkg-scoped")
        self.assertTrue(plan.build_runtime)
        self.assertEqual(plan.run_runtime_smokes, "all")
        self.assertTrue(plan.run_ffi_smoke)
        self.assertEqual(plan.run_cross_os_check, "all")
        self.assertIn("runtime", plan.affected_packages)
        self.assertIn("std", plan.affected_packages)

    def test_alloc_src_change_checks_alloc_and_std_benchmarks(self) -> None:
        plan = classify_paths(["lib/zeno/alloc/src/vec.zn"])
        self.assertEqual(plan.mode, "pkg-scoped")
        self.assertFalse(plan.build_runtime)
        self.assertEqual(plan.run_runtime_smokes, "none")
        self.assertEqual(plan.check_benchmarks, "lib/zeno/alloc,lib/zeno/std")
        self.assertIn("alloc", plan.affected_packages)
        self.assertIn("std", plan.affected_packages)
        self.assertNotIn("runtime", plan.affected_packages)

    def test_compiler_change_triggers_full(self) -> None:
        plan = classify_paths(["compiler/engine/src/sema/check.zn"])
        self.assertEqual(plan.mode, "full")
        self.assertTrue(plan.publish_seed)
        self.assertTrue(plan.run_pipeline)
        self.assertEqual(plan.spec_mode, "full")

    def test_spec_only_reuses_seed_and_runs_only_category(self) -> None:
        plan = classify_paths(["tests/spec/compile-fail/borrow_escape.zn"])
        self.assertEqual(plan.mode, "tests-only")
        self.assertFalse(plan.build_toolchain)
        self.assertFalse(plan.publish_seed)
        self.assertEqual(plan.spec_mode, "filtered")
        self.assertEqual(plan.spec_categories, "compile-fail")

    def test_unknown_path_fails_safe_to_full(self) -> None:
        plan = classify_paths(["new_top_level_dir/foo.zn"])
        self.assertEqual(plan.mode, "full")
        self.assertTrue(plan.publish_seed)

    def test_workflow_change_triggers_full(self) -> None:
        plan = classify_paths([".github/workflows/ci.yml"])
        self.assertEqual(plan.mode, "full")
        self.assertIn("CI/bootstrap script changed", plan.reason)


if __name__ == "__main__":
    unittest.main()
