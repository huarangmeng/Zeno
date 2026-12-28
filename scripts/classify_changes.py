#!/usr/bin/env python3
"""Change-impact classifier for Zeno CI and local verification.

Maps changed repository paths to the minimal, sound verification and benchmark
closure according to docs/reference/TESTING.md. Unknown paths fail safe to
full verification so no transitive dependency or platform gate is silently
skipped.
"""

from __future__ import annotations

import argparse
import fnmatch
import json
import os
import shlex
import subprocess
import sys
from dataclasses import asdict, dataclass
from pathlib import Path
from typing import Iterable, Sequence

ROOT = Path(__file__).resolve().parent.parent

VALID_SPEC_CATEGORIES = {
    "compile-pass",
    "compile-fail",
    "panic",
    "manifest-pass",
    "manifest-fail",
    "package-pass",
    "package-fail",
    "codegen-pass",
    "codegen-fail",
    "incremental-pass",
    "incremental-fail",
    "context-query",
    "patch-preview",
}

ALL_PACKAGES = ("compiler", "runtime", "core", "alloc", "std", "cli", "bench")

DOCS_EXACT = {"README.md", "AGENTS.md", ".gitignore"}

DEV_ONLY_SCRIPTS = {
    "scripts/dev_verify.sh",
    "scripts/build_pgo_compiler.sh",
    "scripts/test_classify_changes.py",
}

CI_FULL_SCRIPTS = {
    "scripts/verify_bootstrap.sh",
    "scripts/run_spec_tests.py",
    "scripts/classify_changes.py",
    "scripts/seed_store.sh",
    "scripts/fetch_sdk_seed.py",
    "scripts/toolchain_sdk.py",
    "scripts/generate_hir_tags.py",
    "scripts/compiled_package.py",
    "scripts/test_compiled_package.py",
    "scripts/test_ai_maintenance.py",
    "scripts/test_build_pipeline.py",
    "scripts/seed_production_view.py",
}

RUNTIME_NET_PATTERNS = (
    "lib/zeno/runtime/src/net.zn",
    "lib/zeno/runtime/src/reactor.zn",
    "lib/zeno/runtime/src/sys/net.zn",
    "lib/zeno/runtime/src/sys/reactor.zn",
    "lib/zeno/runtime/src/sys/pal/*/net*.zn",
    "lib/zeno/runtime/src/sys/pal/*/reactor.zn",
    "lib/zeno/runtime/tests/net.zn",
    "tests/runtime/net_smoke.cpp",
    "tests/runtime/net_bench.cpp",
    "tests/runtime/include/net.h",
)

RUNTIME_TASK_PATTERNS = (
    "lib/zeno/runtime/src/task.zn",
    "lib/zeno/runtime/src/sync.zn",
    "lib/zeno/runtime/src/thread.zn",
    "lib/zeno/runtime/src/sys/sync.zn",
    "lib/zeno/runtime/src/sys/thread.zn",
    "lib/zeno/runtime/src/sys/pal/*/sync.zn",
    "lib/zeno/runtime/src/sys/pal/*/thread.zn",
    "lib/zeno/runtime/tests/task*.zn",
    "tests/runtime/task_*",
    "tests/runtime/include/task.h",
)

RUNTIME_POLL_PATTERNS = (
    "lib/zeno/runtime/src/io.zn",
    "lib/zeno/runtime/src/proc.zn",
    "lib/zeno/runtime/src/sys/poll.zn",
    "lib/zeno/runtime/src/sys/io.zn",
    "lib/zeno/runtime/src/sys/proc*.zn",
    "lib/zeno/runtime/src/sys/pal/*/poll.zn",
    "lib/zeno/runtime/src/sys/pal/*/io.zn",
    "lib/zeno/runtime/src/sys/pal/*/proc.zn",
    "lib/zeno/runtime/tests/poll*.zn",
    "tests/runtime/poll_pipe_bench.cpp",
)

