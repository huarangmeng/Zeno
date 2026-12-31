#!/usr/bin/env python3
"""Package-graph change-impact classifier for Zeno CI and local verification.

Discovers workspace packages and reverse dependencies directly from `Zeno.toml`
manifests instead of hardcoding file-level allowlists. Produces four clean
verification tiers:
  - docs-only:  documentation/metadata only -> L0 checks only, skip CI platforms
  - tests-only: tests/spec/examples/benchmark only -> reuse verified seed directly
  - pkg-scoped: library/CLI package src changed -> rebuild & verify affected closure
  - full:       compiler/core/CI infra/unknown path -> full verification

Timing benchmarks are never executed on CI; CI only typechecks affected
`<pkg>/benchmark/` units (`check_benchmarks`).
"""

from __future__ import annotations

import argparse
import json
import shlex
import subprocess
import sys
import tomllib
from dataclasses import asdict, dataclass
from pathlib import Path
from typing import Sequence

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

PACKAGE_DIR_PREFIXES = (
    "lib/zeno/core",
    "lib/zeno/runtime",
    "lib/zeno/alloc",
    "lib/zeno/std",
    "compiler/verifyKernel",
    "compiler/engine",
    "compiler/verify",
    "apps/zeno-core",
    "apps/cli",
)

DOCS_EXACT = {"README.md", "AGENTS.md", ".gitignore"}

DEV_ONLY_SCRIPTS = {
    "scripts/dev_verify.sh",
    "scripts/build_pgo_compiler.sh",
    "scripts/test_classify_changes.py",
}


@dataclass(frozen=True)
class WorkspacePackage:
    name: str
    rel_dir: str
    spec_pkg_name: str
    deps: tuple[str, ...]
    has_benchmark_dir: bool


def discover_workspace_packages(root: Path = ROOT) -> dict[str, WorkspacePackage]:
    """Reads `Zeno.toml` manifests to build the authoritative package table."""
    packages: dict[str, WorkspacePackage] = {}
    for rel_dir in PACKAGE_DIR_PREFIXES:
        manifest_path = root / rel_dir / "Zeno.toml"
        if not manifest_path.is_file():
            continue
        data = tomllib.loads(manifest_path.read_text(encoding="utf-8"))
        pkg_name = str(data.get("package", {}).get("name", Path(rel_dir).name))
        deps = tuple(sorted(str(k) for k in data.get("dependencies", {}).keys()))
        spec_name = "compiler" if rel_dir == "compiler/engine" else Path(rel_dir).name
        packages[pkg_name] = WorkspacePackage(
            name=pkg_name,
            rel_dir=rel_dir,
            spec_pkg_name=spec_name,
            deps=deps,
            has_benchmark_dir=(root / rel_dir / "benchmark").is_dir(),
        )
    return packages


def reverse_dep_closure(
    seeds: set[str], packages: dict[str, WorkspacePackage]
) -> set[str]:
    """Computes all workspace packages transitively depending on `seeds`."""
    rev: dict[str, set[str]] = {name: set() for name in packages}
    for pkg in packages.values():
        for dep in pkg.deps:
            if dep in rev:
                rev[dep].add(pkg.name)
    closure = set(seeds) & set(packages)
    worklist = list(closure)
    while worklist:
        cur = worklist.pop()
        for dependent in rev.get(cur, ()):
            if dependent not in closure:
                closure.add(dependent)
                worklist.append(dependent)
    return closure


def normalize_path(path: str) -> str:
    p = path.strip().replace("\\", "/")
    while p.startswith("./"):
        p = p[2:]
    return p


def is_doc_path(path: str) -> bool:
    return (
        path in DOCS_EXACT
        or path.startswith("docs/")
        or path.endswith("/AGENTS.md")
        or path.startswith("LICENSE")
    )


@dataclass
class VerificationPlan:
    mode: str  # docs-only | tests-only | pkg-scoped | full
    reason: str
    changed_count: int
    affected_packages: list[str]
    run_ci_platforms: bool
    build_toolchain: bool
    build_runtime: bool
    publish_seed: bool
    run_runtime_smokes: str  # all | none
    check_benchmarks: str  # none | csv of pkg dirs
    run_ffi_smoke: bool
    run_compiler_tests: bool
    run_pipeline: bool
    run_cross_os_check: str  # none | std | all
    run_msvc_check: bool
    run_ai_maintenance: bool
    spec_mode: str  # none | filtered | full
    spec_categories: str  # empty or csv
    package_test_targets: str  # empty or csv or all
    spec_include_examples: bool


