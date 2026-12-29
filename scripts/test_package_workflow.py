#!/usr/bin/env python3
"""End-to-end tests for `zeno new`, `zeno init`, `zeno fetch`, and offline Git deps."""

from __future__ import annotations

import argparse
import json
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path


def run(cmd: list[str], cwd: Path | None = None, env: dict[str, str] | None = None, check: bool = True) -> subprocess.CompletedProcess[str]:
    merged = os.environ.copy()
    merged["ZENO_DAEMON_NESTED"] = "1"
    if env:
        merged.update(env)
    proc = subprocess.run(cmd, cwd=str(cwd) if cwd else None, env=merged, text=True, capture_output=True)
    if check and proc.returncode != 0:
        raise AssertionError(
            f"command failed ({proc.returncode}): {' '.join(cmd)}\nstdout:\n{proc.stdout}\nstderr:\n{proc.stderr}"
        )
    return proc


def init_git_repo(repo_dir: Path, files: dict[str, str]) -> str:
    repo_dir.mkdir(parents=True, exist_ok=True)
    for rel, content in files.items():
        target = repo_dir / rel
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_text(content, encoding="utf-8")
    git_env = {
        "GIT_AUTHOR_NAME": "Zeno Test",
        "GIT_AUTHOR_EMAIL": "test@zeno.local",
        "GIT_COMMITTER_NAME": "Zeno Test",
        "GIT_COMMITTER_EMAIL": "test@zeno.local",
    }
    run(["git", "init"], cwd=repo_dir, env=git_env)
    run(["git", "add", "."], cwd=repo_dir, env=git_env)
    run(["git", "commit", "-m", "initial"], cwd=repo_dir, env=git_env)
    rev = run(["git", "rev-parse", "HEAD"], cwd=repo_dir, env=git_env).stdout.strip()
    assert len(rev) == 40, f"unexpected git rev: {rev}"
    return rev


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--compiler", required=True)
    args = parser.parse_args()
    compiler = str(Path(args.compiler).resolve())

    with tempfile.TemporaryDirectory(prefix="zeno-pkg-workflow-") as tmp:
        root = Path(tmp)
        git_cache = root / "git-cache"
        base_env = {"ZENO_GIT_CACHE_DIR": str(git_cache)}

        # 1. zeno new (bin) + check + test + build + run
        app_dir = root / "hello-world"
        res = run([compiler, "new", str(app_dir), "--json"], env=base_env)
        payload = json.loads(res.stdout)
        assert payload["status"] == "ok" and payload["package"] == "helloWorld", payload
        assert (app_dir / "Zeno.toml").is_file()
        assert (app_dir / "src/main.zn").is_file()
        run([compiler, "check", str(app_dir)], env=base_env)
        run([compiler, "test", str(app_dir)], env=base_env)
        app_bin = root / "hello-bin"
        run([compiler, "build", str(app_dir), "-o", str(app_bin)], env=base_env)
        out = run([str(app_bin)], env=base_env).stdout.strip()
        assert out == "hello, zeno", f"unexpected output: {out!r}"

        # 2. zeno new --lib + test
        lib_dir = root / "calc_lib"
        res = run([compiler, "new", "--lib", str(lib_dir), "--json"], env=base_env)
        payload = json.loads(res.stdout)
        assert payload["kind"] == "library" and payload["package"] == "calcLib", payload
        run([compiler, "test", str(lib_dir)], env=base_env)

        # 3. zeno init on existing dir + refuse overwrite
        init_dir = root / "initedPkg"
        init_dir.mkdir()
        run([compiler, "init", str(init_dir), "--lib"], env=base_env)
        assert (init_dir / "Zeno.toml").is_file()
        run([compiler, "test", str(init_dir)], env=base_env)
        dup = run([compiler, "init", str(init_dir)], env=base_env, check=False)
        assert dup.returncode != 0, "zeno init must not overwrite existing Zeno.toml"

        # 4. Offline Git dependency lifecycle: E9002 before fetch -> fetch -> delete remote -> offline frozen build -> tamper detection
        remote_repo = root / "remote-math"
        rev = init_git_repo(
            remote_repo,
            {
                "Zeno.toml": '[package]\nname = "remoteMath"\nversion = "0.2.0"\nkind = "library"\n',
                "src/lib.zn": "pub fun triple(x: I32) -> I32 {\n    return x * 3\n}\n",
            },
        )
        remote_url = f"file://{remote_repo}"
        consumer = root / "consumer"
        (consumer / "src").mkdir(parents=True)
        (consumer / "Zeno.toml").write_text(
            f'[package]\nname = "consumer"\nversion = "0.1.0"\nkind = "application"\n\n'
            f'[dependencies]\ncore = "builtin"\nalloc = "builtin"\nstd = "builtin"\nremoteMath = {{ git = "{remote_url}", rev = "{rev}" }}\n\n'
            f'[target]\nprofile = "hosted"\n\n[allocator]\ndefault = true\nsymbol = "std.alloc.system"\n\n'
            f'[panic]\nstrategy = "abort"\nstack = "symbols"\n\n[oom]\nstrategy = "abort"\n',
            encoding="utf-8",
        )
        (consumer / "src/main.zn").write_text(
            "use remoteMath.lib.triple\n"
            "use std.io.println\n\n"
            "pub fun main() -> I32 {\n"
            "    var out = String.empty()\n"
            "    out.pushFormat(triple(14))\n"
            "    println(out.view())\n"
            "    return 0\n"
            "}\n",
            encoding="utf-8",
        )

        # Before fetch: E9002 with zeno fetch hint
        before = run([compiler, "check", str(consumer), "--json"], env=base_env, check=False)
        assert before.returncode != 0, "check before fetch should fail with E9002"
        assert "E9002" in before.stdout or "E9002" in before.stderr
        assert "zeno fetch" in before.stdout or "zeno fetch" in before.stderr

        # Fetch + lockfile emission
        fetched = run([compiler, "fetch", str(consumer), "--json"], env=base_env)
        fetch_json = json.loads(fetched.stdout)
        assert fetch_json["status"] == "ok" and fetch_json["fetched"] == 1, fetch_json
        lock_file = consumer / "Zeno.lock"
        assert lock_file.is_file()
        lock_text_1 = lock_file.read_text(encoding="utf-8")
        assert f'source = "git:{remote_url}#{rev}"' in lock_text_1
        assert 'contentHash = "sha256:' in lock_text_1

        # Re-fetching is deterministic and hits cache (fetched == 0)
        fetched2 = run([compiler, "fetch", str(consumer), "--json"], env=base_env)
        assert json.loads(fetched2.stdout)["fetched"] == 0
        assert lock_file.read_text(encoding="utf-8") == lock_text_1

        # Remove remote repository completely to prove 100% offline builds
        shutil.rmtree(remote_repo)
        run([compiler, "check", "--frozen", str(consumer)], env=base_env)
        consumer_bin = root / "consumer-bin"
        run([compiler, "build", "--frozen", str(consumer), "-o", str(consumer_bin)], env=base_env)
        assert run([str(consumer_bin)], env=base_env).stdout.strip() == "42"

        # Tamper with cached source file -> frozen check must reject contentHash mismatch
        cached_files = list(git_cache.rglob("src/lib.zn"))
        assert len(cached_files) == 1
        orig_lib = cached_files[0].read_text(encoding="utf-8")
        cached_files[0].write_text("pub fun triple(x: I32) -> I32 {\n    return x * 99\n}\n", encoding="utf-8")
        tampered = run([compiler, "check", "--frozen", str(consumer)], env=base_env, check=False)
        assert tampered.returncode != 0, "tampered cached git dependency must fail contentHash check"
        assert "contentHash" in tampered.stderr or "contentHash" in tampered.stdout
        cached_files[0].write_text(orig_lib, encoding="utf-8")

        # 5. Transitive trust denial & authorization via Zeno.lock
        trust_repo = root / "remote-ffi"
        trust_rev = init_git_repo(
            trust_repo,
            {
                "Zeno.toml": '[package]\nname = "remoteFfi"\nversion = "0.1.0"\nkind = "library"\n\n[trust]\nffi = true\n',
                "src/lib.zn": "pub fun answer() -> I32 {\n    return 7\n}\n",
            },
        )
        trust_url = f"file://{trust_repo}"
        trust_consumer = root / "trustConsumer"
        (trust_consumer / "src").mkdir(parents=True)
        (trust_consumer / "Zeno.toml").write_text(
            f'[package]\nname = "trustConsumer"\nversion = "0.1.0"\nkind = "library"\n\n'
            f'[dependencies]\ncore = "builtin"\nremoteFfi = {{ git = "{trust_url}", rev = "{trust_rev}" }}\n',
            encoding="utf-8",
        )
        (trust_consumer / "src/lib.zn").write_text(
            "use remoteFfi.lib.answer\npub fun run() -> I32 {\n    return answer()\n}\n",
            encoding="utf-8",
        )
        denied = run([compiler, "fetch", str(trust_consumer)], env=base_env, check=False)
        assert denied.returncode != 0, "dependency requesting ffi trust must be denied without root opt-in"
        assert "denied by root manifest" in denied.stderr or "denied by root manifest" in denied.stdout

        # Now authorize dependency trust explicitly in root Zeno.toml
        (trust_consumer / "Zeno.toml").write_text(
            f'[package]\nname = "trustConsumer"\nversion = "0.1.0"\nkind = "library"\n\n'
            f'[trust]\ndependencyTrust = true\nffi = true\nallowedPackages = ["remoteFfi"]\n\n'
            f'[dependencies]\ncore = "builtin"\nremoteFfi = {{ git = "{trust_url}", rev = "{trust_rev}" }}\n',
            encoding="utf-8",
        )
        run([compiler, "fetch", str(trust_consumer)], env=base_env)
        run([compiler, "check", "--frozen", str(trust_consumer)], env=base_env)

    print("test_package_workflow: PASS (new, init, fetch, offline git cache, contentHash tamper, transitive trust)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
