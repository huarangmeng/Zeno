#!/usr/bin/env python3
"""Unit tests for scripts/classify_changes.py."""

from __future__ import annotations

import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from classify_changes import classify_paths


class ClassifyChangesTest(unittest.TestCase):
    def test_docs_only_skips_platforms_and_seed(self) -> None:
        plan = classify_paths(["docs/reference/TESTING.md", "README.md", "compiler/AGENTS.md", ".gitignore"])
        self.assertEqual(plan.mode, "docs-only")
        self.assertFalse(plan.run_ci_platforms)
        self.assertFalse(plan.build_toolchain)
        self.assertFalse(plan.publish_seed)
        self.assertEqual(plan.check_benchmarks, "none")
        self.assertEqual(plan.local_runtime_benches, "none")
        self.assertEqual(plan.local_zeno_benches, "none")

    def test_workflow_change_triggers_ci_full_not_unknown(self) -> None:
        plan = classify_paths([".github/workflows/ci.yml"])
        self.assertEqual(plan.mode, "full")
        self.assertEqual(plan.reason, "CI/bootstrap infrastructure changed")
        self.assertTrue(plan.publish_seed)
        self.assertEqual(plan.check_benchmarks, "lib/zeno/std,lib/zeno/alloc")

    def test_std_net_checks_std_benchmark_and_targets_local_net_bench(self) -> None:
        plan = classify_paths(["lib/zeno/std/src/net.zn"])
        self.assertEqual(plan.mode, "scoped")
        self.assertTrue(plan.run_ci_platforms)
        self.assertTrue(plan.build_toolchain)
        self.assertFalse(plan.build_runtime)
        self.assertTrue(plan.publish_seed)
        self.assertEqual(plan.run_runtime_smokes, "none")
        self.assertEqual(plan.check_benchmarks, "lib/zeno/std")
        self.assertEqual(plan.local_runtime_benches, "none")
        self.assertEqual(plan.local_zeno_benches, "lib/zeno/std")
        self.assertEqual(plan.local_zeno_bench_filter, "net/")
        self.assertFalse(plan.run_ffi_smoke)
        self.assertFalse(plan.run_pipeline)
        self.assertEqual(plan.run_cross_os_check, "std")
        self.assertEqual(plan.spec_mode, "filtered")
        self.assertEqual(plan.spec_categories, "package-tests")
        self.assertEqual(plan.package_test_targets, "std")
        self.assertEqual(plan.local_std_filter, "tests.net.")

    def test_runtime_net_runs_net_smoke_and_targets_local_net_benches(self) -> None:
        plan = classify_paths(["lib/zeno/runtime/src/reactor.zn", "lib/zeno/runtime/src/sys/pal/linux/net.zn"])
        self.assertEqual(plan.mode, "scoped")
        self.assertTrue(plan.build_runtime)
        self.assertTrue(plan.publish_seed)
        self.assertEqual(plan.run_runtime_smokes, "net_smoke")
        self.assertEqual(plan.check_benchmarks, "lib/zeno/std")
        self.assertEqual(plan.local_runtime_benches, "net_bench")
        self.assertEqual(plan.local_zeno_benches, "lib/zeno/std")
        self.assertEqual(plan.local_zeno_bench_filter, "net/")
        self.assertEqual(plan.run_cross_os_check, "all")
        self.assertTrue(plan.run_ffi_smoke)
        self.assertFalse(plan.run_pipeline)
        self.assertEqual(plan.package_test_targets, "runtime,std")
        self.assertEqual(plan.local_std_filter, "tests.net.")

    def test_std_net_benchmark_only_reuses_seed_without_rebuild(self) -> None:
        plan = classify_paths(["lib/zeno/std/benchmark/net.zn"])
        self.assertEqual(plan.mode, "scoped")
        self.assertTrue(plan.run_ci_platforms)
        self.assertFalse(plan.build_toolchain)
        self.assertFalse(plan.publish_seed)
        self.assertEqual(plan.check_benchmarks, "lib/zeno/std")
        self.assertEqual(plan.local_zeno_benches, "lib/zeno/std")
        self.assertEqual(plan.local_zeno_bench_filter, "net/")
        self.assertEqual(plan.spec_mode, "none")

    def test_compiler_change_skips_subsystem_benchmarks(self) -> None:
        plan = classify_paths(["compiler/src/sema/check.zn"])
        self.assertEqual(plan.mode, "full")
        self.assertTrue(plan.build_toolchain)
        self.assertTrue(plan.publish_seed)
        self.assertEqual(plan.run_runtime_smokes, "all")
        self.assertEqual(plan.check_benchmarks, "none")
        self.assertEqual(plan.local_runtime_benches, "none")
        self.assertEqual(plan.local_zeno_benches, "none")
        self.assertTrue(plan.run_pipeline)
        self.assertTrue(plan.run_ai_maintenance)
        self.assertEqual(plan.spec_mode, "full")

    def test_alloc_change_checks_alloc_benchmark_and_downstream_only(self) -> None:
        plan = classify_paths(["lib/zeno/alloc/src/vec.zn"])
        self.assertEqual(plan.mode, "scoped")
        self.assertTrue(plan.build_toolchain)
        self.assertFalse(plan.build_runtime)
        self.assertEqual(plan.run_runtime_smokes, "none")
        self.assertEqual(plan.check_benchmarks, "lib/zeno/alloc")
        self.assertEqual(plan.local_runtime_benches, "none")
        self.assertFalse(plan.run_pipeline)
        self.assertEqual(plan.package_test_targets, "alloc,std,compiler,cli")

    def test_runtime_task_targets_only_task_smoke_and_local_bench(self) -> None:
        plan = classify_paths(["lib/zeno/runtime/src/task.zn"])
        self.assertEqual(plan.run_runtime_smokes, "task_sync_smoke")
        self.assertEqual(plan.local_runtime_benches, "task_fairness_bench")
        self.assertEqual(plan.local_zeno_benches, "none")

    def test_runtime_poll_targets_only_poll_smoke_and_local_bench(self) -> None:
        plan = classify_paths(["lib/zeno/runtime/src/sys/poll.zn"])
        self.assertEqual(plan.run_runtime_smokes, "host_os_smoke,io_fault_smoke,host_extensions_smoke")
        self.assertEqual(plan.local_runtime_benches, "poll_pipe_bench")
        self.assertEqual(plan.local_zeno_benches, "none")

    def test_spec_only_reuses_seed_and_runs_only_category(self) -> None:
        plan = classify_paths(["tests/spec/compile-fail/borrow_escape.zn"])
        self.assertEqual(plan.mode, "scoped")
        self.assertTrue(plan.run_ci_platforms)
        self.assertFalse(plan.build_toolchain)
        self.assertFalse(plan.publish_seed)
        self.assertEqual(plan.spec_mode, "filtered")
        self.assertEqual(plan.spec_categories, "compile-fail")
        self.assertEqual(plan.check_benchmarks, "none")

    def test_unknown_path_fails_safe_to_full(self) -> None:
        plan = classify_paths(["new_top_level_dir/foo.zn"])
        self.assertEqual(plan.mode, "full")
        self.assertTrue(plan.build_toolchain)
        self.assertTrue(plan.publish_seed)
        self.assertEqual(plan.spec_mode, "full")

    def test_force_full_enables_full_checks(self) -> None:
        plan = classify_paths(["docs/README.md"], force_full=True)
        self.assertEqual(plan.mode, "full")
        self.assertTrue(plan.publish_seed)
        self.assertEqual(plan.check_benchmarks, "lib/zeno/std,lib/zeno/alloc")


if __name__ == "__main__":
    unittest.main()
