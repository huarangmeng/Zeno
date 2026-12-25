"""Measure M3 standalone queries and a disposable in-memory discovery index (Unix)."""
import argparse
import hashlib
import json
import math
import multiprocessing
import os
from pathlib import Path
import platform
import resource
import shutil
import statistics
import subprocess
import sys
import tempfile
import time


ROOT = Path(__file__).resolve().parents[1]
KINDS = ("context", "outline", "search", "check")


def invoke(argv, cwd, expected=0):
    # wait4 gives this particular process's max RSS (RUSAGE_CHILDREN is cumulative).
    with tempfile.TemporaryFile() as stdout, tempfile.TemporaryFile() as stderr:
        start = time.perf_counter_ns()
        with subprocess.Popen(argv, cwd=cwd, stdout=stdout, stderr=stderr) as proc:
            _, status, usage = os.wait4(proc.pid, 0)
            proc.returncode = os.waitstatus_to_exitcode(status)
        stdout.seek(0)
        data = stdout.read()
        elapsed = (time.perf_counter_ns() - start) / 1e6
        if proc.returncode != expected:
            stderr.seek(0)
            raise RuntimeError((argv, proc.returncode, data[-2000:], stderr.read()[-2000:]))
    rss = usage.ru_maxrss * (1 if sys.platform == "darwin" else 1024)
    return data, elapsed, rss


def summarize(rows):
    elapsed = sorted(r["ms"] for r in rows)
    return dict(n=len(rows), median_ms=statistics.median(elapsed),
                p95_ms=elapsed[math.ceil(0.95 * len(rows)) - 1], max_ms=elapsed[-1])


