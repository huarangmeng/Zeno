"""Compare clean and incremental Dev IR for equal-length edits to the compiler itself."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import platform
import shutil
import subprocess
import tempfile
import time


def units(path):
    lines = path.read_text().splitlines()
    rows = [line.split(" ir_sha256 ") for line in lines if " ir_sha256 " in line]
    result = dict(rows)
    if len(result) != len(rows) or not any(k.startswith("root_unit ") for k in result):
        raise ValueError(f"invalid multi-unit manifest: {path}")
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--compiler", required=True, type=Path)
    parser.add_argument("--project", type=Path, default=Path(__file__).resolve().parents[1] / "apps/zeno-core")
    parser.add_argument("--stats-out", type=Path, help="also export per-build counts and wall times for native comparisons")
    parser.add_argument("--edits", type=int, default=3, help="number of distinct equal-length inputs (default 3)")
    args = parser.parse_args()
    if args.edits < 2 or args.edits > 1000:
        parser.error("--edits must be in 2..1000")
    exe = args.compiler.resolve(strict=True)
    repo_root = Path(__file__).resolve().parents[1]
    samples = []
    with tempfile.TemporaryDirectory(prefix="zeno-self-ir-") as tmp:
        root = Path(tmp)
        project = root / "apps/zeno-core"
        shutil.copytree(args.project, project, ignore=shutil.ignore_patterns("build", "out"))
        shutil.copytree(
            repo_root / "compiler/engine",
            root / "compiler/engine",
            ignore=shutil.ignore_patterns("build", "out"),
        )
        verify_kernel_src = repo_root / "compiler/verifyKernel"
        if verify_kernel_src.is_dir():
            shutil.copytree(
                verify_kernel_src,
                root / "compiler/verifyKernel",
                ignore=shutil.ignore_patterns("build", "out"),
            )
        f = root / "compiler/engine/src/cli/parseArgs.zn"
        source = f.read_text()
        marker = "unknown option '"
        if source.count(marker) != 1:
            raise ValueError("expected one unknown-option diagnostic")
        for i in range(args.edits):
            label = chr(65 + i) if args.edits <= 26 else f"{i:04d}"
            message = f"unknown option {label} '"
            f.write_text(source.replace(marker, message))
            manifests = []
            groups = ("warm", "clean-" + label)
            for group in groups if i % 2 == 0 else groups[::-1]:
                w = root / group
                w.mkdir(exist_ok=True)
                program = w / ("program.exe" if os.name == "nt" else "program")
                manifest = w / "ir.txt"
                stats = w / "stats.json"
                run_env = dict(os.environ)
                if args.stats_out:
                    run_env["ZENO_STATS_JSON"] = str(stats)
                start = time.perf_counter_ns()
                subprocess.run([exe, "build", project, "--jobs", "8", "--cache-dir", w / "cache",
                                "--ir-manifest", manifest, "-o", program], cwd=w, env=run_env, check=True)
                wall_ns = time.perf_counter_ns() - start
                if args.stats_out:
                    values = json.loads(stats.read_text())
                    samples.append(dict(edit=label, cache=group, wall_ns=wall_ns,
                                        counts={k: values[k] for k in ("objects_compiled", "objects_reused",
                                             "packages_compiled", "packages_reused", "functions_materialized")},
                                        stages_ns=values["stages_ns"]))
                diagnostic = subprocess.run([program, "build", "--bench-invalid"], cwd=w,
                                            capture_output=True, text=True)
                if diagnostic.returncode == 0 or message + "--bench-invalid'" not in diagnostic.stderr + diagnostic.stdout:
                    raise AssertionError(f"{group}: new diagnostic not present in executable")
                manifests.append(manifest)
            a, b = map(units, manifests)
            changed = sorted(k for k in a.keys() | b.keys() if a.get(k) != b.get(k))
            if changed or manifests[0].read_bytes() != manifests[1].read_bytes():
                raise AssertionError(f"edit {label}: clean and incremental manifests differ: {changed}")
            print(f"PASS edit {label}: {len(a)} identical unit digests and expected diagnostic", flush=True)
            shutil.rmtree(root / ("clean-" + label))
    if args.stats_out:
        clang = subprocess.check_output([os.environ.get("ZENO_LLVM_CLANG") or "clang", "--version"], text=True)
        args.stats_out.write_text(json.dumps(dict(platform=platform.platform(), machine=platform.machine(),
            clang_version=clang.splitlines()[0], logical_cpus=os.cpu_count(),
            compiler_sha256=hashlib.sha256(exe.read_bytes()).hexdigest(), profile="debug", jobs=8,
            commit=os.environ.get("GITHUB_SHA"), samples=samples), indent=2) + "\n")


if __name__ == "__main__":
    main()
