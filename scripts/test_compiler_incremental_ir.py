"""Compare clean and incremental Dev IR for equal-length edits to the compiler itself."""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import tempfile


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
    parser.add_argument("--project", type=Path, default=Path(__file__).resolve().parents[1] / "compiler")
    args = parser.parse_args()
    exe = args.compiler.resolve(strict=True)
    with tempfile.TemporaryDirectory(prefix="zeno-self-ir-") as tmp:
        root = Path(tmp)
        project = root / "compiler"
        shutil.copytree(args.project, project, ignore=shutil.ignore_patterns("build", "out"))
        f = project / "src/main.zn"
        source = f.read_text()
        marker = "unknown option '"
        if source.count(marker) != 1:
            raise ValueError("expected one unknown-option diagnostic")
        for label in ("A", "B", "C"):
            message = f"unknown option {label} '"
            f.write_text(source.replace(marker, message))
            manifests = []
            for group in ("warm", "clean-" + label):
                w = root / group
                w.mkdir(exist_ok=True)
                program = w / ("program.exe" if os.name == "nt" else "program")
                manifest = w / "ir.txt"
                subprocess.run([exe, "build", project, "--jobs", "8", "--cache-dir", w / "cache",
                                "--ir-manifest", manifest, "-o", program], cwd=w, check=True)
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


if __name__ == "__main__":
    main()