STD_NET_FILES = {
    "lib/zeno/std/src/net.zn",
    "lib/zeno/std/tests/net.zn",
    "lib/zeno/std/src/buffered.zn",
    "lib/zeno/std/tests/buffered.zn",
}

STD_TASK_FILES = {
    "lib/zeno/std/src/task.zn",
    "lib/zeno/std/tests/task.zn",
}

CORE_NET_FILES = {
    "lib/zeno/core/src/net.zn",
    "lib/zeno/core/tests/net.zn",
}


def matches_any(path: str, patterns: Iterable[str]) -> bool:
    return any(fnmatch.fnmatch(path, pat) for pat in patterns)


def is_doc_path(path: str) -> bool:
    if path in DOCS_EXACT or path.startswith("docs/"):
        return True
    if path.endswith("/AGENTS.md") or path.startswith("LICENSE"):
        return True
    return False


@dataclass
class VerificationPlan:
    mode: str  # docs-only | scoped | full
    reason: str
    changed_count: int
    scopes: list[str]
    run_ci_platforms: bool
    build_toolchain: bool
    build_runtime: bool
    publish_seed: bool
    run_runtime_smokes: str  # all | none | csv
    run_runtime_benches: str  # all | none | csv
    run_zeno_benches: str  # none | csv
    run_ffi_smoke: bool
    run_compiler_tests: bool
    run_pipeline: bool
    run_cross_os_check: str  # none | std | all
    run_msvc_check: bool
    run_sdk_tests: bool
    run_ai_maintenance: bool
    spec_mode: str  # none | filtered | full
    spec_categories: str  # empty or csv
    package_test_targets: str  # empty or csv or all
    spec_include_examples: bool
    local_std_filter: str  # optional filter for local dev_verify.sh --changed


def normalize_path(path: str) -> str:
    p = path.strip().replace("\\", "/")
    while p.startswith("./"):
        p = p[2:]
    return p


