"""Evaluate discovery-index invalidation on a copy of the compiler package (not a server)."""
import argparse
from collections import defaultdict
import hashlib
import json
from pathlib import Path
import platform
import resource
import shutil
import subprocess
import sys
import tempfile
import time

from bench_ai_queries import ROOT, summarize


def closure(start, edges):
    seen = set(start)
    pending = list(seen)
    while pending:
        for m in edges[pending.pop()]:
            if m not in seen:
                seen.add(m)
                pending.append(m)
    return seen


def sources(pkg):
    return {p.relative_to(pkg).as_posix(): p.read_bytes() for p in (pkg / "src").rglob("*.zn")}


class Probe:
    """Fixed toolchain, builtins and manifest, no local package dependencies or concurrent writers."""
    def __init__(self, exe, pkg, scratch, jobs):
        self.exe, self.pkg, self.project, self.jobs = exe, pkg, scratch / "projection", str(jobs)
        self.project.mkdir()
        self.cache = scratch / "candidate-cache"
        self.previous = self.response = self.manifest = None
        self.materialized = {}

    def outline(self, pkg, cache):
        p = subprocess.run([self.exe, "outline", pkg, "--module-graph", "--jobs", self.jobs,
                            "--cache-dir", cache], capture_output=True)
        if p.returncode not in (0, 1):
            raise RuntimeError(p.stderr or p.stdout)
        result = json.loads(p.stdout)
        if (result["queryStatus"] == "ok") != (p.returncode == 0):
            raise ValueError("inconsistent query status")
        return result

    def update(self):
        now = sources(self.pkg)
        manifest = (self.pkg / "Zeno.toml").read_bytes()

        def full(reason, attempted=0):
            self.response = self.outline(self.pkg, self.cache)
            self.previous, self.manifest = now, manifest
            return self.response, dict(path=reason, root_files_submitted=len(now) + attempted,
                                       projection_files=attempted)

        if self.response is None or self.response["queryStatus"] != "ok":
            return full("initialize-or-recover")
        if now.keys() != self.previous.keys() or self.manifest != manifest:
            return full("file-set-or-manifest")
        by_name = {m["module"]: m for m in self.response["rootModules"]}
        touched = {f for f, data in now.items() if self.previous[f] != data}
        if not touched:
            return self.response, dict(path="reuse", root_files_submitted=0)
        by_file = {m["file"]: k for k, m in by_name.items()}
        if touched - by_file.keys():
            return full("outside-active-modules")
        forward = {k: m["imports"] for k, m in by_name.items()}
        reverse = defaultdict(set)
        for k, deps in forward.items():
            for dep in deps:
                reverse[dep].add(k)
        dirty = closure((by_file[f] for f in touched), reverse)
        if any(by_name[k]["hasImpls"] for k in dirty):
            return full("implementation-coherence")
        needed = closure(dirty, forward)
        if needed == by_name.keys():
            return full("whole-graph")
        wanted = {by_name[k]["file"]: now[by_name[k]["file"]] for k in needed}
        for f in self.materialized.keys() - wanted.keys():
            (self.project / f).unlink()
        for f, data in wanted.items():
            if self.materialized.get(f) != data:
                dst = self.project / f
                dst.parent.mkdir(parents=True, exist_ok=True)
                dst.write_bytes(data)
        self.materialized = wanted
        (self.project / "Zeno.toml").write_bytes(manifest)
        part = self.outline(self.project, self.cache)
        if part["queryStatus"] != "ok" or part["diagnostics"] or self.response["diagnostics"]:
            return full("projection-diagnostics", len(needed))
        if {m["module"]: m for m in part["rootModules"]} != {k: by_name[k] for k in needed}:
            return full("changed-graph", len(needed))
        items = defaultdict(list)
        for item in self.response["items"]:
            if item["module"] not in dirty:
                items[item["module"]].append(item)
        for item in part["items"]:
            if item["module"] in dirty:
                items[item["module"]].append(item)
        self.response = dict(self.response, items=[item for k in by_name for item in items[k]])
        self.previous = now
        return self.response, dict(path="projected", root_files_submitted=len(needed), invalidated=len(dirty))


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--compiler", type=Path, required=True)
    p.add_argument("--output", type=Path, required=True)
    p.add_argument("--cycles", type=int, default=4)
    p.add_argument("--jobs", type=int, default=8)
    args = p.parse_args()
    if args.cycles < 1 or not 1 <= args.jobs <= 32:
        p.error("need positive cycles and 1..32 jobs")
    exe = args.compiler.resolve(strict=True)
    args.output.parent.mkdir(parents=True, exist_ok=True)
    rows = []
    with tempfile.TemporaryDirectory(dir=args.output.parent.resolve()) as tmp:
        work = Path(tmp)
        pkg = work / "compiler"
        shutil.copytree(ROOT / "compiler/src", pkg / "src")
        shutil.copyfile(ROOT / "compiler/Zeno.toml", pkg / "Zeno.toml")
        provider, consumer, main_file = (pkg / "src" / f for f in ("m3Provider.zn", "m3Consumer.zn", "main.zn"))
        entry = main_file.read_bytes()
        parser = pkg / "src/parse/expr.zn"
        expr = parser.read_bytes()
        def write_provider(name, typ):
            provider.write_text(f"pub type Word = {typ}\npub fun {name}() -> Word {{ return 1 }}\n")
        use = "use zeno.m3Provider.Word\npub fun consume(value: Word) -> Word { return value }\n"
        consumer.write_text(use)
        write_provider("initial", "I32")
        owner = pkg / "src/m3Owner.zn"
        owner.write_text("pub interface Tag {\n fun tag(self) -> I32\n}\npub copy struct Cell {}\n")
        imports = "use zeno.m3Owner.{Cell, Tag}\n"
        impl = "impl Tag for Cell {\n fun tag(self) -> I32 { return 0 }\n}\n"
        (pkg / "src/m3First.zn").write_text(imports + impl)
        second = pkg / "src/m3Second.zn"
        second.write_text(imports)
        probe = Probe(exe, pkg, work, args.jobs)
        upstream = "zeno.m3Provider."
        downstream = "zeno.m3Consumer.consume"

        def measure(label):
            def timed(f):
                start = time.perf_counter_ns()
                value = f()
                return value, (time.perf_counter_ns() - start) / 1e6

            def oracle():
                return probe.outline(pkg, work / "oracle-cache")

            # Reverse order for each edit class on alternate six-request cycles.
            cycle, slot = divmod(len(rows), 6)
            if (cycle + slot) % 2:
                reference, ref_ms = timed(oracle)
                (result, counts), elapsed = timed(probe.update)
            else:
                (result, counts), elapsed = timed(probe.update)
                reference, ref_ms = timed(oracle)
            if result != reference:
                raise ValueError(f"module projection disagrees with independent full outline: {label}")
            rows.append(dict(edit=label, ms=elapsed, reference_ms=ref_ms, oracle_first=bool((cycle + slot) % 2), **counts))
            return {x["symbol"]: x for x in result["items"]}

        items = measure("cold")
        prev = "initial"
        for i in range(args.cycles):
            name = f"renamed{i}"
            cur, nxt = ("I32", "U64") if i % 2 == 0 else ("U64", "I32")
            write_provider(name, cur)
            items = measure("rename")
            if upstream + prev in items or upstream + name not in items:
                raise ValueError("stale name")
            pos = items[downstream]["startByte"]
            consumer.write_text(("// 移动位置\n" * (i + 1)) + use)
            items = measure("move-position")
            if items[downstream]["startByte"] <= pos:
                raise ValueError("stale source position")
            sig = items[downstream]["signature"]
            write_provider(name, nxt)
            items = measure("upstream-signature")
            if sig == items[downstream]["signature"]:
                raise ValueError("consumer signature did not reflect provider edit")
            main_file.write_bytes((f"// entry {i}\n").encode() + entry)
            measure("compiler-entry")
            parser.write_bytes((f"// expression parser {i}\n").encode() + expr)
            measure("compiler-impl-module")
            measure("unchanged")
            prev = name
        consumer.write_text(use.replace("Provider.Word", "Provider.Absent"))
        measure("broken-import")
        if probe.response["queryStatus"] != "error":
            raise ValueError("broken import accepted")
        consumer.write_text(use)
        if downstream not in measure("repair"):
            raise ValueError("repaired consumer missing")
        consumer.rename(consumer.with_name("m3Moved.zn"))
        items = measure("move-file")
        if downstream in items or "zeno.m3Moved.consume" not in items:
            raise ValueError("file move left stale entries")
        # Siblings share a target, but neither imports the other. Checking the
        # second module and its imports alone cannot detect the first impl.
        second.write_text(imports + impl)
        measure("overlapping-impl")
        if not any("overlapping implementation" in d["message"] for d in probe.response["diagnostics"]):
            raise ValueError("missed package-wide implementation conflict")
        if probe.outline(probe.project, probe.cache)["queryStatus"] != "ok" or rows[-1]["path"] != "changed-graph":
            raise ValueError("expected the isolated projection to miss the conflict before fallback")
    summary = {k: summarize([r for r in rows if r["edit"] == k]) for k in sorted({r["edit"] for r in rows})}
    scale = 1 if sys.platform == "darwin" else 1024
    meta = dict(host=platform.platform(), compiler_sha256=hashlib.sha256(exe.read_bytes()).hexdigest(),
                jobs=args.jobs, cycles=args.cycles,
                probe_peak_rss_bytes=scale * resource.getrusage(resource.RUSAGE_SELF).ru_maxrss,
                max_child_rss_bytes=scale * resource.getrusage(resource.RUSAGE_CHILDREN).ru_maxrss)
    args.output.write_text(json.dumps(dict(meta=meta, summary=summary, samples=rows), indent=2) + "\n")
    print(json.dumps(summary, indent=2))


if __name__ == "__main__":
    main()
