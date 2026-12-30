"""Materialize only production inputs for compilers predating scoped manifests."""
from pathlib import Path
import re
import shutil
import sys


def copy_package(source, dest):
    dest.mkdir(parents=True)
    shutil.copytree(source / "src", dest / "src")
    # These are the repository's own manifests. Preserve production fields and
    # comments verbatim; headers delimit the supported TOML table syntax.
    inactive = False
    lines = []
    for line in (source / "Zeno.toml").read_text().splitlines(keepends=True):
        header = re.fullmatch(r"\s*\[([^\]]+)\]\s*(?:#.*)?", line)
        if header:
            inactive = header[1].strip() in ("tests.dependencies", "benchmark.dependencies")
        if not inactive:
            lines.append(line)
    (dest / "Zeno.toml").write_text("".join(lines))


if __name__ == "__main__":
    root, seed, compiler, runtime, view = map(Path, sys.argv[1:])
    (view / "bin").mkdir()
    shutil.copy2(seed, view / "bin" / seed.name)
    copy_package(root / compiler, view / "compiler")
    for name in ("core", "alloc", "runtime", "std"):
        source = root / runtime if name == "runtime" else root / "lib/zeno" / name
        copy_package(source, view / "lib/zeno" / name)
    for name in ("bench", "cli", "verify", "verifyKernel"):
        copy_package(root / "packages" / name, view / "packages" / name)
