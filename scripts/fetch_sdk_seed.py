"""Fetch the verified release seed into a NEW directory. No fallback on errors."""
import argparse
import hashlib
import json
import os
import platform
import re
import shutil
import subprocess
import tarfile
import tempfile
from pathlib import Path


REPO = "huarangmeng/Zeno"
HOSTS = {
    ("Darwin", "arm64"): "aarch64-apple-darwin",
    ("Linux", "x86_64"): "x86_64-unknown-linux-gnu",
    ("Linux", "aarch64"): "aarch64-unknown-linux-gnu",
    ("Windows", "AMD64"): "x86_64-pc-windows-gnu",
}
ASSETS = {
    "aarch64-apple-darwin": (
        "zeno-sdk-aarch64-apple-darwin.tar.zst",
        "zeno-sdk-aarch64-apple-darwin.tar.gz",
    ),
    "x86_64-unknown-linux-gnu": (
        "zeno-sdk-x86_64-unknown-linux-gnu.tar.zst",
        "zeno-sdk-x86_64-unknown-linux-gnu.tar.gz",
    ),
    "aarch64-unknown-linux-gnu": (
        "zeno-sdk-aarch64-unknown-linux-gnu.tar.zst",
        "zeno-sdk-aarch64-unknown-linux-gnu.tar.gz",
    ),
    "x86_64-pc-windows-gnu": (
        "zeno-sdk-x86_64-pc-windows-gnu.tar.zst",
        "zeno-sdk-x86_64-pc-windows-gnu.tar.gz",
        "zeno-x86_64-windows-gnu.tar.gz",  # legacy flat Windows seed fallback
    ),
}


def _can_extract_zst() -> bool:
    if shutil.which("zstd"):
        return True
    try:
        from compression import zstd as _py_zstd  # noqa: F401
        return True
    except ImportError:
        return False


def _validate_and_extract_tar(tf: tarfile.TarFile, stage: Path):
    stage_res = stage.resolve()
    for m in tf.getmembers():
        mp = Path(m.name)
        if mp.is_absolute() or ".." in mp.parts:
            raise SystemExit(f"invalid archive entry path: {m.name}")
        if m.issym():
            link = Path(m.linkname)
            if link.is_absolute() or ".." in link.parts:
                raise SystemExit(f"invalid symlink target in archive: {m.name} -> {m.linkname}")
            target_resolved = (stage_res / mp.parent / link).resolve()
            if not str(target_resolved).startswith(str(stage_res)):
                raise SystemExit(f"escaping symlink in archive: {m.name} -> {m.linkname}")
        elif not (m.isfile() or m.isdir()):
            raise SystemExit(f"invalid archive entry type: {m.name}")
    tf.extractall(stage, filter="data")


def _extract_archive(archive: Path, asset_name: str, stage: Path):
    if asset_name.endswith(".tar.zst"):
        zstd_bin = shutil.which("zstd")
        raw_tar = archive.with_name("archive.tar")
        try:
            if zstd_bin:
                subprocess.run([zstd_bin, "-d", "-f", "-q", str(archive), "-o", str(raw_tar)], check=True)
            else:
                from compression import zstd as py_zstd
                raw_tar.write_bytes(py_zstd.decompress(archive.read_bytes()))
            with tarfile.open(raw_tar, "r:") as tf:
                _validate_and_extract_tar(tf, stage)
        finally:
            if raw_tar.exists():
                raw_tar.unlink()
        return
    with tarfile.open(archive, "r:gz") as tf:
        _validate_and_extract_tar(tf, stage)


def _verify_sdk_checksums(stage: Path):
    checksums = stage / "CHECKSUMS.sha256"
    if not checksums.is_file():
        return
    for raw_line in checksums.read_text(encoding="utf-8").splitlines():
        line = raw_line.strip()
        if not line or line.startswith("#"):
            continue
        parts = line.split(None, 1)
        if len(parts) != 2 or not re.fullmatch(r"[0-9a-f]{64}", parts[0]):
            raise SystemExit(f"malformed CHECKSUMS.sha256 entry: {line}")
        expected_hex, rel = parts[0], parts[1].lstrip("* ")
        target = stage / rel
        if not target.is_file():
            raise SystemExit(f"missing file listed in CHECKSUMS.sha256: {rel}")
        actual_hex = hashlib.sha256(target.read_bytes()).hexdigest()
        if actual_hex != expected_hex:
            raise SystemExit(f"CHECKSUMS.sha256 mismatch for {rel}")