def serve_index(pipe, exe, work, kind, jobs):
    version, index = None, None
    try:
        while True:
            request = pipe.recv()
            if request is None:
                return
            epoch, fragment = request
            rebuild_rss = None
            if epoch != version:
                raw, _, rebuild_rss = invoke([exe, "outline", work / "compiler", "--jobs", jobs,
                                              "--cache-dir", work / ("index-" + kind)], work)
                index = json.loads(raw)
                if index["queryStatus"] != "ok" or index["diagnostics"]:
                    raise ValueError("failed to build public index")
                version = epoch
            items = [x for x in index["items"] if (x["module"] == fragment if kind == "outline"
                                                   else fragment in x["symbol"])]
            response = dict(index, tool="zeno-" + kind, items=items)
            rss = resource.getrusage(resource.RUSAGE_SELF).ru_maxrss
            pipe.send((json.dumps(response, ensure_ascii=False, separators=(",", ":")), rebuild_rss,
                       rss * (1 if sys.platform == "darwin" else 1024)))
    finally:
        pipe.close()


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--compiler", required=True, type=Path)
    p.add_argument("--output", required=True, type=Path)
    p.add_argument("--rounds", default=20, type=int)
    p.add_argument("--jobs", default=8, type=int)
    args = p.parse_args()
    if args.rounds < 5 or not 1 <= args.jobs <= 32:
        p.error("need at least five rounds and 1..32 jobs")
    exe = args.compiler.resolve(strict=True)
    rows = []
    args.output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=args.output.parent.resolve()) as tmp:
        work = Path(tmp)
        pkg = work / "compiler"
        shutil.copytree(ROOT / "compiler/src", pkg / "src")
        shutil.copyfile(ROOT / "compiler/Zeno.toml", pkg / "Zeno.toml")
        src = pkg / "src/main.zn"
        original = src.read_bytes()
        loc = sum(len(f.read_bytes().splitlines()) for f in pkg.rglob("*.zn"))
        # Each lane starts with its own empty disk cache and sees every edit.
        def run(kind, extra, lane, expected=0):
            return invoke([exe, kind, pkg, *extra, "--jobs", str(args.jobs),
                           "--cache-dir", work / lane], work, expected)

        launch = [invoke([exe, "--version"], work)[1] for _ in range(10)]
        indexes = {}
        for i in range(args.rounds + 1):
            edit = i > 0 and i % 5 == 0
            phase = "cold" if i == 0 else "edited" if edit else "unchanged"
            name = f"m3Epoch{i // 5}"
            if i == 0 or edit:
                src.write_bytes(original + f"\npub fun {name}() -> I32 {{ return {i} }}\n".encode())
            symbol = "zeno.main." + (name if i % 2 == 0 else "main")
            query = dict(context=["--function", symbol, "--json"], outline=["zeno.main"],
                         search=[name if i % 2 == 0 else "main.main"],
                         check=["--diagnostic-format", "json"])
            # Rotate request order to avoid always giving one lane first access.
            for kind in KINDS[i % 4:] + KINDS[:i % 4]:
                raw, ms, rss = run(kind, query[kind], "cli-" + kind)
                rows.append(dict(lane="cli", kind=kind, iteration=i, phase=phase, ms=ms, rss_bytes=rss))
                if kind == "check":
                    if raw.strip():
                        raise ValueError(raw)
                    continue
                result = json.loads(raw)
                if result["queryStatus"] != "ok":
                    raise ValueError(result)
                if kind == "context":
                    if result["symbol"] != symbol or result["sourceStatus"] != "complete":
                        raise ValueError(result)
                    continue
                if not result["items"]:
                    raise ValueError("empty discovery response")
                # Experiment with a resident client. Edit notification is given
                # by the driver. Charge a full index rebuild to the first read;
                # separate lanes prevent search from hiding outline's rebuild.
                start = time.perf_counter_ns()
                if kind not in indexes:
                    ctx = multiprocessing.get_context("spawn")
                    pipe, child = ctx.Pipe()
                    worker = ctx.Process(target=serve_index, args=(child, exe, work, kind, str(args.jobs)), daemon=True)
                    worker.start()
                    child.close()
                    indexes[kind] = (pipe, worker)
                pipe = indexes[kind][0]
                pipe.send((i // 5, query[kind][0]))
                encoded, rebuild_rss, rss = pipe.recv()
                ms = (time.perf_counter_ns() - start) / 1e6
                if json.loads(encoded) != result:
                    raise ValueError(f"resident/CLI mismatch: {kind} at {i}")
                rows.append(dict(lane="index-probe", kind=kind, iteration=i, phase=phase, ms=ms,
                                 rebuild_rss_bytes=rebuild_rss, rss_bytes=rss))
            if i == 0:
                # Standalone discovery/context are read-only. Model a developer
                # who ran check, not an empty summary cache on every request.
                for lane in ("cli-context", "cli-outline", "cli-search", "index-outline", "index-search"):
                    run("check", query["check"], lane)
        for pipe, worker in indexes.values():
            pipe.send(None)
            worker.join()
            pipe.close()
            if worker.exitcode != 0:
                raise ValueError("index worker failed")
        # A silent healthy check alone would also pass a broken diagnostics lane.
        valid = src.read_bytes()
        src.write_bytes(valid + b"\nfun m3Broken() -> I32 { return m3MissingName }\n")
        broken = run("check", query["check"], "cli-check", 1)[0]
        if not any(json.loads(line)["code"] == "E0201" for line in broken.splitlines()):
            raise ValueError(broken)
        src.write_bytes(valid)
        if run("check", query["check"], "cli-check")[0].strip():
            raise ValueError("stale diagnostic after repair")
    summary = {}
    for lane, kind in sorted({(r["lane"], r["kind"]) for r in rows}):
        data = [r for r in rows if (r["lane"], r["kind"]) == (lane, kind)]
        summary[lane + "/" + kind] = {phase: summarize(
            [r for r in data if r["phase"] == phase or phase == "warm" and r["phase"] != "cold"])
            for phase in ("cold", "warm", "edited", "unchanged")}
    meta = dict(host=platform.platform(), arch=platform.machine(), jobs=args.jobs, source_lines=loc,
                compiler_sha256=hashlib.sha256(exe.read_bytes()).hexdigest(),
                revision=subprocess.check_output(["git", "rev-parse", "HEAD"], cwd=ROOT, text=True).strip(),
                launch_ms=launch, env={k: os.getenv(k) for k in ("ZENO_STDLIB_FROM_SOURCE", "ZENO_LLVM_CLANG")})
    args.output.write_text(json.dumps(dict(meta=meta, summary=summary, samples=rows), indent=2) + "\n")
    print(json.dumps(summary, indent=2))


if __name__ == "__main__":
    main()