def classify_paths(paths: Sequence[str], force_full: bool = False) -> VerificationPlan:
    norm_paths = sorted({normalize_path(p) for p in paths if p.strip()})

    if force_full:
        return VerificationPlan(
            mode="full",
            reason="forced full verification",
            changed_count=len(norm_paths),
            scopes=["force_full"],
            run_ci_platforms=True,
            build_toolchain=True,
            build_runtime=True,
            publish_seed=True,
            run_runtime_smokes="all",
            run_runtime_benches="all",
            run_zeno_benches="packages/bench/examples/netBench,packages/bench/examples/vecAppend",
            run_ffi_smoke=True,
            run_compiler_tests=True,
            run_pipeline=True,
            run_cross_os_check="all",
            run_msvc_check=True,
            run_sdk_tests=True,
            run_ai_maintenance=True,
            spec_mode="full",
            spec_categories="",
            package_test_targets="all",
            spec_include_examples=True,
            local_std_filter="",
        )

    if not norm_paths:
        return VerificationPlan(
            mode="docs-only",
            reason="no changed files detected",
            changed_count=0,
            scopes=[],
            run_ci_platforms=False,
            build_toolchain=False,
            build_runtime=False,
            publish_seed=False,
            run_runtime_smokes="none",
            run_runtime_benches="none",
            run_zeno_benches="none",
            run_ffi_smoke=False,
            run_compiler_tests=False,
            run_pipeline=False,
            run_cross_os_check="none",
            run_msvc_check=False,
            run_sdk_tests=False,
            run_ai_maintenance=False,
            spec_mode="none",
            spec_categories="",
            package_test_targets="",
            spec_include_examples=False,
            local_std_filter="",
        )

    scopes: set[str] = set()
    spec_cats: set[str] = set()
    runtime_src_changed = False
    unknown_paths: list[str] = []

    for path in norm_paths:
        if is_doc_path(path):
            scopes.add("docs")
        elif path in CORE_NET_FILES:
            scopes.add("core_net")
        elif path.startswith("lib/zeno/core/"):
            scopes.add("core_other")
        elif matches_any(path, RUNTIME_NET_PATTERNS):
            scopes.add("runtime_net")
            if path.startswith("lib/zeno/runtime/"):
                runtime_src_changed = True
        elif matches_any(path, RUNTIME_TASK_PATTERNS):
            scopes.add("runtime_task")
            if path.startswith("lib/zeno/runtime/"):
                runtime_src_changed = True
        elif matches_any(path, RUNTIME_POLL_PATTERNS):
            scopes.add("runtime_poll")
            if path.startswith("lib/zeno/runtime/"):
                runtime_src_changed = True
        elif path.startswith("lib/zeno/runtime/"):
            scopes.add("runtime_other")
            runtime_src_changed = True
        elif path.startswith("tests/runtime/"):
            scopes.add("runtime_tests_other")
        elif path.startswith("lib/zeno/alloc/"):
            scopes.add("alloc")
        elif path in STD_NET_FILES:
            scopes.add("std_net")
        elif path in STD_TASK_FILES:
            scopes.add("std_task")
        elif path.startswith("lib/zeno/std/"):
            scopes.add("std_other")
        elif path.startswith("packages/bench/examples/netBench/"):
            scopes.add("bench_net")
        elif path.startswith("packages/bench/examples/vecAppend/"):
            scopes.add("bench_vec")
        elif path.startswith("packages/bench/"):
            scopes.add("bench_core")
        elif path.startswith("compiler/"):
            scopes.add("compiler")
        elif path.startswith("packages/cli/"):
            scopes.add("cli")
        elif path.startswith("packages/daemon/") or path in {
            "scripts/build_daemon.sh",
            "scripts/test_daemon.py",
        }:
            scopes.add("daemon")
        elif path.startswith("tests/ffi/"):
            scopes.add("ffi")
        elif path.startswith("tests/spec/"):
            parts = path.split("/")
            if len(parts) >= 3 and parts[2] in VALID_SPEC_CATEGORIES:
                scopes.add("spec")
                spec_cats.add(parts[2])
            else:
                scopes.add("ci_full")
        elif path.startswith("examples/"):
            scopes.add("examples")
        elif path in DEV_ONLY_SCRIPTS:
            scopes.add("dev_scripts")
        elif path.startswith(".github/workflows/") or path in CI_FULL_SCRIPTS or path in {
            "zeno.toml",
            "Zeno.toml",
        }:
            scopes.add("ci_full")
        else:
            scopes.add("ci_full")
            unknown_paths.append(path)

    non_doc_scopes = scopes - {"docs"}
    if not non_doc_scopes:
        return VerificationPlan(
            mode="docs-only",
            reason="only documentation/metadata files changed",
            changed_count=len(norm_paths),
            scopes=sorted(scopes),
            run_ci_platforms=False,
            build_toolchain=False,
            build_runtime=False,
            publish_seed=False,
            run_runtime_smokes="none",
            run_runtime_benches="none",
            run_zeno_benches="none",
            run_ffi_smoke=False,
            run_compiler_tests=False,
            run_pipeline=False,
            run_cross_os_check="none",
            run_msvc_check=False,
            run_sdk_tests=False,
            run_ai_maintenance=False,
            spec_mode="none",
            spec_categories="",
            package_test_targets="",
            spec_include_examples=False,
            local_std_filter="",
        )

    ci_full = "ci_full" in scopes
    has_compiler = "compiler" in scopes
    has_core_other = "core_other" in scopes
    has_core_net = "core_net" in scopes
    has_core = has_core_other or has_core_net
    has_runtime_net = "runtime_net" in scopes
    has_runtime_task = "runtime_task" in scopes
    has_runtime_poll = "runtime_poll" in scopes
    has_runtime_other = "runtime_other" in scopes
    has_runtime_tests_other = "runtime_tests_other" in scopes
    has_alloc = "alloc" in scopes
    has_std_net = "std_net" in scopes
    has_std_task = "std_task" in scopes
    has_std_other = "std_other" in scopes
    has_std = has_std_net or has_std_task or has_std_other
    has_bench_core = "bench_core" in scopes
    has_bench_net = "bench_net" in scopes
    has_bench_vec = "bench_vec" in scopes
    has_cli = "cli" in scopes
    has_ffi = "ffi" in scopes
    has_examples = "examples" in scopes
    has_spec = "spec" in scopes

    # Dev scripts or daemon-only edits don't affect SDK seeds or 3-platform CI matrix.
    if non_doc_scopes <= {"dev_scripts", "daemon"}:
        return VerificationPlan(
            mode="scoped",
            reason=f"isolated tooling/script change ({','.join(sorted(non_doc_scopes))})",
            changed_count=len(norm_paths),
            scopes=sorted(scopes),
            run_ci_platforms=False,
            build_toolchain=False,
            build_runtime=False,
            publish_seed=False,
            run_runtime_smokes="none",
            run_runtime_benches="none",
            run_zeno_benches="none",
            run_ffi_smoke=False,
            run_compiler_tests=False,
            run_pipeline=False,
            run_cross_os_check="none",
            run_msvc_check=False,
            run_sdk_tests=False,
            run_ai_maintenance=False,
            spec_mode="none",
            spec_categories="",
            package_test_targets="",
            spec_include_examples=False,
            local_std_filter="",
        )

    build_runtime = ci_full or has_compiler or has_core or runtime_src_changed
    build_toolchain = (
        build_runtime or has_alloc or has_std or has_bench_core or has_cli
    )
    publish_seed = build_toolchain

    # Runtime C++ smoke suites
    if ci_full or has_compiler or has_core_other or has_runtime_other or has_runtime_tests_other:
        run_runtime_smokes = "all"
    else:
        smoke_list: list[str] = []
        if has_runtime_net or has_core_net:
            smoke_list.append("net_smoke")
        if has_runtime_task:
            smoke_list.append("task_sync_smoke")
        if has_runtime_poll:
            smoke_list.extend(["host_os_smoke", "io_fault_smoke", "host_extensions_smoke"])
        run_runtime_smokes = ",".join(smoke_list) if smoke_list else "none"

    # Runtime C++ benchmarks: ONLY when their subsystem (or CI infra) changes!
    rt_bench_list: list[str] = []
    if ci_full or has_runtime_task or has_std_task:
        rt_bench_list.append("task_fairness_bench")
    if ci_full or has_runtime_poll:
        rt_bench_list.append("poll_pipe_bench")
    if ci_full or has_runtime_net or has_core_net:
        rt_bench_list.append("net_bench")
    run_runtime_benches = ",".join(rt_bench_list) if rt_bench_list else "none"

    # Zeno benchmark packages: ONLY when their owning subsystem changes!
    zeno_bench_list: list[str] = []
    if ci_full or has_core_net or has_runtime_net or has_std_net or has_bench_net or has_bench_core:
        zeno_bench_list.append("packages/bench/examples/netBench")
    if ci_full or has_alloc or has_bench_vec or has_bench_core:
        zeno_bench_list.append("packages/bench/examples/vecAppend")
    run_zeno_benches = ",".join(zeno_bench_list) if zeno_bench_list else "none"

    run_ffi_smoke = ci_full or has_compiler or has_core_other or runtime_src_changed or has_ffi
    run_compiler_tests = (
        ci_full or has_compiler or has_core or has_alloc or has_std or runtime_src_changed
    )
    run_pipeline = ci_full or has_compiler or has_cli

    if ci_full or has_compiler or has_core or runtime_src_changed:
        run_cross_os_check = "all"
    elif has_std or has_alloc:
        run_cross_os_check = "std"
    else:
        run_cross_os_check = "none"

    run_msvc_check = ci_full or has_compiler or has_core or runtime_src_changed or has_std
    run_sdk_tests = publish_seed
    run_ai_maintenance = ci_full or has_compiler or has_cli

    # Spec categories & package-tests selection
    full_spec = ci_full or has_compiler or has_core_other
    if full_spec:
        spec_mode = "full"
        spec_categories_str = ""
        package_targets_str = "all"
        spec_include_examples = True
    else:
        cats = set(spec_cats)
        pkgs: list[str] = []

        def add_pkg(name: str) -> None:
            if name not in pkgs:
                pkgs.append(name)

        if has_core_net:
            add_pkg("core")
            add_pkg("runtime")
            add_pkg("std")
        if has_runtime_net or has_runtime_task or has_runtime_poll or has_runtime_other:
            add_pkg("runtime")
            add_pkg("std")
        if has_alloc:
            add_pkg("alloc")
            add_pkg("std")
            add_pkg("compiler")
            add_pkg("cli")
        if has_std_net:
            add_pkg("std")
            if has_core_net:
                add_pkg("core")
        if has_std_task:
            add_pkg("std")
            add_pkg("runtime")
        if has_std_other:
            add_pkg("std")
            add_pkg("compiler")
            add_pkg("cli")
        if has_bench_core:
            add_pkg("bench")
            add_pkg("cli")
        if has_cli:
            add_pkg("cli")

        if pkgs:
            cats.add("package-tests")
        include_examples = has_examples or has_std_other or has_alloc
        if include_examples:
            cats.add("examples")

        if cats:
            spec_mode = "filtered"
            spec_categories_str = ",".join(sorted(cats))
            package_targets_str = ",".join(pkgs)
            spec_include_examples = include_examples
        else:
            spec_mode = "none"
            spec_categories_str = ""
            package_targets_str = ""
            spec_include_examples = False

    # Local std test filter hint for rapid `dev_verify.sh --changed`
    local_std_filter = ""
    if non_doc_scopes <= {"std_net", "runtime_net", "core_net", "bench_net"} and (
        has_std_net or has_runtime_net or has_core_net
    ):
        local_std_filter = "tests.net."
    elif non_doc_scopes <= {"std_task", "runtime_task"}:
        local_std_filter = "tests.task."

    mode = "full" if full_spec else "scoped"
    if unknown_paths:
        reason = f"unknown paths fail safe to full: {', '.join(unknown_paths[:3])}"
    elif ci_full:
        reason = "CI/bootstrap infrastructure changed"
    else:
        reason = f"scoped to {', '.join(sorted(non_doc_scopes))}"

    return VerificationPlan(
        mode=mode,
        reason=reason,
        changed_count=len(norm_paths),
        scopes=sorted(scopes),
        run_ci_platforms=True,
        build_toolchain=build_toolchain,
        build_runtime=build_runtime,
        publish_seed=publish_seed,
        run_runtime_smokes=run_runtime_smokes,
        run_runtime_benches=run_runtime_benches,
        run_zeno_benches=run_zeno_benches,
        run_ffi_smoke=run_ffi_smoke,
        run_compiler_tests=run_compiler_tests,
        run_pipeline=run_pipeline,
        run_cross_os_check=run_cross_os_check,
        run_msvc_check=run_msvc_check,
        run_sdk_tests=run_sdk_tests,
        run_ai_maintenance=run_ai_maintenance,
        spec_mode=spec_mode,
        spec_categories=spec_categories_str,
        package_test_targets=package_targets_str,
        spec_include_examples=spec_include_examples,
        local_std_filter=local_std_filter,
    )