def fetch(dest, tag, triple):
    if dest.exists():
        raise SystemExit(f"seed destination already exists: {dest}")
    valid_tag = re.compile(r"sdk-(?:seed|[0-9a-f]{40})")
    if tag != "latest" and not valid_tag.fullmatch(tag):
        raise SystemExit("expected latest, sdk-seed, or sdk-<40-hex commit>")
    endpoint = "latest" if tag == "latest" else "tags/" + tag
    curl = ["curl", "--fail", "--silent", "--show-error", "--location", "--retry", "3"]
    token = os.environ.get("GH_TOKEN") or os.environ.get("GITHUB_TOKEN")
    if token:
        curl += ["-H", "Authorization: Bearer " + token]
    release = json.loads(
        subprocess.check_output(curl + [f"https://api.github.com/repos/{REPO}/releases/{endpoint}"])
    )
    actual = release["tag_name"]
    if not valid_tag.fullmatch(actual):
        raise SystemExit(f"not a seed release: {actual}")
    windows = triple == "x86_64-pc-windows-gnu"
    has_zst = _can_extract_zst()
    asset = None
    info = None
    for cand in ASSETS[triple]:
        if cand.endswith(".tar.zst") and not has_zst:
            continue
        found = next((a for a in release["assets"] if a["name"] == cand), None)
        if found and re.fullmatch(r"sha256:[0-9a-f]{64}", found.get("digest") or ""):
            asset = cand
            info = found
            break
    if not info:
        raise SystemExit(f"release {actual} lacks verified asset for {triple} ({ASSETS[triple]})")
    commit_info = next((a for a in release["assets"] if a["name"] == "SEED_COMMIT"), None)
    dest.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=dest.parent) as tmp:
        archive, stage = Path(tmp) / "archive", Path(tmp) / "seed"
        subprocess.run(curl + ["-o", str(archive), info["browser_download_url"]], check=True)
        if "sha256:" + hashlib.sha256(archive.read_bytes()).hexdigest() != info["digest"]:
            raise SystemExit("seed digest mismatch")
        _extract_archive(archive, asset, stage)
        _verify_sdk_checksums(stage)
        is_full_sdk = (stage / "toolchain.toml").is_file()
        if is_full_sdk:
            target = stage / "targets" / triple
            exe_rel = Path("bin") / ("zeno.exe" if windows else "zeno")
            for p in [
                stage / "toolchain.toml",
                target / "target.toml",
                stage / exe_rel,
                target / "runtime" / "libzeno-runtime.a",
            ]:
                if not p.is_file():
                    raise SystemExit(f"incomplete SDK: {p.name}")
            if not windows:
                # Zero-cost POSIX symlinks preserve backward compatibility for scripts
                # referencing `<seed>/zeno` while keeping canonical `bin/zeno` layout.
                if not (stage / "zeno").exists():
                    (stage / "zeno").symlink_to("bin/zeno")
                for name in ("libzeno-runtime.a", "libzeno-runtime.bc"):
                    rt_file = target / "runtime" / name
                    if rt_file.is_file() and not (stage / name).exists():
                        (stage / name).symlink_to(Path("targets") / triple / "runtime" / name)
            binary = stage / exe_rel
        else:
            if not windows:
                raise SystemExit("incomplete SDK: toolchain.toml")
            binary = stage / "zeno.exe"
            if not (stage / "libzeno-runtime.a").is_file():
                raise SystemExit("incomplete legacy seed")
        if not binary.is_file() or not os.access(binary, os.X_OK):
            raise SystemExit("incomplete seed binary")
        release_lines = f"{actual}\n{asset}\n{info['digest']}\n"
        if commit_info:
            commit_file = Path(tmp) / "commit"
            subprocess.run(curl + ["-o", str(commit_file), commit_info["browser_download_url"]], check=True)
            if "sha256:" + hashlib.sha256(commit_file.read_bytes()).hexdigest() != (
                commit_info.get("digest") or ""
            ):
                raise SystemExit("seed commit digest mismatch")
            commit_text = commit_file.read_text().strip()
            if not re.fullmatch(r"[0-9a-f]{40}", commit_text):
                raise SystemExit("invalid seed commit marker")
            release_lines += commit_text + "\n"
        (stage / "seed-release.txt").write_text(release_lines)
        stage.rename(dest)
    print(f"{actual}: {asset} ({info['digest']})")


if __name__ == "__main__":
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("destination", type=Path)
    ap.add_argument("--tag", default=os.environ.get("ZENO_SEED_RELEASE", "latest"))
    ap.add_argument("--target", choices=ASSETS, default=HOSTS.get((platform.system(), platform.machine())))
    args = ap.parse_args()
    if not args.target:
        ap.error("unsupported seed host")
    fetch(args.destination, args.tag, args.target)
