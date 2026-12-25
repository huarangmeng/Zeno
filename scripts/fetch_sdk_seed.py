"""Fetch the verified release seed into a NEW directory. No fallback on errors."""
import argparse
import hashlib
import json
import os
import platform
import re
import subprocess
import tarfile
import tempfile
from pathlib import Path


REPO = "huarangmeng/Zeno"
HOSTS = {("Darwin", "arm64"): "aarch64-apple-darwin",
         ("Linux", "x86_64"): "x86_64-unknown-linux-gnu",
         ("Windows", "AMD64"): "x86_64-pc-windows-gnu"}
OLD = {"aarch64-apple-darwin": "zeno-aarch64-darwin.tar.gz",
       "x86_64-unknown-linux-gnu": "zeno-linux-x86_64.tar.gz",
       "x86_64-pc-windows-gnu": "zeno-x86_64-windows-gnu.tar.gz"}


def fetch(dest, tag, triple):
    if dest.exists():
        raise SystemExit(f"seed destination already exists: {dest}")
    valid_tag = re.compile(r"sdk-(?:seed|[0-9a-f]{40})")
    if tag != "latest" and tag != "bootstrap-seed" and not valid_tag.fullmatch(tag):
        raise SystemExit("expected latest, sdk-seed, sdk-<40-hex commit>, or bootstrap-seed")
    endpoint = "latest" if tag == "latest" else "tags/" + tag
    curl = ["curl", "--fail", "--silent", "--show-error", "--location", "--retry", "3"]
    token = os.environ.get("GH_TOKEN") or os.environ.get("GITHUB_TOKEN")
    if token:
        curl += ["-H", "Authorization: Bearer " + token]
    release = json.loads(subprocess.check_output(curl + [f"https://api.github.com/repos/{REPO}/releases/{endpoint}"]))
    actual = release["tag_name"]
    legacy = actual == "bootstrap-seed"
    if not legacy and not valid_tag.fullmatch(actual):
        raise SystemExit(f"not a seed release: {actual}")
    windows = triple == "x86_64-pc-windows-gnu"
    asset = OLD[triple] if legacy or windows else f"zeno-sdk-{triple}.tar.gz"
    info = next((a for a in release["assets"] if a["name"] == asset), None)
    if not info or not re.fullmatch(r"sha256:[0-9a-f]{64}", info.get("digest") or ""):
        raise SystemExit(f"release {actual} lacks verified asset {asset}")
    commit_info = next((a for a in release["assets"] if a["name"] == "SEED_COMMIT"), None)
    dest.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=dest.parent) as tmp:
        archive, stage = Path(tmp)/"archive", Path(tmp)/"seed"
        subprocess.run(curl + ["-o", str(archive), info["browser_download_url"]], check=True)
        if "sha256:" + hashlib.sha256(archive.read_bytes()).hexdigest() != info["digest"]:
            raise SystemExit("seed digest mismatch")
        with tarfile.open(archive, "r:gz") as tf:
            for m in tf.getmembers():
                if not (m.isfile() or m.isdir()) or Path(m.name).is_absolute() or ".." in Path(m.name).parts:
                    raise SystemExit(f"invalid archive entry: {m.name}")
            tf.extractall(stage, filter="data")
        if not legacy and not windows:
            target = stage/"targets"/triple
            for p in [stage/"toolchain.toml", target/"target.toml", stage/"bin/zeno-package"]:
                if not p.is_file(): raise SystemExit(f"incomplete SDK: {p.name}")
            # Keep the full installed layout. Existing bootstrap scripts can use the
            # flat aliases; executablePath resolves to bin/zeno inside this SDK.
            (stage/"zeno").symlink_to("bin/zeno")
            for name in ("libzeno-runtime.a", "libzeno-runtime.bc"):
                (stage/name).symlink_to(Path("targets")/triple/"runtime"/name)
        binary = stage/("zeno.exe" if windows else "zeno")
        if not binary.is_file() or not os.access(binary, os.X_OK) or not (stage/"libzeno-runtime.a").is_file():
            raise SystemExit("incomplete seed")
        release_lines = f"{actual}\n{asset}\n{info['digest']}\n"
        if commit_info:
            commit_file = Path(tmp)/"commit"
            subprocess.run(curl + ["-o", str(commit_file), commit_info["browser_download_url"]], check=True)
            if "sha256:" + hashlib.sha256(commit_file.read_bytes()).hexdigest() != (commit_info.get("digest") or ""):
                raise SystemExit("seed commit digest mismatch")
            commit_text = commit_file.read_text().strip()
            if not re.fullmatch(r"[0-9a-f]{40}", commit_text):
                raise SystemExit("invalid seed commit marker")
            release_lines += commit_text + "\n"
        (stage/"seed-release.txt").write_text(release_lines)
        stage.rename(dest)
    print(f"{actual}: {asset} ({info['digest']})")


if __name__ == "__main__":
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("destination", type=Path)
    ap.add_argument("--tag", default=os.environ.get("ZENO_SEED_RELEASE", "latest"))
    ap.add_argument("--target", choices=OLD, default=HOSTS.get((platform.system(), platform.machine())))
    args = ap.parse_args()
    if not args.target: ap.error("unsupported seed host")
    fetch(args.destination, args.tag, args.target)