def git_output(args: Sequence[str], cwd: Path = ROOT) -> tuple[int, str]:
    proc = subprocess.run(
        ["git", *args],
        cwd=str(cwd),
        capture_output=True,
        text=True,
        check=False,
    )
    return proc.returncode, proc.stdout


def collect_diff_paths(base: str, head: str) -> tuple[bool, list[str]]:
    if not base or set(base) == {"0"}:
        return False, []
    rc, _ = git_output(["cat-file", "-e", f"{base}^{{commit}}"])
    if rc != 0:
        return False, []
    rc, out = git_output(["diff", "--name-only", base, head])
    if rc != 0:
        return False, []
    return True, [line.strip() for line in out.splitlines() if line.strip()]


def collect_working_tree_paths() -> list[str]:
    found: set[str] = set()
    for cmd in (
        ["diff", "--name-only", "HEAD"],
        ["diff", "--name-only", "--cached"],
        ["ls-files", "--others", "--exclude-standard"],
    ):
        rc, out = git_output(cmd)
        if rc == 0:
            for line in out.splitlines():
                p = line.strip()
                if not p:
                    continue
                if p.startswith(("out/", "build/", "file-index/")):
                    continue
                found.add(p)
    if found:
        return sorted(found)
    # Clean working tree: fall back to branch diff against origin/master or HEAD~1.
    for rev in ("origin/master", "HEAD~1"):
        rc, out = git_output(["diff", "--name-only", rev, "HEAD"])
        if rc == 0 and out.strip():
            return sorted({line.strip() for line in out.splitlines() if line.strip()})
    return []