def classify_paths(
    paths: Sequence[str],
    force_full: bool = False,
    root: Path = ROOT,
) -> VerificationPlan:
    packages = discover_workspace_packages(root)
    by_dir = sorted(packages.values(), key=lambda p: len(p.rel_dir), reverse=True)
    all_bench_dirs = ",".join(
        p.rel_dir for p in packages.values() if p.has_benchmark_dir
    ) or "none"

    norm_paths = sorted({normalize_path(p) for p in paths if p.strip()})
    if force_full:
        return VerificationPlan(
            mode="full",
            reason="forced full verification",
            changed_count=len(norm_paths),
            affected_packages=sorted(p.spec_pkg_name for p in packages.values()),
            run_ci_platforms=True,
            build_toolchain=True,
            build_runtime=True,
            publish_seed=True,
            run_runtime_smokes="all",
            check_benchmarks=all_bench_dirs,
            run_ffi_smoke=True,
            run_compiler_tests=True,
            run_pipeline=True,
            run_cross_os_check="all",
            run_msvc_check=True,
            run_ai_maintenance=True,
            spec_mode="full",
            spec_categories="",
            package_test_targets="all",
            spec_include_examples=True,
        )

    if not norm_paths:
        return VerificationPlan(
            mode="docs-only",
            reason="no changed files detected",
            changed_count=0,
            affected_packages=[],
            run_ci_platforms=False,
            build_toolchain=False,
            build_runtime=False,
            publish_seed=False,
            run_runtime_smokes="none",
            check_benchmarks="none",
            run_ffi_smoke=False,
            run_compiler_tests=False,
            run_pipeline=False,
            run_cross_os_check="none",
            run_msvc_check=False,
            run_ai_maintenance=False,
            spec_mode="none",
            spec_categories="",
            package_test_targets="",
            spec_include_examples=False,
        )

    prod_pkgs: set[str] = set()
    test_only_pkgs: set[str] = set()
    bench_only_pkgs: set[str] = set()
    spec_cats: set[str] = set()
    has_examples = False
    has_runtime_tests = False
    has_ffi_tests = False
    has_non_doc = False
    has_dev_or_daemon_only = True
    full_reason = ""

    for path in norm_paths:
        if is_doc_path(path):
            continue
        has_non_doc = True

        if path in DEV_ONLY_SCRIPTS or path.startswith("apps/llvm-worker/") or path in {
            "scripts/build_llvm_worker.sh",
            "scripts/test_daemon.py",
        }:
            continue
        has_dev_or_daemon_only = False

        matched_pkg: WorkspacePackage | None = None
        for pkg in by_dir:
            if path == pkg.rel_dir or path.startswith(pkg.rel_dir + "/"):
                matched_pkg = pkg
                break

        if matched_pkg is not None:
            sub = path[len(matched_pkg.rel_dir) + 1 :] if len(path) > len(matched_pkg.rel_dir) else ""
            if sub.startswith("benchmark/"):
                bench_only_pkgs.add(matched_pkg.name)
            elif sub.startswith("tests/"):
                test_only_pkgs.add(matched_pkg.name)
            else:
                prod_pkgs.add(matched_pkg.name)
            continue

        if path.startswith("tests/runtime/"):
            has_runtime_tests = True
        elif path.startswith("tests/ffi/"):
            has_ffi_tests = True
        elif path.startswith("tests/spec/"):
            parts = path.split("/")
            if len(parts) >= 3 and parts[2] in VALID_SPEC_CATEGORIES:
                spec_cats.add(parts[2])
            else:
                full_reason = f"spec infrastructure changed ({path})"
        elif path.startswith("examples/"):
            has_examples = True
        elif path.startswith(".github/workflows/") or path.startswith("scripts/"):
            full_reason = f"CI/bootstrap script changed ({path})"
        else:
            full_reason = f"unclassified path fails safe to full ({path})"

    if not has_non_doc:
        return VerificationPlan(
            mode="docs-only",
            reason="only documentation/metadata files changed",
            changed_count=len(norm_paths),
            affected_packages=[],
            run_ci_platforms=False,
            build_toolchain=False,
            build_runtime=False,
            publish_seed=False,
            run_runtime_smokes="none",
            check_benchmarks="none",
            run_ffi_smoke=False,
            run_compiler_tests=False,
            run_pipeline=False,
            run_cross_os_check="none",
            run_msvc_check=False,
            run_ai_maintenance=False,
            spec_mode="none",
            spec_categories="",
            package_test_targets="",
            spec_include_examples=False,
        )

    if has_dev_or_daemon_only:
        return VerificationPlan(
            mode="docs-only",
            reason="isolated local dev/daemon tooling change",
            changed_count=len(norm_paths),
            affected_packages=[],
            run_ci_platforms=False,
            build_toolchain=False,
            build_runtime=False,
            publish_seed=False,
            run_runtime_smokes="none",
            check_benchmarks="none",
            run_ffi_smoke=False,
            run_compiler_tests=False,
            run_pipeline=False,
            run_cross_os_check="none",
            run_msvc_check=False,
            run_ai_maintenance=False,
            spec_mode="none",
            spec_categories="",
            package_test_targets="",
            spec_include_examples=False,
        )

    # Full mode when compiler, zenoCore, core, or CI/bootstrap scripts changed.
    if full_reason or "compiler" in prod_pkgs or "zenoCore" in prod_pkgs or "core" in prod_pkgs:
        reason = full_reason or f"core/compiler package changed ({','.join(sorted(prod_pkgs))})"
        return VerificationPlan(
            mode="full",
            reason=reason,
            changed_count=len(norm_paths),
            affected_packages=sorted(p.spec_pkg_name for p in packages.values()),
            run_ci_platforms=True,
            build_toolchain=True,
            build_runtime=True,
            publish_seed=True,
            run_runtime_smokes="all",
            check_benchmarks=all_bench_dirs,
            run_ffi_smoke=True,
            run_compiler_tests=True,
            run_pipeline=True,
            run_cross_os_check="all",
            run_msvc_check=True,
            run_ai_maintenance=True,
            spec_mode="full",
            spec_categories="",
            package_test_targets="all",
            spec_include_examples=True,
        )

    # Compute exact reverse dependency closure from Zeno.toml.
    prod_closure = reverse_dep_closure(prod_pkgs, packages)
    all_test_pkgs = prod_closure | test_only_pkgs
    build_toolchain = len(prod_pkgs) > 0
    build_runtime = "runtime" in prod_pkgs

    # Check `<pkg>/benchmark/` for any directly affected package that has one.
    bench_check_set = {
        packages[name].rel_dir
        for name in (prod_closure | bench_only_pkgs)
        if name in packages and packages[name].has_benchmark_dir
    }
    check_benchmarks = ",".join(sorted(bench_check_set)) if bench_check_set else "none"

    run_runtime_smokes = "all" if (build_runtime or has_runtime_tests) else "none"
    run_ffi_smoke = build_runtime or has_ffi_tests
    run_compiler_tests = "compiler" in prod_closure
    run_pipeline = "cli" in prod_pkgs
    run_ai_maintenance = "cli" in prod_pkgs

    if build_runtime:
        run_cross_os_check = "all"
    elif "std" in prod_closure:
        run_cross_os_check = "std"
    else:
        run_cross_os_check = "none"
    run_msvc_check = build_runtime or ("std" in prod_pkgs)

    cats = set(spec_cats)
    pkg_targets = sorted(
        packages[name].spec_pkg_name
        for name in all_test_pkgs
        if name in packages and name != "zenoCore"
    )
    if pkg_targets:
        cats.add("package-tests")
    include_examples = has_examples or ("std" in prod_pkgs) or ("alloc" in prod_pkgs)
    if include_examples:
        cats.add("examples")

    if cats:
        spec_mode = "filtered"
        spec_categories_str = ",".join(sorted(cats))
        package_targets_str = ",".join(pkg_targets)
    else:
        spec_mode = "none"
        spec_categories_str = ""
        package_targets_str = ""

    mode = "pkg-scoped" if build_toolchain else "tests-only"
    if build_toolchain:
        reason = f"package closure from Zeno.toml: {', '.join(sorted(prod_pkgs))} -> {', '.join(sorted(prod_closure))}"
    else:
        parts = []
        if test_only_pkgs:
            parts.append("tests:" + ",".join(sorted(test_only_pkgs)))
        if bench_only_pkgs:
            parts.append("benchmark:" + ",".join(sorted(bench_only_pkgs)))
        if spec_cats:
            parts.append("spec:" + ",".join(sorted(spec_cats)))
        if has_examples:
            parts.append("examples")
        if has_runtime_tests:
            parts.append("tests/runtime")
        if has_ffi_tests:
            parts.append("tests/ffi")
        reason = "reuse seed for " + ", ".join(parts)

    return VerificationPlan(
        mode=mode,
        reason=reason,
        changed_count=len(norm_paths),
        affected_packages=pkg_targets,
        run_ci_platforms=True,
        build_toolchain=build_toolchain,
        build_runtime=build_runtime,
        publish_seed=build_toolchain,
        run_runtime_smokes=run_runtime_smokes,
        check_benchmarks=check_benchmarks,
        run_ffi_smoke=run_ffi_smoke,
        run_compiler_tests=run_compiler_tests,
        run_pipeline=run_pipeline,
        run_cross_os_check=run_cross_os_check,
        run_msvc_check=run_msvc_check,
        run_ai_maintenance=run_ai_maintenance,
        spec_mode=spec_mode,
        spec_categories=spec_categories_str,
        package_test_targets=package_targets_str,
        spec_include_examples=include_examples,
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
                if p.startswith(("out/", "build/", "file-index/")) or "/__pycache__/" in p or p.endswith(".pyc"):
                    continue
                found.add(p)
    if found:
        return sorted(found)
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
    lines = [
        f"mode:             {plan.mode} ({plan.reason})",
        f"changed files:    {plan.changed_count}",
        f"run_ci_platforms: {bool_str(plan.run_ci_platforms)} (build={bool_str(plan.build_toolchain)}, publish_seed={bool_str(plan.publish_seed)})",
        f"runtime_smokes:   {plan.run_runtime_smokes} | ffi={bool_str(plan.run_ffi_smoke)} | cross_os={plan.run_cross_os_check} | msvc={bool_str(plan.run_msvc_check)}",
        f"check_benchmarks: {plan.check_benchmarks} (compile check only; CI never runs timing benches)",
        f"spec:             mode={plan.spec_mode} categories={plan.spec_categories or '<all>'} packages={plan.package_test_targets or '<none>'}",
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