def bool_str(v: bool) -> str:
    return "true" if v else "false"


def format_plan(plan: VerificationPlan, fmt: str) -> str:
    data = asdict(plan)
    if fmt == "json":
        return json.dumps(data, ensure_ascii=False, indent=2)
    if fmt == "github-output":
        lines = []
        for k, v in data.items():
            if isinstance(v, bool):
                val = bool_str(v)
            elif isinstance(v, list):
                val = ",".join(str(x) for x in v)
            else:
                val = str(v)
            lines.append(f"{k}={val}")
        return "\n".join(lines)
    if fmt == "shell":
        lines = []
        for k, v in data.items():
            if isinstance(v, bool):
                val = "1" if v else "0"
            elif isinstance(v, list):
                val = ",".join(str(x) for x in v)
            else:
                val = str(v)
            lines.append(f"ZENO_CHG_{k.upper()}={shlex.quote(val)}")
        return "\n".join(lines)
    # summary
    lines = [
        f"mode:                {plan.mode} ({plan.reason})",
        f"changed files:       {plan.changed_count}",
        f"scopes:              {', '.join(plan.scopes) if plan.scopes else '<none>'}",
        f"run_ci_platforms:    {bool_str(plan.run_ci_platforms)}",
        f"build_toolchain:     {bool_str(plan.build_toolchain)} (build_runtime={bool_str(plan.build_runtime)}, publish_seed={bool_str(plan.publish_seed)})",
        f"runtime_smokes:      {plan.run_runtime_smokes}",
        f"runtime_benches:     {plan.run_runtime_benches}",
        f"zeno_benches:        {plan.run_zeno_benches}",
        f"ffi / ctest / pipe:  ffi={bool_str(plan.run_ffi_smoke)} compiler_tests={bool_str(plan.run_compiler_tests)} pipeline={bool_str(plan.run_pipeline)}",
        f"cross_os / msvc:     cross_os={plan.run_cross_os_check} msvc={bool_str(plan.run_msvc_check)}",
        f"spec:                mode={plan.spec_mode} categories={plan.spec_categories or '<all>'} packages={plan.package_test_targets or '<none>'}",
    ]
    return "\n".join(lines)


def main(argv: Sequence[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--base", help="Base git revision for diff")
    parser.add_argument("--head", default="HEAD", help="Head git revision (default HEAD)")
    parser.add_argument("--working-tree", action="store_true", help="Inspect working tree / branch diff")
    parser.add_argument("--files", nargs="*", help="Explicit list of changed repo-relative paths")
    parser.add_argument("--force-full", action="store_true", help="Force full verification plan")
    parser.add_argument(
        "--format",
        choices=("json", "github-output", "shell", "summary"),
        default="summary",
    )
    args = parser.parse_args(argv)

    force_full = args.force_full
    paths: list[str] = []
    if not force_full:
        if args.files is not None:
            paths = list(args.files)
        elif args.working_tree:
            paths = collect_working_tree_paths()
        elif args.base is not None:
            ok, paths = collect_diff_paths(args.base, args.head)
            if not ok:
                force_full = True
        else:
            paths = collect_working_tree_paths()

    plan = classify_paths(paths, force_full=force_full)
    print(format_plan(plan, args.format))
    return 0


if __name__ == "__main__":
    sys.exit(main())
